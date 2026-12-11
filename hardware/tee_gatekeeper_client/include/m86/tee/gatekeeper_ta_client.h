/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Thread-safe Trustonic MobiCore (t-base 302A) client for Flyme 8.0.5.0A
 * tlTeeGatekeeper (07061000000000000000000000000000.tlbin).
 *
 * Shared by:
 *   - android.hardware.gatekeeper-service.m86 (IGatekeeper V1)
 *   - android.hardware.security.keymint-service.m86 (Hybrid HAT HMAC verifier)
 *   - m86_tee_probe (Stage 1/2 diagnostics & self-test)
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace m86::tee {

inline constexpr uint32_t kPasswordKeySoLen = 1116;    // 0x45c bytes mcSo
inline constexpr uint32_t kAuthTokenKeySoLen = 124;    // 0x7c bytes mcSo
inline constexpr uint32_t kFailureRecordSoLen = 121;   // 0x79 bytes mcSo
inline constexpr uint32_t kHmacSha256Len = 32;         // 0x20 bytes
inline constexpr uint8_t kFailureRecordVersion = 1;

struct TeeFailureRecord {
    uint8_t version = kFailureRecordVersion;
    uint64_t secure_user_id = 0;
    uint64_t last_checked_timestamp = 0;
    uint32_t failure_counter = 0;
};

struct MobiCoreVersionInfo {
    std::string product_id;
    uint32_t version_mci = 0;
    uint32_t version_so = 0;
    uint32_t version_mclf = 0;
    uint32_t version_container = 0;
    uint32_t version_mc_config = 0;
    uint32_t version_tl_api = 0;
    uint32_t version_dr_api = 0;
    uint32_t version_cmp = 0;
};

class GatekeeperTaClient {
  public:
    GatekeeperTaClient();
    ~GatekeeperTaClient();

    GatekeeperTaClient(const GatekeeperTaClient&) = delete;
    GatekeeperTaClient& operator=(const GatekeeperTaClient&) = delete;
    GatekeeperTaClient(GatekeeperTaClient&&) = delete;
    GatekeeperTaClient& operator=(GatekeeperTaClient&&) = delete;

    // Optional explicit lifecycle helpers; all RPC methods lazily connect to
    // MobiCore on demand, open an ephemeral 07061000.tlbin session per call
    // (because tlTeeGatekeeper is a single-instance TA shared by Gatekeeper and
    // KeyMint), and automatically reconnect once if mcDriverDaemon restarts.
    bool EnsureOpen();
    void Close();

    // Queries t-base SWd version info via mcGetMobiCoreVersion(0).
    bool GetMobiCoreVersion(MobiCoreVersionInfo* out_info);

    // cmd 1: TrustZone monotonic secure uptime in milliseconds.
    bool GetMillisecondsSinceBoot(uint64_t* out_ms);

    // cmd 2: Derives and wraps the 1116-byte mcSo password key (cached).
    bool GetPasswordKey(std::array<uint8_t, kPasswordKeySoLen>* out_key);

    // cmd 3: Hardware TRNG bytes from tlApiRandomGenerateData.
    bool GetRandom(void* out_buf, uint32_t len);

    // cmd 4: Unwraps key_so (1116 B password key or 124 B auth token key) in TZ.
    //   - salt != 0: HMAC-SHA256(key, SHA256(msg || salt))
    //   - salt == 0: direct HMAC-SHA256(key, msg[0..msg_len])
    bool ComputePasswordSignature(uint8_t out_sig[kHmacSha256Len],
                                  const uint8_t* key_so, uint32_t key_len,
                                  const uint8_t* msg, uint32_t msg_len,
                                  uint64_t salt);

    // cmd 5: Derives and wraps the 124-byte mcSo "keymaster1" HAT HMAC key (cached).
    bool GetAuthTokenKey(std::array<uint8_t, kAuthTokenKeySoLen>* out_key);

    // Convenience: cmd 5 (cached) + cmd 4 (salt = 0) direct TrustZone HMAC-SHA256.
    bool ComputeAuthTokenHmac(const uint8_t* msg, uint32_t msg_len,
                              uint8_t out_mac[kHmacSha256Len]);

    // Convenience: ComputeAuthTokenHmac + constant-time 32-byte compare.
    bool VerifyAuthTokenHmac(const uint8_t* msg, uint32_t msg_len,
                             const uint8_t expected_mac[kHmacSha256Len]);

    // cmd 6: Wraps TeeFailureRecord into a tamper-proof 121-byte mcSo blob.
    bool EncodeFailureRecord(const TeeFailureRecord& record,
                             uint8_t out_so[kFailureRecordSoLen]);

    // cmd 7: Authenticates & unwraps a 121-byte mcSo failure record and checks
    // secure_user_id + version == 1 inside TrustZone.
    bool DecodeFailureRecord(uint64_t expected_secure_user_id,
                             const uint8_t in_so[kFailureRecordSoLen],
                             TeeFailureRecord* out_record);

    static bool ConstantTimeEquals(const uint8_t* a, const uint8_t* b, size_t len);

  private:
    struct McApi;
    struct SessionState;

    bool LoadApiLocked();
    bool OpenDeviceLocked();
    void CloseDeviceLocked();
    bool OpenTaSessionLocked(bool* out_transport_error);
    void CloseTaSessionLocked();
    bool SecureCallLocked(const char* op_name, bool* out_transport_error, uint32_t* out_ta_rc);

    // Executes an operation inside an ephemeral 07061000.tlbin TA session with
    // retry/backoff on single-instance contention (0x40f) and one transparent
    // device reconnect+retry on MobiCore transport failure (e.g. daemon restart).
    template <typename Fn>
    bool RunWithRetryLocked(const char* op_name, Fn&& fn);

    template <typename Fn>
    bool RunWithRetry(const char* op_name, Fn&& fn);

    bool GetMillisecondsSinceBootLocked(uint64_t* out_ms, bool* out_transport_error);
    bool GetKeyLocked(uint32_t cmd_id, uint8_t* out_buf, uint32_t out_len,
                      const char* op_name, bool* out_transport_error);
    bool GetRandomLocked(void* out_buf, uint32_t len, bool* out_transport_error);
    bool ComputePasswordSignatureLocked(uint8_t out_sig[kHmacSha256Len],
                                        const uint8_t* key_so, uint32_t key_len,
                                        const uint8_t* msg, uint32_t msg_len,
                                        uint64_t salt, bool* out_transport_error);
    bool EncodeFailureRecordLocked(const TeeFailureRecord& record,
                                   uint8_t out_so[kFailureRecordSoLen],
                                   bool* out_transport_error);
    bool DecodeFailureRecordLocked(uint64_t expected_secure_user_id,
                                   const uint8_t in_so[kFailureRecordSoLen],
                                   TeeFailureRecord* out_record,
                                   bool* out_transport_error);

    std::mutex mutex_;
    McApi* api_ = nullptr;
    SessionState* state_ = nullptr;

    bool password_key_cached_ = false;
    std::array<uint8_t, kPasswordKeySoLen> password_key_so_{};

    bool auth_token_key_cached_ = false;
    std::array<uint8_t, kAuthTokenKeySoLen> auth_token_key_so_{};
};

}  // namespace m86::tee
