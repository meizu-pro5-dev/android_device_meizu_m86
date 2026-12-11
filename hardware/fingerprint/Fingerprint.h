/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/biometrics/fingerprint/BnFingerprint.h>

#include <memory>
#include <mutex>

#include "FpcEngine.h"
#include "Session.h"

namespace aidl::android::hardware::biometrics::fingerprint {

class M86Fingerprint : public BnFingerprint {
  public:
    M86Fingerprint();
    ~M86Fingerprint() override = default;

    ndk::ScopedAStatus getSensorProps(std::vector<SensorProps>* out) override;
    ndk::ScopedAStatus createSession(int32_t sensor_id, int32_t user_id,
                                     const std::shared_ptr<ISessionCallback>& cb,
                                     std::shared_ptr<ISession>* out) override;
    binder_status_t dump(int fd, const char** args, uint32_t num_args) override;

  private:
    std::mutex session_mutex_;
    std::unique_ptr<::m86::fp::FpcEngine> engine_;
    std::shared_ptr<M86Session> session_;
};

}  // namespace aidl::android::hardware::biometrics::fingerprint
