/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-voice"

#include "RadioVoice.h"

#include <aidl/android/hardware/radio/voice/AudioQuality.h>
#include <aidl/android/hardware/radio/voice/Call.h>
#include <aidl/android/hardware/radio/voice/ClipStatus.h>
#include <aidl/android/hardware/radio/voice/LastCallFailCause.h>
#include <aidl/android/hardware/radio/voice/LastCallFailCauseInfo.h>
#include <aidl/android/hardware/radio/voice/UusInfo.h>
#include <log/log.h>

#include <cstring>
#include <vector>

namespace m86::radio {

using ::ndk::ScopedAStatus;

std::shared_ptr<aidl_voice::IRadioVoiceResponse> RadioVoice::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioVoice::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

ScopedAStatus RadioVoice::setResponseFunctions(
        const std::shared_ptr<aidl_voice::IRadioVoiceResponse>& radioVoiceResponse,
        const std::shared_ptr<aidl_voice::IRadioVoiceIndication>& radioVoiceIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioVoiceResponse;
    }
    RilBridge::Instance().SetVoiceIndication(slotId_, radioVoiceIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCurrentCalls(int32_t serial) {
    auto r = GetResponse();
    const int slot = slotId_;
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_CURRENT_CALLS, nullptr, 0, serial,
            [r, slot](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_voice::Call> calls;
                if (info.error == RadioError::NONE && resp && len >= sizeof(SitRilCall*)) {
                    const auto* ptrs = static_cast<const SitRilCall* const*>(resp);
                    const size_t n = len / sizeof(SitRilCall*);
                    calls.reserve(n);
                    for (size_t i = 0; i < n; ++i) {
                        const SitRilCall* c = ptrs[i];
                        if (!c) continue;
                        aidl_voice::Call item;
                        item.state = c->state;
                        item.index = c->index;
                        item.toa = c->toa;
                        item.isMpty = (c->isMpty != 0);
                        item.isMT = (c->isMT != 0);
                        item.als = static_cast<int8_t>(c->als);
                        item.isVoice = (c->isVoice != 0);
                        item.isVoicePrivacy = (c->isVoicePrivacy != 0);
                        item.number = SafeStr(c->number);
                        item.numberPresentation = c->numberPresentation;
                        item.name = SafeStr(c->name);
                        item.namePresentation = c->namePresentation;
                        item.audioQuality = (c->isVoice != 0 &&
                                             RilBridge::Instance().IsWbAmrActiveForSlot(slot))
                                                    ? aidl_voice::AudioQuality::AMR_WB
                                                    : aidl_voice::AudioQuality::UNSPECIFIED;
                        if (c->uusInfo) {
                            aidl_voice::UusInfo u;
                            u.uusType = c->uusInfo->uusType;
                            u.uusDcs = c->uusInfo->uusDcs;
                            if (c->uusInfo->uusData && c->uusInfo->uusLength > 0) {
                                u.uusData.assign(c->uusInfo->uusData,
                                                 static_cast<size_t>(c->uusInfo->uusLength));
                            }
                            item.uusInfo.push_back(std::move(u));
                        }
                        calls.push_back(std::move(item));
                    }
                }
                if (info.error == RadioError::NONE && calls.empty()) {
                    // Only clear WB-AMR if this slot currently owns it (DSDS-safe)
                    RilBridge::Instance().ClearWbAmrForSlot(slot);
                }
                if (r) r->getCurrentCallsResponse(info, calls);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::dial(int32_t serial, const aidl_voice::Dial& dialInfo) {
    std::string addr = dialInfo.address;
    std::string uusData;
    SitRilUusInfo uus{};
    SitRilUusInfo* uusPtr = nullptr;
    if (!dialInfo.uusInfo.empty()) {
        uusData = dialInfo.uusInfo[0].uusData;
        uus.uusType = dialInfo.uusInfo[0].uusType;
        uus.uusDcs = dialInfo.uusInfo[0].uusDcs;
        uus.uusLength = static_cast<int32_t>(uusData.size());
        uus.uusData = uusData.empty() ? nullptr : uusData.data();
        uusPtr = &uus;
    }

    // Verified 32-byte Samsung SIT RIL_Dial with callType at +0x18
    SitRilDial raw{
        .address = addr.data(),
        .clir = dialInfo.clir,
        .uusInfo = uusPtr,
        .callType = SIT_DIAL_CALL_TYPE_VOICE,
    };

    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DIAL, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->dialResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::emergencyDial(int32_t serial, const aidl_voice::Dial& dialInfo,
                                        int32_t categories, const std::vector<std::string>& urns,
                                        aidl_voice::EmergencyCallRouting routing,
                                        bool hasKnownUserIntentEmergency, bool isTesting) {
    (void)categories;
    (void)urns;
    (void)hasKnownUserIntentEmergency;

    const bool useNormalCall =
            isTesting || (routing == aidl_voice::EmergencyCallRouting::NORMAL);
    std::string addr = dialInfo.address;
    SitRilDial raw{
        .address = addr.data(),
        .clir = dialInfo.clir,
        .uusInfo = nullptr,
        .callType = useNormalCall ? SIT_DIAL_CALL_TYPE_VOICE : SIT_DIAL_CALL_TYPE_EMERGENCY,
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DIAL, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->emergencyDialResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::acceptCall(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ANSWER, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->acceptCallResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangup(int32_t serial, int32_t gsmIndex) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_HANGUP, gsmIndex, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->hangupConnectionResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangupWaitingOrBackground(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_HANGUP_WAITING_OR_BACKGROUND, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->hangupWaitingOrBackgroundResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangupForegroundResumeBackground(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_HANGUP_FOREGROUND_RESUME_BACKGROUND, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->hangupForegroundResumeBackgroundResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::switchWaitingOrHoldingAndActive(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SWITCH_WAITING_OR_HOLDING_AND_ACTIVE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->switchWaitingOrHoldingAndActiveResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::conference(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_CONFERENCE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->conferenceResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::rejectCall(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_UDUB, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->rejectCallResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::separateConnection(int32_t serial, int32_t gsmIndex) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SEPARATE_CONNECTION, gsmIndex, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->separateConnectionResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::explicitCallTransfer(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_EXPLICIT_CALL_TRANSFER, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->explicitCallTransferResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getLastCallFailCause(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_LAST_CALL_FAIL_CAUSE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_voice::LastCallFailCauseInfo out;
                out.causeCode = aidl_voice::LastCallFailCause::ERROR_UNSPECIFIED;
                if (info.error == RadioError::NONE && resp) {
                    if (len >= sizeof(SitRilLastCallFailCauseInfo)) {
                        const auto* raw = static_cast<const SitRilLastCallFailCauseInfo*>(resp);
                        out.causeCode = static_cast<aidl_voice::LastCallFailCause>(raw->cause_code);
                        out.vendorCause = SafeStr(raw->vendor_cause);
                    } else if (len >= sizeof(int32_t)) {
                        int32_t code = 0;
                        std::memcpy(&code, resp, sizeof(code));
                        out.causeCode = static_cast<aidl_voice::LastCallFailCause>(code);
                    }
                }
                if (r) r->getLastCallFailCauseResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendDtmf(int32_t serial, const std::string& s) {
    std::string tone = s;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DTMF, tone.data(), tone.size() + 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->sendDtmfResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::startDtmf(int32_t serial, const std::string& s) {
    std::string tone = s;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DTMF_START, tone.data(), tone.size() + 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->startDtmfResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::stopDtmf(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DTMF_STOP, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->stopDtmfResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setMute(int32_t serial, bool enable) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_MUTE, enable ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setMuteResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getMute(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_MUTE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t m = 0;
                if (resp && len >= sizeof(int32_t)) std::memcpy(&m, resp, sizeof(m));
                if (r) r->getMuteResponse(info, m != 0);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getClip(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_CLIP, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t v = static_cast<int32_t>(aidl_voice::ClipStatus::UNKNOWN);
                if (resp && len >= sizeof(int32_t)) std::memcpy(&v, resp, sizeof(v));
                if (r) r->getClipResponse(info, static_cast<aidl_voice::ClipStatus>(v));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getClir(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_CLIR, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t n = 0;
                int32_t m = 0;
                if (resp && len >= 2 * sizeof(int32_t)) {
                    const auto* ints = static_cast<const int32_t*>(resp);
                    n = ints[0];
                    m = ints[1];
                }
                if (r) r->getClirResponse(info, n, m);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setClir(int32_t serial, int32_t status) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_CLIR, status, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setClirResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCallForwardStatus(int32_t serial,
                                               const aidl_voice::CallForwardInfo& callInfo) {
    std::string num = callInfo.number;
    SitRilCallForwardInfo raw{
        .status = callInfo.status,
        .reason = callInfo.reason,
        .serviceClass = callInfo.serviceClass,
        .toa = callInfo.toa,
        .number = num.empty() ? nullptr : num.data(),
        .timeSeconds = callInfo.timeSeconds,
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_CALL_FORWARD_STATUS, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_voice::CallForwardInfo> list;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilCallForwardInfo*)) {
                    const auto* ptrs = static_cast<const SitRilCallForwardInfo* const*>(resp);
                    const size_t n = len / sizeof(SitRilCallForwardInfo*);
                    list.reserve(n);
                    for (size_t i = 0; i < n; ++i) {
                        if (!ptrs[i]) continue;
                        aidl_voice::CallForwardInfo cf;
                        cf.status = ptrs[i]->status;
                        cf.reason = ptrs[i]->reason;
                        cf.serviceClass = ptrs[i]->serviceClass;
                        cf.toa = ptrs[i]->toa;
                        cf.number = SafeStr(ptrs[i]->number);
                        cf.timeSeconds = ptrs[i]->timeSeconds;
                        list.push_back(std::move(cf));
                    }
                }
                if (r) r->getCallForwardStatusResponse(info, list);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setCallForward(int32_t serial,
                                         const aidl_voice::CallForwardInfo& callInfo) {
    std::string num = callInfo.number;
    SitRilCallForwardInfo raw{
        .status = callInfo.status,
        .reason = callInfo.reason,
        .serviceClass = callInfo.serviceClass,
        .toa = callInfo.toa,
        .number = num.empty() ? nullptr : num.data(),
        .timeSeconds = callInfo.timeSeconds,
    };
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_CALL_FORWARD, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setCallForwardResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCallWaiting(int32_t serial, int32_t serviceClass) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_QUERY_CALL_WAITING, serviceClass, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                bool enable = false;
                int32_t sc = 0;
                if (resp && len >= sizeof(int32_t)) {
                    const auto* ints = static_cast<const int32_t*>(resp);
                    enable = (ints[0] != 0);
                    if (len >= 2 * sizeof(int32_t)) sc = ints[1];
                }
                if (r) r->getCallWaitingResponse(info, enable, sc);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setCallWaiting(int32_t serial, bool enable, int32_t serviceClass) {
    int32_t args[2] = {enable ? 1 : 0, serviceClass};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_CALL_WAITING, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setCallWaitingResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendUssd(int32_t serial, const std::string& ussd) {
    std::string u = ussd;
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SEND_USSD, u.data(), u.size() + 1, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->sendUssdResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::cancelPendingUssd(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_CANCEL_USSD, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->cancelPendingUssdResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getTtyMode(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_TTY_MODE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t mode = 0;
                if (resp && len >= sizeof(int32_t)) std::memcpy(&mode, resp, sizeof(mode));
                if (r) r->getTtyModeResponse(info, static_cast<aidl_voice::TtyMode>(mode));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setTtyMode(int32_t serial, aidl_voice::TtyMode mode) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_TTY_MODE, static_cast<int32_t>(mode), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setTtyModeResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::handleStkCallSetupRequestFromSim(int32_t serial, bool accept) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_STK_HANDLE_CALL_SETUP_REQUESTED_FROM_SIM, accept ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->handleStkCallSetupRequestFromSimResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::exitEmergencyCallbackMode(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_EXIT_EMERGENCY_CALLBACK_MODE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->exitEmergencyCallbackModeResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

// ---- Unsupported Legacy CDMA & 5G VoNR Voice APIs ----

ScopedAStatus RadioVoice::getPreferredVoicePrivacy(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getPreferredVoicePrivacyResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setPreferredVoicePrivacy(int32_t serial, bool enable) {
    (void)enable;
    if (auto r = GetResponse()) {
        r->setPreferredVoicePrivacyResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendBurstDtmf(int32_t serial, const std::string& dtmf, int32_t on,
                                        int32_t off) {
    (void)dtmf;
    (void)on;
    (void)off;
    if (auto r = GetResponse()) {
        r->sendBurstDtmfResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendCdmaFeatureCode(int32_t serial, const std::string& fcode) {
    (void)fcode;
    if (auto r = GetResponse()) {
        r->sendCdmaFeatureCodeResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::isVoNrEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isVoNrEnabledResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                 false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setVoNrEnabled(int32_t serial, bool enable) {
    (void)enable;
    if (auto r = GetResponse()) {
        r->setVoNrEnabledResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
