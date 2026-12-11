/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include "FpcEngine.h"

#include <aidl/android/hardware/biometrics/fingerprint/AcquiredInfo.h>
#include <aidl/android/hardware/biometrics/fingerprint/Error.h>
#include <aidl/android/hardware/keymaster/HardwareAuthenticatorType.h>
#include <android-base/logging.h>
#include <endian.h>
#include <sys/stat.h>

#include <chrono>
#include <cinttypes>
#include <cstring>
#include <sstream>

namespace m86::fp {

namespace {

using aidl_fp::AcquiredInfo;
using aidl_fp::Error;

// Maximum touch duration for a light-touch mBack tap (matches Flyme 8 nav_loop 500 ms).
constexpr int64_t kMbackMaxTapMs = 500;
// Maximum age of a Gatekeeper HAT accepted by resetLockout() (10 minutes).
constexpr uint64_t kMaxResetLockoutHatAgeMs = 10ULL * 60ULL * 1000ULL;
constexpr uint64_t kMaxFutureSkewMs = 5000ULL;

// Non-null callback passed as func_finger_lost to fpc_tee_capture_image() when
// we want lib_fpc_tac_shared.so to wait for finger lift before the next capture.
void NoopFingerLiftCallback(int /*unused*/) {}

}  // namespace

FpcEngine::FpcEngine() : gk_ta_(std::make_unique<::m86::tee::GatekeeperTaClient>()) {
    uinput_.Init();
    worker_thread_ = std::thread(&FpcEngine::WorkerLoop, this);
}

FpcEngine::~FpcEngine() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        stop_worker_ = true;
    }
    CancelSensor();
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    ReleaseTeeLocked();
    uinput_.Close();
}

void FpcEngine::ArmCancelLocked() {
    // Strictly 1-to-1 paired with ClearCancelLocked(): lib_fpc_tac_shared's
    // fpc_tee_clear_cancel() performs a blocking read(pipe[0], 1) while holding
    // sensor->mutex, so writing >1 byte desyncs the pipe and clearing without a
    // prior set_cancel permanently deadlocks.
    if (tee_ready_atomic_.load(std::memory_order_acquire) && sensor_ != nullptr &&
        api_.sensor_set_cancel != nullptr && !cancel_armed_) {
        api_.sensor_set_cancel(sensor_);
        cancel_armed_ = true;
    }
}

void FpcEngine::ClearCancelLocked() {
    if (tee_ready_atomic_.load(std::memory_order_acquire) && sensor_ != nullptr &&
        api_.sensor_clear_cancel != nullptr && cancel_armed_) {
        api_.sensor_clear_cancel(sensor_);
        cancel_armed_ = false;
    }
}

void FpcEngine::ClearCancelIfArmed() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    ClearCancelLocked();
}

void FpcEngine::EnqueueTask(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (stop_worker_) return;
        tasks_.push(std::move(task));
        nav_interrupted_.store(true, std::memory_order_release);
        // Only interrupt the sensor when it is parked in idle mBack navigation;
        // never cancel an in-flight Enroll/Authenticate or a newly queued task.
        if (in_idle_nav_) {
            ArmCancelLocked();
        }
    }
    queue_cv_.notify_one();
}

void FpcEngine::CancelSensor() {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    nav_interrupted_.store(true, std::memory_order_release);
    ArmCancelLocked();
}

int64_t FpcEngine::MonotonicNowMs() const {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::string FpcEngine::UserDbPath(int32_t user_id) const {
    return "/data/vendor_de/" + std::to_string(user_id) + "/fpdata/user.db";
}

bool FpcEngine::IsAllZero(const uint8_t* data, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) acc |= data[i];
    return acc == 0;
}

hw_auth_token_t FpcEngine::AidlToLegacyHat(const aidl_km::HardwareAuthToken& in) {
    hw_auth_token_t out{};
    out.version = HW_AUTH_TOKEN_VERSION;
    out.challenge = static_cast<uint64_t>(in.challenge);
    out.user_id = static_cast<uint64_t>(in.userId);
    out.authenticator_id = static_cast<uint64_t>(in.authenticatorId);
    out.authenticator_type = htobe32(static_cast<uint32_t>(in.authenticatorType));
    out.timestamp = htobe64(static_cast<uint64_t>(in.timestamp.milliSeconds));
    if (in.mac.size() == sizeof(out.hmac)) {
        std::memcpy(out.hmac, in.mac.data(), sizeof(out.hmac));
    }
    return out;
}

aidl_km::HardwareAuthToken FpcEngine::LegacyToAidlHat(const hw_auth_token_t& in) {
    aidl_km::HardwareAuthToken out{};
    out.challenge = static_cast<int64_t>(in.challenge);
    out.userId = static_cast<int64_t>(in.user_id);
    out.authenticatorId = static_cast<int64_t>(in.authenticator_id);
    out.authenticatorType =
            static_cast<aidl_km::HardwareAuthenticatorType>(be32toh(in.authenticator_type));
    out.timestamp.milliSeconds = static_cast<int64_t>(be64toh(in.timestamp));
    out.mac.assign(std::begin(in.hmac), std::end(in.hmac));
    return out;
}

bool FpcEngine::EnsureTeeInitializedLocked() {
    if (tee_ready_) return true;

    if (!api_.Load()) {
        return false;
    }

    tee_ = api_.tee_init();
    if (tee_ == nullptr) {
        LOG(ERROR) << "fpc_tee_init() failed";
        return false;
    }
    api_.tee_print_build_info(tee_);

    sensor_ = api_.sensor_init(tee_);
    if (sensor_ == nullptr) {
        LOG(ERROR) << "fpc_tee_sensor_init() failed";
        ReleaseTeeLocked();
        return false;
    }

    bio_ = api_.bio_init(tee_);
    if (bio_ == nullptr) {
        LOG(ERROR) << "fpc_tee_bio_init() failed";
        ReleaseTeeLocked();
        return false;
    }

    const int rc = api_.init_hw_auth(tee_);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_init_hw_auth() failed: " << rc << " (" << api_.error_str(rc) << ")";
        ReleaseTeeLocked();
        return false;
    }

    tee_ready_ = true;
    tee_ready_atomic_.store(true, std::memory_order_release);
    LOG(INFO) << "TrustZone FPC1150B TA (0401.tlbin + 0702.tlbin Secure SPI4) initialized";
    return true;
}

void FpcEngine::ReleaseTeeLocked() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        tee_ready_atomic_.store(false, std::memory_order_release);
        cancel_armed_ = false;
        in_idle_nav_ = false;
    }
    tee_ready_ = false;
    loaded_user_id_ = -1;
    dump_user_id_.store(-1, std::memory_order_relaxed);
    if (bio_ != nullptr && api_.bio_release != nullptr) {
        api_.bio_release(bio_);
        bio_ = nullptr;
    }
    if (sensor_ != nullptr && api_.sensor_release != nullptr) {
        api_.sensor_release(sensor_);
        sensor_ = nullptr;
    }
    if (tee_ != nullptr && api_.tee_release != nullptr) {
        api_.tee_release(tee_);
        tee_ = nullptr;
    }
}

bool FpcEngine::EnsureUserLoadedLocked(int32_t user_id) {
    if (!EnsureTeeInitializedLocked()) return false;

    lockout_.LoadForUser(user_id);
    dump_failed_attempts_.store(lockout_.failed_attempts(), std::memory_order_relaxed);
    if (loaded_user_id_ == user_id) {
        return true;
    }

    const std::string dir = "/data/vendor_de/" + std::to_string(user_id) + "/fpdata";
    mkdir(dir.c_str(), 0700);

    int rc = api_.set_gid(bio_, user_id);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_set_gid(" << user_id << ") failed: " << rc;
        return false;
    }

    const std::string db_path = UserDbPath(user_id);
    struct stat st{};
    if (stat(db_path.c_str(), &st) == 0 && st.st_size > 0) {
        rc = api_.load_template_db(bio_, db_path.c_str());
        if (rc != 0) {
            LOG(WARNING) << "fpc_tee_load_template_db(" << db_path << ") failed (" << rc
                         << "), falling back to empty DB";
            rc = api_.load_empty_db(bio_);
        }
    } else {
        rc = api_.load_empty_db(bio_);
    }

    if (rc != 0) {
        LOG(ERROR) << "Failed to initialize template DB for user " << user_id << ": " << rc;
        return false;
    }

    loaded_user_id_ = user_id;
    dump_user_id_.store(user_id, std::memory_order_relaxed);
    LOG(INFO) << "Loaded FPC1150B template DB for user " << user_id;
    return true;
}

void FpcEngine::StoreDbLocked(int32_t user_id) {
    const std::string db_path = UserDbPath(user_id);
    const int rc = api_.store_template_db(bio_, db_path.c_str());
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_store_template_db(" << db_path << ") failed: " << rc;
    }
}

void FpcEngine::WorkerLoop() {
    // Allow mcDriverDaemon / m86-fp-secbuf.ko to settle on boot so idle mBack
    // navigation comes online automatically even without enrolled fingerprints.
    for (int attempt = 0; attempt < 20; ++attempt) {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (stop_worker_) return;
            if (!tasks_.empty()) break;
        }
        if (EnsureTeeInitializedLocked()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            if (stop_worker_) break;
            if (!tasks_.empty()) {
                task = std::move(tasks_.front());
                tasks_.pop();
                in_idle_nav_ = false;
                // Drain any cancel byte that woke RunIdleNavStep() before starting the task.
                ClearCancelLocked();
            } else if (!tee_ready_) {
                queue_cv_.wait(lock, [this] { return stop_worker_ || !tasks_.empty(); });
                continue;
            } else {
                // Drain any stale cancel byte before entering idle mBack navigation.
                ClearCancelLocked();
                nav_interrupted_.store(false, std::memory_order_release);
                in_idle_nav_ = true;
            }
        }

        if (task) {
            task();
            // Drain any cancel byte that ended a canceled Enroll/Authenticate.
            ClearCancelIfArmed();
            continue;
        }

        // Idle state: interrupt-driven zero-CPU mBack capacitive touch loop.
        RunIdleNavStep();
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            in_idle_nav_ = false;
            ClearCancelLocked();
        }
    }
}

void FpcEngine::RunIdleNavStep() {
    if (!tee_ready_ || sensor_ == nullptr) return;

    const int down_rc = api_.wait_finger_down(sensor_, nullptr);
    if (down_rc != 0) {
        if (down_rc != -FPC_ERROR_CANCELLED && !nav_interrupted_.load(std::memory_order_acquire)) {
            LOG(WARNING) << "Idle mBack wait_finger_down returned " << down_rc << " ("
                         << api_.error_str(down_rc) << "); backing off 500 ms";
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds(500),
                               [this] { return stop_worker_ || !tasks_.empty(); });
        }
        return;
    }

    const int64_t down_ms = MonotonicNowMs();
    // fpc_tee_wait_finger_lost() invokes its callback unconditionally after 2 s hold
    // and on finger lift (no NULL check in lib_fpc_tac_shared.so); always pass a valid cb.
    const int lost_rc = api_.wait_finger_lost(sensor_, &NoopFingerLiftCallback);
    if (lost_rc != 0 || nav_interrupted_.load(std::memory_order_acquire)) {
        return;
    }

    const int64_t duration_ms = MonotonicNowMs() - down_ms;
    if (duration_ms >= 0 && duration_ms <= kMbackMaxTapMs && uinput_.ShouldEmitBack()) {
        uinput_.EmitBackClick();
    }
}

void FpcEngine::GenerateChallenge(int32_t user_id,
                                  const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    uint64_t challenge = 0;
    const int rc = api_.get_enrol_challenge(tee_, &challenge);
    if (rc != 0 || challenge == 0) {
        LOG(ERROR) << "fpc_tee_get_enrol_challenge() failed: " << rc;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    active_challenges_.insert(static_cast<int64_t>(challenge));
    cb->onChallengeGenerated(static_cast<int64_t>(challenge));
}

void FpcEngine::RevokeChallenge(int32_t /*user_id*/, int64_t challenge,
                                const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    active_challenges_.erase(challenge);
    cb->onChallengeRevoked(challenge);
}

void FpcEngine::Enroll(int32_t user_id, const aidl_km::HardwareAuthToken& hat,
                       const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                       const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    if (cancel_flag->load(std::memory_order_acquire)) {
        cb->onError(Error::CANCELED, 0);
        return;
    }

    // Verify challenge is active and authorize HAT inside 0401.tlbin TrustZone TA.
    if (hat.mac.size() != sizeof(hw_auth_token_t::hmac) ||
        active_challenges_.find(hat.challenge) == active_challenges_.end()) {
        LOG(ERROR) << "Enroll rejected: invalid or unknown challenge in HAT";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    const hw_auth_token_t legacy_hat = AidlToLegacyHat(hat);
    int rc = api_.authorize_enrol(tee_, &legacy_hat);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_authorize_enrol() rejected HAT: " << rc << " ("
                   << api_.error_str(rc) << ")";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    uint32_t existing_ids[kMaxEnrollmentsPerUser] = {};
    uint32_t count = kMaxEnrollmentsPerUser;
    rc = api_.get_finger_ids(bio_, &count, existing_ids);
    if (rc == 0 && count >= static_cast<uint32_t>(kMaxEnrollmentsPerUser)) {
        LOG(WARNING) << "Enroll rejected: already at max enrollments (" << count << ")";
        cb->onError(Error::NO_SPACE, 0);
        return;
    }

    rc = api_.begin_enrol(bio_);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_begin_enrol() failed: " << rc;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    bool completed = false;
    bool need_lift = false;
    Error terminal_err = Error::UNKNOWN;

    while (!cancel_flag->load(std::memory_order_acquire)) {
        const int cap = api_.capture_image(sensor_, need_lift ? &NoopFingerLiftCallback : nullptr,
                                           nullptr);
        if (cancel_flag->load(std::memory_order_acquire) || cap == -FPC_ERROR_CANCELLED) {
            terminal_err = Error::CANCELED;
            break;
        }
        if (cap == FPC_CAPTURE_FINGER_LOST) {
            cb->onAcquired(AcquiredInfo::TOO_FAST, 0);
            need_lift = false;
            continue;
        }
        if (cap < 0) {
            LOG(ERROR) << "Enroll capture_image failed: " << cap << " (" << api_.error_str(cap)
                       << ")";
            terminal_err = Error::HW_UNAVAILABLE;
            break;
        }
        if (cap != FPC_CAPTURE_OK) {
            // Handles FPC_CAPTURE_BAD_QUALITY (2), FPC_QUALIFY_REPEAT (3),
            // and FPC_QUALIFY_CAPTURE_ABORT (4) without invoking enrol() on invalid frame.
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            need_lift = true;
            continue;
        }

        need_lift = true;
        uint32_t remaining = 0;
        const int enr = api_.enrol(bio_, &remaining);
        if (enr == -FPC_ERROR_CANCELLED || cancel_flag->load(std::memory_order_acquire)) {
            terminal_err = Error::CANCELED;
            break;
        }
        if (enr < 0) {
            LOG(ERROR) << "fpc_tee_enrol() failed: " << enr << " (" << api_.error_str(enr) << ")";
            terminal_err = Error::UNABLE_TO_PROCESS;
            break;
        }

        switch (enr) {
            case FPC_ENROL_COMPLETED:
                cb->onAcquired(AcquiredInfo::GOOD, 0);
                completed = true;
                break;
            case FPC_ENROL_PROGRESS:
                cb->onAcquired(AcquiredInfo::GOOD, 0);
                cb->onEnrollmentProgress(0, static_cast<int32_t>(remaining));
                break;
            case FPC_ENROL_IMAGE_LOW_COVERAGE:
                cb->onAcquired(AcquiredInfo::PARTIAL, 0);
                break;
            case FPC_ENROL_IMAGE_TOO_SIMILAR:
            case FPC_ENROL_FAILED_ALREADY_ENROLED:
                cb->onAcquired(AcquiredInfo::IMMOBILE, 0);
                break;
            case FPC_ENROL_IMAGE_LOW_QUALITY:
                cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
                break;
            case FPC_ENROL_FAILED_COULD_NOT_COMPLETE:
            default:
                LOG(ERROR) << "fpc_tee_enrol() returned unrecoverable status " << enr;
                terminal_err = Error::UNABLE_TO_PROCESS;
                break;
        }
        if (completed || terminal_err != Error::UNKNOWN) {
            break;
        }
    }

    if (cancel_flag->load(std::memory_order_acquire) && !completed) {
        terminal_err = Error::CANCELED;
    }

    uint32_t fid = 0;
    const int end_rc = api_.end_enrol(bio_, &fid);
    if (!completed) {
        if (end_rc == 0 && fid != 0) {
            api_.delete_template(bio_, fid);
        }
        cb->onError(terminal_err == Error::UNKNOWN ? Error::UNABLE_TO_PROCESS : terminal_err, 0);
        return;
    }

    if (end_rc != 0 || fid == 0) {
        LOG(ERROR) << "fpc_tee_end_enrol() failed: rc=" << end_rc << " fid=" << fid;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    StoreDbLocked(user_id);
    LOG(INFO) << "Enrolled fingerprint id=" << fid << " for user " << user_id;
    cb->onEnrollmentProgress(static_cast<int32_t>(fid), 0);
}

void FpcEngine::Authenticate(int32_t user_id, int64_t operation_id,
                             const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                             const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    if (cancel_flag->load(std::memory_order_acquire)) {
        cb->onError(Error::CANCELED, 0);
        return;
    }

    bool just_cleared = false;
    LockoutStatus ls = lockout_.GetStatus(MonotonicNowMs(), &just_cleared);
    if (just_cleared) {
        cb->onLockoutCleared();
    }
    if (ls.mode == LockoutMode::PERMANENT) {
        cb->onLockoutPermanent();
        return;
    }
    if (ls.mode == LockoutMode::TIMED) {
        cb->onLockoutTimed(ls.remaining_ms);
        return;
    }

    uint32_t ids[kMaxEnrollmentsPerUser] = {};
    uint32_t count = kMaxEnrollmentsPerUser;
    if (api_.get_finger_ids(bio_, &count, ids) != 0 || count == 0) {
        LOG(WARNING) << "Authenticate requested with 0 enrolled fingerprints for user " << user_id;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    const int chal_rc = api_.set_auth_challenge(tee_, static_cast<uint64_t>(operation_id));
    if (chal_rc != 0) {
        LOG(ERROR) << "fpc_tee_set_auth_challenge() failed: " << chal_rc;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    bool need_lift = false;
    while (!cancel_flag->load(std::memory_order_acquire)) {
        const int cap = api_.capture_image(sensor_, need_lift ? &NoopFingerLiftCallback : nullptr,
                                           nullptr);
        if (cancel_flag->load(std::memory_order_acquire) || cap == -FPC_ERROR_CANCELLED) {
            cb->onError(Error::CANCELED, 0);
            return;
        }
        if (cap == FPC_CAPTURE_FINGER_LOST) {
            cb->onAcquired(AcquiredInfo::TOO_FAST, 0);
            need_lift = false;
            continue;
        }
        if (cap < 0) {
            LOG(ERROR) << "Authenticate capture_image failed: " << cap << " ("
                       << api_.error_str(cap) << ")";
            cb->onError(Error::HW_UNAVAILABLE, 0);
            return;
        }
        if (cap != FPC_CAPTURE_OK) {
            // Handles FPC_CAPTURE_BAD_QUALITY (2), FPC_QUALIFY_REPEAT (3),
            // and FPC_QUALIFY_CAPTURE_ABORT (4) without consuming a lockout attempt.
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            need_lift = true;
            continue;
        }

        need_lift = true;
        uint32_t fid = 0;
        const int id_rc = api_.identify(bio_, &fid);
        if (cancel_flag->load(std::memory_order_acquire) || id_rc == -FPC_ERROR_CANCELLED) {
            cb->onError(Error::CANCELED, 0);
            return;
        }
        if (id_rc < 0) {
            LOG(ERROR) << "fpc_tee_identify() failed: " << id_rc << " (" << api_.error_str(id_rc)
                       << ")";
            cb->onError(Error::UNABLE_TO_PROCESS, 0);
            return;
        }
        if (id_rc == 2) {
            // Low-quality image: guide user without burning a lockout attempt.
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            continue;
        }

        cb->onAcquired(AcquiredInfo::GOOD, 0);

        if (fid != 0) {
            hw_auth_token_t legacy_hat{};
            const int hat_rc = api_.get_auth_result(tee_, &legacy_hat);
            if (hat_rc != 0 || IsAllZero(legacy_hat.hmac, sizeof(legacy_hat.hmac))) {
                LOG(ERROR) << "fpc_tee_get_auth_result() failed or returned empty HMAC: " << hat_rc;
                cb->onError(Error::UNABLE_TO_PROCESS, 0);
                return;
            }

            lockout_.Reset();
            dump_failed_attempts_.store(0, std::memory_order_relaxed);
            cb->onAuthenticationSucceeded(static_cast<int32_t>(fid), LegacyToAidlHat(legacy_hat));

            uint32_t updated = 0;
            if (api_.update_template(bio_, &updated) == 0 && updated != 0) {
                StoreDbLocked(user_id);
            }
            return;
        }

        // Fingerprint did not match any enrolled template.
        cb->onAuthenticationFailed();
        ls = lockout_.RecordFailure(MonotonicNowMs());
        dump_failed_attempts_.store(ls.failed_attempts, std::memory_order_relaxed);
        if (ls.mode == LockoutMode::PERMANENT) {
            LOG(WARNING) << "User " << user_id << " entered permanent fingerprint lockout";
            cb->onLockoutPermanent();
            return;
        }
        if (ls.mode == LockoutMode::TIMED) {
            LOG(WARNING) << "User " << user_id << " entered " << ls.remaining_ms
                         << " ms timed fingerprint lockout";
            cb->onLockoutTimed(ls.remaining_ms);
            return;
        }
    }

    cb->onError(Error::CANCELED, 0);
}

void FpcEngine::EnumerateEnrollments(int32_t user_id,
                                     const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    uint32_t ids[kMaxEnrollmentsPerUser] = {};
    uint32_t count = kMaxEnrollmentsPerUser;
    const int rc = api_.get_finger_ids(bio_, &count, ids);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_get_finger_ids() failed: " << rc;
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    std::vector<int32_t> out;
    out.reserve(count);
    for (uint32_t i = 0; i < count && i < static_cast<uint32_t>(kMaxEnrollmentsPerUser); ++i) {
        out.push_back(static_cast<int32_t>(ids[i]));
    }
    cb->onEnrollmentsEnumerated(out);
}

void FpcEngine::RemoveEnrollments(int32_t user_id, const std::vector<int32_t>& enrollment_ids,
                                  const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    std::vector<int32_t> removed;
    for (int32_t id : enrollment_ids) {
        const int rc = api_.delete_template(bio_, static_cast<uint32_t>(id));
        if (rc == 0) {
            removed.push_back(id);
        } else {
            LOG(WARNING) << "fpc_tee_delete_template(" << id << ") returned " << rc;
        }
    }
    if (!removed.empty()) {
        StoreDbLocked(user_id);
    }
    cb->onEnrollmentsRemoved(removed);
}

void FpcEngine::GetAuthenticatorId(int32_t user_id,
                                   const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onAuthenticatorIdRetrieved(0);
        return;
    }
    uint32_t ids[kMaxEnrollmentsPerUser] = {};
    uint32_t count = kMaxEnrollmentsPerUser;
    if (api_.get_finger_ids(bio_, &count, ids) != 0 || count == 0) {
        cb->onAuthenticatorIdRetrieved(0);
        return;
    }
    uint64_t auth_id = 0;
    const int rc = api_.get_template_db_id(bio_, &auth_id);
    if (rc != 0) {
        LOG(ERROR) << "fpc_tee_get_template_db_id() failed: " << rc;
        auth_id = 0;
    }
    cb->onAuthenticatorIdRetrieved(static_cast<int64_t>(auth_id));
}

void FpcEngine::InvalidateAuthenticatorId(int32_t user_id,
                                          const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    uint64_t auth_id = 0;
    api_.get_template_db_id(bio_, &auth_id);
    cb->onAuthenticatorIdInvalidated(static_cast<int64_t>(auth_id));
}

void FpcEngine::ResetLockout(int32_t user_id, const aidl_km::HardwareAuthToken& hat,
                             const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    if (!EnsureUserLoadedLocked(user_id)) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    if (hat.mac.size() != sizeof(hw_auth_token_t::hmac) || hat.timestamp.milliSeconds <= 0) {
        LOG(ERROR) << "resetLockout rejected: malformed HardwareAuthToken";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    const hw_auth_token_t legacy_hat = AidlToLegacyHat(hat);
    if (!gk_ta_->VerifyAuthTokenHmac(reinterpret_cast<const uint8_t*>(&legacy_hat),
                                     offsetof(hw_auth_token_t, hmac), legacy_hat.hmac)) {
        LOG(ERROR) << "resetLockout rejected: TrustZone HMAC-SHA256 verification failed";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    uint64_t tz_now_ms = 0;
    if (!gk_ta_->GetMillisecondsSinceBoot(&tz_now_ms)) {
        LOG(ERROR) << "resetLockout rejected: unable to read TrustZone uptime";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    const uint64_t hat_ms = static_cast<uint64_t>(hat.timestamp.milliSeconds);
    const bool expired = (tz_now_ms >= hat_ms)
                                 ? ((tz_now_ms - hat_ms) > kMaxResetLockoutHatAgeMs)
                                 : ((hat_ms - tz_now_ms) > kMaxFutureSkewMs);
    if (expired) {
        LOG(ERROR) << "resetLockout rejected: HAT timestamp expired (hat=" << hat_ms
                   << ", now=" << tz_now_ms << ")";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }

    lockout_.Reset();
    dump_failed_attempts_.store(0, std::memory_order_relaxed);
    LOG(INFO) << "Cleared fingerprint lockout for user " << user_id
              << " via TrustZone-verified HAT";
    cb->onLockoutCleared();
}

std::string FpcEngine::DumpStatus() const {
    std::ostringstream oss;
    oss << "M86 Class 3 STRONG Fingerprint HAL (FPC1150B 0401.tlbin + 0702.tlbin Secure SPI4)\n";
    oss << "  tee_ready=" << (tee_ready_atomic_.load(std::memory_order_acquire) ? "true" : "false")
        << "\n";
    oss << "  loaded_user_id=" << dump_user_id_.load(std::memory_order_relaxed) << "\n";
    oss << "  failed_attempts=" << dump_failed_attempts_.load(std::memory_order_relaxed) << "\n";
    oss << "  mback_nav_enabled=" << (uinput_.IsKeyDisablerAllowingNav() ? "true" : "false")
        << "\n";
    return oss.str();
}

}  // namespace m86::fp
