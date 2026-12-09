/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <android-base/thread_annotations.h>

#include "M86AudioDeviceRouting.h"
#include "M86AudioRouter.h"
#include "core-impl/StreamAlsa.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86Stream : public StreamAlsa {
  public:
    using DirectLifecycleCallback = std::function<void(bool active)>;

    M86Stream(StreamContext* context, const Metadata& metadata,
              std::shared_ptr<M86AudioRouter> router, bool isDirect = false,
              DirectLifecycleCallback onDirectLifecycle = nullptr);
    ~M86Stream() override;

    // Methods of 'DriverInterface' (called on the audio worker thread).
    ::android::status_t standby() override;
    ::android::status_t start() override;
    ::android::status_t transfer(void* buffer, size_t frameCount, size_t* actualFrameCount,
                                 int32_t* latencyMs) override;
    void shutdown() override;

    // Overridden method of 'StreamCommonImpl' (called on Binder threads).
    ndk::ScopedAStatus setConnectedDevices(const ConnectedDevices& devices) override;

    // Called by M86ModulePrimary when Hi-Fi enable toggles at runtime.
    void notifyHifiConfigChanged();

    // Preemption hooks for primary output when direct_pcm acquires the headphone DAC.
    // Lock hierarchy (strictly one-way, deadlock-free):
    //   direct::mStreamIoLock -> primary::mStreamIoLock -> mRouteLock -> mRouter::mLock
    void preemptByDirect();
    void resumeFromDirect();

    bool isDirectStream() const { return mIsDirect; }

  protected:
    std::vector<alsa::DeviceProfile> getDeviceProfiles() override;

  private:
    ::android::status_t startLocked() REQUIRES(mStreamIoLock);
    ::android::status_t reopenForRouteChangeLocked() REQUIRES(mStreamIoLock);
    void releaseDirectPreemptionLocked() REQUIRES(mStreamIoLock);
    OutputRoute defaultOutputRoute() const;

    std::shared_ptr<M86AudioRouter> mRouter;
    const bool mIsDirect = false;
    DirectLifecycleCallback mOnDirectLifecycle;

    mutable std::mutex mStreamIoLock;
    bool mPreemptedByDirect GUARDED_BY(mStreamIoLock) = false;
    bool mDirectPreemptionHeld GUARDED_BY(mStreamIoLock) = false;

    mutable std::mutex mRouteLock;
    ConnectedDevices mDesiredDevices GUARDED_BY(mRouteLock);
    OutputRoute mDesiredOutputRoute GUARDED_BY(mRouteLock) = OutputRoute::SPEAKER;
    InputRoute mDesiredInputRoute GUARDED_BY(mRouteLock) = InputRoute::MAIN_MIC;

    // Protected by mStreamIoLock (read from getDeviceProfiles() invoked inside startLocked()).
    OutputRoute mActiveOutputRoute = OutputRoute::NONE;
    InputRoute mActiveInputRoute = InputRoute::NONE;
    std::atomic<bool> mRouteDirty{false};
};

class M86StreamIn final : public StreamIn, public M86Stream {
  public:
    friend class ndk::SharedRefBase;
    M86StreamIn(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SinkMetadata& sinkMetadata,
            const std::vector<::aidl::android::media::audio::common::MicrophoneInfo>& microphones,
            std::shared_ptr<M86AudioRouter> router);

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
                 std::shared_ptr<M86AudioRouter> router, bool isDirect,
                 DirectLifecycleCallback onDirectLifecycle);

    // Hardware volume control:
    // - primary output: EX_UNSUPPORTED_OPERATION (AudioFlinger applies SW volume; zero double
    //   attenuation).
    // - direct_pcm output: delegates to ES9018K2M HiFi Playback Volume (or WM8998 HPOUT Digital
    //   Volume when Hi-Fi is disabled); Line Out holds 0 dB unless muted (0.0f).
    ndk::ScopedAStatus getHwVolume(std::vector<float>* _aidl_return) override;
    ndk::ScopedAStatus setHwVolume(const std::vector<float>& in_channelVolumes) override;

  private:
    void onClose(StreamDescriptor::State) override { defaultOnClose(); }

    std::shared_ptr<M86AudioRouter> mOutRouter;
    const bool mIsDirectOut = false;
    const size_t mChannelCount = 2;
    mutable std::mutex mHwVolumeLock;
    std::vector<float> mHwVolumes GUARDED_BY(mHwVolumeLock);
};

}  // namespace aidl::android::hardware::audio::core::m86
