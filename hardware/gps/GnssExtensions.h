/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL android.hardware.gnss V4 extension implementations for Meizu PRO 5
 * (m86 / Broadcom BCM47531). Bridges IGnssPsds, IAGnss, IAGnssRil, and
 * IGnssConfiguration to Flyme 8 gps.default.so, and provides clean non-null
 * V4 stubs for non-nullable extensions (power indication, debug, measurements,
 * antenna info, visibility control).
 */

#pragma once

#include <aidl/android/hardware/gnss/BnAGnss.h>
#include <aidl/android/hardware/gnss/BnAGnssRil.h>
#include <aidl/android/hardware/gnss/BnGnssAntennaInfo.h>
#include <aidl/android/hardware/gnss/BnGnssConfiguration.h>
#include <aidl/android/hardware/gnss/BnGnssDebug.h>
#include <aidl/android/hardware/gnss/BnGnssMeasurementInterface.h>
#include <aidl/android/hardware/gnss/BnGnssPowerIndication.h>
#include <aidl/android/hardware/gnss/BnGnssPsds.h>
#include <aidl/android/hardware/gnss/visibility_control/BnGnssVisibilityControl.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "legacy_gps_abi.h"

namespace aidl::android::hardware::gnss {

class Gnss;

class GnssConfiguration : public BnGnssConfiguration {
  public:
    explicit GnssConfiguration(const m86::gps::legacy::LegacyGnssConfigurationInterface* legacyIface);

    ndk::ScopedAStatus setSuplVersion(int32_t version) override;
    ndk::ScopedAStatus setSuplMode(int32_t mode) override;
    ndk::ScopedAStatus setLppProfile(int32_t lppProfile) override;
    ndk::ScopedAStatus setGlonassPositioningProtocol(int32_t protocol) override;
    ndk::ScopedAStatus setEmergencySuplPdn(bool enable) override;
    ndk::ScopedAStatus setEsExtensionSec(int32_t emergencyExtensionSeconds) override;
    ndk::ScopedAStatus setBlocklist(const std::vector<BlocklistedSource>& blocklist) override;

    bool isBlocklisted(GnssConstellationType constellation, int32_t svid) const;

  private:
    void forwardConfigLine(const std::string& line);

    const m86::gps::legacy::LegacyGnssConfigurationInterface* mLegacyIface;
    mutable std::mutex mMutex;
    std::vector<BlocklistedSource> mBlocklist;
};

class GnssPsds : public BnGnssPsds {
  public:
    explicit GnssPsds(const m86::gps::legacy::LegacyGpsXtraInterface* legacyIface);
    ~GnssPsds() override;

    ndk::ScopedAStatus injectPsdsData(PsdsType psdsType,
                                      const std::vector<uint8_t>& psdsData) override;
    ndk::ScopedAStatus setCallback(const std::shared_ptr<IGnssPsdsCallback>& callback) override;
    void resetInitState();

  private:
    static void onLegacyDownloadRequest();
    void ensureInitializedLocked();

    const m86::gps::legacy::LegacyGpsXtraInterface* mLegacyIface;
    m86::gps::legacy::LegacyGpsXtraCallbacks mLegacyCallbacks{};
    mutable std::mutex mHalMutex;
    mutable std::mutex mCallbackMutex;
    bool mInitialized = false;
    std::shared_ptr<IGnssPsdsCallback> mCallback;

    static std::atomic<GnssPsds*> sInstance;
};

class AGnss : public BnAGnss {
  public:
    explicit AGnss(const m86::gps::legacy::LegacyAGpsInterface* legacyIface);
    ~AGnss() override;

    ndk::ScopedAStatus setCallback(const std::shared_ptr<IAGnssCallback>& callback) override;
    ndk::ScopedAStatus dataConnClosed() override;
    ndk::ScopedAStatus dataConnFailed() override;
    ndk::ScopedAStatus setServer(IAGnssCallback::AGnssType type, const std::string& hostname,
                                 int32_t port) override;
    ndk::ScopedAStatus dataConnOpen(int64_t networkHandle, const std::string& apn,
                                    ApnIpType apnIpType) override;
    void resetInitState();

  private:
    static void onLegacyAGpsStatus(m86::gps::legacy::LegacyAGpsStatus* status);
    void ensureInitializedLocked();

    const m86::gps::legacy::LegacyAGpsInterface* mLegacyIface;
    m86::gps::legacy::LegacyAGpsCallbacks mLegacyCallbacks{};
    mutable std::mutex mHalMutex;
    mutable std::mutex mCallbackMutex;
    bool mInitialized = false;
    std::shared_ptr<IAGnssCallback> mCallback;

    static std::atomic<AGnss*> sInstance;
};

class AGnssRil : public BnAGnssRil {
  public:
    explicit AGnssRil(const m86::gps::legacy::LegacyAGpsRilInterface* legacyIface);
    ~AGnssRil() override;

    ndk::ScopedAStatus setCallback(const std::shared_ptr<IAGnssRilCallback>& callback) override;
    ndk::ScopedAStatus setRefLocation(const AGnssRefLocation& agnssReflocation) override;
    ndk::ScopedAStatus setSetId(SetIdType type, const std::string& setid) override;
    ndk::ScopedAStatus updateNetworkState(const NetworkAttributes& attributes) override;
    ndk::ScopedAStatus injectNiSuplMessageData(const std::vector<uint8_t>& msgData,
                                               int32_t slotIndex) override;
    void resetInitState();

  private:
    static void onLegacyRequestSetId(uint32_t flags);
    static void onLegacyRequestRefLoc(uint32_t flags);
    void ensureInitializedLocked();

    const m86::gps::legacy::LegacyAGpsRilInterface* mLegacyIface;
    m86::gps::legacy::LegacyAGpsRilCallbacks mLegacyCallbacks{};
    mutable std::mutex mHalMutex;
    mutable std::mutex mCallbackMutex;
    bool mInitialized = false;
    std::shared_ptr<IAGnssRilCallback> mCallback;

    static std::atomic<AGnssRil*> sInstance;
};

class GnssPowerIndication : public BnGnssPowerIndication {
  public:
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<IGnssPowerIndicationCallback>& callback) override;
    ndk::ScopedAStatus requestGnssPowerStats() override;

  private:
    mutable std::mutex mMutex;
    std::shared_ptr<IGnssPowerIndicationCallback> mCallback;
};

class GnssDebug : public BnGnssDebug {
  public:
    explicit GnssDebug(const Gnss* owner);
    ndk::ScopedAStatus getDebugData(DebugData* debugData) override;

  private:
    const Gnss* mOwner;
};

class GnssMeasurementInterface : public BnGnssMeasurementInterface {
  public:
    ndk::ScopedAStatus setCallback(const std::shared_ptr<IGnssMeasurementCallback>& callback,
                                   bool enableFullTracking,
                                   bool enableCorrVecOutputs) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus setCallbackWithOptions(
            const std::shared_ptr<IGnssMeasurementCallback>& callback,
            const Options& options) override;
};

class GnssAntennaInfo : public BnGnssAntennaInfo {
  public:
    ndk::ScopedAStatus setCallback(const std::shared_ptr<IGnssAntennaInfoCallback>& callback)
            override;
    ndk::ScopedAStatus close() override;
};

class GnssVisibilityControl : public visibility_control::BnGnssVisibilityControl {
  public:
    ndk::ScopedAStatus enableNfwLocationAccess(
            const std::vector<std::string>& proxyApps) override;
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<visibility_control::IGnssVisibilityControlCallback>& callback)
            override;
};

}  // namespace aidl::android::hardware::gnss
