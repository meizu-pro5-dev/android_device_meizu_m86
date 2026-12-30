/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include "UinputNav.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>

namespace m86::fp {

namespace {

constexpr const char* kUinputDev = "/dev/uinput";
constexpr const char* kNavEnableSysfs = "/sys/bus/spi/devices/spi4.0/mback_nav_enable";
constexpr const char* kBacklightPowerSysfs = "/sys/class/backlight/m86-panel/bl_power";
constexpr const char* kBacklightBrightSysfs = "/sys/class/backlight/m86-panel/brightness";

}  // namespace

UinputNav::~UinputNav() {
    Close();
}

bool UinputNav::Init() {
    if (fd_ >= 0) return true;

    fd_ = open(kUinputDev, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        PLOG(ERROR) << "UinputNav: failed to open " << kUinputDev;
        return false;
    }

    if (ioctl(fd_, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd_, UI_SET_EVBIT, EV_SYN) < 0 ||
        ioctl(fd_, UI_SET_KEYBIT, KEY_BACK) < 0) {
        PLOG(ERROR) << "UinputNav: failed configuring EV_KEY/KEY_BACK";
        Close();
        return false;
    }

    struct uinput_setup setup{};
    std::strncpy(setup.name, "uinput-fpc", sizeof(setup.name) - 1);
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = 0x10a5;
    setup.id.product = 0x1150;
    setup.id.version = 1;

    if (ioctl(fd_, UI_DEV_SETUP, &setup) < 0) {
        PLOG(ERROR) << "UinputNav: UI_DEV_SETUP failed";
        Close();
        return false;
    }
    if (ioctl(fd_, UI_DEV_CREATE) < 0) {
        PLOG(ERROR) << "UinputNav: UI_DEV_CREATE failed";
        Close();
        return false;
    }

    LOG(INFO) << "UinputNav: created /dev/uinput device 'uinput-fpc' (KEY_BACK)";
    return true;
}

void UinputNav::Close() {
    if (fd_ >= 0) {
        ioctl(fd_, UI_DEV_DESTROY);
        close(fd_);
        fd_ = -1;
    }
}

bool UinputNav::IsKeyDisablerAllowingNav() const {
    std::string raw;
    if (!::android::base::ReadFileToString(kNavEnableSysfs, &raw)) {
        // Default enabled if sysfs node is temporarily unavailable.
        return true;
    }
    return ::android::base::Trim(raw) != "0";
}

bool UinputNav::IsDisplayOn() const {
    std::string val;
    if (::android::base::ReadFileToString(kBacklightPowerSysfs, &val)) {
        if (::android::base::Trim(val) != "0") {
            return false;
        }
    }
    if (::android::base::ReadFileToString(kBacklightBrightSysfs, &val)) {
        if (::android::base::Trim(val) == "0") {
            return false;
        }
    }
    return true;
}

bool UinputNav::ShouldEmitBack() const {
    if (!IsKeyDisablerAllowingNav()) {
        return false;
    }
    // Suppress accidental pocket Back taps while the display is off.
    return IsDisplayOn();
}

bool UinputNav::EmitEvent(uint16_t type, uint16_t code, int32_t value) {
    if (fd_ < 0) return false;
    struct input_event ev{};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    const ssize_t n = write(fd_, &ev, sizeof(ev));
    return n == static_cast<ssize_t>(sizeof(ev));
}

void UinputNav::EmitBackClick() {
    if (fd_ < 0 && !Init()) return;
    if (!EmitEvent(EV_KEY, KEY_BACK, 1) ||
        !EmitEvent(EV_SYN, SYN_REPORT, 0) ||
        !EmitEvent(EV_KEY, KEY_BACK, 0) ||
        !EmitEvent(EV_SYN, SYN_REPORT, 0)) {
        PLOG(WARNING) << "UinputNav: failed writing KEY_BACK click";
    }
}

}  // namespace m86::fp
