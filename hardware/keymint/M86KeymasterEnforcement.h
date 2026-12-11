/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Hybrid KeymasterEnforcement policy that delegates HardwareAuthToken
 * HMAC-SHA256 verification and monotonic uptime queries into TrustZone via
 * Flyme 8.0.5.0A tlTeeGatekeeper (07061000.tlbin cmd 5 + cmd 4 salt=0 + cmd 1).
 *
 * Because both tlTeeGatekeeper (07061000.tlbin) and FPC1150B (0401.tlbin)
 * sign HardwareAuthTokens with the TrustZone hardware-derived "keymaster1"
 * HMAC key, this unites Gatekeeper (PIN/password) and Class 3 STRONG
 * Fingerprint HAT verification under one hardware-protected TrustZone secret.
 */

#pragma once

#include <keymaster/km_openssl/soft_keymaster_enforcement.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <cstdint>
#include <memory>

namespace m86::keymint {

class M86KeymasterEnforcement : public ::keymaster::SoftKeymasterEnforcement {
  public:
    M86KeymasterEnforcement(std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_client,
                            uint32_t max_access_time_map_size,
                            uint32_t max_access_count_map_size);
    ~M86KeymasterEnforcement() override = default;

    // Verifies hw_auth_token_t HMAC-SHA256 over the 37-byte header using
    // 07061000.tlbin cmd 5 (keymaster1 mcSo) + cmd 4 (salt=0) with
    // constant-time 32-byte digest comparison.
    bool ValidateTokenSignature(const hw_auth_token_t& token) const override;

    // Queries TrustZone secure uptime via 07061000.tlbin cmd 1, falling back
    // to CLOCK_BOOTTIME during early_hal before post-fs-data starts mobicore.
    uint64_t get_current_time_ms() const override;

    // Enforces KM_TAG_AUTH_TIMEOUT against TrustZone monotonic uptime.
    bool auth_token_timed_out(const hw_auth_token_t& token, uint32_t timeout) const override;

  private:
    std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_;
};

}  // namespace m86::keymint
