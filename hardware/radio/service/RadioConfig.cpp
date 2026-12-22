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

    // Always persist the preferred slot before early-boot RADIO_ON check so
    // RilBridge::ReconcilePreferredDataModemOnRadioOn() triggers DSDS 4G binding
    // automatically as soon as targetSlot transitions to SIT_RADIO_STATE_ON.
    bridge.SetPreferredDataSlot(targetSlot);

    if (bridge.QueryRadioState(targetSlot) != SIT_RADIO_STATE_ON) {
        bridge.SendSimpleIntRequest(
                otherSlot, SIT_REQ_ALLOW_DATA, 0, serial,
                [targetSlot, serial, resp](RadioResponseInfo /*ignored*/, void*, size_t) {
                    RilBridge::Instance().SendSimpleIntRequest(
                            targetSlot, SIT_REQ_ALLOW_DATA, 1, serial,
                            [targetSlot, resp](RadioResponseInfo info, void*, size_t) {
                                if (info.error == RadioError::NONE) {
                                    RilBridge::Instance().NoteAllowDataApplied(targetSlot);
                                }
                                if (resp) resp->setPreferredDataModemResponse(info);
                            });
                });
        return ScopedAStatus::ok();
    }

    bridge.ApplyPreferredDataModem(
            targetSlot, serial,
            [resp](RadioResponseInfo info) {
                if (resp) {
                    resp->setPreferredDataModemResponse(info);
                }
            });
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
