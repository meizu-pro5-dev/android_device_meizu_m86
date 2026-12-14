/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <vector>

#include <aidl/android/media/audio/common/AudioDevice.h>

#include "M86AudioRouter.h"

namespace aidl::android::hardware::audio::core::m86 {

bool isWiredHeadphoneDevice(
        const ::aidl::android::media::audio::common::AudioDeviceDescription& desc);
bool isBtScoDevice(
        const ::aidl::android::media::audio::common::AudioDeviceDescription& desc);
bool isTelephonyTxDevice(
        const ::aidl::android::media::audio::common::AudioDeviceDescription& desc);
bool isTelephonyRxDevice(
        const ::aidl::android::media::audio::common::AudioDeviceDescription& desc);
bool isHeadphoneOutput(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices);
OutputRoute resolveOutputRoute(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices,
        bool hifiEnabled);
InputRoute resolveInputRoute(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices);
VoiceCallRoute resolveVoiceCallRoute(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& rxSinks,
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& txSources);

}  // namespace aidl::android::hardware::audio::core::m86
