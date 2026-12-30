/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <android-base/thread_annotations.h>

#include "M86AudioDeviceRouting.h"
#include "M86AudioDsp.h"
#include "M86AudioRouter.h"
#include "core-impl/StreamAlsa.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86Stream;
class M86StreamIn;
class M86StreamOut;

// Coordinates single-substream ALSA PCM ownership (hw:0,1 and hw:0,0), Option B HAL overlay
// mixing across all active output streams (PRIMARY, HIFI_96K, HIFI_192K, DIRECT_PCM), and
// cellular voice call preemption (closing hw:0,0 before hw:0,2 takes shared wm8998-aif1).
//
// Strict global lock hierarchy (deadlock-free by construction):
//   M86StreamArbiter::mTransitionLock
//     -> M86Stream::mStreamIoLock
//     -> M86Stream::mRouteLock
//     -> M86AudioRouter::mLock
//     -> M86OverlayChannel::mLock
//
// Steady-state transfer() NEVER acquires mTransitionLock.
class M86StreamArbiter {
  public:
    explicit M86StreamArbiter(std::shared_ptr<M86AudioRouter> router);

    void registerOutputStream(OutputStreamRole role, const std::shared_ptr<M86StreamOut>& stream);
    void registerInputStream(const std::shared_ptr<M86StreamIn>& stream);
    void unregisterInputStream(const M86Stream* stream);
    void notifyAllHifiConfigChanged();
    void notifyTrackMetadataChanged(const M86Stream* caller);

    // Coordinates cellular voice call entry/exit:
    // - true: yields all hw:0,0 & hw:0,1 streams (output + input) BEFORE hw:0,2 opens.
    // - false: releases preemption and wakes active streams to reclaim hardware.
    void setVoiceCallActive(bool active);
    // Enables/disables PRIMARY in-call tone mixing over hw:0,4 (ES705 Port A 16 kHz):
    // - true: called AFTER hw:0,2 voice call is open and ES705 Preset #502 is active.
    // - false: closes hw:0,4 immediately BEFORE hw:0,2 tears down (keeps mVoiceCallActive=true).
    void setVoiceMixReady(bool ready);
    bool isVoiceCallActive() const { return mVoiceCallActive.load(std::memory_order_acquire); }
    OutputRoute peekPrimaryDesiredRoute() const;

    // Called from M86Stream output worker threads (never holding mStreamIoLock).
    ::android::status_t reconcileAndStart(M86Stream* caller);
    ::android::status_t deactivateAndReconcile(M86Stream* caller, bool isShutdown);

    M86OverlayMixer& overlayMixer() { return mOverlayMixer; }

  private:
    struct Slot {
        std::weak_ptr<M86StreamOut> stream;
        const M86Stream* owner = nullptr;
        bool active = false;
    };

    std::shared_ptr<M86AudioRouter> mRouter;
    M86OverlayMixer mOverlayMixer;

    mutable std::mutex mTransitionLock;
    std::array<Slot, kOutputStreamRoleCount> mSlots GUARDED_BY(mTransitionLock);
    std::weak_ptr<M86StreamIn> mInputStream GUARDED_BY(mTransitionLock);
    const M86Stream* mInputOwner GUARDED_BY(mTransitionLock) = nullptr;
    std::atomic<bool> mVoiceCallActive{false};
    std::atomic<bool> mVoiceMixReady{false};
};

class M86Stream : public StreamAlsa {
  public:
    M86Stream(StreamContext* context, const Metadata& metadata,
              std::shared_ptr<M86AudioRouter> router,
              std::shared_ptr<M86StreamArbiter> arbiter = nullptr,
              OutputStreamRole role = OutputStreamRole::PRIMARY);
    ~M86Stream() override;

    // Methods of 'DriverInterface' (called on the audio worker thread).
    ::android::status_t standby() override;
    ::android::status_t start() override;
    ::android::status_t transfer(void* buffer, size_t frameCount, size_t* actualFrameCount,
                                 int32_t* latencyMs) override;
    ::android::status_t refinePosition(StreamDescriptor::Position* position) override;
    void shutdown() override;

    // Overridden methods of 'StreamCommonImpl' (called on Binder threads).
    ndk::ScopedAStatus setConnectedDevices(const ConnectedDevices& devices) override;
    ndk::ScopedAStatus updateMetadataCommon(const Metadata& metadata) override;

    // Called by M86StreamArbiter when Hi-Fi enable toggles at runtime.
    void notifyHifiConfigChanged();

    OutputStreamRole role() const { return mRole; }
    bool isDirectStream() const { return mRole == OutputStreamRole::DIRECT_PCM; }
    bool hasActiveTracks() const { return mHasActiveTracks.load(std::memory_order_acquire); }

    // Internal hooks invoked ONLY by M86StreamArbiter under mTransitionLock.
    OutputRoute peekDesiredOutputRoute() const;
    OutputRoute consumeDesiredOutputRoute();
    bool needsHardwareReconcile(OutputRoute targetRoute) const;
    void requestReconcile() { mNeedsReconcile.store(true, std::memory_order_release); }
    bool yieldHardwareForArbitration(StreamPlaybackMode newMode, bool keepHifiRoute = false);
    bool yieldInputHardwareForVoiceCall();
    ::android::status_t applyArbitratedStart(StreamPlaybackMode newMode, OutputRoute targetRoute,
                                             bool keepHifiRoute = false);
    ::android::status_t stopHardware(bool isShutdown, bool keepHifiRoute = false);

  protected:
    std::vector<alsa::DeviceProfile> getDeviceProfiles() override;

  private:
    static constexpr size_t kMaxChunkFrames = 4096;

    ::android::status_t startInputLocked() REQUIRES(mStreamIoLock);
    ::android::status_t reopenInputForRouteChangeLocked() REQUIRES(mStreamIoLock);
    ::android::status_t openOutputHardwareLocked(OutputRoute targetRoute) REQUIRES(mStreamIoLock);
    ::android::status_t openVoiceMixHardwareLocked() REQUIRES(mStreamIoLock);
    void closeOutputHardwareLocked(bool disableRouterRoute) REQUIRES(mStreamIoLock);
    void publishHwStateLocked() REQUIRES(mStreamIoLock);
    ::android::status_t transferOutputHardwareLocked(void* buffer, size_t frameCount,
                                                     size_t* actualFrameCount, int32_t* latencyMs)
            REQUIRES(mStreamIoLock);
    void paceNonHardwareTransfer(size_t frameCount, bool isOverlay, size_t bufferedAfterPush);
    OutputRoute defaultOutputRoute() const;

    std::shared_ptr<M86AudioRouter> mRouter;
    std::shared_ptr<M86StreamArbiter> mArbiter;
    const OutputStreamRole mRole = OutputStreamRole::PRIMARY;
    const M86PcmFormat mLogicalFormat = M86PcmFormat::PCM_16_BIT;
    const uint32_t mChannelCount = 2;

    mutable std::mutex mStreamIoLock;
    StreamPlaybackMode mPlaybackMode GUARDED_BY(mStreamIoLock) = StreamPlaybackMode::HARDWARE;
    OutputRoute mActiveOutputRoute GUARDED_BY(mStreamIoLock) = OutputRoute::NONE;
    InputRoute mActiveInputRoute GUARDED_BY(mStreamIoLock) = InputRoute::NONE;
    uint32_t mActiveHwRate GUARDED_BY(mStreamIoLock) = 48000;
    enum pcm_format mActiveHwFormat GUARDED_BY(mStreamIoLock) = PCM_FORMAT_S16_LE;
    bool mHifiRouterActive GUARDED_BY(mStreamIoLock) = false;
    bool mDirectRouterOwned GUARDED_BY(mStreamIoLock) = false;
    bool mVoiceMixOwned GUARDED_BY(mStreamIoLock) = false;
    bool mOverlayLogActive GUARDED_BY(mStreamIoLock) = false;
    // Lock-free snapshot of (mPlaybackMode, !mAlsaDeviceProxies.empty(), mActiveOutputRoute)
    // updated only under mTransitionLock + mStreamIoLock for non-blocking arbiter checks.
    std::atomic<uint32_t> mHwStateSnapshot{0};

    // Pre-allocated zero-runtime-allocation DSP scratch buffers (sized once in ctor).
    std::vector<int32_t> mS24Scratch GUARDED_BY(mStreamIoLock);
    std::vector<int16_t> mS16Scratch GUARDED_BY(mStreamIoLock);
    M86FallbackResampler48k mFallbackResampler GUARDED_BY(mStreamIoLock);

    // Worker-thread-only pacing clock for OVERLAY_MIX and SILENT_PREEMPT modes.
    bool mPaceInitialized = false;
    std::chrono::steady_clock::time_point mNextPaceDeadline{};
    std::atomic<bool> mPaceResetRequested{false};

    mutable std::mutex mRouteLock;
    ConnectedDevices mDesiredDevices GUARDED_BY(mRouteLock);
    OutputRoute mDesiredOutputRoute GUARDED_BY(mRouteLock) = OutputRoute::SPEAKER;
    InputRoute mDesiredInputRoute GUARDED_BY(mRouteLock) = InputRoute::MAIN_MIC;

    std::atomic<bool> mRouteDirty{false};
    std::atomic<bool> mNeedsReconcile{false};
    std::atomic<bool> mHasActiveTracks{true};
};

class M86StreamIn final : public StreamIn, public M86Stream {
  public:
    friend class ndk::SharedRefBase;
    M86StreamIn(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SinkMetadata& sinkMetadata,
            const std::vector<::aidl::android::media::audio::common::MicrophoneInfo>& microphones,
            std::shared_ptr<M86AudioRouter> router,
            std::shared_ptr<M86StreamArbiter> arbiter = nullptr);

  private:
    void onClose(StreamDescriptor::State) override { defaultOnClose(); }
};

class M86StreamOut final : public StreamOut, public M86Stream {
  public:
    friend class ndk::SharedRefBase;
    M86StreamOut(StreamContext&& context,
                 const ::aidl::android::hardware::audio::common::SourceMetadata& sourceMetadata,
                 const std::optional<::aidl::android::media::audio::common::AudioOffloadInfo>&
                         offloadInfo,
                 std::shared_ptr<M86AudioRouter> router, std::shared_ptr<M86StreamArbiter> arbiter,
                 OutputStreamRole role);

    // Hardware volume control:
    // - primary / hifi_96k / hifi_192k: EX_UNSUPPORTED_OPERATION (AudioFlinger applies 32-bit
    //   float SW volume; zero double attenuation).
    // - direct_pcm output: delegates to ES9018K2M HiFi Playback Volume (or WM8998 HPOUT Digital
    //   Volume when Hi-Fi is disabled); Line Out holds 0 dB unless muted (0.0f).
    ndk::ScopedAStatus getHwVolume(std::vector<float>* _aidl_return) override;
    ndk::ScopedAStatus setHwVolume(const std::vector<float>& in_channelVolumes) override;

  private:
    void onClose(StreamDescriptor::State) override { defaultOnClose(); }

    std::shared_ptr<M86AudioRouter> mOutRouter;
    const bool mIsDirectOut = false;
    const size_t mOutChannelCount = 2;
    mutable std::mutex mHwVolumeLock;
    std::vector<float> mHwVolumes GUARDED_BY(mHwVolumeLock);
};

}  // namespace aidl::android::hardware::audio::core::m86
