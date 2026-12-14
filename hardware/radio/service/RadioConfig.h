/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/config/BnRadioConfig.h>

#include <mutex>

namespace m86::radio {

class RadioConfig : public aidl_config::BnRadioConfig {
  public:
    RadioConfig() = default;

    ::ndk::ScopedAStatus getHalDeviceCapabilities(int32_t serial) override;
    ::ndk::ScopedAStatus getNumOfLiveModems(int32_t serial) override;
    ::ndk::ScopedAStatus getPhoneCapability(int32_t serial) override;
    ::ndk::ScopedAStatus getSimultaneousCallingSupport(int32_t serial) override;
    ::ndk::ScopedAStatus getSimSlotsStatus(int32_t serial) override;
    ::ndk::ScopedAStatus setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) override;
    ::ndk::ScopedAStatus setPreferredDataModem(int32_t serial, int8_t modemId) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_config::IRadioConfigResponse>& radioConfigResponse,
            const std::shared_ptr<aidl_config::IRadioConfigIndication>& radioConfigIndication)
            override;
    ::ndk::ScopedAStatus setSimSlotsMapping(
            int32_t serial,
            const std::vector<aidl_config::SlotPortMapping>& slotMap) override;
    ::ndk::ScopedAStatus getSimTypeInfo(int32_t serial) override;
    ::ndk::ScopedAStatus setSimType(
            int32_t serial, const std::vector<aidl_config::SimType>& simTypes) override;
    ::ndk::ScopedAStatus rebootModem(int32_t serial) override;

  private:
    std::shared_ptr<aidl_config::IRadioConfigResponse> GetResponse() const;

    mutable std::mutex mu_;
    std::shared_ptr<aidl_config::IRadioConfigResponse> resp_;
    int8_t numLiveModems_ = kNumSlots;
};

}  // namespace m86::radio
