/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Router"

#include "M86AudioRouter.h"

#include <android-base/logging.h>
#include <android-base/properties.h>

using aidl::android::media::audio::common::AudioDevice;
using aidl::android::media::audio::common::AudioDeviceDescription;
using aidl::android::media::audio::common::AudioDeviceType;

namespace aidl::android::hardware::audio::core::m86 {

const char* toString(OutputRoute route) {
    switch (route) {
        case OutputRoute::NONE:
            return "NONE";
        case OutputRoute::SPEAKER:
            return "SPEAKER";
        case OutputRoute::EARPIECE:
            return "EARPIECE";
        case OutputRoute::HEADPHONE_WM8998:
            return "HEADPHONE_WM8998";
        case OutputRoute::HEADPHONE_HIFI:
            return "HEADPHONE_HIFI";
    }
    return "UNKNOWN";
}

const char* toString(InputRoute route) {
    switch (route) {
        case InputRoute::NONE:
            return "NONE";
        case InputRoute::MAIN_MIC:
            return "MAIN_MIC";
        case InputRoute::HEADSET_MIC:
            return "HEADSET_MIC";
    }
    return "UNKNOWN";
}

bool isHeadphoneOutput(const std::vector<AudioDevice>& devices) {
    for (const auto& device : devices) {
        const auto type = device.type.type;
        const auto& conn = device.type.connection;
        if ((type == AudioDeviceType::OUT_HEADPHONE || type == AudioDeviceType::OUT_HEADSET) &&
            (conn.empty() || conn == AudioDeviceDescription::CONNECTION_ANALOG)) {
            return true;
        }
    }
    return false;
}

OutputRoute resolveOutputRoute(const std::vector<AudioDevice>& devices, bool hifiEnabled) {
    if (devices.empty()) {
        return OutputRoute::SPEAKER;
    }
    if (isHeadphoneOutput(devices)) {
        return hifiEnabled ? OutputRoute::HEADPHONE_HIFI : OutputRoute::HEADPHONE_WM8998;
    }
    for (const auto& device : devices) {
        if (device.type.type == AudioDeviceType::OUT_SPEAKER_EARPIECE) {
            return OutputRoute::EARPIECE;
        }
    }
    return OutputRoute::SPEAKER;
}

InputRoute resolveInputRoute(const std::vector<AudioDevice>& devices) {
    for (const auto& device : devices) {
        const auto type = device.type.type;
        const auto& conn = device.type.connection;
        if (type == AudioDeviceType::IN_HEADSET &&
            (conn.empty() || conn == AudioDeviceDescription::CONNECTION_ANALOG)) {
            return InputRoute::HEADSET_MIC;
        }
    }
    return InputRoute::MAIN_MIC;
}

int pcmDeviceForOutputRoute(OutputRoute route) {
    return route == OutputRoute::HEADPHONE_HIFI ? M86AudioRouter::kHifiPcmDevice
                                                : M86AudioRouter::kPrimaryPcmDevice;
}

M86AudioRouter::M86AudioRouter() = default;

M86AudioRouter::~M86AudioRouter() {
    std::lock_guard<std::mutex> guard(mLock);
    if (mMixer != nullptr) {
        disableOutputRouteLocked();
        disableInputRouteLocked();
        mixer_close(mMixer);
        mMixer = nullptr;
    }
}

bool M86AudioRouter::init() {
    std::lock_guard<std::mutex> guard(mLock);

    // Load persisted Hi-Fi configuration.
    const bool enabled = ::android::base::GetBoolProperty(kPropHifiEnabled, false);
    const std::string gainProp = ::android::base::GetProperty(kPropHifiGain, "low");
    const bool highGain = (gainProp == "high" || gainProp == "High Gain" || gainProp == "1");
    mHifiEnabled.store(enabled, std::memory_order_release);
    mHifiHighGain.store(highGain, std::memory_order_release);
    mHifiActive.store(false, std::memory_order_release);

    if (!ensureMixerLocked()) {
        LOG(ERROR) << "Failed to open ALSA mixer card " << kAlsaCard;
        return false;
    }

    LOG(INFO) << "M86AudioRouter initialized: hifi_enabled=" << enabled
              << " hifi_gain=" << (highGain ? "high" : "low");
    return true;
}

bool M86AudioRouter::ensureMixerLocked() {
    if (mMixer != nullptr) {
        return true;
    }
    mMixer = mixer_open(kAlsaCard);
    if (mMixer == nullptr) {
        return false;
    }
    if (!mBootSeqApplied) {
        mBootSeqApplied = true;
        applyBootSequenceLocked();
        applyHifiGainLocked(mHifiHighGain.load(std::memory_order_acquire));
    }
    return true;
}

bool M86AudioRouter::setCtlIntLocked(const char* name, int value) {
    if (!ensureMixerLocked()) return false;
    struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
    if (ctl == nullptr) {
        LOG(WARNING) << "Mixer control not found: " << name;
        return false;
    }
    if (mixer_ctl_set_value(ctl, 0, value) != 0) {
        LOG(WARNING) << "Failed to set mixer ctl '" << name << "' = " << value;
        return false;
    }
    return true;
}

bool M86AudioRouter::setCtlInt2Locked(const char* name, int val0, int val1) {
    if (!ensureMixerLocked()) return false;
    struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
    if (ctl == nullptr) {
        LOG(WARNING) << "Mixer control not found: " << name;
        return false;
    }
    bool ok = true;
    if (mixer_ctl_set_value(ctl, 0, val0) != 0) ok = false;
    if (mixer_ctl_get_num_values(ctl) > 1 && mixer_ctl_set_value(ctl, 1, val1) != 0) ok = false;
    if (!ok) {
        LOG(WARNING) << "Failed to set mixer ctl '" << name << "' = " << val0 << "," << val1;
    }
    return ok;
}

bool M86AudioRouter::setCtlEnumLocked(const char* name, const char* value) {
    if (!ensureMixerLocked()) return false;
    struct mixer_ctl* ctl = mixer_get_ctl_by_name(mMixer, name);
    if (ctl == nullptr) {
        LOG(WARNING) << "Mixer enum control not found: " << name;
        return false;
    }
    if (mixer_ctl_set_enum_by_string(ctl, value) != 0) {
        LOG(WARNING) << "Failed to set mixer enum '" << name << "' = '" << value << "'";
        return false;
    }
    return true;
}

void M86AudioRouter::applyBootSequenceLocked() {
    // 1:1 with mainline UCM2 Meizu-PRO5.conf BootSequence.
    setCtlIntLocked("Headphone Switch", 0);
    setCtlIntLocked("Earpiece Switch", 0);
    setCtlIntLocked("Speaker Switch", 0);
    setCtlIntLocked("Main Mic Switch", 0);
    setCtlIntLocked("Headset Mic Switch", 0);

    // Headphone (OUT1L/OUT1R) default 0 dB digital & mixer volumes.
    setCtlIntLocked("HPOUTL Input 1 Volume", 32);
    setCtlIntLocked("HPOUTR Input 1 Volume", 32);
    setCtlInt2Locked("HPOUT Digital Volume", 128, 128);

    // HiFi DAC (ES9018K2M + OPA1612) default: off, -16 dB vendor baseline (223), WM8998 path.
    setCtlIntLocked("HiFi DAC Power Switch", 0);
    setCtlEnumLocked("Headphone Path", "WM8998");
    setCtlInt2Locked("HiFi Playback Volume", 223, 223);
    setCtlIntLocked("HiFi Left Volume", 223);
    setCtlIntLocked("HiFi Right Volume", 223);
    setCtlEnumLocked("HiFi Gain", "Low Gain");

    // Earpiece (OUT3L) default 0 dB digital & mixer volumes.
    setCtlIntLocked("EPOUT Input 1 Volume", 32);
    setCtlIntLocked("EPOUT Input 2 Volume", 32);
    setCtlIntLocked("EPOUT Digital Volume", 128);

    // Speaker (AIF3 -> TFA9890) default 0 dB mixer volumes.
    setCtlIntLocked("AIF3TX1 Input 1 Volume", 32);
    setCtlIntLocked("AIF3TX2 Input 1 Volume", 32);
    setCtlEnumLocked("Amp Input", "Left");

    // Capture (AIF1TX1/AIF1TX2) default 0 dB mixer & digital volumes.
    setCtlIntLocked("AIF1TX1 Input 1 Volume", 32);
    setCtlIntLocked("AIF1TX2 Input 1 Volume", 32);
    setCtlEnumLocked("IN1L Mux", "A");
    setCtlIntLocked("IN1L Volume", 16);
    setCtlIntLocked("IN1L Digital Volume", 128);
    setCtlIntLocked("IN1L HPF Switch", 1);
    setCtlEnumLocked("IN2 Mux", "B");
    setCtlIntLocked("IN2 Volume", 16);
    setCtlIntLocked("IN2 Digital Volume", 128);
    setCtlIntLocked("IN2 HPF Switch", 1);
}

void M86AudioRouter::disableOutputRouteLocked() {
    switch (mActiveOutput) {
        case OutputRoute::SPEAKER:
            setCtlIntLocked("Speaker Switch", 0);
            setCtlEnumLocked("AIF3TX1 Input 1", "None");
            setCtlEnumLocked("AIF3TX2 Input 1", "None");
            break;
        case OutputRoute::EARPIECE:
            setCtlIntLocked("Earpiece Switch", 0);
            setCtlIntLocked("EPOUT Digital Switch", 0);
            setCtlEnumLocked("EPOUT Input 1", "None");
            setCtlEnumLocked("EPOUT Input 2", "None");
            break;
        case OutputRoute::HEADPHONE_WM8998:
            setCtlIntLocked("Headphone Switch", 0);
            setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
            setCtlEnumLocked("HPOUTL Input 1", "None");
            setCtlEnumLocked("HPOUTR Input 1", "None");
            break;
        case OutputRoute::HEADPHONE_HIFI:
            // Kernel es9018k2m_dai_shutdown powers off ES9018K2M when hw:0,1 closes;
            // explicitly restore WM8998 analog path and ensure manual power switch is off.
            setCtlEnumLocked("Headphone Path", "WM8998");
            setCtlIntLocked("HiFi DAC Power Switch", 0);
            break;
        case OutputRoute::NONE:
            break;
    }
    mActiveOutput = OutputRoute::NONE;
}

bool M86AudioRouter::enableOutputRoute(OutputRoute route) {
    std::lock_guard<std::mutex> guard(mLock);
    if (!ensureMixerLocked()) {
        LOG(ERROR) << __func__ << ": mixer unavailable";
        return false;
    }
    if (mActiveOutput == route) {
        return true;
    }
    if (mActiveOutput != OutputRoute::NONE) {
        disableOutputRouteLocked();
    }

    LOG(INFO) << "Enabling output route: " << toString(route);
    switch (route) {
        case OutputRoute::SPEAKER:
            setCtlEnumLocked("AIF3TX1 Input 1", "AIF1RX1");
            setCtlEnumLocked("AIF3TX2 Input 1", "AIF1RX2");
            setCtlIntLocked("AIF3TX1 Input 1 Volume", 32);
            setCtlIntLocked("AIF3TX2 Input 1 Volume", 32);
            setCtlEnumLocked("Amp Input", "Left");
            setCtlIntLocked("Speaker Switch", 1);
            break;
        case OutputRoute::EARPIECE:
            setCtlEnumLocked("EPOUT Input 1", "AIF1RX1");
            setCtlEnumLocked("EPOUT Input 2", "AIF1RX2");
            setCtlIntLocked("EPOUT Input 1 Volume", 32);
            setCtlIntLocked("EPOUT Input 2 Volume", 32);
            setCtlIntLocked("EPOUT Digital Volume", 128);
            setCtlIntLocked("EPOUT Digital Switch", 1);
            setCtlIntLocked("Earpiece Switch", 1);
            break;
        case OutputRoute::HEADPHONE_WM8998:
            setCtlEnumLocked("Headphone Path", "WM8998");
            setCtlIntLocked("HiFi DAC Power Switch", 0);
            setCtlEnumLocked("HPOUTL Input 1", "AIF1RX1");
            setCtlEnumLocked("HPOUTR Input 1", "AIF1RX2");
            setCtlIntLocked("HPOUTL Input 1 Volume", 32);
            setCtlIntLocked("HPOUTR Input 1 Volume", 32);
            setCtlInt2Locked("HPOUT Digital Volume", 128, 128);
            setCtlInt2Locked("HPOUT Digital Switch", 1, 1);
            setCtlIntLocked("Headphone Switch", 1);
            break;
        case OutputRoute::HEADPHONE_HIFI:
            // Keep WM8998 HPOUT muted; hw:0,1 startup/hw_params automatically power on
            // ES9018K2M + OPA1612 and switch Headphone Path to "ES9018K2M HiFi".
            setCtlIntLocked("Headphone Switch", 0);
            setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
            setCtlInt2Locked("HiFi Playback Volume", 223, 223);
            setCtlIntLocked("HiFi Left Volume", 223);
            setCtlIntLocked("HiFi Right Volume", 223);
            applyHifiGainLocked(mHifiHighGain.load(std::memory_order_acquire));
            break;
        case OutputRoute::NONE:
            break;
    }

    mActiveOutput = route;
    return true;
}

void M86AudioRouter::disableOutputRoute() {
    std::lock_guard<std::mutex> guard(mLock);
    disableOutputRouteLocked();
}

void M86AudioRouter::disableInputRouteLocked() {
    switch (mActiveInput) {
        case InputRoute::MAIN_MIC:
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case InputRoute::HEADSET_MIC:
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case InputRoute::NONE:
            break;
    }
    mActiveInput = InputRoute::NONE;
}

bool M86AudioRouter::enableInputRoute(InputRoute route) {
    std::lock_guard<std::mutex> guard(mLock);
    if (!ensureMixerLocked()) {
        LOG(ERROR) << __func__ << ": mixer unavailable";
        return false;
    }
    if (mActiveInput == route) {
        return true;
    }
    if (mActiveInput != InputRoute::NONE) {
        disableInputRouteLocked();
    }

    LOG(INFO) << "Enabling input route: " << toString(route);
    switch (route) {
        case InputRoute::MAIN_MIC:
            setCtlEnumLocked("IN1L Mux", "A");
            setCtlIntLocked("IN1L Volume", 16);
            setCtlIntLocked("IN1L Digital Volume", 128);
            setCtlIntLocked("IN1L HPF Switch", 1);
            setCtlEnumLocked("AIF1TX1 Input 1", "IN1L");
            setCtlEnumLocked("AIF1TX2 Input 1", "IN1L");
            setCtlIntLocked("AIF1TX1 Input 1 Volume", 32);
            setCtlIntLocked("AIF1TX2 Input 1 Volume", 32);
            setCtlIntLocked("Main Mic Switch", 1);
            break;
        case InputRoute::HEADSET_MIC:
            setCtlEnumLocked("IN2 Mux", "B");
            setCtlIntLocked("IN2 Volume", 16);
            setCtlIntLocked("IN2 Digital Volume", 128);
            setCtlIntLocked("IN2 HPF Switch", 1);
            setCtlEnumLocked("AIF1TX1 Input 1", "IN2L");
            setCtlEnumLocked("AIF1TX2 Input 1", "IN2L");
            setCtlIntLocked("AIF1TX1 Input 1 Volume", 32);
            setCtlIntLocked("AIF1TX2 Input 1 Volume", 32);
            setCtlIntLocked("Headset Mic Switch", 1);
            break;
        case InputRoute::NONE:
            break;
    }

    mActiveInput = route;
    return true;
}

void M86AudioRouter::disableInputRoute() {
    std::lock_guard<std::mutex> guard(mLock);
    disableInputRouteLocked();
}

bool M86AudioRouter::setHifiEnabled(bool enabled) {
    mHifiEnabled.store(enabled, std::memory_order_release);
    if (!::android::base::SetProperty(kPropHifiEnabled, enabled ? "1" : "0")) {
        LOG(WARNING) << "Failed to persist " << kPropHifiEnabled;
    }
    LOG(INFO) << "Hi-Fi enabled set to " << (enabled ? "1" : "0");
    return true;
}

bool M86AudioRouter::applyHifiGainLocked(bool highGain) {
    return setCtlEnumLocked("HiFi Gain", highGain ? "High Gain" : "Low Gain");
}

bool M86AudioRouter::setHifiHighGain(bool highGain) {
    std::lock_guard<std::mutex> guard(mLock);
    mHifiHighGain.store(highGain, std::memory_order_release);
    if (!::android::base::SetProperty(kPropHifiGain, highGain ? "high" : "low")) {
        LOG(WARNING) << "Failed to persist " << kPropHifiGain;
    }
    // Kernel es9018k2m_gain_put handles mute/ramp/unmute cleanly even while streaming.
    bool ok = applyHifiGainLocked(highGain);
    LOG(INFO) << "Hi-Fi gain set to " << (highGain ? "high" : "low") << " (mixer ok=" << ok << ")";
    return ok;
}

}  // namespace aidl::android::hardware::audio::core::m86
