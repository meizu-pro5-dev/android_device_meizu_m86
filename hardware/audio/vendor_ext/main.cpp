/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdlib>
#include <string>

#define LOG_TAG "AHAL_M86VendorExt"
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "M86VendorExtension.h"

using aidl::android::hardware::audio::core::m86::M86VendorExtension;

int main(int /*argc*/, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    ::android::base::SetMinimumLogSeverity(::android::base::INFO);

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto vendorExt = ndk::SharedRefBase::make<M86VendorExtension>();
    const std::string serviceName =
            std::string(M86VendorExtension::descriptor).append("/default");
    binder_status_t status =
            AServiceManager_addService(vendorExt->asBinder().get(), serviceName.c_str());
    if (status != STATUS_OK) {
        LOG(ERROR) << "Failed to register " << serviceName << ": " << status;
        return EXIT_FAILURE;
    }

    LOG(INFO) << "Registered system_ext audio vendor extension: " << serviceName;
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
