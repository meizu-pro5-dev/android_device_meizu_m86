/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <cstdlib>
#include <string>

#include "Fingerprint.h"

using aidl::android::hardware::biometrics::fingerprint::M86Fingerprint;

int main(int, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();

    auto hal = ndk::SharedRefBase::make<M86Fingerprint>();
    const std::string instance = std::string(M86Fingerprint::descriptor) + "/default";
    const binder_status_t status =
            AServiceManager_addService(hal->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK);

    LOG(INFO) << "Registered Class 3 STRONG Fingerprint AIDL HAL: " << instance;
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
