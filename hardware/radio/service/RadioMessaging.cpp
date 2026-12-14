/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-msg"

#include "RadioMessaging.h"

#include <aidl/android/hardware/radio/RadioTechnologyFamily.h>
#include <aidl/android/hardware/radio/messaging/SendSmsResult.h>
#include <log/log.h>

#include <cstring>
#include <vector>

namespace m86::radio {

using ::ndk::ScopedAStatus;
using aidl::android::hardware::radio::RadioTechnologyFamily;

std::shared_ptr<aidl_messaging::IRadioMessagingResponse> RadioMessaging::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioMessaging::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

aidl_messaging::SendSmsResult RadioMessaging::ParseSendSmsResult(void* resp, size_t len) {
    aidl_messaging::SendSmsResult out;
    out.messageRef = -1;
    out.errorCode = -1;
    if (resp && len >= sizeof(SitRilSmsResponse)) {
        const auto* raw = static_cast<const SitRilSmsResponse*>(resp);
        out.messageRef = raw->messageRef;
        out.ackPDU = SafeStr(raw->ackPDU);
        out.errorCode = raw->errorCode;
    }
    return out;
}

ScopedAStatus RadioMessaging::setResponseFunctions(
        const std::shared_ptr<aidl_messaging::IRadioMessagingResponse>& radioMessagingResponse,
        const std::shared_ptr<aidl_messaging::IRadioMessagingIndication>&
                radioMessagingIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioMessagingResponse;
    }
    RilBridge::Instance().SetMessagingIndication(slotId_, radioMessagingIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendSms(int32_t serial,
                                      const aidl_messaging::GsmSmsMessage& message) {
    std::string smsc = message.smscPdu;
    std::string pdu = message.pdu;
    char* args[2] = {smsc.empty() ? nullptr : smsc.data(), pdu.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SEND_SMS, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->sendSmsResponse(info, ParseSendSmsResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendSmsExpectMore(int32_t serial,
                                                const aidl_messaging::GsmSmsMessage& message) {
    std::string smsc = message.smscPdu;
    std::string pdu = message.pdu;
    char* args[2] = {smsc.empty() ? nullptr : smsc.data(), pdu.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SEND_SMS_EXPECT_MORE, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->sendSmsExpectMoreResponse(info, ParseSendSmsResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendImsSms(int32_t serial,
                                         const aidl_messaging::ImsSmsMessage& message) {
    auto r = GetResponse();
    if (message.tech != RadioTechnologyFamily::THREE_GPP || message.gsmMessage.empty()) {
        if (r) {
            aidl_messaging::SendSmsResult empty{};
            r->sendImsSmsResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                  empty);
        }
        return ScopedAStatus::ok();
    }

    struct SitImsSmsMessage {
        int32_t tech;        // 1 = RADIO_TECH_3GPP
        uint8_t retry;
        int32_t messageRef;
        char** gsmMessage;
    };

    std::string smsc = message.gsmMessage[0].smscPdu;
    std::string pdu = message.gsmMessage[0].pdu;
    char* gsmArgs[2] = {smsc.empty() ? nullptr : smsc.data(), pdu.data()};
    SitImsSmsMessage raw{
        .tech = 1,
        .retry = static_cast<uint8_t>(message.retry ? 1 : 0),
        .messageRef = message.messageRef,
        .gsmMessage = gsmArgs,
    };

    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_IMS_SEND_SMS, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                if (r) r->sendImsSmsResponse(info, ParseSendSmsResult(resp, len));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::acknowledgeLastIncomingGsmSms(
        int32_t serial, bool success, aidl_messaging::SmsAcknowledgeFailCause cause) {
    int32_t args[2] = {success ? 1 : 0, static_cast<int32_t>(cause)};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SMS_ACKNOWLEDGE, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->acknowledgeLastIncomingGsmSmsResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                               const std::string& ackPdu) {
    std::string okStr = success ? "1" : "0";
    std::string pdu = ackPdu;
    char* args[2] = {okStr.data(), pdu.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ACKNOWLEDGE_INCOMING_GSM_SMS_WITH_PDU, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->acknowledgeIncomingGsmSmsWithPduResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getSmscAddress(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_SMSC_ADDRESS, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string smsc = (resp && len > 0) ? SafeStr(static_cast<const char*>(resp)) : "";
                if (r) r->getSmscAddressResponse(info, smsc);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setSmscAddress(int32_t serial, const std::string& smsc) {
    std::string s = smsc;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_SMSC_ADDRESS, s.data(), s.size() + 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setSmscAddressResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::writeSmsToSim(int32_t serial,
                                            const aidl_messaging::SmsWriteArgs& smsWriteArgs) {
    std::string pdu = smsWriteArgs.pdu;
    std::string smsc = smsWriteArgs.smsc;
    SitRilSmsWriteArgs raw{
        .status = smsWriteArgs.status,
        .pdu = pdu.data(),
        .smsc = smsc.empty() ? nullptr : smsc.data(),
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_WRITE_SMS_TO_SIM, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t idx = -1;
                if (resp && len >= sizeof(int32_t)) std::memcpy(&idx, resp, sizeof(idx));
                if (r) r->writeSmsToSimResponse(info, idx);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnSim(int32_t serial, int32_t index) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_DELETE_SMS_ON_SIM, index, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->deleteSmsOnSimResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::reportSmsMemoryStatus(int32_t serial, bool available) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_REPORT_SMS_MEMORY_STATUS, available ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->reportSmsMemoryStatusResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getGsmBroadcastConfig(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GSM_GET_BROADCAST_SMS_CONFIG, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_messaging::GsmBroadcastSmsConfigInfo> cfgs;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilGsmBroadcastSmsConfigInfo*)) {
                    const auto* ptrs =
                            static_cast<const SitRilGsmBroadcastSmsConfigInfo* const*>(resp);
                    const size_t n = len / sizeof(SitRilGsmBroadcastSmsConfigInfo*);
                    cfgs.reserve(n);
                    for (size_t i = 0; i < n; ++i) {
                        if (!ptrs[i]) continue;
                        aidl_messaging::GsmBroadcastSmsConfigInfo item;
                        item.fromServiceId = ptrs[i]->fromServiceId;
                        item.toServiceId = ptrs[i]->toServiceId;
                        item.fromCodeScheme = ptrs[i]->fromCodeScheme;
                        item.toCodeScheme = ptrs[i]->toCodeScheme;
                        item.selected = (ptrs[i]->selected != 0);
                        cfgs.push_back(item);
                    }
                }
                if (r) r->getGsmBroadcastConfigResponse(info, cfgs);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastConfig(
        int32_t serial, const std::vector<aidl_messaging::GsmBroadcastSmsConfigInfo>& configInfo) {
    std::vector<SitRilGsmBroadcastSmsConfigInfo> items(configInfo.size());
    std::vector<SitRilGsmBroadcastSmsConfigInfo*> ptrs(configInfo.size());
    for (size_t i = 0; i < configInfo.size(); ++i) {
        items[i].fromServiceId = configInfo[i].fromServiceId;
        items[i].toServiceId = configInfo[i].toServiceId;
        items[i].fromCodeScheme = configInfo[i].fromCodeScheme;
        items[i].toCodeScheme = configInfo[i].toCodeScheme;
        items[i].selected = configInfo[i].selected ? 1 : 0;
        ptrs[i] = &items[i];
    }
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GSM_SET_BROADCAST_SMS_CONFIG, ptrs.empty() ? nullptr : ptrs.data(),
            ptrs.size() * sizeof(SitRilGsmBroadcastSmsConfigInfo*), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setGsmBroadcastConfigResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastActivation(int32_t serial, bool activate) {
    // Legacy RIL: 0 = activate, 1 = turn off
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_GSM_SMS_BROADCAST_ACTIVATION, activate ? 0 : 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setGsmBroadcastActivationResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

// ---- Unsupported Legacy CDMA SMS APIs ----

ScopedAStatus RadioMessaging::sendCdmaSms(int32_t serial,
                                          const aidl_messaging::CdmaSmsMessage& sms) {
    (void)sms;
    if (auto r = GetResponse()) {
        aidl_messaging::SendSmsResult empty{};
        r->sendCdmaSmsResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), empty);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendCdmaSmsExpectMore(int32_t serial,
                                                    const aidl_messaging::CdmaSmsMessage& sms) {
    (void)sms;
    if (auto r = GetResponse()) {
        aidl_messaging::SendSmsResult empty{};
        r->sendCdmaSmsExpectMoreResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                         empty);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::acknowledgeLastIncomingCdmaSms(
        int32_t serial, const aidl_messaging::CdmaSmsAck& smsAck) {
    (void)smsAck;
    if (auto r = GetResponse()) {
        r->acknowledgeLastIncomingCdmaSmsResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::writeSmsToRuim(int32_t serial,
                                             const aidl_messaging::CdmaSmsWriteArgs& cdmaSms) {
    (void)cdmaSms;
    if (auto r = GetResponse()) {
        r->writeSmsToRuimResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), -1);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnRuim(int32_t serial, int32_t index) {
    (void)index;
    if (auto r = GetResponse()) {
        r->deleteSmsOnRuimResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getCdmaBroadcastConfig(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getCdmaBroadcastConfigResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastConfig(
        int32_t serial,
        const std::vector<aidl_messaging::CdmaBroadcastSmsConfigInfo>& configInfo) {
    (void)configInfo;
    if (auto r = GetResponse()) {
        r->setCdmaBroadcastConfigResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastActivation(int32_t serial, bool activate) {
    (void)activate;
    if (auto r = GetResponse()) {
        r->setCdmaBroadcastActivationResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
