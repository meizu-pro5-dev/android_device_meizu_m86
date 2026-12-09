/*
 * Copyright (C) 2022 The Android Open Source Project
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "effectFactory-impl/EffectFactory.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <system/audio_config.h>

static const char* kDefaultConfigName = "audio_effects_config.xml";

int main() {
    android::base::SetMinimumLogSeverity(::android::base::INFO);
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto configFile = android::audio_find_readable_configuration_file(kDefaultConfigName);
    if (configFile.empty()) {
        LOG(ERROR) << __func__ << ": config file " << kDefaultConfigName << " not found!";
        return EXIT_FAILURE;
    }
    LOG(INFO) << __func__ << ": start effect factory with configFile: " << configFile;
    auto effectFactory =
            ndk::SharedRefBase::make<aidl::android::hardware::audio::effect::Factory>(configFile);

    std::string serviceName = std::string() + effectFactory->descriptor + "/default";
    binder_status_t status =
            AServiceManager_addService(effectFactory->asBinder().get(), serviceName.c_str());
    CHECK_EQ(STATUS_OK, status);

    LOG(INFO) << __func__ << ": effectFactory: " << serviceName << " started";
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
