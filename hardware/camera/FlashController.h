/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <mutex>

namespace m86::camera {

class FlashController {
  public:
    FlashController();
    ~FlashController();

    bool isAvailable() const { return mAvailable; }
    int32_t getMaxTorchLevel() const { return kMaxTorchLevel; }
    int32_t getDefaultTorchLevel() const { return kDefaultTorchLevel; }

    bool setTorchMode(bool on);
    bool setTorchStrength(int32_t level);
    int32_t getTorchStrength() const;

    // Single-frame xenon/LED flash strobe for still capture
    bool triggerFlashStrobe(int32_t currentUa = 700000, int32_t timeoutUs = 250000);

  private:
    static constexpr int32_t kMaxTorchLevel = 10;
    static constexpr int32_t kDefaultTorchLevel = 5;
    // Scale 1..10 -> 6..60 (out of 127 max_brightness) on both warm & cool LEDs
    static constexpr int32_t kBrightnessPerLevel = 6;

    static bool writeSysfs(const char* path, const char* value);
    static bool writeSysfsInt(const char* path, int32_t value);

    bool applyTorchLocked(bool on, int32_t level);

    mutable std::mutex mLock;
    bool mAvailable = false;
    bool mTorchOn = false;
    int32_t mTorchLevel = kDefaultTorchLevel;
};

}  // namespace m86::camera
