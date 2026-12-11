/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace aidl::android::hardware::audio::core::m86 {

enum class OutputRoute {
    NONE,
    SPEAKER,
    EARPIECE,
    HEADPHONE_WM8998,
    HEADPHONE_HIFI,
};

// Output stream roles ordered strictly by wired-headphone arbitration priority:
// DIRECT_PCM > HIFI_192K > HIFI_96K > PRIMARY.
enum class OutputStreamRole : uint8_t {
    PRIMARY = 0,
    HIFI_96K = 1,
    HIFI_192K = 2,
    DIRECT_PCM = 3,
};
constexpr size_t kOutputStreamRoleCount = 4;

enum class InputRoute {
    NONE,
    MAIN_MIC,
    BACK_MIC,
    HEADSET_MIC,
};

// User-requested Hi-Fi gain mode (maps 1:1 to meizu.m86.hifi.gain Int values).
enum class HifiGainMode : int32_t {
    AUTO = 0,
    LOW = 1,
    HIGH = 2,
    LINEOUT = 3,
};

// ES9018K2M digital filter mode (maps 1:1 to kernel es9018k2m_filter_texts indices).
enum class HifiFilterMode : int32_t {
    FAST = 0,
    SLOW = 1,
    MIN_PHASE = 2,
    CUSTOM = 3,
};

// Hardware-agnostic device kind used by pure routing resolution helpers (host-testable).
enum class AudioDeviceKind {
    SPEAKER,
    EARPIECE,
    WIRED_HEADPHONE,
    WIRED_HEADSET,
    BUILTIN_MIC,
    BACK_MIC,
    HEADSET_MIC,
    OTHER,
};

struct HifiGainDecision {
    bool highGain = false;
    int ceilingVolume = 243;        // 0..255 (255 = 0 dB, 0.5 dB/step)
    int effectiveImpedanceOhms = -1; // -1 when unknown/unplugged
    bool clampedLowGain = false;    // true when HIGH request was safety-clamped to Low Gain
};

const char* toString(OutputRoute route);
const char* toString(OutputStreamRole role);
const char* toString(InputRoute route);
const char* toString(HifiGainMode mode);
const char* toString(HifiFilterMode mode);
const char* filterAlsaEnumName(HifiFilterMode mode);

bool parseHifiGainMode(std::string_view value, HifiGainMode* out);
bool parseHifiFilterMode(std::string_view value, HifiFilterMode* out);

// Pure routing and Hi-Fi safety helpers (unit-testable on host without ALSA hardware).
OutputRoute resolveOutputRouteFromKinds(const std::vector<AudioDeviceKind>& devices,
                                        bool hifiEnabled);
InputRoute resolveInputRouteFromKinds(const std::vector<AudioDeviceKind>& devices);
bool isPdmInputRoute(InputRoute route);
int pcmDeviceForOutputRoute(OutputRoute route);

// Raw WM8998 HPDET impedance includes ~35 ohm series resistance (analog switch + jack).
// Returns -1 when rawOhms <= 0 (unplugged / unknown).
int computeEffectiveImpedanceOhms(int rawImpedanceOhms);

// Computes fail-safe ES9018K2M + OPA1612 gain and ceiling volume (NO EN50332 hearing limit).
// Invariants:
// - Unknown impedance (raw <= 0): NEVER engages High Gain; AUTO/LOW/HIGH fail safe to
//   Low Gain @ -6 dB (243); LINEOUT holds Low Gain @ 0 dB (255).
// - Effective impedance < 20 ohm: mandatory Low-Gain clamp even if mode == HIGH.
HifiGainDecision computeHifiGainDecision(HifiGainMode mode, int rawImpedanceOhms);

// Maps AudioFlinger linear volume [0.0, 1.0] to ES9018K2M hardware volume [0..255]
// (0.5 dB/step, 255 = 0 dB, 0 = mute). In lineOut mode, holds 255 unless muted (<= 0.0).
int computeHifiHardwareVolume(int ceilingVol, float linearVol, bool lineOut);

// Maps AudioFlinger linear volume [0.0, 1.0] to WM8998 HPOUT Digital Volume [0..128]
// (0.5 dB/step, 128 = 0 dB, 0 = -64 dB/mute) for Direct PCM when Hi-Fi is disabled.
int computeWm8998DigitalVolume(float linearVol);

// Abstract mixer backend (production: TinyAlsaMixerBackend; host tests: mock).
class MixerBackend {
  public:
    virtual ~MixerBackend() = default;
    virtual bool isOpen() const = 0;
    virtual bool open(int card) = 0;
    virtual void close() = 0;
    virtual bool setInt(const char* name, int value) = 0;
    virtual bool setInt2(const char* name, int val0, int val1) = 0;
    virtual bool setEnum(const char* name, const char* value) = 0;
    virtual bool setBytes(const char* name, const uint8_t* data, size_t size) = 0;
    virtual bool getInt(const char* name, int* outValue) = 0;
};

// Abstract persistent property backend (production: Android properties; host tests: in-memory).
class PropertyStore {
  public:
    virtual ~PropertyStore() = default;
    virtual std::string get(const char* key, const std::string& defaultValue) const = 0;
    virtual bool getBool(const char* key, bool defaultValue) const = 0;
    virtual bool set(const char* key, const std::string& value) = 0;
};

// Factory functions implemented in M86AudioPlatform.cpp (Android) or test harness (host).
std::unique_ptr<MixerBackend> createDefaultMixerBackend();
std::unique_ptr<PropertyStore> createDefaultPropertyStore();

class M86AudioRouter {
  public:
    static constexpr int kAlsaCard = 0;
    static constexpr int kPrimaryPcmDevice = 0;
    static constexpr int kHifiPcmDevice = 1;

    static constexpr int kHifiVolume0dB = 255;
    static constexpr int kHifiVolumeMinus6dB = 243;
    static constexpr int kWm8998Digital0dB = 128;
    static constexpr int kWm8998Mixer0dB = 32;
    static constexpr int kWm8998MixerMinus6dB = 26;
    static constexpr int kHeadsetMicPgaVolume = 31;  // +31 dB (Flyme 5.1.5.0 parity)
    static constexpr int kJackSeriesOhms = 35;

    // WM8998 Speaker DSP constants (strictly <= 0 dB net gain, peak ceiling <= -1.4 dBFS):
    // LHPF1: 140 Hz 1st-order Butterworth high-pass @ 48 kHz -> coeff = -4022 (0xF04A BE).
    static constexpr std::array<uint8_t, 2> kSpeakerLhpf140HzCoeff = {0xF0, 0x4A};
    // DRC1: QR=1, ANTICLIP=1, ATK=363us, DCY=46.5ms, MINGAIN=-36dB, MAXGAIN=0,
    //       HI_COMP=16:1, LO_COMP=1:1, KNEE_IP=-1.5dBFS, KNEE_OP=-1.5dBFS (big-endian).
    static constexpr std::array<uint8_t, 10> kSpeakerDrc1Limiter = {
            0x00, 0x18, 0x04, 0xB0, 0x00, 0x20, 0x00, 0x42, 0x00, 0x00};

    static constexpr const char* kPropHifiEnabled = "persist.vendor.audio.hifi.enabled";
    static constexpr const char* kPropHifiGain = "persist.vendor.audio.hifi.gain";
    static constexpr const char* kPropHifiFilter = "persist.vendor.audio.hifi.filter";

    static constexpr const char* kVendorParamHifiEnabled = "meizu.m86.hifi.enabled";
    static constexpr const char* kVendorParamHifiGain = "meizu.m86.hifi.gain";
    static constexpr const char* kVendorParamHifiActive = "meizu.m86.hifi.active";
    static constexpr const char* kVendorParamHifiImpedance = "meizu.m86.hifi.impedance";
    static constexpr const char* kVendorParamHifiEffectiveGain = "meizu.m86.hifi.effective_gain";
    static constexpr const char* kVendorParamHifiFilter = "meizu.m86.hifi.filter";

    M86AudioRouter();
    M86AudioRouter(std::unique_ptr<MixerBackend> mixerBackend,
                   std::unique_ptr<PropertyStore> propStore);
    ~M86AudioRouter();

    M86AudioRouter(const M86AudioRouter&) = delete;
    M86AudioRouter& operator=(const M86AudioRouter&) = delete;

    // Applies boot defaults and initializes persisted Hi-Fi settings (auto-resetting lineout).
    bool init();

    // Output/input route lifecycle.
    // hw:0,0 (SPEAKER / EARPIECE / HEADPHONE_WM8998) and hw:0,1 (HEADPHONE_HIFI) are tracked
    // orthogonally so Speaker/Earpiece ringtones can coexist with active ES9018K2M playback.
    bool enableOutputRoute(OutputRoute route);
    void disableOutputRoute();
    void disableOutputRoute(OutputRoute route);
    bool enableInputRoute(InputRoute route);
    void disableInputRoute();

    // Persisted Hi-Fi enable state.
    bool isHifiEnabled() const { return mHifiEnabled.load(std::memory_order_acquire); }
    bool setHifiEnabled(bool enabled);

    // Requested Hi-Fi gain mode (auto / low / high / lineout).
    HifiGainMode getHifiGainMode() const { return mHifiGainMode.load(std::memory_order_acquire); }
    bool setHifiGainMode(HifiGainMode mode);

    // Effective applied Hi-Fi gain (false = Low Gain, true = High Gain), re-evaluating live
    // headphone impedance from kernel HPDET when available.
    bool isHifiEffectiveHighGain();

    // Effective headphone impedance in ohms (raw - 35, clamped >= 1), or -1 if unplugged/unknown.
    int getHeadphoneImpedanceOhms();

    // Called on wired headphone/headset connect or disconnect.
    // Auto-resets Line Out -> Auto on both disconnect and replug for ear/IEM protection.
    void onHeadphoneConnectionChanged(bool connected);

    // Persisted ES9018K2M digital filter mode (default: CUSTOM / "Meizu Custom FIR").
    HifiFilterMode getHifiFilterMode() const {
        return mHifiFilterMode.load(std::memory_order_acquire);
    }
    bool setHifiFilterMode(HifiFilterMode mode);

    // Read-only live status: true iff any output stream (primary, hifi_96k, hifi_192k, or
    // direct_pcm) is actively running on hw:0,1 (ES9018K2M Hi-Fi DAC).
    bool isHifiActive() const { return mHifiActiveMask.load(std::memory_order_acquire) != 0; }
    size_t hifiActiveStreamCount() const;
    void setStreamHifiActive(OutputStreamRole role, bool active);
    void setPrimaryHifiActive(bool active) {
        setStreamHifiActive(OutputStreamRole::PRIMARY, active);
    }
    void setDirectHifiActive(bool active) {
        setStreamHifiActive(OutputStreamRole::DIRECT_PCM, active);
    }

    // Tracks whether the currently active output route belongs to direct_pcm (hardware volume).
    void setDirectOutputActive(bool active);
    bool setDirectHwVolume(float volL, float volR);

    OutputRoute activeOutputRoute() const;
    bool isOutputRouteActive(OutputRoute route) const;
    InputRoute activeInputRoute() const;

  private:
    bool ensureMixerLocked();
    void applyBootSequenceLocked();
    void disablePrimaryPcmRouteLocked();
    void disableHifiRouteLocked();
    void disableOutputRouteLocked();
    void disableInputRouteLocked();
    bool enableSpeakerDspLocked();
    void clearSpeakerDspLocked();
    void refreshHeadphoneImpedanceLocked();
    bool applyHifiGainAndVolumeLocked();
    bool applyHifiFilterLocked(HifiFilterMode mode);
    bool applyWm8998HeadphoneVolumeLocked();

    bool setCtlIntLocked(const char* name, int value);
    bool setCtlInt2Locked(const char* name, int val0, int val1);
    bool setCtlEnumLocked(const char* name, const char* value);
    bool setCtlBytesLocked(const char* name, const uint8_t* data, size_t size);
    bool getCtlIntLocked(const char* name, int* outValue);

    mutable std::mutex mLock;
    std::unique_ptr<MixerBackend> mMixer;
    std::unique_ptr<PropertyStore> mProps;
    bool mBootSeqApplied = false;
    OutputRoute mActivePrimaryPcmRoute = OutputRoute::NONE;
    bool mHifiRouteActive = false;
    InputRoute mActiveInput = InputRoute::NONE;

    int mLastRawImpedanceOhms = 0;
    HifiGainDecision mLastGainDecision{};
    bool mDirectOutputActive = false;
    float mDirectHwVolL = 1.0f;
    float mDirectHwVolR = 1.0f;

    std::atomic<bool> mHifiEnabled{false};
    std::atomic<HifiGainMode> mHifiGainMode{HifiGainMode::AUTO};
    std::atomic<HifiFilterMode> mHifiFilterMode{HifiFilterMode::CUSTOM};
    std::atomic<uint32_t> mHifiActiveMask{0};
};

}  // namespace aidl::android::hardware::audio::core::m86
