/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.camera.provider-service.m86"

#include "M86CameraProvider.h"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include <cstdlib>
#include <string>

int main() {
    ALOGI("Meizu PRO 5 pure-AIDL Camera Provider (IMX230 + OV5670 + LM3644) starting");

    ABinderProcess_setThreadPoolMaxThreadCount(6);

    auto provider = ndk::SharedRefBase::make<m86::camera::M86CameraProvider>();
    const std::string serviceName =
            std::string(m86::camera::M86CameraProvider::descriptor) + "/internal/0";

    binder_status_t status =
            AServiceManager_addService(provider->asBinder().get(), serviceName.c_str());
    LOG_ALWAYS_FATAL_IF(status != STATUS_OK, "Failed to register %s (status=%d)",
                        serviceName.c_str(), status);

    ALOGI("Registered %s", serviceName.c_str());
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
