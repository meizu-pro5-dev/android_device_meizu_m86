/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace aidl::android::hardware::audio::core::m86::vendor_codec {

// Public AudioManager.getParameters/setParameters keys (contract with M86Parts).
inline constexpr const char* kKeyHifiEnable = "m86_hifi_enable";
inline constexpr const char* kKeyHifiGain = "m86_hifi_gain";
inline constexpr const char* kKeyHifiActive = "m86_hifi_active";
inline constexpr const char* kKeyHifiImpedance = "m86_hifi_impedance";
inline constexpr const char* kKeyHifiEffectiveGain = "m86_hifi_effective_gain";
inline constexpr const char* kKeyHifiFilter = "m86_hifi_filter";

// Internal AIDL VendorParameter IDs (contract with M86ModulePrimary).
inline constexpr const char* kVendorParamHifiEnabled = "meizu.m86.hifi.enabled";
inline constexpr const char* kVendorParamHifiGain = "meizu.m86.hifi.gain";
inline constexpr const char* kVendorParamHifiActive = "meizu.m86.hifi.active";
inline constexpr const char* kVendorParamHifiImpedance = "meizu.m86.hifi.impedance";
inline constexpr const char* kVendorParamHifiEffectiveGain = "meizu.m86.hifi.effective_gain";
inline constexpr const char* kVendorParamHifiFilter = "meizu.m86.hifi.filter";

inline constexpr int32_t kGainAuto = 0;
inline constexpr int32_t kGainLow = 1;
inline constexpr int32_t kGainHigh = 2;
inline constexpr int32_t kGainLineOut = 3;

inline constexpr int32_t kFilterFast = 0;
inline constexpr int32_t kFilterSlow = 1;
inline constexpr int32_t kFilterMinPhase = 2;
inline constexpr int32_t kFilterCustom = 3;

inline const char* mapKeyToVendorParamId(std::string_view key) {
    if (key == kKeyHifiEnable) return kVendorParamHifiEnabled;
    if (key == kKeyHifiGain) return kVendorParamHifiGain;
    if (key == kKeyHifiActive) return kVendorParamHifiActive;
    if (key == kKeyHifiImpedance) return kVendorParamHifiImpedance;
    if (key == kKeyHifiEffectiveGain) return kVendorParamHifiEffectiveGain;
    if (key == kKeyHifiFilter) return kVendorParamHifiFilter;
    return nullptr;
}

inline bool isReadOnlyKey(std::string_view key) {
    return key == kKeyHifiActive || key == kKeyHifiImpedance || key == kKeyHifiEffectiveGain;
}

inline bool parseEnableValue(std::string_view val, bool* out) {
    if (out == nullptr) return false;
    if (val == "1" || val == "true") {
        *out = true;
        return true;
    }
    if (val == "0" || val == "false") {
        *out = false;
        return true;
    }
    return false;
}

inline bool parseGainValue(std::string_view val, int32_t* out) {
    if (out == nullptr) return false;
    if (val == "auto" || val == "0") {
        *out = kGainAuto;
        return true;
    }
    if (val == "low" || val == "1") {
        *out = kGainLow;
        return true;
    }
    if (val == "high" || val == "2") {
        *out = kGainHigh;
        return true;
    }
    if (val == "lineout" || val == "3") {
        *out = kGainLineOut;
        return true;
    }
    return false;
}

inline const char* formatGainValue(int32_t val) {
    switch (val) {
        case kGainAuto:
            return "auto";
        case kGainLow:
            return "low";
        case kGainHigh:
            return "high";
        case kGainLineOut:
            return "lineout";
        default:
            return "auto";
    }
}

inline bool parseFilterValue(std::string_view val, int32_t* out) {
    if (out == nullptr) return false;
    if (val == "fast" || val == "0") {
        *out = kFilterFast;
        return true;
    }
    if (val == "slow" || val == "1") {
        *out = kFilterSlow;
        return true;
    }
    if (val == "min_phase" || val == "2") {
        *out = kFilterMinPhase;
        return true;
    }
    if (val == "custom" || val == "3") {
        *out = kFilterCustom;
        return true;
    }
    return false;
}

inline const char* formatFilterValue(int32_t val) {
    switch (val) {
        case kFilterFast:
            return "fast";
        case kFilterSlow:
            return "slow";
        case kFilterMinPhase:
            return "min_phase";
        case kFilterCustom:
            return "custom";
        default:
            return "custom";
    }
}

inline const char* formatEffectiveGainValue(int32_t val) {
    return val != 0 ? "high" : "low";
}

inline std::string formatImpedanceValue(int32_t ohms) {
    return std::to_string(ohms > 0 ? ohms : -1);
}

}  // namespace aidl::android::hardware::audio::core::m86::vendor_codec
