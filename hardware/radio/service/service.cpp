/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Pure-AIDL V5 IRadio* service entrypoint for Meizu PRO 5 (m86 / Exynos 7420 /
 * Shannon 333 baseband), hosting IRadioConfig/default and dual-SIM
 * IRadio{Data,Messaging,Modem,Network,Sim,Voice}/{slot1,slot2} backed by
 * Flyme 8.0.5.0A libsitril.so + libsitril_compat_shim.so.
 */

#define LOG_TAG "android.hardware.radio-service.m86"

#include "M86ImsHal.h"
#include "RadioConfig.h"
#include "RadioData.h"
#include "RadioMessaging.h"
#include "RadioModem.h"
#include "RadioNetwork.h"
#include "RadioSim.h"
#include "RadioVoice.h"
#include "RilBridge.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using ::m86::radio::kNumSlots;
using ::m86::radio::M86ImsHal;
using ::m86::radio::RadioConfig;
using ::m86::radio::RadioData;
using ::m86::radio::RadioMessaging;
using ::m86::radio::RadioModem;
using ::m86::radio::RadioNetwork;
using ::m86::radio::RadioSim;
using ::m86::radio::RadioVoice;
using ::m86::radio::RilBridge;

template <typename ServiceT, typename... Args>
void RegisterService(std::vector<std::shared_ptr<::ndk::ICInterface>>* registry,
                     const std::string& instanceName, Args&&... args) {
    auto svc = ::ndk::SharedRefBase::make<ServiceT>(std::forward<Args>(args)...);
    const std::string fqName = std::string(ServiceT::descriptor) + "/" + instanceName;
    const binder_status_t status =
            AServiceManager_addService(svc->asBinder().get(), fqName.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to register " << fqName;
    registry->push_back(std::move(svc));
    LOG(INFO) << "Registered " << fqName;
}

void WaitForModemNodes() {
    // init.m86.modem.rc loads modem_if in on early-boot before class hal starts;
    // tolerate a brief ueventd race so libsitril.so sees /dev/umts_boot0 cleanly.
    constexpr int kMaxAttempts = 50;
    for (int i = 0; i < kMaxAttempts; ++i) {
        if (access("/dev/umts_boot0", F_OK) == 0 && access("/dev/umts_ipc0", F_OK) == 0) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    LOG(WARNING) << "/dev/umts_boot0 or /dev/umts_ipc0 not yet present after 5s; "
                    "continuing libsitril.so init";
}

}  // namespace

int main(int, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger(::android::base::RADIO));
    LOG(INFO) << "Starting Meizu PRO 5 (m86) pure-AIDL V5 Radio HAL service";

    WaitForModemNodes();

    if (!RilBridge::Instance().Init("/vendor/lib64/libsitril.so")) {
        LOG(ERROR) << "RilBridge::Init(/vendor/lib64/libsitril.so) failed; exiting for init retry";
        return EXIT_FAILURE;
    }

    auto imsHal = M86ImsHal::Instance();
    imsHal->Start();

    ABinderProcess_setThreadPoolMaxThreadCount(8);
    ABinderProcess_startThreadPool();

    std::vector<std::shared_ptr<::ndk::ICInterface>> published;
    published.reserve(2 + kNumSlots * 6);

    RegisterService<RadioConfig>(&published, "default");

    {
        const std::string fqName = std::string(M86ImsHal::descriptor) + "/default";
        const binder_status_t status =
                AServiceManager_addService(imsHal->asBinder().get(), fqName.c_str());
        CHECK_EQ(status, STATUS_OK) << "Failed to register " << fqName;
        published.push_back(imsHal);
        LOG(INFO) << "Registered " << fqName;
    }

    for (int slot = 0; slot < kNumSlots; ++slot) {
        const std::string slotName = "slot" + std::to_string(slot + 1);
        RegisterService<RadioData>(&published, slotName, slot);
        RegisterService<RadioMessaging>(&published, slotName, slot);
        RegisterService<RadioModem>(&published, slotName, slot);
        RegisterService<RadioNetwork>(&published, slotName, slot);
        RegisterService<RadioSim>(&published, slotName, slot);
        RegisterService<RadioVoice>(&published, slotName, slot);
    }

    LOG(INFO) << "All " << published.size() << " AIDL V5 IRadio* services published";
    ABinderProcess_joinThreadPool();
    LOG(ERROR) << "Binder thread pool exited unexpectedly";
    return EXIT_FAILURE;
}
