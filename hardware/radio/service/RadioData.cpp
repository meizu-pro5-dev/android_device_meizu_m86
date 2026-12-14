/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-data"

#include "RadioData.h"

#include <aidl/android/hardware/radio/AccessNetwork.h>
#include <aidl/android/hardware/radio/data/KeepaliveStatus.h>
#include <aidl/android/hardware/radio/data/PdpProtocolType.h>
#include <aidl/android/hardware/radio/data/SlicingConfig.h>
#include <log/log.h>

#include <string>
#include <vector>

namespace m86::radio {

using ::ndk::ScopedAStatus;
using aidl::android::hardware::radio::AccessNetwork;

namespace {

const char* ProtocolToString(aidl_data::PdpProtocolType p) {
    switch (p) {
        case aidl_data::PdpProtocolType::IPV6: return "IPV6";
        case aidl_data::PdpProtocolType::IPV4V6: return "IPV4V6";
        case aidl_data::PdpProtocolType::PPP: return "PPP";
        case aidl_data::PdpProtocolType::IP:
        default: return "IP";
    }
}

// Verified in libsitril.so CSetupDataCallRequestData::GetRadioTech (0xa3178):
// values >= 2 have 2 subtracted to recover RIL_RadioTechnology (LTE=14 -> "16").
std::string AccessNetworkToRilTechStr(AccessNetwork an) {
    switch (an) {
        case AccessNetwork::GERAN: return "3";    // GPRS(1) + 2
        case AccessNetwork::UTRAN: return "5";    // UMTS(3) + 2
        case AccessNetwork::CDMA2000: return "6"; // IS95A(4) + 2
        case AccessNetwork::EUTRAN:
        default: return "16";                     // LTE(14) + 2
    }
}

}  // namespace

std::shared_ptr<aidl_data::IRadioDataResponse> RadioData::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioData::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

ScopedAStatus RadioData::setResponseFunctions(
        const std::shared_ptr<aidl_data::IRadioDataResponse>& radioDataResponse,
        const std::shared_ptr<aidl_data::IRadioDataIndication>& radioDataIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioDataResponse;
    }
    RilBridge::Instance().SetDataIndication(slotId_, radioDataIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setupDataCall(
        int32_t serial, AccessNetwork accessNetwork,
        const aidl_data::DataProfileInfo& dataProfileInfo, bool roamingAllowed,
        aidl_data::DataRequestReason reason, const std::vector<aidl_data::LinkAddress>& addresses,
        const std::vector<std::string>& dnses, int32_t pduSessionId,
        const std::optional<aidl_data::SliceInfo>& sliceInfo, bool matchAllRuleAllowed) {
    (void)roamingAllowed;
    (void)reason;
    (void)addresses;
    (void)dnses;
    (void)pduSessionId;
    (void)sliceInfo;
    (void)matchAllRuleAllowed;

    const int32_t clampedProfileId =
            dataProfileInfo.profileId < 0 ? 0 : dataProfileInfo.profileId;
    const bool isRoaming = RilBridge::Instance().IsSlotDataRoaming(slotId_);
    const aidl_data::PdpProtocolType selectedProto =
            (isRoaming && dataProfileInfo.roamingProtocol != aidl_data::PdpProtocolType::UNKNOWN)
                    ? dataProfileInfo.roamingProtocol
                    : dataProfileInfo.protocol;

    std::string radioTech = AccessNetworkToRilTechStr(accessNetwork);
    std::string profile = std::to_string(clampedProfileId);
    std::string apn = dataProfileInfo.apn;
    std::string user = dataProfileInfo.user;
    std::string password = dataProfileInfo.password;
    std::string authType = std::to_string(static_cast<int32_t>(dataProfileInfo.authType));
    std::string proto = ProtocolToString(selectedProto);

    char* args[7] = {
        radioTech.data(),
        profile.data(),
        apn.data(),
        user.empty() ? nullptr : user.data(),
        password.empty() ? nullptr : password.data(),
        authType.data(),
        proto.data(),
    };

    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SETUP_DATA_CALL, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_data::SetupDataCallResult dc{};
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilDataCallResponseV11)) {
                    dc = ConvertDataCall(*static_cast<const SitRilDataCallResponseV11*>(resp));
                }
                if (r) r->setupDataCallResponse(info, dc);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::deactivateDataCall(int32_t serial, int32_t cid,
                                            aidl_data::DataRequestReason reason) {
    std::string cidStr = std::to_string(cid);
    // Legacy RIL disconnect reason: 0 = no specific reason, 1 = radio shut down
    std::string reasonStr =
            (reason == aidl_data::DataRequestReason::SHUTDOWN) ? "1" : "0";
    char* args[2] = {cidStr.data(), reasonStr.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DEACTIVATE_DATA_CALL, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->deactivateDataCallResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::getDataCallList(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DATA_CALL_LIST, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                auto list = (info.error == RadioError::NONE) ? ConvertDataCallList(resp, len)
                                                             : std::vector<aidl_data::SetupDataCallResult>{};
                if (r) r->getDataCallListResponse(info, list);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataAllowed(int32_t serial, bool allow) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_ALLOW_DATA, allow ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setDataAllowedResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setInitialAttachApn(
        int32_t serial, const std::optional<aidl_data::DataProfileInfo>& dpInfo) {
    auto r = GetResponse();
    if (!dpInfo.has_value()) {
        if (r) r->setInitialAttachApnResponse(MakeResponseInfo(serial, RadioError::NONE));
        return ScopedAStatus::ok();
    }

    std::string apn = dpInfo->apn;
    std::string proto = ProtocolToString(dpInfo->protocol);
    std::string user = dpInfo->user;
    std::string password = dpInfo->password;
    SitRilInitialAttachApn raw{
        .apn = apn.data(),
        .protocol = proto.data(),
        .authtype = static_cast<int32_t>(dpInfo->authType),
        .username = user.data(),
        .password = password.data(),
    };
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_INITIAL_ATTACH_APN, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setInitialAttachApnResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataProfile(int32_t serial,
                                        const std::vector<aidl_data::DataProfileInfo>& profiles) {
    auto r = GetResponse();
    if (profiles.empty()) {
        if (r) r->setDataProfileResponse(MakeResponseInfo(serial, RadioError::NONE));
        return ScopedAStatus::ok();
    }

    struct OwnedStrings {
        std::string apn;
        std::string proto;
        std::string user;
        std::string password;
    };
    std::vector<OwnedStrings> strs(profiles.size());
    std::vector<SitRilDataProfileInfo> rawProfiles(profiles.size());
    std::vector<SitRilDataProfileInfo*> ptrs(profiles.size());

    for (size_t i = 0; i < profiles.size(); ++i) {
        strs[i].apn = profiles[i].apn;
        strs[i].proto = ProtocolToString(profiles[i].protocol);
        strs[i].user = profiles[i].user;
        strs[i].password = profiles[i].password;

        rawProfiles[i].profileId = profiles[i].profileId < 0 ? 0 : profiles[i].profileId;
        rawProfiles[i].apn = strs[i].apn.data();
        rawProfiles[i].protocol = strs[i].proto.data();
        rawProfiles[i].authType = static_cast<int32_t>(profiles[i].authType);
        rawProfiles[i].user = strs[i].user.data();
        rawProfiles[i].password = strs[i].password.data();
        rawProfiles[i].type = profiles[i].type;
        rawProfiles[i].maxConnsTime = profiles[i].maxConnsTime;
        rawProfiles[i].maxConns = profiles[i].maxConns;
        rawProfiles[i].waitTime = profiles[i].waitTime;
        rawProfiles[i].enabled = profiles[i].enabled ? 1 : 0;
        ptrs[i] = &rawProfiles[i];
    }

    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_DATA_PROFILE, ptrs.data(),
            ptrs.size() * sizeof(SitRilDataProfileInfo*), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setDataProfileResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataThrottling(int32_t serial,
                                           aidl_data::DataThrottlingAction dataThrottlingAction,
                                           int64_t completionDurationMillis) {
    (void)dataThrottlingAction;
    (void)completionDurationMillis;
    if (auto r = GetResponse()) {
        r->setDataThrottlingResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setUserDataEnabled(int32_t serial, bool enabled) {
    (void)enabled;
    if (auto r = GetResponse()) {
        r->setUserDataEnabledResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setUserDataRoamingEnabled(int32_t serial, bool enabled) {
    (void)enabled;
    if (auto r = GetResponse()) {
        r->setUserDataRoamingEnabledResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::notifyImsDataNetwork(int32_t serial,
                                              const aidl_data::ImsDataNetworkInfo& info) {
    (void)info;
    if (auto r = GetResponse()) {
        r->notifyImsDataNetworkResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::allocatePduSessionId(int32_t serial) {
    if (auto r = GetResponse()) {
        r->allocatePduSessionIdResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                        0);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::releasePduSessionId(int32_t serial, int32_t id) {
    (void)id;
    if (auto r = GetResponse()) {
        r->releasePduSessionIdResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::startHandover(int32_t serial, int32_t callId) {
    (void)callId;
    if (auto r = GetResponse()) {
        r->startHandoverResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::cancelHandover(int32_t serial, int32_t callId) {
    (void)callId;
    if (auto r = GetResponse()) {
        r->cancelHandoverResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::getSlicingConfig(int32_t serial) {
    if (auto r = GetResponse()) {
        aidl_data::SlicingConfig cfg{};
        r->getSlicingConfigResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                    cfg);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::startKeepalive(int32_t serial,
                                        const aidl_data::KeepaliveRequest& keepalive) {
    (void)keepalive;
    if (auto r = GetResponse()) {
        aidl_data::KeepaliveStatus st{};
        r->startKeepaliveResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), st);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::stopKeepalive(int32_t serial, int32_t sessionHandle) {
    (void)sessionHandle;
    if (auto r = GetResponse()) {
        r->stopKeepaliveResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
