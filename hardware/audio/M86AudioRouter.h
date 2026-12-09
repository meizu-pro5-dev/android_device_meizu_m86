/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include <aidl/android/media/audio/common/AudioDevice.h>

extern "C" {
#include <tinyalsa/mixer.h>
}

namespace aidl::android::hardware::audio::core::m86 {

enum class OutputRoute {
    NONE,
    SPEAKER,
    EARPIECE,
    HEADPHONE_WM8998,
    HEADPHONE_HIFI,
};

enum class InputRoute {
    NONE,
    MAIN_MIC,
    HEADSET_MIC,
};

const char* toString(OutputRoute route);
const char* toString(InputRoute route);

// Pure routing helpers (unit-testable without ALSA hardware).
OutputRoute resolveOutputRoute(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices,
        bool hifiEnabled);
InputRoute resolveInputRoute(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices);
int pcmDeviceForOutputRoute(OutputRoute route);
bool isHeadphoneOutput(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>& devices);

class M86AudioRouter {
  public:
    static constexpr int kAlsaCard = 0;
    static constexpr int kPrimaryPcmDevice = 0;
    static constexpr int kHifiPcmDevice = 1;

    static constexpr const char* kPropHifiEnabled = "persist.vendor.audio.hifi.enabled";
    static constexpr const char* kPropHifiGain = "persist.vendor.audio.hifi.gain";

    static constexpr const char* kVendorParamHifiEnabled = "meizu.m86.hifi.enabled";
    static constexpr const char* kVendorParamHifiGain = "meizu.m86.hifi.gain";
    static constexpr const char* kVendorParamHifiActive = "meizu.m86.hifi.active";

    M86AudioRouter();
    ~M86AudioRouter();

    M86AudioRouter(const M86AudioRouter&) = delete;
    M86AudioRouter& operator=(const M86AudioRouter&) = delete;

    // Applies UCM2 BootSequence defaults and initializes persisted Hi-Fi settings.
    bool init();

    // Output/input route lifecycle (aligned 1:1 with mainline UCM2 HiFi.conf).
    bool enableOutputRoute(OutputRoute route);
    void disableOutputRoute();
    bool enableInputRoute(InputRoute route);
    void disableInputRoute();

    // Persisted Hi-Fi control state.
    bool isHifiEnabled() const { return mHifiEnabled.load(std::memory_order_acquire); }
    bool setHifiEnabled(bool enabled);

    // Gain: false = Low Gain ("low"), true = High Gain ("high").
    bool isHifiHighGain() const { return mHifiHighGain.load(std::memory_order_acquire); }
    bool setHifiHighGain(bool highGain);

    // Read-only live status: true iff playback is actively running on hw:0,1.
    bool isHifiActive() const { return mHifiActive.load(std::memory_order_acquire); }
    void setHifiActive(bool active) { mHifiActive.store(active, std::memory_order_release); }

  private:
    bool ensureMixerLocked();
    void applyBootSequenceLocked();
    void disableOutputRouteLocked();
    void disableInputRouteLocked();
    bool applyHifiGainLocked(bool highGain);

    bool setCtlIntLocked(const char* name, int value);
    bool setCtlInt2Locked(const char* name, int val0, int val1);
    bool setCtlEnumLocked(const char* name, const char* value);

    mutable std::mutex mLock;
    struct mixer* mMixer = nullptr;
    bool mBootSeqApplied = false;
    OutputRoute mActiveOutput = OutputRoute::NONE;
    InputRoute mActiveInput = InputRoute::NONE;

    std::atomic<bool> mHifiEnabled{false};
    std::atomic<bool> mHifiHighGain{false};
    std::atomic<bool> mHifiActive{false};
};

}  // namespace aidl::android::hardware::audio::core::m86
