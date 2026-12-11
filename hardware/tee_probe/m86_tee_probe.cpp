/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * m86_tee_probe — Phase 2D Stage 1 Trustonic MobiCore (t-base 302A) &
 * Flyme 8.0.5.0A tlTeeGatekeeper (07061000...tlbin) live diagnostic tool.
 *
 * Non-destructive end-to-end verification:
 *   1. dlopen("libMcClient.so") and resolve Trustonic MobiCore Driver API.
 *   2. mcOpenDevice(0) + mcGetMobiCoreVersion(0, &ver) -> report productId
 *      and MCI / SO / MCLF / Container / McConfig / TlApi / DrApi / CMP versions.
 *   3. Open session to 07061000000000000000000000000000.tlbin (48-byte TCI).
 *   4. cmd 1 (GetMillisecondsSinceBoot): verify TrustZone monotonic clock.
 *   5. cmd 5 (GetAuthTokenKey): derive & wrap 124-byte mcSo keymaster1 HMAC key.
 *   6. cmd 4 (ComputePasswordSignature, salt=0): compute direct TrustZone
 *      HMAC-SHA256 twice on msg A (verify identical 32-byte non-zero digests)
 *      and once on msg B (verify distinct digest).
 *   7. Cleanly close session and device.
 */

#include <dlfcn.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

// Trustonic MobiCore Driver API (t-base 302A / Flyme 8.0.5.0A libMcClient.so)
using mcResult_t = uint32_t;

constexpr uint32_t MC_DEVICE_ID_DEFAULT = 0;
constexpr mcResult_t MC_DRV_OK = 0;
constexpr mcResult_t MC_DRV_INFO_NOTIFICATION = 21;
constexpr int32_t kWaitTimeoutMs = 10000;

struct mcUuid_t {
    uint8_t value[16];
};

struct mcSessionHandle_t {
    uint32_t sessionId;
    uint32_t deviceId;
};

struct mcBulkMap_t {
    uint32_t sVirtualAddr;
    uint32_t sVirtualLen;
};

struct mcVersionInfo_t {
    char productId[64];
    uint32_t versionMci;
    uint32_t versionSo;
    uint32_t versionMclf;
    uint32_t versionContainer;
    uint32_t versionMcConfig;
    uint32_t versionTlApi;
    uint32_t versionDrApi;
    uint32_t versionCmp;
};

static_assert(sizeof(mcUuid_t) == 16, "mcUuid_t must be 16 bytes");
static_assert(sizeof(mcSessionHandle_t) == 8, "mcSessionHandle_t must be 8 bytes");
static_assert(sizeof(mcBulkMap_t) == 8, "mcBulkMap_t must be 8 bytes");
static_assert(sizeof(mcVersionInfo_t) == 0x60, "mcVersionInfo_t must be 96 bytes");

using FnMcOpenDevice = mcResult_t (*)(uint32_t deviceId);
using FnMcCloseDevice = mcResult_t (*)(uint32_t deviceId);
using FnMcGetMobiCoreVersion = mcResult_t (*)(uint32_t deviceId, mcVersionInfo_t* versionInfo);
using FnMcOpenSession = mcResult_t (*)(mcSessionHandle_t* session, const mcUuid_t* uuid,
                                       uint8_t* tci, uint32_t tciLen);
using FnMcCloseSession = mcResult_t (*)(mcSessionHandle_t* session);
using FnMcNotify = mcResult_t (*)(mcSessionHandle_t* session);
using FnMcWaitNotification = mcResult_t (*)(mcSessionHandle_t* session, int32_t timeout);
using FnMcMap = mcResult_t (*)(mcSessionHandle_t* session, void* buf, uint32_t len,
                               mcBulkMap_t* mapInfo);
using FnMcUnmap = mcResult_t (*)(mcSessionHandle_t* session, void* buf,
                                 const mcBulkMap_t* mapInfo);
using FnMcGetSessionErrorCode = mcResult_t (*)(mcSessionHandle_t* session, int32_t* lastErr);

struct McApi {
    void* handle = nullptr;
    FnMcOpenDevice openDevice = nullptr;
    FnMcCloseDevice closeDevice = nullptr;
    FnMcGetMobiCoreVersion getVersion = nullptr;
    FnMcOpenSession openSession = nullptr;
    FnMcCloseSession closeSession = nullptr;
    FnMcNotify notify = nullptr;
    FnMcWaitNotification waitNotification = nullptr;
    FnMcMap map = nullptr;
    FnMcUnmap unmap = nullptr;
    FnMcGetSessionErrorCode getSessionErrorCode = nullptr;

    ~McApi() {
        if (handle != nullptr) {
            dlclose(handle);
        }
    }
};

template <typename T>
bool LoadSym(void* handle, const char* name, T* out) {
    void* sym = dlsym(handle, name);
    if (sym == nullptr) {
        fprintf(stderr, "[FAIL] dlsym(%s) failed: %s\n", name, dlerror());
        return false;
    }
    *out = reinterpret_cast<T>(sym);
    return true;
}

bool LoadMcApi(McApi* api) {
    api->handle = dlopen("libMcClient.so", RTLD_NOW);
    if (api->handle == nullptr) {
        fprintf(stderr, "[FAIL] dlopen(libMcClient.so) failed: %s\n", dlerror());
        return false;
    }
    return LoadSym(api->handle, "mcOpenDevice", &api->openDevice) &&
           LoadSym(api->handle, "mcCloseDevice", &api->closeDevice) &&
           LoadSym(api->handle, "mcGetMobiCoreVersion", &api->getVersion) &&
           LoadSym(api->handle, "mcOpenSession", &api->openSession) &&
           LoadSym(api->handle, "mcCloseSession", &api->closeSession) &&
           LoadSym(api->handle, "mcNotify", &api->notify) &&
           LoadSym(api->handle, "mcWaitNotification", &api->waitNotification) &&
           LoadSym(api->handle, "mcMap", &api->map) &&
           LoadSym(api->handle, "mcUnmap", &api->unmap) &&
           LoadSym(api->handle, "mcGetSessionErrorCode", &api->getSessionErrorCode);
}

// Flyme 8.0.5.0A 07061000000000000000000000000000.tlbin (tlTeeGatekeeper)
// Verified against disassembly of 07061000.tlbin and gatekeeper.exynos7420.so:
//   TCI size = 0x30 (48 bytes), header at +0x00, payload union at +0x10.
constexpr mcUuid_t kGatekeeperUuid = {{
    0x07, 0x06, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
}};

constexpr uint32_t kGkCmdGetUptimeMs = 1;
constexpr uint32_t kGkCmdComputeSignature = 4;
constexpr uint32_t kGkCmdGetAuthTokenKey = 5;

constexpr uint32_t kAuthTokenKeySoLen = 124;  // 0x7c bytes mcSo
constexpr uint32_t kHmacSha256Len = 32;       // 0x20 bytes

struct GkBufParam {
    uint32_t sva;
    uint32_t len;
};

struct GkComputeSigParam {
    uint32_t out_sva;
    uint32_t out_len;
    uint32_t msg_sva;
    uint32_t msg_len;
    uint32_t key_sva;
    uint32_t key_len;
    uint64_t salt;
};

struct GkTciMessage {
    uint32_t cmd_id;       // +0x00
    uint32_t ret_val;      // +0x04
    uint32_t reserved[2];  // +0x08..+0x0f (8-byte alignment for payload)
    union {
        uint64_t timestamp_ms;           // +0x10 (cmd 1 out)
        GkBufParam buf;                  // +0x10 (cmd 2/3/5)
        GkComputeSigParam compute_sig;   // +0x10..+0x2f (cmd 4)
    } u;
};

static_assert(sizeof(GkTciMessage) == 0x30, "GkTciMessage must be 48 bytes");
static_assert(offsetof(GkTciMessage, u.timestamp_ms) == 0x10, "payload must start at +0x10");
static_assert(offsetof(GkTciMessage, u.compute_sig.salt) == 0x28, "salt must be at +0x28");

bool IsAllZero(const uint8_t* buf, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) {
        acc |= buf[i];
    }
    return acc == 0;
}

void PrintHex(const char* label, const uint8_t* buf, size_t len) {
    printf("%s", label);
    for (size_t i = 0; i < len; ++i) {
        printf("%02x", buf[i]);
    }
    printf("\n");
}

bool SecureCall(const McApi& api, mcSessionHandle_t* session, GkTciMessage* tci,
                const char* op_name) {
    mcResult_t rc = api.notify(session);
    if (rc != MC_DRV_OK) {
        fprintf(stderr, "[FAIL] %s: mcNotify failed: 0x%08x\n", op_name, rc);
        return false;
    }

    rc = api.waitNotification(session, kWaitTimeoutMs);
    if (rc != MC_DRV_OK) {
        fprintf(stderr, "[FAIL] %s: mcWaitNotification failed: 0x%08x\n", op_name, rc);
        if (rc == MC_DRV_INFO_NOTIFICATION) {
            int32_t last_err = 0;
            mcResult_t err_rc = api.getSessionErrorCode(session, &last_err);
            fprintf(stderr, "       session lastErr=0x%08x (query rc=0x%08x)\n",
                    static_cast<uint32_t>(last_err), err_rc);
        }
        return false;
    }

    if (tci->ret_val != 0) {
        fprintf(stderr, "[FAIL] %s: TA returned non-zero status: 0x%08x\n",
                op_name, tci->ret_val);
        return false;
    }
    return true;
}

bool ComputeHmacSha256(const McApi& api, mcSessionHandle_t* session, GkTciMessage* tci,
                       uint8_t* key_so, uint32_t key_len,
                       const char* msg_str, uint8_t out_mac[kHmacSha256Len],
                       const char* label) {
    const uint32_t msg_len = static_cast<uint32_t>(strlen(msg_str));
    uint8_t msg_buf[128] = {};
    if (msg_len == 0 || msg_len > sizeof(msg_buf)) {
        fprintf(stderr, "[FAIL] %s: invalid message length %u\n", label, msg_len);
        return false;
    }
    memcpy(msg_buf, msg_str, msg_len);
    memset(out_mac, 0, kHmacSha256Len);

    mcBulkMap_t map_out = {};
    mcBulkMap_t map_key = {};
    mcBulkMap_t map_msg = {};
    bool mapped_out = false;
    bool mapped_key = false;
    bool mapped_msg = false;
    bool ok = false;

    do {
        mcResult_t rc = api.map(session, out_mac, kHmacSha256Len, &map_out);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] %s: mcMap(out) failed: 0x%08x\n", label, rc);
            break;
        }
        mapped_out = true;

        rc = api.map(session, key_so, key_len, &map_key);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] %s: mcMap(key) failed: 0x%08x\n", label, rc);
            break;
        }
        mapped_key = true;

        rc = api.map(session, msg_buf, msg_len, &map_msg);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] %s: mcMap(msg) failed: 0x%08x\n", label, rc);
            break;
        }
        mapped_msg = true;

        memset(tci, 0, sizeof(*tci));
        tci->cmd_id = kGkCmdComputeSignature;
        tci->u.compute_sig.out_sva = map_out.sVirtualAddr;
        tci->u.compute_sig.out_len = kHmacSha256Len;
        tci->u.compute_sig.msg_sva = map_msg.sVirtualAddr;
        tci->u.compute_sig.msg_len = msg_len;
        tci->u.compute_sig.key_sva = map_key.sVirtualAddr;
        tci->u.compute_sig.key_len = key_len;
        tci->u.compute_sig.salt = 0;  // Direct HMAC-SHA256(keymaster1_hw_key, msg)

        if (!SecureCall(api, session, tci, label)) {
            break;
        }
        ok = true;
    } while (false);

    if (mapped_msg) {
        mcResult_t urc = api.unmap(session, msg_buf, &map_msg);
        if (urc != MC_DRV_OK) {
            fprintf(stderr, "[WARN] %s: mcUnmap(msg) failed: 0x%08x\n", label, urc);
        }
    }
    if (mapped_key) {
        mcResult_t urc = api.unmap(session, key_so, &map_key);
        if (urc != MC_DRV_OK) {
            fprintf(stderr, "[WARN] %s: mcUnmap(key) failed: 0x%08x\n", label, urc);
        }
    }
    if (mapped_out) {
        mcResult_t urc = api.unmap(session, out_mac, &map_out);
        if (urc != MC_DRV_OK) {
            fprintf(stderr, "[WARN] %s: mcUnmap(out) failed: 0x%08x\n", label, urc);
        }
    }
    return ok;
}

}  // namespace

int main() {
    McApi api;
    if (!LoadMcApi(&api)) {
        return 1;
    }
    printf("[OK]   Loaded libMcClient.so\n");

    bool device_open = false;
    bool session_open = false;
    mcSessionHandle_t session = {};
    GkTciMessage tci = {};
    int exit_code = 1;

    do {
        // 1. Open default MobiCore device (0)
        mcResult_t rc = api.openDevice(MC_DEVICE_ID_DEFAULT);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] mcOpenDevice(0) failed: 0x%08x\n", rc);
            break;
        }
        device_open = true;
        printf("[OK]   mcOpenDevice(0)\n");

        // 2. Query Trustonic t-base SWd version info
        mcVersionInfo_t ver = {};
        rc = api.getVersion(MC_DEVICE_ID_DEFAULT, &ver);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] mcGetMobiCoreVersion(0) failed: 0x%08x\n", rc);
            break;
        }
        char product_id[sizeof(ver.productId) + 1] = {};
        memcpy(product_id, ver.productId, sizeof(ver.productId));
        if (product_id[0] == '\0') {
            fprintf(stderr, "[FAIL] mcGetMobiCoreVersion returned empty productId\n");
            break;
        }
        printf("[OK]   MobiCore Version:\n");
        printf("       productId        = %s\n", product_id);
        printf("       versionMci       = %u.%u (0x%08x)\n",
               ver.versionMci >> 16, ver.versionMci & 0xffffu, ver.versionMci);
        printf("       versionSo        = %u.%u (0x%08x)\n",
               ver.versionSo >> 16, ver.versionSo & 0xffffu, ver.versionSo);
        printf("       versionMclf      = %u.%u (0x%08x)\n",
               ver.versionMclf >> 16, ver.versionMclf & 0xffffu, ver.versionMclf);
        printf("       versionContainer = %u.%u (0x%08x)\n",
               ver.versionContainer >> 16, ver.versionContainer & 0xffffu, ver.versionContainer);
        printf("       versionMcConfig  = %u.%u (0x%08x)\n",
               ver.versionMcConfig >> 16, ver.versionMcConfig & 0xffffu, ver.versionMcConfig);
        printf("       versionTlApi     = %u.%u (0x%08x)\n",
               ver.versionTlApi >> 16, ver.versionTlApi & 0xffffu, ver.versionTlApi);
        printf("       versionDrApi     = %u.%u (0x%08x)\n",
               ver.versionDrApi >> 16, ver.versionDrApi & 0xffffu, ver.versionDrApi);
        printf("       versionCmp       = %u.%u (0x%08x)\n",
               ver.versionCmp >> 16, ver.versionCmp & 0xffffu, ver.versionCmp);

        // 3. Open session to tlTeeGatekeeper (07061000000000000000000000000000.tlbin)
        session.sessionId = 0;
        session.deviceId = MC_DEVICE_ID_DEFAULT;
        memset(&tci, 0, sizeof(tci));
        rc = api.openSession(&session, &kGatekeeperUuid,
                             reinterpret_cast<uint8_t*>(&tci), sizeof(tci));
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] mcOpenSession(07061000.tlbin) failed: 0x%08x\n", rc);
            break;
        }
        session_open = true;
        printf("[OK]   mcOpenSession(07061000.tlbin): sessionId=0x%08x\n", session.sessionId);

        // 4. cmd 1: GetMillisecondsSinceBoot (TrustZone secure monotonic clock)
        memset(&tci, 0, sizeof(tci));
        tci.cmd_id = kGkCmdGetUptimeMs;
        if (!SecureCall(api, &session, &tci, "cmd 1 (GetMillisecondsSinceBoot)")) {
            break;
        }
        const uint64_t ts_ms = tci.u.timestamp_ms;
        printf("[OK]   cmd 1 (GetMillisecondsSinceBoot): %" PRIu64 " ms\n", ts_ms);

        // 5. cmd 5: GetAuthTokenKey (derive & wrap 124-byte mcSo "keymaster1" HMAC key)
        uint8_t auth_key_so[kAuthTokenKeySoLen] = {};
        mcBulkMap_t map_auth_key = {};
        rc = api.map(&session, auth_key_so, sizeof(auth_key_so), &map_auth_key);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] cmd 5: mcMap(auth_key_so) failed: 0x%08x\n", rc);
            break;
        }

        memset(&tci, 0, sizeof(tci));
        tci.cmd_id = kGkCmdGetAuthTokenKey;
        tci.u.buf.sva = map_auth_key.sVirtualAddr;
        tci.u.buf.len = sizeof(auth_key_so);
        const bool cmd5_ok = SecureCall(api, &session, &tci, "cmd 5 (GetAuthTokenKey)");

        mcResult_t urc = api.unmap(&session, auth_key_so, &map_auth_key);
        if (urc != MC_DRV_OK) {
            fprintf(stderr, "[WARN] cmd 5: mcUnmap(auth_key_so) failed: 0x%08x\n", urc);
        }
        if (!cmd5_ok) {
            break;
        }
        if (IsAllZero(auth_key_so, sizeof(auth_key_so))) {
            fprintf(stderr, "[FAIL] cmd 5: auth_key_so is all zeros\n");
            break;
        }
        printf("[OK]   cmd 5 (GetAuthTokenKey): %zu-byte mcSo wrapped key\n", sizeof(auth_key_so));
        PrintHex("       mcSo[0..15] = ", auth_key_so, 16);

        // 6. cmd 4 (salt=0): Direct TrustZone HMAC-SHA256(keymaster1, msg)
        constexpr const char* kMsgA = "m86-phase2d-stage1-tee-probe-msg-A";
        constexpr const char* kMsgB = "m86-phase2d-stage1-tee-probe-msg-B";
        uint8_t mac_a1[kHmacSha256Len] = {};
        uint8_t mac_a2[kHmacSha256Len] = {};
        uint8_t mac_b[kHmacSha256Len] = {};

        if (!ComputeHmacSha256(api, &session, &tci, auth_key_so, sizeof(auth_key_so),
                               kMsgA, mac_a1, "cmd 4 #1 (msg A, salt=0)")) {
            break;
        }
        if (!ComputeHmacSha256(api, &session, &tci, auth_key_so, sizeof(auth_key_so),
                               kMsgA, mac_a2, "cmd 4 #2 (msg A, salt=0)")) {
            break;
        }
        if (!ComputeHmacSha256(api, &session, &tci, auth_key_so, sizeof(auth_key_so),
                               kMsgB, mac_b, "cmd 4 #3 (msg B, salt=0)")) {
            break;
        }

        PrintHex("       HMAC(msg A) #1 = ", mac_a1, sizeof(mac_a1));
        PrintHex("       HMAC(msg A) #2 = ", mac_a2, sizeof(mac_a2));
        PrintHex("       HMAC(msg B)    = ", mac_b, sizeof(mac_b));

        if (IsAllZero(mac_a1, sizeof(mac_a1)) || IsAllZero(mac_b, sizeof(mac_b))) {
            fprintf(stderr, "[FAIL] cmd 4: returned all-zero HMAC digest\n");
            break;
        }
        if (memcmp(mac_a1, mac_a2, sizeof(mac_a1)) != 0) {
            fprintf(stderr, "[FAIL] cmd 4: non-deterministic HMAC on identical message A\n");
            break;
        }
        if (memcmp(mac_a1, mac_b, sizeof(mac_a1)) == 0) {
            fprintf(stderr, "[FAIL] cmd 4: identical HMAC produced for distinct messages A and B\n");
            break;
        }
        printf("[OK]   cmd 4 (salt=0): deterministic 32-byte TrustZone HMAC-SHA256 verified\n");

        exit_code = 0;
    } while (false);

    if (session_open) {
        mcResult_t rc = api.closeSession(&session);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] mcCloseSession failed: 0x%08x\n", rc);
            exit_code = 1;
        } else {
            printf("[OK]   mcCloseSession\n");
        }
    }

    if (device_open) {
        mcResult_t rc = api.closeDevice(MC_DEVICE_ID_DEFAULT);
        if (rc != MC_DRV_OK) {
            fprintf(stderr, "[FAIL] mcCloseDevice(0) failed: 0x%08x\n", rc);
            exit_code = 1;
        } else {
            printf("[OK]   mcCloseDevice(0)\n");
        }
    }

    if (exit_code == 0) {
        printf("[PASS] m86_tee_probe: Trustonic t-base & tlTeeGatekeeper fully operational\n");
    }
    return exit_code;
}
