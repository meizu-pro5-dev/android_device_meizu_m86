/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <keymaster/contexts/pure_soft_keymaster_context.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <memory>
#include <utility>

#include "M86KeymasterEnforcement.h"

namespace m86::keymint {

// Hybrid KeymasterContext: retains full AOSP KeyMint V4 cryptography (AES-GCM,
// HMAC, RSA/EC/Ed25519, RKP, FBE v2) while routing HardwareAuthToken HMAC
// verification and secure uptime enforcement through TrustZone 07061000.tlbin.
class M86KeymasterContext : public ::keymaster::PureSoftKeymasterContext {
  public:
    M86KeymasterContext(std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_client,
                        ::keymaster::KmVersion version,
                        keymaster_security_level_t security_level = KM_SECURITY_LEVEL_SOFTWARE)
        : ::keymaster::PureSoftKeymasterContext(version, security_level),
          m86_enforcement_(std::move(ta_client), /*max_access_time_map_size=*/64,
                           /*max_access_count_map_size=*/64) {}

    ~M86KeymasterContext() override = default;

    ::keymaster::KeymasterEnforcement* enforcement_policy() override {
        return &m86_enforcement_;
    }

  private:
    M86KeymasterEnforcement m86_enforcement_;
};

}  // namespace m86::keymint
