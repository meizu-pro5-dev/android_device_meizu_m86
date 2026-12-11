/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86CamFlash"

#include "FlashController.h"

#include <fcntl.h>
#include <log/log.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace m86::camera {

namespace {
constexpr const char* kTorch0Brightness = "/sys/class/leds/torch0/brightness";
constexpr const char* kTorch1Brightness = "/sys/class/leds/torch1/brightness";
constexpr const char* kFlash0Brightness = "/sys/class/leds/flash0/flash_brightness";
constexpr const char* kFlash0Timeout = "/sys/class/leds/flash0/flash_timeout";
constexpr const char* kFlash0Strobe = "/sys/class/leds/flash0/flash_strobe";
constexpr const char* kFlash1Brightness = "/sys/class/leds/flash1/flash_brightness";
constexpr const char* kFlash1Timeout = "/sys/class/leds/flash1/flash_timeout";
constexpr const char* kFlash1Strobe = "/sys/class/leds/flash1/flash_strobe";
}  // namespace

FlashController::FlashController() {
    mAvailable = (access(kTorch0Brightness, W_OK) == 0);
    if (!mAvailable) {
        ALOGW("LM3644 torch sysfs %s not writable (errno=%d)", kTorch0Brightness, errno);
    } else {
        ALOGI("LM3644 dual-tone flash/torch controller ready");
    }
}

FlashController::~FlashController() {
    if (mAvailable) {
        setTorchMode(false);
    }
}

bool FlashController::writeSysfs(const char* path, const char* value) {
    int fd = TEMP_FAILURE_RETRY(::open(path, O_WRONLY | O_CLOEXEC));
    if (fd < 0) {
        ALOGW("Failed to open %s: %s", path, strerror(errno));
        return false;
    }
    ssize_t len = static_cast<ssize_t>(strlen(value));
    ssize_t written = TEMP_FAILURE_RETRY(::write(fd, value, len));
    ::close(fd);
    return written == len;
}

bool FlashController::writeSysfsInt(const char* path, int32_t value) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", value);
    return writeSysfs(path, buf);
}

bool FlashController::applyTorchLocked(bool on, int32_t level) {
    int32_t hwVal = on ? std::clamp(level, 1, kMaxTorchLevel) * kBrightnessPerLevel : 0;
    bool ok0 = writeSysfsInt(kTorch0Brightness, hwVal);
    bool ok1 = writeSysfsInt(kTorch1Brightness, hwVal);
    return ok0 || ok1;
}

bool FlashController::setTorchMode(bool on) {
    std::lock_guard<std::mutex> lk(mLock);
    if (!mAvailable) return false;
    if (!on) {
        bool ok = applyTorchLocked(false, 0);
        mTorchOn = false;
        mTorchLevel = kDefaultTorchLevel;
        return ok;
    }
    bool ok = applyTorchLocked(true, mTorchLevel);
    if (ok) mTorchOn = true;
    return ok;
}

bool FlashController::setTorchStrength(int32_t level) {
    std::lock_guard<std::mutex> lk(mLock);
    if (!mAvailable) return false;
    if (level < 1 || level > kMaxTorchLevel) return false;
    bool ok = applyTorchLocked(true, level);
    if (ok) {
        mTorchOn = true;
        mTorchLevel = level;
    }
    return ok;
}

int32_t FlashController::getTorchStrength() const {
    std::lock_guard<std::mutex> lk(mLock);
    return mTorchOn ? mTorchLevel : kDefaultTorchLevel;
}

bool FlashController::triggerFlashStrobe(int32_t currentUa, int32_t timeoutUs) {
    std::lock_guard<std::mutex> lk(mLock);
    if (!mAvailable) return false;
    writeSysfsInt(kFlash0Brightness, currentUa);
    writeSysfsInt(kFlash0Timeout, timeoutUs);
    writeSysfsInt(kFlash1Brightness, currentUa);
    writeSysfsInt(kFlash1Timeout, timeoutUs);
    bool ok0 = writeSysfsInt(kFlash0Strobe, 1);
    bool ok1 = writeSysfsInt(kFlash1Strobe, 1);
    return ok0 || ok1;
}

}  // namespace m86::camera
