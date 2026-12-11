/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.security.keymint-service.m86"

#include "M86KeyMintDevice.h"

#include <android-base/logging.h>
#include <keymaster/android_keymaster.h>
#include <keymaster/keymaster_configuration.h>

#include <memory>
#include <new>
#include <string>
#include <utility>

#include "M86KeymasterContext.h"

namespace aidl::android::hardware::security::keymint {

namespace {

constexpr size_t kOperationTableSize = 16;

}  // namespace

M86KeyMintDevice::M86KeyMintDevice(std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_client,
                                   SecurityLevel securityLevel)
    : AndroidKeyMintDevice(securityLevel) {
    auto* context = new (std::nothrow) ::m86::keymint::M86KeymasterContext(
            std::move(ta_client), ::keymaster::KmVersion::KEYMINT_4,
            static_cast<keymaster_security_level_t>(securityLevel));
    CHECK(context != nullptr) << "Failed to allocate M86KeymasterContext";

    context->SetSystemVersion(::keymaster::GetOsVersion(), ::keymaster::GetOsPatchlevel());
    context->SetVendorPatchlevel(::keymaster::GetVendorPatchlevel());
    // Software/hybrid devices without bootloader-supplied boot patchlevel derive
    // YYYYMM01 from OS patchlevel (matching AOSP AndroidKeyMintDevice).
    context->SetBootPatchlevel(::keymaster::GetOsPatchlevel() * 100 + 1);

    auto digest = ::keymaster::GetVbmetaDigest();
    if (digest) {
        std::string boot_state = ::keymaster::GetVerifiedBootState();
        std::string bootloader_state = ::keymaster::GetBootloaderState();
        context->SetVerifiedBootInfo(boot_state, bootloader_state, *digest);
    } else {
        LOG(WARNING) << "Unable to read vbmeta digest";
    }

    impl_ = std::make_shared<::keymaster::AndroidKeymaster>(context, kOperationTableSize);
    CHECK(impl_ != nullptr) << "Failed to allocate AndroidKeymaster";
}

ScopedAStatus M86KeyMintDevice::getHardwareInfo(KeyMintHardwareInfo* info) {
    info->versionNumber = 4;
    info->securityLevel = securityLevel_;
    info->keyMintName = "M86HybridKeyMintDevice";
    info->keyMintAuthorName = "Meizu PRO 5 Mainline Project";
    info->timestampTokenRequired = false;
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::security::keymint
