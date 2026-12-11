/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/gatekeeper/BnGatekeeper.h>

#include <cstdint>
#include <mutex>
#include <vector>

#include "TeeGateKeeper.h"

namespace aidl::android::hardware::gatekeeper {

class M86GatekeeperService : public BnGatekeeper {
  public:
    explicit M86GatekeeperService(::m86::gatekeeper::TeeGateKeeper& impl);
    ~M86GatekeeperService() override = default;

    ::ndk::ScopedAStatus enroll(int32_t uid,
                                const std::vector<uint8_t>& currentPasswordHandle,
                                const std::vector<uint8_t>& currentPassword,
                                const std::vector<uint8_t>& desiredPassword,
                                GatekeeperEnrollResponse* rsp) override;

    ::ndk::ScopedAStatus verify(int32_t uid, int64_t challenge,
                                const std::vector<uint8_t>& enrolledPasswordHandle,
                                const std::vector<uint8_t>& providedPassword,
                                GatekeeperVerifyResponse* rsp) override;

    ::ndk::ScopedAStatus deleteUser(int32_t uid) override;
    ::ndk::ScopedAStatus deleteAllUsers() override;

  private:
    ::m86::gatekeeper::TeeGateKeeper& impl_;
    std::mutex mutex_;
};

}  // namespace aidl::android::hardware::gatekeeper
