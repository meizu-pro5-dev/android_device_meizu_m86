/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86.tee.gk_client"

#include <m86/tee/gatekeeper_ta_client.h>

#include <dlfcn.h>
#include <log/log.h>

#include <chrono>
#include <cstddef>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

namespace m86::tee {

namespace {

using mcResult_t = uint32_t;

constexpr uint32_t MC_DEVICE_ID_DEFAULT = 0;
constexpr mcResult_t MC_DRV_OK = 0;
constexpr mcResult_t MC_DRV_ERR_OUT_OF_RESOURCES = 4;
constexpr mcResult_t MC_DRV_ERR_INVALID_OPERATION = 9;
constexpr mcResult_t MC_DRV_ERR_DAEMON_UNREACHABLE = 15;  // 0x0f
constexpr mcResult_t MC_DRV_INFO_NOTIFICATION = 21;
// MobiCore 302A McDaemon logs ret = 0x40f (MCP OPEN code 4: single-instance TA
// already open in another client process), and libMcClient.so masks the high
// byte down to 0x0000000f (MC_DRV_ERR_DAEMON_UNREACHABLE) when returning to
// callers.
constexpr mcResult_t MC_DRV_ERR_TA_AT_LIMIT = 0x0000040f;
constexpr int kMaxTaBusyRetries = 30;
constexpr int kTaBusyRetryDelayMs = 10;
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

// Flyme 8.0.5.0A tlTeeGatekeeper (07061000000000000000000000000000.tlbin)
// Command IDs and exact 48-byte TCI layout verified against disassembly of both
// 07061000.tlbin and gatekeeper.exynos7420.so (TeeSession).
constexpr mcUuid_t kGatekeeperUuid = {{
    0x07, 0x06, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
}};

constexpr uint32_t kCmdGetUptimeMs = 1;
constexpr uint32_t kCmdGetPasswordKey = 2;
constexpr uint32_t kCmdGetRandom = 3;
constexpr uint32_t kCmdComputeSignature = 4;
constexpr uint32_t kCmdGetAuthTokenKey = 5;
constexpr uint32_t kCmdEncodeFailureRecord = 6;
constexpr uint32_t kCmdDecodeFailureRecord = 7;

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

struct __attribute__((packed)) GkFailureRecordParam {
    uint8_t version;                  // +0x10 (1 byte, = 1)
    uint64_t secure_user_id;          // +0x11 (8 bytes, unaligned)
    uint64_t last_checked_timestamp;  // +0x19 (8 bytes, unaligned)
    uint32_t failure_counter;         // +0x21 (4 bytes, unaligned)
    uint32_t buf_sva;                 // +0x25 (4 bytes, unaligned)
    uint32_t buf_len;                 // +0x29 (4 bytes, unaligned, = 121)
};

struct GkTciMessage {
    uint32_t cmd_id;       // +0x00
    uint32_t ret_val;      // +0x04
    uint32_t reserved[2];  // +0x08..+0x0f
    union {
        uint64_t timestamp_ms;             // +0x10 (cmd 1)
        GkBufParam buf;                    // +0x10 (cmd 2/3/5)
        GkComputeSigParam compute_sig;     // +0x10..+0x2f (cmd 4)
        GkFailureRecordParam failure_rec;  // +0x10..+0x2c (cmd 6/7)
    } u;
};

static_assert(sizeof(GkFailureRecordParam) == 29, "GkFailureRecordParam must be 29 bytes");
static_assert(sizeof(GkTciMessage) == 0x30, "GkTciMessage must be 48 bytes");
static_assert(offsetof(GkTciMessage, u.timestamp_ms) == 0x10, "timestamp_ms offset must be +0x10");
static_assert(offsetof(GkTciMessage, u.buf.sva) == 0x10, "buf.sva offset must be +0x10");
static_assert(offsetof(GkTciMessage, u.buf.len) == 0x14, "buf.len offset must be +0x14");
static_assert(offsetof(GkTciMessage, u.compute_sig.out_sva) == 0x10, "out_sva must be +0x10");
static_assert(offsetof(GkTciMessage, u.compute_sig.msg_sva) == 0x18, "msg_sva must be +0x18");
static_assert(offsetof(GkTciMessage, u.compute_sig.key_sva) == 0x20, "key_sva must be +0x20");
static_assert(offsetof(GkTciMessage, u.compute_sig.salt) == 0x28, "salt must be +0x28");
static_assert(offsetof(GkTciMessage, u.failure_rec.version) == 0x10, "version must be +0x10");
static_assert(offsetof(GkTciMessage, u.failure_rec.secure_user_id) == 0x11,
              "secure_user_id must be +0x11");
static_assert(offsetof(GkTciMessage, u.failure_rec.last_checked_timestamp) == 0x19,
              "last_checked_timestamp must be +0x19");
static_assert(offsetof(GkTciMessage, u.failure_rec.failure_counter) == 0x21,
              "failure_counter must be +0x21");
static_assert(offsetof(GkTciMessage, u.failure_rec.buf_sva) == 0x25, "buf_sva must be +0x25");
static_assert(offsetof(GkTciMessage, u.failure_rec.buf_len) == 0x29, "buf_len must be +0x29");

template <typename T>
bool LoadSym(void* handle, const char* name, T* out) {
    void* sym = dlsym(handle, name);
    if (sym == nullptr) {
        ALOGE("dlsym(%s) failed: %s", name, dlerror());
        return false;
    }
    *out = reinterpret_cast<T>(sym);
    return true;
}

void SecureZero(void* ptr, size_t len) {
    if (ptr == nullptr || len == 0) return;
    volatile uint8_t* p = static_cast<volatile uint8_t*>(ptr);
    for (size_t i = 0; i < len; ++i) {
        p[i] = 0;
    }
}

class ScopedBulkMap {
  public:
    ScopedBulkMap(FnMcMap map_fn, FnMcUnmap unmap_fn, mcSessionHandle_t* session)
        : map_fn_(map_fn), unmap_fn_(unmap_fn), session_(session) {}

    ~ScopedBulkMap() { Unmap(); }

    ScopedBulkMap(const ScopedBulkMap&) = delete;
    ScopedBulkMap& operator=(const ScopedBulkMap&) = delete;

    mcResult_t Map(void* buf, uint32_t len) {
        Unmap();
        buf_ = buf;
        map_info_ = {};
        const mcResult_t rc = map_fn_(session_, buf_, len, &map_info_);
        if (rc == MC_DRV_OK) {
            mapped_ = true;
        }
        return rc;
    }

    void Unmap() {
        if (mapped_) {
            const mcResult_t rc = unmap_fn_(session_, buf_, &map_info_);
            if (rc != MC_DRV_OK) {
                ALOGW("mcUnmap failed: 0x%08x", rc);
            }
            mapped_ = false;
            buf_ = nullptr;
            map_info_ = {};
        }
    }

    uint32_t sva() const { return map_info_.sVirtualAddr; }

  private:
    FnMcMap map_fn_;
    FnMcUnmap unmap_fn_;
    mcSessionHandle_t* session_;
    void* buf_ = nullptr;
    mcBulkMap_t map_info_{};
    bool mapped_ = false;
};

}  // namespace

struct GatekeeperTaClient::McApi {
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

struct GatekeeperTaClient::SessionState {
    bool device_open = false;
    bool session_open = false;
    mcSessionHandle_t session{};
    // TCI address must remain pinned for the entire lifetime of the open session.
    alignas(8) GkTciMessage tci{};
};

GatekeeperTaClient::GatekeeperTaClient()
    : api_(new McApi()), state_(new SessionState()) {}

GatekeeperTaClient::~GatekeeperTaClient() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        CloseDeviceLocked();
    }
    delete state_;
    delete api_;
}

bool GatekeeperTaClient::ConstantTimeEquals(const uint8_t* a, const uint8_t* b, size_t len) {
    if (a == nullptr || b == nullptr) return false;
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool GatekeeperTaClient::LoadApiLocked() {
    if (api_->handle != nullptr) {
        return true;
    }
    api_->handle = dlopen("libMcClient.so", RTLD_NOW);
    if (api_->handle == nullptr) {
        ALOGE("dlopen(libMcClient.so) failed: %s", dlerror());
        return false;
    }
    const bool ok = LoadSym(api_->handle, "mcOpenDevice", &api_->openDevice) &&
                    LoadSym(api_->handle, "mcCloseDevice", &api_->closeDevice) &&
                    LoadSym(api_->handle, "mcGetMobiCoreVersion", &api_->getVersion) &&
                    LoadSym(api_->handle, "mcOpenSession", &api_->openSession) &&
                    LoadSym(api_->handle, "mcCloseSession", &api_->closeSession) &&
                    LoadSym(api_->handle, "mcNotify", &api_->notify) &&
                    LoadSym(api_->handle, "mcWaitNotification", &api_->waitNotification) &&
                    LoadSym(api_->handle, "mcMap", &api_->map) &&
                    LoadSym(api_->handle, "mcUnmap", &api_->unmap) &&
                    LoadSym(api_->handle, "mcGetSessionErrorCode", &api_->getSessionErrorCode);
    if (!ok) {
        dlclose(api_->handle);
        api_->handle = nullptr;
        return false;
    }
    return true;
}

bool GatekeeperTaClient::OpenDeviceLocked() {
    if (state_->device_open) {
        return true;
    }
    if (!LoadApiLocked()) {
        return false;
    }

    const mcResult_t rc = api_->openDevice(MC_DEVICE_ID_DEFAULT);
    if (rc != MC_DRV_OK && rc != MC_DRV_ERR_INVALID_OPERATION) {
        ALOGE("mcOpenDevice(0) failed: 0x%08x", rc);
        return false;
    }
    state_->device_open = true;
    ALOGI("Connected to Trustonic MobiCore device 0");
    return true;
}

bool GatekeeperTaClient::OpenTaSessionLocked(bool* out_transport_error) {
    *out_transport_error = false;
    if (state_->session_open) {
        return true;
    }

    for (int retry = 0; retry <= kMaxTaBusyRetries; ++retry) {
        state_->session = {};
        state_->session.deviceId = MC_DEVICE_ID_DEFAULT;
        std::memset(&state_->tci, 0, sizeof(state_->tci));

        const mcResult_t rc = api_->openSession(
                &state_->session, &kGatekeeperUuid,
                reinterpret_cast<uint8_t*>(&state_->tci), sizeof(state_->tci));
        if (rc == MC_DRV_OK) {
            state_->session_open = true;
            if (retry > 0) {
                ALOGV("Opened tlTeeGatekeeper session 0x%08x after %d busy retries",
                      state_->session.sessionId, retry);
            }
            return true;
        }

        if (rc == MC_DRV_ERR_TA_AT_LIMIT || rc == MC_DRV_ERR_DAEMON_UNREACHABLE ||
            rc == MC_DRV_ERR_OUT_OF_RESOURCES) {
            if (retry < kMaxTaBusyRetries) {
                std::this_thread::sleep_for(std::chrono::milliseconds(kTaBusyRetryDelayMs));
                continue;
            }
            ALOGE("mcOpenSession(07061000.tlbin) still failing after %d retries: 0x%08x",
                  kMaxTaBusyRetries, rc);
            // 0x0f is shared between single-instance TA contention (0x40f) and a
            // stale socket after mcDriverDaemon restart; allow one device reconnect.
            *out_transport_error = (rc == MC_DRV_ERR_DAEMON_UNREACHABLE);
            return false;
        }

        ALOGE("mcOpenSession(07061000.tlbin) failed: 0x%08x", rc);
        *out_transport_error = true;
        return false;
    }
    return false;
}

void GatekeeperTaClient::CloseTaSessionLocked() {
    if (state_->session_open && api_->closeSession != nullptr) {
        const mcResult_t rc = api_->closeSession(&state_->session);
        if (rc != MC_DRV_OK) {
            ALOGW("mcCloseSession(0x%08x) failed: 0x%08x", state_->session.sessionId, rc);
        }
        state_->session_open = false;
        state_->session = {};
        SecureZero(&state_->tci, sizeof(state_->tci));
    }
}

void GatekeeperTaClient::CloseDeviceLocked() {
    CloseTaSessionLocked();
    if (state_->device_open && api_->closeDevice != nullptr) {
        const mcResult_t rc = api_->closeDevice(MC_DEVICE_ID_DEFAULT);
        if (rc != MC_DRV_OK) {
            ALOGW("mcCloseDevice(0) failed: 0x%08x", rc);
        }
        state_->device_open = false;
    }
    password_key_cached_ = false;
    auth_token_key_cached_ = false;
    SecureZero(password_key_so_.data(), password_key_so_.size());
    SecureZero(auth_token_key_so_.data(), auth_token_key_so_.size());
}

bool GatekeeperTaClient::SecureCallLocked(const char* op_name, bool* out_transport_error,
                                          uint32_t* out_ta_rc) {
    *out_transport_error = false;
    if (out_ta_rc != nullptr) *out_ta_rc = 0;

    mcResult_t rc = api_->notify(&state_->session);
    if (rc != MC_DRV_OK) {
        ALOGE("%s: mcNotify failed: 0x%08x", op_name, rc);
        *out_transport_error = true;
        return false;
    }

    rc = api_->waitNotification(&state_->session, kWaitTimeoutMs);
    if (rc != MC_DRV_OK) {
        ALOGE("%s: mcWaitNotification failed: 0x%08x", op_name, rc);
        if (rc == MC_DRV_INFO_NOTIFICATION) {
            int32_t last_err = 0;
            const mcResult_t err_rc = api_->getSessionErrorCode(&state_->session, &last_err);
            ALOGE("%s: TA terminated, lastErr=0x%08x (query rc=0x%08x)", op_name,
                  static_cast<uint32_t>(last_err), err_rc);
        }
        *out_transport_error = true;
        return false;
    }

    if (out_ta_rc != nullptr) {
        *out_ta_rc = state_->tci.ret_val;
    }
    if (state_->tci.ret_val != 0) {
        ALOGW("%s: TA returned non-zero status: 0x%08x", op_name, state_->tci.ret_val);
        return false;
    }
    return true;
}

template <typename Fn>
bool GatekeeperTaClient::RunWithRetryLocked(const char* op_name, Fn&& fn) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!OpenDeviceLocked()) {
            return false;
        }
        bool open_transport_error = false;
        if (!OpenTaSessionLocked(&open_transport_error)) {
            if (open_transport_error && attempt == 0) {
                ALOGW("%s: MobiCore open-session transport error, reconnecting device once",
                      op_name);
                CloseDeviceLocked();
                continue;
            }
            if (open_transport_error) {
                CloseDeviceLocked();
            }
            return false;
        }

        bool call_transport_error = false;
        const bool ok = fn(&call_transport_error);
        // Always release the single-instance 07061000.tlbin session immediately so
        // peer services (Gatekeeper <-> KeyMint) never collide with 0x40f.
        CloseTaSessionLocked();

        if (ok) {
            return true;
        }
        if (!call_transport_error || attempt == 1) {
            if (call_transport_error) {
                CloseDeviceLocked();
            }
            return false;
        }
        ALOGW("%s: MobiCore transport error, reconnecting device and retrying once", op_name);
        CloseDeviceLocked();
    }
    return false;
}

template <typename Fn>
bool GatekeeperTaClient::RunWithRetry(const char* op_name, Fn&& fn) {
    std::lock_guard<std::mutex> lock(mutex_);
    return RunWithRetryLocked(op_name, std::forward<Fn>(fn));
}

bool GatekeeperTaClient::EnsureOpen() {
    std::lock_guard<std::mutex> lock(mutex_);
    return OpenDeviceLocked();
}

void GatekeeperTaClient::Close() {
    std::lock_guard<std::mutex> lock(mutex_);
    CloseDeviceLocked();
}

bool GatekeeperTaClient::GetMobiCoreVersion(MobiCoreVersionInfo* out_info) {
    if (out_info == nullptr) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!OpenDeviceLocked()) {
            return false;
        }
        mcVersionInfo_t ver{};
        const mcResult_t rc = api_->getVersion(MC_DEVICE_ID_DEFAULT, &ver);
        if (rc == MC_DRV_OK) {
            const size_t nlen = strnlen(ver.productId, sizeof(ver.productId));
            out_info->product_id.assign(ver.productId, nlen);
            out_info->version_mci = ver.versionMci;
            out_info->version_so = ver.versionSo;
            out_info->version_mclf = ver.versionMclf;
            out_info->version_container = ver.versionContainer;
            out_info->version_mc_config = ver.versionMcConfig;
            out_info->version_tl_api = ver.versionTlApi;
            out_info->version_dr_api = ver.versionDrApi;
            out_info->version_cmp = ver.versionCmp;
            return !out_info->product_id.empty();
        }
        ALOGW("mcGetMobiCoreVersion(0) failed (attempt %d): 0x%08x", attempt + 1, rc);
        CloseDeviceLocked();
    }
    return false;
}

bool GatekeeperTaClient::GetMillisecondsSinceBootLocked(uint64_t* out_ms,
                                                        bool* out_transport_error) {
    std::memset(&state_->tci, 0, sizeof(state_->tci));
    state_->tci.cmd_id = kCmdGetUptimeMs;
    if (!SecureCallLocked("cmd 1 (GetMillisecondsSinceBoot)", out_transport_error, nullptr)) {
        return false;
    }
    *out_ms = state_->tci.u.timestamp_ms;
    return true;
}

bool GatekeeperTaClient::GetMillisecondsSinceBoot(uint64_t* out_ms) {
    if (out_ms == nullptr) return false;
    return RunWithRetry("GetMillisecondsSinceBoot", [this, out_ms](bool* transport_err) {
        return GetMillisecondsSinceBootLocked(out_ms, transport_err);
    });
}

bool GatekeeperTaClient::GetKeyLocked(uint32_t cmd_id, uint8_t* out_buf, uint32_t out_len,
                                      const char* op_name, bool* out_transport_error) {
    *out_transport_error = false;
    std::memset(out_buf, 0, out_len);

    ScopedBulkMap map_key(api_->map, api_->unmap, &state_->session);
    const mcResult_t map_rc = map_key.Map(out_buf, out_len);
    if (map_rc != MC_DRV_OK) {
        ALOGE("%s: mcMap(%u B) failed: 0x%08x", op_name, out_len, map_rc);
        *out_transport_error = true;
        return false;
    }

    std::memset(&state_->tci, 0, sizeof(state_->tci));
    state_->tci.cmd_id = cmd_id;
    state_->tci.u.buf.sva = map_key.sva();
    state_->tci.u.buf.len = out_len;

    return SecureCallLocked(op_name, out_transport_error, nullptr);
}

bool GatekeeperTaClient::GetPasswordKey(std::array<uint8_t, kPasswordKeySoLen>* out_key) {
    if (out_key == nullptr) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (password_key_cached_) {
        *out_key = password_key_so_;
        return true;
    }
    return RunWithRetryLocked("GetPasswordKey", [this, out_key](bool* transport_err) {
        if (!password_key_cached_) {
            if (!GetKeyLocked(kCmdGetPasswordKey, password_key_so_.data(),
                              static_cast<uint32_t>(password_key_so_.size()),
                              "cmd 2 (GetPasswordKey)", transport_err)) {
                return false;
            }
            password_key_cached_ = true;
        }
        *out_key = password_key_so_;
        return true;
    });
}

bool GatekeeperTaClient::GetAuthTokenKey(std::array<uint8_t, kAuthTokenKeySoLen>* out_key) {
    if (out_key == nullptr) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (auth_token_key_cached_) {
        *out_key = auth_token_key_so_;
        return true;
    }
    return RunWithRetryLocked("GetAuthTokenKey", [this, out_key](bool* transport_err) {
        if (!auth_token_key_cached_) {
            if (!GetKeyLocked(kCmdGetAuthTokenKey, auth_token_key_so_.data(),
                              static_cast<uint32_t>(auth_token_key_so_.size()),
                              "cmd 5 (GetAuthTokenKey)", transport_err)) {
                return false;
            }
            auth_token_key_cached_ = true;
        }
        *out_key = auth_token_key_so_;
        return true;
    });
}

bool GatekeeperTaClient::GetRandomLocked(void* out_buf, uint32_t len, bool* out_transport_error) {
    *out_transport_error = false;
    ScopedBulkMap map_out(api_->map, api_->unmap, &state_->session);
    const mcResult_t map_rc = map_out.Map(out_buf, len);
    if (map_rc != MC_DRV_OK) {
        ALOGE("cmd 3 (GetRandom): mcMap(%u B) failed: 0x%08x", len, map_rc);
        *out_transport_error = true;
        return false;
    }

    std::memset(&state_->tci, 0, sizeof(state_->tci));
    state_->tci.cmd_id = kCmdGetRandom;
    state_->tci.u.buf.sva = map_out.sva();
    state_->tci.u.buf.len = len;

    return SecureCallLocked("cmd 3 (GetRandom)", out_transport_error, nullptr);
}

bool GatekeeperTaClient::GetRandom(void* out_buf, uint32_t len) {
    if (out_buf == nullptr || len == 0) return false;
    return RunWithRetry("GetRandom", [this, out_buf, len](bool* transport_err) {
        return GetRandomLocked(out_buf, len, transport_err);
    });
}

bool GatekeeperTaClient::ComputePasswordSignatureLocked(uint8_t out_sig[kHmacSha256Len],
                                                        const uint8_t* key_so, uint32_t key_len,
                                                        const uint8_t* msg, uint32_t msg_len,
                                                        uint64_t salt,
                                                        bool* out_transport_error) {
    *out_transport_error = false;
    std::memset(out_sig, 0, kHmacSha256Len);

    // Copy const inputs into mutable buffers for mcMap (avoids const_cast UB and
    // works reliably even if caller buffers reside in read-only memory).
    std::vector<uint8_t> key_buf(key_so, key_so + key_len);
    std::vector<uint8_t> msg_buf(msg, msg + msg_len);
    uint8_t sig_buf[kHmacSha256Len] = {};

    bool ok = false;
    {
        ScopedBulkMap map_out(api_->map, api_->unmap, &state_->session);
        ScopedBulkMap map_key(api_->map, api_->unmap, &state_->session);
        ScopedBulkMap map_msg(api_->map, api_->unmap, &state_->session);

        mcResult_t rc = map_out.Map(sig_buf, sizeof(sig_buf));
        if (rc != MC_DRV_OK) {
            ALOGE("cmd 4 (ComputePasswordSignature): mcMap(out) failed: 0x%08x", rc);
            *out_transport_error = true;
        } else if ((rc = map_key.Map(key_buf.data(), key_len)) != MC_DRV_OK) {
            ALOGE("cmd 4 (ComputePasswordSignature): mcMap(key, %u B) failed: 0x%08x",
                  key_len, rc);
            *out_transport_error = true;
        } else if ((rc = map_msg.Map(msg_buf.data(), msg_len)) != MC_DRV_OK) {
            ALOGE("cmd 4 (ComputePasswordSignature): mcMap(msg, %u B) failed: 0x%08x",
                  msg_len, rc);
            *out_transport_error = true;
        } else {
            std::memset(&state_->tci, 0, sizeof(state_->tci));
            state_->tci.cmd_id = kCmdComputeSignature;
            state_->tci.u.compute_sig.out_sva = map_out.sva();
            state_->tci.u.compute_sig.out_len = sizeof(sig_buf);
            state_->tci.u.compute_sig.msg_sva = map_msg.sva();
            state_->tci.u.compute_sig.msg_len = msg_len;
            state_->tci.u.compute_sig.key_sva = map_key.sva();
            state_->tci.u.compute_sig.key_len = key_len;
            state_->tci.u.compute_sig.salt = salt;

            ok = SecureCallLocked("cmd 4 (ComputePasswordSignature)", out_transport_error, nullptr);
            if (ok) {
                std::memcpy(out_sig, sig_buf, sizeof(sig_buf));
            }
        }
    }

    SecureZero(msg_buf.data(), msg_buf.size());
    SecureZero(key_buf.data(), key_buf.size());
    SecureZero(sig_buf, sizeof(sig_buf));
    return ok;
}

bool GatekeeperTaClient::ComputePasswordSignature(uint8_t out_sig[kHmacSha256Len],
                                                  const uint8_t* key_so, uint32_t key_len,
                                                  const uint8_t* msg, uint32_t msg_len,
                                                  uint64_t salt) {
    if (out_sig == nullptr || key_so == nullptr || key_len == 0 || msg == nullptr || msg_len == 0) {
        return false;
    }
    return RunWithRetry("ComputePasswordSignature",
                        [this, out_sig, key_so, key_len, msg, msg_len, salt](bool* transport_err) {
                            return ComputePasswordSignatureLocked(out_sig, key_so, key_len, msg,
                                                                  msg_len, salt, transport_err);
                        });
}

bool GatekeeperTaClient::ComputeAuthTokenHmac(const uint8_t* msg, uint32_t msg_len,
                                              uint8_t out_mac[kHmacSha256Len]) {
    if (msg == nullptr || msg_len == 0 || out_mac == nullptr) {
        return false;
    }
    return RunWithRetry("ComputeAuthTokenHmac",
                        [this, msg, msg_len, out_mac](bool* transport_err) {
                            if (!auth_token_key_cached_) {
                                if (!GetKeyLocked(kCmdGetAuthTokenKey, auth_token_key_so_.data(),
                                                  static_cast<uint32_t>(auth_token_key_so_.size()),
                                                  "cmd 5 (GetAuthTokenKey)", transport_err)) {
                                    return false;
                                }
                                auth_token_key_cached_ = true;
                            }
                            return ComputePasswordSignatureLocked(
                                    out_mac, auth_token_key_so_.data(),
                                    static_cast<uint32_t>(auth_token_key_so_.size()),
                                    msg, msg_len, /*salt=*/0, transport_err);
                        });
}

bool GatekeeperTaClient::VerifyAuthTokenHmac(const uint8_t* msg, uint32_t msg_len,
                                             const uint8_t expected_mac[kHmacSha256Len]) {
    if (msg == nullptr || msg_len == 0 || expected_mac == nullptr) {
        return false;
    }
    uint8_t computed[kHmacSha256Len] = {};
    if (!ComputeAuthTokenHmac(msg, msg_len, computed)) {
        return false;
    }
    const bool match = ConstantTimeEquals(computed, expected_mac, kHmacSha256Len);
    SecureZero(computed, sizeof(computed));
    return match;
}

bool GatekeeperTaClient::EncodeFailureRecordLocked(const TeeFailureRecord& record,
                                                   uint8_t out_so[kFailureRecordSoLen],
                                                   bool* out_transport_error) {
    *out_transport_error = false;
    std::memset(out_so, 0, kFailureRecordSoLen);

    uint8_t so_buf[kFailureRecordSoLen] = {};
    ScopedBulkMap map_so(api_->map, api_->unmap, &state_->session);
    const mcResult_t map_rc = map_so.Map(so_buf, sizeof(so_buf));
    if (map_rc != MC_DRV_OK) {
        ALOGE("cmd 6 (EncodeFailureRecord): mcMap(121 B) failed: 0x%08x", map_rc);
        *out_transport_error = true;
        return false;
    }

    std::memset(&state_->tci, 0, sizeof(state_->tci));
    state_->tci.cmd_id = kCmdEncodeFailureRecord;
    state_->tci.u.failure_rec.version = record.version;
    state_->tci.u.failure_rec.secure_user_id = record.secure_user_id;
    state_->tci.u.failure_rec.last_checked_timestamp = record.last_checked_timestamp;
    state_->tci.u.failure_rec.failure_counter = record.failure_counter;
    state_->tci.u.failure_rec.buf_sva = map_so.sva();
    state_->tci.u.failure_rec.buf_len = sizeof(so_buf);

    if (!SecureCallLocked("cmd 6 (EncodeFailureRecord)", out_transport_error, nullptr)) {
        return false;
    }
    std::memcpy(out_so, so_buf, sizeof(so_buf));
    return true;
}

bool GatekeeperTaClient::EncodeFailureRecord(const TeeFailureRecord& record,
                                             uint8_t out_so[kFailureRecordSoLen]) {
    if (out_so == nullptr) return false;
    return RunWithRetry("EncodeFailureRecord",
                        [this, &record, out_so](bool* transport_err) {
                            return EncodeFailureRecordLocked(record, out_so, transport_err);
                        });
}

bool GatekeeperTaClient::DecodeFailureRecordLocked(uint64_t expected_secure_user_id,
                                                   const uint8_t in_so[kFailureRecordSoLen],
                                                   TeeFailureRecord* out_record,
                                                   bool* out_transport_error) {
    *out_transport_error = false;
    uint8_t so_buf[kFailureRecordSoLen];
    std::memcpy(so_buf, in_so, sizeof(so_buf));

    ScopedBulkMap map_so(api_->map, api_->unmap, &state_->session);
    const mcResult_t map_rc = map_so.Map(so_buf, sizeof(so_buf));
    if (map_rc != MC_DRV_OK) {
        ALOGE("cmd 7 (DecodeFailureRecord): mcMap(121 B) failed: 0x%08x", map_rc);
        *out_transport_error = true;
        return false;
    }

    std::memset(&state_->tci, 0, sizeof(state_->tci));
    state_->tci.cmd_id = kCmdDecodeFailureRecord;
    state_->tci.u.failure_rec.secure_user_id = expected_secure_user_id;
    state_->tci.u.failure_rec.buf_sva = map_so.sva();
    state_->tci.u.failure_rec.buf_len = sizeof(so_buf);

    if (!SecureCallLocked("cmd 7 (DecodeFailureRecord)", out_transport_error, nullptr)) {
        return false;
    }

    out_record->version = state_->tci.u.failure_rec.version;
    out_record->secure_user_id = state_->tci.u.failure_rec.secure_user_id;
    out_record->last_checked_timestamp = state_->tci.u.failure_rec.last_checked_timestamp;
    out_record->failure_counter = state_->tci.u.failure_rec.failure_counter;
    return out_record->version == kFailureRecordVersion &&
           out_record->secure_user_id == expected_secure_user_id;
}

bool GatekeeperTaClient::DecodeFailureRecord(uint64_t expected_secure_user_id,
                                             const uint8_t in_so[kFailureRecordSoLen],
                                             TeeFailureRecord* out_record) {
    if (in_so == nullptr || out_record == nullptr) return false;
    return RunWithRetry("DecodeFailureRecord",
                        [this, expected_secure_user_id, in_so, out_record](bool* transport_err) {
                            return DecodeFailureRecordLocked(expected_secure_user_id, in_so,
                                                             out_record, transport_err);
                        });
}

}  // namespace m86::tee
