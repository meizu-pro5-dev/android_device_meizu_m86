/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Thread-safe multi-SIM bridge between Android 17 Pure-AIDL V5 IRadio*
 * services and Flyme 8.0.5.0A libsitril.so (RIL_VERSION 12 multi-SIM C ABI).
 */

#pragma once

#include "sitril_abi.h"

#include <aidl/android/hardware/radio/RadioError.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/RadioResponseInfo.h>
#include <aidl/android/hardware/radio/RadioResponseType.h>
#include <aidl/android/hardware/radio/config/IRadioConfigIndication.h>
#include <aidl/android/hardware/radio/config/SimSlotStatus.h>
#include <aidl/android/hardware/radio/data/IRadioDataIndication.h>
#include <aidl/android/hardware/radio/data/SetupDataCallResult.h>
#include <aidl/android/hardware/radio/messaging/IRadioMessagingIndication.h>
#include <aidl/android/hardware/radio/modem/IRadioModemIndication.h>
#include <aidl/android/hardware/radio/modem/RadioCapability.h>
#include <aidl/android/hardware/radio/modem/RadioState.h>
#include <aidl/android/hardware/radio/network/CellInfo.h>
#include <aidl/android/hardware/radio/network/IRadioNetworkIndication.h>
#include <aidl/android/hardware/radio/network/SignalStrength.h>
#include <aidl/android/hardware/radio/sim/CardStatus.h>
#include <aidl/android/hardware/radio/sim/IRadioSimIndication.h>
#include <aidl/android/hardware/radio/voice/IRadioVoiceIndication.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace m86::radio {

using aidl::android::hardware::radio::RadioError;
using aidl::android::hardware::radio::RadioIndicationType;
using aidl::android::hardware::radio::RadioResponseInfo;
using aidl::android::hardware::radio::RadioResponseType;
namespace aidl_config = ::aidl::android::hardware::radio::config;
namespace aidl_data = ::aidl::android::hardware::radio::data;
namespace aidl_messaging = ::aidl::android::hardware::radio::messaging;
namespace aidl_modem = ::aidl::android::hardware::radio::modem;
namespace aidl_network = ::aidl::android::hardware::radio::network;
namespace aidl_sim = ::aidl::android::hardware::radio::sim;
namespace aidl_voice = ::aidl::android::hardware::radio::voice;

constexpr int kNumSlots = 2;

using CompletionFn = std::function<void(RadioResponseInfo info, void* response, size_t responselen)>;
using AckFn = std::function<void(int32_t serial)>;

inline RadioError ToRadioError(SitRilErrno e) {
    return static_cast<RadioError>(static_cast<int32_t>(e));
}

inline RadioResponseInfo MakeResponseInfo(int32_t serial, RadioError err) {
    RadioResponseInfo info;
    info.type = RadioResponseType::SOLICITED;
    info.serial = serial;
    info.error = err;
    return info;
}

inline std::string SafeStr(const char* s) {
    return s != nullptr ? std::string(s) : std::string();
}

std::vector<uint8_t> HexToBytes(const char* hex);
std::string BytesToHex(const uint8_t* data, size_t len);
std::vector<std::string> SplitWhitespace(const char* s);

// Shared converters used by both solicited responses and unsolicited indications
aidl_network::SignalStrength ConvertSignalStrength(const SitRilSignalStrength& src);
std::vector<aidl_network::CellInfo> ConvertCellInfoList(const SitRilCellInfoV12* src, size_t count);
aidl_data::SetupDataCallResult ConvertDataCall(const SitRilDataCallResponseV11& src);
std::vector<aidl_data::SetupDataCallResult> ConvertDataCallList(const void* data, size_t datalen);
aidl_modem::RadioCapability ConvertRadioCapability(const SitRilRadioCapability& src);
aidl_sim::CardStatus ConvertCardStatus(const SitRilCardStatusV6& src, int slotId);

class RilBridge {
  public:
    static RilBridge& Instance();

    bool Init(const char* libPath = "/vendor/lib64/libsitril.so");
    bool IsLoaded() const { return funcs_ != nullptr; }

    // Submit a request to libsitril.so; completion runs asynchronously on RIL thread.
    // If libsitril.so is unavailable, completion is invoked immediately with RADIO_NOT_AVAILABLE.
    void SendRequest(int slotId, int rilRequest, void* data, size_t datalen, int32_t serial,
                     CompletionFn completion, AckFn ack = nullptr);

    void SendSimpleIntRequest(int slotId, int rilRequest, int32_t value, int32_t serial,
                              CompletionFn completion, AckFn ack = nullptr);

    SitRilRadioState QueryRadioState(int slotId) const;
    void ResetWbAmr();
    void SetWbAmrForSlot(int slotId, bool wideband);
    void ClearWbAmrForSlot(int slotId, bool force = false);
    bool IsWbAmrActiveForSlot(int slotId) const;
    void SetSlotDataRoaming(int slotId, bool roaming);
    bool IsSlotDataRoaming(int slotId) const;
    void SetCachedPlmn(int slotId, const std::string& plmn);
    std::string GetCachedPlmn(int slotId) const;
    std::string GetSimOperatorNumeric(int slotId) const;
    void SetCachedSmsc(int slotId, const std::string& smsc);
    std::string GetCachedSmsc(int slotId) const;

    // Shannon 333 4G+2G DSDS main-slot arbitration (matches Flyme 8 SubscriptionController)
    void SetPreferredDataSlot(int slotId);
    int GetPreferredDataSlot() const;
    void SetRequestedNetType(int slotId, int32_t legacyType);
    int32_t GetRequestedNetType(int slotId) const;
    void NoteDsApplied(int slotId, int32_t dsArg);
    bool NeedsDsUpdate(int slotId, int32_t dsArg) const;
    void NotePrefNetTypeApplied(int slotId, int32_t netType);
    bool NeedsPrefNetTypeUpdate(int slotId, int32_t netType) const;
    void NoteAllowDataApplied(int slotId);
    bool NeedsAllowDataUpdate(int slotId) const;
    void ClearDsAppliedForSlot(int slotId);
    static int32_t LegacyNetTypeToDsArg(int32_t legacyType);
    void ApplyPreferredDataModem(int targetSlot, int32_t serial,
                                 std::function<void(RadioResponseInfo)> onDone = nullptr);
    void ReconcilePreferredDataModemOnRadioOn(int slotId);

    // Indication callback registrations (thread-safe)
    void SetConfigIndication(std::shared_ptr<aidl_config::IRadioConfigIndication> ind);
    void SetModemIndication(int slotId, std::shared_ptr<aidl_modem::IRadioModemIndication> ind);
    void SetSimIndication(int slotId, std::shared_ptr<aidl_sim::IRadioSimIndication> ind);
    void SetNetworkIndication(int slotId,
                              std::shared_ptr<aidl_network::IRadioNetworkIndication> ind);
    void SetDataIndication(int slotId, std::shared_ptr<aidl_data::IRadioDataIndication> ind);
    void SetMessagingIndication(int slotId,
                                std::shared_ptr<aidl_messaging::IRadioMessagingIndication> ind);
    void SetVoiceIndication(int slotId, std::shared_ptr<aidl_voice::IRadioVoiceIndication> ind);

    // Cached slot SIM state for IRadioConfig::getSimSlotsStatus
    void UpdateCachedCardState(int slotId, int32_t cardState);
    int32_t GetCachedCardState(int slotId) const;
    void SetCachedSlotAttr(int slotId, const std::string& atr);
    std::string GetCachedSlotAtr(int slotId) const;
    void UpdateCachedSlotIccid(int slotId, const std::string& iccid);
    std::string GetSlotIccid(int slotId) const;
    std::vector<aidl_config::SimSlotStatus> BuildSimSlotStatuses() const;
    void NotifySimSlotsStatusChanged();
    void NotifySimStatusChanged(int slotId);
    void ScheduleIccidRefresh(int slotId, int delayMs);

    // Static RIL_Env trampolines registered with libsitril.so
    static void OnRequestCompleteStatic(RIL_Token t, SitRilErrno e, void* response,
                                        size_t responselen);
    static void OnUnsolicitedResponseStatic(int unsolResponse, const void* data, size_t datalen,
                                            RIL_SOCKET_ID socketId);
    static void RequestTimedCallbackStatic(RIL_TimedCallback callback, void* param,
                                           const struct timeval* relativeTime);
    static void OnRequestAckStatic(RIL_Token t);

  private:
    RilBridge();
    ~RilBridge();
    RilBridge(const RilBridge&) = delete;
    RilBridge& operator=(const RilBridge&) = delete;

    struct PendingRequest {
        int slotId;
        int rilRequest;
        int32_t serial;
        CompletionFn completion;
        AckFn ack;
    };

    struct TimedTask {
        std::chrono::steady_clock::time_point when;
        uint64_t seq;
        RIL_TimedCallback cb;
        void* param;

        bool operator>(const TimedTask& o) const {
            if (when != o.when) return when > o.when;
            return seq > o.seq;
        }
    };

    void HandleRequestComplete(RIL_Token t, SitRilErrno e, void* response, size_t responselen);
    void HandleRequestAck(RIL_Token t);
    void HandleUnsolicited(int unsolResponse, const void* data, size_t datalen, int slotId);
    void ScheduleTimedCallback(RIL_TimedCallback cb, void* param,
                               const struct timeval* relativeTime);
    void TimerLoop();

    void* dlHandle_ = nullptr;
    const SitRilRadioFunctions* funcs_ = nullptr;
    static const SitRilEnv kRilEnv;

    mutable std::mutex pendingMu_;
    std::unordered_map<RIL_Token, std::unique_ptr<PendingRequest>> pending_;

    mutable std::mutex indMu_;
    std::shared_ptr<aidl_config::IRadioConfigIndication> configInd_;
    std::shared_ptr<aidl_modem::IRadioModemIndication> modemInd_[kNumSlots];
    std::shared_ptr<aidl_sim::IRadioSimIndication> simInd_[kNumSlots];
    std::shared_ptr<aidl_network::IRadioNetworkIndication> networkInd_[kNumSlots];
    std::shared_ptr<aidl_data::IRadioDataIndication> dataInd_[kNumSlots];
    std::shared_ptr<aidl_messaging::IRadioMessagingIndication> messagingInd_[kNumSlots];
    std::shared_ptr<aidl_voice::IRadioVoiceIndication> voiceInd_[kNumSlots];

    mutable std::mutex cacheMu_;
    int32_t cachedCardState_[kNumSlots] = {0, 0};
    std::string cachedAtr_[kNumSlots];
    std::string cachedIccid_[kNumSlots];
    std::string cachedPlmn_[kNumSlots];
    std::string cachedSmsc_[kNumSlots];
    int wbAmrSlot_ = -1;
    bool slotDataRoaming_[kNumSlots] = {false, false};
    int preferredDataSlot_ = -1;
    int32_t requestedNetType_[kNumSlots] = {9, 9};  // NETWORK_MODE_LTE_GSM_WCDMA
    int lastDsSlot_ = -1;
    int32_t lastDsArg_ = -1;
    int32_t lastAppliedNetType_[kNumSlots] = {-1, -1};
    struct PendingDataModemApply {
        int targetSlot = -1;
        int32_t serial = 0;
        std::function<void(RadioResponseInfo)> onDone;
    };

    void FinishPreferredDataModemApply(std::function<void(RadioResponseInfo)> onDone,
                                       RadioResponseInfo info);

    int lastAllowDataSlot_ = -1;
    bool applyPreferredDataInFlight_ = false;
    bool pendingDataModemReconcile_ = false;
    std::deque<PendingDataModemApply> pendingDataModemApplies_;

    std::mutex timerMu_;
    std::condition_variable timerCv_;
    std::priority_queue<TimedTask, std::vector<TimedTask>, std::greater<TimedTask>> timerQueue_;
    uint64_t timerSeq_ = 0;
    bool timerStop_ = false;
    std::thread timerThread_;
};

}  // namespace m86::radio
