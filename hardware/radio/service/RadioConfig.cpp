/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-config"

#include "RadioConfig.h"

#include <aidl/android/hardware/radio/config/PhoneCapability.h>
#include <aidl/android/hardware/radio/config/SimType.h>
#include <aidl/android/hardware/radio/config/SimTypeInfo.h>
#include <log/log.h>

namespace m86::radio {

using ::ndk::ScopedAStatus;

std::shared_ptr<aidl_config::IRadioConfigResponse> RadioConfig::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

ScopedAStatus RadioConfig::setResponseFunctions(
        const std::shared_ptr<aidl_config::IRadioConfigResponse>& radioConfigResponse,
        const std::shared_ptr<aidl_config::IRadioConfigIndication>& radioConfigIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioConfigResponse;
    }
    RilBridge::Instance().SetConfigIndication(radioConfigIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getHalDeviceCapabilities(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getHalDeviceCapabilitiesResponse(MakeResponseInfo(serial, RadioError::NONE),
                                            false /* modemReducedFeatureSet1 */);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getNumOfLiveModems(int32_t serial) {
    int8_t num = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        num = numLiveModems_;
    }
    if (auto r = GetResponse()) {
        r->getNumOfLiveModemsResponse(MakeResponseInfo(serial, RadioError::NONE), num);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) {
    RadioError err = RadioError::NONE;
    if (numOfLiveModems < 1 || numOfLiveModems > kNumSlots) {
        err = RadioError::INVALID_ARGUMENTS;
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        numLiveModems_ = numOfLiveModems;
    }
    if (auto r = GetResponse()) {
        r->setNumOfLiveModemsResponse(MakeResponseInfo(serial, err));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getPhoneCapability(int32_t serial) {
    aidl_config::PhoneCapability cap;
    cap.maxActiveData = 1;
    cap.maxActiveInternetData = 1;
    cap.isInternetLingeringSupported = false;
    cap.logicalModemIds = {0, 1};
    cap.maxActiveVoice = 1;
    if (auto r = GetResponse()) {
        r->getPhoneCapabilityResponse(MakeResponseInfo(serial, RadioError::NONE), cap);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimultaneousCallingSupport(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getSimultaneousCallingSupportResponse(MakeResponseInfo(serial, RadioError::NONE), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimSlotsStatus(int32_t serial) {
    auto statuses = RilBridge::Instance().BuildSimSlotStatuses();
    if (auto r = GetResponse()) {
        r->getSimSlotsStatusResponse(MakeResponseInfo(serial, RadioError::NONE), statuses);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setPreferredDataModem(int32_t serial, int8_t modemId) {
    if (modemId < 0 || modemId >= kNumSlots) {
        if (auto r = GetResponse()) {
            r->setPreferredDataModemResponse(
                    MakeResponseInfo(serial, RadioError::INVALID_ARGUMENTS));
        }
        return ScopedAStatus::ok();
    }

    auto& bridge = RilBridge::Instance();
    const int targetSlot = static_cast<int>(modemId);
    const int otherSlot = (targetSlot == 0) ? 1 : 0;
    auto resp = GetResponse();

    // If the target slot radio is not yet ON (early cold-boot before RADIO_ON),
    // fall through directly to ALLOW_DATA so PhoneSwitcher retries once RADIO_ON fires.
    if (bridge.QueryRadioState(targetSlot) != SIT_RADIO_STATE_ON) {
        bridge.SendSimpleIntRequest(
                otherSlot, SIT_REQ_ALLOW_DATA, 0, serial,
                [targetSlot, serial, resp](RadioResponseInfo /*ignored*/, void*, size_t) {
                    RilBridge::Instance().SendSimpleIntRequest(
                            targetSlot, SIT_REQ_ALLOW_DATA, 1, serial,
                            [resp](RadioResponseInfo info, void*, size_t) {
                                if (resp) resp->setPreferredDataModemResponse(info);
                            });
                });
        return ScopedAStatus::ok();
    }

    bridge.SetPreferredDataSlot(targetSlot);
    const int32_t mainNetType = bridge.GetRequestedNetType(targetSlot);
    const int32_t dsArg = RilBridge::LegacyNetTypeToDsArg(mainNetType);
    const bool otherIsOn = (bridge.QueryRadioState(otherSlot) == SIT_RADIO_STATE_ON);
    const bool needDemote = otherIsOn && bridge.NeedsPrefNetTypeUpdate(otherSlot, 1 /* GSM_ONLY */);
    const bool needDs = bridge.NeedsDsUpdate(targetSlot, dsArg);
    const bool needMainPref = needDs || bridge.NeedsPrefNetTypeUpdate(targetSlot, mainNetType);
    const bool needAllowData = needDs || bridge.NeedsAllowDataUpdate(targetSlot);

    // Avoid redundant DSDS / preferred-network bursts from PhoneSwitcher during cold boot
    // that repeatedly restart Shannon 333's PLMN search state machine.
    if (!needDemote && !needDs && !needMainPref && !needAllowData) {
        ALOGI("setPreferredDataModem: slot%d already active (dsArg=%d, mainNetType=%d); no-op",
              targetSlot + 1, dsArg, mainNetType);
        if (resp) {
            resp->setPreferredDataModemResponse(MakeResponseInfo(serial, RadioError::NONE));
        }
        return ScopedAStatus::ok();
    }

    ALOGI("setPreferredDataModem: switching Shannon 333 4G main stack to slot%d "
          "(demote=%d, ds=%d, pref=%d, allow=%d, dsArg=%d, mainNetType=%d)",
          targetSlot + 1, needDemote ? 1 : 0, needDs ? 1 : 0, needMainPref ? 1 : 0,
          needAllowData ? 1 : 0, dsArg, mainNetType);

    // Flyme 8 SubscriptionController DSDS 4G main-slot handoff sequence:
    //   1. Demote otherSlot to GSM_ONLY (1) so it releases the 4G/3G RF stack
    //   2. Send SIT_REQ_SET_DS_NETWORK_TYPE (5017 -> SIT_SET_DS_NTW_TYPE 0x0716)
    //      to targetSlot (also resets m_allowData=-1 and sets ril.app.ps.active_sim)
    //   3. Apply targetSlot's LTE/3G preferred network type (73)
    //   4. Disallow data on otherSlot, then allow data on targetSlot (123)
    auto runStep4 = [targetSlot, otherSlot, needAllowData, serial, resp]() {
        if (!needAllowData) {
            if (resp) {
                resp->setPreferredDataModemResponse(MakeResponseInfo(serial, RadioError::NONE));
            }
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                otherSlot, SIT_REQ_ALLOW_DATA, 0, serial,
                [targetSlot, serial, resp](RadioResponseInfo /*ignored*/, void*, size_t) {
                    RilBridge::Instance().SendSimpleIntRequest(
                            targetSlot, SIT_REQ_ALLOW_DATA, 1, serial,
                            [targetSlot, resp](RadioResponseInfo info, void*, size_t) {
                                ALOGI("slot%d SIT_REQ_ALLOW_DATA(1) -> err=%d", targetSlot + 1,
                                      static_cast<int>(info.error));
                                if (info.error == RadioError::NONE) {
                                    RilBridge::Instance().NoteAllowDataApplied(targetSlot);
                                }
                                if (resp) {
                                    resp->setPreferredDataModemResponse(info);
                                }
                            });
                });
    };

    auto runStep3 = [targetSlot, mainNetType, needMainPref, serial, runStep4]() {
        if (!needMainPref) {
            runStep4();
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                targetSlot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, mainNetType, serial,
                [targetSlot, mainNetType, runStep4](RadioResponseInfo prefInfo, void*, size_t) {
                    ALOGI("slot%d SIT_REQ_SET_PREFERRED_NETWORK_TYPE(%d) -> err=%d",
                          targetSlot + 1, mainNetType, static_cast<int>(prefInfo.error));
                    if (prefInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NotePrefNetTypeApplied(targetSlot, mainNetType);
                    }
                    runStep4();
                });
    };

    auto runStep2 = [targetSlot, dsArg, needDs, serial, runStep3]() {
        if (!needDs) {
            runStep3();
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                targetSlot, SIT_REQ_SET_DS_NETWORK_TYPE, dsArg, serial,
                [targetSlot, dsArg, runStep3](RadioResponseInfo dsInfo, void*, size_t) {
                    ALOGI("slot%d SIT_REQ_SET_DS_NETWORK_TYPE(%d) -> err=%d", targetSlot + 1,
                          dsArg, static_cast<int>(dsInfo.error));
                    if (dsInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NoteDsApplied(targetSlot, dsArg);
                    }
                    runStep3();
                });
    };

    if (needDemote) {
        bridge.SendSimpleIntRequest(
                otherSlot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, 1 /* GSM_ONLY */, serial,
                [otherSlot, runStep2](RadioResponseInfo otherInfo, void*, size_t) {
                    ALOGI("slot%d demote SIT_REQ_SET_PREFERRED_NETWORK_TYPE(1/GSM_ONLY) -> err=%d",
                          otherSlot + 1, static_cast<int>(otherInfo.error));
                    if (otherInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NotePrefNetTypeApplied(otherSlot, 1 /* GSM_ONLY */);
                    }
                    runStep2();
                });
    } else {
        runStep2();
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setSimSlotsMapping(
        int32_t serial, const std::vector<aidl_config::SlotPortMapping>& slotMap) {
    (void)slotMap;
    if (auto r = GetResponse()) {
        r->setSimSlotsMappingResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimTypeInfo(int32_t serial) {
    std::vector<aidl_config::SimTypeInfo> infos(kNumSlots);
    for (int i = 0; i < kNumSlots; ++i) {
        infos[i].currentSimType = aidl_config::SimType::PHYSICAL;
        infos[i].supportedSimTypes = static_cast<int32_t>(aidl_config::SimType::PHYSICAL);
    }
    if (auto r = GetResponse()) {
        r->getSimTypeInfoResponse(MakeResponseInfo(serial, RadioError::NONE), infos);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setSimType(int32_t serial,
                                      const std::vector<aidl_config::SimType>& simTypes) {
    (void)simTypes;
    if (auto r = GetResponse()) {
        r->setSimTypeResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::rebootModem(int32_t serial) {
    auto resp = GetResponse();
    RilBridge::Instance().SendRequest(
            0, SIT_REQ_RESET_RADIO, nullptr, 0, serial,
            [resp](RadioResponseInfo info, void*, size_t) {
                if (resp) resp->rebootModemResponse(info);
            });
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
