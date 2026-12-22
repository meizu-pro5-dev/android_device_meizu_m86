/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <aidl/android/hardware/biometrics/fingerprint/BnSession.h>
#include <aidl/android/hardware/biometrics/fingerprint/ISessionCallback.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include "FpcEngine.h"

namespace aidl::android::hardware::biometrics::fingerprint {

namespace common = ::aidl::android::hardware::biometrics::common;
namespace keymaster = ::aidl::android::hardware::keymaster;

class M86Session : public BnSession {
  public:
    M86Session(int32_t sensor_id, int32_t user_id, std::shared_ptr<ISessionCallback> cb,
               ::m86::fp::FpcEngine* engine);
    ~M86Session() override;

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus enroll(const keymaster::HardwareAuthToken& hat,
                              std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus authenticate(int64_t operation_id,
                                    std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& enrollment_ids) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const keymaster::HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;

    ndk::ScopedAStatus onPointerDown(int32_t pointer_id, int32_t x, int32_t y, float minor,
                                     float major) override;
    ndk::ScopedAStatus onPointerUp(int32_t pointer_id) override;
    ndk::ScopedAStatus onUiReady() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operation_id, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enrollWithContext(
            const keymaster::HardwareAuthToken& hat, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus onPointerDownWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus onPointerUpWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus onContextChanged(const common::OperationContext& context) override;
    ndk::ScopedAStatus onPointerCancelWithContext(const PointerContext& context) override;
    ndk::ScopedAStatus setIgnoreDisplayTouches(bool should_ignore) override;

    binder_status_t linkToDeath(AIBinder* binder);
    bool isClosed() const { return closed_->load(std::memory_order_acquire); }

  private:
    static void OnClientDied(void* cookie);
    static void OnClientUnlinked(void* cookie);
    void TrackCancelFlag(const std::shared_ptr<std::atomic<bool>>& flag);

    int32_t sensor_id_;
    int32_t user_id_;
    std::shared_ptr<ISessionCallback> cb_;
    ::m86::fp::FpcEngine* engine_;
    std::shared_ptr<std::atomic<bool>> closed_;
    std::mutex op_mutex_;
    std::vector<std::weak_ptr<std::atomic<bool>>> cancel_flags_;
    AIBinder_DeathRecipient* death_recipient_ = nullptr;
    void* death_cookie_ = nullptr;
};

}  // namespace aidl::android::hardware::biometrics::fingerprint
