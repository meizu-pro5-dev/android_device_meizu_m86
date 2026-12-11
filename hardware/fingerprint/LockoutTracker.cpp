/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include "LockoutTracker.h"

#include <android-base/logging.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace m86::fp {

namespace {

constexpr uint32_t kLockoutMagic = 0x4d38364cU;  // "M86L"
constexpr uint32_t kLockoutVersion = 1;

struct PersistedLockout {
    uint32_t magic;
    uint32_t version;
    uint32_t failed_attempts;
    uint32_t timed_pending;
};

}  // namespace

std::string LockoutTracker::FilePath() const {
    return "/data/vendor_de/" + std::to_string(user_id_) + "/fpdata/lockout.bin";
}

void LockoutTracker::LoadForUser(int32_t user_id) {
    if (user_id_ == user_id) return;
    user_id_ = user_id;
    failed_attempts_ = 0;
    timed_active_ = false;
    timed_deadline_ms_ = 0;

    const std::string path = FilePath();
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    PersistedLockout disk{};
    const ssize_t n = read(fd, &disk, sizeof(disk));
    close(fd);
    if (n == static_cast<ssize_t>(sizeof(disk)) && disk.magic == kLockoutMagic &&
        disk.version == kLockoutVersion) {
        failed_attempts_ = disk.failed_attempts;
        // If the device rebooted during a timed lockout window, re-arm the 30s
        // window on the first GetStatus(now_ms) call (deadline_ms == 0 sentinel).
        timed_active_ = (disk.timed_pending != 0) && (failed_attempts_ < kPermanentThreshold);
        timed_deadline_ms_ = 0;
    }
}

void LockoutTracker::Save() const {
    if (user_id_ < 0) return;

    const std::string dir = "/data/vendor_de/" + std::to_string(user_id_) + "/fpdata";
    mkdir(dir.c_str(), 0700);

    const std::string final_path = FilePath();
    const std::string tmp_path = final_path + ".tmp";
    const int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        PLOG(WARNING) << "LockoutTracker: open(" << tmp_path << ") failed";
        return;
    }

    PersistedLockout disk{};
    disk.magic = kLockoutMagic;
    disk.version = kLockoutVersion;
    disk.failed_attempts = failed_attempts_;
    disk.timed_pending = timed_active_ ? 1U : 0U;

    const ssize_t n = write(fd, &disk, sizeof(disk));
    const bool ok = (n == static_cast<ssize_t>(sizeof(disk))) && (fsync(fd) == 0);
    close(fd);
    if (!ok) {
        unlink(tmp_path.c_str());
        return;
    }
    if (rename(tmp_path.c_str(), final_path.c_str()) != 0) {
        unlink(tmp_path.c_str());
    }
}

LockoutStatus LockoutTracker::GetStatus(int64_t now_ms, bool* out_just_cleared) {
    if (out_just_cleared) *out_just_cleared = false;

    if (failed_attempts_ >= kPermanentThreshold) {
        return {LockoutMode::PERMANENT, 0, failed_attempts_};
    }
    if (timed_active_) {
        if (timed_deadline_ms_ == 0) {
            // Re-arm after reboot so rebooting cannot bypass timed lockout.
            timed_deadline_ms_ = now_ms + kTimedDurationMs;
        }
        if (now_ms < timed_deadline_ms_) {
            return {LockoutMode::TIMED, timed_deadline_ms_ - now_ms, failed_attempts_};
        }
        timed_active_ = false;
        timed_deadline_ms_ = 0;
        Save();
        if (out_just_cleared) *out_just_cleared = true;
    }
    return {LockoutMode::NONE, 0, failed_attempts_};
}

LockoutStatus LockoutTracker::RecordFailure(int64_t now_ms) {
    ++failed_attempts_;
    if (failed_attempts_ >= kPermanentThreshold) {
        timed_active_ = false;
        timed_deadline_ms_ = 0;
        Save();
        return {LockoutMode::PERMANENT, 0, failed_attempts_};
    }
    if (failed_attempts_ >= kTimedThreshold && (failed_attempts_ % kTimedThreshold) == 0) {
        timed_active_ = true;
        timed_deadline_ms_ = now_ms + kTimedDurationMs;
        Save();
        return {LockoutMode::TIMED, kTimedDurationMs, failed_attempts_};
    }
    Save();
    return {LockoutMode::NONE, 0, failed_attempts_};
}

void LockoutTracker::Reset() {
    failed_attempts_ = 0;
    timed_active_ = false;
    timed_deadline_ms_ = 0;
    Save();
}

}  // namespace m86::fp
