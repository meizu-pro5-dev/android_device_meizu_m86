/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Compatibility shim for Flyme 8.0.5.0A Broadcom BCM47531 gpsd on Android 17
 * (AArch64, pure vendor namespace).
 *
 * Linked first in gpsd's DT_NEEDED (ahead of libutils.so and libcrypto.so):
 *   1. SSLv3_client_method (1 missing BoringSSL symbol -> TLSv1_client_method)
 *   2. 17 missing legacy android::SensorManager / SensorEventQueue / Sensor
 *      symbols formerly in Android 7.0 libgui.so (clean no-op sensor stub so
 *      gpsd operates purely on BCM47531 GNSS without touching framework binder)
 *   3. 4 android::Looper ABI-guard symbols: Flyme 8 gpsd allocates 0xe0 bytes
 *      via operator new before invoking Looper::Looper(bool), while Android 17
 *      libutils.so Looper writes up to offset 0xf0 (16-byte heap overflow).
 *      Our compact RefBase-derived Looper fits well inside 0xe0 bytes.
 *   4. Full EVP_MD_CTX / EVP_Digest* ABI-guard suite (15 symbols covering 100%
 *      of gpsd AND Android 17 libssl.so interposition): Flyme 8 gpsd embeds
 *      48-byte (0x30) EVP_MD_CTX slots on stack and inside structs, while
 *      Android 17 BoringSSL EVP_MD_CTX is 232 bytes (0xe8). We store a tagged
 *      heap pointer to a real BoringSSL EVP_MD_CTX_new() inside the 48-byte
 *      slot and delegate every operation cleanly to real libcrypto.so.
 */

#define LOG_TAG "gps_compat_shim"

#include <dlfcn.h>
#include <log/log.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <utils/Errors.h>
#include <utils/RefBase.h>
#include <utils/String16.h>
#include <utils/String8.h>
#include <utils/StrongPointer.h>
#include <utils/Timers.h>

#include <cstddef>
#include <cstdint>
#include <mutex>

// Global-namespace forward declaration matching Flyme 8 gpsd mangling:
// _ZN7android16SensorEventQueue4readEP12ASensorEventm
struct ASensorEvent;

// ---- 1. BoringSSL SSLv3 fallback + complete EVP_MD_CTX ABI guard ----

namespace {

constexpr uint64_t kEvpMdSlotMagic = 0x4D38364556504D44ULL;  // "M86EVPMD"

struct LegacyEvpMdSlot {
    uint64_t magic;
    void* real_ctx;
};
static_assert(sizeof(LegacyEvpMdSlot) <= 0x30,
              "LegacyEvpMdSlot must fit inside Flyme 8 48-byte EVP_MD_CTX");

struct RealCryptoApi {
    void* (*md_ctx_new)(void) = nullptr;
    void (*md_ctx_free)(void*) = nullptr;
    int (*md_ctx_cleanup)(void*) = nullptr;
    const void* (*md_ctx_md)(const void*) = nullptr;
    const void* (*md_ctx_get0_md)(const void*) = nullptr;
    int (*md_ctx_copy_ex)(void*, const void*) = nullptr;
    void (*md_ctx_move)(void*, void*) = nullptr;
    int (*digest_init_ex)(void*, const void*, void*) = nullptr;
    int (*digest_update)(void*, const void*, size_t) = nullptr;
    int (*digest_final_ex)(void*, unsigned char*, unsigned int*) = nullptr;
    int (*digest_sign_init)(void*, void**, const void*, void*, void*) = nullptr;
    int (*digest_sign)(void*, uint8_t*, size_t*, const uint8_t*, size_t) = nullptr;
    int (*digest_verify_init)(void*, void**, const void*, void*, void*) = nullptr;
    int (*digest_verify)(void*, const uint8_t*, size_t, const uint8_t*, size_t) = nullptr;
};

const RealCryptoApi& getRealCrypto() {
    static RealCryptoApi api;
    static std::once_flag once;
    std::call_once(once, []() {
        void* handle = dlopen("libcrypto.so", RTLD_LAZY | RTLD_NOLOAD);
        if (handle == nullptr) {
            handle = dlopen("libcrypto.so", RTLD_LAZY);
        }
        if (handle == nullptr) {
            ALOGE("Failed to open libcrypto.so: %s", dlerror());
            return;
        }
        api.md_ctx_new = reinterpret_cast<void* (*)(void)>(dlsym(handle, "EVP_MD_CTX_new"));
        api.md_ctx_free = reinterpret_cast<void (*)(void*)>(dlsym(handle, "EVP_MD_CTX_free"));
        api.md_ctx_cleanup =
                reinterpret_cast<int (*)(void*)>(dlsym(handle, "EVP_MD_CTX_cleanup"));
        api.md_ctx_md =
                reinterpret_cast<const void* (*)(const void*)>(dlsym(handle, "EVP_MD_CTX_md"));
        api.md_ctx_get0_md = reinterpret_cast<const void* (*)(const void*)>(
                dlsym(handle, "EVP_MD_CTX_get0_md"));
        api.md_ctx_copy_ex = reinterpret_cast<int (*)(void*, const void*)>(
                dlsym(handle, "EVP_MD_CTX_copy_ex"));
        api.md_ctx_move =
                reinterpret_cast<void (*)(void*, void*)>(dlsym(handle, "EVP_MD_CTX_move"));
        api.digest_init_ex = reinterpret_cast<int (*)(void*, const void*, void*)>(
                dlsym(handle, "EVP_DigestInit_ex"));
        api.digest_update = reinterpret_cast<int (*)(void*, const void*, size_t)>(
                dlsym(handle, "EVP_DigestUpdate"));
        api.digest_final_ex = reinterpret_cast<int (*)(void*, unsigned char*, unsigned int*)>(
                dlsym(handle, "EVP_DigestFinal_ex"));
        api.digest_sign_init =
                reinterpret_cast<int (*)(void*, void**, const void*, void*, void*)>(
                        dlsym(handle, "EVP_DigestSignInit"));
        api.digest_sign =
                reinterpret_cast<int (*)(void*, uint8_t*, size_t*, const uint8_t*, size_t)>(
                        dlsym(handle, "EVP_DigestSign"));
        api.digest_verify_init =
                reinterpret_cast<int (*)(void*, void**, const void*, void*, void*)>(
                        dlsym(handle, "EVP_DigestVerifyInit"));
        api.digest_verify =
                reinterpret_cast<int (*)(void*, const uint8_t*, size_t, const uint8_t*, size_t)>(
                        dlsym(handle, "EVP_DigestVerify"));
        if (!api.md_ctx_new || !api.md_ctx_free || !api.digest_init_ex || !api.digest_update ||
            !api.digest_final_ex) {
            ALOGE("Failed to resolve core libcrypto EVP_MD symbols");
        }
    });
    return api;
}

inline bool isShimmedSlot(const void* ctx) {
    return ctx != nullptr &&
           reinterpret_cast<const LegacyEvpMdSlot*>(ctx)->magic == kEvpMdSlotMagic;
}

inline const void* unwrapConst(const void* ctx) {
    if (ctx == nullptr) return nullptr;
    if (isShimmedSlot(ctx)) {
        return reinterpret_cast<const LegacyEvpMdSlot*>(ctx)->real_ctx;
    }
    return ctx;
}

inline void* unwrapMut(void* ctx) {
    if (ctx == nullptr) return nullptr;
    if (isShimmedSlot(ctx)) {
        return reinterpret_cast<LegacyEvpMdSlot*>(ctx)->real_ctx;
    }
    return ctx;
}

inline void* unwrapOrAlloc(void* ctx, const RealCryptoApi& api) {
    if (ctx == nullptr) return nullptr;
    if (isShimmedSlot(ctx)) {
        auto* slot = reinterpret_cast<LegacyEvpMdSlot*>(ctx);
        if (slot->real_ctx == nullptr) {
            if (!api.md_ctx_new) return nullptr;
            slot->real_ctx = api.md_ctx_new();
        }
        return slot->real_ctx;
    }
    return ctx;
}

}  // namespace

extern "C" {

// Forward declaration avoids BoringSSL -Wdeprecated-declarations under -Werror.
const void* TLSv1_client_method(void);

__attribute__((visibility("default")))
const void* SSLv3_client_method(void) {
    ALOGW("SSLv3_client_method() removed in BoringSSL; falling back to TLSv1_client_method()");
    return TLSv1_client_method();
}

__attribute__((visibility("default")))
void EVP_MD_CTX_init(void* ctx) {
    if (ctx == nullptr) return;
    auto* slot = reinterpret_cast<LegacyEvpMdSlot*>(ctx);
    slot->magic = kEvpMdSlotMagic;
    slot->real_ctx = nullptr;
}

__attribute__((visibility("default")))
int EVP_MD_CTX_cleanup(void* ctx) {
    if (ctx == nullptr) return 1;
    const auto& api = getRealCrypto();
    if (isShimmedSlot(ctx)) {
        auto* slot = reinterpret_cast<LegacyEvpMdSlot*>(ctx);
        if (slot->real_ctx != nullptr && api.md_ctx_free != nullptr) {
            api.md_ctx_free(slot->real_ctx);
        }
        slot->real_ctx = nullptr;
        slot->magic = 0;
        return 1;
    }
    return api.md_ctx_cleanup ? api.md_ctx_cleanup(ctx) : 1;
}

__attribute__((visibility("default")))
const void* EVP_MD_CTX_md(const void* ctx) {
    const void* real = unwrapConst(ctx);
    if (real == nullptr) return nullptr;
    const auto& api = getRealCrypto();
    return api.md_ctx_md ? api.md_ctx_md(real) : nullptr;
}

__attribute__((visibility("default")))
const void* EVP_MD_CTX_get0_md(const void* ctx) {
    const void* real = unwrapConst(ctx);
    if (real == nullptr) return nullptr;
    const auto& api = getRealCrypto();
    if (api.md_ctx_get0_md) return api.md_ctx_get0_md(real);
    return api.md_ctx_md ? api.md_ctx_md(real) : nullptr;
}

__attribute__((visibility("default")))
int EVP_MD_CTX_copy_ex(void* out, const void* in) {
    if (out == nullptr || in == nullptr) return 0;
    const auto& api = getRealCrypto();
    if (!api.md_ctx_copy_ex) return 0;

    if (isShimmedSlot(in)) {
        const auto* in_slot = reinterpret_cast<const LegacyEvpMdSlot*>(in);
        if (in_slot->real_ctx == nullptr) {
            // Copying an initialized-empty shimmed context resets destination cleanly.
            if (isShimmedSlot(out)) {
                auto* out_slot = reinterpret_cast<LegacyEvpMdSlot*>(out);
                if (out_slot->real_ctx != nullptr && api.md_ctx_free != nullptr) {
                    api.md_ctx_free(out_slot->real_ctx);
                }
                out_slot->real_ctx = nullptr;
            } else if (api.md_ctx_cleanup != nullptr) {
                api.md_ctx_cleanup(out);
            }
            return 1;
        }
    }

    const void* in_real = unwrapConst(in);
    void* out_real = unwrapOrAlloc(out, api);
    if (in_real == nullptr || out_real == nullptr) return 0;
    return api.md_ctx_copy_ex(out_real, in_real);
}

__attribute__((visibility("default")))
void EVP_MD_CTX_move(void* out, void* in) {
    if (out == nullptr || in == nullptr || out == in) return;
    const auto& api = getRealCrypto();

    if (isShimmedSlot(out) && isShimmedSlot(in)) {
        auto* out_slot = reinterpret_cast<LegacyEvpMdSlot*>(out);
        auto* in_slot = reinterpret_cast<LegacyEvpMdSlot*>(in);
        if (out_slot->real_ctx != nullptr && api.md_ctx_free != nullptr) {
            api.md_ctx_free(out_slot->real_ctx);
        }
        out_slot->real_ctx = in_slot->real_ctx;
        in_slot->real_ctx = nullptr;
        return;
    }

    if (isShimmedSlot(in) && reinterpret_cast<LegacyEvpMdSlot*>(in)->real_ctx == nullptr) {
        if (isShimmedSlot(out)) {
            auto* out_slot = reinterpret_cast<LegacyEvpMdSlot*>(out);
            if (out_slot->real_ctx != nullptr && api.md_ctx_free != nullptr) {
                api.md_ctx_free(out_slot->real_ctx);
            }
            out_slot->real_ctx = nullptr;
        } else if (api.md_ctx_cleanup != nullptr) {
            api.md_ctx_cleanup(out);
        }
        return;
    }

    if (!api.md_ctx_move) return;
    void* out_real = unwrapOrAlloc(out, api);
    void* in_real = unwrapMut(in);
    if (out_real == nullptr || in_real == nullptr) return;
    api.md_ctx_move(out_real, in_real);
    if (isShimmedSlot(in)) {
        auto* in_slot = reinterpret_cast<LegacyEvpMdSlot*>(in);
        if (in_slot->real_ctx != nullptr && api.md_ctx_free != nullptr) {
            api.md_ctx_free(in_slot->real_ctx);
        }
        in_slot->real_ctx = nullptr;
    }
}

__attribute__((visibility("default")))
int EVP_DigestInit(void* ctx, const void* type) {
    // OpenSSL 1.0 EVP_DigestInit accepts an uninitialized stack buffer (verified
    // at gpsd 0x83fb8); never inspect uninitialized slot->magic here.
    if (ctx == nullptr) return 0;
    const auto& api = getRealCrypto();
    if (!api.md_ctx_new || !api.digest_init_ex) return 0;
    void* real_ctx = api.md_ctx_new();
    if (real_ctx == nullptr) return 0;
    auto* slot = reinterpret_cast<LegacyEvpMdSlot*>(ctx);
    slot->magic = kEvpMdSlotMagic;
    slot->real_ctx = real_ctx;
    int rc = api.digest_init_ex(real_ctx, type, nullptr);
    if (rc == 0) {
        EVP_MD_CTX_cleanup(ctx);
    }
    return rc;
}

__attribute__((visibility("default")))
int EVP_DigestInit_ex(void* ctx, const void* type, void* impl) {
    if (ctx == nullptr) return 0;
    const auto& api = getRealCrypto();
    if (!api.digest_init_ex) return 0;
    void* real = unwrapOrAlloc(ctx, api);
    if (real == nullptr) return 0;
    return api.digest_init_ex(real, type, impl);
}

__attribute__((visibility("default")))
int EVP_DigestUpdate(void* ctx, const void* data, size_t count) {
    void* real = unwrapMut(ctx);
    if (real == nullptr) return 0;
    const auto& api = getRealCrypto();
    return api.digest_update ? api.digest_update(real, data, count) : 0;
}

__attribute__((visibility("default")))
int EVP_DigestFinal_ex(void* ctx, unsigned char* md, unsigned int* s) {
    void* real = unwrapMut(ctx);
    if (real == nullptr) return 0;
    const auto& api = getRealCrypto();
    return api.digest_final_ex ? api.digest_final_ex(real, md, s) : 0;
}

__attribute__((visibility("default")))
int EVP_DigestFinal(void* ctx, unsigned char* md, unsigned int* s) {
    // OpenSSL 1.0 EVP_DigestFinal cleans up the context before returning
    // (verified at gpsd 0x83fe8 where no EVP_MD_CTX_cleanup follows).
    int rc = EVP_DigestFinal_ex(ctx, md, s);
    EVP_MD_CTX_cleanup(ctx);
    return rc;
}

__attribute__((visibility("default")))
int EVP_DigestSignInit(void* ctx, void** pctx, const void* type, void* e, void* pkey) {
    const auto& api = getRealCrypto();
    if (!api.digest_sign_init) return 0;
    void* real = unwrapOrAlloc(ctx, api);
    if (real == nullptr) return 0;
    return api.digest_sign_init(real, pctx, type, e, pkey);
}

__attribute__((visibility("default")))
int EVP_DigestSign(void* ctx, uint8_t* out_sig, size_t* out_sig_len, const uint8_t* data,
                   size_t data_len) {
    void* real = unwrapMut(ctx);
    if (real == nullptr) return 0;
    const auto& api = getRealCrypto();
    return api.digest_sign ? api.digest_sign(real, out_sig, out_sig_len, data, data_len) : 0;
}

__attribute__((visibility("default")))
int EVP_DigestVerifyInit(void* ctx, void** pctx, const void* type, void* e, void* pkey) {
    const auto& api = getRealCrypto();
    if (!api.digest_verify_init) return 0;
    void* real = unwrapOrAlloc(ctx, api);
    if (real == nullptr) return 0;
    return api.digest_verify_init(real, pctx, type, e, pkey);
}

__attribute__((visibility("default")))
int EVP_DigestVerify(void* ctx, const uint8_t* sig, size_t sig_len, const uint8_t* data,
                     size_t data_len) {
    void* real = unwrapMut(ctx);
    if (real == nullptr) return 0;
    const auto& api = getRealCrypto();
    return api.digest_verify ? api.digest_verify(real, sig, sig_len, data, data_len) : 0;
}

}  // extern "C"

// ---- 2. Legacy android::Sensor / SensorEventQueue / SensorManager stubs ----
// ---- 3. Compact android::Looper ABI guard (sizeof <= 0xe0)              ----

namespace android {

class __attribute__((visibility("default"))) Sensor {
  public:
    const String8& getName() const;
    const String8& getVendor() const;
    int32_t getHandle() const;
    int32_t getType() const;
    int32_t getMinDelay() const;
    float getMaxValue() const;
    float getResolution() const;
    float getPowerUsage() const;
};

const String8& Sensor::getName() const {
    static const String8 kEmpty("");
    return kEmpty;
}

const String8& Sensor::getVendor() const {
    static const String8 kEmpty("");
    return kEmpty;
}

int32_t Sensor::getHandle() const { return -1; }
int32_t Sensor::getType() const { return 0; }
int32_t Sensor::getMinDelay() const { return 0; }
float Sensor::getMaxValue() const { return 0.0f; }
float Sensor::getResolution() const { return 0.0f; }
float Sensor::getPowerUsage() const { return 0.0f; }

class __attribute__((visibility("default"))) SensorEventQueue : public RefBase {
  public:
    SensorEventQueue();
    ~SensorEventQueue() override;

    int getFd() const;
    ssize_t read(ASensorEvent* events, size_t numEvents);
    status_t enableSensor(Sensor const* sensor) const;
    status_t disableSensor(Sensor const* sensor) const;
    status_t setEventRate(Sensor const* sensor, nsecs_t ns) const;

  private:
    int mEventFd;
};

SensorEventQueue::SensorEventQueue()
    : mEventFd(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}

SensorEventQueue::~SensorEventQueue() {
    if (mEventFd >= 0) {
        close(mEventFd);
        mEventFd = -1;
    }
}

int SensorEventQueue::getFd() const { return mEventFd; }

ssize_t SensorEventQueue::read(ASensorEvent* events, size_t numEvents) {
    (void)events;
    (void)numEvents;
    return 0;
}

status_t SensorEventQueue::enableSensor(Sensor const* sensor) const {
    (void)sensor;
    return 0;
}

status_t SensorEventQueue::disableSensor(Sensor const* sensor) const {
    (void)sensor;
    return 0;
}

status_t SensorEventQueue::setEventRate(Sensor const* sensor, nsecs_t ns) const {
    (void)sensor;
    (void)ns;
    return 0;
}

class __attribute__((visibility("default"))) SensorManager {
  public:
    static SensorManager& getInstanceForPackage(const String16& packageName);
    ssize_t getSensorList(Sensor const* const** list);
    Sensor const* getDefaultSensor(int type);
    sp<SensorEventQueue> createEventQueue(String8 packageName, int mode);
};

SensorManager& SensorManager::getInstanceForPackage(const String16& packageName) {
    (void)packageName;
    static SensorManager sInstance;
    return sInstance;
}

ssize_t SensorManager::getSensorList(Sensor const* const** list) {
    if (list != nullptr) {
        *list = nullptr;
    }
    return 0;
}

Sensor const* SensorManager::getDefaultSensor(int type) {
    (void)type;
    return nullptr;
}

sp<SensorEventQueue> SensorManager::createEventQueue(String8 packageName, int mode) {
    (void)packageName;
    (void)mode;
    return sp<SensorEventQueue>(new SensorEventQueue());
}

// Compact android::Looper replacement matching the 4 symbols imported by gpsd.
// Flyme 8 gpsd allocates 0xe0 (224) bytes before calling Looper::Looper(bool)
// (verified at gpsd 0x7f9b8), whereas Android 17 libutils Looper is 0xf0 bytes.
// Inheriting directly from RefBase keeps incStrong/decStrong + virtual dtor
// 100% ABI-compatible with Android 17 libutils.so while staying <= 0xe0 bytes.
typedef int (*Looper_callbackFunc)(int fd, int events, void* data);

class __attribute__((visibility("default"))) Looper : public RefBase {
  public:
    explicit Looper(bool allowNonCallbacks);
    ~Looper() override;

    int addFd(int fd, int ident, int events, Looper_callbackFunc callback, void* data);
    int removeFd(int fd);
    int pollAll(int timeoutMillis, int* outFd, int* outEvents, void** outData);

  private:
    bool mAllowNonCallbacks;
};

static_assert(sizeof(Looper) <= 0xe0,
              "Shim android::Looper must fit inside Flyme 8 gpsd's 0xe0-byte allocation");

Looper::Looper(bool allowNonCallbacks) : mAllowNonCallbacks(allowNonCallbacks) {
    (void)mAllowNonCallbacks;
}

Looper::~Looper() = default;

int Looper::addFd(int fd, int ident, int events, Looper_callbackFunc callback, void* data) {
    (void)fd;
    (void)ident;
    (void)events;
    (void)callback;
    (void)data;
    return 1;
}

int Looper::removeFd(int fd) {
    (void)fd;
    return 1;
}

int Looper::pollAll(int timeoutMillis, int* outFd, int* outEvents, void** outData) {
    if (outFd != nullptr) *outFd = -1;
    if (outEvents != nullptr) *outEvents = 0;
    if (outData != nullptr) *outData = nullptr;
    if (timeoutMillis > 0) {
        poll(nullptr, 0, timeoutMillis);
    }
    // ALOOPER_POLL_TIMEOUT (-3): silently handled by gpsd at 0x7fd04
    return -3;
}

}  // namespace android
