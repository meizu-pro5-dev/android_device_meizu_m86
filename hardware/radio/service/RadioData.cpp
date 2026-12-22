/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-data"

#include "RadioData.h"
#include "sitril_compat_shim.h"

#include <aidl/android/hardware/radio/AccessNetwork.h>
#include <aidl/android/hardware/radio/data/ApnTypes.h>
#include <aidl/android/hardware/radio/data/KeepaliveStatus.h>
#include <aidl/android/hardware/radio/data/PdpProtocolType.h>
#include <aidl/android/hardware/radio/data/SlicingConfig.h>
#include <log/log.h>

#include <cctype>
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

bool IsImsApnName(const std::string& apn) {
    if (apn.size() != 3) return false;
    return std::tolower(static_cast<unsigned char>(apn[0])) == 'i' &&
           std::tolower(static_cast<unsigned char>(apn[1])) == 'm' &&
           std::tolower(static_cast<unsigned char>(apn[2])) == 's';
}

std::string ApnTypesBitmapToString(uint32_t bitmap) {
    static constexpr struct {
        aidl_data::ApnTypes flag;
        const char* name;
    } kTypes[] = {
        {aidl_data::ApnTypes::IA, "ia"},
        {aidl_data::ApnTypes::DEFAULT, "default"},
        {aidl_data::ApnTypes::IMS, "ims"},
        {aidl_data::ApnTypes::SUPL, "supl"},
        {aidl_data::ApnTypes::MMS, "mms"},
        {aidl_data::ApnTypes::HIPRI, "hipri"},
        {aidl_data::ApnTypes::DUN, "dun"},
        {aidl_data::ApnTypes::FOTA, "fota"},
        {aidl_data::ApnTypes::EMERGENCY, "emergency"},
    };
    std::string out;
    for (const auto& entry : kTypes) {
        if ((bitmap & static_cast<uint32_t>(entry.flag)) != 0) {
            if (!out.empty()) out.push_back(',');
            out.append(entry.name);
        }
    }
    return out.empty() ? "default,ia" : out;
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

    // Verified in libsitril.so ProtocolPsBuilder::BuildSetupDataCall (0xb4e04):
    // libsitril.so ONLY sets LTE ESM PCO P-CSCF request flag (PCSCF req = 1) when
    // dataProfile == 2 (RIL_DATA_PROFILE_IMS) or 1001 (0x3e9, Emergency IMS).
    const uint32_t apnTypes = static_cast<uint32_t>(dataProfileInfo.supportedApnTypesBitmap);
    const bool isEmergencyApn =
            (apnTypes & static_cast<uint32_t>(aidl_data::ApnTypes::EMERGENCY)) != 0;
    const bool isDefaultApn =
            (apnTypes & static_cast<uint32_t>(aidl_data::ApnTypes::DEFAULT)) != 0;
    const bool isImsApn =
            (!isDefaultApn && (apnTypes & static_cast<uint32_t>(aidl_data::ApnTypes::IMS)) != 0) ||
            IsImsApnName(dataProfileInfo.apn);

    int32_t selectedProfileId = static_cast<int32_t>(dataProfileInfo.profileId);
    if (isEmergencyApn) {
        selectedProfileId = 1001;  // RIL_DATA_PROFILE_EMERGENCY (0x3e9)
    } else if (isImsApn) {
        selectedProfileId = 2;     // RIL_DATA_PROFILE_IMS
    } else if (selectedProfileId < 0) {
        selectedProfileId = 0;     // RIL_DATA_PROFILE_DEFAULT
    }

    const bool isRoaming = RilBridge::Instance().IsSlotDataRoaming(slotId_);
    const aidl_data::PdpProtocolType selectedProto =
            (isRoaming && dataProfileInfo.roamingProtocol != aidl_data::PdpProtocolType::UNKNOWN)
                    ? dataProfileInfo.roamingProtocol
                    : dataProfileInfo.protocol;

    std::string radioTech = AccessNetworkToRilTechStr(accessNetwork);
    std::string profile = std::to_string(selectedProfileId);
    std::string apn = dataProfileInfo.apn;
    std::string user = dataProfileInfo.user;
    std::string password = dataProfileInfo.password;
    std::string authType = std::to_string(static_cast<int32_t>(dataProfileInfo.authType));
    std::string proto = ProtocolToString(selectedProto);

    ALOGI("slot%d setupDataCall: apn=%s profile=%s proto=%s tech=%s apnTypes=0x%x", slotId_ + 1,
          apn.c_str(), profile.c_str(), proto.c_str(), radioTech.c_str(), apnTypes);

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
    const int slot = slotId_;
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SETUP_DATA_CALL, args, sizeof(args), serial,
            [r, slot, apn, selectedProfileId](RadioResponseInfo info, void* resp, size_t len) {
                aidl_data::SetupDataCallResult dc{};
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilDataCallResponseV11)) {
                    dc = ConvertDataCall(*static_cast<const SitRilDataCallResponseV11*>(resp));
                }
                ALOGI("slot%d setupDataCall(%s, prof=%d) -> err=%d cause=%d cid=%d ifname=%s "
                      "addrs=%zu pcscf=%zu",
                      slot + 1, apn.c_str(), selectedProfileId, static_cast<int>(info.error),
                      static_cast<int>(dc.cause), dc.cid, dc.ifname.c_str(), dc.addresses.size(),
                      dc.pcscf.size());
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
        sitril_shim_clear_initial_attach_apn(slotId_);
        if (r) r->setInitialAttachApnResponse(MakeResponseInfo(serial, RadioError::NONE));
        return ScopedAStatus::ok();
    }

    const bool isRoaming = RilBridge::Instance().IsSlotDataRoaming(slotId_);
    const aidl_data::PdpProtocolType selectedProto =
            (isRoaming && dpInfo->roamingProtocol != aidl_data::PdpProtocolType::UNKNOWN)
                    ? dpInfo->roamingProtocol
                    : dpInfo->protocol;

    std::string numeric = RilBridge::Instance().GetSimOperatorNumeric(slotId_);
    std::string apn = dpInfo->apn;
    std::string proto = ProtocolToString(selectedProto);
    std::string type =
            ApnTypesBitmapToString(static_cast<uint32_t>(dpInfo->supportedApnTypesBitmap));
    std::string user = dpInfo->user;
    std::string password = dpInfo->password;
    const int32_t authType = static_cast<int32_t>(dpInfo->authType);

    // Populate the in-memory virtual telephony.db carriers table before calling
    // libsitril.so so PsService::DoRefreshInitialAttachApn() resolves this APN
    // and pushes RCM 0x603 (SIT_SET_INITIAL_ATTACH_APN) to Shannon 333.
    sitril_shim_set_initial_attach_apn(slotId_, numeric.c_str(), apn.c_str(), type.c_str(),
                                       proto.c_str(), user.c_str(), password.c_str(), authType);
    ALOGI("slot%d setInitialAttachApn: numeric=%s apn=%s type=%s proto=%s roaming=%d auth=%d",
          slotId_ + 1, numeric.empty() ? "*" : numeric.c_str(), apn.c_str(), type.c_str(),
          proto.c_str(), isRoaming ? 1 : 0, authType);

    SitRilInitialAttachApn raw{
        .apn = apn.data(),
        .protocol = proto.data(),
        .authtype = authType,
        .username = user.data(),
        .password = password.data(),
    };
    const int slot = slotId_;
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_INITIAL_ATTACH_APN, &raw, sizeof(raw), serial,
            [r, slot, apn, proto](RadioResponseInfo info, void*, size_t) {
                ALOGI("slot%d setInitialAttachApn(%s, %s) -> err=%d", slot + 1, apn.c_str(),
                      proto.c_str(), static_cast<int>(info.error));
                if (r) r->setInitialAttachApnResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataProfile(int32_t serial,
                                        const std::vector<aidl_data::DataProfileInfo>& profiles) {
    (void)profiles;
    // Flyme 8 libsitril.so does not implement SIT_REQ_SET_DATA_PROFILE (req 128)
    // and always returns GENERIC_FAILURE. Report REQUEST_NOT_SUPPORTED cleanly.
    if (auto r = GetResponse()) {
        r->setDataProfileResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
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
    ALOGI("slot%d notifyImsDataNetwork received", slotId_ + 1);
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
