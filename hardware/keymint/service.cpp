/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.security.keymint-service.m86"

#include <AndroidRemotelyProvisionedComponentDevice.h>
#include <AndroidSecureClock.h>
#include <AndroidSharedSecret.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <keymaster/soft_keymaster_logger.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#include "M86KeyMintDevice.h"

using aidl::android::hardware::security::keymint::AndroidKeyMintDevice;
using aidl::android::hardware::security::keymint::AndroidRemotelyProvisionedComponentDevice;
using aidl::android::hardware::security::keymint::M86KeyMintDevice;
using aidl::android::hardware::security::keymint::SecurityLevel;
using aidl::android::hardware::security::secureclock::AndroidSecureClock;
using aidl::android::hardware::security::sharedsecret::AndroidSharedSecret;

namespace {

template <typename T, class... Args>
std::shared_ptr<T> AddService(Args&&... args) {
    std::shared_ptr<T> service = ndk::SharedRefBase::make<T>(std::forward<Args>(args)...);
    const std::string instance_name = std::string(T::descriptor) + "/default";
    LOG(INFO) << "Registering KeyMint service instance: " << instance_name;
    const binder_status_t status =
            AServiceManager_addService(service->asBinder().get(), instance_name.c_str());
    CHECK_EQ(status, STATUS_OK);
    return service;
}

}  // namespace

int main(int, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    // Global logger required by system/keymaster LOG_* macros.
    keymaster::SoftKeymasterLogger km_logger;

    ABinderProcess_setThreadPoolMaxThreadCount(0);

    // MobiCore session opens lazily on first HAT verification or TZ clock query
    // so early_hal startup and keystore2 shared-secret negotiation succeed before
    // post-fs-data launches mcDriverDaemon.
    auto ta_client = std::make_shared<::m86::tee::GatekeeperTaClient>();

    std::shared_ptr<AndroidKeyMintDevice> key_mint =
            AddService<M86KeyMintDevice>(ta_client, SecurityLevel::SOFTWARE);
    AddService<AndroidSecureClock>(key_mint);
    AddService<AndroidSharedSecret>(key_mint);
    AddService<AndroidRemotelyProvisionedComponentDevice>(key_mint);

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
