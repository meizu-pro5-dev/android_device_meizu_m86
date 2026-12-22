/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Primary"

#include "M86ModulePrimary.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

#include <sys/system_properties.h>

#include <Utils.h>
#include <aidl/android/hardware/audio/core/BnBluetooth.h>
#include <aidl/android/hardware/audio/core/BnTelephony.h>
#include <aidl/android/media/audio/common/AudioDevice.h>
#include <aidl/android/media/audio/common/AudioIoFlags.h>
#include <aidl/android/media/audio/common/AudioMode.h>
#include <aidl/android/media/audio/common/AudioOutputFlags.h>
#include <aidl/android/media/audio/common/Boolean.h>
#include <aidl/android/media/audio/common/Float.h>
#include <aidl/android/media/audio/common/Int.h>
#include <android-base/logging.h>
#include <android-base/properties.h>

#include "M86AudioDeviceRouting.h"
#include "M86AudioDsp.h"
#include "SitrilAudioBridge.h"

using aidl::android::hardware::audio::common::isBitPositionFlagSet;
using aidl::android::hardware::audio::common::isValidAudioMode;
using aidl::android::hardware::audio::common::SinkMetadata;
using aidl::android::hardware::audio::common::SourceMetadata;
using aidl::android::media::audio::common::AudioDevice;
using aidl::android::media::audio::common::AudioDeviceDescription;
using aidl::android::media::audio::common::AudioIoFlags;
using aidl::android::media::audio::common::AudioMode;
using aidl::android::media::audio::common::AudioOffloadInfo;
using aidl::android::media::audio::common::AudioOutputFlags;
using aidl::android::media::audio::common::AudioPort;
using aidl::android::media::audio::common::AudioPortConfig;
using aidl::android::media::audio::common::AudioPortExt;
using aidl::android::media::audio::common::Boolean;
using aidl::android::media::audio::common::Float;
using aidl::android::media::audio::common::Int;
using aidl::android::media::audio::common::MicrophoneInfo;

namespace aidl::android::hardware::audio::core::m86 {

namespace {

constexpr int32_t kPrimaryNominalLatencyMs = 20;
// 40 ms scales ALSA direct_pcm buffer sizes naturally to ~1920/3840/7680 frames
// across 48/96/192 kHz (aligned with Flyme 5.1.5.0 8/16/32 KiB period profiles).
constexpr int32_t kDirectNominalLatencyMs = 40;

bool hasDirectOutputFlag(const AudioIoFlags& flags) {
    return flags.getTag() == AudioIoFlags::Tag::output &&
           isBitPositionFlagSet(flags.get<AudioIoFlags::Tag::output>(), AudioOutputFlags::DIRECT);
}

bool hasPrimaryOutputFlag(const AudioIoFlags& flags) {
    return flags.getTag() == AudioIoFlags::Tag::output &&
           isBitPositionFlagSet(flags.get<AudioIoFlags::Tag::output>(), AudioOutputFlags::PRIMARY);
}

M86AudioMode toRouterAudioMode(AudioMode mode) {
    switch (mode) {
        case AudioMode::RINGTONE:
            return M86AudioMode::RINGTONE;
        case AudioMode::IN_CALL:
            return M86AudioMode::IN_CALL;
        case AudioMode::IN_COMMUNICATION:
            return M86AudioMode::IN_COMMUNICATION;
        default:
            return M86AudioMode::NORMAL;
    }
}

const AudioPort* findPortById(const std::vector<AudioPort>& ports, int32_t id) {
    for (const auto& port : ports) {
        if (port.id == id) {
            return &port;
        }
    }
    return nullptr;
}

const AudioPortConfig* findPortConfigById(const std::vector<AudioPortConfig>& configs,
                                          int32_t id) {
    for (const auto& cfg : configs) {
        if (cfg.id == id) {
            return &cfg;
        }
    }
    return nullptr;
}

bool isPrimaryOutputMixPortConfig(const std::vector<AudioPort>& ports,
                                  const AudioPortConfig& portCfg) {
    if (portCfg.ext.getTag() != AudioPortExt::Tag::mix) {
        return false;
    }
    if (portCfg.flags.has_value() && hasPrimaryOutputFlag(portCfg.flags.value())) {
        return true;
    }
    const AudioPort* port = findPortById(ports, portCfg.portId);
    return port != nullptr && hasPrimaryOutputFlag(port->flags);
}

// Resolves initial cellular voice route on IN_CALL entry when no explicit Telephony Rx/Tx patch
// exists: preserve wired headphone/headset or BT-SCO if active on primary, otherwise default to
// EARPIECE (NEVER Speaker from idle media routing).
VoiceCallRoute initialVoiceRouteFromPrimaryOutput(OutputRoute primaryRoute) {
    switch (primaryRoute) {
        case OutputRoute::BT_SCO:
            return VoiceCallRoute::BT_SCO;
        case OutputRoute::HEADPHONE_WM8998:
        case OutputRoute::SPEAKER_AND_HEADPHONE:
        case OutputRoute::HEADPHONE_HIFI:
            return VoiceCallRoute::WIRED_HEADPHONE;
        case OutputRoute::SPEAKER:
        case OutputRoute::EARPIECE:
        case OutputRoute::NONE:
            return VoiceCallRoute::EARPIECE;
    }
    return VoiceCallRoute::EARPIECE;
}

}  // namespace

// -----------------------------------------------------------------------------
// M86Telephony (ITelephony AIDL implementation for Shannon 333 CS voice calls)
// -----------------------------------------------------------------------------

class M86Telephony final : public BnTelephony {
  public:
    using AudioModeHandler = std::function<void(AudioMode)>;

    M86Telephony(std::shared_ptr<M86AudioRouter> router, AudioModeHandler onModeChanged)
        : mRouter(std::move(router)), mOnModeChanged(std::move(onModeChanged)) {
        mTelecomConfig.voiceVolume = Float{static_cast<float>(TelecomConfig::VOICE_VOLUME_MAX)};
        mTelecomConfig.ttyMode = TelecomConfig::TtyMode::OFF;
        mTelecomConfig.isHacEnabled = Boolean{false};
    }

    void detach() {
        std::lock_guard<std::mutex> guard(mLock);
        mOnModeChanged = nullptr;
    }

    ndk::ScopedAStatus getSupportedAudioModes(std::vector<AudioMode>* _aidl_return) override {
        if (_aidl_return == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        *_aidl_return = mSupportedAudioModes;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus switchAudioMode(AudioMode in_mode) override {
        if (!isValidAudioMode(in_mode)) {
            LOG(ERROR) << __func__ << ": invalid audio mode " << toString(in_mode);
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (std::find(mSupportedAudioModes.begin(), mSupportedAudioModes.end(), in_mode) ==
            mSupportedAudioModes.end()) {
            LOG(ERROR) << __func__ << ": unsupported audio mode " << toString(in_mode);
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }

        AudioModeHandler handler;
        {
            std::lock_guard<std::mutex> guard(mLock);
            mCurrentMode = in_mode;
            handler = mOnModeChanged;
        }

        LOG(INFO) << "ITelephony::switchAudioMode -> " << toString(in_mode);
        if (handler) {
            handler(in_mode);
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setTelecomConfig(const TelecomConfig& in_config,
                                        TelecomConfig* _aidl_return) override {
        if (_aidl_return == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (in_config.voiceVolume.has_value()) {
            const float vol = in_config.voiceVolume->value;
            if (!std::isfinite(vol) ||
                vol < static_cast<float>(TelecomConfig::VOICE_VOLUME_MIN) ||
                vol > static_cast<float>(TelecomConfig::VOICE_VOLUME_MAX)) {
                LOG(ERROR) << __func__ << ": invalid voice volume " << vol;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }

        std::optional<float> updatedVolume;
        {
            std::lock_guard<std::mutex> guard(mLock);
            if (in_config.voiceVolume.has_value()) {
                mTelecomConfig.voiceVolume = in_config.voiceVolume;
                updatedVolume = in_config.voiceVolume->value;
            }
            if (in_config.ttyMode != TelecomConfig::TtyMode::UNSPECIFIED) {
                mTelecomConfig.ttyMode = in_config.ttyMode;
            }
            if (in_config.isHacEnabled.has_value()) {
                mTelecomConfig.isHacEnabled = in_config.isHacEnabled;
            }
            *_aidl_return = mTelecomConfig;
        }

        if (updatedVolume.has_value() && mRouter != nullptr) {
            LOG(INFO) << "ITelephony::setTelecomConfig voiceVolume=" << *updatedVolume;
            mRouter->setVoiceVolume(*updatedVolume);
        }
        return ndk::ScopedAStatus::ok();
    }

  private:
    const std::vector<AudioMode> mSupportedAudioModes = {
            AudioMode::NORMAL,
            AudioMode::RINGTONE,
            AudioMode::IN_CALL,
            AudioMode::IN_COMMUNICATION,
    };

    std::shared_ptr<M86AudioRouter> mRouter;
    std::mutex mLock;
    AudioModeHandler mOnModeChanged GUARDED_BY(mLock);
    TelecomConfig mTelecomConfig GUARDED_BY(mLock);
    AudioMode mCurrentMode GUARDED_BY(mLock) = AudioMode::NORMAL;
};

// -----------------------------------------------------------------------------
// M86Bluetooth (IBluetooth AIDL implementation for BT-SCO NB/WB & NREC)
// -----------------------------------------------------------------------------

class M86Bluetooth final : public BnBluetooth {
  public:
    using ScoConfigHandler = std::function<void(bool enabled, bool nrecEnabled, bool wideband)>;
    using ParamsUpdatedHandler = std::function<void()>;

    M86Bluetooth(ScoConfigHandler onScoConfigChanged, ParamsUpdatedHandler onParamsUpdated)
        : mOnScoConfigChanged(std::move(onScoConfigChanged)),
          mOnParamsUpdated(std::move(onParamsUpdated)) {
        mScoConfig.isEnabled = Boolean{false};
        mScoConfig.isNrecEnabled = Boolean{true};
        mScoConfig.mode = ScoConfig::Mode::SCO;

        mHfpConfig.isEnabled = Boolean{false};
        mHfpConfig.sampleRate = Int{static_cast<int32_t>(M86AudioRouter::kBtScoWbRateHz)};
        mHfpConfig.volume = Float{static_cast<float>(HfpConfig::VOLUME_MAX)};
    }

    void detach() {
        std::lock_guard<std::mutex> guard(mLock);
        mOnScoConfigChanged = nullptr;
        mOnParamsUpdated = nullptr;
    }

    ndk::ScopedAStatus setScoConfig(const ScoConfig& in_config, ScoConfig* _aidl_return) override {
        if (_aidl_return == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }

        bool updated = false;
        bool enabled = false;
        bool nrecEnabled = true;
        bool wideband = false;
        ScoConfigHandler scoHandler;
        ParamsUpdatedHandler handler;
        {
            std::lock_guard<std::mutex> guard(mLock);
            if (in_config.isEnabled.has_value()) {
                mScoConfig.isEnabled = in_config.isEnabled;
                updated = true;
            }
            if (in_config.isNrecEnabled.has_value()) {
                mScoConfig.isNrecEnabled = in_config.isNrecEnabled;
                updated = true;
            }
            if (in_config.mode != ScoConfig::Mode::UNSPECIFIED) {
                mScoConfig.mode = in_config.mode;
                updated = true;
            }
            if (in_config.debugName.has_value()) {
                mScoConfig.debugName = in_config.debugName;
                updated = true;
            }
            enabled = mScoConfig.isEnabled.has_value() && mScoConfig.isEnabled->value;
            nrecEnabled = !mScoConfig.isNrecEnabled.has_value() || mScoConfig.isNrecEnabled->value;
            wideband = (mScoConfig.mode == ScoConfig::Mode::SCO_WB ||
                        mScoConfig.mode == ScoConfig::Mode::SCO_SWB);
            scoHandler = mOnScoConfigChanged;
            handler = mOnParamsUpdated;
            *_aidl_return = mScoConfig;
        }

        if (updated) {
            LOG(INFO) << "IBluetooth::setScoConfig enabled=" << enabled << " nrec=" << nrecEnabled
                      << " wb=" << wideband;
            if (scoHandler) {
                scoHandler(enabled, nrecEnabled, wideband);
            }
            if (handler) {
                handler();
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setHfpConfig(const HfpConfig& in_config, HfpConfig* _aidl_return) override {
        if (_aidl_return == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (in_config.sampleRate.has_value() && in_config.sampleRate->value <= 0) {
            LOG(ERROR) << __func__ << ": invalid HFP sample rate " << in_config.sampleRate->value;
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (in_config.volume.has_value()) {
            const float vol = in_config.volume->value;
            if (!std::isfinite(vol) || vol < static_cast<float>(HfpConfig::VOLUME_MIN) ||
                vol > static_cast<float>(HfpConfig::VOLUME_MAX)) {
                LOG(ERROR) << __func__ << ": invalid HFP volume " << vol;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
        }

        bool updated = false;
        ParamsUpdatedHandler handler;
        {
            std::lock_guard<std::mutex> guard(mLock);
            if (in_config.isEnabled.has_value()) {
                mHfpConfig.isEnabled = in_config.isEnabled;
                updated = true;
            }
            if (in_config.sampleRate.has_value()) {
                mHfpConfig.sampleRate = in_config.sampleRate;
                updated = true;
            }
            if (in_config.volume.has_value()) {
                mHfpConfig.volume = in_config.volume;
                updated = true;
            }
            handler = mOnParamsUpdated;
            *_aidl_return = mHfpConfig;
        }

        if (updated && handler) {
            handler();
        }
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::mutex mLock;
    ScoConfigHandler mOnScoConfigChanged GUARDED_BY(mLock);
    ParamsUpdatedHandler mOnParamsUpdated GUARDED_BY(mLock);
    ScoConfig mScoConfig GUARDED_BY(mLock);
    HfpConfig mHfpConfig GUARDED_BY(mLock);
};

// -----------------------------------------------------------------------------
// WbAmrPropertyWatcher: watches vendor.audio.voice_call_wb ONLY while IN_CALL
// (0 background threads / 0 timers / 0 wakeups during idle and S2R).
// -----------------------------------------------------------------------------

class WbAmrPropertyWatcher final {
  public:
    using WbAmrHandler = std::function<void(bool wideband)>;

    explicit WbAmrPropertyWatcher(WbAmrHandler onWbAmrChanged)
        : mOnWbAmrChanged(std::move(onWbAmrChanged)) {}

    ~WbAmrPropertyWatcher() { stop(); }

    void start() {
        std::lock_guard<std::mutex> guard(mLifecycleLock);
        if (mThread.joinable()) {
            if (!mStopRequested.load(std::memory_order_acquire)) {
                return;
            }
            mThread.join();
        }
        {
            std::lock_guard<std::mutex> waitGuard(mWaitLock);
            mStopRequested.store(false, std::memory_order_release);
        }
        // Apply current property state synchronously before returning.
        const bool initialWb =
                ::android::base::GetBoolProperty(M86AudioRouter::kPropVoiceCallWb, false);
        if (mOnWbAmrChanged) {
            mOnWbAmrChanged(initialWb);
        }
        mThread = std::thread(&WbAmrPropertyWatcher::watchLoop, this);
    }

    // Signals the watcher thread to stop without blocking (call before voice teardown).
    void requestStop() {
        {
            std::lock_guard<std::mutex> waitGuard(mWaitLock);
            mStopRequested.store(true, std::memory_order_release);
        }
        mCv.notify_all();
    }

    // Joins a previously stop-requested watcher thread (call after voice teardown).
    void join() {
        std::lock_guard<std::mutex> guard(mLifecycleLock);
        if (mThread.joinable()) {
            mThread.join();
        }
    }

    void stop() {
        requestStop();
        join();
    }

  private:
    struct PropReadCtx {
        bool wb = false;
        uint32_t serial = 0;
    };

    static void readProperty(const prop_info* info, PropReadCtx* out) {
        __system_property_read_callback(
                info,
                [](void* cookie, const char* /*name*/, const char* value, uint32_t serial) {
                    auto* ctx = static_cast<PropReadCtx*>(cookie);
                    ctx->serial = serial;
                    ctx->wb = (value != nullptr &&
                               (std::strcmp(value, "1") == 0 || std::strcmp(value, "true") == 0));
                },
                out);
    }

    bool stopRequested() const { return mStopRequested.load(std::memory_order_acquire); }

    void watchLoop() {
        const prop_info* pi = nullptr;
        uint32_t lastSerial = 0;
        bool hasSerial = false;
        const struct timespec kWaitTimeout = {.tv_sec = 0, .tv_nsec = 25000000L};  // 25 ms

        while (!stopRequested()) {
            if (pi == nullptr) {
                pi = __system_property_find(M86AudioRouter::kPropVoiceCallWb);
                if (pi == nullptr) {
                    std::unique_lock<std::mutex> lk(mWaitLock);
                    mCv.wait_for(lk, std::chrono::milliseconds(25),
                                 [this]() { return stopRequested(); });
                    continue;
                }
            }

            PropReadCtx ctx{};
            readProperty(pi, &ctx);
            if (!hasSerial || ctx.serial != lastSerial) {
                lastSerial = ctx.serial;
                hasSerial = true;
                if (!stopRequested() && mOnWbAmrChanged) {
                    mOnWbAmrChanged(ctx.wb);
                }
            }

            uint32_t newSerial = lastSerial;
            (void)__system_property_wait(pi, lastSerial, &newSerial, &kWaitTimeout);
        }
    }

    WbAmrHandler mOnWbAmrChanged;
    std::mutex mLifecycleLock;
    std::thread mThread GUARDED_BY(mLifecycleLock);

    std::mutex mWaitLock;
    std::condition_variable mCv;
    std::atomic<bool> mStopRequested{false};
};

// -----------------------------------------------------------------------------
// M86ModulePrimary
// -----------------------------------------------------------------------------

M86ModulePrimary::M86ModulePrimary(std::unique_ptr<Configuration>&& config,
                                   std::shared_ptr<M86AudioRouter> router)
    : Module(Type::DEFAULT, std::move(config)),
      mRouter(std::move(router)),
      mArbiter(std::make_shared<M86StreamArbiter>(mRouter)),
      mWbAmrWatcher(std::make_unique<WbAmrPropertyWatcher>(
              [this](bool wb) { handleWbAmrChanged(wb); })) {}

M86ModulePrimary::~M86ModulePrimary() {
    {
        std::lock_guard<std::mutex> guard(mInterfaceLock);
        if (mTelephonyImpl != nullptr) {
            mTelephonyImpl->detach();
        }
        if (mBluetoothImpl != nullptr) {
            mBluetoothImpl->detach();
        }
    }
    if (mWbAmrWatcher != nullptr) {
        mWbAmrWatcher->requestStop();
    }
    {
        std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
        if (mRouter != nullptr && mRouter->isVoiceCallActive()) {
            mArbiter->setVoiceMixReady(false);
            mRouter->endVoiceCall();
            mArbiter->setVoiceCallActive(false);
        }
    }
    if (mWbAmrWatcher != nullptr) {
        mWbAmrWatcher->join();
    }
}

ndk::ScopedAStatus M86ModulePrimary::getTelephony(std::shared_ptr<ITelephony>* _aidl_return) {
    std::lock_guard<std::mutex> guard(mInterfaceLock);
    if (!mTelephony) {
        auto impl = ndk::SharedRefBase::make<M86Telephony>(
                mRouter, [this](AudioMode mode) { handleAudioModeTransition(mode); });
        mTelephonyImpl = impl;
        mTelephony = std::shared_ptr<ITelephony>(std::move(impl));
    }
    *_aidl_return = mTelephony.getInstance();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86ModulePrimary::getBluetooth(std::shared_ptr<IBluetooth>* _aidl_return) {
    std::lock_guard<std::mutex> guard(mInterfaceLock);
    if (!mBluetooth) {
        auto impl = ndk::SharedRefBase::make<M86Bluetooth>(
                [this](bool enabled, bool nrecEnabled, bool wideband) {
                    handleBtScoConfigChanged(enabled, nrecEnabled, wideband);
                },
                [this]() { (void)bluetoothParametersUpdated(); });
        mBluetoothImpl = impl;
        mBluetooth = std::shared_ptr<IBluetooth>(std::move(impl));
    }
    *_aidl_return = mBluetooth.getInstance();
    return ndk::ScopedAStatus::ok();
}

void M86ModulePrimary::handleWbAmrChanged(bool wideband) {
    std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
    if (mRouter == nullptr) {
        return;
    }
    const bool needVoiceMixPause =
            mRouter->isVoiceCallActive() &&
            mRouter->activeVoiceCallRoute() != VoiceCallRoute::NONE &&
            mRouter->isVoiceWideband() != wideband;
    if (needVoiceMixPause) {
        mArbiter->setVoiceMixReady(false);
    }
    mRouter->setVoiceWideband(wideband);
    if (needVoiceMixPause && mRouter->isVoiceCallActive()) {
        mArbiter->setVoiceMixReady(true);
    }
}

void M86ModulePrimary::handleBtScoConfigChanged(bool enabled, bool nrecEnabled, bool wideband) {
    std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
    if (mRouter == nullptr) {
        return;
    }
    const bool needVoiceMixPause =
            mRouter->isVoiceCallActive() &&
            mRouter->activeVoiceCallRoute() == VoiceCallRoute::BT_SCO &&
            mRouter->isBtScoNrecEnabled() != nrecEnabled;
    if (needVoiceMixPause) {
        mArbiter->setVoiceMixReady(false);
    }
    mRouter->setBtScoConfig(enabled, nrecEnabled, wideband);
    if (needVoiceMixPause && mRouter->isVoiceCallActive()) {
        mArbiter->setVoiceMixReady(true);
    }
}

void M86ModulePrimary::handleAudioModeTransition(AudioMode mode, bool allowStartVoiceCall) {
    std::lock_guard<std::mutex> guard(mModeLock);
    const M86AudioMode prevMode = mRouter->audioMode();
    const M86AudioMode routerMode = toRouterAudioMode(mode);

    if (mode == AudioMode::IN_CALL) {
        bool started = false;
        {
            std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
            mRouter->setAudioMode(routerMode);
            if (prevMode != routerMode) {
                mArbiter->notifyAllHifiConfigChanged();
            }
            if (!allowStartVoiceCall || mRouter->isVoiceCallActive()) {
                return;
            }
            VoiceCallRoute initialRoute = mLastPatchVoiceRoute.load(std::memory_order_acquire);
            if (initialRoute == VoiceCallRoute::NONE) {
                initialRoute =
                        initialVoiceRouteFromPrimaryOutput(mArbiter->peekPrimaryDesiredRoute());
            }
            if (initialRoute == VoiceCallRoute::WIRED_HEADPHONE &&
                mWiredHeadsetConnected.load(std::memory_order_acquire)) {
                initialRoute = VoiceCallRoute::WIRED_HEADSET;
            }
            // Close all hw:0,0 / hw:0,1 streams FIRST because hw:0,0 and hw:0,2 share wm8998-aif1.
            mArbiter->setVoiceCallActive(true);
            if (!mRouter->startVoiceCall(initialRoute)) {
                LOG(ERROR) << "Failed to start cellular voice call hardware; releasing stream "
                              "preemption";
                mArbiter->setVoiceCallActive(false);
                return;
            }
            // hw:0,2 + ES705 Preset #502 (Port A master 16 kHz) are now live; allow PRIMARY to mix
            // in-call AP tones (ringback / DTMF / call-waiting) over hw:0,4.
            mArbiter->setVoiceMixReady(true);
            started = true;
        }
        if (started && mWbAmrWatcher != nullptr) {
            mWbAmrWatcher->start();
        }
        return;
    }

    // Leaving IN_CALL (or non-call mode transition).
    // Signal stop before teardown (zero wait), close hw:0,4 & hw:0,2 immediately, then join.
    if (mWbAmrWatcher != nullptr) {
        mWbAmrWatcher->requestStop();
    }
    bool notifiedHifi = false;
    {
        std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
        mRouter->setAudioMode(routerMode);
        if (mRouter->isVoiceCallActive()) {
            // Close hw:0,4 BEFORE tearing down hw:0,2 so ES705 Port A stays clocked while I2S1 drains.
            mArbiter->setVoiceMixReady(false);
            mRouter->endVoiceCall();
            mLastPatchVoiceRoute.store(VoiceCallRoute::NONE, std::memory_order_release);
            mRouter->setVoiceCallRoute(VoiceCallRoute::NONE);
            if (prevMode != routerMode) {
                mArbiter->notifyAllHifiConfigChanged();
                notifiedHifi = true;
            }
            mArbiter->setVoiceCallActive(false);
        }
    }
    if (!notifiedHifi && prevMode != routerMode) {
        mArbiter->notifyAllHifiConfigChanged();
    }
    if (mWbAmrWatcher != nullptr) {
        mWbAmrWatcher->join();
    }
}

void M86ModulePrimary::reconcileVoiceCallPatches() {
    const auto& cfg = getConfig();
    std::vector<AudioDevice> rxSinks;
    std::vector<AudioDevice> txSources;
    std::vector<AudioDevice> primaryMixSinks;

    for (const auto& patch : cfg.patches) {
        bool hasTelephonyRxSource = false;
        bool hasPrimaryOutputSource = false;
        std::vector<AudioDevice> patchSourceDevices;
        for (int32_t srcId : patch.sourcePortConfigIds) {
            const AudioPortConfig* srcCfg = findPortConfigById(cfg.portConfigs, srcId);
            if (srcCfg == nullptr) {
                continue;
            }
            if (srcCfg->ext.getTag() == AudioPortExt::Tag::mix) {
                if (isPrimaryOutputMixPortConfig(cfg.ports, *srcCfg)) {
                    hasPrimaryOutputSource = true;
                }
                continue;
            }
            if (srcCfg->ext.getTag() != AudioPortExt::Tag::device) {
                continue;
            }
            const AudioDevice& dev = srcCfg->ext.get<AudioPortExt::Tag::device>().device;
            if (isTelephonyRxDevice(dev.type)) {
                hasTelephonyRxSource = true;
            } else {
                patchSourceDevices.push_back(dev);
            }
        }

        bool hasTelephonyTxSink = false;
        std::vector<AudioDevice> patchSinkDevices;
        for (int32_t sinkId : patch.sinkPortConfigIds) {
            const AudioPortConfig* sinkCfg = findPortConfigById(cfg.portConfigs, sinkId);
            if (sinkCfg == nullptr || sinkCfg->ext.getTag() != AudioPortExt::Tag::device) {
                continue;
            }
            const AudioDevice& dev = sinkCfg->ext.get<AudioPortExt::Tag::device>().device;
            if (isTelephonyTxDevice(dev.type)) {
                hasTelephonyTxSink = true;
            } else {
                patchSinkDevices.push_back(dev);
            }
        }

        if (hasTelephonyRxSource) {
            rxSinks.insert(rxSinks.end(), patchSinkDevices.begin(), patchSinkDevices.end());
        } else if (hasPrimaryOutputSource) {
            primaryMixSinks.insert(primaryMixSinks.end(), patchSinkDevices.begin(),
                                   patchSinkDevices.end());
        }
        if (hasTelephonyTxSink) {
            txSources.insert(txSources.end(), patchSourceDevices.begin(), patchSourceDevices.end());
        }
    }

    std::lock_guard<std::mutex> switchGuard(mVoiceSwitchLock);
    // Prefer explicit Telephony Rx/Tx device-to-device patches when present; only fall back to
    // primary output mix sinks during IN_CALL / active voice call so idle media patches (usually
    // Speaker) never poison mLastPatchVoiceRoute before a cellular call begins.
    const bool inVoiceCallMode =
            (mRouter->audioMode() == M86AudioMode::IN_CALL || mRouter->isVoiceCallActive());
    VoiceCallRoute resolved = VoiceCallRoute::NONE;
    if (!rxSinks.empty() || !txSources.empty()) {
        resolved = resolveVoiceCallRoute(rxSinks, txSources);
    } else if (inVoiceCallMode) {
        resolved = resolveVoiceCallRoute(primaryMixSinks, {});
    } else {
        mLastPatchVoiceRoute.store(VoiceCallRoute::NONE, std::memory_order_release);
        mRouter->setVoiceCallRoute(VoiceCallRoute::NONE);
        return;
    }

    mLastPatchVoiceRoute.store(resolved, std::memory_order_release);
    const bool needVoiceMixPause =
            mRouter->isVoiceCallActive() && resolved != VoiceCallRoute::NONE &&
            mRouter->activeVoiceCallRoute() != resolved;
    if (needVoiceMixPause) {
        mArbiter->setVoiceMixReady(false);
    }
    if (resolved != VoiceCallRoute::NONE || !mRouter->isVoiceCallActive()) {
        mRouter->setVoiceCallRoute(resolved);
    }
    if (needVoiceMixPause && mRouter->isVoiceCallActive()) {
        mArbiter->setVoiceMixReady(true);
    }
}

ndk::ScopedAStatus M86ModulePrimary::setAudioPatch(const AudioPatch& in_requested,
                                                   AudioPatch* _aidl_return) {
    ndk::ScopedAStatus status = Module::setAudioPatch(in_requested, _aidl_return);
    if (status.isOk()) {
        reconcileVoiceCallPatches();
    }
    return status;
}

ndk::ScopedAStatus M86ModulePrimary::resetAudioPatch(int32_t in_patchId) {
    ndk::ScopedAStatus status = Module::resetAudioPatch(in_patchId);
    if (status.isOk()) {
        reconcileVoiceCallPatches();
    }
    return status;
}

ndk::ScopedAStatus M86ModulePrimary::setMicMute(bool in_mute) {
    ndk::ScopedAStatus status = Module::setMicMute(in_mute);
    if (status.isOk() && mRouter != nullptr) {
        mRouter->setMicMute(in_mute);
    }
    return status;
}

ndk::ScopedAStatus M86ModulePrimary::updateAudioMode(AudioMode in_mode) {
    ndk::ScopedAStatus status = Module::updateAudioMode(in_mode);
    if (status.isOk() && mRouter != nullptr) {
        handleAudioModeTransition(in_mode, /*allowStartVoiceCall=*/false);
    }
    return status;
}

ndk::ScopedAStatus M86ModulePrimary::populateConnectedDevicePort(AudioPort* audioPort,
                                                                 int32_t nextPortId) {
    if (audioPort == nullptr || audioPort->ext.getTag() != AudioPortExt::device) {
        LOG(ERROR) << __func__ << ": not a device port";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const auto& devType = audioPort->ext.get<AudioPortExt::device>().device.type;
    if (devType.connection == AudioDeviceDescription::CONNECTION_ANALOG ||
        devType.connection == AudioDeviceDescription::CONNECTION_BT_SCO) {
        // 3.5mm wired analog & BT-SCO external device ports carry static profiles
        // declared on their template ports in audio_policy_configuration.xml.
        LOG(INFO) << __func__ << ": connected external device port id=" << nextPortId
                  << " type=" << toString(devType.type) << " conn=" << devType.connection;
        return ndk::ScopedAStatus::ok();
    }
    return Module::populateConnectedDevicePort(audioPort, nextPortId);
}

void M86ModulePrimary::onExternalDeviceConnectionChanged(const AudioPort& audioPort,
                                                         bool connected) {
    Module::onExternalDeviceConnectionChanged(audioPort, connected);
    if (audioPort.ext.getTag() != AudioPortExt::device) {
        return;
    }
    const auto& devType = audioPort.ext.get<AudioPortExt::device>().device.type;
    const bool isAnalogConnection =
            (devType.connection.empty() ||
             devType.connection == AudioDeviceDescription::CONNECTION_ANALOG);
    if (devType.type == ::aidl::android::media::audio::common::AudioDeviceType::OUT_HEADSET &&
        isAnalogConnection) {
        mWiredHeadsetConnected.store(connected, std::memory_order_release);
    }
    if (isWiredHeadphoneDevice(devType)) {
        LOG(INFO) << __func__ << ": wired headphone " << (connected ? "connected" : "disconnected")
                  << " (type=" << toString(devType.type) << ")";
        mRouter->onHeadphoneConnectionChanged(connected);
    } else if (isBtScoDevice(devType)) {
        LOG(INFO) << __func__ << ": BT-SCO device " << (connected ? "connected" : "disconnected")
                  << " (type=" << toString(devType.type) << ")";
    }
}

ndk::ScopedAStatus M86ModulePrimary::createInputStream(
        StreamContext&& context, const SinkMetadata& sinkMetadata,
        const std::vector<MicrophoneInfo>& microphones, std::shared_ptr<StreamIn>* result) {
    ndk::ScopedAStatus status = createStreamInstance<M86StreamIn>(
            result, std::move(context), sinkMetadata, microphones, mRouter, mArbiter);
    if (status.isOk() && result != nullptr && *result != nullptr) {
        auto inStream = std::static_pointer_cast<M86StreamIn>(*result);
        mArbiter->registerInputStream(inStream);
    }
    return status;
}

ndk::ScopedAStatus M86ModulePrimary::createOutputStream(
        StreamContext&& context, const SourceMetadata& sourceMetadata,
        const std::optional<AudioOffloadInfo>& offloadInfo, std::shared_ptr<StreamOut>* result) {
    const bool isDirect = hasDirectOutputFlag(context.getFlags());
    const bool isPrimary = hasPrimaryOutputFlag(context.getFlags());
    const uint32_t sampleRateHz = static_cast<uint32_t>(std::max(0, context.getSampleRate()));
    const OutputStreamRole role = classifyOutputStream(isDirect, isPrimary, sampleRateHz);

    LOG(INFO) << __func__ << ": role=" << toString(role) << " rate=" << sampleRateHz
              << " format=" << context.getFormat().toString()
              << " flags=" << context.getFlags().toString();

    ndk::ScopedAStatus status = createStreamInstance<M86StreamOut>(
            result, std::move(context), sourceMetadata, offloadInfo, mRouter, mArbiter, role);
    if (status.isOk() && result != nullptr && *result != nullptr) {
        auto outStream = std::static_pointer_cast<M86StreamOut>(*result);
        mArbiter->registerOutputStream(role, outStream);
    }
    return status;
}

int32_t M86ModulePrimary::getNominalLatencyMs(const AudioPortConfig& portConfig) {
    if (portConfig.flags.has_value() && hasDirectOutputFlag(portConfig.flags.value())) {
        return kDirectNominalLatencyMs;
    }
    return kPrimaryNominalLatencyMs;
}

ndk::ScopedAStatus M86ModulePrimary::getVendorParameters(
        const std::vector<std::string>& in_ids, std::vector<VendorParameter>* _aidl_return) {
    std::vector<std::string> baseIds;
    for (const auto& id : in_ids) {
        if (id == M86AudioRouter::kVendorParamHifiEnabled) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Boolean{mRouter->isHifiEnabled()});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiGain) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Int{static_cast<int32_t>(mRouter->getHifiGainMode())});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiActive) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Boolean{mRouter->isHifiActive()});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiImpedance) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Int{mRouter->getHeadphoneImpedanceOhms()});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiEffectiveGain) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Int{mRouter->isHifiEffectiveHighGain() ? 1 : 0});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiFilter) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Int{static_cast<int32_t>(mRouter->getHifiFilterMode())});
            _aidl_return->push_back(std::move(p));
        } else {
            baseIds.push_back(id);
        }
    }
    if (!baseIds.empty()) {
        std::vector<VendorParameter> baseResult;
        ndk::ScopedAStatus status = Module::getVendorParameters(baseIds, &baseResult);
        if (!status.isOk()) {
            return status;
        }
        for (auto& p : baseResult) {
            _aidl_return->push_back(std::move(p));
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86ModulePrimary::setVendorParameters(
        const std::vector<VendorParameter>& in_parameters, bool in_async) {
    std::vector<VendorParameter> baseParams;
    for (const auto& param : in_parameters) {
        if (param.id == M86AudioRouter::kVendorParamHifiEnabled) {
            std::optional<Boolean> val;
            if (param.ext.getParcelable(&val) != STATUS_OK || !val.has_value()) {
                LOG(ERROR) << "Invalid Boolean payload for " << param.id;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            mRouter->setHifiEnabled(val->value);
            mArbiter->notifyAllHifiConfigChanged();
        } else if (param.id == M86AudioRouter::kVendorParamHifiGain) {
            std::optional<Int> val;
            if (param.ext.getParcelable(&val) != STATUS_OK || !val.has_value()) {
                LOG(ERROR) << "Invalid Int payload for " << param.id;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            if (val->value < static_cast<int32_t>(HifiGainMode::AUTO) ||
                val->value > static_cast<int32_t>(HifiGainMode::LINEOUT)) {
                LOG(ERROR) << "Out-of-range gain value for " << param.id << ": " << val->value;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            mRouter->setHifiGainMode(static_cast<HifiGainMode>(val->value));
        } else if (param.id == M86AudioRouter::kVendorParamHifiFilter) {
            std::optional<Int> val;
            if (param.ext.getParcelable(&val) != STATUS_OK || !val.has_value()) {
                LOG(ERROR) << "Invalid Int payload for " << param.id;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            if (val->value < static_cast<int32_t>(HifiFilterMode::FAST) ||
                val->value > static_cast<int32_t>(HifiFilterMode::CUSTOM)) {
                LOG(ERROR) << "Out-of-range filter value for " << param.id << ": " << val->value;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            mRouter->setHifiFilterMode(static_cast<HifiFilterMode>(val->value));
        } else if (param.id == M86AudioRouter::kVendorParamHifiActive ||
                   param.id == M86AudioRouter::kVendorParamHifiImpedance ||
                   param.id == M86AudioRouter::kVendorParamHifiEffectiveGain) {
            LOG(WARNING) << "Rejecting write to read-only parameter " << param.id;
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        } else {
            baseParams.push_back(param);
        }
    }
    if (!baseParams.empty()) {
        return Module::setVendorParameters(baseParams, in_async);
    }
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::audio::core::m86
