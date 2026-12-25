/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Stream"

#include "M86Stream.h"

#include <sched.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include <Utils.h>
#include <android-base/logging.h>

extern "C" {
#include <tinyalsa/pcm.h>
}

using aidl::android::hardware::audio::common::getChannelCount;
using aidl::android::hardware::audio::common::SinkMetadata;
using aidl::android::hardware::audio::common::SourceMetadata;
using aidl::android::media::audio::common::AudioOffloadInfo;
using aidl::android::media::audio::common::MicrophoneInfo;

namespace aidl::android::hardware::audio::core::m86 {

namespace {

constexpr int kAlsaReadWriteRetries = 3;
// Brief settle delay when crossing between WM8998 (hw:0,0) and ES9018K2M (hw:0,1)
// so analog switch / DAC soft-ramp finishes cleanly without audible pop.
constexpr auto kHifiSwitchSettleDelay = std::chrono::milliseconds(15);
constexpr int32_t kNonHwPacedLatencyMs = 20;

void ensureAudioWorkerRealtime(OutputStreamRole role) {
    thread_local bool attempted = false;
    if (attempted) return;
    attempted = true;
    struct sched_param param{};
    param.sched_priority = 2;  // within rlimit rtprio 10 10 in .rc
    if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &param) == 0) {
        LOG(INFO) << "Promoted M86Stream worker thread (role=" << toString(role)
                  << ") to SCHED_FIFO prio=" << param.sched_priority;
    } else {
        PLOG(WARNING) << "Failed to promote M86Stream worker thread (role=" << toString(role)
                      << ") to SCHED_FIFO";
    }
}

M86PcmFormat pcmFormatToLogical(const std::optional<struct pcm_config>& cfg) {
    if (!cfg.has_value()) {
        return M86PcmFormat::PCM_16_BIT;
    }
    switch (cfg->format) {
        case PCM_FORMAT_S16_LE:
            return M86PcmFormat::PCM_16_BIT;
        case PCM_FORMAT_S24_LE:
            return M86PcmFormat::PCM_8_24_BIT;
        case PCM_FORMAT_S24_3LE:
            return M86PcmFormat::PCM_24_BIT_PACKED;
        case PCM_FORMAT_S32_LE:
            return M86PcmFormat::PCM_32_BIT;
        case PCM_FORMAT_FLOAT_LE:
            return M86PcmFormat::PCM_FLOAT;
        default:
            return M86PcmFormat::PCM_16_BIT;
    }
}

uint32_t resolveChannels(const std::optional<struct pcm_config>& cfg) {
    if (!cfg.has_value() || cfg->channels == 0) {
        return 2;
    }
    return cfg->channels;
}

constexpr uint32_t packHwState(StreamPlaybackMode mode, bool hasProxy, OutputRoute route) {
    return (static_cast<uint32_t>(mode) & 0xFFu) | ((hasProxy ? 1u : 0u) << 8u) |
           ((static_cast<uint32_t>(route) & 0xFFu) << 16u);
}

}  // namespace

// -----------------------------------------------------------------------------
// M86StreamArbiter
// -----------------------------------------------------------------------------

M86StreamArbiter::M86StreamArbiter(std::shared_ptr<M86AudioRouter> router)
    : mRouter(std::move(router)) {}

void M86StreamArbiter::registerOutputStream(OutputStreamRole role,
                                            const std::shared_ptr<M86StreamOut>& stream) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    const size_t idx = static_cast<size_t>(role);
    auto prev = mSlots[idx].stream.lock();
    if (prev != nullptr && prev.get() != stream.get()) {
        LOG(INFO) << "Replacing existing stream in role=" << toString(role)
                  << " (wasActive=" << mSlots[idx].active << ")";
        prev->yieldHardwareForArbitration(StreamPlaybackMode::SILENT_PREEMPT);
        mOverlayMixer.clearSlot(role);
    }
    mSlots[idx].stream = stream;
    mSlots[idx].owner = static_cast<const M86Stream*>(stream.get());
    mSlots[idx].active = false;
}

void M86StreamArbiter::registerInputStream(const std::shared_ptr<M86StreamIn>& stream) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    auto prev = mInputStream.lock();
    if (prev != nullptr && prev.get() != stream.get()) {
        prev->yieldInputHardwareForVoiceCall();
    }
    mInputStream = stream;
    mInputOwner = static_cast<const M86Stream*>(stream.get());
}

void M86StreamArbiter::unregisterInputStream(const M86Stream* stream) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    if (mInputOwner == stream) {
        mInputStream.reset();
        mInputOwner = nullptr;
    }
}

void M86StreamArbiter::setVoiceCallActive(bool active) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    if (mVoiceCallActive.load(std::memory_order_acquire) == active) {
        return;
    }
    mVoiceMixReady.store(false, std::memory_order_release);
    mVoiceCallActive.store(active, std::memory_order_release);

    if (active) {
        LOG(INFO) << "Voice call active: yielding all hw:0,0/hw:0,1 output & input streams";
        mOverlayMixer.clearAll();
        bool yieldedAnyHw = false;
        for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
            auto peer = mSlots[i].stream.lock();
            if (peer != nullptr) {
                yieldedAnyHw |= peer->yieldHardwareForArbitration(StreamPlaybackMode::SILENT_PREEMPT);
            }
        }
        if (auto inStream = mInputStream.lock(); inStream != nullptr) {
            yieldedAnyHw |= inStream->yieldInputHardwareForVoiceCall();
        }
        if (yieldedAnyHw) {
            std::this_thread::sleep_for(kHifiSwitchSettleDelay);
        }
        return;
    }

    LOG(INFO) << "Voice call ended: releasing hw:0,0/hw:0,1 preemption for active streams";
    const size_t primaryIdx = static_cast<size_t>(OutputStreamRole::PRIMARY);
    if (auto primary = mSlots[primaryIdx].stream.lock(); primary != nullptr) {
        primary->yieldHardwareForArbitration(StreamPlaybackMode::SILENT_PREEMPT);
    }
    std::array<std::shared_ptr<M86StreamOut>, kOutputStreamRoleCount> livePeers{};
    std::array<StreamArbitrationInput, kOutputStreamRoleCount> arbIn{};
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        auto peer = mSlots[i].stream.lock();
        if (peer == nullptr) {
            mSlots[i].active = false;
            continue;
        }
        livePeers[i] = peer;
        arbIn[i].active = mSlots[i].active;
        arbIn[i].desiredRoute = peer->peekDesiredOutputRoute();
    }
    const auto decisions = arbitrateOutputStreams(arbIn);
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (livePeers[i] != nullptr && arbIn[i].active &&
            decisions[i].mode == StreamPlaybackMode::HARDWARE) {
            livePeers[i]->requestReconcile();
        }
    }
}

void M86StreamArbiter::setVoiceMixReady(bool ready) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    const size_t primaryIdx = static_cast<size_t>(OutputStreamRole::PRIMARY);
    if (!ready) {
        mVoiceMixReady.store(false, std::memory_order_release);
        if (auto primary = mSlots[primaryIdx].stream.lock(); primary != nullptr) {
            if (primary->yieldHardwareForArbitration(StreamPlaybackMode::SILENT_PREEMPT)) {
                LOG(INFO) << "Closed in-call AP tone mix hw:0,4";
            }
        }
        return;
    }

    if (!mVoiceCallActive.load(std::memory_order_acquire)) {
        return;
    }
    mVoiceMixReady.store(true, std::memory_order_release);
    if (auto primary = mSlots[primaryIdx].stream.lock();
        primary != nullptr && mSlots[primaryIdx].active) {
        primary->requestReconcile();
    }
}

OutputRoute M86StreamArbiter::peekPrimaryDesiredRoute() const {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    const size_t primaryIdx = static_cast<size_t>(OutputStreamRole::PRIMARY);
    if (auto primary = mSlots[primaryIdx].stream.lock(); primary != nullptr) {
        return primary->peekDesiredOutputRoute();
    }
    return OutputRoute::EARPIECE;
}

void M86StreamArbiter::notifyAllHifiConfigChanged() {
    std::array<std::shared_ptr<M86StreamOut>, kOutputStreamRoleCount> streams{};
    {
        std::lock_guard<std::mutex> guard(mTransitionLock);
        for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
            streams[i] = mSlots[i].stream.lock();
        }
    }
    for (const auto& s : streams) {
        if (s != nullptr) {
            s->notifyHifiConfigChanged();
        }
    }
}

::android::status_t M86StreamArbiter::reconcileAndStart(M86Stream* caller) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    const size_t callerIdx = static_cast<size_t>(caller->role());
    if (mSlots[callerIdx].owner != caller) {
        // Superseded stream instance: ensure it holds no hardware and never disturbs the owner.
        caller->yieldHardwareForArbitration(StreamPlaybackMode::SILENT_PREEMPT);
        return ::android::OK;
    }
    mSlots[callerIdx].active = true;

    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        const OutputRoute targetRoute = caller->consumeDesiredOutputRoute();
        mOverlayMixer.clearSlot(caller->role());
        if (caller->role() == OutputStreamRole::PRIMARY &&
            mVoiceMixReady.load(std::memory_order_acquire)) {
            return caller->applyArbitratedStart(StreamPlaybackMode::IN_CALL_MIX, targetRoute);
        }
        return caller->applyArbitratedStart(StreamPlaybackMode::SILENT_PREEMPT, targetRoute);
    }

    std::array<std::shared_ptr<M86StreamOut>, kOutputStreamRoleCount> livePeers{};
    std::array<StreamArbitrationInput, kOutputStreamRoleCount> arbIn{};

    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (i == callerIdx) {
            arbIn[i].active = true;
            arbIn[i].desiredRoute = caller->consumeDesiredOutputRoute();
            continue;
        }
        auto peer = mSlots[i].stream.lock();
        if (peer == nullptr) {
            mSlots[i].active = false;
            continue;
        }
        livePeers[i] = peer;
        arbIn[i].active = mSlots[i].active;
        arbIn[i].desiredRoute = peer->peekDesiredOutputRoute();
    }

    const auto decisions = arbitrateOutputStreams(arbIn);

    // If direct_pcm owns hardware, clear any stale overlay frames immediately.
    const size_t directIdx = static_cast<size_t>(OutputStreamRole::DIRECT_PCM);
    if (arbIn[directIdx].active &&
        decisions[directIdx].mode == StreamPlaybackMode::HARDWARE) {
        mOverlayMixer.clearAll();
    }

    // Phase 1: Yield every losing peer BEFORE the winner opens its ALSA substream,
    // eliminating single-substream -EBUSY collisions on both hw:0,1 and hw:0,0.
    // Keep ES9018K2M routed & warm across HEADPHONE_HIFI -> HEADPHONE_HIFI handoffs.
    const bool keepHifiRoute =
            (decisions[callerIdx].mode == StreamPlaybackMode::HARDWARE &&
             arbIn[callerIdx].desiredRoute == OutputRoute::HEADPHONE_HIFI);
    bool yieldedAnyHw = false;
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (i == callerIdx || livePeers[i] == nullptr) {
            continue;
        }
        if (arbIn[i].active && decisions[i].mode != StreamPlaybackMode::HARDWARE) {
            yieldedAnyHw |=
                    livePeers[i]->yieldHardwareForArbitration(decisions[i].mode, keepHifiRoute);
        }
    }
    if (yieldedAnyHw && !keepHifiRoute) {
        std::this_thread::sleep_for(kHifiSwitchSettleDelay);
    }

    // Phase 2: Wake any peer that actually needs a hardware transition (prevents ping-pong
    // when SPEAKER on hw:0,0 and HEADPHONE_HIFI on hw:0,1 coexist in steady state).
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (i == callerIdx || livePeers[i] == nullptr) {
            continue;
        }
        if (arbIn[i].active && decisions[i].mode == StreamPlaybackMode::HARDWARE &&
            livePeers[i]->needsHardwareReconcile(arbIn[i].desiredRoute)) {
            livePeers[i]->requestReconcile();
        }
    }

    // Phase 3: Apply the arbitrated mode to the calling stream.
    const StreamArbitrationDecision myDecision = decisions[callerIdx];
    const OutputRoute myTargetRoute = arbIn[callerIdx].desiredRoute;
    if (myDecision.mode == StreamPlaybackMode::HARDWARE) {
        mOverlayMixer.clearSlot(caller->role());
    }

    ::android::status_t status = caller->applyArbitratedStart(myDecision.mode, myTargetRoute);
    if (status != ::android::OK) {
        // Failed to open hardware; relinquish active slot so remaining peers can reclaim DAC.
        mSlots[callerIdx].active = false;
        for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
            if (i != callerIdx && livePeers[i] != nullptr && mSlots[i].active &&
                livePeers[i]->needsHardwareReconcile(arbIn[i].desiredRoute)) {
                livePeers[i]->requestReconcile();
            }
        }
    }
    return status;
}

::android::status_t M86StreamArbiter::deactivateAndReconcile(M86Stream* caller, bool isShutdown) {
    std::lock_guard<std::mutex> guard(mTransitionLock);
    const size_t callerIdx = static_cast<size_t>(caller->role());

    ::android::status_t status = caller->stopHardware(isShutdown);
    if (mSlots[callerIdx].owner != caller) {
        // Superseded stream destructor/shutdown: never touch the replacement stream's slot,
        // overlay mixer, or wake lower-priority peers while the replacement owns hardware.
        return status;
    }

    mOverlayMixer.clearSlot(caller->role());
    mSlots[callerIdx].active = false;
    if (isShutdown) {
        mSlots[callerIdx].stream.reset();
        mSlots[callerIdx].owner = nullptr;
    }

    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        return status;
    }

    // Recompute arbitration for remaining active peers so any preempted/overlay stream
    // immediately transitions back to HARDWARE on its next transfer().
    std::array<std::shared_ptr<M86StreamOut>, kOutputStreamRoleCount> livePeers{};
    std::array<StreamArbitrationInput, kOutputStreamRoleCount> arbIn{};
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (i == callerIdx) continue;
        auto peer = mSlots[i].stream.lock();
        if (peer == nullptr) {
            mSlots[i].active = false;
            continue;
        }
        livePeers[i] = peer;
        arbIn[i].active = mSlots[i].active;
        arbIn[i].desiredRoute = peer->peekDesiredOutputRoute();
    }

    const auto decisions = arbitrateOutputStreams(arbIn);
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (i == callerIdx || livePeers[i] == nullptr || !arbIn[i].active) {
            continue;
        }
        if (decisions[i].mode == StreamPlaybackMode::HARDWARE) {
            if (livePeers[i]->needsHardwareReconcile(arbIn[i].desiredRoute)) {
                livePeers[i]->requestReconcile();
            }
        } else {
            livePeers[i]->yieldHardwareForArbitration(decisions[i].mode);
        }
    }
    return status;
}

// -----------------------------------------------------------------------------
// M86Stream
// -----------------------------------------------------------------------------

M86Stream::M86Stream(StreamContext* context, const Metadata& metadata,
                     std::shared_ptr<M86AudioRouter> router,
                     std::shared_ptr<M86StreamArbiter> arbiter, OutputStreamRole role)
    : StreamAlsa(context, metadata, kAlsaReadWriteRetries),
      mRouter(std::move(router)),
      mArbiter(std::move(arbiter)),
      mRole(role),
      mLogicalFormat(pcmFormatToLogical(mConfig)),
      mChannelCount(resolveChannels(mConfig)),
      mS24Scratch(kMaxChunkFrames * 2),
      mS16Scratch(M86FallbackResampler48k::maxOutputFrames(kMaxChunkFrames, 44100) * 2) {
    {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        publishHwStateLocked();
    }
    std::lock_guard<std::mutex> guard(mRouteLock);
    mDesiredOutputRoute = defaultOutputRoute();
}

M86Stream::~M86Stream() {
    cleanupWorker();
    if (mArbiter != nullptr) {
        if (mIsInput) {
            mArbiter->unregisterInputStream(this);
        } else {
            mArbiter->deactivateAndReconcile(this, /*isShutdown=*/true);
        }
    }
}

OutputRoute M86Stream::defaultOutputRoute() const {
    if (mRole != OutputStreamRole::PRIMARY) {
        // hifi_96k, hifi_192k, and direct_pcm are wired-headphone-only mixPorts.
        return mRouter->isHifiRoutingAllowed() ? OutputRoute::HEADPHONE_HIFI
                                               : OutputRoute::HEADPHONE_WM8998;
    }
    return OutputRoute::SPEAKER;
}

OutputRoute M86Stream::peekDesiredOutputRoute() const {
    std::lock_guard<std::mutex> guard(mRouteLock);
    if (mDesiredOutputRoute == OutputRoute::NONE) {
        return defaultOutputRoute();
    }
    return mDesiredOutputRoute;
}

OutputRoute M86Stream::consumeDesiredOutputRoute() {
    std::lock_guard<std::mutex> guard(mRouteLock);
    mRouteDirty.store(false, std::memory_order_release);
    mNeedsReconcile.store(false, std::memory_order_release);
    if (mDesiredOutputRoute == OutputRoute::NONE) {
        return defaultOutputRoute();
    }
    return mDesiredOutputRoute;
}

ndk::ScopedAStatus M86Stream::setConnectedDevices(const ConnectedDevices& devices) {
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        mDesiredDevices = devices;
        if (mIsInput) {
            const InputRoute next = resolveInputRoute(devices);
            if (next != mDesiredInputRoute) {
                LOG(INFO) << "Input route change requested: " << toString(mDesiredInputRoute)
                          << " -> " << toString(next);
                mDesiredInputRoute = next;
                mRouteDirty.store(true, std::memory_order_release);
            }
        } else {
            const OutputRoute next =
                    devices.empty() ? defaultOutputRoute()
                                    : resolveOutputRoute(devices, mRouter->isHifiRoutingAllowed());
            if (next != mDesiredOutputRoute) {
                LOG(INFO) << "Output route change requested (role=" << toString(mRole)
                          << "): " << toString(mDesiredOutputRoute) << " -> " << toString(next);
                mDesiredOutputRoute = next;
                mRouteDirty.store(true, std::memory_order_release);
            }
        }
    }
    return StreamAlsa::setConnectedDevices(devices);
}

void M86Stream::notifyHifiConfigChanged() {
    if (mIsInput) return;
    std::lock_guard<std::mutex> guard(mRouteLock);
    const OutputRoute next = mDesiredDevices.empty()
                                     ? defaultOutputRoute()
                                     : resolveOutputRoute(mDesiredDevices,
                                                          mRouter->isHifiRoutingAllowed());
    if (next != mDesiredOutputRoute) {
        LOG(INFO) << "Hi-Fi toggle route change (role=" << toString(mRole)
                  << "): " << toString(mDesiredOutputRoute) << " -> " << toString(next);
        mDesiredOutputRoute = next;
        mRouteDirty.store(true, std::memory_order_release);
    }
}

bool M86Stream::needsHardwareReconcile(OutputRoute targetRoute) const {
    const uint32_t expected = packHwState(StreamPlaybackMode::HARDWARE, true, targetRoute);
    return mHwStateSnapshot.load(std::memory_order_acquire) != expected;
}

void M86Stream::publishHwStateLocked() {
    const uint32_t packed =
            packHwState(mPlaybackMode, !mAlsaDeviceProxies.empty(), mActiveOutputRoute);
    mHwStateSnapshot.store(packed, std::memory_order_release);
}

bool M86Stream::yieldHardwareForArbitration(StreamPlaybackMode newMode, bool keepHifiRoute) {
    if (mIsInput) return false;
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    const bool hadHardware =
            (!mAlsaDeviceProxies.empty() || mActiveOutputRoute != OutputRoute::NONE ||
             mVoiceMixOwned);
    if (mPlaybackMode == newMode && !hadHardware) {
        publishHwStateLocked();
        return false;
    }

    const bool disableRouterRoute =
            !(keepHifiRoute && mActiveOutputRoute == OutputRoute::HEADPHONE_HIFI);
    LOG(INFO) << "Yielding hardware for role=" << toString(mRole)
              << " (was route=" << toString(mActiveOutputRoute)
              << ", mode=" << toString(mPlaybackMode) << " -> " << toString(newMode)
              << ", disableRouter=" << disableRouterRoute << ")";
    closeOutputHardwareLocked(disableRouterRoute);
    mPlaybackMode = newMode;
    mOverlayLogActive = false;
    mPaceResetRequested.store(true, std::memory_order_release);
    publishHwStateLocked();
    return hadHardware;
}

bool M86Stream::yieldInputHardwareForVoiceCall() {
    if (!mIsInput) return false;
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    const bool hadHardware =
            (!mAlsaDeviceProxies.empty() || mActiveInputRoute != InputRoute::NONE);
    if (!hadHardware) {
        return false;
    }
    LOG(INFO) << "Yielding input capture hardware hw:0,0 for active cellular voice call (was "
              << toString(mActiveInputRoute) << ")";
    StreamAlsa::shutdown();
    mRouter->disableInputRoute();
    mActiveInputRoute = InputRoute::NONE;
    mPaceResetRequested.store(true, std::memory_order_release);
    return true;
}

::android::status_t M86Stream::applyArbitratedStart(StreamPlaybackMode newMode,
                                                    OutputRoute targetRoute) {
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);

    if (newMode == StreamPlaybackMode::IN_CALL_MIX) {
        if (mVoiceMixOwned && !mAlsaDeviceProxies.empty()) {
            mPlaybackMode = StreamPlaybackMode::IN_CALL_MIX;
            publishHwStateLocked();
            return ::android::OK;
        }
        if (!mAlsaDeviceProxies.empty() || mActiveOutputRoute != OutputRoute::NONE ||
            mVoiceMixOwned) {
            closeOutputHardwareLocked(/*disableRouterRoute=*/true);
        }
        return openVoiceMixHardwareLocked();
    }

    if (newMode != StreamPlaybackMode::HARDWARE) {
        if (!mAlsaDeviceProxies.empty() || mActiveOutputRoute != OutputRoute::NONE ||
            mVoiceMixOwned) {
            closeOutputHardwareLocked(/*disableRouterRoute=*/true);
        }
        if (mPlaybackMode != newMode) {
            LOG(INFO) << "Stream role=" << toString(mRole)
                      << " entering mode=" << toString(newMode)
                      << " (rate=" << mSampleRate << ", fmt=" << toString(mLogicalFormat) << ")";
            mPaceResetRequested.store(true, std::memory_order_release);
        }
        mPlaybackMode = newMode;
        mOverlayLogActive = false;
        publishHwStateLocked();
        return ::android::OK;
    }

    if (mVoiceMixOwned) {
        closeOutputHardwareLocked(/*disableRouterRoute=*/false);
    }

    mPlaybackMode = StreamPlaybackMode::HARDWARE;
    mPaceResetRequested.store(true, std::memory_order_release);
    if (targetRoute == OutputRoute::NONE) {
        targetRoute = defaultOutputRoute();
    }

    // Already open on the exact target route? Keep streaming seamlessly.
    if (!mAlsaDeviceProxies.empty() && mActiveOutputRoute == targetRoute) {
        publishHwStateLocked();
        return ::android::OK;
    }

    const bool wasOpen = !mAlsaDeviceProxies.empty();
    const OutputRoute oldRoute = mActiveOutputRoute;
    const int oldPcm = pcmDeviceForOutputRoute(oldRoute);
    const int newPcm = pcmDeviceForOutputRoute(targetRoute);
    const bool switchingPcm = wasOpen && (oldPcm != newPcm);

    // If switching between hw:0,0 routes (e.g. SPEAKER <-> EARPIECE <-> HEADPHONE_WM8998)
    // and HW rate/format already match 48 kHz S16_LE, just flip the mixer route without reopen.
    if (wasOpen && !switchingPcm && oldPcm == M86AudioRouter::kPrimaryPcmDevice &&
        mActiveHwRate == kFallbackHwRateHz && mActiveHwFormat == PCM_FORMAT_S16_LE) {
        LOG(INFO) << "Hot-switching hw:0,0 route (role=" << toString(mRole)
                  << "): " << toString(oldRoute) << " -> " << toString(targetRoute);
        if (!mRouter->enableOutputRoute(targetRoute)) {
            LOG(ERROR) << "Failed to switch output route to " << toString(targetRoute)
                       << "; closing open hw:0,0 proxy and re-arming route reconcile";
            closeOutputHardwareLocked(/*disableRouterRoute=*/true);
            mRouteDirty.store(true, std::memory_order_release);
            return ::android::NO_INIT;
        }
        mActiveOutputRoute = targetRoute;
        publishHwStateLocked();
        return ::android::OK;
    }

    if (wasOpen || oldRoute != OutputRoute::NONE) {
        LOG(INFO) << "Hot-switching playback route (role=" << toString(mRole)
                  << "): " << toString(oldRoute) << " -> " << toString(targetRoute)
                  << " (switchingPcm=" << switchingPcm << ")";
        closeOutputHardwareLocked(/*disableRouterRoute=*/true);
        if (switchingPcm) {
            std::this_thread::sleep_for(kHifiSwitchSettleDelay);
        }
    }

    return openOutputHardwareLocked(targetRoute);
}

void M86Stream::closeOutputHardwareLocked(bool disableRouterRoute) {
    if (mVoiceMixOwned) {
        // hw:0,4 shares ES705 Port A with the active cellular voice route; close ONLY the PCM
        // substream and never touch WM8998/ES705 router controls.
        mAlsaDeviceProxies.clear();
        mVoiceMixOwned = false;
        mActiveOutputRoute = OutputRoute::NONE;
        mActiveHwRate = kFallbackHwRateHz;
        mActiveHwFormat = PCM_FORMAT_S16_LE;
        mOverlayLogActive = false;
        publishHwStateLocked();
        return;
    }
    if (mHifiRouterActive) {
        mRouter->setStreamHifiActive(mRole, false);
        mHifiRouterActive = false;
    }
    if (mDirectRouterOwned) {
        mRouter->setDirectOutputActive(false);
        mDirectRouterOwned = false;
    }

    if (mAlsaDeviceProxies.empty() && mActiveOutputRoute == OutputRoute::NONE) {
        mActiveHwRate = kFallbackHwRateHz;
        mActiveHwFormat = PCM_FORMAT_S16_LE;
        publishHwStateLocked();
        return;
    }

    const OutputRoute prevRoute = mActiveOutputRoute;
    if (!mAlsaDeviceProxies.empty()) {
        if (prevRoute == OutputRoute::HEADPHONE_HIFI) {
            // Close hw:0,1 BEFORE restoring Headphone Path so es9018k2m_dai_shutdown
            // soft-mutes and powers down ES9018K2M + OPA1612 pop-free.
            mAlsaDeviceProxies.clear();
            if (disableRouterRoute) {
                mRouter->disableOutputRoute(prevRoute);
            }
        } else {
            if (disableRouterRoute && prevRoute != OutputRoute::NONE) {
                mRouter->disableOutputRoute(prevRoute);
            }
            mAlsaDeviceProxies.clear();
        }
    } else if (disableRouterRoute && prevRoute != OutputRoute::NONE) {
        mRouter->disableOutputRoute(prevRoute);
    }

    mActiveOutputRoute = OutputRoute::NONE;
    mActiveHwRate = kFallbackHwRateHz;
    mActiveHwFormat = PCM_FORMAT_S16_LE;
    mOverlayLogActive = false;
    publishHwStateLocked();
}

::android::status_t M86Stream::openOutputHardwareLocked(OutputRoute targetRoute) {
    if (mRole == OutputStreamRole::DIRECT_PCM) {
        mRouter->setDirectOutputActive(true);
        mDirectRouterOwned = true;
    }

    const int pcmDev = pcmDeviceForOutputRoute(targetRoute);
    // Keep HEADPHONE_HIFI (hw:0,1) enabling route/gain/filter BEFORE pcm_open for pop-free
    // ES9018K2M DAC ramp; for hw:0,0 open/prepare PCM FIRST so hw_params(48 kHz) updates
    // WM8998 SAMPLE_RATE_1 before DAPM powers up Speaker DSP / AIF3 (avoids Mixer dropped sample).
    const bool enableBeforeOpen = (pcmDev == M86AudioRouter::kHifiPcmDevice);

    if (enableBeforeOpen && !mRouter->enableOutputRoute(targetRoute)) {
        LOG(ERROR) << "Failed to enable output route " << toString(targetRoute)
                   << " for role=" << toString(mRole);
        if (mDirectRouterOwned) {
            mRouter->setDirectOutputActive(false);
            mDirectRouterOwned = false;
        }
        publishHwStateLocked();
        return ::android::NO_INIT;
    }

    struct pcm_config hwCfg{};
    if (pcmDev == M86AudioRouter::kHifiPcmDevice) {
        // hw:0,1 (I2S0 -> ES9018K2M): native sample rate 44.1..192 kHz, S16_LE or S24_LE.
        hwCfg.channels = 2;
        hwCfg.rate = static_cast<unsigned int>(std::max(1, mSampleRate));
        hwCfg.format = (mLogicalFormat == M86PcmFormat::PCM_16_BIT) ? PCM_FORMAT_S16_LE
                                                                    : PCM_FORMAT_S24_LE;
    } else {
        // hw:0,0 (I2S1 -> ES705 -> WM8998): ALWAYS 48000 Hz, S16_LE, 2 ch to satisfy
        // ES705 .symmetric_rate=1 and arizona_startup 48 kHz family constraint.
        hwCfg.channels = 2;
        hwCfg.rate = kFallbackHwRateHz;
        hwCfg.format = PCM_FORMAT_S16_LE;
    }

    const uint32_t periodSize = hardwarePeriodSizeForRate(hwCfg.rate);
    const uint32_t periodCount = (mRole == OutputStreamRole::PRIMARY) ? kHwPeriodCount : 6u;
    const size_t hwBufferFrames = static_cast<size_t>(periodSize) * periodCount;

    const alsa::DeviceProfile profile{
            .card = M86AudioRouter::kAlsaCard,
            .device = pcmDev,
            .direction = PCM_OUT,
            .isExternal = false,
    };

    alsa::DeviceProxy proxy = alsa::openProxyForAttachedDevice(profile, &hwCfg, hwBufferFrames);
    if (proxy.get() == nullptr) {
        LOG(ERROR) << "Failed to open playback PCM hw:0," << pcmDev << " for route "
                   << toString(targetRoute) << " (role=" << toString(mRole)
                   << ", hwRate=" << hwCfg.rate << ", hwFmt=" << hwCfg.format << ")";
        if (mHifiRouterActive) {
            mRouter->setStreamHifiActive(mRole, false);
            mHifiRouterActive = false;
        }
        if (mDirectRouterOwned) {
            mRouter->setDirectOutputActive(false);
            mDirectRouterOwned = false;
        }
        if (enableBeforeOpen) {
            mRouter->disableOutputRoute(targetRoute);
        }
        mActiveOutputRoute = OutputRoute::NONE;
        publishHwStateLocked();
        return ::android::NO_INIT;
    }

    const uint32_t negotiatedRate = proxy_get_sample_rate(proxy.get());
    if (negotiatedRate != 0 && negotiatedRate != hwCfg.rate) {
        LOG(WARNING) << "ALSA hw:0," << pcmDev << " negotiated sample rate " << negotiatedRate
                     << " Hz != requested " << hwCfg.rate << " Hz (route=" << toString(targetRoute)
                     << ", role=" << toString(mRole) << ")";
        if (pcmDev == M86AudioRouter::kPrimaryPcmDevice && negotiatedRate != kFallbackHwRateHz) {
            LOG(ERROR) << "Rejecting unexpected hw:0,0 sample rate " << negotiatedRate
                       << " Hz (expected " << kFallbackHwRateHz << " Hz)";
            if (mDirectRouterOwned) {
                mRouter->setDirectOutputActive(false);
                mDirectRouterOwned = false;
            }
            mActiveOutputRoute = OutputRoute::NONE;
            publishHwStateLocked();
            return ::android::NO_INIT;
        }
    }
    const uint32_t activeHwRate = (negotiatedRate != 0) ? negotiatedRate : hwCfg.rate;

    if (!enableBeforeOpen && !mRouter->enableOutputRoute(targetRoute)) {
        LOG(ERROR) << "Failed to enable output route " << toString(targetRoute)
                   << " for role=" << toString(mRole);
        if (mDirectRouterOwned) {
            mRouter->setDirectOutputActive(false);
            mDirectRouterOwned = false;
        }
        mActiveOutputRoute = OutputRoute::NONE;
        publishHwStateLocked();
        return ::android::NO_INIT;
    }

    mAlsaDeviceProxies.clear();
    mAlsaDeviceProxies.push_back(std::move(proxy));
    mActiveOutputRoute = targetRoute;
    mActiveHwRate = activeHwRate;
    mActiveHwFormat = hwCfg.format;
    mOverlayLogActive = false;

    if (pcmDev == M86AudioRouter::kPrimaryPcmDevice) {
        mFallbackResampler.configure(static_cast<uint32_t>(std::max(1, mSampleRate)),
                                     mLogicalFormat, mChannelCount, mActiveHwRate);
    }

    const bool hifiActive = (targetRoute == OutputRoute::HEADPHONE_HIFI);
    mRouter->setStreamHifiActive(mRole, hifiActive);
    mHifiRouterActive = hifiActive;
    publishHwStateLocked();

    LOG(INFO) << "Playback started on route " << toString(targetRoute) << " (hw:0," << pcmDev
              << ", role=" << toString(mRole)
              << ", direct=" << (mRole == OutputStreamRole::DIRECT_PCM ? 1 : 0)
              << ", rate=" << mSampleRate << ", hwRate=" << mActiveHwRate
              << ", fmt=" << toString(mLogicalFormat)
              << ", hwFmt=" << (mActiveHwFormat == PCM_FORMAT_S24_LE ? "S24_LE" : "S16_LE")
              << ", period=" << periodSize << "x" << periodCount << ")";
    return ::android::OK;
}

::android::status_t M86Stream::openVoiceMixHardwareLocked() {
    struct pcm_config hwCfg{};
    hwCfg.channels = 2;
    hwCfg.rate = M86AudioRouter::kVoiceMixRateHz;
    hwCfg.format = PCM_FORMAT_S16_LE;

    const size_t hwBufferFrames =
            static_cast<size_t>(M86AudioRouter::kVoiceMixPeriodSize) * kHwPeriodCount;
    const alsa::DeviceProfile profile{
            .card = M86AudioRouter::kAlsaCard,
            .device = M86AudioRouter::kVoiceMixPcmDevice,
            .direction = PCM_OUT,
            .isExternal = false,
    };

    alsa::DeviceProxy proxy = alsa::openProxyForAttachedDevice(profile, &hwCfg, hwBufferFrames);
    if (proxy.get() == nullptr) {
        LOG(WARNING) << "Failed to open in-call AP tone mix PCM hw:0,"
                     << M86AudioRouter::kVoiceMixPcmDevice
                     << "; falling back to SILENT_PREEMPT";
        mPlaybackMode = StreamPlaybackMode::SILENT_PREEMPT;
        mVoiceMixOwned = false;
        mActiveOutputRoute = OutputRoute::NONE;
        mActiveHwRate = kFallbackHwRateHz;
        mActiveHwFormat = PCM_FORMAT_S16_LE;
        mPaceResetRequested.store(true, std::memory_order_release);
        publishHwStateLocked();
        return ::android::OK;
    }

    const uint32_t negotiatedRate = proxy_get_sample_rate(proxy.get());
    if (negotiatedRate != 0 && negotiatedRate != M86AudioRouter::kVoiceMixRateHz) {
        LOG(WARNING) << "ALSA hw:0," << M86AudioRouter::kVoiceMixPcmDevice
                     << " negotiated voice mix sample rate " << negotiatedRate
                     << " Hz != requested " << M86AudioRouter::kVoiceMixRateHz << " Hz";
    }
    const uint32_t activeHwRate =
            (negotiatedRate != 0) ? negotiatedRate : M86AudioRouter::kVoiceMixRateHz;

    mAlsaDeviceProxies.clear();
    mAlsaDeviceProxies.push_back(std::move(proxy));
    mVoiceMixOwned = true;
    mActiveOutputRoute = OutputRoute::NONE;
    mActiveHwRate = activeHwRate;
    mActiveHwFormat = hwCfg.format;
    mOverlayLogActive = false;
    mPlaybackMode = StreamPlaybackMode::IN_CALL_MIX;
    mPaceResetRequested.store(true, std::memory_order_release);
    mFallbackResampler.configure(static_cast<uint32_t>(std::max(1, mSampleRate)), mLogicalFormat,
                                 mChannelCount, mActiveHwRate);
    publishHwStateLocked();

    LOG(INFO) << "In-call AP tone mix started on hw:0," << M86AudioRouter::kVoiceMixPcmDevice
              << " (role=" << toString(mRole) << ", inRate=" << mSampleRate
              << " -> hwRate=" << mActiveHwRate << ", fmt=" << toString(mLogicalFormat)
              << ", period=" << M86AudioRouter::kVoiceMixPeriodSize << "x" << kHwPeriodCount << ")";
    return ::android::OK;
}

::android::status_t M86Stream::stopHardware(bool /*isShutdown*/) {
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    closeOutputHardwareLocked(/*disableRouterRoute=*/true);
    mPlaybackMode = StreamPlaybackMode::HARDWARE;
    mPaceResetRequested.store(true, std::memory_order_release);
    publishHwStateLocked();
    return ::android::OK;
}

std::vector<alsa::DeviceProfile> M86Stream::getDeviceProfiles() {
    int pcmDevice = M86AudioRouter::kPrimaryPcmDevice;
    if (!mIsInput) {
        // Only invoked for input paths via StreamAlsa::start(); kept coherent defensively.
        pcmDevice = M86AudioRouter::kPrimaryPcmDevice;
    }
    return {alsa::DeviceProfile{
            .card = M86AudioRouter::kAlsaCard,
            .device = pcmDevice,
            .direction = mIsInput ? PCM_IN : PCM_OUT,
            .isExternal = false,
    }};
}

::android::status_t M86Stream::startInputLocked() {
    // Re-check under mStreamIoLock to close the TOCTOU window against setVoiceCallActive(true)
    // calling yieldInputHardwareForVoiceCall() before opening hw:0,2.
    if (mArbiter != nullptr && mArbiter->isVoiceCallActive()) {
        mPaceResetRequested.store(true, std::memory_order_release);
        return ::android::OK;
    }
    InputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredInputRoute;
        mRouteDirty.store(false, std::memory_order_release);
    }
    if (target == InputRoute::NONE) {
        target = InputRoute::MAIN_MIC;
    }
    if (!mAlsaDeviceProxies.empty() && target != mActiveInputRoute) {
        return reopenInputForRouteChangeLocked();
    }
    if (!mRouter->enableInputRoute(target)) {
        LOG(ERROR) << "Failed to enable input route " << toString(target);
        mActiveInputRoute = InputRoute::NONE;
        return ::android::NO_INIT;
    }
    mActiveInputRoute = target;
    ::android::status_t status = StreamAlsa::start();
    if (status != ::android::OK) {
        LOG(ERROR) << "Failed to open capture PCM hw:0,0 for route " << toString(target) << ": "
                   << status;
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
    }
    return status;
}

::android::status_t M86Stream::reopenInputForRouteChangeLocked() {
    if (mArbiter != nullptr && mArbiter->isVoiceCallActive()) {
        mPaceResetRequested.store(true, std::memory_order_release);
        return ::android::OK;
    }
    InputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredInputRoute;
    }
    if (target == InputRoute::NONE) {
        target = InputRoute::MAIN_MIC;
    }
    if (target == mActiveInputRoute && !mAlsaDeviceProxies.empty()) {
        return ::android::OK;
    }

    const bool crossingPdmBoundary = (isPdmInputRoute(mActiveInputRoute) != isPdmInputRoute(target));
    if (!crossingPdmBoundary && !mAlsaDeviceProxies.empty()) {
        if (!mRouter->enableInputRoute(target)) {
            LOG(ERROR) << "Failed to switch input route to " << toString(target);
            return ::android::NO_INIT;
        }
        mActiveInputRoute = target;
        return ::android::OK;
    }

    // Crossing between built-in ES705 PDM capture and analog DHWPT headset mic requires
    // closing and reopening hw:0,0 so ES705 route and clocks reconfigure cleanly.
    LOG(INFO) << "Hot-switching capture across PDM/DHWPT boundary: " << toString(mActiveInputRoute)
              << " -> " << toString(target);
    StreamAlsa::shutdown();
    mRouter->disableInputRoute();
    mActiveInputRoute = InputRoute::NONE;
    return startInputLocked();
}

::android::status_t M86Stream::start() {
    if (mIsInput) {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        return startInputLocked();
    }
    ensureAudioWorkerRealtime(mRole);
    return mArbiter->reconcileAndStart(this);
}

::android::status_t M86Stream::transferOutputHardwareLocked(void* buffer, size_t frameCount,
                                                            size_t* actualFrameCount,
                                                            int32_t* latencyMs) {
    if (mAlsaDeviceProxies.empty()) {
        *actualFrameCount = 0;
        *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
        return ::android::NO_INIT;
    }

    alsa_device_proxy* proxy = mAlsaDeviceProxies[0].get();
    const float gain = mGain.load(std::memory_order_relaxed);
    const bool applySwGain = (std::abs(gain - 1.0f) >= 1e-6f);
    const uint8_t* srcBytes = static_cast<const uint8_t*>(buffer);
    const size_t srcFrameBytes = bytesPerFrame(mLogicalFormat, mChannelCount);
    bool overlayMixedAny = false;
    bool writeFailed = false;

    const bool isVoiceMix = (mPlaybackMode == StreamPlaybackMode::IN_CALL_MIX && mVoiceMixOwned);
    const int activePcmDev = isVoiceMix ? M86AudioRouter::kVoiceMixPcmDevice
                                        : pcmDeviceForOutputRoute(mActiveOutputRoute);
    auto pcmErrStr = [](const alsa_device_proxy* p) -> const char* {
        return (p != nullptr && p->pcm != nullptr) ? pcm_get_error(p->pcm) : "null";
    };

    const bool isHw0Fallback =
            isVoiceMix ||
            (mActiveOutputRoute != OutputRoute::HEADPHONE_HIFI &&
             (mRole != OutputStreamRole::PRIMARY || mLogicalFormat != M86PcmFormat::PCM_16_BIT ||
              static_cast<uint32_t>(mSampleRate) != kFallbackHwRateHz));

    if (isHw0Fallback) {
        // hw:0,0 (SPEAKER / EARPIECE / HEADPHONE_WM8998) or hw:0,4 (in-call 16 kHz ES705 tone
        // mix): convert/decimate/resample into S16_LE stereo.
        size_t offsetFrames = 0;
        while (offsetFrames < frameCount) {
            const size_t chunk = std::min(kMaxChunkFrames, frameCount - offsetFrames);
            const size_t maxOutFrames = mS16Scratch.size() / 2;
            const size_t outFrames = mFallbackResampler.process(
                    srcBytes + offsetFrames * srcFrameBytes, chunk, mS16Scratch.data(),
                    maxOutFrames);
            if (outFrames > 0) {
                if (mRole == OutputStreamRole::HIFI_96K || mRole == OutputStreamRole::HIFI_192K) {
                    const size_t mixed = mArbiter->overlayMixer().mixActiveOverlaysIntoS16(
                            mRole, mS16Scratch.data(), outFrames, mActiveHwRate);
                    if (mixed > 0) {
                        overlayMixedAny = true;
                    }
                }
                const size_t outBytes = outFrames * 2 * sizeof(int16_t);
                if (applySwGain) {
                    alsa::applyGain(mS16Scratch.data(), gain, outBytes, PCM_FORMAT_S16_LE, 2);
                }
                if (int ret = proxy_write_with_retries(proxy, mS16Scratch.data(), outBytes,
                                                       mReadWriteRetries);
                    ret != 0) {
                    LOG(WARNING) << __func__ << ": hw:0," << activePcmDev
                                 << (isVoiceMix ? " voice mix" : " fallback")
                                 << " write failed (role=" << toString(mRole) << ", ret=" << ret
                                 << ", err='" << pcmErrStr(proxy) << "')";
                    writeFailed = true;
                    break;
                }
            }
            offsetFrames += chunk;
        }
    } else if (mRole == OutputStreamRole::HIFI_96K || mRole == OutputStreamRole::HIFI_192K) {
        // Hi-Res 96/192 kHz mixer on hw:0,1 (ES9018K2M S24_LE) with Option B overlay mixing.
        size_t offsetFrames = 0;
        while (offsetFrames < frameCount) {
            const size_t chunk = std::min(kMaxChunkFrames, frameCount - offsetFrames);
            repackToS24(srcBytes + offsetFrames * srcFrameBytes, mLogicalFormat,
                        chunk * mChannelCount, mS24Scratch.data(), /*clampQ823=*/true);
            const size_t mixed = mArbiter->overlayMixer().mixActiveOverlaysIntoS24(
                    mRole, mS24Scratch.data(), chunk, mActiveHwRate);
            if (mixed > 0) {
                overlayMixedAny = true;
            }
            const size_t outBytes = chunk * 2 * sizeof(int32_t);
            if (applySwGain) {
                alsa::applyGain(mS24Scratch.data(), gain, outBytes, PCM_FORMAT_S24_LE, 2);
            }
            if (int ret = proxy_write_with_retries(proxy, mS24Scratch.data(), outBytes,
                                                   mReadWriteRetries);
                ret != 0) {
                LOG(WARNING) << __func__ << ": hw:0," << activePcmDev
                             << " hifi write failed (role=" << toString(mRole) << ", ret=" << ret
                             << ", err='" << pcmErrStr(proxy) << "')";
                writeFailed = true;
                break;
            }
            offsetFrames += chunk;
        }
    } else if (mActiveHwFormat == PCM_FORMAT_S24_LE &&
               (mRole == OutputStreamRole::PRIMARY ||
                mLogicalFormat != M86PcmFormat::PCM_8_24_BIT)) {
        // PRIMARY (48 kHz PCM_8_24_BIT -> S24_LE with Q8.23 safety clamp) or direct_pcm on
        // hw:0,1 requiring bit-exact format repacking (PCM_FLOAT / 24_BIT_PACKED / 32_BIT ->
        // S24_LE). Neither path mixes overlays.
        const bool clampQ823 = (mRole == OutputStreamRole::PRIMARY);
        size_t offsetFrames = 0;
        while (offsetFrames < frameCount) {
            const size_t chunk = std::min(kMaxChunkFrames, frameCount - offsetFrames);
            repackToS24(srcBytes + offsetFrames * srcFrameBytes, mLogicalFormat,
                        chunk * mChannelCount, mS24Scratch.data(), clampQ823);
            const size_t outBytes = chunk * mChannelCount * sizeof(int32_t);
            if (applySwGain) {
                alsa::applyGain(mS24Scratch.data(), gain, outBytes, PCM_FORMAT_S24_LE,
                                static_cast<int>(mChannelCount));
            }
            if (int ret = proxy_write_with_retries(proxy, mS24Scratch.data(), outBytes,
                                                   mReadWriteRetries);
                ret != 0) {
                LOG(WARNING) << __func__ << ": hw:0," << activePcmDev
                             << " repack write failed (role=" << toString(mRole) << ", ret=" << ret
                             << ", err='" << pcmErrStr(proxy) << "')";
                writeFailed = true;
                break;
            }
            offsetFrames += chunk;
        }
    } else {
        // Direct pass-through (primary 48k S16_LE, or direct_pcm S16_LE / PCM_8_24_BIT on hw:0,1).
        const size_t bytesToTransfer = frameCount * mFrameSizeBytes;
        if (applySwGain) {
            alsa::applyGain(buffer, gain, bytesToTransfer, mActiveHwFormat,
                            static_cast<int>(mChannelCount));
        }
        if (int ret = proxy_write_with_retries(proxy, buffer, bytesToTransfer, mReadWriteRetries);
            ret != 0) {
            LOG(WARNING) << __func__ << ": hw:0," << activePcmDev
                         << " write failed (role=" << toString(mRole) << ", ret=" << ret
                         << ", err='" << pcmErrStr(proxy) << "')";
            writeFailed = true;
        }
    }

    if (writeFailed) {
        if (isVoiceMix) {
            LOG(WARNING) << "Closing wedged hw:0," << M86AudioRouter::kVoiceMixPcmDevice
                         << " voice mix proxy; falling back to SILENT_PREEMPT and requesting "
                            "reconcile";
            closeOutputHardwareLocked(/*disableRouterRoute=*/false);
            mPlaybackMode = StreamPlaybackMode::SILENT_PREEMPT;
            mPaceResetRequested.store(true, std::memory_order_release);
            publishHwStateLocked();
            requestReconcile();
        } else {
            LOG(WARNING) << "Closing wedged hw:0," << activePcmDev
                         << " playback proxy (role=" << toString(mRole)
                         << ") and requesting reconcile";
            closeOutputHardwareLocked(/*disableRouterRoute=*/true);
            mPaceResetRequested.store(true, std::memory_order_release);
            requestReconcile();
        }
        return ::android::DEAD_OBJECT;
    }

    if (overlayMixedAny != mOverlayLogActive) {
        mOverlayLogActive = overlayMixedAny;
        LOG(INFO) << "Option B overlay mixer " << (overlayMixedAny ? "ACTIVE" : "idle")
                  << " on role=" << toString(mRole) << " (hwRate=" << mActiveHwRate
                  << ", hwFmt=" << (mActiveHwFormat == PCM_FORMAT_S24_LE ? "S24_LE" : "S16_LE")
                  << ")";
    }

    unsigned maxLatency = proxy_get_latency(proxy);
    maxLatency = std::min(maxLatency, static_cast<unsigned>(std::numeric_limits<int32_t>::max()));
    *actualFrameCount = frameCount;
    *latencyMs = static_cast<int32_t>(maxLatency);
    return ::android::OK;
}

void M86Stream::paceNonHardwareTransfer(size_t frameCount, bool isOverlay,
                                        size_t bufferedAfterPush) {
    const uint64_t rate = static_cast<uint64_t>(std::max(1, mSampleRate));
    const auto frameDur = std::chrono::microseconds(
            std::clamp<uint64_t>((frameCount * 1000000ULL) / rate, 1000ULL, 40000ULL));
    const auto now = std::chrono::steady_clock::now();

    if (mPaceResetRequested.exchange(false, std::memory_order_acq_rel)) {
        mPaceInitialized = false;
    }
    if (!mPaceInitialized || now > mNextPaceDeadline + std::chrono::milliseconds(60)) {
        mPaceInitialized = true;
        // For overlay streams, emit the very first chunk without sleeping so the active Hi-Res
        // consumer immediately has a ~20 ms jitter cushion (zero initial underrun).
        mNextPaceDeadline = isOverlay ? now : (now + frameDur);
    } else {
        mNextPaceDeadline += frameDur;
        if (isOverlay) {
            // Gentle soft PLL locking producer pace to the hardware DAC crystal clock.
            const size_t lowWater = static_cast<size_t>(rate / 80);   // ~12.5 ms
            const size_t highWater = static_cast<size_t>(rate / 16);  // ~62.5 ms
            if (bufferedAfterPush > highWater) {
                mNextPaceDeadline += std::chrono::milliseconds(2);
            } else if (bufferedAfterPush < lowWater) {
                mNextPaceDeadline -= std::chrono::milliseconds(1);
            }
        }
    }

    if (mNextPaceDeadline > now) {
        std::this_thread::sleep_until(mNextPaceDeadline);
    }
}

::android::status_t M86Stream::transfer(void* buffer, size_t frameCount, size_t* actualFrameCount,
                                        int32_t* latencyMs) {
    if (mIsInput) {
        {
            std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
            if (mArbiter != nullptr && mArbiter->isVoiceCallActive()) {
                if (!mAlsaDeviceProxies.empty() || mActiveInputRoute != InputRoute::NONE) {
                    StreamAlsa::shutdown();
                    mRouter->disableInputRoute();
                    mActiveInputRoute = InputRoute::NONE;
                }
            } else {
                if (mRouteDirty.exchange(false, std::memory_order_acq_rel)) {
                    if (::android::status_t status = reopenInputForRouteChangeLocked();
                        status != ::android::OK) {
                        *actualFrameCount = 0;
                        *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
                        return status;
                    }
                }
                if (mAlsaDeviceProxies.empty()) {
                    if (::android::status_t status = startInputLocked(); status != ::android::OK) {
                        *actualFrameCount = 0;
                        *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
                        return status;
                    }
                }
                if (!mAlsaDeviceProxies.empty()) {
                    return StreamAlsa::transfer(buffer, frameCount, actualFrameCount, latencyMs);
                }
            }
        }
        if (buffer != nullptr && frameCount > 0) {
            std::memset(buffer, 0, frameCount * mFrameSizeBytes);
        }
        paceNonHardwareTransfer(frameCount, /*isOverlay=*/false, 0);
        *actualFrameCount = frameCount;
        *latencyMs = kNonHwPacedLatencyMs;
        return ::android::OK;
    }

    // Output path: reconcile outside mStreamIoLock whenever route or arbitration state changed.
    ensureAudioWorkerRealtime(mRole);
    if (mRouteDirty.load(std::memory_order_acquire) ||
        mNeedsReconcile.load(std::memory_order_acquire)) {
        if (::android::status_t status = mArbiter->reconcileAndStart(this);
            status != ::android::OK) {
            *actualFrameCount = 0;
            *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
            return status;
        }
    }

    StreamPlaybackMode mode = StreamPlaybackMode::HARDWARE;
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool needsOpen = false;
        bool writeFailed = false;
        {
            std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
            mode = mPlaybackMode;
            if (mode == StreamPlaybackMode::HARDWARE || mode == StreamPlaybackMode::IN_CALL_MIX) {
                if (!mAlsaDeviceProxies.empty()) {
                    ::android::status_t status = transferOutputHardwareLocked(
                            buffer, frameCount, actualFrameCount, latencyMs);
                    if (status == ::android::OK) {
                        return ::android::OK;
                    }
                    // Wedged PCM proxy has been closed and reconcile requested; pace cleanly
                    // outside mStreamIoLock so arbitration/voice teardown never stalls.
                    writeFailed = true;
                    mode = StreamPlaybackMode::SILENT_PREEMPT;
                } else {
                    needsOpen = true;
                }
            }
        }
        if (writeFailed || !needsOpen) {
            break;
        }
        if (::android::status_t status = mArbiter->reconcileAndStart(this);
            status != ::android::OK) {
            *actualFrameCount = 0;
            *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
            return status;
        }
    }

    // Non-hardware modes (OVERLAY_MIX or SILENT_PREEMPT): push/pace completely outside
    // mStreamIoLock and mTransitionLock so arbitration transitions never stall.
    if (mode == StreamPlaybackMode::OVERLAY_MIX) {
        const size_t buffered = mArbiter->overlayMixer().pushOverlay(
                mRole, buffer, mLogicalFormat, frameCount, mChannelCount);
        paceNonHardwareTransfer(frameCount, /*isOverlay=*/true, buffered);
        *actualFrameCount = frameCount;
        *latencyMs = kNonHwPacedLatencyMs;
        return ::android::OK;
    }

    // SILENT_PREEMPT (or transient post-yield before next reconcile): pace silently.
    paceNonHardwareTransfer(frameCount, /*isOverlay=*/false, 0);
    *actualFrameCount = frameCount;
    *latencyMs = kNonHwPacedLatencyMs;
    return ::android::OK;
}

::android::status_t M86Stream::refinePosition(StreamDescriptor::Position* position) {
    if (position == nullptr) {
        return ::android::BAD_VALUE;
    }
    if (mIsInput) {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        if (mAlsaDeviceProxies.empty()) {
            return ::android::OK;
        }
        return StreamAlsa::refinePosition(position);
    }

    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    if (mPlaybackMode != StreamPlaybackMode::HARDWARE || mAlsaDeviceProxies.empty()) {
        // Preempted / overlay-mixed stream: keep StreamCommonImpl's logical frame count.
        return ::android::OK;
    }

    const uint32_t logicalRate = static_cast<uint32_t>(std::max(1, mSampleRate));
    if (mActiveHwRate == logicalRate) {
        return StreamAlsa::refinePosition(position);
    }

    // Hi-Fi OFF 48 kHz hw:0,0 fallback: convert logical frames <-> 48 kHz hardware frames
    // so kernel ring-buffer latency and timestamps stay accurate at the logical stream rate.
    const int64_t hwTransferred =
            scaleHwFramesToLogical(position->frames, logicalRate, mActiveHwRate);
    alsa::resetTransferredFrames(mAlsaDeviceProxies[0],
                                 static_cast<uint64_t>(std::max<int64_t>(0, hwTransferred)));
    uint64_t hwFrames = 0;
    struct timespec timestamp{};
    if (int ret = proxy_get_presentation_position(mAlsaDeviceProxies[0].get(), &hwFrames,
                                                  &timestamp);
        ret == 0) {
        if (hwFrames > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            hwFrames -= static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        }
        position->frames =
                scaleHwFramesToLogical(static_cast<int64_t>(hwFrames), mActiveHwRate, logicalRate);
        position->timeNs = static_cast<int64_t>(timestamp.tv_sec) * 1000000000LL +
                           static_cast<int64_t>(timestamp.tv_nsec);
        return ::android::OK;
    } else {
        LOG(WARNING) << __func__ << ": failed to retrieve fallback presentation position: " << ret;
        return ::android::INVALID_OPERATION;
    }
}

::android::status_t M86Stream::standby() {
    if (mIsInput) {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        ::android::status_t status = StreamAlsa::standby();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return status;
    }
    return mArbiter->deactivateAndReconcile(this, /*isShutdown=*/false);
}

void M86Stream::shutdown() {
    if (mIsInput) {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        StreamAlsa::shutdown();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return;
    }
    mArbiter->deactivateAndReconcile(this, /*isShutdown=*/true);
}

M86StreamIn::M86StreamIn(StreamContext&& context, const SinkMetadata& sinkMetadata,
                         const std::vector<MicrophoneInfo>& microphones,
                         std::shared_ptr<M86AudioRouter> router,
                         std::shared_ptr<M86StreamArbiter> arbiter)
    : StreamIn(std::move(context), microphones),
      M86Stream(&mContextInstance, sinkMetadata, std::move(router), std::move(arbiter)) {}

M86StreamOut::M86StreamOut(StreamContext&& context, const SourceMetadata& sourceMetadata,
                           const std::optional<AudioOffloadInfo>& offloadInfo,
                           std::shared_ptr<M86AudioRouter> router,
                           std::shared_ptr<M86StreamArbiter> arbiter, OutputStreamRole role)
    : StreamOut(std::move(context), offloadInfo),
      M86Stream(&mContextInstance, sourceMetadata, router, std::move(arbiter), role),
      mOutRouter(std::move(router)),
      mIsDirectOut(role == OutputStreamRole::DIRECT_PCM),
      mOutChannelCount(std::max<size_t>(1, getChannelCount(mContextInstance.getChannelLayout()))),
      mHwVolumes(mOutChannelCount, static_cast<float>(StreamOut::HW_VOLUME_MAX)) {
    if (mIsDirectOut) {
        // Reset router's cached direct HW volume to full scale for the new stream lifetime
        // without disturbing any currently active non-direct stream (mDirectOutputActive == false).
        const float maxVol = static_cast<float>(StreamOut::HW_VOLUME_MAX);
        mOutRouter->setDirectHwVolume(maxVol, maxVol);
    }
}

ndk::ScopedAStatus M86StreamOut::getHwVolume(std::vector<float>* _aidl_return) {
    if (!mIsDirectOut) {
        return StreamOut::getHwVolume(_aidl_return);
    }
    if (_aidl_return == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::lock_guard<std::mutex> guard(mHwVolumeLock);
    *_aidl_return = mHwVolumes;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86StreamOut::setHwVolume(const std::vector<float>& in_channelVolumes) {
    if (!mIsDirectOut) {
        return StreamOut::setHwVolume(in_channelVolumes);
    }
    if (in_channelVolumes.size() != mOutChannelCount) {
        LOG(ERROR) << __func__ << ": channel count mismatch (" << in_channelVolumes.size()
                   << " != " << mOutChannelCount << ")";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const float minVol = static_cast<float>(StreamOut::HW_VOLUME_MIN);
    const float maxVol = static_cast<float>(StreamOut::HW_VOLUME_MAX);
    for (float v : in_channelVolumes) {
        if (!std::isfinite(v) || v < minVol || v > maxVol) {
            LOG(ERROR) << __func__ << ": invalid volume " << v;
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }

    const float volL = in_channelVolumes[0];
    const float volR = in_channelVolumes.size() > 1 ? in_channelVolumes[1] : volL;
    {
        std::lock_guard<std::mutex> guard(mHwVolumeLock);
        mHwVolumes = in_channelVolumes;
    }
    mOutRouter->setDirectHwVolume(volL, volR);
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::audio::core::m86
