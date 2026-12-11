/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * m86_gk_km_test — Phase 2D Stage 2 end-to-end verification suite for:
 *   1. Direct TrustZone 07061000.tlbin (tlTeeGatekeeper) cmd 1..7 verification
 *      including failure-record mcSo tamper & UID-mismatch rejection.
 *   2. Pure-AIDL android.hardware.gatekeeper-service.m86 (IGatekeeper/default):
 *      enroll -> verify -> TrustZone HAT MAC cross-check -> trusted re-enroll
 *      -> 5-attempt bad-PIN hardware throttling (30s timeout, persisted 121 B
 *      mcSo in /data/vendor/gatekeeper/uid_9986.bin) -> deleteUser cleanup.
 *   3. Hybrid android.hardware.security.keymint-service.m86 (IKeyMintDevice/default):
 *      - Password-bound AES-256-GCM key unlocked by Gatekeeper TrustZone HAT
 *        (rejects missing HAT and 1-bit tampered MAC; succeeds with valid HAT
 *        and decrypts back to exact plaintext).
 *      - Simulated Stage 3 0401.tlbin Class 3 STRONG per-operation CryptoObject
 *        HW_AUTH_FINGERPRINT HAT signed by 07061000 cmd 5 + cmd 4 (salt=0)
 *        (rejects tampered MAC; succeeds with valid TrustZone FP HAT).
 *
 * Uses synthetic UID 9986 and cleans up via deleteUser(9986) & deleteKey() so
 * real Android user lockscreen credentials are never modified.
 */

#include <aidl/android/hardware/gatekeeper/IGatekeeper.h>
#include <aidl/android/hardware/security/keymint/Algorithm.h>
#include <aidl/android/hardware/security/keymint/BeginResult.h>
#include <aidl/android/hardware/security/keymint/BlockMode.h>
#include <aidl/android/hardware/security/keymint/ErrorCode.h>
#include <aidl/android/hardware/security/keymint/HardwareAuthToken.h>
#include <aidl/android/hardware/security/keymint/HardwareAuthenticatorType.h>
#include <aidl/android/hardware/security/keymint/IKeyMintDevice.h>
#include <aidl/android/hardware/security/keymint/IKeyMintOperation.h>
#include <aidl/android/hardware/security/keymint/KeyCreationResult.h>
#include <aidl/android/hardware/security/keymint/KeyMintHardwareInfo.h>
#include <aidl/android/hardware/security/keymint/KeyParameter.h>
#include <aidl/android/hardware/security/keymint/KeyParameterValue.h>
#include <aidl/android/hardware/security/keymint/KeyPurpose.h>
#include <aidl/android/hardware/security/keymint/PaddingMode.h>
#include <aidl/android/hardware/security/keymint/Tag.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <endian.h>
#include <gatekeeper/password_handle.h>
#include <hardware/hw_auth_token.h>
#include <m86/tee/gatekeeper_ta_client.h>
#include <sys/stat.h>

#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using aidl::android::hardware::gatekeeper::GatekeeperEnrollResponse;
using aidl::android::hardware::gatekeeper::GatekeeperVerifyResponse;
using aidl::android::hardware::gatekeeper::IGatekeeper;
using aidl::android::hardware::security::keymint::Algorithm;
using aidl::android::hardware::security::keymint::BeginResult;
using aidl::android::hardware::security::keymint::BlockMode;
using aidl::android::hardware::security::keymint::ErrorCode;
using aidl::android::hardware::security::keymint::HardwareAuthenticatorType;
using aidl::android::hardware::security::keymint::HardwareAuthToken;
using aidl::android::hardware::security::keymint::IKeyMintDevice;
using aidl::android::hardware::security::keymint::KeyCreationResult;
using aidl::android::hardware::security::keymint::KeyMintHardwareInfo;
using aidl::android::hardware::security::keymint::KeyParameter;
using aidl::android::hardware::security::keymint::KeyParameterValue;
using aidl::android::hardware::security::keymint::KeyPurpose;
using aidl::android::hardware::security::keymint::PaddingMode;
using aidl::android::hardware::security::keymint::Tag;

constexpr int32_t kTestUid = 9986;
constexpr const char* kTestUidRecordPath = "/data/vendor/gatekeeper/uid_9986.bin";

bool IsAllZero(const uint8_t* data, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) acc |= data[i];
    return acc == 0;
}

std::vector<uint8_t> ToBytes(const char* s) {
    return std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(s),
                                reinterpret_cast<const uint8_t*>(s) + std::strlen(s));
}

hw_auth_token_t AidlHatToLegacy(const HardwareAuthToken& aidl_hat) {
    hw_auth_token_t hat{};
    hat.version = HW_AUTH_TOKEN_VERSION;
    hat.challenge = static_cast<uint64_t>(aidl_hat.challenge);
    hat.user_id = static_cast<uint64_t>(aidl_hat.userId);
    hat.authenticator_id = static_cast<uint64_t>(aidl_hat.authenticatorId);
    hat.authenticator_type = htobe32(static_cast<uint32_t>(aidl_hat.authenticatorType));
    hat.timestamp = htobe64(static_cast<uint64_t>(aidl_hat.timestamp.milliSeconds));
    if (aidl_hat.mac.size() == sizeof(hat.hmac)) {
        std::memcpy(hat.hmac, aidl_hat.mac.data(), sizeof(hat.hmac));
    }
    return hat;
}

KeyParameter MakeParamAlgo(Algorithm v) {
    KeyParameter p;
    p.tag = Tag::ALGORITHM;
    p.value = KeyParameterValue::make<KeyParameterValue::algorithm>(v);
    return p;
}
KeyParameter MakeParamPurpose(KeyPurpose v) {
    KeyParameter p;
    p.tag = Tag::PURPOSE;
    p.value = KeyParameterValue::make<KeyParameterValue::keyPurpose>(v);
    return p;
}
KeyParameter MakeParamBlockMode(BlockMode v) {
    KeyParameter p;
    p.tag = Tag::BLOCK_MODE;
    p.value = KeyParameterValue::make<KeyParameterValue::blockMode>(v);
    return p;
}
KeyParameter MakeParamPadding(PaddingMode v) {
    KeyParameter p;
    p.tag = Tag::PADDING;
    p.value = KeyParameterValue::make<KeyParameterValue::paddingMode>(v);
    return p;
}
KeyParameter MakeParamInt(Tag tag, int32_t v) {
    KeyParameter p;
    p.tag = tag;
    p.value = KeyParameterValue::make<KeyParameterValue::integer>(v);
    return p;
}
KeyParameter MakeParamLong(Tag tag, int64_t v) {
    KeyParameter p;
    p.tag = tag;
    p.value = KeyParameterValue::make<KeyParameterValue::longInteger>(v);
    return p;
}
KeyParameter MakeParamAuthType(HardwareAuthenticatorType v) {
    KeyParameter p;
    p.tag = Tag::USER_AUTH_TYPE;
    p.value = KeyParameterValue::make<KeyParameterValue::hardwareAuthenticatorType>(v);
    return p;
}
KeyParameter MakeParamBlob(Tag tag, const std::vector<uint8_t>& v) {
    KeyParameter p;
    p.tag = tag;
    p.value = KeyParameterValue::make<KeyParameterValue::blob>(v);
    return p;
}

std::optional<std::vector<uint8_t>> FindBlobParam(const std::vector<KeyParameter>& params,
                                                  Tag tag) {
    for (const auto& p : params) {
        if (p.tag == tag && p.value.getTag() == KeyParameterValue::blob) {
            return p.value.get<KeyParameterValue::blob>();
        }
    }
    return std::nullopt;
}

bool TestDirectTaCommands(m86::tee::GatekeeperTaClient* ta) {
    printf("=== [1/3] Direct 07061000.tlbin cmd 1..7 verification ===\n");

    uint64_t uptime_ms = 0;
    if (!ta->GetMillisecondsSinceBoot(&uptime_ms) || uptime_ms == 0) {
        fprintf(stderr, "[FAIL] cmd 1 (GetMillisecondsSinceBoot) failed\n");
        return false;
    }
    printf("[OK]   cmd 1: uptime = %" PRIu64 " ms\n", uptime_ms);

    std::array<uint8_t, m86::tee::kPasswordKeySoLen> pw_key{};
    if (!ta->GetPasswordKey(&pw_key) || IsAllZero(pw_key.data(), pw_key.size())) {
        fprintf(stderr, "[FAIL] cmd 2 (GetPasswordKey) failed\n");
        return false;
    }
    printf("[OK]   cmd 2: 1116-byte mcSo password key derived\n");

    uint8_t rnd[16] = {};
    if (!ta->GetRandom(rnd, sizeof(rnd)) || IsAllZero(rnd, sizeof(rnd))) {
        fprintf(stderr, "[FAIL] cmd 3 (GetRandom) failed\n");
        return false;
    }
    printf("[OK]   cmd 3: hardware TRNG returned 16 non-zero bytes\n");

    const std::vector<uint8_t> msg = ToBytes("m86-stage2-direct-hat-hmac-check");
    uint8_t mac[m86::tee::kHmacSha256Len] = {};
    if (!ta->ComputeAuthTokenHmac(msg.data(), static_cast<uint32_t>(msg.size()), mac) ||
        IsAllZero(mac, sizeof(mac))) {
        fprintf(stderr, "[FAIL] cmd 5 + cmd 4 (salt=0) ComputeAuthTokenHmac failed\n");
        return false;
    }
    if (!ta->VerifyAuthTokenHmac(msg.data(), static_cast<uint32_t>(msg.size()), mac)) {
        fprintf(stderr, "[FAIL] VerifyAuthTokenHmac rejected valid MAC\n");
        return false;
    }
    uint8_t bad_mac[m86::tee::kHmacSha256Len];
    std::memcpy(bad_mac, mac, sizeof(bad_mac));
    bad_mac[0] ^= 0x01;
    if (ta->VerifyAuthTokenHmac(msg.data(), static_cast<uint32_t>(msg.size()), bad_mac)) {
        fprintf(stderr, "[FAIL] VerifyAuthTokenHmac accepted tampered MAC\n");
        return false;
    }
    printf("[OK]   cmd 5 + cmd 4 (salt=0): TrustZone keymaster1 HMAC sign & verify passed\n");

    m86::tee::TeeFailureRecord rec{};
    rec.version = m86::tee::kFailureRecordVersion;
    rec.secure_user_id = 0x1122334455667788ULL;
    rec.last_checked_timestamp = uptime_ms;
    rec.failure_counter = 3;

    uint8_t wrapped[m86::tee::kFailureRecordSoLen] = {};
    if (!ta->EncodeFailureRecord(rec, wrapped) || IsAllZero(wrapped, sizeof(wrapped))) {
        fprintf(stderr, "[FAIL] cmd 6 (EncodeFailureRecord) failed\n");
        return false;
    }

    m86::tee::TeeFailureRecord decoded{};
    if (!ta->DecodeFailureRecord(rec.secure_user_id, wrapped, &decoded) ||
        decoded.version != rec.version || decoded.secure_user_id != rec.secure_user_id ||
        decoded.last_checked_timestamp != rec.last_checked_timestamp ||
        decoded.failure_counter != rec.failure_counter) {
        fprintf(stderr, "[FAIL] cmd 7 (DecodeFailureRecord) round-trip mismatch\n");
        return false;
    }

    // Wrong secure_user_id must fail inside TrustZone.
    m86::tee::TeeFailureRecord dummy{};
    if (ta->DecodeFailureRecord(rec.secure_user_id ^ 1ULL, wrapped, &dummy)) {
        fprintf(stderr, "[FAIL] cmd 7 accepted wrong secure_user_id\n");
        return false;
    }

    // Flipping 1 byte of the 121-byte mcSo blob must fail TrustZone integrity verification.
    wrapped[sizeof(wrapped) - 1] ^= 0x80;
    if (ta->DecodeFailureRecord(rec.secure_user_id, wrapped, &dummy)) {
        fprintf(stderr, "[FAIL] cmd 7 accepted tampered mcSo failure record\n");
        return false;
    }
    printf("[OK]   cmd 6 + cmd 7: 121-byte mcSo failure record round-trip & tamper rejection passed\n");
    return true;
}

bool TestGatekeeperAidl(m86::tee::GatekeeperTaClient* ta,
                        int64_t* out_password_sid,
                        HardwareAuthToken* out_valid_hat) {
    printf("=== [2/3] AIDL IGatekeeper/default end-to-end verification ===\n");

    const std::string instance = std::string(IGatekeeper::descriptor) + "/default";
    ndk::SpAIBinder binder(AServiceManager_waitForService(instance.c_str()));
    if (binder.get() == nullptr) {
        fprintf(stderr, "[FAIL] Could not connect to %s\n", instance.c_str());
        return false;
    }
    auto gk = IGatekeeper::fromBinder(binder);
    if (!gk) {
        fprintf(stderr, "[FAIL] IGatekeeper::fromBinder returned null\n");
        return false;
    }

    // Ensure clean state for synthetic test UID.
    auto cleanup_status = gk->deleteUser(kTestUid);
    if (!cleanup_status.isOk()) {
        fprintf(stderr, "[FAIL] initial deleteUser(%d) failed: %s\n", kTestUid,
                cleanup_status.getDescription().c_str());
        return false;
    }

    // 1. Fresh untrusted enroll.
    const std::vector<uint8_t> pin1 = ToBytes("m86-stage2-pin-1234");
    GatekeeperEnrollResponse enroll_rsp{};
    auto status = gk->enroll(kTestUid, {}, {}, pin1, &enroll_rsp);
    if (!status.isOk() || enroll_rsp.statusCode != IGatekeeper::STATUS_OK ||
        enroll_rsp.data.size() != sizeof(::gatekeeper::password_handle_t) ||
        enroll_rsp.secureUserId == 0) {
        fprintf(stderr, "[FAIL] enroll failed: status=%s code=%d handle_len=%zu sid=%" PRId64 "\n",
                status.getDescription().c_str(), enroll_rsp.statusCode, enroll_rsp.data.size(),
                enroll_rsp.secureUserId);
        return false;
    }
    ::gatekeeper::password_handle_t handle_copy{};
    std::memcpy(&handle_copy, enroll_rsp.data.data(), sizeof(handle_copy));
    if (!handle_copy.hardware_backed) {
        fprintf(stderr, "[FAIL] enrolled password_handle_t is not hardware_backed\n");
        return false;
    }
    printf("[OK]   IGatekeeper::enroll(uid=%d): hw_backed=true sid=0x%016" PRIx64 "\n",
           kTestUid, static_cast<uint64_t>(enroll_rsp.secureUserId));

    // 2. Verify with correct PIN and cross-check TrustZone HAT MAC.
    constexpr int64_t kChallenge = 0x0123456789abcdefLL;
    GatekeeperVerifyResponse verify_rsp{};
    status = gk->verify(kTestUid, kChallenge, enroll_rsp.data, pin1, &verify_rsp);
    if (!status.isOk() || verify_rsp.statusCode != IGatekeeper::STATUS_OK) {
        fprintf(stderr, "[FAIL] verify(correct PIN) failed: status=%s code=%d\n",
                status.getDescription().c_str(), verify_rsp.statusCode);
        return false;
    }
    const auto& hat = verify_rsp.hardwareAuthToken;
    if (hat.challenge != kChallenge || hat.userId != enroll_rsp.secureUserId ||
        hat.authenticatorType != HardwareAuthenticatorType::PASSWORD ||
        hat.mac.size() != m86::tee::kHmacSha256Len) {
        fprintf(stderr, "[FAIL] verify returned malformed HardwareAuthToken\n");
        return false;
    }

    const hw_auth_token_t legacy_hat = AidlHatToLegacy(hat);
    if (!ta->VerifyAuthTokenHmac(reinterpret_cast<const uint8_t*>(&legacy_hat),
                                 offsetof(hw_auth_token_t, hmac), legacy_hat.hmac)) {
        fprintf(stderr, "[FAIL] Gatekeeper HAT MAC did not match TrustZone keymaster1 HMAC\n");
        return false;
    }
    printf("[OK]   IGatekeeper::verify: valid TrustZone-signed PASSWORD HAT (ts=%" PRId64 " ms)\n",
           hat.timestamp.milliSeconds);

    // Save the valid Gatekeeper HAT + SID for KeyMint verification in Stage [3/3].
    *out_password_sid = enroll_rsp.secureUserId;
    *out_valid_hat = hat;

    // 3. Trusted re-enroll preserves secureUserId.
    const std::vector<uint8_t> pin2 = ToBytes("m86-stage2-pin-5678");
    GatekeeperEnrollResponse reenroll_rsp{};
    status = gk->enroll(kTestUid, enroll_rsp.data, pin1, pin2, &reenroll_rsp);
    if (!status.isOk() || reenroll_rsp.statusCode != IGatekeeper::STATUS_OK ||
        reenroll_rsp.secureUserId != enroll_rsp.secureUserId) {
        fprintf(stderr, "[FAIL] trusted re-enroll failed or changed secureUserId\n");
        return false;
    }
    printf("[OK]   IGatekeeper trusted re-enroll preserved sid=0x%016" PRIx64 "\n",
           static_cast<uint64_t>(reenroll_rsp.secureUserId));

    // 4. Bad PIN throttling: 5 consecutive failures must trigger 30,000 ms timeout.
    const std::vector<uint8_t> wrong_pin = ToBytes("wrong-pin");
    bool throttled = false;
    int32_t observed_timeout_ms = 0;
    for (int attempt = 1; attempt <= 6; ++attempt) {
        GatekeeperVerifyResponse bad_rsp{};
        status = gk->verify(kTestUid, 0, reenroll_rsp.data, wrong_pin, &bad_rsp);
        if (status.isOk() && bad_rsp.statusCode == IGatekeeper::ERROR_RETRY_TIMEOUT) {
            throttled = true;
            observed_timeout_ms = bad_rsp.timeoutMs;
            printf("[OK]   Bad PIN attempt #%d throttled: timeoutMs=%d\n", attempt,
                   observed_timeout_ms);
            break;
        }
        if (status.isOk()) {
            fprintf(stderr, "[FAIL] Bad PIN attempt #%d unexpectedly succeeded (code=%d)\n",
                    attempt, bad_rsp.statusCode);
            return false;
        }
    }
    if (!throttled || observed_timeout_ms < 30000) {
        fprintf(stderr, "[FAIL] Expected >=30000 ms retry timeout after 5 bad PINs (got %d)\n",
                observed_timeout_ms);
        return false;
    }

    struct stat st{};
    if (stat(kTestUidRecordPath, &st) != 0 ||
        st.st_size != static_cast<off_t>(m86::tee::kFailureRecordSoLen)) {
        fprintf(stderr, "[FAIL] Expected 121-byte persisted failure record at %s\n",
                kTestUidRecordPath);
        return false;
    }
    printf("[OK]   Verified 121-byte mcSo failure record persisted at %s\n", kTestUidRecordPath);

    // 5. Cleanup synthetic test user.
    status = gk->deleteUser(kTestUid);
    if (!status.isOk() || stat(kTestUidRecordPath, &st) == 0) {
        fprintf(stderr, "[FAIL] deleteUser(%d) failed to remove %s\n", kTestUid,
                kTestUidRecordPath);
        return false;
    }
    printf("[OK]   IGatekeeper::deleteUser(%d) cleaned up failure record\n", kTestUid);
    return true;
}

bool TestKeyMintHatVerification(m86::tee::GatekeeperTaClient* ta,
                                int64_t password_sid,
                                const HardwareAuthToken& gk_hat) {
    printf("=== [3/3] AIDL IKeyMintDevice/default TrustZone HAT verification ===\n");

    const std::string instance = std::string(IKeyMintDevice::descriptor) + "/default";
    ndk::SpAIBinder binder(AServiceManager_waitForService(instance.c_str()));
    if (binder.get() == nullptr) {
        fprintf(stderr, "[FAIL] Could not connect to %s\n", instance.c_str());
        return false;
    }
    auto km = IKeyMintDevice::fromBinder(binder);
    if (!km) {
        fprintf(stderr, "[FAIL] IKeyMintDevice::fromBinder returned null\n");
        return false;
    }

    KeyMintHardwareInfo info{};
    auto status = km->getHardwareInfo(&info);
    if (!status.isOk()) {
        fprintf(stderr, "[FAIL] getHardwareInfo failed: %s\n", status.getDescription().c_str());
        return false;
    }
    printf("[OK]   IKeyMintDevice: name='%s' author='%s' ver=%d secLevel=%d\n",
           info.keyMintName.c_str(), info.keyMintAuthorName.c_str(), info.versionNumber,
           static_cast<int>(info.securityLevel));

    // --- Test A: Password timeout-bound AES-256-GCM key unlocked by Gatekeeper HAT ---
    const std::vector<KeyParameter> pw_key_params = {
            MakeParamAlgo(Algorithm::AES),
            MakeParamInt(Tag::KEY_SIZE, 256),
            MakeParamPurpose(KeyPurpose::ENCRYPT),
            MakeParamPurpose(KeyPurpose::DECRYPT),
            MakeParamBlockMode(BlockMode::GCM),
            MakeParamPadding(PaddingMode::NONE),
            MakeParamInt(Tag::MIN_MAC_LENGTH, 128),
            MakeParamLong(Tag::USER_SECURE_ID, password_sid),
            MakeParamAuthType(HardwareAuthenticatorType::PASSWORD),
            MakeParamInt(Tag::AUTH_TIMEOUT, 60),
    };
    KeyCreationResult pw_key{};
    status = km->generateKey(pw_key_params, std::nullopt, &pw_key);
    if (!status.isOk() || pw_key.keyBlob.empty()) {
        fprintf(stderr, "[FAIL] generateKey(password-bound AES-256-GCM) failed: %s\n",
                status.getDescription().c_str());
        return false;
    }

    const std::vector<KeyParameter> gcm_enc_params = {
            MakeParamBlockMode(BlockMode::GCM),
            MakeParamPadding(PaddingMode::NONE),
            MakeParamInt(Tag::MAC_LENGTH, 128),
    };

    // A1: Missing HAT must be rejected with KEY_USER_NOT_AUTHENTICATED.
    BeginResult begin_res{};
    status = km->begin(KeyPurpose::ENCRYPT, pw_key.keyBlob, gcm_enc_params, std::nullopt,
                       &begin_res);
    if (status.isOk() ||
        status.getServiceSpecificError() != static_cast<int32_t>(ErrorCode::KEY_USER_NOT_AUTHENTICATED)) {
        fprintf(stderr, "[FAIL] begin without HAT should fail KEY_USER_NOT_AUTHENTICATED (got %s)\n",
                status.getDescription().c_str());
        km->deleteKey(pw_key.keyBlob);
        return false;
    }

    // A2: 1-bit tampered Gatekeeper HAT MAC must be rejected by TrustZone verifier.
    HardwareAuthToken tampered_gk_hat = gk_hat;
    tampered_gk_hat.mac[0] ^= 0x01;
    status = km->begin(KeyPurpose::ENCRYPT, pw_key.keyBlob, gcm_enc_params, tampered_gk_hat,
                       &begin_res);
    if (status.isOk() ||
        status.getServiceSpecificError() != static_cast<int32_t>(ErrorCode::KEY_USER_NOT_AUTHENTICATED)) {
        fprintf(stderr, "[FAIL] begin with tampered HAT should fail KEY_USER_NOT_AUTHENTICATED (got %s)\n",
                status.getDescription().c_str());
        km->deleteKey(pw_key.keyBlob);
        return false;
    }

    // A3: Genuine Gatekeeper TrustZone HAT must succeed and round-trip encrypt/decrypt.
    status = km->begin(KeyPurpose::ENCRYPT, pw_key.keyBlob, gcm_enc_params, gk_hat, &begin_res);
    if (!status.isOk() || !begin_res.operation) {
        fprintf(stderr, "[FAIL] begin with valid Gatekeeper HAT failed: %s\n",
                status.getDescription().c_str());
        km->deleteKey(pw_key.keyBlob);
        return false;
    }
    const auto iv = FindBlobParam(begin_res.params, Tag::NONCE);
    if (!iv.has_value() || iv->empty()) {
        fprintf(stderr, "[FAIL] begin(GCM ENCRYPT) did not return IV\n");
        begin_res.operation->abort();
        km->deleteKey(pw_key.keyBlob);
        return false;
    }
    const std::vector<uint8_t> plaintext = ToBytes("m86-stage2-gatekeeper-hat-aes-gcm");
    std::vector<uint8_t> ciphertext;
    status = begin_res.operation->finish(plaintext, std::nullopt, std::nullopt, std::nullopt,
                                         std::nullopt, &ciphertext);
    if (!status.isOk() || ciphertext.empty()) {
        fprintf(stderr, "[FAIL] finish(GCM ENCRYPT) failed: %s\n", status.getDescription().c_str());
        km->deleteKey(pw_key.keyBlob);
        return false;
    }

    std::vector<KeyParameter> gcm_dec_params = gcm_enc_params;
    gcm_dec_params.push_back(MakeParamBlob(Tag::NONCE, *iv));
    BeginResult dec_res{};
    status = km->begin(KeyPurpose::DECRYPT, pw_key.keyBlob, gcm_dec_params, gk_hat, &dec_res);
    std::vector<uint8_t> recovered;
    if (!status.isOk() || !dec_res.operation ||
        !dec_res.operation->finish(ciphertext, std::nullopt, std::nullopt, std::nullopt,
                                   std::nullopt, &recovered).isOk() ||
        recovered != plaintext) {
        fprintf(stderr, "[FAIL] GCM DECRYPT round-trip failed\n");
        km->deleteKey(pw_key.keyBlob);
        return false;
    }
    // A4: Cross-process 07061000.tlbin single-instance TA contention test:
    // hammer KeyMint HAT verification (keymint-service.m86) concurrently with
    // direct TA HMAC calls (m86_gk_km_test) to prove ephemeral sessions + 0x40f
    // retry serialize cleanly with zero failures.
    {
        constexpr int kIters = 8;
        std::atomic<bool> km_ok{true};
        std::atomic<bool> ta_ok{true};
        std::thread t_km([&]() {
            for (int i = 0; i < kIters; ++i) {
                BeginResult r{};
                auto st = km->begin(KeyPurpose::ENCRYPT, pw_key.keyBlob, gcm_enc_params, gk_hat, &r);
                if (!st.isOk() || !r.operation) {
                    fprintf(stderr, "[FAIL] concurrent KeyMint begin #%d failed: %s\n", i,
                            st.getDescription().c_str());
                    km_ok.store(false);
                    break;
                }
                r.operation->abort();
            }
        });
        std::thread t_ta([&]() {
            const std::vector<uint8_t> probe = ToBytes("m86-concurrent-ta-contention");
            uint8_t mac[m86::tee::kHmacSha256Len] = {};
            for (int i = 0; i < kIters; ++i) {
                if (!ta->ComputeAuthTokenHmac(probe.data(), static_cast<uint32_t>(probe.size()),
                                              mac)) {
                    fprintf(stderr, "[FAIL] concurrent direct TA HMAC #%d failed\n", i);
                    ta_ok.store(false);
                    break;
                }
            }
        });
        t_km.join();
        t_ta.join();
        if (!km_ok.load() || !ta_ok.load()) {
            km->deleteKey(pw_key.keyBlob);
            return false;
        }
        printf("[OK]   Cross-process 07061000.tlbin contention test (%dx parallel) passed with 0x40f retry\n",
               kIters);
    }

    km->deleteKey(pw_key.keyBlob);
    printf("[OK]   Gatekeeper PASSWORD HAT unlocked AES-256-GCM key & rejected missing/tampered HAT\n");

    // --- Test B: Simulated Stage 3 0401.tlbin Class 3 STRONG HW_AUTH_FINGERPRINT CryptoObject HAT ---
    constexpr int64_t kFakeFpAuthId = 0x5a5a112233445566LL;
    const std::vector<KeyParameter> fp_key_params = {
            MakeParamAlgo(Algorithm::AES),
            MakeParamInt(Tag::KEY_SIZE, 256),
            MakeParamPurpose(KeyPurpose::ENCRYPT),
            MakeParamPurpose(KeyPurpose::DECRYPT),
            MakeParamBlockMode(BlockMode::GCM),
            MakeParamPadding(PaddingMode::NONE),
            MakeParamInt(Tag::MIN_MAC_LENGTH, 128),
            MakeParamLong(Tag::USER_SECURE_ID, kFakeFpAuthId),
            MakeParamAuthType(HardwareAuthenticatorType::FINGERPRINT),
            // No AUTH_TIMEOUT -> per-operation CryptoObject challenge-bound HAT!
    };
    KeyCreationResult fp_key{};
    status = km->generateKey(fp_key_params, std::nullopt, &fp_key);
    if (!status.isOk() || fp_key.keyBlob.empty()) {
        fprintf(stderr, "[FAIL] generateKey(per-op FP AES-256-GCM) failed: %s\n",
                status.getDescription().c_str());
        return false;
    }

    auto mint_simulated_0401_fp_hat = [&](int64_t op_challenge,
                                          HardwareAuthToken* out_hat) -> bool {
        uint64_t tz_now_ms = 0;
        if (!ta->GetMillisecondsSinceBoot(&tz_now_ms)) return false;

        hw_auth_token_t raw{};
        raw.version = HW_AUTH_TOKEN_VERSION;
        raw.challenge = static_cast<uint64_t>(op_challenge);
        raw.user_id = static_cast<uint64_t>(password_sid);
        raw.authenticator_id = static_cast<uint64_t>(kFakeFpAuthId);
        raw.authenticator_type = htobe32(HW_AUTH_FINGERPRINT);
        raw.timestamp = htobe64(tz_now_ms);

        // Sign exact 37-byte header using TrustZone "keymaster1" key (cmd 5 + cmd 4 salt=0),
        // identical to Flyme 8 0401.tlbin fpc_tee_get_auth_result().
        if (!ta->ComputeAuthTokenHmac(reinterpret_cast<const uint8_t*>(&raw),
                                      offsetof(hw_auth_token_t, hmac), raw.hmac)) {
            return false;
        }
        out_hat->challenge = op_challenge;
        out_hat->userId = password_sid;
        out_hat->authenticatorId = kFakeFpAuthId;
        out_hat->authenticatorType = HardwareAuthenticatorType::FINGERPRINT;
        out_hat->timestamp.milliSeconds = static_cast<int64_t>(tz_now_ms);
        out_hat->mac.assign(std::begin(raw.hmac), std::end(raw.hmac));
        return true;
    };

    // B1: Tampered per-op FP HAT must fail finish() with KEY_USER_NOT_AUTHENTICATED.
    BeginResult fp_bad_begin{};
    status = km->begin(KeyPurpose::ENCRYPT, fp_key.keyBlob, gcm_enc_params, std::nullopt,
                       &fp_bad_begin);
    if (!status.isOk() || !fp_bad_begin.operation || fp_bad_begin.challenge == 0) {
        fprintf(stderr, "[FAIL] begin(per-op FP) failed: %s\n", status.getDescription().c_str());
        km->deleteKey(fp_key.keyBlob);
        return false;
    }
    HardwareAuthToken bad_fp_hat{};
    if (!mint_simulated_0401_fp_hat(fp_bad_begin.challenge, &bad_fp_hat)) {
        fprintf(stderr, "[FAIL] failed to mint simulated 0401.tlbin FP HAT\n");
        fp_bad_begin.operation->abort();
        km->deleteKey(fp_key.keyBlob);
        return false;
    }
    bad_fp_hat.mac[31] ^= 0x80;
    std::vector<uint8_t> dummy_out;
    status = fp_bad_begin.operation->finish(plaintext, std::nullopt, bad_fp_hat, std::nullopt,
                                            std::nullopt, &dummy_out);
    if (status.isOk() ||
        status.getServiceSpecificError() != static_cast<int32_t>(ErrorCode::KEY_USER_NOT_AUTHENTICATED)) {
        fprintf(stderr, "[FAIL] per-op FP finish with tampered MAC should fail KEY_USER_NOT_AUTHENTICATED (got %s)\n",
                status.getDescription().c_str());
        km->deleteKey(fp_key.keyBlob);
        return false;
    }

    // B2: Valid TrustZone-signed per-op FP HAT must unlock CryptoObject finish().
    BeginResult fp_ok_begin{};
    status = km->begin(KeyPurpose::ENCRYPT, fp_key.keyBlob, gcm_enc_params, std::nullopt,
                       &fp_ok_begin);
    if (!status.isOk() || !fp_ok_begin.operation || fp_ok_begin.challenge == 0) {
        fprintf(stderr, "[FAIL] begin(per-op FP #2) failed: %s\n",
                status.getDescription().c_str());
        km->deleteKey(fp_key.keyBlob);
        return false;
    }
    HardwareAuthToken valid_fp_hat{};
    if (!mint_simulated_0401_fp_hat(fp_ok_begin.challenge, &valid_fp_hat)) {
        fprintf(stderr, "[FAIL] failed to mint simulated 0401.tlbin FP HAT #2\n");
        fp_ok_begin.operation->abort();
        km->deleteKey(fp_key.keyBlob);
        return false;
    }
    std::vector<uint8_t> fp_ct;
    status = fp_ok_begin.operation->finish(plaintext, std::nullopt, valid_fp_hat, std::nullopt,
                                           std::nullopt, &fp_ct);
    if (!status.isOk() || fp_ct.empty()) {
        fprintf(stderr, "[FAIL] per-op FP finish with valid TrustZone HAT failed: %s\n",
                status.getDescription().c_str());
        km->deleteKey(fp_key.keyBlob);
        return false;
    }

    km->deleteKey(fp_key.keyBlob);
    printf("[OK]   Simulated 0401.tlbin Class 3 STRONG FP CryptoObject HAT verified & rejected tampered MAC\n");
    return true;
}

}  // namespace

int main() {
    ABinderProcess_startThreadPool();

    m86::tee::GatekeeperTaClient ta;
    if (!TestDirectTaCommands(&ta)) {
        return 1;
    }

    int64_t password_sid = 0;
    HardwareAuthToken valid_gk_hat{};
    if (!TestGatekeeperAidl(&ta, &password_sid, &valid_gk_hat)) {
        return 1;
    }

    if (!TestKeyMintHatVerification(&ta, password_sid, valid_gk_hat)) {
        return 1;
    }

    printf("[PASS] m86_gk_km_test: Phase 2D Stage 2 TEE Gatekeeper + Hybrid KeyMint fully verified\n");
    return 0;
}
