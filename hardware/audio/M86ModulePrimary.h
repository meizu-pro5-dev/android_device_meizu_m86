/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <memory>
#include <mutex>

#include <android-base/thread_annotations.h>

#include "M86AudioRouter.h"
#include "M86Stream.h"
#include "core-impl/ChildInterface.h"
#include "core-impl/Module.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86ModulePrimary final : public Module {
  public:
    M86ModulePrimary(std::unique_ptr<Configuration>&& config,
                     std::shared_ptr<M86AudioRouter> router);

    ndk::ScopedAStatus getVendorParameters(const std::vector<std::string>& in_ids,
                                           std::vector<VendorParameter>* _aidl_return) override;
    ndk::ScopedAStatus setVendorParameters(const std::vector<VendorParameter>& in_parameters,
                                           bool in_async) override;

  protected:
    ndk::ScopedAStatus getTelephony(std::shared_ptr<ITelephony>* _aidl_return) override;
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
    struct StreamRegistry {
        mutable std::mutex lock;
        bool directActive GUARDED_BY(lock) = false;
        std::weak_ptr<M86StreamOut> primaryOutStream GUARDED_BY(lock);
        std::weak_ptr<M86StreamOut> directOutStream GUARDED_BY(lock);
    };

    std::shared_ptr<M86AudioRouter> mRouter;
    ChildInterface<ITelephony> mTelephony;
    std::shared_ptr<StreamRegistry> mStreams;
};

}  // namespace aidl::android::hardware::audio::core::m86
