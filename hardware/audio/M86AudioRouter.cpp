/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Router"

#include "M86AudioRouter.h"

#include <algorithm>
#include <cmath>

#include <android-base/logging.h>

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

const char* toString(OutputStreamRole role) {
    switch (role) {
        case OutputStreamRole::PRIMARY:
            return "PRIMARY";
        case OutputStreamRole::HIFI_96K:
            return "HIFI_96K";
        case OutputStreamRole::HIFI_192K:
            return "HIFI_192K";
        case OutputStreamRole::DIRECT_PCM:
            return "DIRECT_PCM";
    }
    return "UNKNOWN";
}

const char* toString(InputRoute route) {
    switch (route) {
        case InputRoute::NONE:
            return "NONE";
        case InputRoute::MAIN_MIC:
            return "MAIN_MIC";
        case InputRoute::BACK_MIC:
            return "BACK_MIC";
        case InputRoute::HEADSET_MIC:
            return "HEADSET_MIC";
    }
    return "UNKNOWN";
}

const char* toString(HifiGainMode mode) {
    switch (mode) {
        case HifiGainMode::AUTO:
            return "auto";
        case HifiGainMode::LOW:
            return "low";
        case HifiGainMode::HIGH:
            return "high";
        case HifiGainMode::LINEOUT:
            return "lineout";
    }
    return "auto";
}

const char* toString(HifiFilterMode mode) {
    switch (mode) {
        case HifiFilterMode::FAST:
            return "fast";
        case HifiFilterMode::SLOW:
            return "slow";
        case HifiFilterMode::MIN_PHASE:
            return "min_phase";
        case HifiFilterMode::CUSTOM:
            return "custom";
    }
    return "custom";
}

const char* filterAlsaEnumName(HifiFilterMode mode) {
    switch (mode) {
        case HifiFilterMode::FAST:
            return "Fast Roll-Off";
        case HifiFilterMode::SLOW:
            return "Slow Roll-Off";
        case HifiFilterMode::MIN_PHASE:
            return "Minimum Phase";
        case HifiFilterMode::CUSTOM:
            return "Meizu Custom FIR";
    }
    return "Meizu Custom FIR";
}

bool parseHifiGainMode(std::string_view value, HifiGainMode* out) {
    if (out == nullptr) return false;
    if (value == "auto" || value == "0") {
        *out = HifiGainMode::AUTO;
        return true;
    }
    if (value == "low" || value == "Low Gain" || value == "1") {
        *out = HifiGainMode::LOW;
        return true;
    }
    if (value == "high" || value == "High Gain" || value == "2") {
        *out = HifiGainMode::HIGH;
        return true;
    }
    if (value == "lineout" || value == "3") {
        *out = HifiGainMode::LINEOUT;
        return true;
    }
    return false;
}

bool parseHifiFilterMode(std::string_view value, HifiFilterMode* out) {
    if (out == nullptr) return false;
    if (value == "fast" || value == "Fast Roll-Off" || value == "0") {
        *out = HifiFilterMode::FAST;
        return true;
    }
    if (value == "slow" || value == "Slow Roll-Off" || value == "1") {
        *out = HifiFilterMode::SLOW;
        return true;
    }
    if (value == "min_phase" || value == "Minimum Phase" || value == "2") {
        *out = HifiFilterMode::MIN_PHASE;
        return true;
    }
    if (value == "custom" || value == "Meizu Custom FIR" || value == "3") {
        *out = HifiFilterMode::CUSTOM;
        return true;
    }
    return false;
}

OutputRoute resolveOutputRouteFromKinds(const std::vector<AudioDeviceKind>& devices,
                                        bool hifiEnabled) {
    if (devices.empty()) {
        return OutputRoute::SPEAKER;
    }
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::WIRED_HEADPHONE || kind == AudioDeviceKind::WIRED_HEADSET) {
            return hifiEnabled ? OutputRoute::HEADPHONE_HIFI : OutputRoute::HEADPHONE_WM8998;
        }
    }
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::EARPIECE) {
            return OutputRoute::EARPIECE;
        }
    }
    return OutputRoute::SPEAKER;
}

InputRoute resolveInputRouteFromKinds(const std::vector<AudioDeviceKind>& devices) {
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::HEADSET_MIC) {
            return InputRoute::HEADSET_MIC;
        }
    }
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::BACK_MIC) {
            return InputRoute::BACK_MIC;
        }
    }
    return InputRoute::MAIN_MIC;
}

bool isPdmInputRoute(InputRoute route) {
    return route == InputRoute::MAIN_MIC || route == InputRoute::BACK_MIC;
}

int pcmDeviceForOutputRoute(OutputRoute route) {
    return route == OutputRoute::HEADPHONE_HIFI ? M86AudioRouter::kHifiPcmDevice
                                                : M86AudioRouter::kPrimaryPcmDevice;
}

int computeEffectiveImpedanceOhms(int rawImpedanceOhms) {
    if (rawImpedanceOhms <= 0) {
        return -1;
    }
    return std::max(1, rawImpedanceOhms - M86AudioRouter::kJackSeriesOhms);
}

HifiGainDecision computeHifiGainDecision(HifiGainMode mode, int rawImpedanceOhms) {
    const int eff = computeEffectiveImpedanceOhms(rawImpedanceOhms);

    // Unknown / unreadable / unplugged impedance: fail-SAFE Low Gain.
    // Never engage High Gain unless valid eff >= 20 ohm (or >= 50 ohm for lineout).
    if (eff < 0) {
        if (mode == HifiGainMode::LINEOUT) {
            return HifiGainDecision{
                    .highGain = false,
                    .ceilingVolume = M86AudioRouter::kHifiVolume0dB,
                    .effectiveImpedanceOhms = -1,
                    .clampedLowGain = false,
            };
        }
        return HifiGainDecision{
                .highGain = false,
                .ceilingVolume = M86AudioRouter::kHifiVolumeMinus6dB,
                .effectiveImpedanceOhms = -1,
                .clampedLowGain = (mode == HifiGainMode::HIGH),
        };
    }

    switch (mode) {
        case HifiGainMode::AUTO: {
            if (eff <= 7) {
                return {false, 243, eff, false};  // Low Gain, -6 dB
            }
            if (eff <= 12) {
                return {false, 249, eff, false};  // Low Gain, -3 dB
            }
            if (eff <= 64) {
                return {false, 255, eff, false};  // Low Gain, 0 dB
            }
            return {true, 255, eff, false};       // High Gain, 0 dB
        }
        case HifiGainMode::LOW: {
            if (eff <= 7) {
                return {false, 243, eff, false};  // Low Gain, -6 dB
            }
            if (eff <= 12) {
                return {false, 249, eff, false};  // Low Gain, -3 dB
            }
            return {false, 255, eff, false};      // Low Gain, 0 dB
        }
        case HifiGainMode::HIGH: {
            // Mandatory <20 ohm IEM safety clamp: never drive <20 ohm loads in High Gain.
            if (eff <= 7) {
                return {false, 243, eff, true};   // Clamped Low Gain, -6 dB
            }
            if (eff <= 12) {
                return {false, 249, eff, true};   // Clamped Low Gain, -3 dB
            }
            if (eff <= 19) {
                return {false, 255, eff, true};   // Clamped Low Gain, 0 dB
            }
            if (eff <= 29) {
                return {true, 243, eff, false};   // High Gain, -6 dB
            }
            if (eff <= 39) {
                return {true, 247, eff, false};   // High Gain, -4 dB
            }
            if (eff <= 49) {
                return {true, 251, eff, false};   // High Gain, -2 dB
            }
            if (eff <= 59) {
                return {true, 253, eff, false};   // High Gain, -1 dB
            }
            return {true, 255, eff, false};       // High Gain, 0 dB
        }
        case HifiGainMode::LINEOUT: {
            // Line Out holds 0 dB (255) on Direct PCM; High Gain only for >= 50 ohm line loads.
            return {eff >= 50, 255, eff, false};
        }
    }

    return HifiGainDecision{};
}

int computeHifiHardwareVolume(int ceilingVol, float linearVol, bool lineOut) {
    const int clampedCeiling = std::clamp(ceilingVol, 0, M86AudioRouter::kHifiVolume0dB);
    if (!std::isfinite(linearVol) || linearVol <= 0.0f) {
        return 0;
    }
    if (lineOut) {
        return M86AudioRouter::kHifiVolume0dB;
    }
    const float clampedLin = std::clamp(linearVol, 0.0f, 1.0f);
    // 0.5 dB/step -> attenSteps = round(-2 * 20 * log10(v)) = round(-40 * log10(v)).
    const int attenSteps =
            static_cast<int>(std::lround(-40.0 * std::log10(static_cast<double>(clampedLin))));
    return std::clamp(clampedCeiling - attenSteps, 0, clampedCeiling);
}

int computeWm8998DigitalVolume(float linearVol) {
    if (!std::isfinite(linearVol) || linearVol <= 0.0f) {
        return 0;
    }
    const float clampedLin = std::clamp(linearVol, 0.0f, 1.0f);
    // WM8998 HPOUT Digital Volume: 0..128 = -64 dB..0 dB in 0.5 dB/step.
    const int attenSteps =
            static_cast<int>(std::lround(-40.0 * std::log10(static_cast<double>(clampedLin))));
    return std::clamp(M86AudioRouter::kWm8998Digital0dB - attenSteps, 0,
                      M86AudioRouter::kWm8998Digital0dB);
}

M86AudioRouter::M86AudioRouter(std::unique_ptr<MixerBackend> mixerBackend,
                               std::unique_ptr<PropertyStore> propStore)
    : mMixer(std::move(mixerBackend)), mProps(std::move(propStore)) {}

M86AudioRouter::~M86AudioRouter() {
    std::lock_guard<std::mutex> guard(mLock);
    if (mMixer != nullptr && mMixer->isOpen()) {
        disableOutputRouteLocked();
        disableInputRouteLocked();
        mMixer->close();
    }
}

bool M86AudioRouter::init() {
    std::lock_guard<std::mutex> guard(mLock);

    const bool enabled = mProps ? mProps->getBool(kPropHifiEnabled, false) : false;
    const std::string gainProp = mProps ? mProps->get(kPropHifiGain, "auto") : "auto";
    HifiGainMode gainMode = HifiGainMode::AUTO;
    if (!parseHifiGainMode(gainProp, &gainMode)) {
        gainMode = HifiGainMode::AUTO;
    }
    // Safety rule: never persist or restore Line Out across boots.
    if (gainMode == HifiGainMode::LINEOUT) {
        LOG(INFO) << "Auto-resetting persisted Hi-Fi gain from lineout to auto at boot";
        gainMode = HifiGainMode::AUTO;
        if (mProps) {
            mProps->set(kPropHifiGain, toString(gainMode));
        }
    }

    const std::string filterProp = mProps ? mProps->get(kPropHifiFilter, "custom") : "custom";
    HifiFilterMode filterMode = HifiFilterMode::CUSTOM;
    if (!parseHifiFilterMode(filterProp, &filterMode)) {
        filterMode = HifiFilterMode::CUSTOM;
    }

    mHifiEnabled.store(enabled, std::memory_order_release);
    mHifiGainMode.store(gainMode, std::memory_order_release);
    mHifiFilterMode.store(filterMode, std::memory_order_release);
    mHifiActiveMask.store(0, std::memory_order_release);
    mActivePrimaryPcmRoute = OutputRoute::NONE;
    mHifiRouteActive = false;
    mDirectOutputActive = false;
    mDirectHwVolL = 1.0f;
    mDirectHwVolR = 1.0f;
    mLastRawImpedanceOhms = 0;
    mLastGainDecision = computeHifiGainDecision(gainMode, 0);

    if (!ensureMixerLocked()) {
        LOG(ERROR) << "Failed to open ALSA mixer card " << kAlsaCard;
        return false;
    }

    LOG(INFO) << "M86AudioRouter initialized: hifi_enabled=" << enabled
              << " hifi_gain=" << toString(gainMode)
              << " hifi_filter=" << toString(filterMode)
              << " eff_imp=" << mLastGainDecision.effectiveImpedanceOhms;
    return true;
}

bool M86AudioRouter::ensureMixerLocked() {
    if (mMixer == nullptr) {
        return false;
    }
    if (mMixer->isOpen()) {
        return true;
    }
    if (!mMixer->open(kAlsaCard)) {
        return false;
    }
    if (!mBootSeqApplied) {
        mBootSeqApplied = true;
        applyBootSequenceLocked();
        refreshHeadphoneImpedanceLocked();
        applyHifiFilterLocked(mHifiFilterMode.load(std::memory_order_acquire));
        applyHifiGainAndVolumeLocked();
    }
    return true;
}

bool M86AudioRouter::setCtlIntLocked(const char* name, int value) {
    if (!ensureMixerLocked()) return false;
    if (!mMixer->setInt(name, value)) {
        LOG(WARNING) << "Failed to set mixer ctl '" << name << "' = " << value;
        return false;
    }
    return true;
}

bool M86AudioRouter::setCtlInt2Locked(const char* name, int val0, int val1) {
    if (!ensureMixerLocked()) return false;
    if (!mMixer->setInt2(name, val0, val1)) {
        LOG(WARNING) << "Failed to set mixer ctl '" << name << "' = " << val0 << "," << val1;
        return false;
    }
    return true;
}

bool M86AudioRouter::setCtlEnumLocked(const char* name, const char* value) {
    if (!ensureMixerLocked()) return false;
    if (!mMixer->setEnum(name, value)) {
        LOG(WARNING) << "Failed to set mixer enum '" << name << "' = '" << value << "'";
        return false;
    }
    return true;
}

bool M86AudioRouter::setCtlBytesLocked(const char* name, const uint8_t* data, size_t size) {
    if (!ensureMixerLocked()) return false;
    if (!mMixer->setBytes(name, data, size)) {
        LOG(WARNING) << "Failed to set mixer bytes '" << name << "' (" << size << " bytes)";
        return false;
    }
    return true;
}

bool M86AudioRouter::getCtlIntLocked(const char* name, int* outValue) {
    if (!ensureMixerLocked() || outValue == nullptr) return false;
    return mMixer->getInt(name, outValue);
}

void M86AudioRouter::applyBootSequenceLocked() {
    setCtlIntLocked("Headphone Switch", 0);
    setCtlIntLocked("Earpiece Switch", 0);
    setCtlIntLocked("Speaker Switch", 0);
    setCtlIntLocked("Main Mic Switch", 0);
    setCtlIntLocked("Headset Mic Switch", 0);

    // Default ES705 to digital pass-through (DHWPT) until built-in PDM capture is requested.
    setCtlEnumLocked("ES705 Route", "DHWPT");

    // Headphone (OUT1L/OUT1R) default 0 dB digital & mixer volumes.
    setCtlIntLocked("HPOUTL Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("HPOUTR Input 1 Volume", kWm8998Mixer0dB);
    setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);

    // HiFi DAC (ES9018K2M + OPA1612) default: off, fail-safe Low Gain @ -6 dB (243), WM8998 path.
    setCtlIntLocked("HiFi DAC Power Switch", 0);
    setCtlEnumLocked("Headphone Path", "WM8998");
    setCtlInt2Locked("HiFi Playback Volume", kHifiVolumeMinus6dB, kHifiVolumeMinus6dB);
    setCtlEnumLocked("HiFi Gain", "Low Gain");

    // Earpiece (OUT3L) default -6 dB stereo-to-mono downmix, 0 dB digital volume.
    setCtlIntLocked("EPOUT Input 1 Volume", kWm8998MixerMinus6dB);
    setCtlIntLocked("EPOUT Input 2 Volume", kWm8998MixerMinus6dB);
    setCtlIntLocked("EPOUT Digital Volume", kWm8998Digital0dB);

    // Speaker (WM8998 DSP -> AIF3 -> TFA9890) idle clean state.
    clearSpeakerDspLocked();
    setCtlIntLocked("AIF3TX1 Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("AIF3TX2 Input 1 Volume", kWm8998Mixer0dB);
    setCtlEnumLocked("Amp Input", "Left");

    // Capture (AIF1TX1/AIF1TX2): never route floating IN1L; leave inputs unconnected at boot.
    setCtlEnumLocked("AIF1TX1 Input 1", "None");
    setCtlEnumLocked("AIF1TX2 Input 1", "None");
    setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("AIF1TX2 Input 1 Volume", kWm8998Mixer0dB);

    // Headset mic (IN2B): Flyme 5.1.5.0 stock +31 dB analog PGA, 0 dB digital, HPF enabled.
    setCtlEnumLocked("IN2 Mux", "B");
    setCtlIntLocked("IN2 Volume", kHeadsetMicPgaVolume);
    setCtlIntLocked("IN2 Digital Volume", kWm8998Digital0dB);
    setCtlIntLocked("IN2 HPF Switch", 1);
}

void M86AudioRouter::clearSpeakerDspLocked() {
    setCtlEnumLocked("AIF3TX1 Input 1", "None");
    setCtlEnumLocked("AIF3TX1 Input 2", "None");
    setCtlEnumLocked("AIF3TX2 Input 1", "None");
    setCtlEnumLocked("DRC1L Input", "None");
    setCtlEnumLocked("EQ3 Input", "None");
    setCtlEnumLocked("LHPF1 Input 1", "None");
    setCtlEnumLocked("LHPF1 Input 2", "None");
}

bool M86AudioRouter::enableSpeakerDspLocked() {
    // Safe WM8998 Speaker DSP chain (strictly <= 0 dB net gain, peak ceiling <= -1.4 dBFS):
    //   (AIF1RX1 @ -6 dB + AIF1RX2 @ -6 dB) -> LHPF1 (140 Hz HPF) ->
    //   EQ3 (factory 5-band, B4 -7 dB @ 2.4 kHz microspeaker peak) ->
    //   DRC1L (16:1 peak limiter + anticlip above -1.5 dBFS, 1:1 unity below) -> AIF3TX1.
    bool ok = true;
    ok &= setCtlEnumLocked("LHPF1 Mode", "High-pass");
    ok &= setCtlBytesLocked("LHPF1 Coefficients", kSpeakerLhpf140HzCoeff.data(),
                            kSpeakerLhpf140HzCoeff.size());
    ok &= setCtlEnumLocked("LHPF1 Input 1", "AIF1RX1");
    ok &= setCtlEnumLocked("LHPF1 Input 2", "AIF1RX2");
    ok &= setCtlIntLocked("LHPF1 Input 1 Volume", kWm8998MixerMinus6dB);
    ok &= setCtlIntLocked("LHPF1 Input 2 Volume", kWm8998MixerMinus6dB);

    ok &= setCtlIntLocked("EQ3 Mode Switch", 0);
    ok &= setCtlIntLocked("EQ3 B1 Volume", 12);  // 0 dB
    ok &= setCtlIntLocked("EQ3 B2 Volume", 12);  // 0 dB
    ok &= setCtlIntLocked("EQ3 B3 Volume", 12);  // 0 dB
    ok &= setCtlIntLocked("EQ3 B4 Volume", 5);   // -7 dB (attenuates microspeaker 2-3.5 kHz peak)
    ok &= setCtlIntLocked("EQ3 B5 Volume", 12);  // 0 dB
    ok &= setCtlEnumLocked("EQ3 Input", "LHPF1");
    ok &= setCtlIntLocked("EQ3 Input Volume", kWm8998Mixer0dB);

    ok &= setCtlBytesLocked("DRC1", kSpeakerDrc1Limiter.data(), kSpeakerDrc1Limiter.size());
    ok &= setCtlEnumLocked("DRC1L Input", "EQ3");
    ok &= setCtlIntLocked("DRC1L Input Volume", kWm8998Mixer0dB);

    ok &= setCtlEnumLocked("AIF3TX1 Input 1", "DRC1L");
    ok &= setCtlIntLocked("AIF3TX1 Input 1 Volume", kWm8998Mixer0dB);
    ok &= setCtlEnumLocked("AIF3TX1 Input 2", "None");
    ok &= setCtlEnumLocked("AIF3TX2 Input 1", "None");
    return ok;
}

void M86AudioRouter::refreshHeadphoneImpedanceLocked() {
    int rawOhms = 0;
    if (getCtlIntLocked("Headphone Impedance", &rawOhms) && rawOhms > 0) {
        mLastRawImpedanceOhms = rawOhms;
    } else {
        mLastRawImpedanceOhms = 0;
    }
    mLastGainDecision =
            computeHifiGainDecision(mHifiGainMode.load(std::memory_order_acquire),
                                    mLastRawImpedanceOhms);
}

bool M86AudioRouter::applyHifiGainAndVolumeLocked() {
    const HifiGainMode mode = mHifiGainMode.load(std::memory_order_acquire);
    mLastGainDecision = computeHifiGainDecision(mode, mLastRawImpedanceOhms);

    bool ok = setCtlEnumLocked("HiFi Gain", mLastGainDecision.highGain ? "High Gain" : "Low Gain");

    int volL = mLastGainDecision.ceilingVolume;
    int volR = mLastGainDecision.ceilingVolume;
    if (mDirectOutputActive) {
        const bool isLineOut = (mode == HifiGainMode::LINEOUT);
        volL = computeHifiHardwareVolume(mLastGainDecision.ceilingVolume, mDirectHwVolL, isLineOut);
        volR = computeHifiHardwareVolume(mLastGainDecision.ceilingVolume, mDirectHwVolR, isLineOut);
    }
    ok &= setCtlInt2Locked("HiFi Playback Volume", volL, volR);
    return ok;
}

bool M86AudioRouter::applyHifiFilterLocked(HifiFilterMode mode) {
    return setCtlEnumLocked("HiFi Filter", filterAlsaEnumName(mode));
}

bool M86AudioRouter::applyWm8998HeadphoneVolumeLocked() {
    if (mDirectOutputActive) {
        const int volL = computeWm8998DigitalVolume(mDirectHwVolL);
        const int volR = computeWm8998DigitalVolume(mDirectHwVolR);
        return setCtlInt2Locked("HPOUT Digital Volume", volL, volR);
    }
    return setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);
}

void M86AudioRouter::disablePrimaryPcmRouteLocked() {
    switch (mActivePrimaryPcmRoute) {
        case OutputRoute::SPEAKER:
            setCtlIntLocked("Speaker Switch", 0);
            clearSpeakerDspLocked();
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
            setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);
            setCtlEnumLocked("HPOUTL Input 1", "None");
            setCtlEnumLocked("HPOUTR Input 1", "None");
            break;
        case OutputRoute::HEADPHONE_HIFI:
        case OutputRoute::NONE:
            break;
    }
    mActivePrimaryPcmRoute = OutputRoute::NONE;
}

void M86AudioRouter::disableHifiRouteLocked() {
    if (!mHifiRouteActive) {
        return;
    }
    // Kernel es9018k2m_dai_shutdown mutes and powers off ES9018K2M + OPA1612;
    // explicitly restore WM8998 analog path and ensure manual power switch is off.
    setCtlEnumLocked("Headphone Path", "WM8998");
    setCtlIntLocked("HiFi DAC Power Switch", 0);
    mHifiRouteActive = false;
}

void M86AudioRouter::disableOutputRouteLocked() {
    disableHifiRouteLocked();
    disablePrimaryPcmRouteLocked();
}

bool M86AudioRouter::enableOutputRoute(OutputRoute route) {
    std::lock_guard<std::mutex> guard(mLock);
    if (!ensureMixerLocked()) {
        LOG(ERROR) << __func__ << ": mixer unavailable";
        return false;
    }

    if (route == OutputRoute::NONE) {
        return true;
    }

    if (route == OutputRoute::HEADPHONE_HIFI) {
        // HEADPHONE_HIFI shares the 3.5mm jack analog switch with HEADPHONE_WM8998,
        // so tear down HEADPHONE_WM8998 if active, while leaving SPEAKER / EARPIECE untouched.
        if (mActivePrimaryPcmRoute == OutputRoute::HEADPHONE_WM8998) {
            disablePrimaryPcmRouteLocked();
        }
        if (mHifiRouteActive) {
            // Re-sync impedance, filter, and volume/gain on active Hi-Fi path (e.g., stream handoff).
            refreshHeadphoneImpedanceLocked();
            applyHifiFilterLocked(mHifiFilterMode.load(std::memory_order_acquire));
            applyHifiGainAndVolumeLocked();
            return true;
        }
        LOG(INFO) << "Enabling output route: " << toString(route);
        // Keep WM8998 HPOUT muted; hw:0,1 startup/hw_params power on ES9018K2M + OPA1612
        // and switch Headphone Path to "ES9018K2M HiFi".
        setCtlIntLocked("Headphone Switch", 0);
        setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
        refreshHeadphoneImpedanceLocked();
        applyHifiFilterLocked(mHifiFilterMode.load(std::memory_order_acquire));
        applyHifiGainAndVolumeLocked();
        mHifiRouteActive = true;
        return true;
    }

    // Primary PCM (hw:0,0) routes: SPEAKER, EARPIECE, HEADPHONE_WM8998.
    // Only HEADPHONE_WM8998 conflicts with HEADPHONE_HIFI (shared 3.5mm analog switch).
    if (route == OutputRoute::HEADPHONE_WM8998 && mHifiRouteActive) {
        disableHifiRouteLocked();
    }

    if (mActivePrimaryPcmRoute == route) {
        if (route == OutputRoute::HEADPHONE_WM8998) {
            applyWm8998HeadphoneVolumeLocked();
        }
        return true;
    }
    if (mActivePrimaryPcmRoute != OutputRoute::NONE) {
        disablePrimaryPcmRouteLocked();
    }

    LOG(INFO) << "Enabling output route: " << toString(route);
    switch (route) {
        case OutputRoute::SPEAKER:
            if (!enableSpeakerDspLocked()) {
                LOG(WARNING) << "Speaker WM8998 DSP chain unavailable; falling back to direct "
                                "-6 dB mono sum on AIF3TX1";
                clearSpeakerDspLocked();
                setCtlEnumLocked("AIF3TX1 Input 1", "AIF1RX1");
                setCtlEnumLocked("AIF3TX1 Input 2", "AIF1RX2");
                setCtlIntLocked("AIF3TX1 Input 1 Volume", kWm8998MixerMinus6dB);
                setCtlIntLocked("AIF3TX1 Input 2 Volume", kWm8998MixerMinus6dB);
            }
            setCtlEnumLocked("Amp Input", "Left");
            setCtlIntLocked("Speaker Switch", 1);
            break;
        case OutputRoute::EARPIECE:
            setCtlEnumLocked("EPOUT Input 1", "AIF1RX1");
            setCtlEnumLocked("EPOUT Input 2", "AIF1RX2");
            setCtlIntLocked("EPOUT Input 1 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("EPOUT Input 2 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("EPOUT Digital Volume", kWm8998Digital0dB);
            setCtlIntLocked("EPOUT Digital Switch", 1);
            setCtlIntLocked("Earpiece Switch", 1);
            break;
        case OutputRoute::HEADPHONE_WM8998:
            setCtlEnumLocked("Headphone Path", "WM8998");
            setCtlIntLocked("HiFi DAC Power Switch", 0);
            setCtlEnumLocked("HPOUTL Input 1", "AIF1RX1");
            setCtlEnumLocked("HPOUTR Input 1", "AIF1RX2");
            setCtlIntLocked("HPOUTL Input 1 Volume", kWm8998Mixer0dB);
            setCtlIntLocked("HPOUTR Input 1 Volume", kWm8998Mixer0dB);
            applyWm8998HeadphoneVolumeLocked();
            setCtlInt2Locked("HPOUT Digital Switch", 1, 1);
            setCtlIntLocked("Headphone Switch", 1);
            break;
        case OutputRoute::HEADPHONE_HIFI:
        case OutputRoute::NONE:
            break;
    }

    mActivePrimaryPcmRoute = route;
    return true;
}

void M86AudioRouter::disableOutputRoute() {
    std::lock_guard<std::mutex> guard(mLock);
    disableOutputRouteLocked();
}

void M86AudioRouter::disableOutputRoute(OutputRoute route) {
    std::lock_guard<std::mutex> guard(mLock);
    if (route == OutputRoute::HEADPHONE_HIFI) {
        disableHifiRouteLocked();
    } else if (route != OutputRoute::NONE && mActivePrimaryPcmRoute == route) {
        disablePrimaryPcmRouteLocked();
    }
}

void M86AudioRouter::disableInputRouteLocked() {
    switch (mActiveInput) {
        case InputRoute::MAIN_MIC:
        case InputRoute::BACK_MIC:
            setCtlEnumLocked("ES705 Route", "DHWPT");
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case InputRoute::HEADSET_MIC:
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            setCtlEnumLocked("ES705 Route", "DHWPT");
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

    // MAIN_MIC and BACK_MIC share the same ES705 "Board Mic" PDM route; avoid redundant SPI hops.
    if (isPdmInputRoute(mActiveInput) && isPdmInputRoute(route)) {
        LOG(INFO) << "Input route staying on ES705 Board Mic: " << toString(mActiveInput) << " -> "
                  << toString(route);
        mActiveInput = route;
        return true;
    }

    if (mActiveInput != InputRoute::NONE) {
        disableInputRouteLocked();
    }

    LOG(INFO) << "Enabling input route: " << toString(route);
    switch (route) {
        case InputRoute::MAIN_MIC:
        case InputRoute::BACK_MIC: {
            // Built-in PDM microphones are captured by ES705 DSP (PDM2/PDM3) and streamed
            // directly to Exynos I2S1 (ES705 Port A). Keep WM8998 AIF1TX disconnected so
            // floating IN1AL is never injected, while Main Mic Switch powers MICBIAS2.
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            const bool biasOk = setCtlIntLocked("Main Mic Switch", 1);
            const bool es705Ok = setCtlEnumLocked("ES705 Route", "Board Mic");
            if (!biasOk || !es705Ok) {
                LOG(ERROR) << "Failed to enable built-in PDM mic route " << toString(route)
                           << " (biasOk=" << biasOk << ", es705Ok=" << es705Ok << "); rolling back";
                setCtlEnumLocked("ES705 Route", "DHWPT");
                setCtlIntLocked("Main Mic Switch", 0);
                mActiveInput = InputRoute::NONE;
                return false;
            }
            break;
        }
        case InputRoute::HEADSET_MIC: {
            // Analog 3.5mm CTIA headset mic enters WM8998 IN2B and passes through ES705 DHWPT.
            setCtlEnumLocked("ES705 Route", "DHWPT");
            setCtlIntLocked("Main Mic Switch", 0);
            bool ok = true;
            ok &= setCtlEnumLocked("IN2 Mux", "B");
            ok &= setCtlIntLocked("IN2 Volume", kHeadsetMicPgaVolume);
            ok &= setCtlIntLocked("IN2 Digital Volume", kWm8998Digital0dB);
            ok &= setCtlIntLocked("IN2 HPF Switch", 1);
            ok &= setCtlEnumLocked("AIF1TX1 Input 1", "IN2L");
            ok &= setCtlEnumLocked("AIF1TX2 Input 1", "IN2L");
            ok &= setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
            ok &= setCtlIntLocked("AIF1TX2 Input 1 Volume", kWm8998Mixer0dB);
            ok &= setCtlIntLocked("Headset Mic Switch", 1);
            if (!ok) {
                LOG(ERROR) << "Failed to enable headset mic route; rolling back";
                setCtlIntLocked("Headset Mic Switch", 0);
                setCtlEnumLocked("AIF1TX1 Input 1", "None");
                setCtlEnumLocked("AIF1TX2 Input 1", "None");
                mActiveInput = InputRoute::NONE;
                return false;
            }
            break;
        }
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
    if (mProps && !mProps->set(kPropHifiEnabled, enabled ? "1" : "0")) {
        LOG(WARNING) << "Failed to persist " << kPropHifiEnabled;
    }
    LOG(INFO) << "Hi-Fi enabled set to " << (enabled ? "1" : "0");
    return true;
}

bool M86AudioRouter::setHifiGainMode(HifiGainMode mode) {
    std::lock_guard<std::mutex> guard(mLock);
    mHifiGainMode.store(mode, std::memory_order_release);

    // Never persist "lineout" across reboot/power loss; persist "auto" instead.
    const HifiGainMode persistMode = (mode == HifiGainMode::LINEOUT) ? HifiGainMode::AUTO : mode;
    if (mProps && !mProps->set(kPropHifiGain, toString(persistMode))) {
        LOG(WARNING) << "Failed to persist " << kPropHifiGain;
    }

    refreshHeadphoneImpedanceLocked();
    const bool ok = applyHifiGainAndVolumeLocked();
    LOG(INFO) << "Hi-Fi gain mode set to " << toString(mode)
              << " (effective=" << (mLastGainDecision.highGain ? "high" : "low")
              << ", ceiling=" << mLastGainDecision.ceilingVolume
              << ", eff_imp=" << mLastGainDecision.effectiveImpedanceOhms
              << ", clamped=" << mLastGainDecision.clampedLowGain << ", mixer ok=" << ok << ")";
    return ok;
}

bool M86AudioRouter::isHifiEffectiveHighGain() {
    std::lock_guard<std::mutex> guard(mLock);
    const HifiGainDecision prev = mLastGainDecision;
    refreshHeadphoneImpedanceLocked();
    if (mHifiRouteActive &&
        (mLastGainDecision.highGain != prev.highGain ||
         mLastGainDecision.ceilingVolume != prev.ceilingVolume)) {
        applyHifiGainAndVolumeLocked();
    }
    return mLastGainDecision.highGain;
}

int M86AudioRouter::getHeadphoneImpedanceOhms() {
    std::lock_guard<std::mutex> guard(mLock);
    const HifiGainDecision prev = mLastGainDecision;
    refreshHeadphoneImpedanceLocked();
    if (mHifiRouteActive &&
        (mLastGainDecision.highGain != prev.highGain ||
         mLastGainDecision.ceilingVolume != prev.ceilingVolume)) {
        applyHifiGainAndVolumeLocked();
    }
    return mLastGainDecision.effectiveImpedanceOhms;
}

void M86AudioRouter::onHeadphoneConnectionChanged(bool connected) {
    std::lock_guard<std::mutex> guard(mLock);

    if (mHifiGainMode.load(std::memory_order_acquire) == HifiGainMode::LINEOUT) {
        LOG(INFO) << "Auto-resetting Hi-Fi gain from lineout to auto on wired headphone "
                  << (connected ? "connect" : "disconnect");
        mHifiGainMode.store(HifiGainMode::AUTO, std::memory_order_release);
        if (mProps) {
            mProps->set(kPropHifiGain, toString(HifiGainMode::AUTO));
        }
    }

    if (!connected) {
        mLastRawImpedanceOhms = 0;
        mLastGainDecision =
                computeHifiGainDecision(mHifiGainMode.load(std::memory_order_acquire), 0);
        if (mHifiRouteActive) {
            applyHifiGainAndVolumeLocked();
        }
        return;
    }

    refreshHeadphoneImpedanceLocked();
    if (mHifiRouteActive) {
        applyHifiGainAndVolumeLocked();
    }
}

bool M86AudioRouter::setHifiFilterMode(HifiFilterMode mode) {
    std::lock_guard<std::mutex> guard(mLock);
    mHifiFilterMode.store(mode, std::memory_order_release);
    if (mProps && !mProps->set(kPropHifiFilter, toString(mode))) {
        LOG(WARNING) << "Failed to persist " << kPropHifiFilter;
    }
    const bool ok = applyHifiFilterLocked(mode);
    LOG(INFO) << "Hi-Fi filter set to " << toString(mode) << " ('" << filterAlsaEnumName(mode)
              << "', mixer ok=" << ok << ")";
    return ok;
}

size_t M86AudioRouter::hifiActiveStreamCount() const {
    uint32_t mask = mHifiActiveMask.load(std::memory_order_acquire);
    size_t count = 0;
    while (mask != 0) {
        count += (mask & 1u);
        mask >>= 1u;
    }
    return count;
}

void M86AudioRouter::setStreamHifiActive(OutputStreamRole role, bool active) {
    const uint32_t bit = 1u << static_cast<uint32_t>(role);
    if (active) {
        mHifiActiveMask.fetch_or(bit, std::memory_order_acq_rel);
    } else {
        mHifiActiveMask.fetch_and(~bit, std::memory_order_acq_rel);
    }
}

void M86AudioRouter::setDirectOutputActive(bool active) {
    std::lock_guard<std::mutex> guard(mLock);
    if (mDirectOutputActive == active) {
        return;
    }
    mDirectOutputActive = active;
    if (mHifiRouteActive) {
        applyHifiGainAndVolumeLocked();
    } else if (mActivePrimaryPcmRoute == OutputRoute::HEADPHONE_WM8998) {
        applyWm8998HeadphoneVolumeLocked();
    }
}

bool M86AudioRouter::setDirectHwVolume(float volL, float volR) {
    std::lock_guard<std::mutex> guard(mLock);
    mDirectHwVolL = volL;
    mDirectHwVolR = volR;
    if (!mDirectOutputActive) {
        return true;
    }
    if (mHifiRouteActive) {
        return applyHifiGainAndVolumeLocked();
    }
    if (mActivePrimaryPcmRoute == OutputRoute::HEADPHONE_WM8998) {
        return applyWm8998HeadphoneVolumeLocked();
    }
    return true;
}

OutputRoute M86AudioRouter::activeOutputRoute() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mHifiRouteActive ? OutputRoute::HEADPHONE_HIFI : mActivePrimaryPcmRoute;
}

bool M86AudioRouter::isOutputRouteActive(OutputRoute route) const {
    std::lock_guard<std::mutex> guard(mLock);
    if (route == OutputRoute::HEADPHONE_HIFI) {
        return mHifiRouteActive;
    }
    return mActivePrimaryPcmRoute == route;
}

InputRoute M86AudioRouter::activeInputRoute() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mActiveInput;
}

}  // namespace aidl::android::hardware::audio::core::m86
