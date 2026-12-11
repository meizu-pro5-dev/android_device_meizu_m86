/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <AndroidKeyMintDevice.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <memory>

namespace aidl::android::hardware::security::keymint {

class M86KeyMintDevice : public AndroidKeyMintDevice {
  public:
    explicit M86KeyMintDevice(std::shared_ptr<::m86::tee::GatekeeperTaClient> ta_client,
                              SecurityLevel securityLevel = SecurityLevel::SOFTWARE);
    ~M86KeyMintDevice() override = default;

    ScopedAStatus getHardwareInfo(KeyMintHardwareInfo* info) override;
};

}  // namespace aidl::android::hardware::security::keymint
