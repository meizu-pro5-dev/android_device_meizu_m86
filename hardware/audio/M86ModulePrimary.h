/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <memory>
#include <mutex>

#include <android-base/thread_annotations.h>

#include "M86AudioRouter.h"
#include "M86Stream.h"
#include "core-impl/ChildInterface.h"
#include "core-impl/Module.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86Telephony;
class M86Bluetooth;
class WbAmrPropertyWatcher;

class M86ModulePrimary final : public Module {
  public:
    M86ModulePrimary(std::unique_ptr<Configuration>&& config,
                     std::shared_ptr<M86AudioRouter> router);
    ~M86ModulePrimary() override;

    ndk::ScopedAStatus getVendorParameters(const std::vector<std::string>& in_ids,
                                           std::vector<VendorParameter>* _aidl_return) override;
    ndk::ScopedAStatus setVendorParameters(const std::vector<VendorParameter>& in_parameters,
                                           bool in_async) override;

  protected:
    ndk::ScopedAStatus getTelephony(std::shared_ptr<ITelephony>* _aidl_return) override;
    ndk::ScopedAStatus getBluetooth(std::shared_ptr<IBluetooth>* _aidl_return) override;
    ndk::ScopedAStatus setAudioPatch(const AudioPatch& in_requested,
                                     AudioPatch* _aidl_return) override;
    ndk::ScopedAStatus resetAudioPatch(int32_t in_patchId) override;
    ndk::ScopedAStatus setMicMute(bool in_mute) override;
    ndk::ScopedAStatus updateAudioMode(
            ::aidl::android::media::audio::common::AudioMode in_mode) override;
    ndk::ScopedAStatus populateConnectedDevicePort(
            ::aidl::android::media::audio::common::AudioPort* audioPort,
            int32_t nextPortId) override;
    void onExternalDeviceConnectionChanged(
            const ::aidl::android::media::audio::common::AudioPort& audioPort,
            bool connected) override;

    ndk::ScopedAStatus createInputStream(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SinkMetadata& sinkMetadata,
            const std::vector<::aidl::android::media::audio::common::MicrophoneInfo>& microphones,
            std::shared_ptr<StreamIn>* result) override;
    ndk::ScopedAStatus createOutputStream(
            StreamContext&& context,
            const ::aidl::android::hardware::audio::common::SourceMetadata& sourceMetadata,
            const std::optional<::aidl::android::media::audio::common::AudioOffloadInfo>&
                    offloadInfo,
            std::shared_ptr<StreamOut>* result) override;
    int32_t getNominalLatencyMs(
            const ::aidl::android::media::audio::common::AudioPortConfig& portConfig) override;

  private:
    void handleAudioModeTransition(::aidl::android::media::audio::common::AudioMode mode,
                                   bool allowStartVoiceCall = true);
    void handleWbAmrChanged(bool wideband);
    void handleBtScoConfigChanged(bool enabled, bool nrecEnabled, bool wideband);
    void reconcileVoiceCallPatches();

    std::shared_ptr<M86AudioRouter> mRouter;
    std::mutex mInterfaceLock;
    ChildInterface<ITelephony> mTelephony GUARDED_BY(mInterfaceLock);
    std::shared_ptr<M86Telephony> mTelephonyImpl GUARDED_BY(mInterfaceLock);
    ChildInterface<IBluetooth> mBluetooth GUARDED_BY(mInterfaceLock);
    std::shared_ptr<M86Bluetooth> mBluetoothImpl GUARDED_BY(mInterfaceLock);
    std::shared_ptr<M86StreamArbiter> mArbiter;
    std::unique_ptr<WbAmrPropertyWatcher> mWbAmrWatcher;

    // Strict lock order: mModeLock -> mVoiceSwitchLock -> mTransitionLock / mVoiceLock -> mLock.
    std::mutex mModeLock;
    std::mutex mVoiceSwitchLock;
    std::atomic<VoiceCallRoute> mLastPatchVoiceRoute{VoiceCallRoute::NONE};
    std::atomic<bool> mWiredHeadsetConnected{false};
};

}  // namespace aidl::android::hardware::audio::core::m86
