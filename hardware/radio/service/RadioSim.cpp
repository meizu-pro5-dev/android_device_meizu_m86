/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-sim"

#include "RadioSim.h"

#include <aidl/android/hardware/radio/sim/CardStatus.h>
#include <aidl/android/hardware/radio/sim/CarrierRestrictions.h>
#include <aidl/android/hardware/radio/sim/IccIoResult.h>
#include <aidl/android/hardware/radio/sim/PhonebookCapacity.h>
#include <log/log.h>

#include <cctype>
#include <cstring>

namespace m86::radio {

using ::ndk::ScopedAStatus;

std::shared_ptr<aidl_sim::IRadioSimResponse> RadioSim::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioSim::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

int32_t RadioSim::ParseIntOrMinusOne(void* resp, size_t len) {
    if (resp && len >= sizeof(int32_t)) {
        int32_t v = -1;
        std::memcpy(&v, resp, sizeof(v));
        return v;
    }
    return -1;
}

aidl_sim::IccIoResult RadioSim::ParseIccIoResult(void* resp, size_t len) {
    aidl_sim::IccIoResult res;
    if (resp && len >= sizeof(SitRilSimIoResponse)) {
        const auto* raw = static_cast<const SitRilSimIoResponse*>(resp);
        res.sw1 = raw->sw1;
        res.sw2 = raw->sw2;
        res.simResponse = SafeStr(raw->simResponse);
    }
    return res;
}

ScopedAStatus RadioSim::setResponseFunctions(
        const std::shared_ptr<aidl_sim::IRadioSimResponse>& radioSimResponse,
        const std::shared_ptr<aidl_sim::IRadioSimIndication>& radioSimIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioSimResponse;
    }
    RilBridge::Instance().SetSimIndication(slotId_, radioSimIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getIccCardStatus(int32_t serial) {
    auto r = GetResponse();
    const int slot = slotId_;
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_SIM_STATUS, nullptr, 0, serial,
            [r, slot](RadioResponseInfo info, void* resp, size_t len) {
                aidl_sim::CardStatus status;
                status.cardState = aidl_sim::CardStatus::STATE_ABSENT;
                status.slotMap.physicalSlotId = slot;
                status.slotMap.portId = 0;
                if (info.error == RadioError::NONE && resp && len >= sizeof(SitRilCardStatusV6)) {
                    const auto* raw = static_cast<const SitRilCardStatusV6*>(resp);
                    RilBridge::Instance().UpdateCachedCardState(slot, raw->card_state);
                    status = ConvertCardStatus(*raw, slot);
                    if (status.cardState == aidl_sim::CardStatus::STATE_PRESENT &&
                        status.iccid.empty()) {
                        RilBridge::Instance().ScheduleIccidRefresh(slot, 300);
                    }
                }
                if (r) r->getIccCardStatusResponse(info, status);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getImsiForApp(int32_t serial, const std::string& aid) {
    std::string aidCopy = aid;
    char* args[1] = {aidCopy.empty() ? nullptr : aidCopy.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_IMSI, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string imsi = (resp && len > 0) ? SafeStr(static_cast<const char*>(resp)) : "";
                if (r) r->getImsiForAppResponse(info, imsi);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccIoForApp(int32_t serial, const aidl_sim::IccIo& iccIo) {
    std::string path = iccIo.path;
    std::string data = iccIo.data;
    std::string pin2 = iccIo.pin2;
    std::string aid = iccIo.aid;

    SitRilSimIoV6 raw{};
    raw.command = iccIo.command;
    raw.fileid = iccIo.fileId;
    raw.path = path.empty() ? nullptr : path.data();
    raw.p1 = iccIo.p1;
    raw.p2 = iccIo.p2;
    raw.p3 = iccIo.p3;
    raw.data = data.empty() ? nullptr : data.data();
    raw.pin2 = pin2.empty() ? nullptr : pin2.data();
    raw.aidPtr = aid.empty() ? nullptr : aid.data();

    auto r = GetResponse();
    const int slot = slotId_;
    const bool isIccidRead = (iccIo.command == 0xB0 && iccIo.fileId == 0x2FE2 && iccIo.p1 == 0 &&
                              iccIo.p2 == 0);
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIM_IO, &raw, sizeof(raw), serial,
            [r, slot, isIccidRead](RadioResponseInfo info, void* resp, size_t len) {
                auto ioRes = ParseIccIoResult(resp, len);
                if (r) r->iccIoForAppResponse(info, ioRes);
                if (isIccidRead && info.error == RadioError::NONE && ioRes.sw1 == 0x90 &&
                    ioRes.sw2 == 0x00 && ioRes.simResponse.size() >= 10 &&
                    (ioRes.simResponse.size() % 2) == 0) {
                    std::string iccid;
                    iccid.reserve(ioRes.simResponse.size());
                    for (size_t i = 0; i < ioRes.simResponse.size(); i += 2) {
                        iccid.push_back(static_cast<char>(
                                std::tolower(static_cast<unsigned char>(ioRes.simResponse[i + 1]))));
                        iccid.push_back(static_cast<char>(
                                std::tolower(static_cast<unsigned char>(ioRes.simResponse[i]))));
                    }
                    RilBridge::Instance().UpdateCachedSlotIccid(slot, iccid);
                }
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccOpenLogicalChannel(int32_t serial, const std::string& aid, int32_t p2) {
    (void)p2;
    std::string aidCopy = aid;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIM_OPEN_CHANNEL, aidCopy.data(), aidCopy.size() + 1, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t channelId = 0;
                std::vector<uint8_t> selectResp;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    const auto* ints = static_cast<const int32_t*>(resp);
                    const size_t n = len / sizeof(int32_t);
                    channelId = ints[0];
                    if (n > 1) {
                        selectResp.reserve(n - 1);
                        for (size_t i = 1; i < n; ++i) {
                            selectResp.push_back(static_cast<uint8_t>(ints[i] & 0xFF));
                        }
                    }
                }
                if (r) r->iccOpenLogicalChannelResponse(info, channelId, selectResp);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccCloseLogicalChannel(int32_t serial, int32_t channelId) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SIM_CLOSE_CHANNEL, channelId, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->iccCloseLogicalChannelResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccCloseLogicalChannelWithSessionInfo(
        int32_t serial, const aidl_sim::SessionInfo& recordInfo) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SIM_CLOSE_CHANNEL, recordInfo.sessionId, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->iccCloseLogicalChannelWithSessionInfoResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccTransmitApduBasicChannel(int32_t serial,
                                                    const aidl_sim::SimApdu& message) {
    std::string data = message.data;
    SitRilSimApdu raw{
        .sessionid = message.sessionId,
        .cla = message.cla,
        .instruction = message.instruction,
        .p1 = message.p1,
        .p2 = message.p2,
        .p3 = message.p3,
        .data = data.empty() ? nullptr : data.data(),
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIM_TRANSMIT_APDU_BASIC, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->iccTransmitApduBasicChannelResponse(info, ParseIccIoResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccTransmitApduLogicalChannel(int32_t serial,
                                                      const aidl_sim::SimApdu& message) {
    std::string data = message.data;
    SitRilSimApdu raw{
        .sessionid = message.sessionId,
        .cla = message.cla,
        .instruction = message.instruction,
        .p1 = message.p1,
        .p2 = message.p2,
        .p3 = message.p3,
        .data = data.empty() ? nullptr : data.data(),
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIM_TRANSMIT_APDU_CHANNEL, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->iccTransmitApduLogicalChannelResponse(info, ParseIccIoResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                                    const std::string& authData,
                                                    const std::string& aid) {
    (void)authContext;
    (void)aid;
    // Verified in libsitril.so CRilParser table (0xef408) & SimService::DoGetSimAuth
    // (0x89a14): req 125 maps to CRilParser::CreateString (base64 challenge string)
    // and returns a RilDataString hex auth response via BuildSimGetIsimAuthResponse.
    std::string dataCopy = authData;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIM_AUTHENTICATION, dataCopy.data(), dataCopy.size() + 1, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_sim::IccIoResult res{};
                if (info.error == RadioError::NONE && resp && len > 0) {
                    res.sw1 = 0x90;
                    res.sw2 = 0x00;
                    res.simResponse = SafeStr(static_cast<const char*>(resp));
                }
                if (r) r->requestIccSimAuthenticationResponse(info, res);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPinForApp(int32_t serial, const std::string& pin,
                                           const std::string& aid) {
    std::string p = pin;
    std::string a = aid;
    char* args[2] = {p.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_SIM_PIN, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->supplyIccPinForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPukForApp(int32_t serial, const std::string& puk,
                                           const std::string& pin, const std::string& aid) {
    std::string u = puk;
    std::string p = pin;
    std::string a = aid;
    char* args[3] = {u.data(), p.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_SIM_PUK, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->supplyIccPukForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPin2ForApp(int32_t serial, const std::string& pin2,
                                            const std::string& aid) {
    std::string p = pin2;
    std::string a = aid;
    char* args[2] = {p.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_SIM_PIN2, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->supplyIccPin2ForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPuk2ForApp(int32_t serial, const std::string& puk2,
                                            const std::string& pin2, const std::string& aid) {
    std::string u = puk2;
    std::string p = pin2;
    std::string a = aid;
    char* args[3] = {u.data(), p.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_SIM_PUK2, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->supplyIccPuk2ForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                           const std::string& newPin, const std::string& aid) {
    std::string o = oldPin;
    std::string n = newPin;
    std::string a = aid;
    char* args[3] = {o.data(), n.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_CHANGE_SIM_PIN, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->changeIccPinForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::changeIccPin2ForApp(int32_t serial, const std::string& oldPin2,
                                            const std::string& newPin2, const std::string& aid) {
    std::string o = oldPin2;
    std::string n = newPin2;
    std::string a = aid;
    char* args[3] = {o.data(), n.data(), a.empty() ? nullptr : a.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_CHANGE_SIM_PIN2, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->changeIccPin2ForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getFacilityLockForApp(int32_t serial, const std::string& facility,
                                              const std::string& password, int32_t serviceClass,
                                              const std::string& appId) {
    std::string f = facility;
    std::string pw = password;
    std::string sc = std::to_string(serviceClass);
    std::string aid = appId;
    char* args[4] = {f.data(), pw.data(), sc.data(), aid.empty() ? nullptr : aid.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_FACILITY_LOCK, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t val = 0;
                if (resp && len >= sizeof(int32_t)) std::memcpy(&val, resp, sizeof(val));
                if (r) r->getFacilityLockForAppResponse(info, val);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setFacilityLockForApp(int32_t serial, const std::string& facility,
                                              bool lockState, const std::string& passwd,
                                              int32_t serviceClass, const std::string& appId) {
    std::string f = facility;
    std::string lockStr = lockState ? "1" : "0";
    std::string pw = passwd;
    std::string sc = std::to_string(serviceClass);
    std::string aid = appId;
    char* args[5] = {f.data(), lockStr.data(), pw.data(), sc.data(),
                     aid.empty() ? nullptr : aid.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_FACILITY_LOCK, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->setFacilityLockForAppResponse(info, ParseIntOrMinusOne(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplySimDepersonalization(int32_t serial,
                                                   aidl_sim::PersoSubstate persoType,
                                                   const std::string& controlKey) {
    std::string key = controlKey;
    char* args[1] = {key.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_NETWORK_DEPERSONALIZATION, args, sizeof(args), serial,
            [r, persoType](RadioResponseInfo info, void* resp, size_t len) {
                if (r) {
                    r->supplySimDepersonalizationResponse(info, persoType,
                                                          ParseIntOrMinusOne(resp, len));
                }
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setUiccSubscription(int32_t serial,
                                            const aidl_sim::SelectUiccSub& uiccSub) {
    SitRilSelectUiccSub raw{
        .slot = uiccSub.slot,
        .app_index = uiccSub.appIndex,
        .sub_type = uiccSub.subType,
        .act_status = uiccSub.actStatus,
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_UICC_SUBSCRIPTION, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setUiccSubscriptionResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::reportStkServiceIsRunning(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_REPORT_STK_SERVICE_IS_RUNNING, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->reportStkServiceIsRunningResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendEnvelope(int32_t serial, const std::string& command) {
    std::string cmd = command;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_STK_SEND_ENVELOPE_COMMAND, cmd.data(), cmd.size() + 1, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string out = (resp && len > 0) ? SafeStr(static_cast<const char*>(resp)) : "";
                if (r) r->sendEnvelopeResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendEnvelopeWithStatus(int32_t serial, const std::string& contents) {
    std::string cmd = contents;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_STK_SEND_ENVELOPE_WITH_STATUS, cmd.data(), cmd.size() + 1, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->sendEnvelopeWithStatusResponse(info, ParseIccIoResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendTerminalResponseToSim(int32_t serial,
                                                  const std::string& commandResponse) {
    std::string cmd = commandResponse;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_STK_SEND_TERMINAL_RESPONSE, cmd.data(), cmd.size() + 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->sendTerminalResponseToSimResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::areUiccApplicationsEnabled(int32_t serial) {
    bool enabled = true;
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled = uiccAppsEnabled_;
    }
    if (auto r = GetResponse()) {
        r->areUiccApplicationsEnabledResponse(MakeResponseInfo(serial, RadioError::NONE), enabled);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::enableUiccApplications(int32_t serial, bool enable) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        uiccAppsEnabled_ = enable;
    }
    if (auto r = GetResponse()) {
        r->enableUiccApplicationsResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getAllowedCarriers(int32_t serial) {
    if (auto r = GetResponse()) {
        aidl_sim::CarrierRestrictions cr{};
        r->getAllowedCarriersResponse(MakeResponseInfo(serial, RadioError::NONE), cr,
                                      aidl_sim::SimLockMultiSimPolicy::NO_MULTISIM_POLICY);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setAllowedCarriers(int32_t serial,
                                           const aidl_sim::CarrierRestrictions& carriers,
                                           aidl_sim::SimLockMultiSimPolicy multiSimPolicy) {
    (void)carriers;
    (void)multiSimPolicy;
    if (auto r = GetResponse()) {
        r->setAllowedCarriersResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setCarrierInfoForImsiEncryption(
        int32_t serial, const aidl_sim::ImsiEncryptionInfo& imsiEncryptionInfo) {
    (void)imsiEncryptionInfo;
    if (auto r = GetResponse()) {
        r->setCarrierInfoForImsiEncryptionResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setSimCardPower(int32_t serial, aidl_sim::CardPowerState powerUp) {
    (void)powerUp;
    if (auto r = GetResponse()) {
        r->setSimCardPowerResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getCdmaSubscription(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getCdmaSubscriptionResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                       "", "", "", "", "");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getCdmaSubscriptionSource(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getCdmaSubscriptionSourceResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                aidl_sim::CdmaSubscriptionSource::RUIM_SIM);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setCdmaSubscriptionSource(int32_t serial,
                                                  aidl_sim::CdmaSubscriptionSource cdmaSub) {
    (void)cdmaSub;
    if (auto r = GetResponse()) {
        r->setCdmaSubscriptionSourceResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getSimPhonebookCapacity(int32_t serial) {
    if (auto r = GetResponse()) {
        aidl_sim::PhonebookCapacity cap{};
        r->getSimPhonebookCapacityResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), cap);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getSimPhonebookRecords(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getSimPhonebookRecordsResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::updateSimPhonebookRecords(
        int32_t serial, const aidl_sim::PhonebookRecordInfo& recordInfo) {
    (void)recordInfo;
    if (auto r = GetResponse()) {
        r->updateSimPhonebookRecordsResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), 0);
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
