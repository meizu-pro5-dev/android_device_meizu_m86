/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include <android-base/thread_annotations.h>

#include "M86AudioRouter.h"
#include "core-impl/StreamAlsa.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86Stream : public StreamAlsa {
  public:
    M86Stream(StreamContext* context, const Metadata& metadata,
              std::shared_ptr<M86AudioRouter> router);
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

  protected:
    std::vector<alsa::DeviceProfile> getDeviceProfiles() override;

  private:
    ::android::status_t reopenForRouteChange();

    std::shared_ptr<M86AudioRouter> mRouter;
    mutable std::mutex mRouteLock;
    ConnectedDevices mDesiredDevices GUARDED_BY(mRouteLock);
    OutputRoute mDesiredOutputRoute GUARDED_BY(mRouteLock) = OutputRoute::SPEAKER;
    InputRoute mDesiredInputRoute GUARDED_BY(mRouteLock) = InputRoute::MAIN_MIC;

    // Worker-thread state.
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
                 std::shared_ptr<M86AudioRouter> router);

  private:
    void onClose(StreamDescriptor::State) override { defaultOnClose(); }
};

}  // namespace aidl::android::hardware::audio::core::m86
