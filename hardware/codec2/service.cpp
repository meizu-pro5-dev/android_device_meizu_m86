/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL Codec2 V4L2 service (android.hardware.media.c2.IComponentStore/default)
 * backed by Exynos 7420 s5p-mfc v9 via external/v4l2_codec2.
 */

#define LOG_TAG "android.hardware.media.c2-service.m86"

#include <csignal>
#include <memory>
#include <string>

#include <C2Component.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <codec2/aidl/ComponentStore.h>
#include <log/log.h>
#include <minijail.h>
#include <v4l2_codec2/v4l2/V4L2ComponentStore.h>

static constexpr char kBaseSeccompPolicyPath[] =
        "/vendor/etc/seccomp_policy/"
        "android.hardware.media.c2-default-seccomp_policy";

static constexpr char kExtSeccompPolicyPath[] =
        "/vendor/etc/seccomp_policy/"
        "android.hardware.media.c2-extended-seccomp_policy";

static constexpr int kThreadCount = 8;

int main(int /*argc*/, char** /*argv*/) {
    ALOGI("Meizu PRO 5 pure-AIDL V4L2 Codec2 service starting...");

    signal(SIGPIPE, SIG_IGN);
    android::SetUpMinijail(kBaseSeccompPolicyPath, kExtSeccompPolicyPath);

    ABinderProcess_setThreadPoolMaxThreadCount(kThreadCount);
    ABinderProcess_startThreadPool();

    std::shared_ptr<C2ComponentStore> v4l2Store = android::V4L2ComponentStore::Create();
    if (!v4l2Store) {
        ALOGE("Failed to create V4L2ComponentStore");
        return 1;
    }

    using ::aidl::android::hardware::media::c2::IComponentStore;
    using ::aidl::android::hardware::media::c2::utils::ComponentStore;

    std::shared_ptr<IComponentStore> aidlStore =
            ::ndk::SharedRefBase::make<ComponentStore>(std::move(v4l2Store));
    if (!aidlStore) {
        ALOGE("Failed to wrap V4L2ComponentStore in AIDL ComponentStore");
        return 1;
    }

    const std::string serviceName = std::string(IComponentStore::descriptor) + "/default";
    binder_exception_t ex = AServiceManager_addService(
            aidlStore->asBinder().get(), serviceName.c_str());
    if (ex != EX_NONE) {
        ALOGE("Failed to register %s (exception=%d)", serviceName.c_str(), ex);
        return 1;
    }

    ALOGI("Registered %s successfully", serviceName.c_str());
    ABinderProcess_joinThreadPool();
    return 0;
}
