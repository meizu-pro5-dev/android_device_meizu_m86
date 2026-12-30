/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * /dev/uinput mBack light-touch navigation device ("uinput-fpc") emitting
 * KEY_BACK (158) while respecting vendor.lineage.touch.IKeyDisabler
 * (/sys/bus/spi/devices/spi4.0/mback_nav_enable) and display power state.
 */

#pragma once

#include <cstdint>

namespace m86::fp {

class UinputNav {
  public:
    UinputNav() = default;
    ~UinputNav();

    UinputNav(const UinputNav&) = delete;
    UinputNav& operator=(const UinputNav&) = delete;

    bool Init();
    void Close();

    // True when the display panel backlight is currently powered on.
    bool IsDisplayOn() const;

    // True when IKeyDisabler allows mBack (mback_nav_enable == "1") and
    // the display panel backlight is currently powered on.
    bool ShouldEmitBack() const;

    // Raw IKeyDisabler state (for dumpsys / diagnostics).
    bool IsKeyDisablerAllowingNav() const;

    void EmitBackClick();

  private:
    bool EmitEvent(uint16_t type, uint16_t code, int32_t value);

    int fd_ = -1;
};

}  // namespace m86::fp
