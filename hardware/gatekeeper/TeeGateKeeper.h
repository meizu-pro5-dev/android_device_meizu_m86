/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Hardware-backed GateKeeper implementation backed by Flyme 8.0.5.0A
 * Trustonic MobiCore tlTeeGatekeeper (07061000000000000000000000000000.tlbin).
 */

#pragma once

#include <gatekeeper/gatekeeper.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace m86::gatekeeper {

class TeeGateKeeper : public ::gatekeeper::GateKeeper {
  public:
    static constexpr const char* kDefaultStorageDir = "/data/vendor/gatekeeper";

    explicit TeeGateKeeper(std::shared_ptr<m86::tee::GatekeeperTaClient> ta_client,
                           std::string storage_dir = kDefaultStorageDir);
    ~TeeGateKeeper() override = default;

    // Tracks whether any void-returning GateKeeper callback encountered a TEE
    // communication error during the current Enroll/Verify call.
    void ResetTeeError() { last_tee_error_ = false; }
    bool HadTeeError() const { return last_tee_error_; }

  protected:
    bool GetAuthTokenKey(const uint8_t** auth_token_key, uint32_t* length) const override;
    void GetPasswordKey(const uint8_t** password_key, uint32_t* length) override;
    void ComputePasswordSignature(uint8_t* signature, uint32_t signature_length,
                                  const uint8_t* key, uint32_t key_length,
                                  const uint8_t* password, uint32_t password_length,
                                  ::gatekeeper::salt_t salt) const override;
    void GetRandom(void* random, uint32_t requested_size) const override;
    void ComputeSignature(uint8_t* signature, uint32_t signature_length,
                          const uint8_t* key, uint32_t key_length,
                          const uint8_t* message, uint32_t length) const override;
    uint64_t GetMillisecondsSinceBoot() const override;

    ::gatekeeper::gatekeeper_error_t RemoveUser(uint32_t uid) override;
    ::gatekeeper::gatekeeper_error_t RemoveAllUsers() override;

    bool GetFailureRecord(uint32_t uid, ::gatekeeper::secure_id_t user_id,
                          ::gatekeeper::failure_record_t* record, bool secure) override;
    bool ClearFailureRecord(uint32_t uid, ::gatekeeper::secure_id_t user_id, bool secure) override;
    bool WriteFailureRecord(uint32_t uid, ::gatekeeper::failure_record_t* record,
                            bool secure) override;
    bool IsHardwareBacked() const override { return true; }

  private:
    std::string RecordPath(uint32_t uid) const;
    bool PersistFailureRecord(uint32_t uid, const m86::tee::TeeFailureRecord& tee_rec);
    bool AtomicWriteRecord(const std::string& final_path, const uint8_t* data, size_t len) const;
    void SyncStorageDir() const;

    std::shared_ptr<m86::tee::GatekeeperTaClient> ta_;
    std::string storage_dir_;

    mutable bool last_tee_error_ = false;
    std::array<uint8_t, m86::tee::kPasswordKeySoLen> password_key_buf_{};
    mutable std::array<uint8_t, m86::tee::kAuthTokenKeySoLen> auth_token_key_buf_{};
};

}  // namespace m86::gatekeeper
