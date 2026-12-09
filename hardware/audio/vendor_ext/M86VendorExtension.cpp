/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86VendorExt"

#include "M86VendorExtension.h"

#include <string>
#include <vector>

#include <aidl/android/media/audio/common/Boolean.h>
#include <aidl/android/media/audio/common/Int.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

using aidl::android::hardware::audio::core::VendorParameter;
using aidl::android::media::audio::common::Boolean;
using aidl::android::media::audio::common::Int;

namespace aidl::android::hardware::audio::core::m86 {

namespace {

bool isPrimaryModuleScope(const M86VendorExtension::ParameterScope& scope) {
    return scope.scope == M86VendorExtension::ScopeType::MODULE &&
           (scope.instanceName == "default" || scope.instanceName == "primary");
}

}  // namespace

ndk::ScopedAStatus M86VendorExtension::parseVendorParameterIds(
        const ParameterScope& in_scope, const std::string& in_rawKeys,
        std::vector<std::string>* _aidl_return) {
    if (!isPrimaryModuleScope(in_scope)) {
        return ndk::ScopedAStatus::ok();
    }

    for (const auto& token : ::android::base::Split(in_rawKeys, ";")) {
        const std::string key = ::android::base::Trim(token);
        if (key == kKeyHifiEnable) {
            _aidl_return->push_back(kVendorParamHifiEnabled);
        } else if (key == kKeyHifiGain) {
            _aidl_return->push_back(kVendorParamHifiGain);
        } else if (key == kKeyHifiActive) {
            _aidl_return->push_back(kVendorParamHifiActive);
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86VendorExtension::parseVendorParameters(
        const ParameterScope& in_scope, const std::string& in_rawKeysAndValues,
        std::vector<VendorParameter>* out_syncParameters,
        std::vector<VendorParameter>* /*out_asyncParameters*/) {
    if (!isPrimaryModuleScope(in_scope)) {
        return ndk::ScopedAStatus::ok();
    }

    for (const auto& pair : ::android::base::Split(in_rawKeysAndValues, ";")) {
        const size_t eq = pair.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = ::android::base::Trim(pair.substr(0, eq));
        const std::string val = ::android::base::Trim(pair.substr(eq + 1));

        if (key == kKeyHifiEnable) {
            if (val != "0" && val != "1" && val != "false" && val != "true") {
                LOG(WARNING) << "Invalid " << key << " value: " << val;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            VendorParameter p{.id = kVendorParamHifiEnabled};
            p.ext.setParcelable(Boolean{val == "1" || val == "true"});
            out_syncParameters->push_back(std::move(p));
        } else if (key == kKeyHifiGain) {
            int gainVal = -1;
            if (val == "low" || val == "0") {
                gainVal = 0;
            } else if (val == "high" || val == "1") {
                gainVal = 1;
            } else {
                LOG(WARNING) << "Invalid " << key << " value: " << val;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            VendorParameter p{.id = kVendorParamHifiGain};
            p.ext.setParcelable(Int{gainVal});
            out_syncParameters->push_back(std::move(p));
        } else if (key == kKeyHifiActive) {
            LOG(WARNING) << "Attempt to write read-only key: " << key;
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86VendorExtension::parseBluetoothA2dpReconfigureOffload(
        const std::string& /*in_rawValue*/, std::vector<VendorParameter>* /*_aidl_return*/) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86VendorExtension::parseBluetoothLeReconfigureOffload(
        const std::string& /*in_rawValue*/, std::vector<VendorParameter>* /*_aidl_return*/) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86VendorExtension::processVendorParameters(
        const ParameterScope& in_scope, const std::vector<VendorParameter>& in_parameters,
        std::string* _aidl_return) {
    if (!isPrimaryModuleScope(in_scope)) {
        return ndk::ScopedAStatus::ok();
    }

    std::vector<std::string> outPairs;
    for (const auto& p : in_parameters) {
        if (p.id == kVendorParamHifiEnabled) {
            std::optional<Boolean> val;
            if (p.ext.getParcelable(&val) == STATUS_OK && val.has_value()) {
                outPairs.push_back(std::string(kKeyHifiEnable) + "=" + (val->value ? "1" : "0"));
            }
        } else if (p.id == kVendorParamHifiGain) {
            std::optional<Int> val;
            if (p.ext.getParcelable(&val) == STATUS_OK && val.has_value()) {
                outPairs.push_back(std::string(kKeyHifiGain) + "=" +
                                   (val->value ? "high" : "low"));
            }
        } else if (p.id == kVendorParamHifiActive) {
            std::optional<Boolean> val;
            if (p.ext.getParcelable(&val) == STATUS_OK && val.has_value()) {
                outPairs.push_back(std::string(kKeyHifiActive) + "=" + (val->value ? "1" : "0"));
            }
        }
    }
    *_aidl_return = ::android::base::Join(outPairs, ";");
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::audio::core::m86
