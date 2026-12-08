/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/light/BnLights.h>

#include <mutex>

namespace aidl {
namespace android {
namespace hardware {
namespace light {

class Lights : public BnLights {
  public:
    Lights();

    ndk::ScopedAStatus setLightState(int32_t id, const HwLightState& state) override;
    ndk::ScopedAStatus getLights(std::vector<HwLight>* lights) override;

  private:
    void setBacklight(const HwLightState& state);
    void updateLed();

    std::mutex mLock;
    int mBacklightMax;
    int mLedMax;
    HwLightState mBattery;
    HwLightState mNotification;
    HwLightState mAttention;
};

}  // namespace light
}  // namespace hardware
}  // namespace android
}  // namespace aidl
