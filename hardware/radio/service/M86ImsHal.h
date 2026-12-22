/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Vendor extension AIDL service (vendor.meizu.m86.ims.IM86Ims/default) hosted inside
 * android.hardware.radio-service.m86, bridging Android 17 M86ImsService to Shannon 333
 * CP-native AIMS over the same-process "\0RIL-CLIENT" abstract socket.
 */

#pragma once

#include "RilBridge.h"
#include "RilClientSocket.h"

#include <aidl/vendor/meizu/m86/ims/BnM86Ims.h>
#include <aidl/vendor/meizu/m86/ims/IM86ImsCallback.h>
#include <aidl/vendor/meizu/m86/ims/ImsCallInfo.h>
#include <aidl/vendor/meizu/m86/ims/ImsPdnInfo.h>
#include <aidl/vendor/meizu/m86/ims/ImsRegistrationInfo.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace m86::radio {

namespace aidl_ims = ::aidl::vendor::meizu::m86::ims;

class M86ImsHal : public aidl_ims::BnM86Ims {
  public:
    static std::shared_ptr<M86ImsHal> Instance();

    M86ImsHal();
    ~M86ImsHal() override;

    // Starts the same-process "\0RIL-CLIENT" connection after RilBridge::Init().
    void Start();

    // IM86Ims AIDL methods
    ::ndk::ScopedAStatus registerCallback(
            const std::shared_ptr<aidl_ims::IM86ImsCallback>& callback) override;
    ::ndk::ScopedAStatus unregisterCallback(
            const std::shared_ptr<aidl_ims::IM86ImsCallback>& callback) override;

    ::ndk::ScopedAStatus setImsEnabled(int32_t slotId, bool enabled) override;
    ::ndk::ScopedAStatus setFeatureCapabilities(int32_t slotId, int32_t capabilityMask) override;
    ::ndk::ScopedAStatus getRegistrationInfo(int32_t slotId,
                                             aidl_ims::ImsRegistrationInfo* out) override;

    ::ndk::ScopedAStatus dial(int32_t slotId, const std::string& number, int32_t clir,
                              int32_t callType, bool isEmergency, int32_t* outCallId) override;
    ::ndk::ScopedAStatus answer(int32_t slotId, int32_t callId, int32_t callType,
                                int32_t* outStatus) override;
    ::ndk::ScopedAStatus hangup(int32_t slotId, int32_t callId, int32_t reason,
                                int32_t* outStatus) override;
    ::ndk::ScopedAStatus reject(int32_t slotId, int32_t callId, int32_t reason,
                                int32_t* outStatus) override;
    ::ndk::ScopedAStatus hold(int32_t slotId, int32_t callId, int32_t* outStatus) override;
    ::ndk::ScopedAStatus resume(int32_t slotId, int32_t callId, int32_t* outStatus) override;
    ::ndk::ScopedAStatus sendDtmf(int32_t slotId, int32_t callId, const std::string& digit,
                                  int32_t* outStatus) override;
    ::ndk::ScopedAStatus startDtmf(int32_t slotId, int32_t callId, const std::string& digit,
                                   int32_t* outStatus) override;
    ::ndk::ScopedAStatus stopDtmf(int32_t slotId, int32_t callId, int32_t* outStatus) override;
    ::ndk::ScopedAStatus setMute(int32_t slotId, bool muted, int32_t* outStatus) override;
    ::ndk::ScopedAStatus getCurrentCalls(int32_t slotId,
                                         std::vector<aidl_ims::ImsCallInfo>* outCalls) override;

    ::ndk::ScopedAStatus sendSms(int32_t slotId, int32_t token, int32_t messageRef,
                                 const std::string& smscPdu, const std::vector<uint8_t>& pdu,
                                 bool isRetry, int32_t* outStatus) override;
    ::ndk::ScopedAStatus acknowledgeSms(int32_t slotId, int32_t token, int32_t messageRef,
                                        int32_t result) override;

    ::ndk::ScopedAStatus notifyPdnState(const aidl_ims::ImsPdnInfo& pdnInfo) override;
    ::ndk::ScopedAStatus setConfigInt(int32_t slotId, int32_t item, int32_t value) override;
    ::ndk::ScopedAStatus setConfigString(int32_t slotId, int32_t item,
                                         const std::string& value) override;

    // Hooks invoked by RilBridge (standard RIL indications)
    void OnWbAmrChanged(int slotId, bool wideband);
    void OnSrvccStateChanged(int slotId, int32_t srvccState);
    void OnRadioStateChanged(int slotId, SitRilRadioState state);
    bool HasActiveCalls(int slotId) const;

    // Builds the mandatory single-shot 903-byte 0x68 AIMS_HIDDEN_MENU wire payload.
    static bool BuildHiddenMenuWire(uint8_t operatorId, AimsHiddenMenuWire* out);

  private:
    struct SlotState {
        bool enabled = false;
        int32_t requestedCaps =
                aidl_ims::ImsRegistrationInfo::CAP_VOICE | aidl_ims::ImsRegistrationInfo::CAP_SMS;
        bool hiddenMenuSent = false;
        bool pdnSentOnce = false;
        bool wbAmrActive = true;
        AimsPdnInfoWire lastPdnWire{};
        aidl_ims::ImsRegistrationInfo regInfo;
        aidl_ims::ImsPdnInfo pdnInfo;
        std::vector<aidl_ims::ImsCallInfo> calls;

        bool pendingDial = false;
        bool pendingDialCancel = false;
        std::chrono::steady_clock::time_point pendingDialLateDeadline{};
        std::chrono::steady_clock::time_point pendingDialCancelDeadline{};
        int32_t pendingDialCallId = -1;
        std::string pendingDialNumber;
        int32_t pendingDialCallType = aidl_ims::ImsCallInfo::CALL_TYPE_VOICE;
        bool pendingDialEmergency = false;
        uint8_t lastCallManageSsType = 0;
        int32_t lastCallManageCallId = -1;
        int32_t lastSrvccState = -1;

        // Serialized registration worker flags (guarded by stateMu_)
        uint64_t radioEpoch = 0;
        bool regSyncPending = false;
        bool regForceResend = false;
        bool deregPending = false;
    };

    static void ClearPendingDialLocked(SlotState& st);
    static void OnCallbackBinderDied(void* cookie);
    void HandleCallbackDied();
    std::shared_ptr<aidl_ims::IM86ImsCallback> GetCallback() const;
    static bool IsValidSlot(int32_t slotId) { return slotId >= 0 && slotId < kNumSlots; }

    void OnRilClientConnected();
    void OnRilClientUnsol(uint8_t channel, uint32_t msgId, const uint8_t* payload, size_t len);

    void HandleAimsRegistrationInd(int slotId, const uint8_t* payload, size_t len);
    void HandleAimsCallRingInd(int slotId, const uint8_t* payload, size_t len);
    void HandleAimsCallStatusInd(int slotId, const uint8_t* payload, size_t len);
    void HandleAimsNewSmsInd(int slotId, const uint8_t* payload, size_t len,
                             bool isStatusReport = false);
    void HandleAimsCallManageInd(int slotId, const uint8_t* payload, size_t len);
    void HandleImsSupportServiceInd(int slotId, const uint8_t* payload, size_t len);

    bool BuildPdnInfoWireLocked(int slotId, AimsPdnInfoWire* out, bool* ipChanged) const;
    void ScheduleRegSync(int slotId, bool forceResend);
    void ScheduleDereg(int slotId);
    void RegWorkerLoop();
    void ProcessSlotRegistration(int slotId, bool forceResend);
    void ProcessSlotDereg(int slotId);
    int32_t SendHangupOrReject(int32_t slotId, int32_t callId, bool isReject);
    int32_t SendCallManage(int32_t slotId, uint8_t ssType, int32_t callId);
    int32_t SendDtmfWire(int32_t slotId, int32_t callId, uint8_t dtmfType,
                         const std::string& digit);
    uint8_t DetectOperatorId(int slotId) const;

    mutable std::mutex cbMu_;
    std::shared_ptr<aidl_ims::IM86ImsCallback> callback_;
    ::ndk::ScopedAIBinder_DeathRecipient deathRecipient_;

    mutable std::mutex stateMu_;
    std::condition_variable dialCv_;
    std::condition_variable regCv_;
    bool regStop_ = false;
    std::thread regThread_;
    SlotState slots_[kNumSlots];
};

}  // namespace m86::radio
