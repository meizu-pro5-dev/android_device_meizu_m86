/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Usb.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <cstdlib>
#include <memory>
#include <string>

using ::aidl::android::hardware::usb::Usb;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(1);

    std::shared_ptr<Usb> usb = ndk::SharedRefBase::make<Usb>();
    const std::string instance = std::string() + Usb::descriptor + "/default";
    binder_status_t status = AServiceManager_addService(usb->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK);

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
