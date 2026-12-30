/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Router"

#include "M86AudioRouter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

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
        case OutputRoute::SPEAKER_AND_HEADPHONE:
            return "SPEAKER_AND_HEADPHONE";
        case OutputRoute::HEADPHONE_HIFI:
            return "HEADPHONE_HIFI";
        case OutputRoute::BT_SCO:
            return "BT_SCO";
    }
    return "UNKNOWN";
}

const char* toString(OutputStreamRole role) {
    switch (role) {
        case OutputStreamRole::PRIMARY:
            return "PRIMARY";
        case OutputStreamRole::HIFI_44K:
            return "HIFI_44K";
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
        case InputRoute::BT_SCO_MIC:
            return "BT_SCO_MIC";
    }
    return "UNKNOWN";
}

const char* toString(VoiceCallRoute route) {
    switch (route) {
        case VoiceCallRoute::NONE:
            return "NONE";
        case VoiceCallRoute::EARPIECE:
            return "EARPIECE";
        case VoiceCallRoute::SPEAKER:
            return "SPEAKER";
        case VoiceCallRoute::WIRED_HEADPHONE:
            return "WIRED_HEADPHONE";
        case VoiceCallRoute::WIRED_HEADSET:
            return "WIRED_HEADSET";
        case VoiceCallRoute::BT_SCO:
            return "BT_SCO";
    }
    return "UNKNOWN";
}

const char* toString(M86AudioMode mode) {
    switch (mode) {
        case M86AudioMode::NORMAL:
            return "NORMAL";
        case M86AudioMode::RINGTONE:
            return "RINGTONE";
        case M86AudioMode::IN_CALL:
            return "IN_CALL";
        case M86AudioMode::IN_COMMUNICATION:
            return "IN_COMMUNICATION";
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

const char* es705VoiceRouteName(VoiceCallRoute route, bool wideband, bool btNrecEnabled) {
    switch (route) {
        case VoiceCallRoute::EARPIECE:
            return wideband ? "Voice WB Handset" : "Voice NB Handset";
        case VoiceCallRoute::SPEAKER:
            return wideband ? "Voice WB Speaker" : "Voice NB Speaker";
        case VoiceCallRoute::WIRED_HEADPHONE:
            return wideband ? "Voice WB Headphone" : "Voice NB Headphone";
        case VoiceCallRoute::WIRED_HEADSET:
            return wideband ? "Voice WB Headset" : "Voice NB Headset";
        case VoiceCallRoute::BT_SCO:
            if (wideband) {
                return btNrecEnabled ? "Voice WB BT" : "Voice WB BT NREC Off";
            }
            return btNrecEnabled ? "Voice NB BT" : "Voice NB BT NREC Off";
        case VoiceCallRoute::NONE:
            return "DHWPT";
    }
    return "DHWPT";
}

const char* es705VoipRouteName(OutputRoute outRoute, InputRoute inRoute, bool btNrecEnabled) {
    if (inRoute == InputRoute::BT_SCO_MIC || outRoute == OutputRoute::BT_SCO) {
        return btNrecEnabled ? "VoIP BT" : "VoIP BT NREC Off";
    }
    if (inRoute == InputRoute::HEADSET_MIC) {
        return "VoIP Headset";
    }
    if (outRoute == OutputRoute::SPEAKER || outRoute == OutputRoute::SPEAKER_AND_HEADPHONE) {
        return "VoIP Speaker";
    }
    if (outRoute == OutputRoute::HEADPHONE_WM8998) {
        return "VoIP Headphone";
    }
    return "VoIP Handset";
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
    bool hasSpeaker = false;
    bool hasHeadphone = false;
    bool hasEarpiece = false;
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::BT_SCO_OUT) {
            return OutputRoute::BT_SCO;
        }
        if (kind == AudioDeviceKind::SPEAKER) {
            hasSpeaker = true;
        } else if (kind == AudioDeviceKind::WIRED_HEADPHONE ||
                   kind == AudioDeviceKind::WIRED_HEADSET) {
            hasHeadphone = true;
        } else if (kind == AudioDeviceKind::EARPIECE) {
            hasEarpiece = true;
        }
    }
    if (hasSpeaker && hasHeadphone) {
        // Combo ringtone / alarm route (e.g. incoming call with wired headset connected):
        // bypass ES9018K2M so WM8998 drives both external Speaker and Headphone simultaneously.
        return OutputRoute::SPEAKER_AND_HEADPHONE;
    }
    if (hasHeadphone) {
        return hifiEnabled ? OutputRoute::HEADPHONE_HIFI : OutputRoute::HEADPHONE_WM8998;
    }
    if (hasEarpiece) {
        return OutputRoute::EARPIECE;
    }
    return OutputRoute::SPEAKER;
}

InputRoute resolveInputRouteFromKinds(const std::vector<AudioDeviceKind>& devices) {
    for (AudioDeviceKind kind : devices) {
        if (kind == AudioDeviceKind::BT_SCO_MIC) {
            return InputRoute::BT_SCO_MIC;
        }
    }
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

VoiceCallRoute resolveVoiceCallRouteFromKinds(const std::vector<AudioDeviceKind>& rxSinks,
                                              const std::vector<AudioDeviceKind>& txSources) {
    auto contains = [](const std::vector<AudioDeviceKind>& list, AudioDeviceKind k) {
        return std::find(list.begin(), list.end(), k) != list.end();
    };

    if (contains(rxSinks, AudioDeviceKind::BT_SCO_OUT)) {
        return VoiceCallRoute::BT_SCO;
    }
    if (contains(rxSinks, AudioDeviceKind::WIRED_HEADSET)) {
        const bool txForcesBuiltinMic =
                (contains(txSources, AudioDeviceKind::BUILTIN_MIC) ||
                 contains(txSources, AudioDeviceKind::BACK_MIC)) &&
                !contains(txSources, AudioDeviceKind::HEADSET_MIC);
        return txForcesBuiltinMic ? VoiceCallRoute::WIRED_HEADPHONE
                                  : VoiceCallRoute::WIRED_HEADSET;
    }
    if (contains(rxSinks, AudioDeviceKind::WIRED_HEADPHONE)) {
        return VoiceCallRoute::WIRED_HEADPHONE;
    }
    if (contains(rxSinks, AudioDeviceKind::SPEAKER)) {
        return VoiceCallRoute::SPEAKER;
    }
    if (contains(rxSinks, AudioDeviceKind::EARPIECE)) {
        return VoiceCallRoute::EARPIECE;
    }

    if (contains(txSources, AudioDeviceKind::BT_SCO_MIC)) {
        return VoiceCallRoute::BT_SCO;
    }
    if (contains(txSources, AudioDeviceKind::HEADSET_MIC)) {
        return VoiceCallRoute::WIRED_HEADSET;
    }
    return VoiceCallRoute::NONE;
}

VoiceCallRoute voiceCallRouteFromOutputRoute(OutputRoute outputRoute) {
    switch (outputRoute) {
        case OutputRoute::BT_SCO:
            return VoiceCallRoute::BT_SCO;
        case OutputRoute::SPEAKER:
            return VoiceCallRoute::SPEAKER;
        case OutputRoute::HEADPHONE_WM8998:
        case OutputRoute::SPEAKER_AND_HEADPHONE:
        case OutputRoute::HEADPHONE_HIFI:
            return VoiceCallRoute::WIRED_HEADPHONE;
        case OutputRoute::EARPIECE:
        case OutputRoute::NONE:
            return VoiceCallRoute::EARPIECE;
    }
    return VoiceCallRoute::EARPIECE;
}

bool isFixedMaxCpVolumeRoute(VoiceCallRoute route) {
    return route == VoiceCallRoute::WIRED_HEADPHONE ||
           route == VoiceCallRoute::WIRED_HEADSET ||
           route == VoiceCallRoute::BT_SCO;
}

bool isPdmInputRoute(InputRoute route) {
    return route == InputRoute::MAIN_MIC || route == InputRoute::BACK_MIC;
}

bool isWm8998HeadphoneOutputRoute(OutputRoute route) {
    return route == OutputRoute::HEADPHONE_WM8998 || route == OutputRoute::SPEAKER_AND_HEADPHONE;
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
                               std::unique_ptr<PropertyStore> propStore,
                               std::unique_ptr<PcmSessionBackend> pcmBackend,
                               std::shared_ptr<SitrilAudioBridge> sitrilBridge)
    : mMixer(std::move(mixerBackend)),
      mProps(std::move(propStore)),
      mPcm(std::move(pcmBackend)),
      mSitril(std::move(sitrilBridge)) {}

M86AudioRouter::~M86AudioRouter() {
    endVoiceCall();
    std::lock_guard<std::mutex> guard(mLock);
    if (mMixer != nullptr && mMixer->isOpen()) {
        disableOutputRouteLocked();
        disableInputRouteLocked();
        closeBtScoPcmLocked();
        closeVoicePcmLocked();
        mMixer->close();
    } else {
        closeBtScoPcmLocked();
        closeVoicePcmLocked();
    }
}

bool M86AudioRouter::init() {
    bool mixerOk = false;
    {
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
        publishCachedHifiStateLocked();

        if (!ensureMixerLocked()) {
            LOG(ERROR) << "Failed to open ALSA mixer card " << kAlsaCard;
            mixerOk = false;
        } else {
            LOG(INFO) << "M86AudioRouter initialized: hifi_enabled=" << enabled
                      << " hifi_gain=" << toString(gainMode)
                      << " hifi_filter=" << toString(filterMode)
                      << " eff_imp=" << mLastGainDecision.effectiveImpedanceOhms;
            mixerOk = true;
        }
    }

    // Best-effort Shannon 333 RIL-CLIENT audio bridge warmup (never gates audio boot).
    if (mSitril != nullptr) {
        std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
        (void)mSitril->init();
    }
    return mixerOk;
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

    // BT-SCO (ISRC1 <-> AIF2) and Voice Speaker (ISRC2 <-> AIF3) clean idle defaults.
    setCtlEnumLocked("ISRC1 FSH", "SYNCCLK rate 1");
    setCtlEnumLocked("ISRC1 FSL", "SYNCCLK rate 3");
    setCtlEnumLocked("ISRC2 FSH", "SYNCCLK rate 2");
    setCtlEnumLocked("ISRC2 FSL", "SYNCCLK rate 1");
    setCtlEnumLocked("ISRC1DEC1 Input", "None");
    setCtlEnumLocked("ISRC1DEC2 Input", "None");
    setCtlEnumLocked("ISRC1INT1 Input", "None");
    setCtlEnumLocked("ISRC1INT2 Input", "None");
    setCtlEnumLocked("ISRC2INT1 Input", "None");
    setCtlEnumLocked("ISRC2INT2 Input", "None");
    setCtlEnumLocked("AIF2TX1 Input 1", "None");
    setCtlEnumLocked("AIF2TX2 Input 1", "None");
    setCtlIntLocked("AIF2TX1 Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("AIF2TX2 Input 1 Volume", kWm8998Mixer0dB);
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

void M86AudioRouter::enableBtScoDownlinkMixerLocked() {
    setCtlEnumLocked("ISRC1 FSH", "SYNCCLK rate 1");
    setCtlEnumLocked("ISRC1 FSL", "SYNCCLK rate 3");
    setCtlEnumLocked("ISRC1DEC1 Input", "AIF1RX1");
    setCtlEnumLocked("ISRC1DEC2 Input", "AIF1RX2");
    setCtlEnumLocked("AIF2TX1 Input 1", "ISRC1DEC1");
    setCtlEnumLocked("AIF2TX2 Input 1", "ISRC1DEC2");
    setCtlIntLocked("AIF2TX1 Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("AIF2TX2 Input 1 Volume", kWm8998Mixer0dB);
}

void M86AudioRouter::clearBtScoDownlinkMixerLocked() {
    setCtlEnumLocked("AIF2TX1 Input 1", "None");
    setCtlEnumLocked("AIF2TX2 Input 1", "None");
    setCtlEnumLocked("ISRC1DEC1 Input", "None");
    setCtlEnumLocked("ISRC1DEC2 Input", "None");
}

void M86AudioRouter::enableBtScoUplinkMixerLocked() {
    setCtlEnumLocked("ISRC1 FSH", "SYNCCLK rate 1");
    setCtlEnumLocked("ISRC1 FSL", "SYNCCLK rate 3");
    setCtlEnumLocked("ISRC1INT1 Input", "AIF2RX1");
    setCtlEnumLocked("ISRC1INT2 Input", "AIF2RX2");
    setCtlEnumLocked("AIF1TX1 Input 1", "ISRC1INT1");
    setCtlEnumLocked("AIF1TX2 Input 1", "ISRC1INT2");
    setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("AIF1TX2 Input 1 Volume", kWm8998Mixer0dB);
}

void M86AudioRouter::clearBtScoUplinkMixerLocked() {
    setCtlEnumLocked("AIF1TX1 Input 1", "None");
    setCtlEnumLocked("AIF1TX2 Input 1", "None");
    setCtlEnumLocked("ISRC1INT1 Input", "None");
    setCtlEnumLocked("ISRC1INT2 Input", "None");
}

bool M86AudioRouter::openVoicePcmLocked() {
    if (mPcm == nullptr) {
        return true;
    }
    if (mVoicePcmOut != PcmSessionBackend::kInvalidHandle &&
        mVoicePcmIn != PcmSessionBackend::kInvalidHandle) {
        return true;
    }
    closeVoicePcmLocked();

    const PcmSessionConfig cfg{
            .channels = kVoicePcmChannels,
            .rate = kVoicePcmRateHz,
            .periodSize = kVoicePcmPeriodSize,
            .periodCount = kVoicePcmPeriodCount,
    };
    const PcmSessionBackend::Handle outHandle =
            mPcm->openAndPrepare(kAlsaCard, kVoicePcmDevice, /*isCapture=*/false, cfg);
    if (outHandle == PcmSessionBackend::kInvalidHandle) {
        LOG(ERROR) << "Failed to open/prepare Voice PCM OUT hw:0," << kVoicePcmDevice;
        return false;
    }
    const PcmSessionBackend::Handle inHandle =
            mPcm->openAndPrepare(kAlsaCard, kVoicePcmDevice, /*isCapture=*/true, cfg);
    if (inHandle == PcmSessionBackend::kInvalidHandle) {
        LOG(ERROR) << "Failed to open/prepare Voice PCM IN hw:0," << kVoicePcmDevice;
        mPcm->stopAndClose(outHandle);
        return false;
    }
    mVoicePcmOut = outHandle;
    mVoicePcmIn = inHandle;
    LOG(INFO) << "Opened Voice Call PCM hw:0," << kVoicePcmDevice << " (OUT+IN, " << cfg.rate
              << " Hz, " << cfg.channels << " ch)";
    return true;
}

void M86AudioRouter::closeVoicePcmLocked() {
    if (mPcm != nullptr) {
        if (mVoicePcmOut != PcmSessionBackend::kInvalidHandle) {
            mPcm->stopAndClose(mVoicePcmOut);
        }
        if (mVoicePcmIn != PcmSessionBackend::kInvalidHandle) {
            mPcm->stopAndClose(mVoicePcmIn);
        }
    }
    if (mVoicePcmOut != PcmSessionBackend::kInvalidHandle ||
        mVoicePcmIn != PcmSessionBackend::kInvalidHandle) {
        LOG(INFO) << "Closed Voice Call PCM hw:0," << kVoicePcmDevice;
    }
    mVoicePcmOut = PcmSessionBackend::kInvalidHandle;
    mVoicePcmIn = PcmSessionBackend::kInvalidHandle;
}

void M86AudioRouter::closeBtScoPcmLocked() {
    if (mPcm != nullptr) {
        if (mBtScoPcmOut != PcmSessionBackend::kInvalidHandle) {
            mPcm->stopAndClose(mBtScoPcmOut);
        }
        if (mBtScoPcmIn != PcmSessionBackend::kInvalidHandle) {
            mPcm->stopAndClose(mBtScoPcmIn);
        }
    }
    if (mBtScoPcmOut != PcmSessionBackend::kInvalidHandle ||
        mBtScoPcmIn != PcmSessionBackend::kInvalidHandle) {
        LOG(INFO) << "Closed BT-SCO PCM hw:0," << kBtScoPcmDevice;
    }
    mBtScoPcmOut = PcmSessionBackend::kInvalidHandle;
    mBtScoPcmIn = PcmSessionBackend::kInvalidHandle;
    mBtScoActiveRateHz = 0;
}

bool M86AudioRouter::syncBtScoPcmLocked() {
    const bool needed =
            (mVoiceCallActive.load(std::memory_order_acquire) &&
             mActiveVoiceRoute == VoiceCallRoute::BT_SCO) ||
            (mActivePrimaryPcmRoute == OutputRoute::BT_SCO) ||
            (mActiveInput == InputRoute::BT_SCO_MIC);
    if (!needed) {
        closeBtScoPcmLocked();
        return true;
    }

    const unsigned int desiredRate = mBtScoWideband ? kBtScoWbRateHz : kBtScoNbRateHz;
    if (mPcm == nullptr) {
        mBtScoActiveRateHz = desiredRate;
        return true;
    }

    const bool isOpen = (mBtScoPcmOut != PcmSessionBackend::kInvalidHandle &&
                         mBtScoPcmIn != PcmSessionBackend::kInvalidHandle);
    if (isOpen && mBtScoActiveRateHz == desiredRate) {
        return true;
    }
    if (isOpen) {
        LOG(INFO) << "Reconfiguring BT-SCO PCM hw:0," << kBtScoPcmDevice << " rate: "
                  << mBtScoActiveRateHz << " -> " << desiredRate << " Hz";
        closeBtScoPcmLocked();
    }

    const PcmSessionConfig cfg{
            .channels = kBtScoPcmChannels,
            .rate = desiredRate,
            .periodSize = kBtScoPcmPeriodSize,
            .periodCount = kBtScoPcmPeriodCount,
    };
    const PcmSessionBackend::Handle outHandle =
            mPcm->openAndPrepare(kAlsaCard, kBtScoPcmDevice, /*isCapture=*/false, cfg);
    if (outHandle == PcmSessionBackend::kInvalidHandle) {
        LOG(ERROR) << "Failed to open/prepare BT-SCO PCM OUT hw:0," << kBtScoPcmDevice
                   << " at " << desiredRate << " Hz";
        return false;
    }
    const PcmSessionBackend::Handle inHandle =
            mPcm->openAndPrepare(kAlsaCard, kBtScoPcmDevice, /*isCapture=*/true, cfg);
    if (inHandle == PcmSessionBackend::kInvalidHandle) {
        LOG(ERROR) << "Failed to open/prepare BT-SCO PCM IN hw:0," << kBtScoPcmDevice
                   << " at " << desiredRate << " Hz";
        mPcm->stopAndClose(outHandle);
        return false;
    }

    mBtScoPcmOut = outHandle;
    mBtScoPcmIn = inHandle;
    mBtScoActiveRateHz = desiredRate;
    LOG(INFO) << "Opened BT-SCO PCM hw:0," << kBtScoPcmDevice << " (OUT+IN, " << desiredRate
              << " Hz, " << cfg.channels << " ch)";
    return true;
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

void M86AudioRouter::publishCachedHifiStateLocked() {
    mCachedImpedanceOhms.store(mLastGainDecision.effectiveImpedanceOhms, std::memory_order_release);
    mCachedEffectiveHighGain.store(mLastGainDecision.highGain, std::memory_order_release);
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
    publishCachedHifiStateLocked();
}

bool M86AudioRouter::applyHifiGainAndVolumeLocked() {
    const HifiGainMode mode = mHifiGainMode.load(std::memory_order_acquire);
    mLastGainDecision = computeHifiGainDecision(mode, mLastRawImpedanceOhms);
    publishCachedHifiStateLocked();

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

bool M86AudioRouter::applyTfa9890ProfileLocked(bool speechMode) {
    int dspReady = 0;
    if (!getCtlIntLocked("TFA9890 DSP Ready", &dspReady) || dspReady == 0) {
        return false;
    }
    return setCtlEnumLocked("TFA9890 Profile", speechMode ? "Speech" : "Music");
}

void M86AudioRouter::enableSpeakerPathLocked() {
    const bool speechMode =
            (mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION);
    if (applyTfa9890ProfileLocked(speechMode)) {
        // TFA9890 CoolFlux DSP owns speaker EQ/excursion/protection; bypass WM8998 EQ3/DRC1
        // to avoid double-EQ while keeping the safe -6 dB mono sum on AIF3TX1.
        clearSpeakerDspLocked();
        setCtlEnumLocked("AIF3TX1 Input 1", "AIF1RX1");
        setCtlEnumLocked("AIF3TX1 Input 2", "AIF1RX2");
        setCtlIntLocked("AIF3TX1 Input 1 Volume", kWm8998MixerMinus6dB);
        setCtlIntLocked("AIF3TX1 Input 2 Volume", kWm8998MixerMinus6dB);
    } else if (!enableSpeakerDspLocked()) {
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
}

void M86AudioRouter::disableSpeakerPathLocked() {
    setCtlIntLocked("Speaker Switch", 0);
    clearSpeakerDspLocked();
}

void M86AudioRouter::enableWm8998HeadphonePathLocked() {
    setCtlEnumLocked("Headphone Path", "WM8998");
    setCtlIntLocked("HiFi DAC Power Switch", 0);
    setCtlEnumLocked("HPOUTL Input 1", "AIF1RX1");
    setCtlEnumLocked("HPOUTR Input 1", "AIF1RX2");
    setCtlIntLocked("HPOUTL Input 1 Volume", kWm8998Mixer0dB);
    setCtlIntLocked("HPOUTR Input 1 Volume", kWm8998Mixer0dB);
    applyWm8998HeadphoneVolumeLocked();
    setCtlInt2Locked("HPOUT Digital Switch", 1, 1);
    setCtlIntLocked("Headphone Switch", 1);
}

void M86AudioRouter::disableWm8998HeadphonePathLocked() {
    setCtlIntLocked("Headphone Switch", 0);
    setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
    setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);
    setCtlEnumLocked("HPOUTL Input 1", "None");
    setCtlEnumLocked("HPOUTR Input 1", "None");
}

void M86AudioRouter::disablePrimaryPcmRouteLocked() {
    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        // Never tear down active cellular voice call WM8998 switches from a media stream standby.
        mActivePrimaryPcmRoute = OutputRoute::NONE;
        return;
    }
    switch (mActivePrimaryPcmRoute) {
        case OutputRoute::SPEAKER:
            disableSpeakerPathLocked();
            break;
        case OutputRoute::EARPIECE:
            setCtlIntLocked("Earpiece Switch", 0);
            setCtlIntLocked("EPOUT Digital Switch", 0);
            setCtlEnumLocked("EPOUT Input 1", "None");
            setCtlEnumLocked("EPOUT Input 2", "None");
            break;
        case OutputRoute::HEADPHONE_WM8998:
            disableWm8998HeadphonePathLocked();
            break;
        case OutputRoute::SPEAKER_AND_HEADPHONE:
            disableSpeakerPathLocked();
            disableWm8998HeadphonePathLocked();
            break;
        case OutputRoute::BT_SCO:
            clearBtScoDownlinkMixerLocked();
            mActivePrimaryPcmRoute = OutputRoute::NONE;
            syncBtScoPcmLocked();
            if (mVoipSpeakerAecRefActive ||
                (mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION &&
                 mActiveInput != InputRoute::NONE)) {
                syncVoipEs705RouteLocked();
            }
            return;
        case OutputRoute::HEADPHONE_HIFI:
        case OutputRoute::NONE:
            break;
    }
    mActivePrimaryPcmRoute = OutputRoute::NONE;
    if (mVoipSpeakerAecRefActive ||
        (mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION &&
         mActiveInput != InputRoute::NONE)) {
        syncVoipEs705RouteLocked();
    }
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

    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        // Cellular voice call owns wm8998-aif1, ES705 voice routing, and headphone path.
        LOG(DEBUG) << "Ignoring media output route " << toString(route)
                   << " while cellular voice call is active";
        return true;
    }

    if (route == OutputRoute::HEADPHONE_HIFI) {
        // HEADPHONE_HIFI shares the 3.5mm jack analog switch with WM8998 headphone routes,
        // so tear down HEADPHONE_WM8998 / SPEAKER_AND_HEADPHONE if active, while leaving
        // SPEAKER / EARPIECE / BT_SCO untouched.
        if (isWm8998HeadphoneOutputRoute(mActivePrimaryPcmRoute)) {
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

    // Primary PCM (hw:0,0) routes: SPEAKER, EARPIECE, HEADPHONE_WM8998,
    // SPEAKER_AND_HEADPHONE, BT_SCO. WM8998 headphone routes conflict with HEADPHONE_HIFI.
    if (isWm8998HeadphoneOutputRoute(route) && mHifiRouteActive) {
        disableHifiRouteLocked();
    }

    if (mActivePrimaryPcmRoute == route) {
        if (isWm8998HeadphoneOutputRoute(route)) {
            applyWm8998HeadphoneVolumeLocked();
        } else if (route == OutputRoute::BT_SCO) {
            syncBtScoPcmLocked();
        }
        return true;
    }
    if (mActivePrimaryPcmRoute != OutputRoute::NONE) {
        disablePrimaryPcmRouteLocked();
    }

    LOG(INFO) << "Enabling output route: " << toString(route);
    // Self-heal ES705 pass-through for all non-HiFi hw:0,0 output routes unless built-in
    // PDM capture ("Board Mic") or an active VoIP IN_COMMUNICATION capture session owns ES705.
    const bool voipActive =
            mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION &&
            mActiveInput != InputRoute::NONE;
    if (!isPdmInputRoute(mActiveInput) && !voipActive) {
        setCtlEnumLocked("ES705 Route", "DHWPT");
    }
    switch (route) {
        case OutputRoute::SPEAKER:
            enableSpeakerPathLocked();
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
            refreshHeadphoneImpedanceLocked();
            enableWm8998HeadphonePathLocked();
            break;
        case OutputRoute::SPEAKER_AND_HEADPHONE:
            refreshHeadphoneImpedanceLocked();
            enableSpeakerPathLocked();
            enableWm8998HeadphonePathLocked();
            break;
        case OutputRoute::BT_SCO:
            // Standalone BT-SCO playback/VoIP downlink: hw:0,0 (48 kHz) -> ES705 DHWPT ->
            // WM8998 AIF1 -> ISRC1DEC -> AIF2TX (8 kHz NB or 16 kHz WB via hw:0,3).
            enableBtScoDownlinkMixerLocked();
            mActivePrimaryPcmRoute = OutputRoute::BT_SCO;
            if (!syncBtScoPcmLocked()) {
                LOG(ERROR) << "Failed to start BT-SCO PCM for OutputRoute::BT_SCO; rolling back";
                clearBtScoDownlinkMixerLocked();
                mActivePrimaryPcmRoute = OutputRoute::NONE;
                return false;
            }
            if (voipActive) {
                syncVoipEs705RouteLocked();
            }
            return true;
        case OutputRoute::HEADPHONE_HIFI:
        case OutputRoute::NONE:
            break;
    }

    mActivePrimaryPcmRoute = route;
    if (voipActive) {
        syncVoipEs705RouteLocked();
    }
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
    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        // Never disturb active cellular voice call mic/ES705/AIF2 state from capture standby.
        mActiveInput = InputRoute::NONE;
        mVoipSpeakerAecRefActive = false;
        return;
    }
    clearVoipSpeakerAecRefLocked();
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
        case InputRoute::BT_SCO_MIC:
            clearBtScoUplinkMixerLocked();
            setCtlEnumLocked("ES705 Route", "DHWPT");
            mActiveInput = InputRoute::NONE;
            syncBtScoPcmLocked();
            return;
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
    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        LOG(DEBUG) << "Ignoring capture input route " << toString(route)
                   << " while cellular voice call is active";
        return true;
    }
    if (mActiveInput == route) {
        if (route == InputRoute::BT_SCO_MIC) {
            syncBtScoPcmLocked();
        }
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
    const bool inComm =
            (mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION);
    switch (route) {
        case InputRoute::MAIN_MIC:
        case InputRoute::BACK_MIC: {
            // Built-in PDM microphones are captured by ES705 DSP (PDM2/PDM3) and streamed
            // directly to Exynos I2S1 (ES705 Port A). Keep WM8998 AIF1TX disconnected so
            // floating IN1AL is never injected (syncVoipEs705RouteLocked() adds AIF1RX1->AIF1TX1
            // speaker AEC reference when in VoIP Speaker), while Main Mic Switch powers MICBIAS2.
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            const bool biasOk = setCtlIntLocked("Main Mic Switch", 1);
            mActiveInput = route;
            const bool es705Ok = inComm ? syncVoipEs705RouteLocked()
                                        : setCtlEnumLocked("ES705 Route", "Board Mic");
            if (!biasOk || !es705Ok) {
                LOG(ERROR) << "Failed to enable built-in PDM mic route " << toString(route)
                           << " (biasOk=" << biasOk << ", es705Ok=" << es705Ok << "); rolling back";
                clearVoipSpeakerAecRefLocked();
                setCtlEnumLocked("ES705 Route", "DHWPT");
                setCtlIntLocked("Main Mic Switch", 0);
                mActiveInput = InputRoute::NONE;
                return false;
            }
            return true;
        }
        case InputRoute::HEADSET_MIC: {
            // Analog 3.5mm CTIA headset mic enters WM8998 IN2B and passes through ES705 DHWPT
            // (or ES705 VoIP Headset NS/AEC when IN_COMMUNICATION is active).
            if (!inComm) {
                setCtlEnumLocked("ES705 Route", "DHWPT");
            }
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
            if (ok) {
                mActiveInput = route;
                if (inComm) {
                    ok = syncVoipEs705RouteLocked();
                }
            }
            if (!ok) {
                LOG(ERROR) << "Failed to enable headset mic route; rolling back";
                setCtlEnumLocked("ES705 Route", "DHWPT");
                setCtlIntLocked("Headset Mic Switch", 0);
                setCtlEnumLocked("AIF1TX1 Input 1", "None");
                setCtlEnumLocked("AIF1TX2 Input 1", "None");
                mActiveInput = InputRoute::NONE;
                return false;
            }
            return true;
        }
        case InputRoute::BT_SCO_MIC: {
            // Standalone BT-SCO VoIP mic uplink: BCM43455 BT PCM (8/16 kHz via hw:0,3) ->
            // WM8998 AIF2RX -> ISRC1INT -> AIF1TX (48 kHz) -> ES705 (DHWPT or VoIP BT) -> hw:0,0.
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlIntLocked("Headset Mic Switch", 0);
            if (!inComm) {
                setCtlEnumLocked("ES705 Route", "DHWPT");
            }
            enableBtScoUplinkMixerLocked();
            mActiveInput = InputRoute::BT_SCO_MIC;
            if (!syncBtScoPcmLocked() || (inComm && !syncVoipEs705RouteLocked())) {
                LOG(ERROR) << "Failed to start BT-SCO PCM for InputRoute::BT_SCO_MIC; rolling back";
                clearBtScoUplinkMixerLocked();
                setCtlEnumLocked("ES705 Route", "DHWPT");
                mActiveInput = InputRoute::NONE;
                syncBtScoPcmLocked();
                return false;
            }
            return true;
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
        publishCachedHifiStateLocked();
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
    } else if (isWm8998HeadphoneOutputRoute(mActivePrimaryPcmRoute)) {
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
    if (isWm8998HeadphoneOutputRoute(mActivePrimaryPcmRoute)) {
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

bool M86AudioRouter::applyVoiceHeadphoneVolumeLocked() {
    if (mActiveVoiceRoute != VoiceCallRoute::WIRED_HEADPHONE &&
        mActiveVoiceRoute != VoiceCallRoute::WIRED_HEADSET) {
        return true;
    }
    const int vol = computeWm8998DigitalVolume(mVoiceVolume);
    return setCtlInt2Locked("HPOUT Digital Volume", vol, vol);
}

void M86AudioRouter::applyVoiceVolumeToModemLocked() {
    if (mSitril == nullptr) {
        return;
    }
    VoiceCallRoute route = VoiceCallRoute::NONE;
    float vol = 1.0f;
    {
        std::lock_guard<std::mutex> guard(mLock);
        if (!mVoiceCallActive.load(std::memory_order_acquire)) {
            return;
        }
        route = mActiveVoiceRoute;
        vol = mVoiceVolume;
    }
    const bool fixedMax = isFixedMaxCpVolumeRoute(route);
    (void)mSitril->setVoiceVolume(vol, fixedMax);
}

void M86AudioRouter::clearVoiceCallMixersLocked() {
    const VoiceCallRoute prev = mActiveVoiceRoute;
    if (prev == VoiceCallRoute::NONE) {
        return;
    }

    // Mute WM8998 endpoints & disconnect voice mixers ONLY; never write "ES705 Route" = "DHWPT"
    // here so mid-call route switches transition directly between voice routes without dropping
    // ES705 Port A clocks or triggering a transient DHWPT glitch.
    switch (prev) {
        case VoiceCallRoute::EARPIECE:
            setCtlIntLocked("Earpiece Switch", 0);
            setCtlIntLocked("EPOUT Digital Switch", 0);
            setCtlEnumLocked("EPOUT Input 1", "None");
            setCtlEnumLocked("EPOUT Input 2", "None");
            setCtlIntLocked("EPOUT Input 1 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("EPOUT Input 2 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case VoiceCallRoute::SPEAKER:
            setCtlIntLocked("Speaker Switch", 0);
            setCtlIntLocked("Main Mic Switch", 0);
            clearSpeakerDspLocked();
            setCtlEnumLocked("ISRC2INT1 Input", "None");
            setCtlEnumLocked("ISRC2INT2 Input", "None");
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case VoiceCallRoute::WIRED_HEADPHONE:
            setCtlIntLocked("Headphone Switch", 0);
            setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
            setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);
            setCtlEnumLocked("HPOUTL Input 1", "None");
            setCtlEnumLocked("HPOUTR Input 1", "None");
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case VoiceCallRoute::WIRED_HEADSET:
            setCtlIntLocked("Headphone Switch", 0);
            setCtlInt2Locked("HPOUT Digital Switch", 0, 0);
            setCtlInt2Locked("HPOUT Digital Volume", kWm8998Digital0dB, kWm8998Digital0dB);
            setCtlEnumLocked("HPOUTL Input 1", "None");
            setCtlEnumLocked("HPOUTR Input 1", "None");
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            break;
        case VoiceCallRoute::BT_SCO:
            clearBtScoDownlinkMixerLocked();
            clearBtScoUplinkMixerLocked();
            break;
        case VoiceCallRoute::NONE:
            break;
    }

    mActiveVoiceRoute = VoiceCallRoute::NONE;
}

bool M86AudioRouter::applyVoiceCallRouteLocked(VoiceCallRoute route) {
    if (route == VoiceCallRoute::NONE) {
        route = VoiceCallRoute::EARPIECE;
    }
    if (!ensureMixerLocked()) {
        LOG(ERROR) << __func__ << ": mixer unavailable";
        return false;
    }

    if (mActiveVoiceRoute == route) {
        setCtlEnumLocked("ES705 Route",
                         es705VoiceRouteName(route, mVoiceWideband, mBtScoNrecEnabled));
        if (route == VoiceCallRoute::WIRED_HEADPHONE || route == VoiceCallRoute::WIRED_HEADSET) {
            applyVoiceHeadphoneVolumeLocked();
        } else if (route == VoiceCallRoute::BT_SCO) {
            syncBtScoPcmLocked();
        }
        return true;
    }

    if (mActiveVoiceRoute != VoiceCallRoute::NONE) {
        clearVoiceCallMixersLocked();
        if (route != VoiceCallRoute::BT_SCO) {
            syncBtScoPcmLocked();
        }
    }

    const char* es705Route = es705VoiceRouteName(route, mVoiceWideband, mBtScoNrecEnabled);
    LOG(INFO) << "Enabling cellular voice route: " << toString(route)
              << " (es705='" << es705Route << "', wb=" << mVoiceWideband
              << ", btNrec=" << mBtScoNrecEnabled << ", btWb=" << mBtScoWideband << ")";

    switch (route) {
        case VoiceCallRoute::EARPIECE:
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            setCtlEnumLocked("EPOUT Input 1", "AIF1RX1");
            setCtlEnumLocked("EPOUT Input 2", "AIF1RX2");
            setCtlIntLocked("EPOUT Input 1 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("EPOUT Input 2 Volume", kWm8998MixerMinus6dB);
            setCtlIntLocked("EPOUT Digital Volume", kWm8998Digital0dB);
            setCtlIntLocked("EPOUT Digital Switch", 1);
            setCtlIntLocked("Earpiece Switch", 1);
            setCtlIntLocked("Main Mic Switch", 1);
            setCtlEnumLocked("ES705 Route", es705Route);
            mActiveVoiceRoute = VoiceCallRoute::EARPIECE;
            break;

        case VoiceCallRoute::SPEAKER:
            // Cellular speakerphone (16 kHz AIF1 -> ISRC2INT -> 48 kHz AIF3 -> TFA9890).
            // TFA9890 CoolFlux is playback-only, so feed 16 kHz AIF1RX1 back on AIF1TX1
            // as the bit-exact acoustic echo cancellation (AEC) reference for ES705 FT.
            clearSpeakerDspLocked();
            applyTfa9890ProfileLocked(/*speechMode=*/true);
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("ISRC2 FSH", "SYNCCLK rate 2");
            setCtlEnumLocked("ISRC2 FSL", "SYNCCLK rate 1");
            setCtlEnumLocked("ISRC2INT1 Input", "AIF1RX1");
            setCtlEnumLocked("ISRC2INT2 Input", "AIF1RX2");
            setCtlEnumLocked("AIF3TX1 Input 1", "ISRC2INT1");
            setCtlIntLocked("AIF3TX1 Input 1 Volume", kWm8998Mixer0dB);
            setCtlEnumLocked("AIF3TX2 Input 1", "ISRC2INT2");
            setCtlIntLocked("AIF3TX2 Input 1 Volume", kWm8998Mixer0dB);
            setCtlEnumLocked("Amp Input", "Left");
            setCtlIntLocked("Speaker Switch", 1);
            setCtlEnumLocked("AIF1TX1 Input 1", "AIF1RX1");
            setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            setCtlIntLocked("Main Mic Switch", 1);
            setCtlEnumLocked("ES705 Route", es705Route);
            mActiveVoiceRoute = VoiceCallRoute::SPEAKER;
            break;

        case VoiceCallRoute::WIRED_HEADPHONE:
            // 3-pole wired headphone: mono ES705 voice on AIF1RX1 routed to both L/R ears
            // over WM8998 HPOUT, with built-in PDM microphone uplink.
            setCtlEnumLocked("Headphone Path", "WM8998");
            setCtlIntLocked("HiFi DAC Power Switch", 0);
            setCtlIntLocked("Headset Mic Switch", 0);
            setCtlEnumLocked("AIF1TX1 Input 1", "None");
            setCtlEnumLocked("AIF1TX2 Input 1", "None");
            setCtlEnumLocked("HPOUTL Input 1", "AIF1RX1");
            setCtlEnumLocked("HPOUTR Input 1", "AIF1RX1");
            setCtlIntLocked("HPOUTL Input 1 Volume", kWm8998Mixer0dB);
            setCtlIntLocked("HPOUTR Input 1 Volume", kWm8998Mixer0dB);
            mActiveVoiceRoute = VoiceCallRoute::WIRED_HEADPHONE;
            applyVoiceHeadphoneVolumeLocked();
            setCtlInt2Locked("HPOUT Digital Switch", 1, 1);
            setCtlIntLocked("Headphone Switch", 1);
            setCtlIntLocked("Main Mic Switch", 1);
            setCtlEnumLocked("ES705 Route", es705Route);
            break;

        case VoiceCallRoute::WIRED_HEADSET:
            // 4-pole CTIA wired headset: mono voice on AIF1RX1 to both ears + IN2B mic uplink.
            setCtlEnumLocked("Headphone Path", "WM8998");
            setCtlIntLocked("HiFi DAC Power Switch", 0);
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlEnumLocked("HPOUTL Input 1", "AIF1RX1");
            setCtlEnumLocked("HPOUTR Input 1", "AIF1RX1");
            setCtlIntLocked("HPOUTL Input 1 Volume", kWm8998Mixer0dB);
            setCtlIntLocked("HPOUTR Input 1 Volume", kWm8998Mixer0dB);
            mActiveVoiceRoute = VoiceCallRoute::WIRED_HEADSET;
            applyVoiceHeadphoneVolumeLocked();
            setCtlInt2Locked("HPOUT Digital Switch", 1, 1);
            setCtlIntLocked("Headphone Switch", 1);
            setCtlEnumLocked("IN2 Mux", "B");
            setCtlIntLocked("IN2 Volume", kHeadsetMicPgaVolume);
            setCtlIntLocked("IN2 Digital Volume", kWm8998Digital0dB);
            setCtlIntLocked("IN2 HPF Switch", 1);
            setCtlEnumLocked("AIF1TX1 Input 1", "IN2L");
            setCtlEnumLocked("AIF1TX2 Input 1", "IN2L");
            setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
            setCtlIntLocked("AIF1TX2 Input 1 Volume", kWm8998Mixer0dB);
            setCtlIntLocked("Headset Mic Switch", 1);
            setCtlEnumLocked("ES705 Route", es705Route);
            break;

        case VoiceCallRoute::BT_SCO:
            // Cellular voice over BT-SCO: ES705 Port D (16 kHz) <-> WM8998 AIF1 <-> ISRC1 <->
            // WM8998 AIF2 (8 kHz CVSD or 16 kHz mSBC via hw:0,3) <-> BCM43455 BT PCM.
            setCtlIntLocked("Main Mic Switch", 0);
            setCtlIntLocked("Headset Mic Switch", 0);
            enableBtScoDownlinkMixerLocked();
            enableBtScoUplinkMixerLocked();
            mActiveVoiceRoute = VoiceCallRoute::BT_SCO;
            if (!syncBtScoPcmLocked()) {
                LOG(ERROR) << "Failed to open BT-SCO PCM hw:0," << kBtScoPcmDevice
                           << " for cellular voice BT-SCO; rolling back route";
                clearVoiceCallMixersLocked();
                syncBtScoPcmLocked();
                return false;
            }
            setCtlEnumLocked("ES705 Route", es705Route);
            break;

        case VoiceCallRoute::NONE:
            break;
    }

    return true;
}

void M86AudioRouter::clearVoipSpeakerAecRefLocked() {
    if (!mVoipSpeakerAecRefActive) {
        return;
    }
    if (mActiveInput != InputRoute::HEADSET_MIC && mActiveInput != InputRoute::BT_SCO_MIC) {
        setCtlEnumLocked("AIF1TX1 Input 1", "None");
        setCtlEnumLocked("AIF1TX2 Input 1", "None");
    }
    mVoipSpeakerAecRefActive = false;
}

bool M86AudioRouter::syncVoipEs705RouteLocked() {
    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        return true;
    }
    const bool voipActive =
            mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION &&
            mActiveInput != InputRoute::NONE;
    if (!voipActive) {
        clearVoipSpeakerAecRefLocked();
        return setCtlEnumLocked("ES705 Route",
                                isPdmInputRoute(mActiveInput) ? "Board Mic" : "DHWPT");
    }

    const char* targetRoute =
            es705VoipRouteName(mActivePrimaryPcmRoute, mActiveInput, mBtScoNrecEnabled);
    const bool wantSpeakerAec = (std::string_view(targetRoute) == "VoIP Speaker");
    bool ok = true;
    if (wantSpeakerAec) {
        if (!mVoipSpeakerAecRefActive) {
            ok &= setCtlEnumLocked("AIF1TX1 Input 1", "AIF1RX1");
            ok &= setCtlIntLocked("AIF1TX1 Input 1 Volume", kWm8998Mixer0dB);
            ok &= setCtlEnumLocked("AIF1TX2 Input 1", "None");
            mVoipSpeakerAecRefActive = ok;
        }
    } else {
        clearVoipSpeakerAecRefLocked();
    }
    ok &= setCtlEnumLocked("ES705 Route", targetRoute);
    if (!ok && wantSpeakerAec) {
        clearVoipSpeakerAecRefLocked();
    }
    return ok;
}

void M86AudioRouter::setAudioMode(M86AudioMode mode) {
    const M86AudioMode prev = mAudioMode.exchange(mode, std::memory_order_acq_rel);
    if (prev == mode) {
        return;
    }
    std::lock_guard<std::mutex> guard(mLock);
    if (!mVoiceCallActive.load(std::memory_order_acquire) && mMixer != nullptr) {
        if (mActivePrimaryPcmRoute == OutputRoute::SPEAKER ||
            mActivePrimaryPcmRoute == OutputRoute::SPEAKER_AND_HEADPHONE) {
            applyTfa9890ProfileLocked(mode == M86AudioMode::IN_COMMUNICATION);
        }
        if (mVoipSpeakerAecRefActive || mActiveInput != InputRoute::NONE) {
            syncVoipEs705RouteLocked();
        }
    }
}

bool M86AudioRouter::startVoiceCall(VoiceCallRoute initialRoute) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    mAudioMode.store(M86AudioMode::IN_CALL, std::memory_order_release);

    if (mVoiceCallActive.load(std::memory_order_acquire)) {
        if (initialRoute != VoiceCallRoute::NONE) {
            bool changed = false;
            {
                std::lock_guard<std::mutex> guard(mLock);
                mRequestedVoiceRoute = initialRoute;
                if (mActiveVoiceRoute != initialRoute) {
                    if (!applyVoiceCallRouteLocked(initialRoute)) {
                        return false;
                    }
                    changed = true;
                }
            }
            if (changed) {
                applyVoiceVolumeToModemLocked();
            }
        }
        return true;
    }

    // Seed initial WB-AMR state from RIL system property (set by RilBridge on unsol 6004).
    const bool propWb = mProps ? mProps->getBool(kPropVoiceCallWb, false) : false;

    // Step 1: Enable Shannon 333 CP voice I2S clock BEFORE opening hw:0,2 (Flyme 8 sequence).
    bool cpClockStarted = false;
    if (mSitril != nullptr) {
        cpClockStarted = mSitril->setAudioClock(true);
        if (cpClockStarted && mClockSettleDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(mClockSettleDelayMs));
        }
    }

    // Step 2: Tear down any lingering media routes, open hw:0,2 Voice PCM, and program route.
    VoiceCallRoute targetRoute = VoiceCallRoute::EARPIECE;
    bool micMuted = false;
    bool hwStarted = false;
    {
        std::lock_guard<std::mutex> guard(mLock);
        if (!ensureMixerLocked()) {
            LOG(ERROR) << __func__ << ": mixer unavailable";
        } else {
            // Defensively clear any remaining media/Hi-Fi routes (keeps Headphone Path on WM8998).
            disableOutputRouteLocked();
            disableInputRouteLocked();

            if (mProps != nullptr) {
                mVoiceWideband = propWb;
            }
            if (initialRoute != VoiceCallRoute::NONE) {
                mRequestedVoiceRoute = initialRoute;
            }
            targetRoute = (mRequestedVoiceRoute != VoiceCallRoute::NONE) ? mRequestedVoiceRoute
                                                                         : VoiceCallRoute::EARPIECE;

            if (!openVoicePcmLocked()) {
                LOG(ERROR) << __func__ << ": failed to open Voice Call PCM hw:0,"
                           << kVoicePcmDevice;
            } else {
                mVoiceCallActive.store(true, std::memory_order_release);
                if (!applyVoiceCallRouteLocked(targetRoute)) {
                    clearVoiceCallMixersLocked();
                    closeVoicePcmLocked();
                    setCtlEnumLocked("ES705 Route", "DHWPT");
                    mVoiceCallActive.store(false, std::memory_order_release);
                    syncBtScoPcmLocked();
                } else {
                    micMuted = mMicMuted;
                    hwStarted = true;
                }
            }
        }
    }

    if (!hwStarted) {
        if (cpClockStarted && mSitril != nullptr) {
            (void)mSitril->setAudioClock(false);
        }
        return false;
    }

    // Step 3: Apply CP voice volume & mute state outside mLock.
    applyVoiceVolumeToModemLocked();
    if (micMuted && mSitril != nullptr) {
        (void)mSitril->setMute(true);
    }
    LOG(INFO) << "Cellular voice call STARTED (route=" << toString(targetRoute)
              << ", wb=" << isVoiceWideband() << ", cpClock=" << cpClockStarted << ")";
    return true;
}

void M86AudioRouter::endVoiceCall() {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    bool wasActive = false;
    bool wasMuted = false;
    {
        std::lock_guard<std::mutex> guard(mLock);
        wasActive = mVoiceCallActive.load(std::memory_order_acquire);
        if (!wasActive) {
            closeVoicePcmLocked();
            return;
        }
        wasMuted = mMicMuted;
        // 1. Mute WM8998 endpoints & disconnect voice mixers first (while clocks are live).
        clearVoiceCallMixersLocked();
        // 2. Close hw:0,2 Voice PCM (kernel es705_voice_dai_shutdown restores DHWPT cleanly).
        closeVoicePcmLocked();
        // 3. Explicitly restore ES705 DHWPT (idempotent on kernel, explicit for mixer contract).
        setCtlEnumLocked("ES705 Route", "DHWPT");
        // 4. Mark call inactive and close BT-SCO hw:0,3 if held for the call.
        mVoiceCallActive.store(false, std::memory_order_release);
        syncBtScoPcmLocked();
    }

    // 5. Release CP mute and voice I2S clock outside mLock.
    if (mSitril != nullptr) {
        if (wasMuted) {
            (void)mSitril->setMute(false);
        }
        (void)mSitril->setAudioClock(false);
    }
    LOG(INFO) << "Cellular voice call ENDED";
}

bool M86AudioRouter::setVoiceCallRoute(VoiceCallRoute route) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    bool switchedActiveCall = false;
    {
        std::lock_guard<std::mutex> guard(mLock);
        if (route == VoiceCallRoute::NONE) {
            if (!mVoiceCallActive.load(std::memory_order_acquire)) {
                mRequestedVoiceRoute = VoiceCallRoute::NONE;
            }
            return true;
        }
        mRequestedVoiceRoute = route;
        if (!mVoiceCallActive.load(std::memory_order_acquire)) {
            return true;
        }
        if (mActiveVoiceRoute == route) {
            return true;
        }
        if (!applyVoiceCallRouteLocked(route)) {
            return false;
        }
        switchedActiveCall = true;
    }

    if (switchedActiveCall) {
        applyVoiceVolumeToModemLocked();
    }
    return true;
}

bool M86AudioRouter::setVoiceVolume(float linearVol) {
    const float clamped =
            std::isfinite(linearVol) ? std::clamp(linearVol, 0.0f, 1.0f) : 1.0f;
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    bool active = false;
    {
        std::lock_guard<std::mutex> guard(mLock);
        mVoiceVolume = clamped;
        active = mVoiceCallActive.load(std::memory_order_acquire);
        if (active) {
            applyVoiceHeadphoneVolumeLocked();
        }
    }
    if (active) {
        applyVoiceVolumeToModemLocked();
    }
    return true;
}

bool M86AudioRouter::setVoiceWideband(bool wideband) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    std::lock_guard<std::mutex> guard(mLock);
    if (mVoiceWideband == wideband) {
        return true;
    }
    mVoiceWideband = wideband;
    LOG(INFO) << "Cellular voice codec bandwidth updated: " << (wideband ? "WB (AMR-WB)" : "NB (AMR-NB)");
    if (mVoiceCallActive.load(std::memory_order_acquire) &&
        mActiveVoiceRoute != VoiceCallRoute::NONE) {
        return setCtlEnumLocked(
                "ES705 Route",
                es705VoiceRouteName(mActiveVoiceRoute, mVoiceWideband, mBtScoNrecEnabled));
    }
    return true;
}

bool M86AudioRouter::setMicMute(bool muted) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    bool active = false;
    {
        std::lock_guard<std::mutex> guard(mLock);
        mMicMuted = muted;
        active = mVoiceCallActive.load(std::memory_order_acquire);
    }
    LOG(INFO) << "Mic mute set to " << (muted ? "1" : "0") << " (inCall=" << active << ")";
    if (active && mSitril != nullptr) {
        return mSitril->setMute(muted);
    }
    return true;
}

bool M86AudioRouter::setBtScoConfig(bool enabled, bool nrecEnabled, bool wideband) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    std::lock_guard<std::mutex> guard(mLock);
    const bool nrecChanged = (mBtScoNrecEnabled != nrecEnabled);
    const bool wbChanged = (mBtScoWideband != wideband);
    mBtScoEnabled = enabled;
    mBtScoNrecEnabled = nrecEnabled;
    mBtScoWideband = wideband;

    LOG(INFO) << "BT-SCO config updated: enabled=" << enabled << " nrec=" << nrecEnabled
              << " wb=" << wideband << " (rate=" << (wideband ? kBtScoWbRateHz : kBtScoNbRateHz)
              << " Hz)";

    bool ok = true;
    if (nrecChanged) {
        if (mVoiceCallActive.load(std::memory_order_acquire) &&
            mActiveVoiceRoute == VoiceCallRoute::BT_SCO) {
            ok &= setCtlEnumLocked(
                    "ES705 Route",
                    es705VoiceRouteName(VoiceCallRoute::BT_SCO, mVoiceWideband, mBtScoNrecEnabled));
        } else if (!mVoiceCallActive.load(std::memory_order_acquire) &&
                   mAudioMode.load(std::memory_order_acquire) == M86AudioMode::IN_COMMUNICATION &&
                   (mActiveInput == InputRoute::BT_SCO_MIC ||
                    (mActiveInput != InputRoute::NONE &&
                     mActivePrimaryPcmRoute == OutputRoute::BT_SCO))) {
            ok &= syncVoipEs705RouteLocked();
        }
    }
    if (wbChanged || mBtScoPcmOut != PcmSessionBackend::kInvalidHandle) {
        ok &= syncBtScoPcmLocked();
    }
    return ok;
}

void M86AudioRouter::setClockSettleDelayMs(int delayMs) {
    std::lock_guard<std::mutex> voiceGuard(mVoiceLock);
    mClockSettleDelayMs = std::max(0, delayMs);
}

VoiceCallRoute M86AudioRouter::activeVoiceCallRoute() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mActiveVoiceRoute;
}

bool M86AudioRouter::isVoiceWideband() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mVoiceWideband;
}

bool M86AudioRouter::isBtScoWideband() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mBtScoWideband;
}

bool M86AudioRouter::isBtScoNrecEnabled() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mBtScoNrecEnabled;
}

bool M86AudioRouter::isMicMuted() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mMicMuted;
}

bool M86AudioRouter::isVoicePcmOpen() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mVoicePcmOut != PcmSessionBackend::kInvalidHandle &&
           mVoicePcmIn != PcmSessionBackend::kInvalidHandle;
}

bool M86AudioRouter::isBtScoPcmOpen() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mBtScoPcmOut != PcmSessionBackend::kInvalidHandle &&
           mBtScoPcmIn != PcmSessionBackend::kInvalidHandle;
}

unsigned int M86AudioRouter::btScoActiveRateHz() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mBtScoActiveRateHz;
}

}  // namespace aidl::android::hardware::audio::core::m86
