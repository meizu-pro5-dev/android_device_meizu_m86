/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <V2_1/SubHal.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace implementation {
namespace m86 {

using ::android::sp;
using ::android::hardware::hidl_handle;
using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hardware::Void;
using V1_0::OperationMode;
using V1_0::RateLevel;
using V1_0::Result;
using V1_0::SharedMemInfo;

class SensorCallback {
  public:
    virtual ~SensorCallback() = default;
    virtual void postEvents(const std::vector<Event>& events, bool wakeup) = 0;
};

/* Base interface for any sensor exposed by the m86 IIO sub-HAL. */
class SensorEndpoint {
  public:
    virtual ~SensorEndpoint() = default;
    virtual const SensorInfo& info() const = 0;
    virtual Result activate(bool enable) = 0;
    virtual Result batch(int64_t samplingPeriodNs) = 0;
    virtual Result flush() = 0;
    virtual void reset() = 0;
    virtual void dump(std::string* out) const = 0;
};

/* One IIO scan element parsed from scan_elements/<name>_{index,type}. */
struct IioScanChannel {
    std::string name;
    unsigned index = 0;
    bool isSigned = false;
    bool bigEndian = false;
    unsigned bits = 0;
    unsigned storageBits = 0;
    unsigned shift = 0;
    unsigned repeat = 1;
    size_t offset = 0;

    size_t bytes() const { return (storageBits / 8) * repeat; }
    int64_t extractRaw(const uint8_t* record, unsigned element = 0) const;
};

/*
 * Shared controller for the Meizu PRO 5 STM32/CyWee CWMCU SensorHub
 * (/sys/bus/iio/devices/iio:deviceX, name = "m86-cwmcu").
 *
 * A single IIO device exposes Accel, Gyro, Mag, and Step Counter. This hub
 * serializes access to /dev/iio:deviceX and buffer/enable across all four
 * logical Android sensors, supporting both IIO kfifo streaming (when the
 * kernel driver exports buffer/enable + scan_elements) and clean sysfs polling
 * fallback (powering down completely when all sensors are inactive).
 */
class CwmcuHub {
  public:
    enum Slot : size_t {
        kAccel = 0,
        kGyro = 1,
        kMagn = 2,
        kStepCounter = 3,
        kStepDetector = 4,
        kSignificantMotion = 5,
        kSlotCount = 6,
    };

    CwmcuHub(const std::string& sysfsDir, int devNum, SensorCallback* callback);
    ~CwmcuHub();

    bool init(int32_t* nextHandle, std::vector<std::unique_ptr<SensorEndpoint>>* outSensors);

    Result activate(Slot slot, bool enable);
    Result batch(Slot slot, int64_t samplingPeriodNs);
    Result flush(Slot slot);
    void reset(Slot slot);
    void dumpSlot(Slot slot, std::string* out) const;

    const SensorInfo& slotInfo(Slot slot) const { return mSlots[slot].info; }

  private:
    struct SlotState {
        SensorInfo info;
        bool present = false;
        bool enabled = false;
        int64_t periodNs = 200000000LL; /* 5 Hz default */
        int64_t lastEmitNs = 0;
        int64_t lastTimestampNs = 0;
        unsigned flushPending = 0;
        bool first = true;
        uint64_t lastSteps = 0;
        uint64_t eventCount = 0;
        double scale = 1e-6;
        std::array<float, 3> lastVec{{0.0f, 0.0f, 0.0f}};
    };

    bool probeScanElements();
    void loadMountMatrix();
    void loadAvailableRates();
    bool reconfigureBufferLocked();
    void disableBufferLocked();
    bool openSmdEventFdLocked();
    void closeSmdEventFdLocked();
    void applySamplingRateLocked();
    void writeRateAttr(const std::string& attr, int64_t periodNs) const;
    bool isBufferedSlot(Slot slot) const;
    int64_t monotonicTimestampLocked(Slot slot, int64_t candidateNs);
    void applyMountMatrix(double sx, double sy, double sz, float* ox, float* oy, float* oz) const;
    void wake();
    void run();
    void readBufferRecords(int fd, std::vector<uint8_t>* buf, std::vector<Event>* outEvents);
    void pollSysfsDue(int64_t nowNs, bool stepsOnly, std::vector<Event>* outEvents);
    bool readVec3Sysfs(const char* prefix, double scale, double unitMul, float* ox, float* oy,
                       float* oz) const;
    bool readStepsSysfs(uint64_t* outSteps) const;
    int computePollTimeoutMsLocked(int64_t nowNs, bool stepsOnly) const;

    const std::string mSysfsDir;
    const std::string mDevNode;
    SensorCallback* const mCallback;

    std::array<SlotState, kSlotCount> mSlots;
    std::array<double, 9> mMountMatrix{{1, 0, 0, 0, 1, 0, 0, 0, 1}};
    std::vector<double> mAvailRatesHz;
    std::string mRateAttr;
    bool mHasBuffer = false;
    bool mBufferActive = false;
    bool mBufferDirty = false;
    bool mRateDirty = false;
    bool mSmdCapable = false;
    bool mSmdDirty = false;
    std::array<std::string, kSlotCount> mSlotRateAttr;

    std::vector<IioScanChannel> mAllScanChannels;
    std::vector<IioScanChannel> mActiveScanChannels;
    IioScanChannel mTimestampChannel;
    bool mHasTimestampChannel = false;
    size_t mRecordSize = 0;

    mutable std::mutex mLock;
    int mDevFd = -1;
    int mSmdDevFd = -1;
    int mSmdEventFd = -1;
    int mWakeFd = -1;
    std::atomic<bool> mStop{false};
    std::thread mThread;
};

/*
 * Intersil ISL29125 Ambient Light Sensor (name = "isl29125").
 *
 * Uses single-shot sysfs reads of in_illuminance_input (already front-glass
 * compensated in-kernel by isl29125.c) only while active so the IC stays in
 * hardware auto power-down whenever inactive.
 */
class Isl29125Sensor : public SensorEndpoint {
  public:
    Isl29125Sensor(int32_t handle, const std::string& sysfsDir, SensorCallback* callback);
    ~Isl29125Sensor() override;

    bool init();
    const SensorInfo& info() const override { return mInfo; }
    Result activate(bool enable) override;
    Result batch(int64_t samplingPeriodNs) override;
    Result flush() override;
    void reset() override;
    void dump(std::string* out) const override;

  private:
    void wake();
    void run();

    const std::string mSysfsDir;
    SensorCallback* const mCallback;
    SensorInfo mInfo;

    mutable std::mutex mLock;
    bool mEnabled = false;
    bool mFirst = true;
    int64_t mPeriodNs = 1000000000LL; /* 1 Hz */
    int64_t mLastTimestampNs = 0;
    float mLastLux = -1.0f;
    unsigned mFlushPending = 0;
    uint64_t mEventCount = 0;

    int mWakeFd = -1;
    std::atomic<bool> mStop{false};
    std::thread mThread;
};

/*
 * TXC PA224 / PA12203001 Wake-up Proximity Sensor (name = "pa12203001").
 *
 * Reports binary distance (0.0f near / 5.0f far) with WAKE_UP | ON_CHANGE_MODE.
 * Uses kernel IIO threshold events via IIO_GET_EVENT_FD_IOCTL when the driver
 * exposes events/in_proximity_thresh_*_en and /dev/iio:deviceN, with clean
 * sysfs polling fallback on in_proximity_raw otherwise.
 */
class Pa224ProximitySensor : public SensorEndpoint {
  public:
    Pa224ProximitySensor(int32_t handle, const std::string& sysfsDir, int devNum,
                         SensorCallback* callback);
    ~Pa224ProximitySensor() override;

    bool init();
    const SensorInfo& info() const override { return mInfo; }
    Result activate(bool enable) override;
    Result batch(int64_t samplingPeriodNs) override;
    Result flush() override;
    void reset() override;
    void dump(std::string* out) const override;

  private:
    bool openEventFdLocked();
    void closeEventFdLocked();
    bool setThresholdEventsEnabled(bool enable) const;
    bool readProximityRaw(int* outRaw) const;
    bool classifyNear(int raw, bool currentlyNear) const;
    int64_t monotonicTimestampLocked(int64_t candidateNs);
    void wake();
    void run();

    const std::string mSysfsDir;
    const std::string mDevNode;
    SensorCallback* const mCallback;
    SensorInfo mInfo;

    std::vector<std::string> mEventEnableAttrs;
    bool mEventCapable = false;
    bool mUsingEventFd = false;
    int mNearThreshold = 80;
    int mFarThreshold = 50;

    mutable std::mutex mLock;
    bool mEnabled = false;
    bool mEventDirty = false;
    bool mFirst = true;
    bool mLastNear = false;
    int mLastRaw = 0;
    int64_t mLastTimestampNs = 0;
    unsigned mFlushPending = 0;
    uint64_t mEventCount = 0;

    int mDevFd = -1;
    int mEventFd = -1;
    int mWakeFd = -1;
    std::atomic<bool> mStop{false};
    std::thread mThread;
};

class IioSubHal : public ISensorsSubHal, public SensorCallback {
  public:
    IioSubHal();

    Return<void> getSensorsList_2_1(getSensorsList_2_1_cb callback) override;
    Return<Result> setOperationMode(OperationMode mode) override;
    Return<Result> activate(int32_t sensorHandle, bool enabled) override;
    Return<Result> batch(int32_t sensorHandle, int64_t samplingPeriodNs,
                         int64_t maxReportLatencyNs) override;
    Return<Result> flush(int32_t sensorHandle) override;
    Return<Result> injectSensorData_2_1(const Event& event) override;
    Return<void> registerDirectChannel(const SharedMemInfo& mem,
                                       registerDirectChannel_cb callback) override;
    Return<Result> unregisterDirectChannel(int32_t channelHandle) override;
    Return<void> configDirectReport(int32_t sensorHandle, int32_t channelHandle, RateLevel rate,
                                    configDirectReport_cb callback) override;
    Return<void> debug(const hidl_handle& fd, const hidl_vec<hidl_string>& args) override;
    const std::string getName() override { return "m86-iio"; }
    Return<Result> initialize(const sp<IHalProxyCallback>& halProxyCallback) override;

    void postEvents(const std::vector<Event>& events, bool wakeup) override;

  private:
    SensorEndpoint* find(int32_t sensorHandle);

    std::unique_ptr<CwmcuHub> mCwmcuHub;
    std::vector<std::unique_ptr<SensorEndpoint>> mSensors;
    std::mutex mCallbackLock;
    sp<IHalProxyCallback> mCallback;
};

}  // namespace m86
}  // namespace implementation
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android
