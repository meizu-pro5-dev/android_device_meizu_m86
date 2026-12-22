/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL android.hardware.gnss V4 extension implementations for Meizu PRO 5.
 */

#define LOG_TAG "m86-gnss-ext"

#include "GnssExtensions.h"

#include <log/log.h>
#include <time.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "Gnss.h"

namespace aidl::android::hardware::gnss {

using ndk::ScopedAStatus;
using namespace m86::gps::legacy;

namespace {

int64_t getBoottimeNs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
}

int64_t getRealtimeMs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
}

}  // namespace

// ---- GnssConfiguration ----

GnssConfiguration::GnssConfiguration(const LegacyGnssConfigurationInterface* legacyIface)
    : mLegacyIface(legacyIface) {}

void GnssConfiguration::forwardConfigLine(const std::string& line) {
    if (mLegacyIface == nullptr || mLegacyIface->configuration_update == nullptr) {
        return;
    }
    mLegacyIface->configuration_update(line.c_str(), static_cast<int32_t>(line.size()));
}

ScopedAStatus GnssConfiguration::setSuplVersion(int32_t version) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "SUPL_VER=0x%x\n", static_cast<uint32_t>(version));
    forwardConfigLine(buf);
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setSuplMode(int32_t mode) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "SUPL_MODE=%d\n", mode);
    forwardConfigLine(buf);
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setLppProfile(int32_t lppProfile) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "LPP_PROFILE=%d\n", lppProfile);
    forwardConfigLine(buf);
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setGlonassPositioningProtocol(int32_t protocol) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "A_GLONASS_POS_PROTOCOL_SELECT=%d\n", protocol);
    forwardConfigLine(buf);
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setEmergencySuplPdn(bool enable) {
    forwardConfigLine(enable ? "USE_EMERGENCY_PDN_FOR_EMERGENCY_SUPL=1\n"
                             : "USE_EMERGENCY_PDN_FOR_EMERGENCY_SUPL=0\n");
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setEsExtensionSec(int32_t emergencyExtensionSeconds) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "ES_EXTENSION_SEC=%d\n", emergencyExtensionSeconds);
    forwardConfigLine(buf);
    return ScopedAStatus::ok();
}

ScopedAStatus GnssConfiguration::setBlocklist(const std::vector<BlocklistedSource>& blocklist) {
    std::lock_guard<std::mutex> lock(mMutex);
    mBlocklist = blocklist;
    ALOGI("Updated satellite blocklist (%zu entries)", mBlocklist.size());
    return ScopedAStatus::ok();
}

bool GnssConfiguration::isBlocklisted(GnssConstellationType constellation, int32_t svid) const {
    std::lock_guard<std::mutex> lock(mMutex);
    for (const auto& entry : mBlocklist) {
        if (entry.constellation == constellation && (entry.svid == 0 || entry.svid == svid)) {
            return true;
        }
    }
    return false;
}

// ---- GnssPsds (bridges to legacy gps-xtra / Broadcom LTO) ----

std::atomic<GnssPsds*> GnssPsds::sInstance{nullptr};

GnssPsds::GnssPsds(const LegacyGpsXtraInterface* legacyIface) : mLegacyIface(legacyIface) {
    mLegacyCallbacks.download_request_cb = &GnssPsds::onLegacyDownloadRequest;
    mLegacyCallbacks.create_thread_cb = &Gnss::createLegacyThread;
    sInstance.store(this, std::memory_order_release);
}

GnssPsds::~GnssPsds() {
    GnssPsds* expected = this;
    sInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void GnssPsds::onLegacyDownloadRequest() {
    GnssPsds* self = sInstance.load(std::memory_order_acquire);
    if (self == nullptr) return;
    std::shared_ptr<IGnssPsdsCallback> cb;
    {
        std::lock_guard<std::mutex> lock(self->mCallbackMutex);
        cb = self->mCallback;
    }
    if (cb != nullptr) {
        cb->downloadRequestCb(PsdsType::LONG_TERM);
    }
}

void GnssPsds::resetInitState() {
    std::lock_guard<std::mutex> lock(mHalMutex);
    mInitialized = false;
}

void GnssPsds::ensureInitializedLocked() {
    if (mInitialized) {
        return;
    }
    if (mLegacyIface != nullptr && mLegacyIface->init != nullptr) {
        int rc = mLegacyIface->init(&mLegacyCallbacks);
        if (rc == 0) {
            mInitialized = true;
        } else {
            ALOGW("Legacy gps-xtra init failed: rc=%d", rc);
        }
    }
}

ScopedAStatus GnssPsds::setCallback(const std::shared_ptr<IGnssPsdsCallback>& callback) {
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = callback;
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    return ScopedAStatus::ok();
}

ScopedAStatus GnssPsds::injectPsdsData(PsdsType psdsType, const std::vector<uint8_t>& psdsData) {
    if (psdsType != PsdsType::LONG_TERM || psdsData.empty()) {
        return ScopedAStatus::ok();
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr || mLegacyIface->inject_xtra_data == nullptr) {
        return ScopedAStatus::fromServiceSpecificError(IGnss::ERROR_GENERIC);
    }
    std::vector<char> copy(psdsData.begin(), psdsData.end());
    int rc = mLegacyIface->inject_xtra_data(copy.data(), static_cast<int>(copy.size()));
    if (rc != 0) {
        ALOGW("Legacy inject_xtra_data(%zu bytes) returned rc=%d", copy.size(), rc);
        return ScopedAStatus::fromServiceSpecificError(IGnss::ERROR_GENERIC);
    }
    return ScopedAStatus::ok();
}

// ---- AGnss (bridges to legacy agps) ----

std::atomic<AGnss*> AGnss::sInstance{nullptr};

AGnss::AGnss(const LegacyAGpsInterface* legacyIface) : mLegacyIface(legacyIface) {
    mLegacyCallbacks.status_cb = &AGnss::onLegacyAGpsStatus;
    mLegacyCallbacks.create_thread_cb = &Gnss::createLegacyThread;
    sInstance.store(this, std::memory_order_release);
}

AGnss::~AGnss() {
    AGnss* expected = this;
    sInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void AGnss::onLegacyAGpsStatus(LegacyAGpsStatus* status) {
    if (status == nullptr) return;
    AGnss* self = sInstance.load(std::memory_order_acquire);
    if (self == nullptr) return;
    std::shared_ptr<IAGnssCallback> cb;
    {
        std::lock_guard<std::mutex> lock(self->mCallbackMutex);
        cb = self->mCallback;
    }
    if (cb == nullptr) return;

    IAGnssCallback::AGnssType aidlType =
            (status->type == kAGpsTypeC2k) ? IAGnssCallback::AGnssType::C2K
                                           : IAGnssCallback::AGnssType::SUPL;
    IAGnssCallback::AGnssStatusValue aidlStatus;
    switch (status->status) {
        case kGpsRequestAGpsDataConn:
            aidlStatus = IAGnssCallback::AGnssStatusValue::REQUEST_AGNSS_DATA_CONN;
            break;
        case kGpsReleaseAGpsDataConn:
            aidlStatus = IAGnssCallback::AGnssStatusValue::RELEASE_AGNSS_DATA_CONN;
            break;
        case kGpsAGpsDataConnected:
            aidlStatus = IAGnssCallback::AGnssStatusValue::AGNSS_DATA_CONNECTED;
            break;
        case kGpsAGpsDataConnDone:
            aidlStatus = IAGnssCallback::AGnssStatusValue::AGNSS_DATA_CONN_DONE;
            break;
        case kGpsAGpsDataConnFailed:
        default:
            aidlStatus = IAGnssCallback::AGnssStatusValue::AGNSS_DATA_CONN_FAILED;
            break;
    }
    cb->agnssStatusCb(aidlType, aidlStatus);
}

void AGnss::resetInitState() {
    std::lock_guard<std::mutex> lock(mHalMutex);
    mInitialized = false;
}

void AGnss::ensureInitializedLocked() {
    if (mInitialized) {
        return;
    }
    if (mLegacyIface != nullptr && mLegacyIface->init != nullptr) {
        mLegacyIface->init(&mLegacyCallbacks);
        mInitialized = true;
    }
}

ScopedAStatus AGnss::setCallback(const std::shared_ptr<IAGnssCallback>& callback) {
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = callback;
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    return ScopedAStatus::ok();
}

ScopedAStatus AGnss::dataConnClosed() {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface != nullptr && mLegacyIface->data_conn_closed != nullptr) {
        mLegacyIface->data_conn_closed();
    }
    return ScopedAStatus::ok();
}

ScopedAStatus AGnss::dataConnFailed() {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface != nullptr && mLegacyIface->data_conn_failed != nullptr) {
        mLegacyIface->data_conn_failed();
    }
    return ScopedAStatus::ok();
}

ScopedAStatus AGnss::setServer(IAGnssCallback::AGnssType type, const std::string& hostname,
                               int32_t port) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr || mLegacyIface->set_server == nullptr || hostname.empty()) {
        return ScopedAStatus::ok();
    }
    uint16_t legacyType =
            (type == IAGnssCallback::AGnssType::C2K) ? kAGpsTypeC2k : kAGpsTypeSupl;
    mLegacyIface->set_server(legacyType, hostname.c_str(), port);
    return ScopedAStatus::ok();
}

ScopedAStatus AGnss::dataConnOpen(int64_t networkHandle, const std::string& apn,
                                  ApnIpType apnIpType) {
    (void)networkHandle;
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr) {
        return ScopedAStatus::ok();
    }
    uint16_t legacyIp = kApnIpInvalid;
    switch (apnIpType) {
        case ApnIpType::IPV4:
            legacyIp = kApnIpV4;
            break;
        case ApnIpType::IPV6:
            legacyIp = kApnIpV6;
            break;
        case ApnIpType::IPV4V6:
            legacyIp = kApnIpV4V6;
            break;
        case ApnIpType::INVALID:
        default:
            legacyIp = kApnIpInvalid;
            break;
    }
    if (mLegacyIface->data_conn_open_with_apn_ip_type != nullptr) {
        mLegacyIface->data_conn_open_with_apn_ip_type(apn.c_str(), legacyIp);
    } else if (mLegacyIface->data_conn_open != nullptr) {
        mLegacyIface->data_conn_open(apn.c_str());
    }
    return ScopedAStatus::ok();
}

// ---- AGnssRil (bridges to legacy agps_ril) ----

std::atomic<AGnssRil*> AGnssRil::sInstance{nullptr};

AGnssRil::AGnssRil(const LegacyAGpsRilInterface* legacyIface) : mLegacyIface(legacyIface) {
    mLegacyCallbacks.request_setid = &AGnssRil::onLegacyRequestSetId;
    mLegacyCallbacks.request_refloc = &AGnssRil::onLegacyRequestRefLoc;
    mLegacyCallbacks.create_thread_cb = &Gnss::createLegacyThread;
    sInstance.store(this, std::memory_order_release);
}

AGnssRil::~AGnssRil() {
    AGnssRil* expected = this;
    sInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void AGnssRil::onLegacyRequestSetId(uint32_t flags) {
    AGnssRil* self = sInstance.load(std::memory_order_acquire);
    if (self == nullptr) return;
    std::shared_ptr<IAGnssRilCallback> cb;
    {
        std::lock_guard<std::mutex> lock(self->mCallbackMutex);
        cb = self->mCallback;
    }
    if (cb != nullptr) {
        cb->requestSetIdCb(static_cast<int32_t>(flags));
    }
}

void AGnssRil::onLegacyRequestRefLoc(uint32_t flags) {
    (void)flags;
    AGnssRil* self = sInstance.load(std::memory_order_acquire);
    if (self == nullptr) return;
    std::shared_ptr<IAGnssRilCallback> cb;
    {
        std::lock_guard<std::mutex> lock(self->mCallbackMutex);
        cb = self->mCallback;
    }
    if (cb != nullptr) {
        cb->requestRefLocCb();
    }
}

void AGnssRil::resetInitState() {
    std::lock_guard<std::mutex> lock(mHalMutex);
    mInitialized = false;
}

void AGnssRil::ensureInitializedLocked() {
    if (mInitialized) {
        return;
    }
    if (mLegacyIface != nullptr && mLegacyIface->init != nullptr) {
        mLegacyIface->init(&mLegacyCallbacks);
        mInitialized = true;
    }
}

ScopedAStatus AGnssRil::setCallback(const std::shared_ptr<IAGnssRilCallback>& callback) {
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = callback;
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    return ScopedAStatus::ok();
}

ScopedAStatus AGnssRil::setRefLocation(const AGnssRefLocation& agnssReflocation) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr || mLegacyIface->set_ref_location == nullptr) {
        return ScopedAStatus::ok();
    }
    LegacyAGpsRefLocation legacyLoc{};
    switch (agnssReflocation.type) {
        case AGnssRefLocationType::GSM_CELLID:
            legacyLoc.type = kAGpsRefLocationTypeGsmCellid;
            break;
        case AGnssRefLocationType::UMTS_CELLID:
            legacyLoc.type = kAGpsRefLocationTypeUmtsCellid;
            break;
        case AGnssRefLocationType::LTE_CELLID:
            // Flyme 8 gpsd (0x7aa78) only accepts GSM(1)/UMTS(2) and clears the
            // cached SUPL reference location on type 4 (LTE_CELLID).
            ALOGD("Ignoring unsupported LTE_CELLID(4) ref location for legacy gpsd");
            return ScopedAStatus::ok();
        default:
            return ScopedAStatus::ok();
    }
    legacyLoc.u.cellID.type = legacyLoc.type;
    legacyLoc.u.cellID.mcc = static_cast<uint16_t>(agnssReflocation.cellID.mcc);
    legacyLoc.u.cellID.mnc = static_cast<uint16_t>(agnssReflocation.cellID.mnc);
    legacyLoc.u.cellID.lac = static_cast<uint16_t>(agnssReflocation.cellID.lac);
    legacyLoc.u.cellID.cid = static_cast<uint32_t>(agnssReflocation.cellID.cid);
    legacyLoc.u.cellID.tac = static_cast<uint16_t>(agnssReflocation.cellID.tac);
    legacyLoc.u.cellID.pcid = static_cast<uint16_t>(agnssReflocation.cellID.pcid);
    mLegacyIface->set_ref_location(&legacyLoc, sizeof(legacyLoc));
    return ScopedAStatus::ok();
}

ScopedAStatus AGnssRil::setSetId(SetIdType type, const std::string& setid) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr || mLegacyIface->set_set_id == nullptr) {
        return ScopedAStatus::ok();
    }
    uint16_t legacyType = static_cast<uint16_t>(kAGpsSetIdTypeNone);
    switch (type) {
        case SetIdType::IMSI:
            legacyType = static_cast<uint16_t>(kAGpsSetIdTypeImsi);
            break;
        case SetIdType::MSISDM:  // Official AOSP IAGnssRil.aidl spelling
            legacyType = static_cast<uint16_t>(kAGpsSetIdTypeMsisdn);
            break;
        case SetIdType::NONE:
        default:
            legacyType = static_cast<uint16_t>(kAGpsSetIdTypeNone);
            break;
    }
    mLegacyIface->set_set_id(legacyType, setid.c_str());
    return ScopedAStatus::ok();
}

ScopedAStatus AGnssRil::updateNetworkState(const NetworkAttributes& attributes) {
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface == nullptr) {
        return ScopedAStatus::ok();
    }
    const int connected = attributes.isConnected ? 1 : 0;
    const int roaming = (attributes.isConnected &&
                         (attributes.capabilities & NETWORK_CAPABILITY_NOT_ROAMING) == 0)
                                ? 1
                                : 0;
    // AIDL V4 IAGnssRil::NetworkAttributes omits an explicit transport enum.
    // GnssNetworkConnectivityHandler populates a non-empty APN for cellular
    // networks and leaves apn empty for Wi-Fi; check apn first before falling
    // back to metered status when connected.
    const int type = (!attributes.apn.empty() ||
                      (attributes.isConnected &&
                       (attributes.capabilities & NETWORK_CAPABILITY_NOT_METERED) == 0))
                             ? kAGpsRilNetworkTypeMobile
                             : kAGpsRilNetworkTypeWifi;
    if (mLegacyIface->update_network_availability != nullptr) {
        mLegacyIface->update_network_availability(connected, attributes.apn.c_str());
    }
    if (mLegacyIface->update_network_state != nullptr) {
        mLegacyIface->update_network_state(connected, type, roaming, attributes.apn.c_str());
    }
    return ScopedAStatus::ok();
}

ScopedAStatus AGnssRil::injectNiSuplMessageData(const std::vector<uint8_t>& msgData,
                                                int32_t slotIndex) {
    (void)slotIndex;
    if (msgData.empty()) {
        return ScopedAStatus::ok();
    }
    std::lock_guard<std::mutex> lock(mHalMutex);
    ensureInitializedLocked();
    if (mLegacyIface != nullptr && mLegacyIface->ni_message != nullptr) {
        std::vector<uint8_t> copy(msgData.begin(), msgData.end());
        mLegacyIface->ni_message(copy.data(), copy.size());
    }
    return ScopedAStatus::ok();
}

// ---- Non-nullable V4 Minimal Stubs ----

ScopedAStatus GnssPowerIndication::setCallback(
        const std::shared_ptr<IGnssPowerIndicationCallback>& callback) {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mCallback = callback;
    }
    if (callback != nullptr) {
        callback->setCapabilitiesCb(0);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus GnssPowerIndication::requestGnssPowerStats() {
    std::shared_ptr<IGnssPowerIndicationCallback> cb;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        cb = mCallback;
    }
    if (cb != nullptr) {
        GnssPowerStats stats{};
        stats.elapsedRealtime.flags =
                ElapsedRealtime::HAS_TIMESTAMP_NS | ElapsedRealtime::HAS_TIME_UNCERTAINTY_NS;
        stats.elapsedRealtime.timestampNs = getBoottimeNs();
        stats.elapsedRealtime.timeUncertaintyNs = 1000000.0;
        cb->gnssPowerStatsCb(stats);
    }
    return ScopedAStatus::ok();
}

GnssDebug::GnssDebug(const Gnss* owner) : mOwner(owner) {}

ScopedAStatus GnssDebug::getDebugData(DebugData* debugData) {
    if (debugData == nullptr) {
        return ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
    }
    *debugData = DebugData{};
    debugData->time.timeEstimateMs = getRealtimeMs();
    debugData->time.timeUncertaintyNs = 10000000.0f;
    debugData->time.frequencyUncertaintyNsPerSec = 500.0f;

    GnssLocation lastLoc{};
    int64_t lastBootNs = 0;
    if (mOwner != nullptr && mOwner->getLastLocation(&lastLoc, &lastBootNs) &&
        (lastLoc.gnssLocationFlags & GnssLocation::HAS_LAT_LONG) != 0) {
        int64_t nowNs = getBoottimeNs();
        float ageSec = (nowNs >= lastBootNs)
                               ? static_cast<float>(nowNs - lastBootNs) / 1e9f
                               : 0.0f;
        debugData->position.valid = true;
        debugData->position.latitudeDegrees = lastLoc.latitudeDegrees;
        debugData->position.longitudeDegrees = lastLoc.longitudeDegrees;
        debugData->position.altitudeMeters = static_cast<float>(lastLoc.altitudeMeters);
        debugData->position.speedMetersPerSec = static_cast<float>(lastLoc.speedMetersPerSec);
        debugData->position.bearingDegrees = static_cast<float>(lastLoc.bearingDegrees);
        debugData->position.horizontalAccuracyMeters = lastLoc.horizontalAccuracyMeters;
        debugData->position.verticalAccuracyMeters = lastLoc.verticalAccuracyMeters;
        debugData->position.speedAccuracyMetersPerSecond = lastLoc.speedAccuracyMetersPerSecond;
        debugData->position.bearingAccuracyDegrees = lastLoc.bearingAccuracyDegrees;
        debugData->position.ageSeconds = ageSec;
    }
    return ScopedAStatus::ok();
}

ScopedAStatus GnssMeasurementInterface::setCallback(
        const std::shared_ptr<IGnssMeasurementCallback>& callback, bool enableFullTracking,
        bool enableCorrVecOutputs) {
    (void)callback;
    (void)enableFullTracking;
    (void)enableCorrVecOutputs;
    return ScopedAStatus::ok();
}

ScopedAStatus GnssMeasurementInterface::close() {
    return ScopedAStatus::ok();
}

ScopedAStatus GnssMeasurementInterface::setCallbackWithOptions(
        const std::shared_ptr<IGnssMeasurementCallback>& callback, const Options& options) {
    (void)callback;
    (void)options;
    return ScopedAStatus::ok();
}

ScopedAStatus GnssAntennaInfo::setCallback(
        const std::shared_ptr<IGnssAntennaInfoCallback>& callback) {
    (void)callback;
    return ScopedAStatus::ok();
}

ScopedAStatus GnssAntennaInfo::close() {
    return ScopedAStatus::ok();
}

ScopedAStatus GnssVisibilityControl::enableNfwLocationAccess(
        const std::vector<std::string>& proxyApps) {
    (void)proxyApps;
    return ScopedAStatus::ok();
}

ScopedAStatus GnssVisibilityControl::setCallback(
        const std::shared_ptr<visibility_control::IGnssVisibilityControlCallback>& callback) {
    (void)callback;
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::gnss
