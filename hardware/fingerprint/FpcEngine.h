/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Serialized TrustZone FPC1150B engine (0401.tlbin + 0702.tlbin Secure SPI4)
 * with CDD 7.3.10 persistent lockout, TrustZone HAT resetLockout verification,
 * and interrupt-driven idle mBack navigation (/dev/uinput KEY_BACK).
 */

#pragma once

#include <aidl/android/hardware/biometrics/fingerprint/ISessionCallback.h>
#include <aidl/android/hardware/keymaster/HardwareAuthToken.h>
#include <m86/tee/gatekeeper_ta_client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "FpcTacApi.h"
#include "LockoutTracker.h"
#include "UinputNav.h"

namespace m86::fp {

namespace aidl_fp = ::aidl::android::hardware::biometrics::fingerprint;
namespace aidl_km = ::aidl::android::hardware::keymaster;

class FpcEngine {
  public:
    static constexpr int32_t kMaxEnrollmentsPerUser = 5;

    FpcEngine();
    ~FpcEngine();

    FpcEngine(const FpcEngine&) = delete;
    FpcEngine& operator=(const FpcEngine&) = delete;

    // Enqueues a serialized task onto the worker thread, interrupting idle
    // mBack navigation immediately if active.
    void EnqueueTask(std::function<void()> task);

    // Signals the active sensor capture/wait (or idle nav) to cancel immediately.
    void CancelSensor();

    // Signals cancellation only if |flag| belongs to the currently executing operation.
    void CancelOperation(const std::shared_ptr<std::atomic<bool>>& flag);

    // Clears any pending sensor cancel once a task finishes.
    void ClearCancelIfArmed();

    // Session operations (always invoked on the serialized worker thread).
    void GenerateChallenge(int32_t user_id, const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void RevokeChallenge(int32_t user_id, int64_t challenge,
                         const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void Enroll(int32_t user_id, const aidl_km::HardwareAuthToken& hat,
                const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void Authenticate(int32_t user_id, int64_t operation_id,
                      const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                      const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void DetectInteraction(int32_t user_id,
                           const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                           const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void EnumerateEnrollments(int32_t user_id,
                              const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void RemoveEnrollments(int32_t user_id, const std::vector<int32_t>& enrollment_ids,
                           const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void GetAuthenticatorId(int32_t user_id,
                            const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void InvalidateAuthenticatorId(int32_t user_id,
                                   const std::shared_ptr<aidl_fp::ISessionCallback>& cb);
    void ResetLockout(int32_t user_id, const aidl_km::HardwareAuthToken& hat,
                      const std::shared_ptr<aidl_fp::ISessionCallback>& cb);

    std::string DumpStatus() const;

  private:
    void WorkerLoop();
    void RunIdleNavStep();
    int NavSendSensorCmd(uint32_t cmd, int32_t* out_response);
    int NavWaitFingerDown();
    int NavWaitFingerLost();
    void ArmCancelLocked();
    void ClearCancelLocked();
    bool EnsureTeeInitializedLocked();
    void ReleaseTeeLocked();
    bool EnsureUserLoadedLocked(int32_t user_id);
    std::string UserDbPath(int32_t user_id) const;
    int64_t MonotonicNowMs() const;
    void StoreDbLocked(int32_t user_id);

    static hw_auth_token_t AidlToLegacyHat(const aidl_km::HardwareAuthToken& in);
    static aidl_km::HardwareAuthToken LegacyToAidlHat(const hw_auth_token_t& in);
    static bool IsAllZero(const uint8_t* data, size_t len);

    FpcTacApi api_;
    fpc_tee_t* tee_ = nullptr;
    fpc_tee_sensor_t* sensor_ = nullptr;
    fpc_tee_bio_t* bio_ = nullptr;
    bool tee_ready_ = false;
    int32_t loaded_user_id_ = -1;

    std::unordered_set<int64_t> active_challenges_;
    LockoutTracker lockout_;
    UinputNav uinput_;
    std::unique_ptr<::m86::tee::GatekeeperTaClient> gk_ta_;

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::queue<std::function<void()>> tasks_;
    bool stop_worker_ = false;
    bool in_idle_nav_ = false;
    bool cancel_armed_ = false;
    bool nav_need_finger_clear_ = true;
    std::weak_ptr<std::atomic<bool>> active_cancel_flag_;
    std::atomic<bool> nav_interrupted_{false};
    std::atomic<bool> tee_ready_atomic_{false};
    std::atomic<int32_t> dump_user_id_{-1};
    std::atomic<uint32_t> dump_failed_attempts_{0};

    std::thread worker_thread_;
};

}  // namespace m86::fp
