/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-ims-hal"

#include "M86ImsHal.h"

#include <android-base/properties.h>
#include <arpa/inet.h>
#include <log/log.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

namespace m86::radio {

using ::ndk::ScopedAStatus;

namespace {

constexpr int kImsSmsSendStatusOk = 1;
constexpr int kImsSmsSendStatusErrorFallback = 4;
constexpr int kImsSmsDeliverStatusOk = 1;
constexpr int kSmsResultErrorGenericFailure = 1;
constexpr int kSmsResultNoNetworkError = -1;

// Verified AOSP ImsReasonInfo constants for Q.850 / SIP disconnect mapping.
constexpr int32_t kImsReasonSipBusy = 338;
constexpr int32_t kImsReasonSipUserRejected = 361;

// Shannon 333 CP call_id is 0-based uint8_t (0..255). Return 256 when 0x64 AIMS_DIAL
// succeeded but 3011 CALL_STATUS has not yet delivered the CP call_id within the wait window.
constexpr int32_t kDialPendingCallId = 256;

// Yield after 0x68 AIMS_HIDDEN_MENU OK so CP IMSSH/IMSCH finishes 0x71bc + 0xdd init.
constexpr int kHiddenMenuSettleMs = 100;

class HiddenMenuTlvWriter {
  public:
    HiddenMenuTlvWriter(uint8_t* buf, size_t cap) : buf_(buf), cap_(cap) {}

    // All numeric 0x68 TLVs are 6 bytes unconditionally: uint16_t tag_le + uint32_t value_le.
    bool WriteU32(uint16_t tag, uint32_t value) {
        if (failed_ || cap_ - pos_ < 6) {
            failed_ = true;
            return false;
        }
        buf_[pos_++] = static_cast<uint8_t>(tag & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>((tag >> 8) & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>(value & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        return true;
    }

    // All string 0x68 TLVs are: uint16_t tag_le + ASCII bytes (no NUL) + "##" (0x23, 0x23).
    bool WriteString(uint16_t tag, const char* str) {
        const size_t len = (str != nullptr) ? std::strlen(str) : 0;
        if (failed_ || cap_ - pos_ < 4 + len) {
            failed_ = true;
            return false;
        }
        buf_[pos_++] = static_cast<uint8_t>(tag & 0xFFu);
        buf_[pos_++] = static_cast<uint8_t>((tag >> 8) & 0xFFu);
        if (len > 0) {
            std::memcpy(buf_ + pos_, str, len);
            pos_ += len;
        }
        buf_[pos_++] = 0x23u;
        buf_[pos_++] = 0x23u;
        return true;
    }

    bool Ok() const { return !failed_; }
    size_t Size() const { return pos_; }

  private:
    uint8_t* buf_;
    size_t cap_;
    size_t pos_ = 0;
    bool failed_ = false;
};

class ByteReader {
  public:
    ByteReader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    size_t Remaining() const { return len_ - pos_; }

    bool ReadU8(uint8_t* out) {
        if (Remaining() < 1) return false;
        *out = data_[pos_++];
        return true;
    }

    bool ReadU16Le(uint16_t* out) {
        if (Remaining() < 2) return false;
        *out = static_cast<uint16_t>(data_[pos_]) |
               (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
        pos_ += 2;
        return true;
    }

    bool ReadBytes(std::string* out, size_t count) {
        if (Remaining() < count) return false;
        out->assign(reinterpret_cast<const char*>(data_ + pos_), count);
        pos_ += count;
        return true;
    }

    bool Skip(size_t count) {
        if (Remaining() < count) return false;
        pos_ += count;
        return true;
    }

  private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_ = 0;
};

// Strips "tel:" / "sip:" / "sips:" prefixes, "@domain", and ";params" from caller URIs.
std::string NormalizePhoneUri(const std::string& raw) {
    size_t start = 0;
    while (start < raw.size() &&
           (std::isspace(static_cast<unsigned char>(raw[start])) || raw[start] == '<' ||
            raw[start] == '"')) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start &&
           (raw[end - 1] == '\0' || std::isspace(static_cast<unsigned char>(raw[end - 1])) ||
            raw[end - 1] == '>' || raw[end - 1] == '"')) {
        --end;
    }
    std::string s = raw.substr(start, end - start);

    auto startsWithCI = [&](const char* prefix) {
        const size_t n = std::strlen(prefix);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; ++i) {
            if (std::tolower(static_cast<unsigned char>(s[i])) !=
                std::tolower(static_cast<unsigned char>(prefix[i]))) {
                return false;
            }
        }
        return true;
    };

    if (startsWithCI("sips:")) {
        s.erase(0, 5);
    } else if (startsWithCI("sip:")) {
        s.erase(0, 4);
    } else if (startsWithCI("tel:")) {
        s.erase(0, 4);
    }

    const size_t atPos = s.find('@');
    if (atPos != std::string::npos) {
        s.resize(atPos);
    }
    const size_t semiPos = s.find(';');
    if (semiPos != std::string::npos) {
        s.resize(semiPos);
    }
    return s;
}

std::vector<std::string> ParseAssociatedUris(const std::string& raw) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < raw.size()) {
        while (i < raw.size() &&
               (raw[i] == '\0' || raw[i] == ',' || raw[i] == ';' || raw[i] == '<' ||
                raw[i] == '>' || std::isspace(static_cast<unsigned char>(raw[i])))) {
            ++i;
        }
        const size_t start = i;
        while (i < raw.size() && raw[i] != '\0' && raw[i] != ',' && raw[i] != ';' &&
               raw[i] != '<' && raw[i] != '>' && !std::isspace(static_cast<unsigned char>(raw[i]))) {
            ++i;
        }
        if (i > start) {
            out.emplace_back(raw.substr(start, i - start));
        }
    }
    return out;
}

std::string StripPrefixAndScope(const std::string& addrWithPrefix) {
    std::string host = addrWithPrefix;
    const size_t slash = host.find('/');
    if (slash != std::string::npos) {
        host.resize(slash);
    }
    const size_t pct = host.find('%');
    if (pct != std::string::npos) {
        host.resize(pct);
    }
    return host;
}

bool IsIpv6LinkLocal(const uint8_t v6[16]) {
    return v6[0] == 0xfe && (v6[1] & 0xc0) == 0x80;
}

bool IsIpv6Loopback(const uint8_t v6[16]) {
    for (int i = 0; i < 15; ++i) {
        if (v6[i] != 0) return false;
    }
    return v6[15] == 1;
}

uint16_t MapAidlToAimsCallType(int32_t callType, bool isEmergency) {
    if (isEmergency) return AIMS_CALL_TYPE_EMC_VOICE;
    if (callType == aidl_ims::ImsCallInfo::CALL_TYPE_VT) return AIMS_CALL_TYPE_VIDEO;
    return AIMS_CALL_TYPE_VOICE;
}

int32_t MapAimsToAidlCallType(uint16_t wireType) {
    if (wireType == AIMS_CALL_TYPE_VIDEO) return aidl_ims::ImsCallInfo::CALL_TYPE_VT;
    return aidl_ims::ImsCallInfo::CALL_TYPE_VOICE;
}

int32_t MapWireCallState(uint8_t wireState) {
    switch (wireState) {
        case AIMS_CALL_STATE_ACTIVE: return aidl_ims::ImsCallInfo::STATE_ACTIVE;
        case AIMS_CALL_STATE_HOLDING:
        case AIMS_CALL_STATE_REMOTE_HOLD: return aidl_ims::ImsCallInfo::STATE_HOLDING;
        case AIMS_CALL_STATE_DIALING: return aidl_ims::ImsCallInfo::STATE_DIALING;
        case AIMS_CALL_STATE_ALERTING: return aidl_ims::ImsCallInfo::STATE_ALERTING;
        case AIMS_CALL_STATE_INCOMING: return aidl_ims::ImsCallInfo::STATE_INCOMING;
        case AIMS_CALL_STATE_WAITING: return aidl_ims::ImsCallInfo::STATE_WAITING;
        case AIMS_CALL_STATE_RELEASED: return aidl_ims::ImsCallInfo::STATE_TERMINATED;
        case AIMS_CALL_STATE_DISCONNECTING: return aidl_ims::ImsCallInfo::STATE_DISCONNECTING;
        default: return aidl_ims::ImsCallInfo::STATE_IDLE;
    }
}

int32_t MapQ850EndCauseToImsReason(uint8_t endCause) {
    switch (endCause) {
        case 0x11: return kImsReasonSipBusy;
        case 0x15: return kImsReasonSipUserRejected;
        default: return 0;  // Let M86ImsCallSession choose local vs remote normal clearing
    }
}

bool IsCmccPlmn(const std::string& plmn) {
    return plmn == "46000" || plmn == "46002" || plmn == "46004" || plmn == "46007" ||
           plmn == "46008";
}

std::string ExtractCsvSlotToken(const std::string& csv, int slotId) {
    size_t start = 0;
    int idx = 0;
    while (start <= csv.size()) {
        size_t comma = csv.find(',', start);
        if (comma == std::string::npos) comma = csv.size();
        if (idx == slotId) {
            return csv.substr(start, comma - start);
        }
        if (comma == csv.size()) break;
        start = comma + 1;
        ++idx;
    }
    return {};
}

}  // namespace

std::shared_ptr<M86ImsHal> M86ImsHal::Instance() {
    static std::shared_ptr<M86ImsHal> inst = ::ndk::SharedRefBase::make<M86ImsHal>();
    return inst;
}

M86ImsHal::M86ImsHal()
    : deathRecipient_(AIBinder_DeathRecipient_new(&M86ImsHal::OnCallbackBinderDied)) {
    for (int i = 0; i < kNumSlots; ++i) {
        slots_[i].regInfo.slotId = i;
        slots_[i].regInfo.regState = aidl_ims::ImsRegistrationInfo::REG_STATE_DEREGISTERED;
        slots_[i].regInfo.registrationTech = aidl_ims::ImsRegistrationInfo::REG_TECH_NONE;
        slots_[i].pdnInfo.slotId = i;
        slots_[i].pdnInfo.cid = -1;
        slots_[i].pdnInfo.active = false;
    }
}

M86ImsHal::~M86ImsHal() {
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        regStop_ = true;
    }
    regCv_.notify_all();
    RilClientSocket::Instance().Stop();
    if (regThread_.joinable()) {
        regThread_.join();
    }
}

void M86ImsHal::Start() {
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        if (!regThread_.joinable()) {
            regStop_ = false;
            regThread_ = std::thread(&M86ImsHal::RegWorkerLoop, this);
        }
    }
    RilClientSocket::Instance().Start(
            [this](uint8_t ch, uint32_t msgId, const uint8_t* payload, size_t len) {
                OnRilClientUnsol(ch, msgId, payload, len);
            },
            [this]() { OnRilClientConnected(); });
}

void M86ImsHal::OnCallbackBinderDied(void* cookie) {
    if (cookie != nullptr) {
        static_cast<M86ImsHal*>(cookie)->HandleCallbackDied();
    }
}

void M86ImsHal::HandleCallbackDied() {
    ALOGW("M86ImsService callback binder died; clearing callback reference");
    std::lock_guard<std::mutex> lk(cbMu_);
    callback_.reset();
}

std::shared_ptr<aidl_ims::IM86ImsCallback> M86ImsHal::GetCallback() const {
    std::lock_guard<std::mutex> lk(cbMu_);
    return callback_;
}

ScopedAStatus M86ImsHal::registerCallback(
        const std::shared_ptr<aidl_ims::IM86ImsCallback>& callback) {
    {
        std::lock_guard<std::mutex> lk(cbMu_);
        if (callback_ && callback_->asBinder().get()) {
            AIBinder_unlinkToDeath(callback_->asBinder().get(), deathRecipient_.get(), this);
        }
        callback_ = callback;
        if (callback_ && callback_->asBinder().get()) {
            AIBinder_linkToDeath(callback_->asBinder().get(), deathRecipient_.get(), this);
        }
    }
    ALOGI("Registered M86ImsService callback (bound=%d)", callback != nullptr ? 1 : 0);
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::unregisterCallback(
        const std::shared_ptr<aidl_ims::IM86ImsCallback>& callback) {
    std::lock_guard<std::mutex> lk(cbMu_);
    if (callback_ && (!callback || callback_->asBinder().get() == callback->asBinder().get())) {
        if (callback_->asBinder().get()) {
            AIBinder_unlinkToDeath(callback_->asBinder().get(), deathRecipient_.get(), this);
        }
        callback_.reset();
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::setImsEnabled(int32_t slotId, bool enabled) {
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }
    bool wasPdnActive = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].enabled = enabled;
        wasPdnActive = slots_[slotId].pdnInfo.active;
    }
    ALOGI("slot%d setImsEnabled(%d) (pdnActive=%d)", slotId + 1, enabled ? 1 : 0,
          wasPdnActive ? 1 : 0);
    if (enabled) {
        if (wasPdnActive) {
            ScheduleRegSync(slotId, false /* forceResend */);
        }
    } else {
        ScheduleDereg(slotId);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::setFeatureCapabilities(int32_t slotId, int32_t capabilityMask) {
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }
    bool needUpdate = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        if (slots_[slotId].requestedCaps != capabilityMask) {
            slots_[slotId].requestedCaps = capabilityMask;
            needUpdate = slots_[slotId].enabled && slots_[slotId].pdnInfo.active;
        }
    }
    ALOGI("slot%d setFeatureCapabilities(0x%x)", slotId + 1, capabilityMask);
    if (needUpdate) {
        ScheduleRegSync(slotId, false /* forceResend */);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::getRegistrationInfo(int32_t slotId, aidl_ims::ImsRegistrationInfo* out) {
    if (!out) return ScopedAStatus::ok();
    if (!IsValidSlot(slotId)) {
        *out = aidl_ims::ImsRegistrationInfo{};
        out->slotId = slotId;
        return ScopedAStatus::ok();
    }
    std::lock_guard<std::mutex> lk(stateMu_);
    *out = slots_[slotId].regInfo;
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::dial(int32_t slotId, const std::string& number, int32_t clir,
                              int32_t callType, bool isEmergency, int32_t* outCallId) {
    if (!outCallId) return ScopedAStatus::ok();
    *outCallId = -1;
    if (!IsValidSlot(slotId) || number.empty()) {
        return ScopedAStatus::ok();
    }

    AimsDialVoiceWire wire{};
    wire.call_type = MapAidlToAimsCallType(callType, isEmergency);
    wire.clir_status = (clir >= 0 && clir <= 2) ? static_cast<uint8_t>(clir) : 0u;
    const size_t numLen = std::min<size_t>(number.size(), 512);
    wire.num_len = static_cast<uint16_t>(numLen);
    std::memcpy(wire.number, number.data(), numLen);
    wire.ussd_len = 0;
    wire.video_rtp_port = 0;

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto& st = slots_[slotId];
        st.pendingDial = true;
        st.pendingDialCallId = -1;
        st.pendingDialNumber = number;
        st.pendingDialCallType = callType;
        st.pendingDialEmergency = isEmergency;
    }

    ALOGI("slot%d AIMS_DIAL (0x64): call_type=0x%04x clir=%u num_len=%zu emc=%d", slotId + 1,
          wire.call_type, wire.clir_status, numLen, isEmergency ? 1 : 0);

    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_DIAL, &wire, sizeof(wire), 5000);
    if (!rsp.transportOk || rsp.result != SIT_RIL_E_SUCCESS) {
        ALOGW("slot%d AIMS_DIAL failed: transportOk=%d result=%u", slotId + 1,
              rsp.transportOk ? 1 : 0, rsp.result);
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].pendingDial = false;
        slots_[slotId].pendingDialCallId = -1;
        slots_[slotId].pendingDialNumber.clear();
        return ScopedAStatus::ok();
    }

    // CP assigns 0-based call_id (0..255) asynchronously in 3011 CALL_STATUS (DIALING); wait
    // briefly to return the exact CP call_id, or kDialPendingCallId (256) so M86ImsCallSession
    // keeps mCallId=-1 and binds on 3011 without mistaking pending dial for call_id=0.
    std::unique_lock<std::mutex> lk(stateMu_);
    dialCv_.wait_for(lk, std::chrono::milliseconds(600), [&] {
        return !slots_[slotId].pendingDial || slots_[slotId].pendingDialCallId >= 0;
    });
    const int32_t assignedId = slots_[slotId].pendingDialCallId;
    *outCallId = (assignedId >= 0) ? assignedId : kDialPendingCallId;
    ALOGI("slot%d AIMS_DIAL accepted -> callId=%d", slotId + 1, *outCallId);
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::answer(int32_t slotId, int32_t callId, int32_t callType,
                                int32_t* outStatus) {
    if (!outStatus) return ScopedAStatus::ok();
    *outStatus = -1;
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }

    AimsAnswerWire wire{};
    wire.call_type = MapAidlToAimsCallType(callType, false);
    wire.accept_type = 0u;  // ACCEPT
    wire.video_rtp_port = 0u;

    ALOGI("slot%d AIMS_ANSWER (0x65): callId=%d call_type=0x%04x", slotId + 1, callId,
          wire.call_type);
    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_ANSWER, &wire, sizeof(wire), 5000);
    *outStatus = (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS) ? 0 : -1;
    return ScopedAStatus::ok();
}

int32_t M86ImsHal::SendHangupOrReject(int32_t slotId, int32_t callId, bool isReject) {
    if (!IsValidSlot(slotId)) {
        return -1;
    }

    int32_t targetId = callId;
    if (targetId < 0) {
        std::lock_guard<std::mutex> lk(stateMu_);
        for (const auto& c : slots_[slotId].calls) {
            if (c.callId >= 0) {
                targetId = c.callId;
                break;
            }
        }
    }

    if (targetId < 0 && isReject) {
        // Fallback reject via 0x65 accept_type=0x0d if call_id not yet populated.
        AimsAnswerWire ans{};
        ans.call_type = AIMS_CALL_TYPE_VOICE;
        ans.accept_type = 0x0du;
        ans.video_rtp_port = 0u;
        const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
                static_cast<uint8_t>(slotId), RILC_REQ_AIMS_ANSWER, &ans, sizeof(ans), 5000);
        return (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS) ? 0 : -1;
    }

    if (targetId < 0 || targetId > 255) {
        ALOGW("slot%d hangup requested with no active CP call_id (callId=%d)", slotId + 1, callId);
        return -1;
    }

    AimsHangupWire wire{};
    wire.call_id = static_cast<uint8_t>(targetId);
    wire.is_release = 1u;
    wire.cause = isReject ? 0x11u /* USER_BUSY */ : 0x10u /* NORMAL_CALL_CLEARING */;

    ALOGI("slot%d AIMS_HANGUP (0x66): call_id=%u cause=0x%02x (reject=%d)", slotId + 1, wire.call_id,
          wire.cause, isReject ? 1 : 0);
    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_HANGUP, &wire, sizeof(wire), 5000);
    return (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS) ? 0 : -1;
}

ScopedAStatus M86ImsHal::hangup(int32_t slotId, int32_t callId, int32_t reason,
                                int32_t* outStatus) {
    (void)reason;
    if (outStatus) {
        *outStatus = SendHangupOrReject(slotId, callId, false /* isReject */);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::reject(int32_t slotId, int32_t callId, int32_t reason,
                                int32_t* outStatus) {
    (void)reason;
    if (outStatus) {
        *outStatus = SendHangupOrReject(slotId, callId, true /* isReject */);
    }
    return ScopedAStatus::ok();
}

int32_t M86ImsHal::SendCallManage(int32_t slotId, uint8_t ssType, int32_t callId) {
    if (!IsValidSlot(slotId) || callId < 0 || callId > 255) {
        return -1;
    }
    AimsCallManageWire wire{};
    wire.ss_type = ssType;
    wire.call_id_1 = static_cast<uint8_t>(callId);
    wire.call_id_2 = 0u;
    ALOGI("slot%d AIMS_CALL_MANAGE (0x6a): ss_type=%u call_id=%u", slotId + 1, wire.ss_type,
          wire.call_id_1);
    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_CALL_MANAGE, &wire, sizeof(wire), 5000);
    return (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS) ? 0 : -1;
}

ScopedAStatus M86ImsHal::hold(int32_t slotId, int32_t callId, int32_t* outStatus) {
    if (outStatus) {
        *outStatus = SendCallManage(slotId, 1u /* HOLD */, callId);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::resume(int32_t slotId, int32_t callId, int32_t* outStatus) {
    if (outStatus) {
        *outStatus = SendCallManage(slotId, 2u /* RESUME */, callId);
    }
    return ScopedAStatus::ok();
}

int32_t M86ImsHal::SendDtmfWire(int32_t slotId, int32_t callId, uint8_t dtmfType,
                                const std::string& digit) {
    if (!IsValidSlot(slotId) || callId < 0 || callId > 255) {
        return -1;
    }
    AimsDtmfWire wire{};
    wire.call_id = static_cast<uint8_t>(callId);
    wire.dtmf_type = dtmfType;
    wire.digit_ascii = digit.empty() ? 0u : static_cast<uint8_t>(digit[0]);
    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_SEND_DTMF, &wire, sizeof(wire), 3000);
    return (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS) ? 0 : -1;
}

ScopedAStatus M86ImsHal::sendDtmf(int32_t slotId, int32_t callId, const std::string& digit,
                                  int32_t* outStatus) {
    if (outStatus) {
        *outStatus = SendDtmfWire(slotId, callId, 0u /* BURST */, digit);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::startDtmf(int32_t slotId, int32_t callId, const std::string& digit,
                                   int32_t* outStatus) {
    if (outStatus) {
        *outStatus = SendDtmfWire(slotId, callId, 1u /* START */, digit);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::stopDtmf(int32_t slotId, int32_t callId, int32_t* outStatus) {
    if (outStatus) {
        *outStatus = SendDtmfWire(slotId, callId, 2u /* STOP */, "");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::setMute(int32_t slotId, bool muted, int32_t* outStatus) {
    if (outStatus) {
        *outStatus = -1;
    }
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }
    // AIMS shares the CP VCG uplink mute control via standard RIL SIT_REQ_SET_MUTE (53).
    RilBridge::Instance().SendSimpleIntRequest(slotId, SIT_REQ_SET_MUTE, muted ? 1 : 0, 0, nullptr);
    if (outStatus) {
        *outStatus = 0;
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::getCurrentCalls(int32_t slotId,
                                         std::vector<aidl_ims::ImsCallInfo>* outCalls) {
    if (!outCalls) return ScopedAStatus::ok();
    outCalls->clear();
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }
    std::lock_guard<std::mutex> lk(stateMu_);
    *outCalls = slots_[slotId].calls;
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::sendSms(int32_t slotId, int32_t token, int32_t messageRef,
                                 const std::string& smscPdu, const std::vector<uint8_t>& pdu,
                                 bool isRetry, int32_t* outStatus) {
    (void)isRetry;
    if (!outStatus) return ScopedAStatus::ok();
    *outStatus = -1;
    if (!IsValidSlot(slotId) || pdu.empty() || pdu.size() > 244) {
        return ScopedAStatus::ok();
    }

    AimsSendSmsWire wire{};
    if (!smscPdu.empty()) {
        std::vector<uint8_t> bcd = HexToBytes(smscPdu.c_str());
        const size_t n = std::min<size_t>(bcd.size(), sizeof(wire.smsc_bcd));
        wire.smsc_bcd_len = static_cast<uint8_t>(n);
        if (n > 0) {
            std::memcpy(wire.smsc_bcd, bcd.data(), n);
        }
    }
    wire.msg_tpid = static_cast<uint8_t>(token & 0xFF);
    wire.sms_pdu_len = static_cast<uint8_t>(pdu.size());
    std::memcpy(wire.sms_pdu, pdu.data(), pdu.size());

    ALOGI("slot%d AIMS_SEND_SMS (0x79): token=%d pdu_len=%u", slotId + 1, token, wire.sms_pdu_len);
    const bool queued = RilClientSocket::Instance().SendRequestAsync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_SEND_SMS, &wire, sizeof(wire),
            [this, slotId, token, messageRef](const RilClientResponse& rsp) {
                auto cb = GetCallback();
                if (!cb) return;
                if (rsp.transportOk && rsp.result == SIT_RIL_E_SUCCESS &&
                    rsp.payload.size() >= sizeof(AimsSendSmsRspWire)) {
                    AimsSendSmsRspWire s{};
                    std::memcpy(&s, rsp.payload.data(), sizeof(s));
                    if (s.result == 0) {
                        cb->onSmsSendResult(slotId, token, s.msg_ref, kImsSmsSendStatusOk, 0,
                                            kSmsResultNoNetworkError);
                    } else {
                        cb->onSmsSendResult(slotId, token, s.msg_ref, kImsSmsSendStatusErrorFallback,
                                            kSmsResultErrorGenericFailure,
                                            static_cast<int32_t>(s.error_code));
                    }
                } else {
                    cb->onSmsSendResult(slotId, token, messageRef, kImsSmsSendStatusErrorFallback,
                                        kSmsResultErrorGenericFailure, kSmsResultNoNetworkError);
                }
            });
    *outStatus = queued ? 0 : -1;
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::acknowledgeSms(int32_t slotId, int32_t token, int32_t messageRef,
                                        int32_t result) {
    (void)messageRef;
    if (!IsValidSlot(slotId)) {
        return ScopedAStatus::ok();
    }
    AimsAckGsmSmsWire wire{};
    wire.result = (result == kImsSmsDeliverStatusOk) ? 0u : 1u;
    wire.msg_tpid = static_cast<uint8_t>(token & 0xFF);
    wire.tpdu_len = 0u;
    RilClientSocket::Instance().SendRequestAsync(static_cast<uint8_t>(slotId),
                                                 RILC_REQ_AIMS_ACK_INCOMING_GSM_SMS, &wire,
                                                 sizeof(wire), nullptr);
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::notifyPdnState(const aidl_ims::ImsPdnInfo& pdnInfo) {
    if (!IsValidSlot(pdnInfo.slotId)) {
        return ScopedAStatus::ok();
    }
    const int slotId = pdnInfo.slotId;
    bool shouldRegister = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].pdnInfo = pdnInfo;
        shouldRegister = pdnInfo.active && slots_[slotId].enabled;
    }

    ALOGI("slot%d notifyPdnState: active=%d ifname=%s proto=%s addrs=%zu pcscf=%zu", slotId + 1,
          pdnInfo.active ? 1 : 0, pdnInfo.ifname.c_str(), pdnInfo.protocol.c_str(),
          pdnInfo.addresses.size(), pdnInfo.pcscf.size());

    if (pdnInfo.active) {
        if (shouldRegister) {
            ScheduleRegSync(slotId, false /* forceResend */);
        }
    } else {
        ScheduleDereg(slotId);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::setConfigInt(int32_t slotId, int32_t item, int32_t value) {
    (void)slotId;
    (void)item;
    (void)value;
    ALOGD("slot%d setConfigInt(item=%d, value=%d)", slotId + 1, item, value);
    return ScopedAStatus::ok();
}

ScopedAStatus M86ImsHal::setConfigString(int32_t slotId, int32_t item, const std::string& value) {
    (void)slotId;
    (void)item;
    (void)value;
    ALOGD("slot%d setConfigString(item=%d, len=%zu)", slotId + 1, item, value.size());
    return ScopedAStatus::ok();
}

uint8_t M86ImsHal::DetectOperatorId(int slotId) const {
    std::string plmn = RilBridge::Instance().GetCachedPlmn(slotId);
    if (plmn.size() < 5) {
        plmn = ExtractCsvSlotToken(android::base::GetProperty("gsm.sim.operator.numeric", ""),
                                   slotId);
    }
    if (plmn.size() < 5) {
        plmn = android::base::GetProperty("ril.context.net.current_plmn", "");
    }
    if (IsCmccPlmn(plmn)) {
        return AIMS_OPERATOR_CMCC;
    }
    return AIMS_OPERATOR_UNKNOWN;
}

bool M86ImsHal::BuildPdnInfoWireLocked(int slotId, AimsPdnInfoWire* out, bool* ipChanged) const {
    const SlotState& st = slots_[slotId];
    if (!st.pdnInfo.active) {
        return false;
    }

    AimsPdnInfoWire wire{};
    wire.pdn_type = AIMS_PDN_TYPE_IMS;

    bool hasV4 = false;
    bool hasGlobalV6 = false;
    bool hasLinkLocalV6 = false;
    uint8_t linkLocalV6[16]{};

    for (const std::string& rawAddr : st.pdnInfo.addresses) {
        const std::string host = StripPrefixAndScope(rawAddr);
        if (host.empty()) continue;

        if (host.find(':') == std::string::npos) {
            if (!hasV4) {
                uint8_t v4[4]{};
                if (inet_pton(AF_INET, host.c_str(), v4) == 1 && v4[0] != 127) {
                    std::memcpy(wire.ipv4_addr, v4, 4);
                    hasV4 = true;
                }
            }
        } else {
            uint8_t v6[16]{};
            if (inet_pton(AF_INET6, host.c_str(), v6) == 1 && !IsIpv6Loopback(v6)) {
                if (!IsIpv6LinkLocal(v6)) {
                    if (!hasGlobalV6) {
                        std::memcpy(wire.ipv6_addr, v6, 16);
                        hasGlobalV6 = true;
                    }
                } else if (!hasLinkLocalV6) {
                    std::memcpy(linkLocalV6, v6, 16);
                    hasLinkLocalV6 = true;
                }
            }
        }
    }

    bool hasV6 = hasGlobalV6;
    if (!hasGlobalV6 && hasLinkLocalV6) {
        std::memcpy(wire.ipv6_addr, linkLocalV6, 16);
        hasV6 = true;
    }

    if (hasV4 && hasV6) {
        wire.ip_type = 3u;
    } else if (hasV6) {
        wire.ip_type = 2u;
    } else if (hasV4) {
        wire.ip_type = 1u;
    } else {
        return false;
    }

    const int32_t caps = st.requestedCaps;
    const bool voiceOn = (caps & aidl_ims::ImsRegistrationInfo::CAP_VOICE) != 0;
    const bool smsOn = (caps & aidl_ims::ImsRegistrationInfo::CAP_SMS) != 0;
    const bool videoOn = (caps & aidl_ims::ImsRegistrationInfo::CAP_VIDEO) != 0;

    wire.hd_voice_flags = voiceOn ? 0x10u : 0x00u;
    wire.operator_id = DetectOperatorId(slotId);
    wire.require_volte_autoconfig = 0u;
    wire.require_rcs_autoconfig = 0u;

    uint8_t offering = 0u;
    if (voiceOn) offering |= 0x01u;
    if (smsOn) offering |= 0x02u;
    if (videoOn) offering |= 0x08u;
    if (offering == 0u) offering = 0x03u;
    wire.offering_type = offering;
    wire.reg_type = 0u;   // IMSVOLTE
    wire.init_type = 0u;  // Normal Init

    const bool changedIp =
            st.pdnSentOnce &&
            (wire.ip_type != st.lastPdnWire.ip_type ||
             std::memcmp(wire.ipv4_addr, st.lastPdnWire.ipv4_addr, 4) != 0 ||
             std::memcmp(wire.ipv6_addr, st.lastPdnWire.ipv6_addr, 16) != 0);

    wire.reg_style = st.pdnSentOnce ? 1u : 0u;
    wire.pdn_new = changedIp ? 1u : 0u;

    *out = wire;
    if (ipChanged) *ipChanged = changedIp;
    return true;
}

bool M86ImsHal::BuildHiddenMenuWire(uint8_t operatorId, AimsHiddenMenuWire* out) {
    if (out == nullptr) {
        return false;
    }
    std::memset(out, 0, sizeof(*out));
    out->more_ipc = 0u;  // Single-shot packet; CP triggers NS 0x71bc immediately.

    HiddenMenuTlvWriter w(out->tlv_data, sizeof(out->tlv_data));

    // RegInfo: omit 0x0001..0x0006, 0x0008 (USIM-derived), 0x000c (PCO P-CSCF IPv6).
    w.WriteString(0x0007u, "ims");       // RegInfo.Apn
    w.WriteU32(0x0009u, 5060u);          // RegInfo.SelfPort (low 16b)
    w.WriteU32(0x000au, 5060u);          // RegInfo.PcscfPort (low 16b)
    w.WriteU32(0x000bu, 600000u);        // RegInfo.Regexp (MUST be > 0; 0 triggers dereg)

    // MediaInfo (voice-only; omit optional video tags 0x0103..0x0106, 0x010a..0x010b).
    w.WriteU32(0x0101u, 1u);             // MediaInfo.CurrDispForamtVal
    w.WriteU32(0x0102u, 1u);             // MediaInfo.PrefAudioCodecVal (AMR-WB)
    w.WriteU32(0x0107u, 0u);             // MediaInfo.AudioCodecModeVal
    w.WriteU32(0x0108u, 7010u);          // MediaInfo.AudioPort1Val (RTP min)
    w.WriteU32(0x0109u, 7050u);          // MediaInfo.AudioPort2Val (RTP max)
    w.WriteU32(0x010cu, 128u);           // MediaInfo.CodecBandwidthVal
    w.WriteU32(0x010du, 12u);            // MediaInfo.AudioBitRateVal
    w.WriteU32(0x010eu, 20u);            // MediaInfo.AmrBundlingRateVal (20 ms ptime)
    w.WriteU32(0x010fu, 30u);            // MediaInfo.AudioVideoTxVal
    w.WriteU32(0x0110u, 70u);            // MediaInfo.JitterBufferSettingVal

    // SessionInfo: omit 0x0201..0x0202 (USIM-derived), 0x0206, 0x0219 (CP auto-selects CMCC).
    w.WriteU32(0x0203u, 600000u);        // SessionInfo.RegisterTimerVal
    w.WriteU32(0x0204u, 600000u);        // SessionInfo.SubscriberTimerVal
    w.WriteU32(0x0205u, 1800u);          // SessionInfo.SessionExpireVal (RFC 4028 / CMCC)
    w.WriteString(0x0207u, (operatorId == AIMS_OPERATOR_CMCC)
                                   ? "CMCC VoLTE-1.0 SEC-SLSI/AIMS2016"
                                   : "Meizu PRO5 VoLTE/1.0");
    w.WriteU32(0x0208u, 2000u);          // SessionInfo.SipTimerT1Val
    w.WriteU32(0x0209u, 16000u);         // SessionInfo.SipTimerT2Val
    w.WriteU32(0x020au, 17000u);         // SessionInfo.SipTimerFVal (T4)
    w.WriteU32(0x020bu, 2000u);          // SessionInfo.TimerA
    w.WriteU32(0x020cu, 128000u);        // SessionInfo.TimerB
    w.WriteU32(0x020du, 180000u);        // SessionInfo.TimerC
    w.WriteU32(0x020eu, 32000u);         // SessionInfo.TimerD
    w.WriteU32(0x020fu, 2000u);          // SessionInfo.TimerE
    w.WriteU32(0x0210u, 128000u);        // SessionInfo.TimerF
    w.WriteU32(0x0211u, 2000u);          // SessionInfo.TimerG
    w.WriteU32(0x0212u, 128000u);        // SessionInfo.TimerH
    w.WriteU32(0x0213u, 17000u);         // SessionInfo.TimerI
    w.WriteU32(0x0214u, 128000u);        // SessionInfo.TimerJ
    w.WriteU32(0x0215u, 17000u);         // SessionInfo.TimerK
    w.WriteU32(0x0216u, 2000u);          // SessionInfo.Timer1
    w.WriteU32(0x0217u, 16000u);         // SessionInfo.Timer2
    w.WriteU32(0x0218u, 17000u);         // SessionInfo.Timer4

    // SmsInfo: omit 0x0301 (USIM EF_SMSP) and 0x0303 (ViLTE video array).
    w.WriteU32(0x0302u, 1u);             // SmsInfo.SmsPrefMode (SMS-over-IP preferred)

    if (!w.Ok() || w.Size() > sizeof(out->tlv_data)) {
        return false;
    }
    out->tlv_len = static_cast<uint16_t>(w.Size());
    return true;
}

void M86ImsHal::ScheduleRegSync(int slotId, bool forceResend) {
    if (!IsValidSlot(slotId)) return;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].deregPending = false;
        slots_[slotId].regSyncPending = true;
        if (forceResend) {
            slots_[slotId].regForceResend = true;
        }
    }
    regCv_.notify_one();
}

void M86ImsHal::ScheduleDereg(int slotId) {
    if (!IsValidSlot(slotId)) return;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].regSyncPending = false;
        slots_[slotId].regForceResend = false;
        slots_[slotId].deregPending = true;
    }
    regCv_.notify_one();
}

void M86ImsHal::RegWorkerLoop() {
    while (true) {
        int workSlot = -1;
        bool doDereg = false;
        bool doForceResend = false;

        {
            std::unique_lock<std::mutex> lk(stateMu_);
            regCv_.wait(lk, [this] {
                if (regStop_) return true;
                for (int i = 0; i < kNumSlots; ++i) {
                    if (slots_[i].deregPending || slots_[i].regSyncPending) {
                        return true;
                    }
                }
                return false;
            });
            if (regStop_) {
                return;
            }
            for (int i = 0; i < kNumSlots; ++i) {
                if (slots_[i].deregPending) {
                    slots_[i].deregPending = false;
                    workSlot = i;
                    doDereg = true;
                    break;
                }
                if (slots_[i].regSyncPending) {
                    slots_[i].regSyncPending = false;
                    doForceResend = slots_[i].regForceResend;
                    slots_[i].regForceResend = false;
                    workSlot = i;
                    break;
                }
            }
        }

        if (workSlot < 0) {
            continue;
        }
        if (doDereg) {
            ProcessSlotDereg(workSlot);
        } else {
            ProcessSlotRegistration(workSlot, doForceResend);
        }
    }
}

void M86ImsHal::ProcessSlotRegistration(int slotId, bool forceResend) {
    if (!IsValidSlot(slotId)) return;
    if (!RilClientSocket::Instance().IsConnected()) {
        ALOGI("slot%d deferring AIMS registration (0x68/0x69): RIL-CLIENT not yet connected",
              slotId + 1);
        return;
    }

    AimsPdnInfoWire wire{};
    bool ipChanged = false;
    bool needHiddenMenu = false;
    uint8_t operatorId = AIMS_OPERATOR_UNKNOWN;
    uint64_t epoch = 0;

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        const SlotState& st = slots_[slotId];
        if (!st.enabled || !st.pdnInfo.active || st.deregPending) {
            return;
        }
        if (!BuildPdnInfoWireLocked(slotId, &wire, &ipChanged)) {
            ALOGW("slot%d IMS PDN active without usable IPv4/IPv6 address; skipping 0x68/0x69",
                  slotId + 1);
            return;
        }
        needHiddenMenu = !st.hiddenMenuSent;
        if (!needHiddenMenu && !forceResend && st.pdnSentOnce && !ipChanged &&
            wire.hd_voice_flags == st.lastPdnWire.hd_voice_flags &&
            wire.offering_type == st.lastPdnWire.offering_type &&
            wire.operator_id == st.lastPdnWire.operator_id) {
            return;
        }
        operatorId = wire.operator_id;
        epoch = st.radioEpoch;
    }

    // Mandatory before first 0x69 on commercial PRO 5 (NV 0x40 Read.Setting == 0):
    // populate CP IMSSH_ConfigDB (SelfPort/PcscfPort/Regexp/timers/audio) via 0x68.
    if (needHiddenMenu) {
        AimsHiddenMenuWire hmWire{};
        if (!BuildHiddenMenuWire(operatorId, &hmWire)) {
            ALOGE("slot%d failed to build AIMS_HIDDEN_MENU (0x68) wire payload", slotId + 1);
            return;
        }

        const uint16_t tlvLen = hmWire.tlv_len;
        ALOGI("slot%d sending AIMS_HIDDEN_MENU (0x68): op_id=%u more_ipc=%u tlv_len=%u",
              slotId + 1, operatorId, hmWire.more_ipc, tlvLen);

        const RilClientResponse hmRsp = RilClientSocket::Instance().SendRequestSync(
                static_cast<uint8_t>(slotId), RILC_REQ_AIMS_HIDDEN_MENU, &hmWire, sizeof(hmWire),
                5000);
        ALOGI("slot%d AIMS_HIDDEN_MENU (0x68) rsp: transportOk=%d result=%u", slotId + 1,
              hmRsp.transportOk ? 1 : 0, hmRsp.result);
        if (!hmRsp.transportOk || hmRsp.result != SIT_RIL_E_SUCCESS) {
            ALOGW("slot%d AIMS_HIDDEN_MENU (0x68) failed; deferring 0x69 until retry", slotId + 1);
            return;
        }

        {
            std::unique_lock<std::mutex> lk(stateMu_);
            if (regStop_ || slots_[slotId].radioEpoch != epoch) {
                return;
            }
            slots_[slotId].hiddenMenuSent = true;
            // Allow CP IMSSH to finish NS 0x71bc + IMSCH 0xdd init before 0x69 arrives.
            regCv_.wait_for(lk, std::chrono::milliseconds(kHiddenMenuSettleMs),
                            [this, slotId, epoch] {
                                return regStop_ || slots_[slotId].radioEpoch != epoch ||
                                       slots_[slotId].deregPending || !slots_[slotId].enabled ||
                                       !slots_[slotId].pdnInfo.active;
                            });
            if (regStop_ || slots_[slotId].radioEpoch != epoch) {
                return;
            }
        }
    }

    aidl_ims::ImsRegistrationInfo regNotification{};
    bool notifyRegistering = false;

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        SlotState& st = slots_[slotId];
        if (st.radioEpoch != epoch || !st.enabled || !st.pdnInfo.active || st.deregPending) {
            return;
        }
        if (!BuildPdnInfoWireLocked(slotId, &wire, &ipChanged)) {
            ALOGW("slot%d IMS PDN active without usable IPv4/IPv6 address; skipping 0x69",
                  slotId + 1);
            return;
        }
        if (!needHiddenMenu && !forceResend && st.pdnSentOnce && !ipChanged &&
            wire.hd_voice_flags == st.lastPdnWire.hd_voice_flags &&
            wire.offering_type == st.lastPdnWire.offering_type &&
            wire.operator_id == st.lastPdnWire.operator_id) {
            return;
        }
        st.lastPdnWire = wire;
        st.pdnSentOnce = true;
        if (st.regInfo.regState != aidl_ims::ImsRegistrationInfo::REG_STATE_REGISTERED) {
            st.regInfo.slotId = slotId;
            st.regInfo.regState = aidl_ims::ImsRegistrationInfo::REG_STATE_REGISTERING;
            st.regInfo.registrationTech = aidl_ims::ImsRegistrationInfo::REG_TECH_LTE;
            regNotification = st.regInfo;
            notifyRegistering = true;
        }
    }

    if (notifyRegistering) {
        if (auto cb = GetCallback()) {
            cb->onRegistrationChanged(regNotification);
        }
    }

    ALOGI("slot%d sending AIMS_PDN_INFO (0x69): ip_type=%u op_id=%u hd_flags=0x%02x "
          "offering=0x%02x reg_style=%u pdn_new=%u",
          slotId + 1, wire.ip_type, wire.operator_id, wire.hd_voice_flags, wire.offering_type,
          wire.reg_style, wire.pdn_new);

    const RilClientResponse pdnRsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_PDN_INFO, &wire, sizeof(wire), 5000);
    ALOGI("slot%d AIMS_PDN_INFO (0x69) rsp: transportOk=%d result=%u", slotId + 1,
          pdnRsp.transportOk ? 1 : 0, pdnRsp.result);
    if (!pdnRsp.transportOk || pdnRsp.result != SIT_RIL_E_SUCCESS) {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto& st = slots_[slotId];
        if (st.pdnSentOnce && std::memcmp(&st.lastPdnWire, &wire, sizeof(wire)) == 0) {
            st.pdnSentOnce = false;
            st.lastPdnWire = AimsPdnInfoWire{};
        }
    }
}

void M86ImsHal::ProcessSlotDereg(int slotId) {
    if (!IsValidSlot(slotId)) return;
    bool wasSent = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        wasSent = slots_[slotId].pdnSentOnce ||
                  slots_[slotId].regInfo.regState !=
                          aidl_ims::ImsRegistrationInfo::REG_STATE_DEREGISTERED;
        slots_[slotId].pdnSentOnce = false;
        slots_[slotId].lastPdnWire = AimsPdnInfoWire{};
    }
    if (!wasSent || !RilClientSocket::Instance().IsConnected()) {
        return;
    }

    AimsDeregWire wire{};
    wire.apn_type = AIMS_PDN_TYPE_IMS;
    wire.feature_mask = 0x0003u;  // VoLTE | SMSIP
    wire.dereg_reason = 0u;

    ALOGI("slot%d sending AIMS_DEREGISTRATION (0x67)", slotId + 1);
    const RilClientResponse rsp = RilClientSocket::Instance().SendRequestSync(
            static_cast<uint8_t>(slotId), RILC_REQ_AIMS_DEREGISTRATION, &wire, sizeof(wire), 5000);
    ALOGI("slot%d AIMS_DEREGISTRATION (0x67) rsp: transportOk=%d result=%u", slotId + 1,
          rsp.transportOk ? 1 : 0, rsp.result);
}

void M86ImsHal::OnRilClientConnected() {
    bool wakeWorker = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        for (int slot = 0; slot < kNumSlots; ++slot) {
            auto& st = slots_[slot];
            // Reset hiddenMenuSent on reconnect in case modem/libsitril restarted;
            // CP safely ignores duplicate 0x68 if HiddenMenuConfigured is already 1.
            ++st.radioEpoch;
            st.hiddenMenuSent = false;
            if (st.enabled && st.pdnInfo.active && !st.deregPending) {
                st.regSyncPending = true;
                st.regForceResend = true;
                wakeWorker = true;
            }
        }
    }
    if (wakeWorker) {
        regCv_.notify_all();
    }
}

void M86ImsHal::OnRilClientUnsol(uint8_t channel, uint32_t msgId, const uint8_t* payload,
                                 size_t len) {
    const int slotId = (channel < static_cast<uint8_t>(kNumSlots)) ? static_cast<int>(channel) : 0;

    switch (msgId) {
        case RILC_UNSOL_AIMS_REGISTRATION:
            HandleAimsRegistrationInd(slotId, payload, len);
            break;
        case RILC_UNSOL_AIMS_CALL_RING:
            HandleAimsCallRingInd(slotId, payload, len);
            break;
        case RILC_UNSOL_AIMS_CALL_STATUS:
            HandleAimsCallStatusInd(slotId, payload, len);
            break;
        case RILC_UNSOL_AUDIO_RINGBACK: {
            uint32_t playTone = 0;
            if (payload && len >= sizeof(uint32_t)) {
                std::memcpy(&playTone, payload, sizeof(playTone));
            }
            ALOGI("slot%d RILC_UNSOL_AUDIO_RINGBACK (2003): playTone=%u", slotId + 1, playTone);
            if (auto cb = GetCallback()) {
                cb->onRingbackTone(slotId, playTone != 0);
            }
            break;
        }
        case RILC_UNSOL_IMS_SRVCC_HO: {
            if (payload && len >= sizeof(AimsSrvccHoIndWire)) {
                AimsSrvccHoIndWire ho{};
                std::memcpy(&ho, payload, sizeof(ho));
                ALOGI("slot%d RILC_UNSOL_IMS_SRVCC_HO (3003): state=%u cause=%u", slotId + 1,
                      ho.srvcc_state, ho.cause);
                OnSrvccStateChanged(slotId, static_cast<int32_t>(ho.srvcc_state));
            }
            break;
        }
        case RILC_UNSOL_IMS_SUPPORT_SERVICE:
            HandleImsSupportServiceInd(slotId, payload, len);
            break;
        case RILC_UNSOL_AIMS_NEW_SMS:
            HandleAimsNewSmsInd(slotId, payload, len);
            break;
        case RILC_UNSOL_AIMS_CALL_MANAGE:
            HandleAimsCallManageInd(slotId, payload, len);
            break;
        default:
            ALOGV("slot%d RIL-CLIENT unsol msgId=%u (len=%zu)", slotId + 1, msgId, len);
            break;
    }
}

void M86ImsHal::HandleImsSupportServiceInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < sizeof(ImsSupportServiceIndWire)) {
        return;
    }
    ImsSupportServiceIndWire ind{};
    std::memcpy(&ind, payload, sizeof(ind));
    ALOGI("slot%d IMS_SUPPORT_SERVICE (3005): volte=%u emc=%u sock=%u rat=%u extra=%u", slotId + 1,
          ind.volte_supported, ind.emc_supported, ind.ril_socket_id, ind.rat, ind.extra);

    if (ind.volte_supported != 0) {
        bool needRetry = false;
        {
            std::lock_guard<std::mutex> lk(stateMu_);
            const auto& st = slots_[slotId];
            needRetry = st.enabled && st.pdnInfo.active && !st.deregPending &&
                        (!st.hiddenMenuSent || !st.pdnSentOnce);
        }
        if (needRetry) {
            ScheduleRegSync(slotId, false /* forceResend */);
        }
    }
}

void M86ImsHal::HandleAimsRegistrationInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < sizeof(AimsRegIndWireHdr)) {
        ALOGW("slot%d AIMS_REGISTRATION (3012) truncated (len=%zu)", slotId + 1, len);
        return;
    }

    AimsRegIndWireHdr hdr{};
    std::memcpy(&hdr, payload, sizeof(hdr));

    const size_t remaining = len - sizeof(hdr);
    const size_t uriLen = std::min<size_t>({hdr.p_associated_uri_len, remaining, 250u});
    std::string rawUris;
    if (uriLen > 0) {
        rawUris.assign(reinterpret_cast<const char*>(payload + sizeof(hdr)), uriLen);
    }

    const bool isRegistered = (hdr.state == 2u);
    int32_t capMask = 0;
    if (isRegistered) {
        if ((hdr.feature & 0x01u) != 0) capMask |= aidl_ims::ImsRegistrationInfo::CAP_VOICE;
        if ((hdr.feature & 0x08u) != 0) capMask |= aidl_ims::ImsRegistrationInfo::CAP_VIDEO;
        if ((hdr.feature & 0x02u) != 0) capMask |= aidl_ims::ImsRegistrationInfo::CAP_SMS;
        if (capMask == 0) {
            capMask = aidl_ims::ImsRegistrationInfo::CAP_VOICE;
        }
    }

    aidl_ims::ImsRegistrationInfo info{};
    info.slotId = slotId;
    info.regState = isRegistered ? aidl_ims::ImsRegistrationInfo::REG_STATE_REGISTERED
                                 : aidl_ims::ImsRegistrationInfo::REG_STATE_DEREGISTERED;
    info.registrationTech = isRegistered ? aidl_ims::ImsRegistrationInfo::REG_TECH_LTE
                                         : aidl_ims::ImsRegistrationInfo::REG_TECH_NONE;
    info.capabilityMask = capMask;
    info.sipCode = static_cast<int32_t>(hdr.error_response);
    info.errorCode = 0;
    info.errorMessage = "";
    info.associatedUris = ParseAssociatedUris(rawUris);

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].regInfo = info;
    }

    // PII-free log: omit raw associated URIs (contain subscriber MSISDN/IMSI).
    ALOGI("slot%d AIMS_REGISTRATION (3012): state=%u (%s) feature=0x%02x caps=0x%x sip=%u uris=%zu",
          slotId + 1, hdr.state, isRegistered ? "REGISTERED" : "DEREGISTERED", hdr.feature, capMask,
          hdr.error_response, info.associatedUris.size());

    if (auto cb = GetCallback()) {
        cb->onRegistrationChanged(info);
        cb->onCapabilitiesChanged(slotId, capMask);
    }
}

void M86ImsHal::HandleAimsCallRingInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < 5) {
        ALOGW("slot%d AIMS_CALL_RING (3010) truncated (len=%zu)", slotId + 1, len);
        return;
    }

    ByteReader r(payload, len);
    uint16_t wireCallType = AIMS_CALL_TYPE_VOICE;
    uint8_t callId = 0;
    uint16_t numLen = 0;
    if (!r.ReadU16Le(&wireCallType) || !r.ReadU8(&callId) || !r.ReadU16Le(&numLen)) {
        return;
    }

    const size_t safeNumLen = std::min<size_t>({numLen, r.Remaining(), 512u});
    std::string rawNumber;
    if (!r.ReadBytes(&rawNumber, safeNumLen)) {
        return;
    }

    uint16_t sdpLen = 0;
    if (r.ReadU16Le(&sdpLen)) {
        const size_t safeSdpLen = std::min<size_t>({sdpLen, r.Remaining(), 1750u});
        (void)r.Skip(safeSdpLen);
    }

    bool isFocus = false;
    uint8_t ussdLang = 0;
    uint8_t ussdLen = 0;
    if (r.ReadU8(&ussdLang) && r.ReadU8(&ussdLen)) {
        const size_t safeUssdLen = std::min<size_t>({ussdLen, r.Remaining(), 32u});
        if (r.Skip(safeUssdLen)) {
            uint8_t ussdAlert = 0;
            uint8_t ussdSrvInit = 0;
            uint8_t focusByte = 0;
            if (r.ReadU8(&ussdAlert) && r.ReadU8(&ussdSrvInit) && r.ReadU8(&focusByte)) {
                isFocus = (focusByte != 0);
            }
        }
    }

    const std::string normalizedNumber = NormalizePhoneUri(rawNumber);
    std::vector<aidl_ims::ImsCallInfo> snapshot;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto& st = slots_[slotId];
        bool hasOtherActive = false;
        aidl_ims::ImsCallInfo* existing = nullptr;
        for (auto& c : st.calls) {
            if (c.callId == static_cast<int32_t>(callId)) {
                existing = &c;
            } else if (c.state != aidl_ims::ImsCallInfo::STATE_TERMINATED &&
                       c.state != aidl_ims::ImsCallInfo::STATE_IDLE) {
                hasOtherActive = true;
            }
        }

        aidl_ims::ImsCallInfo item{};
        if (existing) {
            item = *existing;
        }
        item.callId = static_cast<int32_t>(callId);
        item.slotId = slotId;
        item.state = hasOtherActive ? aidl_ims::ImsCallInfo::STATE_WAITING
                                    : aidl_ims::ImsCallInfo::STATE_INCOMING;
        item.isIncoming = true;
        item.isMultiparty = isFocus;
        item.isEmergency = (wireCallType == AIMS_CALL_TYPE_EMC_VOICE);
        if (!normalizedNumber.empty()) {
            item.number = normalizedNumber;
            item.numberPresentation = aidl_ims::ImsCallInfo::PRESENTATION_ALLOWED;
        } else if (item.number.empty()) {
            item.numberPresentation = aidl_ims::ImsCallInfo::PRESENTATION_UNKNOWN;
        }
        item.callType = MapAimsToAidlCallType(wireCallType);
        item.audioQuality = st.wbAmrActive ? aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR_WB
                                           : aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR;

        if (existing) {
            *existing = item;
        } else {
            st.calls.push_back(item);
        }
        snapshot = st.calls;
    }

    ALOGI("slot%d AIMS_CALL_RING (3010): call_id=%u call_type=0x%04x mpty=%d", slotId + 1, callId,
          wireCallType, isFocus ? 1 : 0);

    if (auto cb = GetCallback()) {
        cb->onCallsChanged(slotId, snapshot);
    }
}

void M86ImsHal::HandleAimsCallStatusInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < 6) {
        ALOGW("slot%d AIMS_CALL_STATUS (3011) truncated (len=%zu)", slotId + 1, len);
        return;
    }

    ByteReader r(payload, len);
    uint16_t wireCallType = AIMS_CALL_TYPE_VOICE;
    uint8_t callId = 0;
    uint8_t wireState = 0;
    uint8_t isMpty = 0;
    uint8_t numUsers = 0;
    if (!r.ReadU16Le(&wireCallType) || !r.ReadU8(&callId) || !r.ReadU8(&wireState) ||
        !r.ReadU8(&isMpty) || !r.ReadU8(&numUsers)) {
        return;
    }

    if (isMpty == 1u) {
        const size_t count = std::min<size_t>(numUsers, 9u);
        for (size_t i = 0; i < count; ++i) {
            uint8_t uId = 0;
            uint8_t uStatus = 0;
            uint16_t uNumLen = 0;
            if (!r.ReadU8(&uId) || !r.ReadU8(&uStatus) || !r.ReadU16Le(&uNumLen)) {
                break;
            }
            const size_t skipLen = std::min<size_t>({uNumLen, r.Remaining(), 512u});
            if (!r.Skip(skipLen)) break;
        }
    }

    uint8_t reason = 0;
    uint8_t endCause = 0;
    uint8_t eccCategory = 0;
    uint16_t sdpLen = 0;
    uint8_t subCallType = 0;
    uint16_t connNumLen = 0;
    std::string connectedNum;

    if (r.ReadU8(&reason) && r.ReadU8(&endCause) && r.ReadU8(&eccCategory)) {
        if (r.ReadU16Le(&sdpLen)) {
            const size_t safeSdpLen = std::min<size_t>({sdpLen, r.Remaining(), 1750u});
            if (r.Skip(safeSdpLen) && r.ReadU8(&subCallType) && r.ReadU16Le(&connNumLen)) {
                const size_t safeConnLen = std::min<size_t>({connNumLen, r.Remaining(), 512u});
                std::string rawConn;
                if (r.ReadBytes(&rawConn, safeConnLen)) {
                    connectedNum = NormalizePhoneUri(rawConn);
                }
            }
        }
    }

    const int32_t aidlState = MapWireCallState(wireState);
    bool notifyDialCv = false;
    std::vector<aidl_ims::ImsCallInfo> snapshot;

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto& st = slots_[slotId];
        auto it = std::find_if(st.calls.begin(), st.calls.end(),
                               [&](const aidl_ims::ImsCallInfo& c) {
                                   return c.callId == static_cast<int32_t>(callId);
                               });

        aidl_ims::ImsCallInfo item{};
        if (it != st.calls.end()) {
            item = *it;
        } else {
            item.callId = static_cast<int32_t>(callId);
            item.slotId = slotId;
            item.isIncoming = (wireState == AIMS_CALL_STATE_INCOMING ||
                               wireState == AIMS_CALL_STATE_WAITING);
            item.numberPresentation = aidl_ims::ImsCallInfo::PRESENTATION_ALLOWED;
            if (!item.isIncoming && st.pendingDial) {
                item.number = st.pendingDialNumber;
                item.isEmergency = st.pendingDialEmergency;
            }
        }

        if (st.pendingDial && !item.isIncoming &&
            (it == st.calls.end() || wireState == AIMS_CALL_STATE_DIALING)) {
            st.pendingDialCallId = static_cast<int32_t>(callId);
            st.pendingDial = false;
            notifyDialCv = true;
        }

        item.state = aidlState;
        item.isMultiparty = (isMpty != 0);
        if (wireCallType == AIMS_CALL_TYPE_EMC_VOICE) {
            item.isEmergency = true;
        }
        item.callType = MapAimsToAidlCallType(wireCallType);
        item.audioQuality = st.wbAmrActive ? aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR_WB
                                           : aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR;
        if (!connectedNum.empty()) {
            item.number = connectedNum;
        }
        if (wireState == AIMS_CALL_STATE_RELEASED) {
            item.disconnectCause = MapQ850EndCauseToImsReason(endCause);
            item.sipCode = static_cast<int32_t>(reason);
        }

        if (it != st.calls.end()) {
            *it = item;
        } else {
            st.calls.push_back(item);
        }

        // Deliver snapshot including the STATE_TERMINATED entry, then prune released calls.
        snapshot = st.calls;
        if (wireState == AIMS_CALL_STATE_RELEASED) {
            st.calls.erase(
                    std::remove_if(st.calls.begin(), st.calls.end(),
                                   [&](const aidl_ims::ImsCallInfo& c) {
                                       return c.callId == static_cast<int32_t>(callId);
                                   }),
                    st.calls.end());
            if (st.pendingDial && st.pendingDialCallId == static_cast<int32_t>(callId)) {
                st.pendingDial = false;
                notifyDialCv = true;
            }
        }
    }

    if (notifyDialCv) {
        dialCv_.notify_all();
    }

    ALOGI("slot%d AIMS_CALL_STATUS (3011): call_id=%u wire_state=%u->%d call_type=0x%04x "
          "mpty=%u reason=%u end_cause=0x%02x",
          slotId + 1, callId, wireState, aidlState, wireCallType, isMpty, reason, endCause);

    if (auto cb = GetCallback()) {
        cb->onCallsChanged(slotId, snapshot);
    }
}

void M86ImsHal::HandleAimsNewSmsInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < 2) {
        ALOGW("slot%d AIMS_NEW_SMS (3016) truncated (len=%zu)", slotId + 1, len);
        return;
    }
    const uint8_t msgTpid = payload[0];
    const uint8_t pduLen = payload[1];
    const size_t safeLen = std::min<size_t>({pduLen, len - 2, 244u});
    std::vector<uint8_t> pdu(payload + 2, payload + 2 + safeLen);

    ALOGI("slot%d AIMS_NEW_SMS (3016): tpid=%u pdu_len=%zu", slotId + 1, msgTpid, pdu.size());
    if (auto cb = GetCallback()) {
        cb->onSmsReceived(slotId, static_cast<int32_t>(msgTpid), "3gpp", pdu);
    }
}

void M86ImsHal::HandleAimsCallManageInd(int slotId, const uint8_t* payload, size_t len) {
    if (!payload || len < 3) {
        return;
    }
    const uint8_t result = payload[0];
    const uint8_t callId = payload[1];
    uint16_t errCode = payload[2];
    if (len >= 4) {
        errCode = static_cast<uint16_t>(payload[2]) | (static_cast<uint16_t>(payload[3]) << 8);
    }
    ALOGI("slot%d AIMS_CALL_MANAGE (3023): call_id=%u result=%u err=%u", slotId + 1, callId, result,
          errCode);
}

void M86ImsHal::OnWbAmrChanged(int slotId, bool wideband) {
    if (!IsValidSlot(slotId)) return;
    const int32_t quality = wideband ? aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR_WB
                                     : aidl_ims::ImsCallInfo::AUDIO_QUALITY_AMR;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].wbAmrActive = wideband;
        for (auto& c : slots_[slotId].calls) {
            c.audioQuality = quality;
        }
    }
    if (auto cb = GetCallback()) {
        cb->onAudioCodecChanged(slotId, quality);
    }
}

void M86ImsHal::OnSrvccStateChanged(int slotId, int32_t srvccState) {
    if (!IsValidSlot(slotId)) return;
    if (srvccState == 1 /* HANDOVER_COMPLETED */) {
        std::lock_guard<std::mutex> lk(stateMu_);
        slots_[slotId].calls.clear();
        slots_[slotId].pendingDial = false;
    }
    if (auto cb = GetCallback()) {
        cb->onSrvccStateChanged(slotId, srvccState);
    }
}

void M86ImsHal::OnRadioStateChanged(int slotId, SitRilRadioState state) {
    if (!IsValidSlot(slotId) || state == SIT_RADIO_STATE_ON) {
        return;
    }
    aidl_ims::ImsRegistrationInfo dereg{};
    bool hadCalls = false;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        auto& st = slots_[slotId];
        ++st.radioEpoch;
        st.hiddenMenuSent = false;
        st.pdnSentOnce = false;
        st.lastPdnWire = AimsPdnInfoWire{};
        st.pdnInfo.active = false;
        st.regSyncPending = false;
        st.regForceResend = false;
        st.deregPending = false;
        st.pendingDial = false;
        hadCalls = !st.calls.empty();
        st.calls.clear();
        st.regInfo.slotId = slotId;
        st.regInfo.regState = aidl_ims::ImsRegistrationInfo::REG_STATE_DEREGISTERED;
        st.regInfo.registrationTech = aidl_ims::ImsRegistrationInfo::REG_TECH_NONE;
        st.regInfo.capabilityMask = 0;
        st.regInfo.associatedUris.clear();
        dereg = st.regInfo;
    }
    regCv_.notify_all();
    dialCv_.notify_all();
    if (auto cb = GetCallback()) {
        cb->onRegistrationChanged(dereg);
        cb->onCapabilitiesChanged(slotId, 0);
        if (hadCalls) {
            cb->onCallsChanged(slotId, {});
        }
    }
}

}  // namespace m86::radio
