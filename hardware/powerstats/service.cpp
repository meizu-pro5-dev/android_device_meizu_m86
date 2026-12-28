/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "powerstats-m86"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "PowerStats.h"

using aidl::android::hardware::power::stats::PowerStats;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    std::shared_ptr<PowerStats> powerStats = ndk::SharedRefBase::make<PowerStats>();

    const std::string instance = std::string() + PowerStats::descriptor + "/default";
    binder_status_t status =
            AServiceManager_addService(powerStats->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to register " << instance;

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // unreachable
}
