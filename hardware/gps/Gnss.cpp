/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL android.hardware.gnss IGnss V4 HAL bridging Android 17
 * LocationManagerService to Flyme 8.0.5.0A Broadcom BCM47531 gps.default.so.
 */

#define LOG_TAG "m86-gnss-hal"

#include "Gnss.h"

#include <android/binder_status.h>
#include <dlfcn.h>
#include <log/log.h>
#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace aidl::android::hardware::gnss {

using ndk::ScopedAStatus;
using ndk::SharedRefBase;
using namespace m86::gps::legacy;

namespace {

constexpr const char* kLegacyGpsLibPath = "/vendor/lib64/hw/gps.default.so";

int64_t getBoottimeNs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
}

GnssConstellationType mapLegacyConstellation(uint8_t c) {
    switch (c) {
        case kGnssConstellationGps:
            return GnssConstellationType::GPS;
        case kGnssConstellationSbas:
            return GnssConstellationType::SBAS;
        case kGnssConstellationGlonass:
            return GnssConstellationType::GLONASS;
        case kGnssConstellationQzss:
            return GnssConstellationType::QZSS;
        case kGnssConstellationBeidou:
            return GnssConstellationType::BEIDOU;
        case kGnssConstellationGalileo:
            return GnssConstellationType::GALILEO;
        default:
            return GnssConstellationType::UNKNOWN;
    }
}

void mapLegacyPrn(int prn, GnssConstellationType* outConstellation, int32_t* outSvid) {
    if (prn >= 1 && prn <= 32) {
        *outConstellation = GnssConstellationType::GPS;
        *outSvid = prn;
    } else if (prn >= 33 && prn <= 64) {
        *outConstellation = GnssConstellationType::SBAS;
        *outSvid = prn + 87;
    } else if (prn >= 65 && prn <= 96) {
        *outConstellation = GnssConstellationType::GLONASS;
        *outSvid = prn - 64;
    } else if (prn >= 120 && prn <= 158) {
        *outConstellation = GnssConstellationType::SBAS;
        *outSvid = prn;
    } else if (prn >= 193 && prn <= 200) {
        *outConstellation = GnssConstellationType::QZSS;
        *outSvid = prn;
    } else if (prn >= 201 && prn <= 237) {
        *outConstellation = GnssConstellationType::BEIDOU;
        *outSvid = prn - 200;
    } else if (prn >= 301 && prn <= 336) {
        *outConstellation = GnssConstellationType::GALILEO;
        *outSvid = prn - 300;
    } else {
        *outConstellation = GnssConstellationType::UNKNOWN;
        *outSvid = prn;
    }
}

int64_t defaultL1CarrierHz(GnssConstellationType c) {
    switch (c) {
        case GnssConstellationType::GPS:
        case GnssConstellationType::SBAS:
        case GnssConstellationType::QZSS:
        case GnssConstellationType::GALILEO:
            return 1575420000LL;
        case GnssConstellationType::BEIDOU:
            return 1561098000LL;
        default:
            return 0;
    }
}

IGnssCallback::GnssStatusValue mapLegacyStatus(uint16_t status) {
    switch (status) {
        case kGpsStatusSessionBegin:
            return IGnssCallback::GnssStatusValue::SESSION_BEGIN;
        case kGpsStatusSessionEnd:
            return IGnssCallback::GnssStatusValue::SESSION_END;
        case kGpsStatusEngineOn:
            return IGnssCallback::GnssStatusValue::ENGINE_ON;
        case kGpsStatusEngineOff:
            return IGnssCallback::GnssStatusValue::ENGINE_OFF;
        default:
            return IGnssCallback::GnssStatusValue::NONE;
    }
}

struct LegacyThreadStart {
    std::string name;
    void (*start)(void*);
    void* arg;
};

void* legacyThreadEntry(void* raw) {
    std::unique_ptr<LegacyThreadStart> args(static_cast<LegacyThreadStart*>(raw));
    if (!args->name.empty()) {
        std::string truncated = args->name.substr(0, 15);
        pthread_setname_np(pthread_self(), truncated.c_str());
    }
    if (args->start != nullptr) {
        args->start(args->arg);
    }
    return nullptr;
}

}  // namespace

std::atomic<Gnss*> Gnss::sInstance{nullptr};

Gnss::Gnss() {
    mLegacyCallbacks.size = sizeof(LegacyGpsCallbacks);
    mLegacyCallbacks.location_cb = &Gnss::onLegacyLocation;
    mLegacyCallbacks.status_cb = &Gnss::onLegacyStatus;
    mLegacyCallbacks.sv_status_cb = &Gnss::onLegacySvStatus;
    mLegacyCallbacks.nmea_cb = &Gnss::onLegacyNmea;
    mLegacyCallbacks.set_capabilities_cb = &Gnss::onLegacyCapabilities;
    mLegacyCallbacks.acquire_wakelock_cb = &Gnss::onLegacyAcquireWakelock;
    mLegacyCallbacks.release_wakelock_cb = &Gnss::onLegacyReleaseWakelock;
    mLegacyCallbacks.create_thread_cb = &Gnss::createLegacyThread;
    mLegacyCallbacks.request_utc_time_cb = &Gnss::onLegacyRequestUtcTime;
    mLegacyCallbacks.set_system_info_cb = &Gnss::onLegacySystemInfo;
    mLegacyCallbacks.gnss_sv_status_cb = &Gnss::onLegacyGnssSvStatus;

    sInstance.store(this, std::memory_order_release);

    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureLegacyLoadedLocked();
}

Gnss::~Gnss() {
    stop();

    Gnss* expected = this;
    sInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);

    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mLegacyInitialized && mGpsInterface != nullptr && mGpsInterface->cleanup != nullptr) {
        mGpsInterface->cleanup();
        mLegacyInitialized = false;
    }
    if (mGpsDevice != nullptr && mGpsDevice->common.close != nullptr) {
        mGpsDevice->common.close(&mGpsDevice->common);
        mGpsDevice = nullptr;
    }
    mGpsInterface = nullptr;
    if (mLibHandle != nullptr) {
        dlclose(mLibHandle);
        mLibHandle = nullptr;
    }
}

pthread_t Gnss::createLegacyThread(const char* name, void (*start)(void*), void* arg) {
    pthread_t tid = 0;
    auto* payload = new LegacyThreadStart{name ? name : "m86_gps", start, arg};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, &legacyThreadEntry, payload);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        ALOGE("pthread_create(%s) failed: %d", payload->name.c_str(), rc);
        delete payload;
        return 0;
    }
    return tid;
}

bool Gnss::ensureLegacyLoadedLocked() {
    if (mGpsInterface != nullptr) {
        return true;
    }

    if (mLibHandle == nullptr) {
        mLibHandle = dlopen(kLegacyGpsLibPath, RTLD_NOW | RTLD_LOCAL);
        if (mLibHandle == nullptr) {
            ALOGE("dlopen(%s) failed: %s", kLegacyGpsLibPath, dlerror());
            return false;
        }
        ALOGI("Loaded legacy GPS HAL: %s", kLegacyGpsLibPath);
    }

    // Standard HAL entry: HMI -> methods->open("gps") -> get_gps_interface().
    auto* hmi = reinterpret_cast<const LegacyHwModule*>(dlsym(mLibHandle, "HMI"));
    if (hmi != nullptr && hmi->tag == kHwModuleTag && hmi->methods != nullptr &&
        hmi->methods->open != nullptr) {
        LegacyHwDevice* rawDev = nullptr;
        int rc = hmi->methods->open(hmi, kGpsHardwareModuleId, &rawDev);
        if (rc == 0 && rawDev != nullptr) {
            mGpsDevice = reinterpret_cast<LegacyGpsDevice*>(rawDev);
            if (mGpsDevice->get_gps_interface != nullptr) {
                mGpsInterface = mGpsDevice->get_gps_interface(mGpsDevice);
            }
        } else {
            ALOGW("HMI->methods->open(gps) failed rc=%d; trying direct fallback", rc);
        }
    }

    if (mGpsInterface == nullptr) {
        using GetIfaceFn = const LegacyGpsInterface* (*)();
        auto getIface = reinterpret_cast<GetIfaceFn>(
                dlsym(mLibHandle, "gps_get_hardware_interface"));
        if (getIface != nullptr) {
            mGpsInterface = getIface();
        }
    }

    if (mGpsInterface == nullptr) {
        ALOGE("Failed to obtain LegacyGpsInterface from %s", kLegacyGpsLibPath);
        return false;
    }

    ALOGI("Legacy GpsInterface ready (size=%zu)", mGpsInterface->size);
    return true;
}

bool Gnss::ensureLegacyInitializedLocked() {
    if (!ensureLegacyLoadedLocked()) {
        return false;
    }
    if (mLegacyInitialized) {
        return true;
    }
    if (mGpsInterface->init == nullptr) {
        ALOGE("Legacy GpsInterface::init is null");
        return false;
    }
    int rc = mGpsInterface->init(&mLegacyCallbacks);
    if (rc != 0) {
        ALOGE("Legacy GpsInterface::init failed: rc=%d", rc);
        return false;
    }
    mLegacyInitialized = true;
    ALOGI("Legacy GpsInterface initialized");
    return true;
}

std::shared_ptr<IGnssCallback> Gnss::getCallback() const {
    std::lock_guard<std::mutex> lock(mCallbackMutex);
    return mCallback;
}

bool Gnss::getLastLocation(GnssLocation* outLocation, int64_t* outBoottimeNs) const {
    std::lock_guard<std::mutex> lock(mCallbackMutex);
    if (!mHasLastLocation) {
        return false;
    }
    if (outLocation != nullptr) *outLocation = mLastLocation;
    if (outBoottimeNs != nullptr) *outBoottimeNs = mLastLocationBoottimeNs;
    return true;
}

void Gnss::reportCapabilities(uint32_t legacyCaps) {
    auto cb = getCallback();
    if (cb == nullptr) return;

    int32_t caps = IGnssCallback::CAPABILITY_SCHEDULING |
                   IGnssCallback::CAPABILITY_SINGLE_SHOT |
                   IGnssCallback::CAPABILITY_ON_DEMAND_TIME |
                   IGnssCallback::CAPABILITY_SATELLITE_BLOCKLIST;
    if (legacyCaps & kGpsCapabilityMsb) {
        caps |= IGnssCallback::CAPABILITY_MSB;
    }
    if (legacyCaps & kGpsCapabilityMsa) {
        caps |= IGnssCallback::CAPABILITY_MSA;
    }
    auto status = cb->gnssSetCapabilitiesCb(caps);
    if (!status.isOk()) {
        ALOGW("gnssSetCapabilitiesCb failed: %s", status.getDescription().c_str());
    }
}

void Gnss::reportSystemInfo(uint16_t yearOfHw) {
    auto cb = getCallback();
    if (cb == nullptr) return;

    IGnssCallback::GnssSystemInfo info{};
    info.yearOfHw = (yearOfHw >= 2015) ? static_cast<int32_t>(yearOfHw) : 2015;
    info.name = "Broadcom BCM47531 (m86 AIDL V4)";
    auto status = cb->gnssSetSystemInfoCb(info);
    if (!status.isOk()) {
        ALOGW("gnssSetSystemInfoCb failed: %s", status.getDescription().c_str());
    }
}

void Gnss::reportSignalTypeCapabilities() {
    auto cb = getCallback();
    if (cb == nullptr) return;

    std::vector<GnssSignalType> signals = {
            {GnssConstellationType::GPS, 1575420000.0, GnssSignalType::CODE_TYPE_C},
            {GnssConstellationType::SBAS, 1575420000.0, GnssSignalType::CODE_TYPE_C},
            {GnssConstellationType::GLONASS, 1602000000.0, GnssSignalType::CODE_TYPE_C},
            {GnssConstellationType::QZSS, 1575420000.0, GnssSignalType::CODE_TYPE_C},
            {GnssConstellationType::BEIDOU, 1561098000.0, GnssSignalType::CODE_TYPE_I},
            {GnssConstellationType::GALILEO, 1575420000.0, GnssSignalType::CODE_TYPE_C},
    };
    auto status = cb->gnssSetSignalTypeCapabilitiesCb(signals);
    if (!status.isOk()) {
        ALOGW("gnssSetSignalTypeCapabilitiesCb failed: %s", status.getDescription().c_str());
    }
}

// ---- IGnss AIDL methods ----

ScopedAStatus Gnss::setCallback(const std::shared_ptr<IGnssCallback>& callback) {
    if (callback == nullptr) {
        return ScopedAStatus::fromServiceSpecificError(ERROR_INVALID_ARGUMENT);
    }

    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = callback;
    }

    {
        std::lock_guard<std::mutex> lock(mHalMutex);
        if (!ensureLegacyInitializedLocked()) {
            ALOGE("setCallback: legacy gps.default.so failed to initialize");
            return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
        }
    }

    reportCapabilities(kGpsCapabilityScheduling | kGpsCapabilityMsb | kGpsCapabilityMsa |
                       kGpsCapabilitySingleShot | kGpsCapabilityOnDemandTime);
    reportSystemInfo(2015);
    reportSignalTypeCapabilities();
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::close() {
    ALOGI("close()");
    mSvStatusActive.store(false, std::memory_order_release);
    mNmeaActive.store(false, std::memory_order_release);
    stop();

    {
        std::lock_guard<std::mutex> lock(mHalMutex);
        if (mLegacyInitialized && mGpsInterface != nullptr && mGpsInterface->cleanup != nullptr) {
            mGpsInterface->cleanup();
            mLegacyInitialized = false;
        }
        if (mPsds != nullptr) {
            mPsds->resetInitState();
        }
        if (mAGnss != nullptr) {
            mAGnss->resetInitState();
        }
        if (mAGnssRil != nullptr) {
            mAGnssRil->resetInitState();
        }
    }

    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = nullptr;
    }
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::start() {
    ALOGI("start()");
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (!ensureLegacyInitializedLocked() || mGpsInterface->start == nullptr) {
        return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
    }
    int rc = mGpsInterface->start();
    if (rc != 0) {
        ALOGE("Legacy start() failed: rc=%d", rc);
        return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
    }
    mIsActive.store(true, std::memory_order_release);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::stop() {
    ALOGI("stop()");
    std::lock_guard<std::mutex> lock(mHalMutex);
    mIsActive.store(false, std::memory_order_release);
    if (!mLegacyInitialized || mGpsInterface == nullptr || mGpsInterface->stop == nullptr) {
        return ScopedAStatus::ok();
    }
    int rc = mGpsInterface->stop();
    if (rc != 0) {
        ALOGW("Legacy stop() returned rc=%d", rc);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::injectTime(int64_t timeMs, int64_t timeReferenceMs, int32_t uncertaintyMs) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (!mLegacyInitialized || mGpsInterface == nullptr || mGpsInterface->inject_time == nullptr) {
        return ScopedAStatus::ok();
    }
    int rc = mGpsInterface->inject_time(timeMs, timeReferenceMs, uncertaintyMs);
    if (rc != 0) {
        ALOGW("Legacy inject_time failed: rc=%d", rc);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::injectLocation(const GnssLocation& location) {
    if ((location.gnssLocationFlags & GnssLocation::HAS_LAT_LONG) == 0) {
        return ScopedAStatus::ok();
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (!mLegacyInitialized || mGpsInterface == nullptr ||
        mGpsInterface->inject_location == nullptr) {
        return ScopedAStatus::ok();
    }
    float accuracy = (location.gnssLocationFlags & GnssLocation::HAS_HORIZONTAL_ACCURACY)
                             ? static_cast<float>(location.horizontalAccuracyMeters)
                             : 0.0f;
    mGpsInterface->inject_location(location.latitudeDegrees, location.longitudeDegrees, accuracy);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::injectBestLocation(const GnssLocation& location) {
    return injectLocation(location);
}

ScopedAStatus Gnss::deleteAidingData(GnssAidingData aidingDataFlags) {
    ALOGI("deleteAidingData(flags=0x%04x)", static_cast<uint32_t>(aidingDataFlags));
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (!mLegacyInitialized || mGpsInterface == nullptr ||
        mGpsInterface->delete_aiding_data == nullptr) {
        return ScopedAStatus::ok();
    }
    mGpsInterface->delete_aiding_data(static_cast<uint16_t>(aidingDataFlags));
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::setPositionMode(const PositionModeOptions& options) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (!ensureLegacyInitializedLocked() || mGpsInterface->set_position_mode == nullptr) {
        return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
    }
    uint32_t mode = static_cast<uint32_t>(options.mode);
    uint32_t recurrence = static_cast<uint32_t>(options.recurrence);
    uint32_t minInterval =
            (options.minIntervalMs > 0) ? static_cast<uint32_t>(options.minIntervalMs) : 0u;
    uint32_t prefAccuracy = (options.preferredAccuracyMeters > 0)
                                    ? static_cast<uint32_t>(options.preferredAccuracyMeters)
                                    : 0u;
    uint32_t prefTime =
            (options.preferredTimeMs > 0) ? static_cast<uint32_t>(options.preferredTimeMs) : 0u;

    int rc = mGpsInterface->set_position_mode(mode, recurrence, minInterval, prefAccuracy,
                                              prefTime);
    if (rc != 0) {
        ALOGW("Legacy set_position_mode(mode=%u, rec=%u, minInt=%u) returned rc=%d", mode,
              recurrence, minInterval, rc);
        return ScopedAStatus::fromServiceSpecificError(ERROR_GENERIC);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::startSvStatus() {
    mSvStatusActive.store(true, std::memory_order_release);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::stopSvStatus() {
    mSvStatusActive.store(false, std::memory_order_release);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::startNmea() {
    mNmeaActive.store(true, std::memory_order_release);
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::stopNmea() {
    mNmeaActive.store(false, std::memory_order_release);
    return ScopedAStatus::ok();
}

// ---- IGnss Extension Getters ----

ScopedAStatus Gnss::getExtensionPsds(std::shared_ptr<IGnssPsds>* iGnssPsds) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureLegacyInitializedLocked();
    if (mPsds == nullptr) {
        const LegacyGpsXtraInterface* xtra = nullptr;
        if (mGpsInterface != nullptr && mGpsInterface->get_extension != nullptr) {
            xtra = reinterpret_cast<const LegacyGpsXtraInterface*>(
                    mGpsInterface->get_extension(kGpsXtraInterface));
        }
        if (xtra != nullptr) {
            mPsds = SharedRefBase::make<GnssPsds>(xtra);
        }
    }
    *iGnssPsds = mPsds;
    if (mPsds == nullptr) {
        return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssConfiguration(
        std::shared_ptr<IGnssConfiguration>* iGnssConfiguration) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureLegacyInitializedLocked();
    if (mConfiguration == nullptr) {
        const LegacyGnssConfigurationInterface* cfg = nullptr;
        if (mGpsInterface != nullptr && mGpsInterface->get_extension != nullptr) {
            cfg = reinterpret_cast<const LegacyGnssConfigurationInterface*>(
                    mGpsInterface->get_extension(kGnssConfigurationInterface));
        }
        mConfiguration = SharedRefBase::make<GnssConfiguration>(cfg);
        std::lock_guard<std::mutex> cbLock(mCallbackMutex);
        mConfigurationForCallbacks = mConfiguration;
    }
    *iGnssConfiguration = mConfiguration;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssMeasurement(
        std::shared_ptr<IGnssMeasurementInterface>* iGnssMeasurement) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mMeasurement == nullptr) {
        mMeasurement = SharedRefBase::make<GnssMeasurementInterface>();
    }
    *iGnssMeasurement = mMeasurement;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssPowerIndication(
        std::shared_ptr<IGnssPowerIndication>* iGnssPowerIndication) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mPowerIndication == nullptr) {
        mPowerIndication = SharedRefBase::make<GnssPowerIndication>();
    }
    *iGnssPowerIndication = mPowerIndication;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssBatching(std::shared_ptr<IGnssBatching>* iGnssBatching) {
    *iGnssBatching = nullptr;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Gnss::getExtensionGnssGeofence(std::shared_ptr<IGnssGeofence>* iGnssGeofence) {
    *iGnssGeofence = nullptr;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Gnss::getExtensionGnssNavigationMessage(
        std::shared_ptr<IGnssNavigationMessageInterface>* iGnssNavigationMessage) {
    *iGnssNavigationMessage = nullptr;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ScopedAStatus Gnss::getExtensionAGnss(std::shared_ptr<IAGnss>* iAGnss) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureLegacyInitializedLocked();
    if (mAGnss == nullptr) {
        const LegacyAGpsInterface* agps = nullptr;
        if (mGpsInterface != nullptr && mGpsInterface->get_extension != nullptr) {
            agps = reinterpret_cast<const LegacyAGpsInterface*>(
                    mGpsInterface->get_extension(kAGpsInterface));
        }
        mAGnss = SharedRefBase::make<AGnss>(agps);
    }
    *iAGnss = mAGnss;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionAGnssRil(std::shared_ptr<IAGnssRil>* iAGnssRil) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureLegacyInitializedLocked();
    if (mAGnssRil == nullptr) {
        const LegacyAGpsRilInterface* ril = nullptr;
        if (mGpsInterface != nullptr && mGpsInterface->get_extension != nullptr) {
            ril = reinterpret_cast<const LegacyAGpsRilInterface*>(
                    mGpsInterface->get_extension(kAGpsRilInterface));
        }
        mAGnssRil = SharedRefBase::make<AGnssRil>(ril);
    }
    *iAGnssRil = mAGnssRil;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssDebug(std::shared_ptr<IGnssDebug>* iGnssDebug) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mDebug == nullptr) {
        mDebug = SharedRefBase::make<GnssDebug>(this);
    }
    *iGnssDebug = mDebug;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssVisibilityControl(
        std::shared_ptr<visibility_control::IGnssVisibilityControl>* iGnssVisibilityControl) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mVisibilityControl == nullptr) {
        mVisibilityControl = SharedRefBase::make<GnssVisibilityControl>();
    }
    *iGnssVisibilityControl = mVisibilityControl;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionGnssAntennaInfo(
        std::shared_ptr<IGnssAntennaInfo>* iGnssAntennaInfo) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    if (mAntennaInfo == nullptr) {
        mAntennaInfo = SharedRefBase::make<GnssAntennaInfo>();
    }
    *iGnssAntennaInfo = mAntennaInfo;
    return ScopedAStatus::ok();
}

ScopedAStatus Gnss::getExtensionMeasurementCorrections(
        std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>*
                iMeasurementCorrections) {
    *iMeasurementCorrections = nullptr;
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

// ---- Legacy C -> AIDL Callback Translation ----

void Gnss::onLegacyLocation(LegacyGpsLocation* location) {
    if (location == nullptr) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->handleLocation(*location);
    }
}

void Gnss::onLegacyStatus(LegacyGpsStatus* status) {
    if (status == nullptr) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->handleStatus(status->status);
    }
}

void Gnss::onLegacySvStatus(LegacyGpsSvStatus* svStatus) {
    if (svStatus == nullptr) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->handleLegacySvStatus(*svStatus);
    }
}

void Gnss::onLegacyGnssSvStatus(LegacyGnssSvStatus* svStatus) {
    if (svStatus == nullptr) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->handleGnssSvStatus(*svStatus);
    }
}

void Gnss::onLegacyNmea(int64_t timestamp, const char* nmea, int length) {
    if (nmea == nullptr || length <= 0) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->handleNmea(timestamp, nmea, length);
    }
}

void Gnss::onLegacyCapabilities(uint32_t capabilities) {
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->reportCapabilities(capabilities);
    }
}

void Gnss::onLegacyAcquireWakelock() {
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        if (auto cb = self->getCallback()) {
            cb->gnssAcquireWakelockCb();
        }
    }
}

void Gnss::onLegacyReleaseWakelock() {
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        if (auto cb = self->getCallback()) {
            cb->gnssReleaseWakelockCb();
        }
    }
}

void Gnss::onLegacyRequestUtcTime() {
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        if (auto cb = self->getCallback()) {
            cb->gnssRequestTimeCb();
        }
    }
}

void Gnss::onLegacySystemInfo(const LegacyGnssSystemInfo* info) {
    if (info == nullptr) return;
    if (Gnss* self = sInstance.load(std::memory_order_acquire)) {
        self->reportSystemInfo(info->year_of_hw);
    }
}

void Gnss::handleLocation(const LegacyGpsLocation& loc) {
    int64_t boottimeNs = getBoottimeNs();

    GnssLocation aidlLoc{};
    int32_t flags = 0;
    if (loc.flags & kGpsLocationHasLatLong) {
        flags |= GnssLocation::HAS_LAT_LONG;
        aidlLoc.latitudeDegrees = loc.latitude;
        aidlLoc.longitudeDegrees = loc.longitude;
    }
    if (loc.flags & kGpsLocationHasAltitude) {
        flags |= GnssLocation::HAS_ALTITUDE;
        aidlLoc.altitudeMeters = loc.altitude;
    }
    if (loc.flags & kGpsLocationHasSpeed) {
        flags |= GnssLocation::HAS_SPEED;
        aidlLoc.speedMetersPerSec = static_cast<double>(loc.speed);
    }
    if (loc.flags & kGpsLocationHasBearing) {
        flags |= GnssLocation::HAS_BEARING;
        aidlLoc.bearingDegrees = static_cast<double>(loc.bearing);
    }
    if (loc.flags & kGpsLocationHasAccuracy) {
        flags |= GnssLocation::HAS_HORIZONTAL_ACCURACY;
        aidlLoc.horizontalAccuracyMeters = static_cast<double>(loc.accuracy);
    }
    aidlLoc.gnssLocationFlags = flags;
    aidlLoc.timestampMillis = loc.timestamp;
    if (boottimeNs > 0) {
        aidlLoc.elapsedRealtime.flags =
                ElapsedRealtime::HAS_TIMESTAMP_NS | ElapsedRealtime::HAS_TIME_UNCERTAINTY_NS;
        aidlLoc.elapsedRealtime.timestampNs = boottimeNs;
        aidlLoc.elapsedRealtime.timeUncertaintyNs = 10000000.0;  // 10 ms nominal UART+IPC latency
    }

    std::shared_ptr<IGnssCallback> cb;
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mLastLocation = aidlLoc;
        mLastLocationBoottimeNs = boottimeNs;
        mHasLastLocation = true;
        cb = mCallback;
    }

    if (cb != nullptr) {
        auto status = cb->gnssLocationCb(aidlLoc);
        if (!status.isOk()) {
            ALOGW("gnssLocationCb failed: %s", status.getDescription().c_str());
        }
    }
}

void Gnss::handleStatus(uint16_t status) {
    auto cb = getCallback();
    if (cb == nullptr) return;
    auto rc = cb->gnssStatusCb(mapLegacyStatus(status));
    if (!rc.isOk()) {
        ALOGW("gnssStatusCb failed: %s", rc.getDescription().c_str());
    }
}

void Gnss::handleGnssSvStatus(const LegacyGnssSvStatus& svStatus) {
    mSeenGnssSvStatus.store(true, std::memory_order_release);
    if (!mSvStatusActive.load(std::memory_order_acquire)) {
        return;
    }

    int count = std::clamp(svStatus.num_svs, 0, kGnssMaxSvs);
    std::vector<IGnssCallback::GnssSvInfo> svList;
    svList.reserve(static_cast<size_t>(count));

    for (int i = 0; i < count; ++i) {
        const auto& src = svStatus.gnss_sv_list[i];
        IGnssCallback::GnssSvInfo dst{};
        dst.svid = src.svid;
        dst.constellation = mapLegacyConstellation(src.constellation);
        dst.cN0Dbhz = std::isfinite(src.c_n0_dbhz) ? src.c_n0_dbhz : 0.0f;
        dst.basebandCN0DbHz = dst.cN0Dbhz;
        dst.elevationDegrees = std::isfinite(src.elevation) ? src.elevation : 0.0f;
        dst.azimuthDegrees = std::isfinite(src.azimuth) ? src.azimuth : 0.0f;

        int32_t flags = static_cast<int32_t>(IGnssCallback::GnssSvFlags::NONE);
        if (src.flags & kGnssSvFlagsHasEphemerisData) {
            flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA);
        }
        if (src.flags & kGnssSvFlagsHasAlmanacData) {
            flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA);
        }
        if (src.flags & kGnssSvFlagsUsedInFix) {
            flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::USED_IN_FIX);
        }
        int64_t carrierHz = defaultL1CarrierHz(dst.constellation);
        if (carrierHz > 0) {
            dst.carrierFrequencyHz = carrierHz;
            flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_CARRIER_FREQUENCY);
        }
        dst.svFlag = flags;
        svList.push_back(dst);
    }

    dispatchSvList(std::move(svList));
}

void Gnss::handleLegacySvStatus(const LegacyGpsSvStatus& svStatus) {
    // Prefer Android 7.0 GnssSvStatus (multi-constellation) once observed.
    if (mSeenGnssSvStatus.load(std::memory_order_acquire)) {
        return;
    }
    if (!mSvStatusActive.load(std::memory_order_acquire)) {
        return;
    }

    int count = std::clamp(svStatus.num_svs, 0, kGpsMaxSvs);
    std::vector<IGnssCallback::GnssSvInfo> svList;
    svList.reserve(static_cast<size_t>(count));

    for (int i = 0; i < count; ++i) {
        const auto& src = svStatus.sv_list[i];
        IGnssCallback::GnssSvInfo dst{};
        mapLegacyPrn(src.prn, &dst.constellation, &dst.svid);
        dst.cN0Dbhz = std::isfinite(src.snr) ? src.snr : 0.0f;
        dst.basebandCN0DbHz = dst.cN0Dbhz;
        dst.elevationDegrees = std::isfinite(src.elevation) ? src.elevation : 0.0f;
        dst.azimuthDegrees = std::isfinite(src.azimuth) ? src.azimuth : 0.0f;

        int32_t flags = static_cast<int32_t>(IGnssCallback::GnssSvFlags::NONE);
        if (src.prn >= 1 && src.prn <= 32) {
            uint32_t bit = 1u << static_cast<uint32_t>(src.prn - 1);
            if (svStatus.ephemeris_mask & bit) {
                flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA);
            }
            if (svStatus.almanac_mask & bit) {
                flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA);
            }
            if (svStatus.used_in_fix_mask & bit) {
                flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::USED_IN_FIX);
            }
        }
        int64_t carrierHz = defaultL1CarrierHz(dst.constellation);
        if (carrierHz > 0) {
            dst.carrierFrequencyHz = carrierHz;
            flags |= static_cast<int32_t>(IGnssCallback::GnssSvFlags::HAS_CARRIER_FREQUENCY);
        }
        dst.svFlag = flags;
        svList.push_back(dst);
    }

    dispatchSvList(std::move(svList));
}

void Gnss::dispatchSvList(std::vector<IGnssCallback::GnssSvInfo> svList) {
    std::shared_ptr<GnssConfiguration> cfg;
    std::shared_ptr<IGnssCallback> cb;
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        cfg = mConfigurationForCallbacks;
        cb = mCallback;
    }
    if (cfg != nullptr) {
        for (auto& sv : svList) {
            if (cfg->isBlocklisted(sv.constellation, sv.svid)) {
                sv.svFlag &= ~static_cast<int32_t>(IGnssCallback::GnssSvFlags::USED_IN_FIX);
            }
        }
    }

    if (cb == nullptr) return;
    auto rc = cb->gnssSvStatusCb(svList);
    if (!rc.isOk()) {
        ALOGW("gnssSvStatusCb failed: %s", rc.getDescription().c_str());
    }
}

void Gnss::handleNmea(int64_t timestamp, const char* nmea, int length) {
    if (!mNmeaActive.load(std::memory_order_acquire)) {
        return;
    }
    auto cb = getCallback();
    if (cb == nullptr) return;
    size_t safeLen = strnlen(nmea, static_cast<size_t>(length));
    std::string sentence(nmea, safeLen);
    auto rc = cb->gnssNmeaCb(timestamp, sentence);
    if (!rc.isOk()) {
        ALOGW("gnssNmeaCb failed: %s", rc.getDescription().c_str());
    }
}

}  // namespace aidl::android::hardware::gnss
