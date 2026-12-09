/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/media/audio/BnHalAdapterVendorExtension.h>

#include "M86VendorParamCodec.h"

namespace aidl::android::hardware::audio::core::m86 {

class M86VendorExtension final : public ::aidl::android::media::audio::BnHalAdapterVendorExtension {
  public:
    static constexpr const char* kKeyHifiEnable = vendor_codec::kKeyHifiEnable;
    static constexpr const char* kKeyHifiGain = vendor_codec::kKeyHifiGain;
    static constexpr const char* kKeyHifiActive = vendor_codec::kKeyHifiActive;
    static constexpr const char* kKeyHifiImpedance = vendor_codec::kKeyHifiImpedance;
    static constexpr const char* kKeyHifiEffectiveGain = vendor_codec::kKeyHifiEffectiveGain;
    static constexpr const char* kKeyHifiFilter = vendor_codec::kKeyHifiFilter;

    static constexpr const char* kVendorParamHifiEnabled = vendor_codec::kVendorParamHifiEnabled;
    static constexpr const char* kVendorParamHifiGain = vendor_codec::kVendorParamHifiGain;
    static constexpr const char* kVendorParamHifiActive = vendor_codec::kVendorParamHifiActive;
    static constexpr const char* kVendorParamHifiImpedance =
            vendor_codec::kVendorParamHifiImpedance;
    static constexpr const char* kVendorParamHifiEffectiveGain =
            vendor_codec::kVendorParamHifiEffectiveGain;
    static constexpr const char* kVendorParamHifiFilter = vendor_codec::kVendorParamHifiFilter;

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
