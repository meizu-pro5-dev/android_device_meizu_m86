/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.gatekeeper-service.m86"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <memory>
#include <string>

#include "GatekeeperService.h"
#include "TeeGateKeeper.h"

using aidl::android::hardware::gatekeeper::M86GatekeeperService;

int main(int, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    // MobiCore session opens lazily on first enroll/verify so this early_hal
    // service registers immediately before post-fs-data starts mcDriverDaemon.
    auto ta_client = std::make_shared<::m86::tee::GatekeeperTaClient>();
    ::m86::gatekeeper::TeeGateKeeper implementation(ta_client);
    auto gatekeeper = ndk::SharedRefBase::make<M86GatekeeperService>(implementation);

    const std::string instance = std::string(M86GatekeeperService::descriptor) + "/default";
    const binder_status_t status =
            AServiceManager_addService(gatekeeper->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK);

    LOG(INFO) << "Registered TrustZone TEE Gatekeeper service: " << instance;
    ABinderProcess_joinThreadPool();
    return -1;
}
