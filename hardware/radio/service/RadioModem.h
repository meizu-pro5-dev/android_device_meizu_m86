/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/modem/BnRadioModem.h>

#include <mutex>

namespace m86::radio {

class RadioModem : public aidl_modem::BnRadioModem {
  public:
    explicit RadioModem(int slotId) : slotId_(slotId) {}

    ::ndk::ScopedAStatus enableModem(int32_t serial, bool on) override;
    ::ndk::ScopedAStatus getBasebandVersion(int32_t serial) override;
    ::ndk::ScopedAStatus getDeviceIdentity(int32_t serial) override;
    ::ndk::ScopedAStatus getImei(int32_t serial) override;
    ::ndk::ScopedAStatus getHardwareConfig(int32_t serial) override;
    ::ndk::ScopedAStatus getModemActivityInfo(int32_t serial) override;
    ::ndk::ScopedAStatus getModemStackStatus(int32_t serial) override;
    ::ndk::ScopedAStatus getRadioCapability(int32_t serial) override;
    ::ndk::ScopedAStatus nvReadItem(int32_t serial, aidl_modem::NvItem itemId) override;
    ::ndk::ScopedAStatus nvResetConfig(int32_t serial, aidl_modem::ResetNvType type) override;
    ::ndk::ScopedAStatus nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& prl) override;
    ::ndk::ScopedAStatus nvWriteItem(int32_t serial,
                                     const aidl_modem::NvWriteItem& item) override;
    ::ndk::ScopedAStatus requestShutdown(int32_t serial) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus sendDeviceState(int32_t serial, aidl_modem::DeviceStateType stateType,
                                         bool state) override;
    ::ndk::ScopedAStatus setRadioCapability(int32_t serial,
                                            const aidl_modem::RadioCapability& rc) override;
    ::ndk::ScopedAStatus setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall,
                                       bool preferredForEmergencyCall) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_modem::IRadioModemResponse>& radioModemResponse,
            const std::shared_ptr<aidl_modem::IRadioModemIndication>& radioModemIndication)
            override;

  private:
    std::shared_ptr<aidl_modem::IRadioModemResponse> GetResponse() const;
    AckFn MakeAck() const;

    const int slotId_;
    mutable std::mutex mu_;
    std::shared_ptr<aidl_modem::IRadioModemResponse> resp_;
    bool stackEnabled_ = true;
};

}  // namespace m86::radio
