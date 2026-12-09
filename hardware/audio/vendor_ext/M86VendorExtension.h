/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/media/audio/BnHalAdapterVendorExtension.h>

namespace aidl::android::hardware::audio::core::m86 {

class M86VendorExtension final : public ::aidl::android::media::audio::BnHalAdapterVendorExtension {
  public:
    static constexpr const char* kKeyHifiEnable = "m86_hifi_enable";
    static constexpr const char* kKeyHifiGain = "m86_hifi_gain";
    static constexpr const char* kKeyHifiActive = "m86_hifi_active";

    static constexpr const char* kVendorParamHifiEnabled = "meizu.m86.hifi.enabled";
    static constexpr const char* kVendorParamHifiGain = "meizu.m86.hifi.gain";
    static constexpr const char* kVendorParamHifiActive = "meizu.m86.hifi.active";

    ndk::ScopedAStatus parseVendorParameterIds(const ParameterScope& in_scope,
                                               const std::string& in_rawKeys,
                                               std::vector<std::string>* _aidl_return) override;

    ndk::ScopedAStatus parseVendorParameters(
            const ParameterScope& in_scope, const std::string& in_rawKeysAndValues,
            std::vector<VendorParameter>* out_syncParameters,
            std::vector<VendorParameter>* out_asyncParameters) override;

    ndk::ScopedAStatus parseBluetoothA2dpReconfigureOffload(
            const std::string& in_rawValue,
            std::vector<VendorParameter>* _aidl_return) override;

    ndk::ScopedAStatus parseBluetoothLeReconfigureOffload(
            const std::string& in_rawValue,
            std::vector<VendorParameter>* _aidl_return) override;

    ndk::ScopedAStatus processVendorParameters(const ParameterScope& in_scope,
                                               const std::vector<VendorParameter>& in_parameters,
                                               std::string* _aidl_return) override;
};

}  // namespace aidl::android::hardware::audio::core::m86
