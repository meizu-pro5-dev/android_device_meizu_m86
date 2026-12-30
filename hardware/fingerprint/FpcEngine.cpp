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
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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
constexpr int kMaxConsecutiveSensorErrors = 5;
constexpr char kFpcWakeupEnableSysfs[] = "/sys/bus/spi/devices/spi4.0/wakeup_enable";

// Non-null callback passed as func_finger_lost to fpc_tee_capture_image() when
// we want lib_fpc_tac_shared.so to wait for finger lift before the next capture.
void NoopFingerLiftCallback(int /*unused*/) {}

void WriteSysfsWakeup(const char* value) {
    const int fd = open(kFpcWakeupEnableSysfs, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        PLOG(WARNING) << "Failed to open " << kFpcWakeupEnableSysfs << " for \"" << value << "\"";
        return;
    }
    const ssize_t len = static_cast<ssize_t>(std::strlen(value));
    if (write(fd, value, len) != len) {
        PLOG(WARNING) << "Failed to write \"" << value << "\" to " << kFpcWakeupEnableSysfs;
    }
    close(fd);
}

void SleepCancelableMs(int ms, const std::shared_ptr<std::atomic<bool>>& cancel_flag) {
    constexpr int kStepMs = 10;
    for (int elapsed = 0; elapsed < ms; elapsed += kStepMs) {
        if (cancel_flag->load(std::memory_order_acquire)) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kStepMs));
    }
}

class ActiveCancelGuard {
  public:
    ActiveCancelGuard(std::mutex& mutex, std::weak_ptr<std::atomic<bool>>& slot,
                      const std::shared_ptr<std::atomic<bool>>& flag)
        : mutex_(mutex), slot_(slot) {
        std::lock_guard<std::mutex> lock(mutex_);
        slot_ = flag;
    }
    ~ActiveCancelGuard() {
        std::lock_guard<std::mutex> lock(mutex_);
        slot_.reset();
    }

    ActiveCancelGuard(const ActiveCancelGuard&) = delete;
    ActiveCancelGuard& operator=(const ActiveCancelGuard&) = delete;

  private:
    std::mutex& mutex_;
    std::weak_ptr<std::atomic<bool>>& slot_;
};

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
    if (auto active = active_cancel_flag_.lock(); active != nullptr) {
        active->store(true, std::memory_order_release);
    }
    nav_interrupted_.store(true, std::memory_order_release);
    ArmCancelLocked();
}

void FpcEngine::CancelOperation(const std::shared_ptr<std::atomic<bool>>& flag) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto active = active_cancel_flag_.lock();
    if (active != nullptr && active.get() == flag.get()) {
        ArmCancelLocked();
    }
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
    nav_need_finger_clear_ = true;
    tee_ready_atomic_.store(true, std::memory_order_release);
    // Kernel fpc1155_mback boots with wakeup_enabled=true; disable it once TEE
    // initializes so devices with 0 enrolled prints do not spuriously wake from
    // S2R in pocket (capture_image and DetectInteraction re-arm wakeup as needed).
    WriteSysfsWakeup("disable");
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

    bool sensor_sleeping_for_screen_off = false;
    while (true) {
        std::function<void()> task;
        bool should_sleep_idle = false;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            if (stop_worker_) break;
            if (!tasks_.empty()) {
                task = std::move(tasks_.front());
                tasks_.pop();
                in_idle_nav_ = false;
                nav_need_finger_clear_ = true;
                sensor_sleeping_for_screen_off = false;
                // Drain any cancel byte that woke RunIdleNavStep() before starting the task.
                ClearCancelLocked();
            } else if (!tee_ready_) {
                queue_cv_.wait(lock, [this] { return stop_worker_ || !tasks_.empty(); });
                continue;
            } else if (!uinput_.IsDisplayOn() || !uinput_.IsKeyDisablerAllowingNav()) {
                // Match Flyme 8 screen_off()/fpc_navigation_pause(): keep the sensor in
                // deep sleep while display is off or mBack nav is disabled so waking to
                // lockscreen never races with an active cmd=12 navigation wait.
                ClearCancelLocked();
                in_idle_nav_ = false;
                should_sleep_idle = true;
            } else {
                // Drain any stale cancel byte before entering idle mBack navigation.
                ClearCancelLocked();
                nav_interrupted_.store(false, std::memory_order_release);
                sensor_sleeping_for_screen_off = false;
                in_idle_nav_ = true;
            }
        }

        if (task) {
            task();
            // Drain any cancel byte that ended a canceled Enroll/Authenticate.
            ClearCancelIfArmed();
            continue;
        }

        if (should_sleep_idle) {
            if (!sensor_sleeping_for_screen_off && tee_ready_ && sensor_ != nullptr &&
                api_.deep_sleep != nullptr) {
                (void)api_.deep_sleep(sensor_);
                sensor_sleeping_for_screen_off = true;
            }
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds(250),
                               [this] { return stop_worker_ || !tasks_.empty(); });
            continue;
        }

        // Idle state: interrupt-driven zero-CPU mBack capacitive touch loop.
        RunIdleNavStep();
        bool left_idle_nav = false;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            in_idle_nav_ = false;
            ClearCancelLocked();
            left_idle_nav = nav_interrupted_.load(std::memory_order_acquire) || !tasks_.empty() ||
                            stop_worker_;
        }
        if (left_idle_nav && tee_ready_ && sensor_ != nullptr && api_.deep_sleep != nullptr) {
            (void)api_.deep_sleep(sensor_);
        }
    }
}

int FpcEngine::NavSendSensorCmd(uint32_t cmd, int32_t* out_response) {
    if (tee_ == nullptr || tee_->tac == nullptr || tee_->shared_buffer == nullptr ||
        tee_->shared_buffer->addr == nullptr || api_.tac_transfer == nullptr ||
        api_.get_error == nullptr) {
        return -FPC_ERROR_NOT_INITIALIZED;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        auto* hdr = static_cast<fpc_ta_cmd_header_t*>(tee_->shared_buffer->addr);
        hdr->target = kFpcTaSensorTarget;
        hdr->command = cmd;
        hdr->response = 0;

        const int rc = api_.tac_transfer(tee_->tac, tee_->shared_buffer);
        if (rc != 0) {
            return rc;
        }
        const int32_t resp = hdr->response;
        if (resp < 0) {
            api_.get_error(tee_);
            if (resp == -FPC_ERROR_RESET_HARDWARE && attempt == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            return resp;
        }
        if (out_response != nullptr) {
            *out_response = resp;
        }
        return 0;
    }
    return -FPC_ERROR_HARDWARE;
}

int FpcEngine::NavWaitFingerDown() {
    if (sensor_ == nullptr || api_.sensor_cancelled == nullptr || api_.wait_irq == nullptr) {
        return -FPC_ERROR_NOT_INITIALIZED;
    }
    if (api_.sensor_cancelled(sensor_) != 0 || nav_interrupted_.load(std::memory_order_acquire)) {
        return -FPC_ERROR_CANCELLED;
    }

    // Use Flyme 8 FPC_TA_SENSOR_WAKEUP_SETUP_NAV_CMD (cmd=12) instead of biometric capture
    // wakeup (cmd=2) so light mBack taps trigger the hardware interrupt reliably.
    int32_t resp = 0;
    const int rc = NavSendSensorCmd(kFpcTaSensorWakeupSetupNavCmd, &resp);
    if (rc != 0) {
        return rc;
    }
    if (resp != 0) {
        return resp;
    }
    return api_.wait_irq(sensor_, 1);
}

int FpcEngine::NavWaitFingerLost() {
    if (sensor_ == nullptr || api_.sensor_cancelled == nullptr) {
        return -FPC_ERROR_NOT_INITIALIZED;
    }
    while (true) {
        if (api_.sensor_cancelled(sensor_) != 0 ||
            nav_interrupted_.load(std::memory_order_acquire)) {
            return -FPC_ERROR_CANCELLED;
        }
        int32_t resp = 0;
        const int rc = NavSendSensorCmd(kFpcTaSensorCheckFingerLostCmd, &resp);
        if (rc != 0) {
            return rc;
        }
        if (resp > 0) {
            return 0;
        }
        if (resp < 0) {
            return resp;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void FpcEngine::RunIdleNavStep() {
    if (!tee_ready_ || sensor_ == nullptr) return;

    auto handleErrorBackoff = [this](const char* stage, int rc) -> bool {
        if (rc == 0) {
            return false;
        }
        if (rc != -FPC_ERROR_CANCELLED && !nav_interrupted_.load(std::memory_order_acquire)) {
            LOG(WARNING) << "Idle mBack " << stage << " returned " << rc << " ("
                         << api_.error_str(rc) << "); backing off 500 ms";
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds(500),
                               [this] { return stop_worker_ || !tasks_.empty(); });
        }
        return true;
    };

    if (nav_need_finger_clear_) {
        const int clear_rc = NavWaitFingerLost();
        if (handleErrorBackoff("wait_finger_clear", clear_rc)) {
            return;
        }
        nav_need_finger_clear_ = false;
    }

    const int down_rc = NavWaitFingerDown();
    if (handleErrorBackoff("NavWaitFingerDown", down_rc)) {
        return;
    }

    const int64_t down_ms = MonotonicNowMs();
    const int lost_rc = NavWaitFingerLost();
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
    ActiveCancelGuard active_guard(queue_mutex_, active_cancel_flag_, cancel_flag);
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
    // Match Flyme 8 do_enroll() (@ 0x2304): wait for finger lift before the first
    // enrollment capture too so a finger resting on Home when entering enrollment
    // cannot accidentally pollute the template with a partial edge frame.
    bool need_lift = true;
    Error terminal_err = Error::UNKNOWN;
    int consecutive_errors = 0;

    while (!cancel_flag->load(std::memory_order_acquire)) {
        const int cap = api_.capture_image(sensor_, need_lift ? &NoopFingerLiftCallback : nullptr,
                                           nullptr);
        if (cancel_flag->load(std::memory_order_acquire) || cap == -FPC_ERROR_CANCELLED) {
            terminal_err = Error::CANCELED;
            break;
        }
        if (cap == FPC_CAPTURE_FINGER_LOST) {
            consecutive_errors = 0;
            cb->onAcquired(AcquiredInfo::TOO_FAST, 0);
            need_lift = false;
            continue;
        }
        if (cap < 0) {
            ++consecutive_errors;
            LOG(ERROR) << "Enroll capture_image failed (" << consecutive_errors << "/"
                       << kMaxConsecutiveSensorErrors << "): " << cap << " (" << api_.error_str(cap)
                       << ")";
            if (consecutive_errors < kMaxConsecutiveSensorErrors) {
                cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
                if (api_.deep_sleep != nullptr) {
                    (void)api_.deep_sleep(sensor_);
                }
                SleepCancelableMs(50, cancel_flag);
                need_lift = false;
                continue;
            }
            terminal_err = Error::HW_UNAVAILABLE;
            break;
        }
        if (cap != FPC_CAPTURE_OK) {
            // Handles FPC_CAPTURE_BAD_QUALITY (2), FPC_QUALIFY_REPEAT (3),
            // and FPC_QUALIFY_CAPTURE_ABORT (4) without invoking enrol() on invalid frame.
            consecutive_errors = 0;
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            need_lift = true;
            continue;
        }

        consecutive_errors = 0;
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
    ActiveCancelGuard active_guard(queue_mutex_, active_cancel_flag_, cancel_flag);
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
    int consecutive_errors = 0;
    while (!cancel_flag->load(std::memory_order_acquire)) {
        const int cap = api_.capture_image(sensor_, need_lift ? &NoopFingerLiftCallback : nullptr,
                                           nullptr);
        if (cancel_flag->load(std::memory_order_acquire) || cap == -FPC_ERROR_CANCELLED) {
            cb->onError(Error::CANCELED, 0);
            return;
        }
        if (cap == FPC_CAPTURE_FINGER_LOST) {
            consecutive_errors = 0;
            cb->onAcquired(AcquiredInfo::TOO_FAST, 0);
            need_lift = false;
            continue;
        }
        if (cap < 0) {
            ++consecutive_errors;
            LOG(ERROR) << "Authenticate capture_image failed (" << consecutive_errors << "/"
                       << kMaxConsecutiveSensorErrors << "): " << cap << " (" << api_.error_str(cap)
                       << ")";
            if (consecutive_errors < kMaxConsecutiveSensorErrors) {
                cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
                if (api_.deep_sleep != nullptr) {
                    (void)api_.deep_sleep(sensor_);
                }
                SleepCancelableMs(50, cancel_flag);
                need_lift = false;
                continue;
            }
            cb->onError(Error::HW_UNAVAILABLE, 0);
            return;
        }
        if (cap != FPC_CAPTURE_OK) {
            // Handles FPC_CAPTURE_BAD_QUALITY (2), FPC_QUALIFY_REPEAT (3),
            // and FPC_QUALIFY_CAPTURE_ABORT (4) without consuming a lockout attempt.
            // Match Flyme 8 do_authenticate() (@ 0x2714, func_finger_lost = NULL):
            // do NOT require finger lift so a finger settling onto the sensor gets
            // recaptured seamlessly on the same touch.
            consecutive_errors = 0;
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            need_lift = false;
            continue;
        }

        uint32_t fid = 0;
        const int id_rc = api_.identify(bio_, &fid);
        if (cancel_flag->load(std::memory_order_acquire) || id_rc == -FPC_ERROR_CANCELLED) {
            cb->onError(Error::CANCELED, 0);
            return;
        }
        if (id_rc < 0) {
            ++consecutive_errors;
            LOG(ERROR) << "fpc_tee_identify() failed (" << consecutive_errors << "/"
                       << kMaxConsecutiveSensorErrors << "): " << id_rc << " ("
                       << api_.error_str(id_rc) << ")";
            if (id_rc == -FPC_ERROR_NOT_INITIALIZED) {
                // Re-sync 0401.tlbin bio state after an unfinalized identify cycle.
                uint32_t dummy_updated = 0;
                (void)api_.update_template(bio_, &dummy_updated);
                (void)api_.set_auth_challenge(tee_, static_cast<uint64_t>(operation_id));
            }
            if (consecutive_errors < kMaxConsecutiveSensorErrors) {
                cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
                if (api_.deep_sleep != nullptr) {
                    (void)api_.deep_sleep(sensor_);
                }
                SleepCancelableMs(50, cancel_flag);
                need_lift = false;
                continue;
            }
            cb->onError(Error::UNABLE_TO_PROCESS, 0);
            return;
        }
        consecutive_errors = 0;
        if (id_rc == 2) {
            // Low-quality image: match Flyme 8 do_authenticate() (@ 0x2864), guide
            // user without burning a lockout attempt and recapture without lift.
            cb->onAcquired(AcquiredInfo::INSUFFICIENT, 0);
            need_lift = false;
            continue;
        }

        cb->onAcquired(AcquiredInfo::GOOD, 0);

        if (fid != 0) {
            hw_auth_token_t legacy_hat{};
            const int hat_rc = api_.get_auth_result(tee_, &legacy_hat);
            uint32_t updated = 0;
            if (hat_rc != 0 || IsAllZero(legacy_hat.hmac, sizeof(legacy_hat.hmac))) {
                LOG(ERROR) << "fpc_tee_get_auth_result() failed or returned empty HMAC: " << hat_rc;
                (void)api_.update_template(bio_, &updated);
                cb->onError(Error::UNABLE_TO_PROCESS, 0);
                return;
            }

            if (cancel_flag->load(std::memory_order_acquire)) {
                (void)api_.update_template(bio_, &updated);
                cb->onError(Error::CANCELED, 0);
                return;
            }

            lockout_.Reset();
            dump_failed_attempts_.store(0, std::memory_order_relaxed);
            cb->onAuthenticationSucceeded(static_cast<int32_t>(fid), LegacyToAidlHat(legacy_hat));

            if (api_.update_template(bio_, &updated) == 0 && updated != 0) {
                StoreDbLocked(user_id);
            }
            return;
        }

        // Fingerprint did not match any enrolled template.
        // Stock Flyme 8 (fingerprint.m86.so do_authenticate @ 0x27d8) unconditionally
        // calls fpc_tee_update_template() even on mismatch (fid == 0); skipping it
        // leaves 0401.tlbin's identify state unfinalized so the next identify() fails
        // deterministically with -11 (FPC_ERROR_NOT_INITIALIZED).
        uint32_t updated = 0;
        const int upd_rc = api_.update_template(bio_, &updated);
        if (upd_rc != 0) {
            LOG(WARNING) << "fpc_tee_update_template() after mismatch failed: " << upd_rc << " ("
                         << api_.error_str(upd_rc) << ")";
        } else if (updated != 0) {
            StoreDbLocked(user_id);
        }

        need_lift = true;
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

void FpcEngine::DetectInteraction(int32_t /*user_id*/,
                                  const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                                  const std::shared_ptr<aidl_fp::ISessionCallback>& cb) {
    ActiveCancelGuard active_guard(queue_mutex_, active_cancel_flag_, cancel_flag);
    if (!EnsureTeeInitializedLocked()) {
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    if (cancel_flag->load(std::memory_order_acquire)) {
        cb->onError(Error::CANCELED, 0);
        return;
    }

    // Unlike fpc_tee_capture_image(), fpc_tee_wait_finger_down() does not toggle
    // the kernel SPI4 IRQ wakeup sysfs node; arm it explicitly so screen-off BFU
    // finger rests wake the AP and prompt for PIN/password.
    WriteSysfsWakeup("enable");
    struct WakeupExitGuard {
        FpcEngine* engine;
        ~WakeupExitGuard() {
            WriteSysfsWakeup("disable");
            engine->ClearCancelIfArmed();
            if (engine->tee_ready_ && engine->sensor_ != nullptr &&
                engine->api_.deep_sleep != nullptr) {
                (void)engine->api_.deep_sleep(engine->sensor_);
            }
        }
    } wakeup_guard{this};

    int consecutive_errors = 0;
    while (!cancel_flag->load(std::memory_order_acquire)) {
        const int rc = api_.wait_finger_down(sensor_, nullptr);
        if (cancel_flag->load(std::memory_order_acquire) || rc == -FPC_ERROR_CANCELLED) {
            cb->onError(Error::CANCELED, 0);
            return;
        }
        if (rc == 0) {
            LOG(INFO) << "DetectInteraction: finger touch detected";
            cb->onInteractionDetected();
            if (!cancel_flag->load(std::memory_order_acquire) &&
                api_.wait_finger_lost != nullptr) {
                // Wait for finger lift so a held finger in BFU cannot trigger
                // immediate repeat onInteractionDetected() storms if re-armed.
                (void)api_.wait_finger_lost(sensor_, nullptr);
            }
            return;
        }

        ++consecutive_errors;
        LOG(WARNING) << "DetectInteraction wait_finger_down failed (" << consecutive_errors << "/"
                     << kMaxConsecutiveSensorErrors << "): " << rc << " (" << api_.error_str(rc)
                     << ")";
        if (consecutive_errors >= kMaxConsecutiveSensorErrors) {
            cb->onError(Error::HW_UNAVAILABLE, 0);
            return;
        }
        if (api_.deep_sleep != nullptr) {
            (void)api_.deep_sleep(sensor_);
        }
        SleepCancelableMs(50, cancel_flag);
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
