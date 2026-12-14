/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/messaging/BnRadioMessaging.h>

#include <mutex>

namespace m86::radio {

class RadioMessaging : public aidl_messaging::BnRadioMessaging {
  public:
    explicit RadioMessaging(int slotId) : slotId_(slotId) {}

    ::ndk::ScopedAStatus acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                          const std::string& ackPdu) override;
    ::ndk::ScopedAStatus acknowledgeLastIncomingCdmaSms(
            int32_t serial, const aidl_messaging::CdmaSmsAck& smsAck) override;
    ::ndk::ScopedAStatus acknowledgeLastIncomingGsmSms(
            int32_t serial, bool success, aidl_messaging::SmsAcknowledgeFailCause cause) override;
    ::ndk::ScopedAStatus deleteSmsOnRuim(int32_t serial, int32_t index) override;
    ::ndk::ScopedAStatus deleteSmsOnSim(int32_t serial, int32_t index) override;
    ::ndk::ScopedAStatus getCdmaBroadcastConfig(int32_t serial) override;
    ::ndk::ScopedAStatus getGsmBroadcastConfig(int32_t serial) override;
    ::ndk::ScopedAStatus getSmscAddress(int32_t serial) override;
    ::ndk::ScopedAStatus reportSmsMemoryStatus(int32_t serial, bool available) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus sendCdmaSms(int32_t serial,
                                     const aidl_messaging::CdmaSmsMessage& sms) override;
    ::ndk::ScopedAStatus sendCdmaSmsExpectMore(int32_t serial,
                                               const aidl_messaging::CdmaSmsMessage& sms) override;
    ::ndk::ScopedAStatus sendImsSms(int32_t serial,
                                    const aidl_messaging::ImsSmsMessage& message) override;
    ::ndk::ScopedAStatus sendSms(int32_t serial,
                                 const aidl_messaging::GsmSmsMessage& message) override;
    ::ndk::ScopedAStatus sendSmsExpectMore(int32_t serial,
                                           const aidl_messaging::GsmSmsMessage& message) override;
    ::ndk::ScopedAStatus setCdmaBroadcastActivation(int32_t serial, bool activate) override;
    ::ndk::ScopedAStatus setCdmaBroadcastConfig(
            int32_t serial,
            const std::vector<aidl_messaging::CdmaBroadcastSmsConfigInfo>& configInfo) override;
    ::ndk::ScopedAStatus setGsmBroadcastActivation(int32_t serial, bool activate) override;
    ::ndk::ScopedAStatus setGsmBroadcastConfig(
            int32_t serial,
            const std::vector<aidl_messaging::GsmBroadcastSmsConfigInfo>& configInfo) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_messaging::IRadioMessagingResponse>& radioMessagingResponse,
            const std::shared_ptr<aidl_messaging::IRadioMessagingIndication>&
                    radioMessagingIndication) override;
    ::ndk::ScopedAStatus setSmscAddress(int32_t serial, const std::string& smsc) override;
    ::ndk::ScopedAStatus writeSmsToRuim(int32_t serial,
                                        const aidl_messaging::CdmaSmsWriteArgs& cdmaSms) override;
    ::ndk::ScopedAStatus writeSmsToSim(int32_t serial,
                                       const aidl_messaging::SmsWriteArgs& smsWriteArgs) override;

  private:
    std::shared_ptr<aidl_messaging::IRadioMessagingResponse> GetResponse() const;
    AckFn MakeAck() const;
    static aidl_messaging::SendSmsResult ParseSendSmsResult(void* resp, size_t len);

    const int slotId_;
    mutable std::mutex mu_;
    std::shared_ptr<aidl_messaging::IRadioMessagingResponse> resp_;
};

}  // namespace m86::radio
