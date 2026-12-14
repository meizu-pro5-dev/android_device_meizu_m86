/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/sim/BnRadioSim.h>

#include <mutex>

namespace m86::radio {

class RadioSim : public aidl_sim::BnRadioSim {
  public:
    explicit RadioSim(int slotId) : slotId_(slotId) {}

    ::ndk::ScopedAStatus areUiccApplicationsEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus changeIccPin2ForApp(int32_t serial, const std::string& oldPin2,
                                             const std::string& newPin2,
                                             const std::string& aid) override;
    ::ndk::ScopedAStatus changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                            const std::string& newPin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus enableUiccApplications(int32_t serial, bool enable) override;
    ::ndk::ScopedAStatus getAllowedCarriers(int32_t serial) override;
    ::ndk::ScopedAStatus getCdmaSubscription(int32_t serial) override;
    ::ndk::ScopedAStatus getCdmaSubscriptionSource(int32_t serial) override;
    ::ndk::ScopedAStatus getFacilityLockForApp(int32_t serial, const std::string& facility,
                                               const std::string& password, int32_t serviceClass,
                                               const std::string& appId) override;
    ::ndk::ScopedAStatus getIccCardStatus(int32_t serial) override;
    ::ndk::ScopedAStatus getImsiForApp(int32_t serial, const std::string& aid) override;
    ::ndk::ScopedAStatus getSimPhonebookCapacity(int32_t serial) override;
    ::ndk::ScopedAStatus getSimPhonebookRecords(int32_t serial) override;
    ::ndk::ScopedAStatus iccCloseLogicalChannel(int32_t serial, int32_t channelId) override;
    ::ndk::ScopedAStatus iccCloseLogicalChannelWithSessionInfo(
            int32_t serial, const aidl_sim::SessionInfo& recordInfo) override;
    ::ndk::ScopedAStatus iccIoForApp(int32_t serial, const aidl_sim::IccIo& iccIo) override;
    ::ndk::ScopedAStatus iccOpenLogicalChannel(int32_t serial, const std::string& aid,
                                               int32_t p2) override;
    ::ndk::ScopedAStatus iccTransmitApduBasicChannel(int32_t serial,
                                                     const aidl_sim::SimApdu& message) override;
    ::ndk::ScopedAStatus iccTransmitApduLogicalChannel(int32_t serial,
                                                       const aidl_sim::SimApdu& message) override;
    ::ndk::ScopedAStatus reportStkServiceIsRunning(int32_t serial) override;
    ::ndk::ScopedAStatus requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                                     const std::string& authData,
                                                     const std::string& aid) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus sendEnvelope(int32_t serial, const std::string& command) override;
    ::ndk::ScopedAStatus sendEnvelopeWithStatus(int32_t serial,
                                                const std::string& contents) override;
    ::ndk::ScopedAStatus sendTerminalResponseToSim(int32_t serial,
                                                   const std::string& commandResponse) override;
    ::ndk::ScopedAStatus setAllowedCarriers(
            int32_t serial, const aidl_sim::CarrierRestrictions& carriers,
            aidl_sim::SimLockMultiSimPolicy multiSimPolicy) override;
    ::ndk::ScopedAStatus setCarrierInfoForImsiEncryption(
            int32_t serial, const aidl_sim::ImsiEncryptionInfo& imsiEncryptionInfo) override;
    ::ndk::ScopedAStatus setCdmaSubscriptionSource(
            int32_t serial, aidl_sim::CdmaSubscriptionSource cdmaSub) override;
    ::ndk::ScopedAStatus setFacilityLockForApp(int32_t serial, const std::string& facility,
                                               bool lockState, const std::string& passwd,
                                               int32_t serviceClass,
                                               const std::string& appId) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_sim::IRadioSimResponse>& radioSimResponse,
            const std::shared_ptr<aidl_sim::IRadioSimIndication>& radioSimIndication) override;
    ::ndk::ScopedAStatus setSimCardPower(int32_t serial,
                                         aidl_sim::CardPowerState powerUp) override;
    ::ndk::ScopedAStatus setUiccSubscription(int32_t serial,
                                             const aidl_sim::SelectUiccSub& uiccSub) override;
    ::ndk::ScopedAStatus supplyIccPin2ForApp(int32_t serial, const std::string& pin2,
                                             const std::string& aid) override;
    ::ndk::ScopedAStatus supplyIccPinForApp(int32_t serial, const std::string& pin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus supplyIccPuk2ForApp(int32_t serial, const std::string& puk2,
                                             const std::string& pin2,
                                             const std::string& aid) override;
    ::ndk::ScopedAStatus supplyIccPukForApp(int32_t serial, const std::string& puk,
                                            const std::string& pin,
                                            const std::string& aid) override;
    ::ndk::ScopedAStatus supplySimDepersonalization(int32_t serial,
                                                    aidl_sim::PersoSubstate persoType,
                                                    const std::string& controlKey) override;
    ::ndk::ScopedAStatus updateSimPhonebookRecords(
            int32_t serial, const aidl_sim::PhonebookRecordInfo& recordInfo) override;

  private:
    std::shared_ptr<aidl_sim::IRadioSimResponse> GetResponse() const;
    AckFn MakeAck() const;

    static int32_t ParseIntOrMinusOne(void* resp, size_t len);
    static aidl_sim::IccIoResult ParseIccIoResult(void* resp, size_t len);

    const int slotId_;
    mutable std::mutex mu_;
    std::shared_ptr<aidl_sim::IRadioSimResponse> resp_;
    bool uiccAppsEnabled_ = true;
};

}  // namespace m86::radio
