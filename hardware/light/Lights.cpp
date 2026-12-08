/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * AIDL Lights V2 HAL for Meizu PRO 5 (m86 / Exynos 7420 mainline 6.6):
 * - Display backlight: /sys/class/backlight/m86-panel/brightness (0..255)
 * - Notification LED:  /sys/class/leds/m86:white:breath/ (TI LP5562 monochrome white)
 */

#define LOG_TAG "light.m86"

#include "Lights.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include <algorithm>
#include <cstdlib>
#include <string>

using ::android::base::ReadFileToString;
using ::android::base::Trim;
using ::android::base::WriteStringToFile;

namespace aidl {
namespace android {
namespace hardware {
namespace light {

namespace {

constexpr const char* kBacklightPath = "/sys/class/backlight/m86-panel/brightness";
constexpr const char* kBacklightMaxPath = "/sys/class/backlight/m86-panel/max_brightness";
constexpr const char* kLedDir = "/sys/class/leds/m86:white:breath/";
constexpr const char* kLedMaxPath = "/sys/class/leds/m86:white:breath/max_brightness";

void writeNode(const std::string& path, const std::string& value) {
    if (!WriteStringToFile(value, path)) {
        PLOG(ERROR) << "Failed writing '" << value << "' to " << path;
    }
}

int readPositiveInt(const char* path, int fallback) {
    std::string raw;
    if (ReadFileToString(path, &raw)) {
        int val = std::atoi(Trim(raw).c_str());
        if (val > 0) return val;
    }
    return fallback;
}

uint32_t rgbToBrightness(uint32_t color) {
    uint32_t r = (color >> 16) & 0xff;
    uint32_t g = (color >> 8) & 0xff;
    uint32_t b = color & 0xff;
    return (77 * r + 150 * g + 29 * b) >> 8;
}

bool isLit(const HwLightState& state) {
    return (state.color & 0x00ffffff) != 0;
}

}  // namespace

Lights::Lights()
    : mBacklightMax(readPositiveInt(kBacklightMaxPath, 255)),
      mLedMax(readPositiveInt(kLedMaxPath, 255)) {}

void Lights::setBacklight(const HwLightState& state) {
    uint32_t brightness = rgbToBrightness(state.color);
    uint32_t value = (brightness * static_cast<uint32_t>(mBacklightMax) + 127) / 255;
    writeNode(kBacklightPath, std::to_string(value));
}

void Lights::updateLed() {
    const HwLightState* state = nullptr;
    for (const HwLightState* candidate : {&mAttention, &mNotification, &mBattery}) {
        if (isLit(*candidate)) {
            state = candidate;
            break;
        }
    }

    const std::string led(kLedDir);
    if (!state) {
        writeNode(led + "trigger", "none");
        writeNode(led + "brightness", "0");
        return;
    }

    // Monochrome white LED: convert ARGB color to luminance scaled by alpha.
    uint32_t alpha = (state->color >> 24) & 0xff;
    if (alpha == 0) alpha = 0xff;
    uint32_t lum = (rgbToBrightness(state->color) * alpha + 127) / 255;
    uint32_t value = (lum * static_cast<uint32_t>(mLedMax) + 127) / 255;
    if (value == 0) value = 1;

    writeNode(led + "trigger", "none");
    writeNode(led + "brightness",
              std::to_string(std::min<uint32_t>(value, static_cast<uint32_t>(mLedMax))));

    if (state->flashMode == FlashMode::TIMED && state->flashOnMs > 0 && state->flashOffMs > 0) {
        writeNode(led + "trigger", "timer");
        writeNode(led + "delay_on", std::to_string(state->flashOnMs));
        writeNode(led + "delay_off", std::to_string(state->flashOffMs));
    }
}

ndk::ScopedAStatus Lights::setLightState(int32_t id, const HwLightState& state) {
    std::lock_guard<std::mutex> lock(mLock);

    switch (static_cast<LightType>(id)) {
        case LightType::BACKLIGHT:
            setBacklight(state);
            break;
        case LightType::BATTERY:
            mBattery = state;
            updateLed();
            break;
        case LightType::NOTIFICATIONS:
            mNotification = state;
            updateLed();
            break;
        case LightType::ATTENTION:
            mAttention = state;
            updateLed();
            break;
        default:
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Lights::getLights(std::vector<HwLight>* lights) {
    for (LightType type : {LightType::BACKLIGHT, LightType::BATTERY,
                           LightType::NOTIFICATIONS, LightType::ATTENTION}) {
        HwLight light;
        light.id = static_cast<int32_t>(type);
        light.ordinal = 0;
        light.type = type;
        lights->push_back(light);
    }
    return ndk::ScopedAStatus::ok();
}

}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
