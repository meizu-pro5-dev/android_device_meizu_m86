/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Sitril"

#include "SitrilAudioBridge.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <android-base/logging.h>

namespace aidl::android::hardware::audio::core::m86 {

const char* toString(SitrilAudioPath path) {
    switch (path) {
        case SitrilAudioPath::HANDSET:
            return "HANDSET";
        case SitrilAudioPath::HEADSET:
            return "HEADSET";
        case SitrilAudioPath::SPEAKER:
            return "SPEAKER";
        case SitrilAudioPath::BLUETOOTH:
            return "BLUETOOTH";
        case SitrilAudioPath::STEREO_BLUETOOTH:
            return "STEREO_BLUETOOTH";
        case SitrilAudioPath::SPEAKER_HANDSFREE:
            return "SPEAKER_HANDSFREE";
        case SitrilAudioPath::HEADPHONE:
            return "HEADPHONE";
        case SitrilAudioPath::BLUETOOTH_NO_NR:
            return "BLUETOOTH_NO_NR";
        case SitrilAudioPath::WB_HANDSET:
            return "WB_HANDSET";
        case SitrilAudioPath::WB_HEADSET:
            return "WB_HEADSET";
        case SitrilAudioPath::WB_SPEAKER:
            return "WB_SPEAKER";
        case SitrilAudioPath::WB_BLUETOOTH:
            return "WB_BLUETOOTH";
        case SitrilAudioPath::WB_HEADPHONE:
            return "WB_HEADPHONE";
        case SitrilAudioPath::WB_BLUETOOTH_NO_NR:
            return "WB_BLUETOOTH_NO_NR";
    }
    return "UNKNOWN";
}

bool isValidSitrilAudioPath(int32_t rawPath) {
    // Matches RilAudioApi::SetAudioPath() range check in Flyme 8 libsitril-audio.so:
    //   (audioPath - 1) < 11  -> [1..11]
    //   (audioPath - 0x41) < 10 -> [0x41..0x4a]
    return (rawPath >= 1 && rawPath <= 11) || (rawPath >= 0x41 && rawPath <= 0x4a);
}

int computeSitrilVoiceVolumeLevel(float linearVol, bool fixedMaxForAccessory) {
    if (fixedMaxForAccessory) {
        return kSitrilVoiceVolumeMax;
    }
    if (!std::isfinite(linearVol) || linearVol <= 0.0f) {
        return kSitrilVoiceVolumeMin;
    }
    const float clamped = std::clamp(linearVol, 0.0f, 1.0f);
    const int level = static_cast<int>(std::lround(clamped * 15.0f));
    return std::clamp(level, kSitrilVoiceVolumeMin, kSitrilVoiceVolumeMax);
}

SitrilAudioBridge::SitrilAudioBridge(std::unique_ptr<SitrilAudioBackend> backend)
    : mBackend(std::move(backend)) {}

SitrilAudioBridge::~SitrilAudioBridge() {
    {
        std::lock_guard<std::mutex> cbGuard(mCallbackLock);
        mRingbackCallback = nullptr;
    }
    std::lock_guard<std::mutex> apiGuard(mApiLock);
    if (mBackend != nullptr && mBackend->isLoaded()) {
        if (mClockEnabled.exchange(false, std::memory_order_acq_rel) &&
            mConnected.load(std::memory_order_acquire)) {
            (void)mBackend->setAudioClock(0);
        }
        (void)mBackend->registerEventCallback(nullptr, nullptr);
        if (mConnected.exchange(false, std::memory_order_acq_rel)) {
            (void)mBackend->close();
        }
        mBackend->unload();
    }
    mLoaded.store(false, std::memory_order_release);
}

bool SitrilAudioBridge::ensureLoadedLocked() {
    if (mBackend == nullptr) {
        return false;
    }
    if (mBackend->isLoaded()) {
        mLoaded.store(true, std::memory_order_release);
        return true;
    }
    if (!mBackend->load()) {
        mLoaded.store(false, std::memory_order_release);
        if (!mLoadFailedLogged) {
            mLoadFailedLogged = true;
            LOG(INFO) << "libsitril-audio.so unavailable; cellular voice modem IPC running in "
                         "offline no-op fallback mode";
        }
        return false;
    }
    mLoadFailedLogged = false;
    mLoaded.store(true, std::memory_order_release);
    return true;
}

bool SitrilAudioBridge::ensureConnectedLocked() {
    if (!ensureLoadedLocked()) {
        return false;
    }
    if (mConnected.load(std::memory_order_acquire)) {
        return true;
    }
    const int ret = mBackend->open();
    if (ret != kSitrilAudioOk) {
        if (!mOfflineLogged) {
            mOfflineLogged = true;
            LOG(INFO) << "libsitril-audio Open() returned " << ret
                      << " (modem/RIL offline; will retry on voice call)";
        }
        return false;
    }
    mOfflineLogged = false;
    mConnected.store(true, std::memory_order_release);
    (void)mBackend->registerEventCallback(this, &SitrilAudioBridge::onSitrilEvent);
    LOG(INFO) << "Connected to Shannon 333 RIL-CLIENT via libsitril-audio.so";
    return true;
}

int SitrilAudioBridge::callWithReconnectLocked(const char* opName,
                                               const std::function<int()>& fn) {
    if (!ensureConnectedLocked()) {
        return kSitrilAudioErrNotInitialized;
    }
    int ret = fn();
    if (ret == kSitrilAudioOk) {
        return ret;
    }

    // Match Flyme 8 audio.primary.m86.so retry behavior: if SetAudioClock/SetAudioVolume
    // fails (e.g. RIL restarted and dropped the abstract socket), re-invoke Open() and retry once.
    LOG(WARNING) << opName << " failed (ret=" << ret << "); closing and reopening libsitril-audio";
    mConnected.store(false, std::memory_order_release);
    // RilAudioApi::Open() is a no-op while the internal client handle is non-null,
    // so close() is mandatory before reopening \0RIL-CLIENT after RIL/CP restarts.
    (void)mBackend->close();
    if (mBackend->open() == kSitrilAudioOk) {
        mConnected.store(true, std::memory_order_release);
        (void)mBackend->registerEventCallback(this, &SitrilAudioBridge::onSitrilEvent);
        ret = fn();
        if (ret != kSitrilAudioOk) {
            LOG(WARNING) << opName << " retry failed (ret=" << ret
                         << "); closing stale libsitril-audio handle";
            mConnected.store(false, std::memory_order_release);
            (void)mBackend->close();
        }
    } else {
        LOG(WARNING) << opName << ": reconnect Open() failed (modem offline)";
    }
    return ret;
}

bool SitrilAudioBridge::init() {
    std::lock_guard<std::mutex> guard(mApiLock);
    return ensureConnectedLocked();
}

bool SitrilAudioBridge::setAudioClock(bool enable) {
    std::lock_guard<std::mutex> guard(mApiLock);
    const int mode = enable ? 1 : 0;
    const int ret = callWithReconnectLocked(
            enable ? "SetAudioClock(1)" : "SetAudioClock(0)",
            [this, mode]() REQUIRES(mApiLock) { return mBackend->setAudioClock(mode); });
    if (ret == kSitrilAudioOk) {
        mClockEnabled.store(enable, std::memory_order_release);
        LOG(INFO) << "CP voice I2S clock " << (enable ? "ENABLED" : "DISABLED");
        return true;
    }
    if (!enable) {
        mClockEnabled.store(false, std::memory_order_release);
    }
    return false;
}

bool SitrilAudioBridge::setVoiceVolume(float linearVol, bool fixedMaxForAccessory) {
    const int level = computeSitrilVoiceVolumeLevel(linearVol, fixedMaxForAccessory);
    return setAudioVolumeLevel(level);
}

bool SitrilAudioBridge::setAudioVolumeLevel(int level) {
    const int clamped = std::clamp(level, kSitrilVoiceVolumeMin, kSitrilVoiceVolumeMax);
    std::lock_guard<std::mutex> guard(mApiLock);
    const int ret = callWithReconnectLocked(
            "SetAudioVolume",
            [this, clamped]() REQUIRES(mApiLock) { return mBackend->setAudioVolume(clamped); });
    return ret == kSitrilAudioOk;
}

bool SitrilAudioBridge::setAudioPath(SitrilAudioPath path) {
    const int32_t raw = static_cast<int32_t>(path);
    if (!isValidSitrilAudioPath(raw)) {
        LOG(WARNING) << "Rejecting out-of-range SitrilAudioPath: " << raw;
        return false;
    }
    std::lock_guard<std::mutex> guard(mApiLock);
    const int ret = callWithReconnectLocked(
            "SetAudioPath",
            [this, raw]() REQUIRES(mApiLock) { return mBackend->setAudioPath(raw); });
    return ret == kSitrilAudioOk;
}

bool SitrilAudioBridge::setMute(bool muted) {
    std::lock_guard<std::mutex> guard(mApiLock);
    const int val = muted ? 1 : 0;
    const int ret = callWithReconnectLocked(
            "SetMute", [this, val]() REQUIRES(mApiLock) { return mBackend->setMute(val); });
    return ret == kSitrilAudioOk;
}

bool SitrilAudioBridge::setMultiMic(bool enabled) {
    std::lock_guard<std::mutex> guard(mApiLock);
    const int val = enabled ? 1 : 0;
    const int ret = callWithReconnectLocked(
            "SetMultiMic",
            [this, val]() REQUIRES(mApiLock) { return mBackend->setMultiMic(val); });
    return ret == kSitrilAudioOk;
}

void SitrilAudioBridge::setRingbackCallback(RingbackCallback cb) {
    std::lock_guard<std::mutex> guard(mCallbackLock);
    mRingbackCallback = std::move(cb);
}

void SitrilAudioBridge::resetConnectionState() {
    std::lock_guard<std::mutex> guard(mApiLock);
    mConnected.store(false, std::memory_order_release);
    mClockEnabled.store(false, std::memory_order_release);
    mRingbackActive.store(false, std::memory_order_release);
    mOfflineLogged = false;
    if (mBackend != nullptr) {
        (void)mBackend->close();
    }
}

int SitrilAudioBridge::onSitrilEvent(void* handle, int eventId, const void* data,
                                     unsigned int dataLen) {
    if (handle == nullptr) {
        return 0;
    }
    static_cast<SitrilAudioBridge*>(handle)->handleSitrilEvent(eventId, data, dataLen);
    return 0;
}

void SitrilAudioBridge::handleSitrilEvent(int eventId, const void* data, unsigned int dataLen) {
    if (eventId == kSitrilEventRingback) {
        bool ringbackActive = false;
        if (data != nullptr && dataLen >= sizeof(int32_t)) {
            int32_t rawStatus = 0;
            std::memcpy(&rawStatus, data, sizeof(rawStatus));
            ringbackActive = (rawStatus != 0);
        } else if (data != nullptr && dataLen >= 1) {
            ringbackActive = (*static_cast<const uint8_t*>(data) != 0);
        } else {
            LOG(WARNING) << "Ignoring ringback event with empty payload (len=" << dataLen << ")";
            return;
        }
        mRingbackActive.store(ringbackActive, std::memory_order_release);
        LOG(INFO) << "libsitril-audio ringback tone event: " << (ringbackActive ? "ON" : "OFF");

        RingbackCallback cb;
        {
            std::lock_guard<std::mutex> guard(mCallbackLock);
            cb = mRingbackCallback;
        }
        if (cb) {
            cb(ringbackActive);
        }
    } else if (eventId == kSitrilEventSrvcc) {
        int32_t srvccState = -1;
        if (data != nullptr && dataLen >= sizeof(int32_t)) {
            std::memcpy(&srvccState, data, sizeof(srvccState));
        }
        LOG(INFO) << "libsitril-audio SRVCC state event: state=" << srvccState;
    }
}

}  // namespace aidl::android::hardware::audio::core::m86
