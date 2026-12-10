/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdlib>
#include <ctime>
#include <memory>
#include <utility>
#include <vector>

#define LOG_TAG "AHAL_M86Main"
#include <Log.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "M86AudioRouter.h"
#include "M86ModulePrimary.h"
#include "core-impl/AudioPolicyConfigXmlConverter.h"
#include "core-impl/ChildInterface.h"
#include "core-impl/Config.h"
#include "core-impl/Module.h"

using aidl::android::hardware::audio::core::ChildInterface;
using aidl::android::hardware::audio::core::Config;
using aidl::android::hardware::audio::core::Module;
using aidl::android::hardware::audio::core::internal::AudioPolicyConfigXmlConverter;
using aidl::android::hardware::audio::core::m86::M86AudioRouter;
using aidl::android::hardware::audio::core::m86::M86ModulePrimary;

namespace {

ChildInterface<Module> createModule(const std::string& name,
                                    std::unique_ptr<Module::Configuration>&& config,
                                    const std::shared_ptr<M86AudioRouter>& router) {
    ChildInterface<Module> result;
    {
        auto moduleType = Module::typeFromString(name);
        if (!moduleType.has_value()) {
            LOG(ERROR) << __func__ << ": module type \"" << name << "\" is not supported";
            return result;
        }
        std::shared_ptr<Module> module;
        if (*moduleType == Module::Type::DEFAULT) {
            module = ndk::SharedRefBase::make<M86ModulePrimary>(std::move(config), router);
        } else {
            // Note: Module::Type::BLUETOOTH constructs ModuleBluetooth (from
            // libaudioserviceexampleimpl), which invokes
            // createIBluetoothAudioProviderFactory() from
            // android.hardware.bluetooth.audio-impl to register
            // IBluetoothAudioProviderFactory/default. Do not register it again here.
            module = Module::createInstance(*moduleType, std::move(config));
        }
        if (module == nullptr) return result;
        result = std::move(module);
    }
    const std::string moduleFqn = std::string().append(Module::descriptor).append("/").append(name);
    binder_status_t status = AServiceManager_addService(result.getBinder(), moduleFqn.c_str());
    if (status != STATUS_OK) {
        LOG(ERROR) << __func__ << ": failed to register service for \"" << moduleFqn << "\"";
        return ChildInterface<Module>();
    }
    LOG(INFO) << "Registered Audio HAL module: " << moduleFqn;
    return result;
}

}  // namespace

int main(int /*argc*/, char** argv) {
    std::srand(std::time(nullptr));

    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    ::android::base::SetMinimumLogSeverity(::android::base::INFO);
    ABinderProcess_setThreadPoolMaxThreadCount(16);
    ABinderProcess_startThreadPool();

    LOG(INFO) << "Init for Meizu PRO 5 (m86) Audio + Hi-Fi 2.0 AIDL HAL";

    auto router = std::make_shared<M86AudioRouter>();
    if (!router->init()) {
        LOG(WARNING) << "M86AudioRouter init failed (ALSA card 0 not ready yet); will retry on demand";
    }

    AudioPolicyConfigXmlConverter audioPolicyConverter{
            ::android::audio_get_audio_policy_config_file()};

    auto config = ndk::SharedRefBase::make<Config>(audioPolicyConverter);
    const std::string configFqn = std::string().append(Config::descriptor).append("/default");
    binder_status_t status =
            AServiceManager_addService(config->asBinder().get(), configFqn.c_str());
    if (status != STATUS_OK) {
        LOG(ERROR) << "Failed to register service \"" << configFqn << "\": " << status;
    }

    std::vector<ChildInterface<Module>> moduleInstances;
    auto configs(audioPolicyConverter.releaseModuleConfigs());
    for (std::pair<std::string, std::unique_ptr<Module::Configuration>>& configPair : *configs) {
        std::string name = configPair.first;
        if (auto instance = createModule(name, std::move(configPair.second), router); instance) {
            moduleInstances.push_back(std::move(instance));
        }
    }

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
