/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL android.hardware.gnss IGnss V4 HAL for Meizu PRO 5 (m86 /
 * Exynos 7420 / Broadcom BCM47531), bridging Android 17 LocationManagerService
 * to Flyme 8.0.5.0A gps.default.so + gpsd.
 */

#pragma once

#include <aidl/android/hardware/gnss/BnGnss.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "GnssExtensions.h"
#include "legacy_gps_abi.h"

namespace aidl::android::hardware::gnss {

class Gnss : public BnGnss {
  public:
    Gnss();
    ~Gnss() override;

    // IGnss core lifecycle
    ndk::ScopedAStatus setCallback(const std::shared_ptr<IGnssCallback>& callback) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus start() override;
    ndk::ScopedAStatus stop() override;
    ndk::ScopedAStatus injectTime(int64_t timeMs, int64_t timeReferenceMs,
                                  int32_t uncertaintyMs) override;
    ndk::ScopedAStatus injectLocation(const GnssLocation& location) override;
    ndk::ScopedAStatus injectBestLocation(const GnssLocation& location) override;
    ndk::ScopedAStatus deleteAidingData(GnssAidingData aidingDataFlags) override;
    ndk::ScopedAStatus setPositionMode(const PositionModeOptions& options) override;
    ndk::ScopedAStatus startSvStatus() override;
    ndk::ScopedAStatus stopSvStatus() override;
    ndk::ScopedAStatus startNmea() override;
    ndk::ScopedAStatus stopNmea() override;

    // IGnss extensions
    ndk::ScopedAStatus getExtensionPsds(std::shared_ptr<IGnssPsds>* iGnssPsds) override;
    ndk::ScopedAStatus getExtensionGnssConfiguration(
            std::shared_ptr<IGnssConfiguration>* iGnssConfiguration) override;
    ndk::ScopedAStatus getExtensionGnssMeasurement(
            std::shared_ptr<IGnssMeasurementInterface>* iGnssMeasurement) override;
    ndk::ScopedAStatus getExtensionGnssPowerIndication(
            std::shared_ptr<IGnssPowerIndication>* iGnssPowerIndication) override;
    ndk::ScopedAStatus getExtensionGnssBatching(
            std::shared_ptr<IGnssBatching>* iGnssBatching) override;
    ndk::ScopedAStatus getExtensionGnssGeofence(
            std::shared_ptr<IGnssGeofence>* iGnssGeofence) override;
    ndk::ScopedAStatus getExtensionGnssNavigationMessage(
            std::shared_ptr<IGnssNavigationMessageInterface>* iGnssNavigationMessage) override;
    ndk::ScopedAStatus getExtensionAGnss(std::shared_ptr<IAGnss>* iAGnss) override;
    ndk::ScopedAStatus getExtensionAGnssRil(std::shared_ptr<IAGnssRil>* iAGnssRil) override;
    ndk::ScopedAStatus getExtensionGnssDebug(std::shared_ptr<IGnssDebug>* iGnssDebug) override;
    ndk::ScopedAStatus getExtensionGnssVisibilityControl(
            std::shared_ptr<visibility_control::IGnssVisibilityControl>*
                    iGnssVisibilityControl) override;
    ndk::ScopedAStatus getExtensionGnssAntennaInfo(
            std::shared_ptr<IGnssAntennaInfo>* iGnssAntennaInfo) override;
    ndk::ScopedAStatus getExtensionMeasurementCorrections(
            std::shared_ptr<measurement_corrections::IMeasurementCorrectionsInterface>*
                    iMeasurementCorrections) override;

    // Helpers shared with extension objects
    static pthread_t createLegacyThread(const char* name, void (*start)(void*), void* arg);
    bool getLastLocation(GnssLocation* outLocation, int64_t* outBoottimeNs) const;

  private:
    bool ensureLegacyLoadedLocked();
    bool ensureLegacyInitializedLocked();
    void reportCapabilities(uint32_t legacyCaps);
    void reportSystemInfo(uint16_t yearOfHw);
    void reportSignalTypeCapabilities();

    // Legacy C callback trampolines (invoked by gps.default.so IPC thread or caller thread)
    static void onLegacyLocation(m86::gps::legacy::LegacyGpsLocation* location);
    static void onLegacyStatus(m86::gps::legacy::LegacyGpsStatus* status);
    static void onLegacySvStatus(m86::gps::legacy::LegacyGpsSvStatus* svStatus);
    static void onLegacyGnssSvStatus(m86::gps::legacy::LegacyGnssSvStatus* svStatus);
    static void onLegacyNmea(int64_t timestamp, const char* nmea, int length);
    static void onLegacyCapabilities(uint32_t capabilities);
    static void onLegacyAcquireWakelock();
    static void onLegacyReleaseWakelock();
    static void onLegacyRequestUtcTime();
    static void onLegacySystemInfo(const m86::gps::legacy::LegacyGnssSystemInfo* info);

    void handleLocation(const m86::gps::legacy::LegacyGpsLocation& loc);
    void handleStatus(uint16_t status);
    void handleLegacySvStatus(const m86::gps::legacy::LegacyGpsSvStatus& svStatus);
    void handleGnssSvStatus(const m86::gps::legacy::LegacyGnssSvStatus& svStatus);
    void handleNmea(int64_t timestamp, const char* nmea, int length);

    std::shared_ptr<IGnssCallback> getCallback() const;
    void dispatchSvList(std::vector<IGnssCallback::GnssSvInfo> svList);

    // Separate locks: mHalMutex serializes calls into gps.default.so, while
    // mCallbackMutex protects sCallback and mLastLocation so synchronous
    // callbacks fired during stop()/init() can never self-deadlock.
    mutable std::mutex mHalMutex;
    mutable std::mutex mCallbackMutex;

    void* mLibHandle = nullptr;
    m86::gps::legacy::LegacyGpsDevice* mGpsDevice = nullptr;
    const m86::gps::legacy::LegacyGpsInterface* mGpsInterface = nullptr;
    m86::gps::legacy::LegacyGpsCallbacks mLegacyCallbacks{};

    bool mLegacyInitialized = false;
    std::atomic<bool> mIsActive{false};
    std::atomic<bool> mSvStatusActive{false};
    std::atomic<bool> mNmeaActive{false};
    std::atomic<bool> mSeenGnssSvStatus{false};

    std::shared_ptr<IGnssCallback> mCallback;
    std::shared_ptr<GnssConfiguration> mConfigurationForCallbacks;
    bool mHasLastLocation = false;
    GnssLocation mLastLocation{};
    int64_t mLastLocationBoottimeNs = 0;

    // Extension singletons
    std::shared_ptr<GnssConfiguration> mConfiguration;
    std::shared_ptr<GnssPsds> mPsds;
    std::shared_ptr<AGnss> mAGnss;
    std::shared_ptr<AGnssRil> mAGnssRil;
    std::shared_ptr<GnssPowerIndication> mPowerIndication;
    std::shared_ptr<GnssDebug> mDebug;
    std::shared_ptr<GnssMeasurementInterface> mMeasurement;
    std::shared_ptr<GnssAntennaInfo> mAntennaInfo;
    std::shared_ptr<GnssVisibilityControl> mVisibilityControl;

    static std::atomic<Gnss*> sInstance;
};

}  // namespace aidl::android::hardware::gnss
