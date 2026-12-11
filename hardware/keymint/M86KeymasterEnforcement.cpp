/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.security.keymint-service.m86"

#include "M86KeymasterEnforcement.h"

#include <endian.h>
#include <hardware/hw_auth_token.h>
#include <log/log.h>

#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace m86::keymint {

namespace {

static_assert(sizeof(hw_auth_token_t) == 69, "hw_auth_token_t must be 69 bytes");
static_assert(offsetof(hw_auth_token_t, hmac) == 37, "hw_auth_token_t header must be 37 bytes");
static_assert(sizeof(hw_auth_token_t::hmac) == ::m86::tee::kHmacSha256Len,
              "hw_auth_token_t hmac must be 32 bytes");

// Tolerance for slight skew if get_current_time_ms() temporarily fell back to
// CLOCK_BOOTTIME during early boot (~50 ms observed delta vs 07061000 cmd 1).
constexpr uint64_t kMaxFutureSkewMs = 5000ULL;

}  // namespace

M86KeymasterEnforcement::M86KeymasterEnforcement(
        std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_client,
        uint32_t max_access_time_map_size, uint32_t max_access_count_map_size)
    : ::keymaster::SoftKeymasterEnforcement(max_access_time_map_size, max_access_count_map_size),
      ta_(std::move(ta_client)) {}

bool M86KeymasterEnforcement::ValidateTokenSignature(const hw_auth_token_t& token) const {
    if (token.version != HW_AUTH_TOKEN_VERSION) {
        ALOGE("ValidateTokenSignature: unsupported HAT version %u", token.version);
        return false;
    }
    if (!ta_) {
        ALOGE("ValidateTokenSignature: TA client not initialized");
        return false;
    }

    const auto* header_bytes = reinterpret_cast<const uint8_t*>(&token);
    const bool valid =
            ta_->VerifyAuthTokenHmac(header_bytes, offsetof(hw_auth_token_t, hmac), token.hmac);
    if (!valid) {
        ALOGW("ValidateTokenSignature: TrustZone HMAC-SHA256 verification failed "
              "(auth_type=0x%x, ts=%" PRIu64 ")",
              be32toh(token.authenticator_type), be64toh(token.timestamp));
    }
    return valid;
}

uint64_t M86KeymasterEnforcement::get_current_time_ms() const {
    if (ta_) {
        uint64_t tz_ms = 0;
        if (ta_->GetMillisecondsSinceBoot(&tz_ms)) {
            return tz_ms;
        }
    }
    // During early_hal (before post-fs-data starts mcDriverDaemon), fall back
    // to Linux CLOCK_BOOTTIME which tracks 07061000 cmd 1 within ~50 ms.
    return ::keymaster::SoftKeymasterEnforcement::get_current_time_ms();
}

bool M86KeymasterEnforcement::auth_token_timed_out(const hw_auth_token_t& token,
                                                   uint32_t timeout) const {
    const uint64_t token_ms = be64toh(token.timestamp);
    const uint64_t now_ms = get_current_time_ms();
    if (now_ms < token_ms) {
        return (token_ms - now_ms) > kMaxFutureSkewMs;
    }
    const uint64_t timeout_ms = static_cast<uint64_t>(timeout) * 1000ULL;
    return (now_ms - token_ms) > timeout_ms;
}

}  // namespace m86::keymint
