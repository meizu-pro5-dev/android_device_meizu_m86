/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * CDD 7.3.10 persistent per-user biometric lockout tracker:
 *   - 5 consecutive failures  -> 30,000 ms timed lockout (repeats at 10, 15)
 *   - 20 consecutive failures -> permanent lockout until credential resetLockout
 * Persisted atomically to /data/vendor_de/<userId>/fpdata/lockout.bin so
 * lockout survives HAL restarts and device reboots.
 */

#pragma once

#include <cstdint>
#include <string>

namespace m86::fp {

enum class LockoutMode {
    NONE = 0,
    TIMED = 1,
    PERMANENT = 2,
};

struct LockoutStatus {
    LockoutMode mode = LockoutMode::NONE;
    int64_t remaining_ms = 0;
    uint32_t failed_attempts = 0;
};

class LockoutTracker {
  public:
    static constexpr uint32_t kTimedThreshold = 5;
    static constexpr uint32_t kPermanentThreshold = 20;
    static constexpr int64_t kTimedDurationMs = 30000;

    void LoadForUser(int32_t user_id);
    LockoutStatus GetStatus(int64_t now_ms, bool* out_just_cleared = nullptr);
    LockoutStatus RecordFailure(int64_t now_ms);
    void Reset();

    uint32_t failed_attempts() const { return failed_attempts_; }

  private:
    std::string FilePath() const;
    void Save() const;

    int32_t user_id_ = -1;
    uint32_t failed_attempts_ = 0;
    bool timed_active_ = false;
    int64_t timed_deadline_ms_ = 0;
};

}  // namespace m86::fp
