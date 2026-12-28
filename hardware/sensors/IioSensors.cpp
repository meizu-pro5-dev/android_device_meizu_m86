/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * IIO Sensors MultiHAL v2.1 sub-HAL for Meizu PRO 5 (m86 / Exynos 7420).
 *
 * Loaded by AOSP's pure-AIDL android.hardware.sensors-service.multihal via
 * /vendor/etc/sensors/hals.conf. Scans /sys/bus/iio/devices/iio:device* and
 * binds only the three Android-facing IIO devices:
 *   1. "m86-cwmcu"  : Accel, Gyro, Mag, Step Counter (shared IIO device;
 *                     supports both iio_kfifo /dev/iio:deviceN streaming and
 *                     sysfs polling fallback)
 *   2. "isl29125"   : Ambient Light (single-shot in_illuminance_input so the
 *                     chip remains in hardware auto-PD when inactive)
 *   3. "pa12203001" : Wake-up Proximity (IIO_GET_EVENT_FD_IOCTL threshold
 *                     events when available, else clean sysfs polling fallback)
 *
 * Deliberately ignores "vl6180" (rear camera laser autofocus helper only).
 *
 * Coordinate convention (m86-cwmcu):
 *   PRO 5's CWMCU STM32 firmware natively outputs vectors in Android's sensor
 *   coordinate frame (+X right, +Y up -> +9.81 m/s^2 upright, +Z out of screen
 *   -> +9.81 m/s^2 face-up). exynos7420-m86.dts sets mount-matrix =
 *   [-1, 0, 0; 0, -1, 0; 0, 0, 1] for mainline Linux iio-sensor-proxy, whose
 *   orientation_calc() expects (-X, -Y, +Z) relative to Android. Composing
 *   diag(-1, -1, +1) * in_mount_matrix maps the DTS matrix cleanly into
 *   Android sensor coordinates (identity for the PRO 5 DTS matrix) while
 *   honoring any future DTS rotation. Override via
 *   persist.vendor.sensors.m86.mount_matrix if needed.
 *
 * Magnetometer units:
 *   Linux IIO IIO_MAGN reports Gauss (cwmcu.c exports in_magn_scale = 1e-8).
 *   Android SensorType::MAGNETIC_FIELD requires microtesla (1 Gauss = 100 uT).
 */

#include "IioSensors.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parsedouble.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/stringprintf.h>
#include <android-base/strings.h>
#include <utils/SystemClock.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if __has_include(<linux/iio/events.h>)
#include <linux/iio/events.h>
#endif
#if __has_include(<linux/iio/types.h>)
#include <linux/iio/types.h>
#endif

#ifndef IIO_GET_EVENT_FD_IOCTL
#define IIO_GET_EVENT_FD_IOCTL _IOR('i', 0x90, int)
#endif
#ifndef IIO_EVENT_CODE_EXTRACT_TYPE
#define IIO_EVENT_CODE_EXTRACT_TYPE(mask) (((mask) >> 56) & 0xFF)
#endif
#ifndef IIO_EVENT_CODE_EXTRACT_DIR
#define IIO_EVENT_CODE_EXTRACT_DIR(mask) (((mask) >> 48) & 0x7F)
#endif
#ifndef IIO_EV_TYPE_THRESH
#define IIO_EV_TYPE_THRESH 0
#endif
#ifndef IIO_EV_DIR_EITHER
#define IIO_EV_DIR_EITHER 0
#endif
#ifndef IIO_EV_DIR_RISING
#define IIO_EV_DIR_RISING 1
#endif
#ifndef IIO_EV_DIR_FALLING
#define IIO_EV_DIR_FALLING 2
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>

namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace implementation {
namespace m86 {

using ::android::base::EndsWith;
using ::android::base::GetProperty;
using ::android::base::ParseDouble;
using ::android::base::ParseInt;
using ::android::base::ParseUint;
using ::android::base::ReadFileToString;
using ::android::base::StartsWith;
using ::android::base::StringPrintf;
using ::android::base::Trim;
using ::android::base::WriteStringToFile;

namespace {

constexpr uint32_t kContinuous = static_cast<uint32_t>(V1_0::SensorFlagBits::CONTINUOUS_MODE);
constexpr uint32_t kOnChange = static_cast<uint32_t>(V1_0::SensorFlagBits::ON_CHANGE_MODE);
constexpr uint32_t kOneShot = static_cast<uint32_t>(V1_0::SensorFlagBits::ONE_SHOT_MODE);
constexpr uint32_t kSpecialReporting =
        static_cast<uint32_t>(V1_0::SensorFlagBits::SPECIAL_REPORTING_MODE);
constexpr uint32_t kWakeUp = static_cast<uint32_t>(V1_0::SensorFlagBits::WAKE_UP);

constexpr double kGravity = 9.80665;
constexpr double kDegToRad = M_PI / 180.0;
constexpr double kGaussToMicroTesla = 100.0;

constexpr float kProxNearCm = 0.0f;
constexpr float kProxFarCm = 5.0f;

constexpr int64_t kNsPerMs = 1000000LL;
constexpr int64_t kNsPerSec = 1000000000LL;
constexpr int64_t kTimestampSanityWindowNs = 10LL * kNsPerSec;

constexpr char kIioDevicesDir[] = "/sys/bus/iio/devices";

bool readTrimmed(const std::string& path, std::string* out) {
    if (!ReadFileToString(path, out)) return false;
    *out = Trim(*out);
    return true;
}

bool readDouble(const std::string& path, double* out) {
    std::string s;
    return readTrimmed(path, &s) && ParseDouble(s, out);
}

bool readInt64(const std::string& path, int64_t* out) {
    std::string s;
    return readTrimmed(path, &s) && ParseInt(s, out);
}

bool writeAttrSilent(const std::string& dir, const std::string& attr, const std::string& value) {
    return WriteStringToFile(value, dir + "/" + attr);
}

bool writeAttrLogged(const std::string& dir, const std::string& attr, const std::string& value) {
    const std::string path = dir + "/" + attr;
    if (!WriteStringToFile(value, path)) {
        PLOG(ERROR) << "failed writing '" << value << "' to " << path;
        return false;
    }
    return true;
}

void signalEventFd(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    ssize_t ret;
    do {
        ret = write(fd, &one, sizeof(one));
    } while (ret < 0 && errno == EINTR);
}

void drainEventFd(int fd) {
    if (fd < 0) return;
    uint64_t val = 0;
    ssize_t ret;
    do {
        ret = read(fd, &val, sizeof(val));
    } while (ret < 0 && errno == EINTR);
}

size_t alignUp(size_t x, size_t a) {
    return (a == 0) ? x : ((x + a - 1) / a) * a;
}

/* Parse Linux IIO scan type string, e.g. "le:s32/32>>0" or "le:s16/16X3>>0". */
bool parseScanType(const std::string& s, IioScanChannel* c) {
    char endian = 0;
    char sign = 0;
    unsigned bits = 0;
    unsigned storage = 0;
    unsigned repeat = 1;
    unsigned shift = 0;

    if (sscanf(s.c_str(), "%ce:%c%u/%uX%u>>%u", &endian, &sign, &bits, &storage, &repeat,
               &shift) != 6) {
        repeat = 1;
        if (sscanf(s.c_str(), "%ce:%c%u/%u>>%u", &endian, &sign, &bits, &storage, &shift) != 5) {
            return false;
        }
    }
    if (storage == 0 || storage > 64 || (storage % 8) != 0 || bits == 0 || bits > storage ||
        repeat == 0) {
        return false;
    }

    c->bigEndian = (endian == 'b');
    c->isSigned = (sign == 's');
    c->bits = bits;
    c->storageBits = storage;
    c->repeat = repeat;
    c->shift = shift;
    return true;
}

bool parseMatrix3x3(const std::string& text, std::array<double, 9>* out) {
    std::string cleaned = text;
    for (char& ch : cleaned) {
        if (ch == ',' || ch == ';') ch = ' ';
    }
    std::istringstream iss(cleaned);
    std::array<double, 9> m{};
    for (size_t i = 0; i < 9; i++) {
        if (!(iss >> m[i]) || !std::isfinite(m[i])) return false;
    }
    *out = m;
    return true;
}

Event makeFlushCompleteEvent(int32_t handle) {
    Event e{};
    e.sensorHandle = handle;
    e.sensorType = SensorType::META_DATA;
    e.timestamp = 0;
    e.u.meta.what = V1_0::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
    return e;
}

int64_t sanitizeBoottimeNs(int64_t candidateNs, int64_t* lastTimestampNs) {
    const int64_t nowNs = android::elapsedRealtimeNano();
    int64_t ts = nowNs;
    if (candidateNs > 0 && std::llabs(candidateNs - nowNs) <= kTimestampSanityWindowNs) {
        ts = candidateNs;
    }
    if (ts <= *lastTimestampNs) {
        ts = *lastTimestampNs + 1;
    }
    *lastTimestampNs = ts;
    return ts;
}

class CwmcuSlotEndpoint : public SensorEndpoint {
  public:
    CwmcuSlotEndpoint(CwmcuHub* hub, CwmcuHub::Slot slot) : mHub(hub), mSlot(slot) {}

    const SensorInfo& info() const override { return mHub->slotInfo(mSlot); }
    Result activate(bool enable) override { return mHub->activate(mSlot, enable); }
    Result batch(int64_t samplingPeriodNs) override { return mHub->batch(mSlot, samplingPeriodNs); }
    Result flush() override { return mHub->flush(mSlot); }
    void reset() override { mHub->reset(mSlot); }
    void dump(std::string* out) const override { mHub->dumpSlot(mSlot, out); }

  private:
    CwmcuHub* const mHub;
    const CwmcuHub::Slot mSlot;
};

}  // namespace

/* ============================== IioScanChannel ============================== */

int64_t IioScanChannel::extractRaw(const uint8_t* record, unsigned element) const {
    const unsigned size = storageBits / 8;
    const uint8_t* p = record + offset + static_cast<size_t>(element) * size;
    uint64_t v = 0;

    for (unsigned i = 0; i < size; i++) {
        v = (v << 8) | p[bigEndian ? i : (size - 1 - i)];
    }

    v >>= shift;
    if (bits < 64) {
        const uint64_t mask = (uint64_t(1) << bits) - 1;
        v &= mask;
        if (isSigned && (v & (uint64_t(1) << (bits - 1)))) {
            v |= ~mask;
        }
    }
    return static_cast<int64_t>(v);
}

/* ================================= CwmcuHub ================================= */

CwmcuHub::CwmcuHub(const std::string& sysfsDir, int devNum, SensorCallback* callback)
    : mSysfsDir(sysfsDir),
      mDevNode(StringPrintf("/dev/iio:device%d", devNum)),
      mCallback(callback) {}

CwmcuHub::~CwmcuHub() {
    mStop = true;
    wake();
    if (mThread.joinable()) mThread.join();
    {
        std::lock_guard<std::mutex> lock(mLock);
        closeSmdEventFdLocked();
        disableBufferLocked();
    }
    if (mWakeFd >= 0) close(mWakeFd);
}

void CwmcuHub::loadMountMatrix() {
    const std::string prop = GetProperty("persist.vendor.sensors.m86.mount_matrix", "");
    std::array<double, 9> m{};
    if (!prop.empty() && parseMatrix3x3(prop, &m)) {
        mMountMatrix = m;
        LOG(INFO) << "m86-cwmcu: using override mount matrix from property";
        return;
    }

    std::string sysfsMatrix;
    if (readTrimmed(mSysfsDir + "/in_mount_matrix", &sysfsMatrix) &&
        parseMatrix3x3(sysfsMatrix, &m)) {
        /*
         * Convert DTS iio-sensor-proxy mount-matrix into Android coordinates:
         * v_android = diag(-1, -1, +1) * M_dts * v_raw.
         */
        m[0] = -m[0];
        m[1] = -m[1];
        m[2] = -m[2];
        m[3] = -m[3];
        m[4] = -m[4];
        m[5] = -m[5];
        mMountMatrix = m;
        LOG(INFO) << "m86-cwmcu: loaded in_mount_matrix (Android-normalized: [" << m[0] << ","
                  << m[1] << "," << m[2] << "; " << m[3] << "," << m[4] << "," << m[5] << "; "
                  << m[6] << "," << m[7] << "," << m[8] << "])";
    } else {
        mMountMatrix = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
    }
}

void CwmcuHub::loadAvailableRates() {
    if (access((mSysfsDir + "/sampling_frequency").c_str(), W_OK) == 0) {
        mRateAttr = "sampling_frequency";
    }
    const std::array<std::pair<Slot, const char*>, 3> perType = {{
            {kAccel, "in_accel_sampling_frequency"},
            {kGyro, "in_anglvel_sampling_frequency"},
            {kMagn, "in_magn_sampling_frequency"},
    }};
    for (const auto& [slot, attr] : perType) {
        if (access((mSysfsDir + "/" + attr).c_str(), W_OK) == 0) {
            mSlotRateAttr[slot] = attr;
        }
    }

    std::string avail;
    if (!readTrimmed(mSysfsDir + "/sampling_frequency_available", &avail)) {
        readTrimmed(mSysfsDir + "/in_accel_sampling_frequency_available", &avail);
    }
    if (!avail.empty()) {
        std::istringstream iss(avail);
        double hz = 0.0;
        while (iss >> hz) {
            if (hz > 0.0 && std::isfinite(hz)) {
                mAvailRatesHz.push_back(hz);
            }
        }
        std::sort(mAvailRatesHz.begin(), mAvailRatesHz.end());
        mAvailRatesHz.erase(std::unique(mAvailRatesHz.begin(), mAvailRatesHz.end()),
                            mAvailRatesHz.end());
    }
}

bool CwmcuHub::probeScanElements() {
    if (access((mSysfsDir + "/buffer/enable").c_str(), W_OK) != 0) {
        return false;
    }
    if (access(mDevNode.c_str(), R_OK) != 0) {
        LOG(WARNING) << "m86-cwmcu: buffer/enable present but " << mDevNode
                     << " is not readable; falling back to sysfs polling";
        return false;
    }

    const std::string scanDir = mSysfsDir + "/scan_elements";
    std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(scanDir.c_str()), closedir);
    if (!dir) return false;

    std::vector<IioScanChannel> parsed;
    while (struct dirent* e = readdir(dir.get())) {
        const std::string fname = e->d_name;
        if (!EndsWith(fname, "_en")) continue;

        IioScanChannel ch;
        ch.name = fname.substr(0, fname.size() - 3);
        std::string idxStr;
        std::string typeStr;
        if (!readTrimmed(scanDir + "/" + ch.name + "_index", &idxStr) ||
            !ParseUint(idxStr, &ch.index) ||
            !readTrimmed(scanDir + "/" + ch.name + "_type", &typeStr) ||
            !parseScanType(typeStr, &ch)) {
            LOG(WARNING) << "m86-cwmcu: ignoring malformed scan element " << ch.name;
            continue;
        }
        parsed.push_back(std::move(ch));
    }

    std::sort(parsed.begin(), parsed.end(),
              [](const IioScanChannel& a, const IioScanChannel& b) { return a.index < b.index; });

    if (parsed.empty()) return false;
    mAllScanChannels = std::move(parsed);
    return true;
}

bool CwmcuHub::isBufferedSlot(Slot slot) const {
    if (!mHasBuffer) return false;
    const char* prefix = nullptr;
    switch (slot) {
        case kAccel:
            prefix = "in_accel_";
            break;
        case kGyro:
            prefix = "in_anglvel_";
            break;
        case kMagn:
            prefix = "in_magn_";
            break;
        case kStepCounter:
            prefix = "in_steps";
            break;
        default:
            return false;
    }
    for (const auto& ch : mAllScanChannels) {
        if (StartsWith(ch.name, prefix)) return true;
    }
    return false;
}

bool CwmcuHub::init(int32_t* nextHandle, std::vector<std::unique_ptr<SensorEndpoint>>* outSensors) {
    /* Request CLOCK_BOOTTIME timestamps from IIO core when writable. */
    writeAttrSilent(mSysfsDir, "current_timestamp_clock", "boottime");

    loadMountMatrix();
    loadAvailableRates();
    mHasBuffer = probeScanElements();

    /* Determine achievable sampling period bounds. */
    int32_t minDelayUs = mHasBuffer ? 10000 : 200000; /* 100 Hz kfifo or 5 Hz sysfs fallback */
    int32_t maxDelayUs = 1000000;                     /* 1 Hz */
    if (!mAvailRatesHz.empty()) {
        const double maxHz = mAvailRatesHz.back();
        const double minHz = mAvailRatesHz.front();
        if (maxHz > 0.0) {
            minDelayUs = std::max<int32_t>(5000, static_cast<int32_t>(std::llround(1e6 / maxHz)));
        }
        if (minHz > 0.0) {
            maxDelayUs = std::max<int32_t>(
                    minDelayUs, static_cast<int32_t>(std::llround(1e6 / minHz)));
        }
    }

    auto initSlot = [&](Slot slot, SensorType type, const char* name, float maxRange,
                        float resolution, float power, int32_t minD, int32_t maxD, uint32_t flags,
                        const char* scaleAttr, double defaultScale, const char* probeAttr) {
        if (access((mSysfsDir + "/" + probeAttr).c_str(), R_OK) != 0) return;

        SlotState& st = mSlots[slot];
        st.present = true;
        st.scale = defaultScale;
        if (scaleAttr != nullptr) {
            double s = 0.0;
            if (readDouble(mSysfsDir + "/" + scaleAttr, &s) && s > 0.0) {
                st.scale = s;
            }
        }
        st.periodNs = (maxD > 0) ? static_cast<int64_t>(maxD) * 1000LL : 200000000LL;

        st.info.sensorHandle = (*nextHandle)++;
        st.info.name = name;
        st.info.vendor = "CyWee / Meizu";
        st.info.version = 1;
        st.info.type = type;
        st.info.typeAsString = "";
        st.info.maxRange = maxRange;
        st.info.resolution = resolution;
        st.info.power = power;
        st.info.minDelay = minD;
        st.info.fifoReservedEventCount = 0;
        st.info.fifoMaxEventCount = 0;
        st.info.requiredPermission = "";
        st.info.maxDelay = maxD;
        st.info.flags = flags;

        outSensors->push_back(std::make_unique<CwmcuSlotEndpoint>(this, slot));
    };

    initSlot(kAccel, SensorType::ACCELEROMETER, "CWMCU Accelerometer",
             static_cast<float>(8.0 * kGravity), 0.001f, 0.25f, minDelayUs, maxDelayUs,
             kContinuous, "in_accel_scale", 1e-6, "in_accel_x_raw");

    initSlot(kGyro, SensorType::GYROSCOPE, "CWMCU Gyroscope",
             static_cast<float>(2000.0 * kDegToRad), 0.001f, 3.2f, minDelayUs, maxDelayUs,
             kContinuous, "in_anglvel_scale", 1e-6, "in_anglvel_x_raw");

    initSlot(kMagn, SensorType::MAGNETIC_FIELD, "CWMCU Magnetometer", 2000.0f, 0.1f, 1.1f,
             std::max<int32_t>(20000, minDelayUs), maxDelayUs, kContinuous, "in_magn_scale", 1e-8,
             "in_magn_x_raw");

    initSlot(kStepCounter, SensorType::STEP_COUNTER, "CWMCU Step Counter", 4294967295.0f, 1.0f,
             0.25f, 0, 0, kOnChange, nullptr, 1.0, "in_steps_input");

    initSlot(kStepDetector, SensorType::STEP_DETECTOR, "CWMCU Step Detector", 1.0f, 1.0f, 0.25f,
             0, 0, kSpecialReporting, nullptr, 1.0,
             "in_steps_input");

    /* Hardware CWMCU FW 3.0 Significant Motion (id=16, NonWakeUpHandle, IRQ_GESTURE). */
    const std::string smdEnAttr = "events/in_activity_thresh_rising_en";
    if (access((mSysfsDir + "/" + smdEnAttr).c_str(), W_OK) == 0 &&
        access(mDevNode.c_str(), R_OK) == 0) {
        mSmdCapable = true;
        initSlot(kSignificantMotion, SensorType::SIGNIFICANT_MOTION, "CWMCU Significant Motion",
                 1.0f, 1.0f, 0.3f, -1, 0, kOneShot | kWakeUp, nullptr, 1.0, smdEnAttr.c_str());
    }

    bool anyPresent = false;
    for (const auto& st : mSlots) {
        if (st.present) anyPresent = true;
    }
    if (!anyPresent) return false;

    mWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (mWakeFd < 0) {
        PLOG(ERROR) << "m86-cwmcu: eventfd failed";
        return false;
    }

    LOG(INFO) << "m86-cwmcu initialized on " << mSysfsDir
              << (mHasBuffer ? " (kfifo streaming mode)" : " (sysfs polling fallback)");
    mThread = std::thread(&CwmcuHub::run, this);
    return true;
}

void CwmcuHub::applyMountMatrix(double sx, double sy, double sz, float* ox, float* oy,
                                float* oz) const {
    const auto& m = mMountMatrix;
    *ox = static_cast<float>(m[0] * sx + m[1] * sy + m[2] * sz);
    *oy = static_cast<float>(m[3] * sx + m[4] * sy + m[5] * sz);
    *oz = static_cast<float>(m[6] * sx + m[7] * sy + m[8] * sz);
}

int64_t CwmcuHub::monotonicTimestampLocked(Slot slot, int64_t candidateNs) {
    return sanitizeBoottimeNs(candidateNs, &mSlots[slot].lastTimestampNs);
}

void CwmcuHub::disableBufferLocked() {
    if (mBufferActive) {
        writeAttrSilent(mSysfsDir, "buffer/enable", "0");
        mBufferActive = false;
    }
    for (const auto& ch : mAllScanChannels) {
        writeAttrSilent(mSysfsDir, "scan_elements/" + ch.name + "_en", "0");
    }
    if (mDevFd >= 0) {
        close(mDevFd);
        mDevFd = -1;
    }
    mActiveScanChannels.clear();
    mHasTimestampChannel = false;
    mRecordSize = 0;
}

bool CwmcuHub::openSmdEventFdLocked() {
    if (!mSmdCapable) return false;
    if (mSmdEventFd >= 0) return true;

    const int devFd = open(mDevNode.c_str(), O_RDONLY | O_CLOEXEC);
    if (devFd < 0) {
        PLOG(WARNING) << "m86-cwmcu: cannot open " << mDevNode << " for SMD event fd";
        return false;
    }

    int evFd = -1;
    if (ioctl(devFd, IIO_GET_EVENT_FD_IOCTL, &evFd) < 0 || evFd < 0) {
        PLOG(WARNING) << "m86-cwmcu: IIO_GET_EVENT_FD_IOCTL failed for SMD";
        close(devFd);
        return false;
    }

    const int flags = fcntl(evFd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(evFd, F_SETFL, flags | O_NONBLOCK);
    }
    (void)fcntl(evFd, F_SETFD, FD_CLOEXEC);

    if (!writeAttrLogged(mSysfsDir, "events/in_activity_thresh_rising_en", "1")) {
        close(evFd);
        close(devFd);
        return false;
    }

    mSmdDevFd = devFd;
    mSmdEventFd = evFd;
    return true;
}

void CwmcuHub::closeSmdEventFdLocked() {
    if (mSmdEventFd >= 0) {
        writeAttrSilent(mSysfsDir, "events/in_activity_thresh_rising_en", "0");
        close(mSmdEventFd);
        mSmdEventFd = -1;
    }
    if (mSmdDevFd >= 0) {
        close(mSmdDevFd);
        mSmdDevFd = -1;
    }
}

void CwmcuHub::writeRateAttr(const std::string& attr, int64_t periodNs) const {
    if (attr.empty() || periodNs <= 0) return;

    double targetHz = 1e9 / static_cast<double>(periodNs);
    if (!mAvailRatesHz.empty()) {
        double chosen = mAvailRatesHz.back();
        for (double hz : mAvailRatesHz) {
            if (hz + 1e-3 >= targetHz) {
                chosen = hz;
                break;
            }
        }
        targetHz = chosen;
    }

    const int64_t whole = static_cast<int64_t>(std::floor(targetHz));
    const int64_t micro = static_cast<int64_t>(std::llround((targetHz - whole) * 1e6));
    const std::string val = (micro == 0)
                                    ? StringPrintf("%lld", static_cast<long long>(whole))
                                    : StringPrintf("%lld.%06lld", static_cast<long long>(whole),
                                                   static_cast<long long>(micro));
    writeAttrSilent(mSysfsDir, attr, val);
}

void CwmcuHub::applySamplingRateLocked() {
    int64_t fastestNs = 0;
    for (size_t i = 0; i < kSlotCount; i++) {
        const Slot slot = static_cast<Slot>(i);
        if (slot == kStepCounter || slot == kStepDetector || slot == kSignificantMotion) continue;
        if (!mSlots[i].enabled) continue;
        const int64_t minNs = static_cast<int64_t>(mSlots[i].info.minDelay) * 1000LL;
        const int64_t maxNs = static_cast<int64_t>(mSlots[i].info.maxDelay) * 1000LL;
        const int64_t p = std::clamp(mSlots[i].periodNs, minNs, maxNs);
        if (fastestNs == 0 || p < fastestNs) fastestNs = p;
        if (!mSlotRateAttr[i].empty()) {
            writeRateAttr(mSlotRateAttr[i], p);
        }
    }
    if (fastestNs > 0 && !mRateAttr.empty()) {
        writeRateAttr(mRateAttr, fastestNs);
    }
}

bool CwmcuHub::reconfigureBufferLocked() {
    if (!mHasBuffer) return false;

    bool anyBufferedEnabled = false;
    for (size_t i = 0; i < kSlotCount; i++) {
        if (mSlots[i].enabled && isBufferedSlot(static_cast<Slot>(i))) {
            anyBufferedEnabled = true;
            break;
        }
    }

    if (mBufferActive) {
        writeAttrSilent(mSysfsDir, "buffer/enable", "0");
        mBufferActive = false;
    }

    if (!anyBufferedEnabled) {
        disableBufferLocked();
        return true;
    }

    auto channelWanted = [&](const IioScanChannel& ch) -> bool {
        if (ch.name == "in_timestamp") return true;
        if (StartsWith(ch.name, "in_accel_")) return mSlots[kAccel].enabled;
        if (StartsWith(ch.name, "in_anglvel_")) return mSlots[kGyro].enabled;
        if (StartsWith(ch.name, "in_magn_")) return mSlots[kMagn].enabled;
        if (StartsWith(ch.name, "in_steps")) {
            return mSlots[kStepCounter].enabled || mSlots[kStepDetector].enabled;
        }
        return false;
    };

    std::vector<IioScanChannel> active;
    for (const auto& ch : mAllScanChannels) {
        const bool want = channelWanted(ch);
        if (writeAttrSilent(mSysfsDir, "scan_elements/" + ch.name + "_en", want ? "1" : "0") &&
            want) {
            active.push_back(ch);
        }
    }

    /* Compute exact Linux iio_compute_scan_bytes() record layout for active channels. */
    std::sort(active.begin(), active.end(),
              [](const IioScanChannel& a, const IioScanChannel& b) { return a.index < b.index; });
    size_t offset = 0;
    size_t largest = 1;
    for (auto& ch : active) {
        ch.offset = alignUp(offset, ch.bytes());
        offset = ch.offset + ch.bytes();
        largest = std::max(largest, ch.bytes());
    }
    const size_t recordSize = alignUp(offset, largest);

    mActiveScanChannels.clear();
    mHasTimestampChannel = false;
    for (auto& ch : active) {
        if (ch.name == "in_timestamp") {
            mTimestampChannel = ch;
            mHasTimestampChannel = true;
        } else {
            mActiveScanChannels.push_back(ch);
        }
    }
    mRecordSize = recordSize;

    if (mActiveScanChannels.empty() || mRecordSize == 0) {
        disableBufferLocked();
        return false;
    }

    writeAttrSilent(mSysfsDir, "buffer/length", "128");
    applySamplingRateLocked();

    if (mDevFd < 0) {
        mDevFd = open(mDevNode.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (mDevFd < 0) {
            PLOG(WARNING) << "m86-cwmcu: cannot open " << mDevNode << "; using sysfs polling";
            mHasBuffer = false;
            disableBufferLocked();
            return false;
        }
    }

    if (!writeAttrLogged(mSysfsDir, "buffer/enable", "1")) {
        LOG(WARNING) << "m86-cwmcu: buffer/enable=1 failed; falling back to sysfs polling";
        mHasBuffer = false;
        disableBufferLocked();
        return false;
    }

    mBufferActive = true;
    return true;
}

Result CwmcuHub::activate(Slot slot, bool enable) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        SlotState& st = mSlots[slot];
        if (!st.present) return Result::BAD_VALUE;
        if (st.enabled == enable) return Result::OK;

        st.enabled = enable;
        if (enable) {
            st.first = true;
            st.lastEmitNs = 0;
        } else {
            st.flushPending = 0;
        }

        if (slot == kSignificantMotion) {
            mSmdDirty = true;
        } else if (mHasBuffer) {
            mBufferDirty = true;
        }
    }
    wake();
    return Result::OK;
}

Result CwmcuHub::batch(Slot slot, int64_t samplingPeriodNs) {
    if (samplingPeriodNs < 0) return Result::BAD_VALUE;
    {
        std::lock_guard<std::mutex> lock(mLock);
        SlotState& st = mSlots[slot];
        if (!st.present) return Result::BAD_VALUE;
        if (slot == kSignificantMotion) return Result::OK;
        if (st.info.minDelay > 0 && st.info.maxDelay > 0) {
            const int64_t minNs = static_cast<int64_t>(st.info.minDelay) * 1000LL;
            const int64_t maxNs = static_cast<int64_t>(st.info.maxDelay) * 1000LL;
            st.periodNs = std::clamp(samplingPeriodNs, minNs, maxNs);
        } else {
            st.periodNs = std::max<int64_t>(samplingPeriodNs, 1000LL * kNsPerMs);
        }
        if (st.enabled) {
            mRateDirty = true;
        }
    }
    wake();
    return Result::OK;
}

Result CwmcuHub::flush(Slot slot) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        SlotState& st = mSlots[slot];
        if (!st.present || !st.enabled || slot == kSignificantMotion) return Result::BAD_VALUE;
        st.flushPending++;
    }
    wake();
    return Result::OK;
}

void CwmcuHub::reset(Slot slot) {
    activate(slot, false);
}

void CwmcuHub::wake() {
    signalEventFd(mWakeFd);
}

void CwmcuHub::readBufferRecords(int fd, std::vector<uint8_t>* buf, std::vector<Event>* outEvents) {
    size_t recordSize = 0;
    {
        std::lock_guard<std::mutex> lock(mLock);
        recordSize = mRecordSize;
    }
    if (recordSize == 0) return;
    if (buf->size() < recordSize * 32) {
        buf->resize(recordSize * 32);
    }

    for (;;) {
        const ssize_t n = read(fd, buf->data(), buf->size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            if (errno != EAGAIN) PLOG(ERROR) << "m86-cwmcu: kfifo read failed";
            break;
        }
        if (n == 0) break;

        std::lock_guard<std::mutex> lock(mLock);
        if (!mBufferActive || mRecordSize != recordSize) break;

        for (size_t off = 0; off + recordSize <= static_cast<size_t>(n); off += recordSize) {
            const uint8_t* rec = buf->data() + off;
            const int64_t rawTs = mHasTimestampChannel ? mTimestampChannel.extractRaw(rec) : 0;
            const int64_t nowNs = android::elapsedRealtimeNano();
            const int64_t sampleTs =
                    (rawTs > 0 && std::llabs(rawTs - nowNs) <= kTimestampSanityWindowNs) ? rawTs
                                                                                         : nowNs;

            auto extractAxisTriple = [&](const char* xName, const char* yName, const char* zName,
                                         int64_t* rx, int64_t* ry, int64_t* rz) -> bool {
                int found = 0;
                for (const auto& ch : mActiveScanChannels) {
                    if (ch.name == xName) {
                        *rx = ch.extractRaw(rec);
                        found |= 1;
                    } else if (ch.name == yName) {
                        *ry = ch.extractRaw(rec);
                        found |= 2;
                    } else if (ch.name == zName) {
                        *rz = ch.extractRaw(rec);
                        found |= 4;
                    }
                }
                return found == 7;
            };

            auto emitVec3Slot = [&](Slot slot, const char* xN, const char* yN, const char* zN,
                                    double unitMul) {
                SlotState& st = mSlots[slot];
                if (!st.enabled) return;

                int64_t rx = 0, ry = 0, rz = 0;
                if (!extractAxisTriple(xN, yN, zN, &rx, &ry, &rz)) return;
                if (slot == kAccel && rx == 0 && ry == 0 && rz == 0) return;

                if (!st.first && (sampleTs - st.lastEmitNs) < (st.periodNs * 9 / 10)) {
                    return;
                }

                float ox = 0.0f, oy = 0.0f, oz = 0.0f;
                applyMountMatrix(static_cast<double>(rx) * st.scale * unitMul,
                                 static_cast<double>(ry) * st.scale * unitMul,
                                 static_cast<double>(rz) * st.scale * unitMul, &ox, &oy, &oz);

                Event e{};
                e.sensorHandle = st.info.sensorHandle;
                e.sensorType = st.info.type;
                e.timestamp = monotonicTimestampLocked(slot, rawTs);
                e.u.vec3.x = ox;
                e.u.vec3.y = oy;
                e.u.vec3.z = oz;
                e.u.vec3.status = V1_0::SensorStatus::ACCURACY_HIGH;

                st.lastVec = {{ox, oy, oz}};
                st.lastEmitNs = sampleTs;
                st.first = false;
                st.eventCount++;
                outEvents->push_back(e);
            };

            emitVec3Slot(kAccel, "in_accel_x", "in_accel_y", "in_accel_z", 1.0);
            emitVec3Slot(kGyro, "in_anglvel_x", "in_anglvel_y", "in_anglvel_z", 1.0);
            emitVec3Slot(kMagn, "in_magn_x", "in_magn_y", "in_magn_z", kGaussToMicroTesla);

            if (mSlots[kStepCounter].enabled || mSlots[kStepDetector].enabled) {
                for (const auto& ch : mActiveScanChannels) {
                    if (StartsWith(ch.name, "in_steps")) {
                        const uint64_t steps =
                                static_cast<uint64_t>(std::max<int64_t>(0, ch.extractRaw(rec)));
                        if (mSlots[kStepCounter].enabled) {
                            SlotState& st = mSlots[kStepCounter];
                            if (st.first || steps != st.lastSteps) {
                                Event e{};
                                e.sensorHandle = st.info.sensorHandle;
                                e.sensorType = SensorType::STEP_COUNTER;
                                e.timestamp = monotonicTimestampLocked(kStepCounter, rawTs);
                                e.u.stepCount = steps;
                                st.lastSteps = steps;
                                st.lastEmitNs = sampleTs;
                                st.first = false;
                                st.eventCount++;
                                outEvents->push_back(e);
                            }
                        }
                        if (mSlots[kStepDetector].enabled) {
                            SlotState& st = mSlots[kStepDetector];
                            if (st.first) {
                                st.lastSteps = steps;
                                st.lastEmitNs = sampleTs;
                                st.first = false;
                            } else if (steps > st.lastSteps) {
                                const uint64_t delta = std::min<uint64_t>(steps - st.lastSteps, 32);
                                const int64_t ts = monotonicTimestampLocked(kStepDetector, rawTs);
                                for (uint64_t k = 0; k < delta; k++) {
                                    Event e{};
                                    e.sensorHandle = st.info.sensorHandle;
                                    e.sensorType = SensorType::STEP_DETECTOR;
                                    e.timestamp = ts;
                                    e.u.scalar = 1.0f;
                                    st.eventCount++;
                                    outEvents->push_back(e);
                                }
                                st.lastSteps = steps;
                                st.lastEmitNs = sampleTs;
                            }
                        }
                        break;
                    }
                }
            }
        }
    }
}

bool CwmcuHub::readVec3Sysfs(const char* prefix, double scale, double unitMul, float* ox, float* oy,
                             float* oz) const {
    int64_t rx = 0, ry = 0, rz = 0;
    if (!readInt64(mSysfsDir + "/" + prefix + "_x_raw", &rx) ||
        !readInt64(mSysfsDir + "/" + prefix + "_y_raw", &ry) ||
        !readInt64(mSysfsDir + "/" + prefix + "_z_raw", &rz)) {
        return false;
    }
    applyMountMatrix(static_cast<double>(rx) * scale * unitMul,
                     static_cast<double>(ry) * scale * unitMul,
                     static_cast<double>(rz) * scale * unitMul, ox, oy, oz);
    return true;
}

bool CwmcuHub::readStepsSysfs(uint64_t* outSteps) const {
    int64_t val = 0;
    if (!readInt64(mSysfsDir + "/in_steps_input", &val) &&
        !readInt64(mSysfsDir + "/in_steps_raw", &val)) {
        return false;
    }
    *outSteps = static_cast<uint64_t>(std::max<int64_t>(0, val));
    return true;
}

void CwmcuHub::pollSysfsDue(int64_t nowNs, bool stepsOnly, std::vector<Event>* outEvents) {
    struct DueWork {
        bool read = false;
        double scale = 1e-6;
    };
    std::array<DueWork, kSlotCount> due{};
    {
        std::lock_guard<std::mutex> lock(mLock);
        for (size_t i = 0; i < kSlotCount; i++) {
            const Slot slot = static_cast<Slot>(i);
            if (slot == kSignificantMotion) continue;
            if (stepsOnly && slot != kStepCounter && slot != kStepDetector) continue;
            if (!stepsOnly && mBufferActive && isBufferedSlot(slot)) continue;
            const SlotState& st = mSlots[i];
            if (!st.enabled) continue;
            const int64_t period = (slot == kStepCounter)    ? kNsPerSec
                                   : (slot == kStepDetector) ? (500LL * kNsPerMs)
                                                             : st.periodNs;
            if (st.first || (nowNs - st.lastEmitNs) >= period) {
                due[i].read = true;
                due[i].scale = st.scale;
            }
        }
    }

    /* Perform potentially blocking I2C sysfs reads without holding mLock. */
    auto doVec3 = [&](Slot slot, const char* prefix, double unitMul) {
        if (!due[slot].read) return;
        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
        if (!readVec3Sysfs(prefix, due[slot].scale, unitMul, &ox, &oy, &oz)) return;

        std::lock_guard<std::mutex> lock(mLock);
        SlotState& st = mSlots[slot];
        if (!st.enabled) return;

        Event e{};
        e.sensorHandle = st.info.sensorHandle;
        e.sensorType = st.info.type;
        e.timestamp = monotonicTimestampLocked(slot, 0);
        e.u.vec3.x = ox;
        e.u.vec3.y = oy;
        e.u.vec3.z = oz;
        e.u.vec3.status = V1_0::SensorStatus::ACCURACY_HIGH;

        st.lastVec = {{ox, oy, oz}};
        st.lastEmitNs = android::elapsedRealtimeNano();
        st.first = false;
        st.eventCount++;
        outEvents->push_back(e);
    };

    doVec3(kAccel, "in_accel", 1.0);
    doVec3(kGyro, "in_anglvel", 1.0);
    doVec3(kMagn, "in_magn", kGaussToMicroTesla);

    if (due[kStepCounter].read || due[kStepDetector].read) {
        uint64_t steps = 0;
        if (readStepsSysfs(&steps)) {
            std::lock_guard<std::mutex> lock(mLock);
            const int64_t emitNs = android::elapsedRealtimeNano();
            if (due[kStepCounter].read && mSlots[kStepCounter].enabled) {
                SlotState& st = mSlots[kStepCounter];
                if (st.first || steps != st.lastSteps) {
                    Event e{};
                    e.sensorHandle = st.info.sensorHandle;
                    e.sensorType = SensorType::STEP_COUNTER;
                    e.timestamp = monotonicTimestampLocked(kStepCounter, 0);
                    e.u.stepCount = steps;
                    st.lastSteps = steps;
                    st.eventCount++;
                    outEvents->push_back(e);
                }
                st.lastEmitNs = emitNs;
                st.first = false;
            }
            if (due[kStepDetector].read && mSlots[kStepDetector].enabled) {
                SlotState& st = mSlots[kStepDetector];
                if (st.first) {
                    st.lastSteps = steps;
                    st.first = false;
                } else if (steps > st.lastSteps) {
                    const uint64_t delta = std::min<uint64_t>(steps - st.lastSteps, 32);
                    const int64_t ts = monotonicTimestampLocked(kStepDetector, 0);
                    for (uint64_t k = 0; k < delta; k++) {
                        Event e{};
                        e.sensorHandle = st.info.sensorHandle;
                        e.sensorType = SensorType::STEP_DETECTOR;
                        e.timestamp = ts;
                        e.u.scalar = 1.0f;
                        st.eventCount++;
                        outEvents->push_back(e);
                    }
                    st.lastSteps = steps;
                }
                st.lastEmitNs = emitNs;
            }
        }
    }
}

int CwmcuHub::computePollTimeoutMsLocked(int64_t nowNs, bool stepsOnly) const {
    int64_t minWaitNs = -1;
    for (size_t i = 0; i < kSlotCount; i++) {
        const Slot slot = static_cast<Slot>(i);
        if (slot == kSignificantMotion) continue;
        if (stepsOnly && slot != kStepCounter && slot != kStepDetector) continue;
        if (!stepsOnly && mBufferActive && isBufferedSlot(slot)) continue;
        const SlotState& st = mSlots[i];
        if (!st.enabled) continue;
        if (st.first) return 0;

        const int64_t period = (slot == kStepCounter)    ? kNsPerSec
                               : (slot == kStepDetector) ? (500LL * kNsPerMs)
                                                         : st.periodNs;
        const int64_t remaining = std::max<int64_t>(0, (st.lastEmitNs + period) - nowNs);
        if (minWaitNs < 0 || remaining < minWaitNs) {
            minWaitNs = remaining;
        }
    }
    if (minWaitNs < 0) return -1;
    return static_cast<int>(std::clamp<int64_t>((minWaitNs + kNsPerMs - 1) / kNsPerMs, 1, 5000));
}

void CwmcuHub::run() {
    std::vector<uint8_t> buf(4096);

    while (!mStop) {
        int devFd = -1;
        int smdFd = -1;
        bool bufferActive = false;
        bool needStepsPoll = false;
        int timeoutMs = -1;
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mSmdDirty) {
                mSmdDirty = false;
                if (mSlots[kSignificantMotion].enabled) {
                    if (!openSmdEventFdLocked()) {
                        mSlots[kSignificantMotion].enabled = false;
                    }
                } else {
                    closeSmdEventFdLocked();
                }
            }
            if (mBufferDirty) {
                mBufferDirty = false;
                mRateDirty = false;
                reconfigureBufferLocked();
            } else if (mRateDirty) {
                mRateDirty = false;
                applySamplingRateLocked();
            }
            bufferActive = mBufferActive;
            devFd = bufferActive ? mDevFd : -1;
            smdFd = mSmdEventFd;
            needStepsPoll = (mSlots[kStepCounter].enabled && !isBufferedSlot(kStepCounter)) ||
                            (mSlots[kStepDetector].enabled && !isBufferedSlot(kStepDetector));
            const int64_t nowNs = android::elapsedRealtimeNano();
            if (bufferActive) {
                timeoutMs = needStepsPoll ? computePollTimeoutMsLocked(nowNs, /*stepsOnly=*/true)
                                          : -1;
            } else {
                timeoutMs = computePollTimeoutMsLocked(nowNs, /*stepsOnly=*/false);
            }
        }

        struct pollfd fds[3]{};
        nfds_t nfds = 0;
        const nfds_t wakeIdx = nfds;
        fds[nfds++] = {mWakeFd, POLLIN, 0};
        nfds_t bufIdx = 3;
        if (devFd >= 0) {
            bufIdx = nfds;
            fds[nfds++] = {devFd, POLLIN, 0};
        }
        nfds_t smdIdx = 3;
        if (smdFd >= 0) {
            smdIdx = nfds;
            fds[nfds++] = {smdFd, POLLIN, 0};
        }
        const int rc = poll(fds, nfds, timeoutMs);
        if (rc < 0) {
            if (errno != EINTR) {
                PLOG(ERROR) << "m86-cwmcu: poll failed";
                usleep(100000);
            }
            continue;
        }

        if (fds[wakeIdx].revents & POLLIN) {
            drainEventFd(mWakeFd);
        }

        std::vector<Event> events;
        if (bufIdx < nfds && (fds[bufIdx].revents & POLLIN)) {
            readBufferRecords(devFd, &buf, &events);
        }
        if (bufIdx < nfds && (fds[bufIdx].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            LOG(WARNING) << "m86-cwmcu: kfifo poll error revents=" << fds[bufIdx].revents;
            usleep(100000);
        }

        std::vector<Event> smdEvents;
        if (smdIdx < nfds && (fds[smdIdx].revents & POLLIN)) {
            struct iio_event_data evData{};
            for (;;) {
                const ssize_t n = read(smdFd, &evData, sizeof(evData));
                if (n < 0 && errno == EINTR) continue;
                if (n < static_cast<ssize_t>(sizeof(evData))) {
                    if (n < 0 && errno != EAGAIN) PLOG(ERROR) << "m86-cwmcu: SMD event read failed";
                    break;
                }
                if (IIO_EVENT_CODE_EXTRACT_TYPE(evData.id) != IIO_EV_TYPE_THRESH) continue;

                std::lock_guard<std::mutex> lock(mLock);
                SlotState& st = mSlots[kSignificantMotion];
                if (!st.enabled) continue;
                Event e{};
                e.sensorHandle = st.info.sensorHandle;
                e.sensorType = SensorType::SIGNIFICANT_MOTION;
                e.timestamp = monotonicTimestampLocked(kSignificantMotion, evData.timestamp);
                e.u.scalar = 1.0f;
                st.eventCount++;
                st.enabled = false;
                /* Kernel already disarmed MCU id=16; release event fd cleanly. */
                closeSmdEventFdLocked();
                smdEvents.push_back(e);
                break;
            }
        }
        if (smdIdx < nfds && (fds[smdIdx].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            std::lock_guard<std::mutex> lock(mLock);
            if (mSmdEventFd == smdFd) {
                LOG(WARNING) << "m86-cwmcu: SMD event fd error revents=" << fds[smdIdx].revents;
                closeSmdEventFdLocked();
            }
        }

        const int64_t nowNs = android::elapsedRealtimeNano();
        if (!bufferActive) {
            pollSysfsDue(nowNs, /*stepsOnly=*/false, &events);
        } else if (needStepsPoll) {
            pollSysfsDue(nowNs, /*stepsOnly=*/true, &events);
        }

        /* Append pending META_DATA_FLUSH_COMPLETE events. */
        {
            std::lock_guard<std::mutex> lock(mLock);
            for (size_t i = 0; i < kSlotCount; i++) {
                while (mSlots[i].flushPending > 0) {
                    events.push_back(makeFlushCompleteEvent(mSlots[i].info.sensorHandle));
                    mSlots[i].flushPending--;
                }
            }
        }

        if (!events.empty()) {
            mCallback->postEvents(events, /*wakeup=*/false);
        }
        if (!smdEvents.empty()) {
            mCallback->postEvents(smdEvents, /*wakeup=*/true);
        }
    }
}

void CwmcuHub::dumpSlot(Slot slot, std::string* out) const {
    std::lock_guard<std::mutex> lock(mLock);
    const SlotState& st = mSlots[slot];
    if (slot == kSignificantMotion) {
        *out += StringPrintf(
                "  [%d] %s (%s): mode=iio-event-oneshot enabled=%d events=%llu\n",
                st.info.sensorHandle, st.info.name.c_str(), mSysfsDir.c_str(),
                st.enabled ? 1 : 0, static_cast<unsigned long long>(st.eventCount));
        return;
    }
    *out += StringPrintf("  [%d] %s (%s): mode=%s enabled=%d periodMs=%.1f events=%llu",
                         st.info.sensorHandle, st.info.name.c_str(), mSysfsDir.c_str(),
                         (mHasBuffer && isBufferedSlot(slot)) ? "kfifo" : "sysfs-poll",
                         st.enabled ? 1 : 0, static_cast<double>(st.periodNs) / 1e6,
                         static_cast<unsigned long long>(st.eventCount));
    if (slot == kStepCounter || slot == kStepDetector) {
        *out += StringPrintf(" steps=%llu\n", static_cast<unsigned long long>(st.lastSteps));
    } else {
        *out += StringPrintf(" last=(%.3f, %.3f, %.3f)\n", st.lastVec[0], st.lastVec[1],
                             st.lastVec[2]);
    }
}

/* ============================== Isl29125Sensor ============================== */

Isl29125Sensor::Isl29125Sensor(int32_t handle, const std::string& sysfsDir,
                               SensorCallback* callback)
    : mSysfsDir(sysfsDir), mCallback(callback) {
    mInfo.sensorHandle = handle;
    mInfo.name = "ISL29125 Light";
    mInfo.vendor = "Intersil";
    mInfo.version = 1;
    mInfo.type = SensorType::LIGHT;
    mInfo.typeAsString = "";
    mInfo.maxRange = 100000.0f;
    mInfo.resolution = 1.0f;
    mInfo.power = 0.1f;
    mInfo.minDelay = 250000;
    mInfo.fifoReservedEventCount = 0;
    mInfo.fifoMaxEventCount = 0;
    mInfo.requiredPermission = "";
    mInfo.maxDelay = 2000000;
    mInfo.flags = kOnChange;
}

Isl29125Sensor::~Isl29125Sensor() {
    mStop = true;
    wake();
    if (mThread.joinable()) mThread.join();
    if (mWakeFd >= 0) close(mWakeFd);
}

bool Isl29125Sensor::init() {
    if (access((mSysfsDir + "/in_illuminance_input").c_str(), R_OK) != 0) {
        return false;
    }
    mWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (mWakeFd < 0) {
        PLOG(ERROR) << "isl29125: eventfd failed";
        return false;
    }
    mThread = std::thread(&Isl29125Sensor::run, this);
    return true;
}

Result Isl29125Sensor::activate(bool enable) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mEnabled == enable) return Result::OK;
        mEnabled = enable;
        if (enable) {
            mFirst = true;
        } else {
            mFlushPending = 0;
        }
    }
    wake();
    return Result::OK;
}

Result Isl29125Sensor::batch(int64_t samplingPeriodNs) {
    if (samplingPeriodNs < 0) return Result::BAD_VALUE;
    {
        std::lock_guard<std::mutex> lock(mLock);
        /* isl29125 single-shot takes ~112 ms; clamp poll interval to 250..2000 ms. */
        mPeriodNs = std::clamp<int64_t>(samplingPeriodNs, 250LL * kNsPerMs, 2000LL * kNsPerMs);
    }
    wake();
    return Result::OK;
}

Result Isl29125Sensor::flush() {
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (!mEnabled) return Result::BAD_VALUE;
        mFlushPending++;
    }
    wake();
    return Result::OK;
}

void Isl29125Sensor::reset() {
    activate(false);
}

void Isl29125Sensor::wake() {
    signalEventFd(mWakeFd);
}

void Isl29125Sensor::run() {
    int64_t nextPollNs = 0;

    while (!mStop) {
        int timeoutMs = -1;
        bool doRead = false;
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (!mEnabled) {
                timeoutMs = -1;
                nextPollNs = 0;
            } else if (mFirst) {
                timeoutMs = 0;
            } else {
                const int64_t nowNs = android::elapsedRealtimeNano();
                if (nextPollNs > nowNs + mPeriodNs) {
                    nextPollNs = nowNs + mPeriodNs;
                }
                if (nextPollNs <= nowNs) {
                    timeoutMs = 0;
                } else {
                    timeoutMs = static_cast<int>(
                            std::clamp<int64_t>((nextPollNs - nowNs + kNsPerMs - 1) / kNsPerMs, 1,
                                                2000));
                }
            }
        }

        struct pollfd pfd = {mWakeFd, POLLIN, 0};
        const int rc = poll(&pfd, 1, timeoutMs);
        if (rc < 0) {
            if (errno != EINTR) {
                PLOG(ERROR) << "isl29125: poll failed";
                usleep(100000);
            }
            continue;
        }
        if (pfd.revents & POLLIN) {
            drainEventFd(mWakeFd);
        }

        {
            std::lock_guard<std::mutex> lock(mLock);
            const int64_t nowNs = android::elapsedRealtimeNano();
            if (mEnabled && (mFirst || nowNs >= nextPollNs)) {
                doRead = true;
            }
        }

        std::vector<Event> events;
        if (doRead) {
            const int64_t pollStartNs = android::elapsedRealtimeNano();
            double luxDouble = 0.0;
            const bool ok = readDouble(mSysfsDir + "/in_illuminance_input", &luxDouble) &&
                            std::isfinite(luxDouble);

            std::lock_guard<std::mutex> lock(mLock);
            if (mEnabled) {
                const int64_t readDoneNs = android::elapsedRealtimeNano();
                nextPollNs = pollStartNs + mPeriodNs;
                if (nextPollNs <= readDoneNs) {
                    nextPollNs = readDoneNs + std::min<int64_t>(mPeriodNs, 50LL * kNsPerMs);
                }
                if (ok) {
                    const float lux = std::max(0.0f, static_cast<float>(luxDouble));
                    if (mFirst || lux != mLastLux) {
                        Event e{};
                        e.sensorHandle = mInfo.sensorHandle;
                        e.sensorType = SensorType::LIGHT;
                        e.timestamp = sanitizeBoottimeNs(0, &mLastTimestampNs);
                        e.u.scalar = lux;
                        mLastLux = lux;
                        mFirst = false;
                        mEventCount++;
                        events.push_back(e);
                    }
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(mLock);
            while (mFlushPending > 0) {
                events.push_back(makeFlushCompleteEvent(mInfo.sensorHandle));
                mFlushPending--;
            }
        }

        if (!events.empty()) {
            mCallback->postEvents(events, /*wakeup=*/false);
        }
    }
}

void Isl29125Sensor::dump(std::string* out) const {
    std::lock_guard<std::mutex> lock(mLock);
    *out += StringPrintf(
            "  [%d] %s (%s): enabled=%d periodMs=%.0f lastLux=%.1f events=%llu\n",
            mInfo.sensorHandle, mInfo.name.c_str(), mSysfsDir.c_str(), mEnabled ? 1 : 0,
            static_cast<double>(mPeriodNs) / 1e6, mLastLux,
            static_cast<unsigned long long>(mEventCount));
}

/* =========================== Pa224ProximitySensor =========================== */

Pa224ProximitySensor::Pa224ProximitySensor(int32_t handle, const std::string& sysfsDir, int devNum,
                                           SensorCallback* callback)
    : mSysfsDir(sysfsDir),
      mDevNode(StringPrintf("/dev/iio:device%d", devNum)),
      mCallback(callback) {
    mInfo.sensorHandle = handle;
    mInfo.name = "PA224 Proximity";
    mInfo.vendor = "TXC";
    mInfo.version = 1;
    mInfo.type = SensorType::PROXIMITY;
    mInfo.typeAsString = "";
    mInfo.maxRange = kProxFarCm;
    mInfo.resolution = kProxFarCm;
    mInfo.power = 0.5f;
    mInfo.minDelay = 0;
    mInfo.fifoReservedEventCount = 0;
    mInfo.fifoMaxEventCount = 0;
    mInfo.requiredPermission = "";
    mInfo.maxDelay = 0;
    mInfo.flags = kOnChange | kWakeUp;
}

Pa224ProximitySensor::~Pa224ProximitySensor() {
    mStop = true;
    wake();
    if (mThread.joinable()) mThread.join();
    {
        std::lock_guard<std::mutex> lock(mLock);
        closeEventFdLocked();
    }
    if (mWakeFd >= 0) close(mWakeFd);
}

bool Pa224ProximitySensor::init() {
    if (access((mSysfsDir + "/in_proximity_raw").c_str(), R_OK) != 0) {
        return false;
    }

    writeAttrSilent(mSysfsDir, "current_timestamp_clock", "boottime");

    /* Read kernel-configured threshold defaults if exposed by pa12203001.c. */
    int64_t val = 0;
    if (readInt64(mSysfsDir + "/events/in_proximity_thresh_rising_value", &val) && val > 0 &&
        val < 255) {
        mNearThreshold = static_cast<int>(val);
    }
    if (readInt64(mSysfsDir + "/events/in_proximity_thresh_falling_value", &val) && val >= 0 &&
        val < mNearThreshold) {
        mFarThreshold = static_cast<int>(val);
    }

    /* Optional runtime calibration override properties (also sync kernel IRQ thresholds). */
    const int kernelFar = mFarThreshold;
    int propVal = 0;
    bool nearOverridden = false;
    bool farOverridden = false;
    const std::string nearProp = GetProperty("persist.vendor.sensors.m86.prox_near", "");
    if (!nearProp.empty() && ParseInt(nearProp, &propVal) && propVal > 0 && propVal < 255) {
        mNearThreshold = propVal;
        nearOverridden = true;
    }
    const std::string farProp = GetProperty("persist.vendor.sensors.m86.prox_far", "");
    if (!farProp.empty() && ParseInt(farProp, &propVal) && propVal >= 0 &&
        propVal < mNearThreshold) {
        mFarThreshold = propVal;
        farOverridden = true;
    } else if (nearOverridden && mFarThreshold >= mNearThreshold) {
        mFarThreshold = std::max(0, mNearThreshold - 1);
        farOverridden = true;
    }
    if (nearOverridden || farOverridden) {
        const std::string risingStr = StringPrintf("%d", mNearThreshold);
        const std::string fallingStr = StringPrintf("%d", mFarThreshold);
        /* Respect kernel low < high ordering when updating both thresholds. */
        if (mNearThreshold <= kernelFar) {
            if (farOverridden) {
                writeAttrSilent(mSysfsDir, "events/in_proximity_thresh_falling_value", fallingStr);
            }
            if (nearOverridden) {
                writeAttrSilent(mSysfsDir, "events/in_proximity_thresh_rising_value", risingStr);
            }
        } else {
            if (nearOverridden) {
                writeAttrSilent(mSysfsDir, "events/in_proximity_thresh_rising_value", risingStr);
            }
            if (farOverridden) {
                writeAttrSilent(mSysfsDir, "events/in_proximity_thresh_falling_value", fallingStr);
            }
        }
    }

    /* Discover writable IIO proximity threshold event enable attributes. */
    const std::string eitherAttr = "events/in_proximity_thresh_either_en";
    const std::string risingAttr = "events/in_proximity_thresh_rising_en";
    const std::string fallingAttr = "events/in_proximity_thresh_falling_en";
    if (access((mSysfsDir + "/" + eitherAttr).c_str(), W_OK) == 0) {
        mEventEnableAttrs.push_back(eitherAttr);
    } else {
        if (access((mSysfsDir + "/" + risingAttr).c_str(), W_OK) == 0) {
            mEventEnableAttrs.push_back(risingAttr);
        }
        if (access((mSysfsDir + "/" + fallingAttr).c_str(), W_OK) == 0) {
            mEventEnableAttrs.push_back(fallingAttr);
        }
    }
    mEventCapable = !mEventEnableAttrs.empty() && (access(mDevNode.c_str(), R_OK) == 0);

    mWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (mWakeFd < 0) {
        PLOG(ERROR) << "pa12203001: eventfd failed";
        return false;
    }

    LOG(INFO) << "pa12203001 initialized on " << mSysfsDir << " (mode="
              << (mEventCapable ? "iio-event" : "sysfs-poll") << ", near>=" << mNearThreshold
              << ", far<=" << mFarThreshold << ")";
    mThread = std::thread(&Pa224ProximitySensor::run, this);
    return true;
}

bool Pa224ProximitySensor::setThresholdEventsEnabled(bool enable) const {
    bool allOk = !mEventEnableAttrs.empty();
    for (const auto& attr : mEventEnableAttrs) {
        if (!writeAttrSilent(mSysfsDir, attr, enable ? "1" : "0")) {
            allOk = false;
        }
    }
    return allOk;
}

bool Pa224ProximitySensor::openEventFdLocked() {
    if (!mEventCapable) return false;
    if (mEventFd >= 0) return true;

    const int devFd = open(mDevNode.c_str(), O_RDONLY | O_CLOEXEC);
    if (devFd < 0) {
        PLOG(WARNING) << "pa12203001: cannot open " << mDevNode << "; using sysfs polling";
        return false;
    }

    int evFd = -1;
    if (ioctl(devFd, IIO_GET_EVENT_FD_IOCTL, &evFd) < 0 || evFd < 0) {
        PLOG(WARNING) << "pa12203001: IIO_GET_EVENT_FD_IOCTL failed; using sysfs polling";
        close(devFd);
        return false;
    }

    const int flags = fcntl(evFd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(evFd, F_SETFL, flags | O_NONBLOCK);
    }
    (void)fcntl(evFd, F_SETFD, FD_CLOEXEC);

    if (!setThresholdEventsEnabled(true)) {
        LOG(WARNING) << "pa12203001: failed enabling IIO threshold events; using sysfs polling";
        close(evFd);
        close(devFd);
        return false;
    }

    mDevFd = devFd;
    mEventFd = evFd;
    mUsingEventFd = true;
    return true;
}

void Pa224ProximitySensor::closeEventFdLocked() {
    if (mUsingEventFd) {
        setThresholdEventsEnabled(false);
        mUsingEventFd = false;
    }
    if (mEventFd >= 0) {
        close(mEventFd);
        mEventFd = -1;
    }
    if (mDevFd >= 0) {
        close(mDevFd);
        mDevFd = -1;
    }
}

bool Pa224ProximitySensor::readProximityRaw(int* outRaw) const {
    int64_t val = 0;
    if (!readInt64(mSysfsDir + "/in_proximity_raw", &val)) return false;
    *outRaw = static_cast<int>(val);
    return true;
}

bool Pa224ProximitySensor::classifyNear(int raw, bool currentlyNear) const {
    if (currentlyNear) {
        return raw > mFarThreshold;
    }
    return raw >= mNearThreshold;
}

int64_t Pa224ProximitySensor::monotonicTimestampLocked(int64_t candidateNs) {
    return sanitizeBoottimeNs(candidateNs, &mLastTimestampNs);
}

Result Pa224ProximitySensor::activate(bool enable) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mEnabled == enable) return Result::OK;
        mEnabled = enable;
        mEventDirty = true;
        if (enable) {
            mFirst = true;
        } else {
            mFlushPending = 0;
        }
    }
    wake();
    return Result::OK;
}

Result Pa224ProximitySensor::batch(int64_t samplingPeriodNs) {
    return samplingPeriodNs < 0 ? Result::BAD_VALUE : Result::OK;
}

Result Pa224ProximitySensor::flush() {
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (!mEnabled) return Result::BAD_VALUE;
        mFlushPending++;
    }
    wake();
    return Result::OK;
}

void Pa224ProximitySensor::reset() {
    activate(false);
}

void Pa224ProximitySensor::wake() {
    signalEventFd(mWakeFd);
}

void Pa224ProximitySensor::run() {
    while (!mStop) {
        bool enabled = false;
        bool needInitial = false;
        int evFd = -1;
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mEventDirty) {
                mEventDirty = false;
                if (mEnabled) {
                    if (mEventCapable) openEventFdLocked();
                } else {
                    closeEventFdLocked();
                }
            }
            enabled = mEnabled;
            needInitial = mEnabled && mFirst;
            evFd = mUsingEventFd ? mEventFd : -1;
        }

        /* Android ON_CHANGE/Proximity sensors must report initial state upon activation. */
        if (needInitial) {
            int raw = 0;
            const bool ok = readProximityRaw(&raw);
            std::vector<Event> initEvents;
            {
                std::lock_guard<std::mutex> lock(mLock);
                if (mEnabled && mFirst) {
                    const bool near = ok ? (raw >= mNearThreshold) : false;
                    Event e{};
                    e.sensorHandle = mInfo.sensorHandle;
                    e.sensorType = SensorType::PROXIMITY;
                    e.timestamp = monotonicTimestampLocked(0);
                    e.u.scalar = near ? kProxNearCm : kProxFarCm;
                    mLastRaw = raw;
                    mLastNear = near;
                    mFirst = false;
                    mEventCount++;
                    initEvents.push_back(e);
                }
            }
            if (!initEvents.empty()) {
                mCallback->postEvents(initEvents, /*wakeup=*/true);
            }
        }

        int timeoutMs = -1;
        if (enabled && evFd < 0) {
            timeoutMs = 200; /* 5 Hz polling fallback when kernel lacks IIO threshold events */
        }

        struct pollfd fds[2] = {
                {mWakeFd, POLLIN, 0},
                {evFd, POLLIN, 0},
        };
        const nfds_t nfds = (evFd >= 0) ? 2 : 1;
        const int rc = poll(fds, nfds, timeoutMs);
        if (rc < 0) {
            if (errno != EINTR) {
                PLOG(ERROR) << "pa12203001: poll failed";
                usleep(100000);
            }
            continue;
        }

        if (fds[0].revents & POLLIN) {
            drainEventFd(mWakeFd);
        }

        std::vector<Event> events;
        if (evFd >= 0 && (fds[1].revents & POLLIN)) {
            struct iio_event_data evData{};
            for (;;) {
                const ssize_t n = read(evFd, &evData, sizeof(evData));
                if (n < 0 && errno == EINTR) continue;
                if (n < static_cast<ssize_t>(sizeof(evData))) {
                    if (n < 0 && errno != EAGAIN) PLOG(ERROR) << "pa12203001: event read failed";
                    break;
                }
                if (IIO_EVENT_CODE_EXTRACT_TYPE(evData.id) != IIO_EV_TYPE_THRESH) continue;

                const unsigned dir = IIO_EVENT_CODE_EXTRACT_DIR(evData.id);
                bool near = false;
                int raw = 0;
                if (dir == IIO_EV_DIR_RISING) {
                    near = true;
                } else if (dir == IIO_EV_DIR_FALLING) {
                    near = false;
                } else {
                    if (!readProximityRaw(&raw)) continue;
                    std::lock_guard<std::mutex> lock(mLock);
                    near = classifyNear(raw, mLastNear);
                }

                std::lock_guard<std::mutex> lock(mLock);
                if (!mEnabled) break;
                if (mFirst || near != mLastNear) {
                    Event e{};
                    e.sensorHandle = mInfo.sensorHandle;
                    e.sensorType = SensorType::PROXIMITY;
                    e.timestamp = monotonicTimestampLocked(evData.timestamp);
                    e.u.scalar = near ? kProxNearCm : kProxFarCm;
                    if (raw != 0) mLastRaw = raw;
                    mLastNear = near;
                    mFirst = false;
                    mEventCount++;
                    events.push_back(e);
                }
            }
        } else if (evFd < 0 && enabled && !mStop) {
            /* Polling fallback path (unlocked I2C read). */
            int raw = 0;
            if (readProximityRaw(&raw)) {
                std::lock_guard<std::mutex> lock(mLock);
                if (mEnabled) {
                    const bool near = classifyNear(raw, mLastNear);
                    mLastRaw = raw;
                    if (mFirst || near != mLastNear) {
                        Event e{};
                        e.sensorHandle = mInfo.sensorHandle;
                        e.sensorType = SensorType::PROXIMITY;
                        e.timestamp = monotonicTimestampLocked(0);
                        e.u.scalar = near ? kProxNearCm : kProxFarCm;
                        mLastNear = near;
                        mFirst = false;
                        mEventCount++;
                        events.push_back(e);
                    }
                }
            }
        }

        std::vector<Event> flushEvents;
        {
            std::lock_guard<std::mutex> lock(mLock);
            while (mFlushPending > 0) {
                flushEvents.push_back(makeFlushCompleteEvent(mInfo.sensorHandle));
                mFlushPending--;
            }
        }

        if (!events.empty()) {
            mCallback->postEvents(events, /*wakeup=*/true);
        }
        if (!flushEvents.empty()) {
            mCallback->postEvents(flushEvents, /*wakeup=*/false);
        }
    }
}

void Pa224ProximitySensor::dump(std::string* out) const {
    std::lock_guard<std::mutex> lock(mLock);
    *out += StringPrintf(
            "  [%d] %s (%s): mode=%s enabled=%d near=%d lastRaw=%d thresh=(near>=%d,far<=%d) "
            "events=%llu\n",
            mInfo.sensorHandle, mInfo.name.c_str(), mSysfsDir.c_str(),
            mUsingEventFd ? "iio-event" : "sysfs-poll", mEnabled ? 1 : 0, mLastNear ? 1 : 0,
            mLastRaw, mNearThreshold, mFarThreshold, static_cast<unsigned long long>(mEventCount));
}

/* ================================ IioSubHal ================================= */

IioSubHal::IioSubHal() {
    std::map<std::string, std::pair<std::string, int>> devices;

    /* Give built-in / deferred I2C probes a short window to appear on early boot. */
    for (int tries = 0; tries < 30; tries++) {
        devices.clear();
        std::unique_ptr<DIR, decltype(&closedir)> d(opendir(kIioDevicesDir), closedir);
        while (struct dirent* e = d ? readdir(d.get()) : nullptr) {
            int num = -1;
            if (sscanf(e->d_name, "iio:device%d", &num) != 1) continue;
            const std::string dir = std::string(kIioDevicesDir) + "/" + e->d_name;
            std::string name;
            if (readTrimmed(dir + "/name", &name)) {
                devices[name] = {dir, num};
            }
        }
        if (devices.count("m86-cwmcu") && devices.count("isl29125") &&
            devices.count("pa12203001")) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    int32_t nextHandle = 1;

    if (const auto it = devices.find("m86-cwmcu"); it != devices.end()) {
        auto hub = std::make_unique<CwmcuHub>(it->second.first, it->second.second, this);
        if (hub->init(&nextHandle, &mSensors)) {
            mCwmcuHub = std::move(hub);
        } else {
            LOG(ERROR) << "failed to initialize m86-cwmcu hub on " << it->second.first;
        }
    } else {
        LOG(WARNING) << "IIO device m86-cwmcu not found";
    }

    if (const auto it = devices.find("isl29125"); it != devices.end()) {
        auto light = std::make_unique<Isl29125Sensor>(nextHandle, it->second.first, this);
        if (light->init()) {
            LOG(INFO) << "sensor " << nextHandle << ": " << light->info().name << " on "
                      << it->second.first;
            nextHandle++;
            mSensors.push_back(std::move(light));
        } else {
            LOG(ERROR) << "failed to initialize isl29125 on " << it->second.first;
        }
    } else {
        LOG(WARNING) << "IIO device isl29125 not found";
    }

    if (const auto it = devices.find("pa12203001"); it != devices.end()) {
        auto prox = std::make_unique<Pa224ProximitySensor>(nextHandle, it->second.first,
                                                           it->second.second, this);
        if (prox->init()) {
            LOG(INFO) << "sensor " << nextHandle << ": " << prox->info().name << " on "
                      << it->second.first;
            nextHandle++;
            mSensors.push_back(std::move(prox));
        } else {
            LOG(ERROR) << "failed to initialize pa12203001 on " << it->second.first;
        }
    } else {
        LOG(WARNING) << "IIO device pa12203001 not found";
    }

    LOG(INFO) << "m86-iio sub-HAL registered " << mSensors.size()
              << " sensors (vl6180 laser AF excluded)";
}

SensorEndpoint* IioSubHal::find(int32_t sensorHandle) {
    for (auto& s : mSensors) {
        if (s->info().sensorHandle == sensorHandle) return s.get();
    }
    return nullptr;
}

Return<void> IioSubHal::getSensorsList_2_1(getSensorsList_2_1_cb callback) {
    std::vector<SensorInfo> list;
    list.reserve(mSensors.size());
    for (const auto& s : mSensors) {
        list.push_back(s->info());
    }
    callback(list);
    return Void();
}

Return<Result> IioSubHal::setOperationMode(OperationMode mode) {
    return mode == OperationMode::NORMAL ? Result::OK : Result::BAD_VALUE;
}

Return<Result> IioSubHal::activate(int32_t sensorHandle, bool enabled) {
    SensorEndpoint* s = find(sensorHandle);
    return s ? s->activate(enabled) : Result::BAD_VALUE;
}

Return<Result> IioSubHal::batch(int32_t sensorHandle, int64_t samplingPeriodNs,
                                int64_t /*maxReportLatencyNs*/) {
    SensorEndpoint* s = find(sensorHandle);
    return s ? s->batch(samplingPeriodNs) : Result::BAD_VALUE;
}

Return<Result> IioSubHal::flush(int32_t sensorHandle) {
    SensorEndpoint* s = find(sensorHandle);
    return s ? s->flush() : Result::BAD_VALUE;
}

Return<Result> IioSubHal::injectSensorData_2_1(const Event& /*event*/) {
    return Result::INVALID_OPERATION;
}

Return<void> IioSubHal::registerDirectChannel(const SharedMemInfo& /*mem*/,
                                              registerDirectChannel_cb callback) {
    callback(Result::INVALID_OPERATION, -1);
    return Void();
}

Return<Result> IioSubHal::unregisterDirectChannel(int32_t /*channelHandle*/) {
    return Result::INVALID_OPERATION;
}

Return<void> IioSubHal::configDirectReport(int32_t /*sensorHandle*/, int32_t /*channelHandle*/,
                                           RateLevel /*rate*/, configDirectReport_cb callback) {
    callback(Result::INVALID_OPERATION, 0);
    return Void();
}

Return<void> IioSubHal::debug(const hidl_handle& fd, const hidl_vec<hidl_string>& /*args*/) {
    if (fd.getNativeHandle() == nullptr || fd->numFds < 1) return Void();
    std::string out = "m86-iio sensors sub-HAL:\n";
    for (const auto& s : mSensors) {
        s->dump(&out);
    }
    android::base::WriteStringToFd(out, fd->data[0]);
    return Void();
}

Return<Result> IioSubHal::initialize(const sp<IHalProxyCallback>& halProxyCallback) {
    for (auto& s : mSensors) {
        s->reset();
    }
    std::lock_guard<std::mutex> lock(mCallbackLock);
    mCallback = halProxyCallback;
    return Result::OK;
}

void IioSubHal::postEvents(const std::vector<Event>& events, bool wakeup) {
    sp<IHalProxyCallback> callback;
    {
        std::lock_guard<std::mutex> lock(mCallbackLock);
        callback = mCallback;
    }
    if (callback == nullptr) return;
    callback->postEvents(events, callback->createScopedWakelock(wakeup));
}

}  // namespace m86
}  // namespace implementation
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android

using ::android::hardware::sensors::V2_1::implementation::ISensorsSubHal;

extern "C" __attribute__((visibility("default"))) ISensorsSubHal* sensorsHalGetSubHal_2_1(
        uint32_t* version) {
    static ::android::hardware::sensors::V2_1::implementation::m86::IioSubHal subHal;
    *version = SUB_HAL_2_1_VERSION;
    return &subHal;
}
