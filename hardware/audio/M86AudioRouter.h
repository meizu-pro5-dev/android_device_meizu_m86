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

#include <android-base/thread_annotations.h>

#include "SitrilAudioBridge.h"

namespace aidl::android::hardware::audio::core::m86 {

enum class OutputRoute {
    NONE,
    SPEAKER,
    EARPIECE,
    HEADPHONE_WM8998,
    SPEAKER_AND_HEADPHONE,
    HEADPHONE_HIFI,
    BT_SCO,
};

// Output stream roles ordered strictly by wired-headphone arbitration priority:
// DIRECT_PCM > HIFI_192K > HIFI_96K > HIFI_44K > PRIMARY.
enum class OutputStreamRole : uint8_t {
    PRIMARY = 0,
    HIFI_44K = 1,
    HIFI_96K = 2,
    HIFI_192K = 3,
    DIRECT_PCM = 4,
};
constexpr size_t kOutputStreamRoleCount = 5;

enum class InputRoute {
    NONE,
    MAIN_MIC,
    BACK_MIC,
    HEADSET_MIC,
    BT_SCO_MIC,
};

// Cellular voice call acoustic route (Shannon 333 CP <-> ES705 Port B/D <-> WM8998 AIF1/AIF2/AIF3).
enum class VoiceCallRoute {
    NONE,
    EARPIECE,
    SPEAKER,
    WIRED_HEADPHONE,
    WIRED_HEADSET,
    BT_SCO,
};

// Hardware-agnostic audio mode mirroring AIDL AudioMode (keeps router core host-testable).
enum class M86AudioMode {
    NORMAL,
    RINGTONE,
    IN_CALL,
    IN_COMMUNICATION,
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
    BT_SCO_OUT,
    TELEPHONY_TX,
    BUILTIN_MIC,
    BACK_MIC,
    HEADSET_MIC,
    BT_SCO_MIC,
    TELEPHONY_RX,
    OTHER,
};

struct HifiGainDecision {
    bool highGain = false;
    int ceilingVolume = 243;        // 0..255 (255 = 0 dB, 0.5 dB/step)
    int effectiveImpedanceOhms = -1; // -1 when unknown/unplugged
    bool clampedLowGain = false;    // true when HIGH request was safety-clamped to Low Gain
};

struct PcmSessionConfig {
    unsigned int channels = 2;
    unsigned int rate = 16000;
    unsigned int periodSize = 1024;
    unsigned int periodCount = 2;
};

const char* toString(OutputRoute route);
const char* toString(OutputStreamRole role);
const char* toString(InputRoute route);
const char* toString(VoiceCallRoute route);
const char* toString(M86AudioMode mode);
const char* toString(HifiGainMode mode);
const char* toString(HifiFilterMode mode);
const char* filterAlsaEnumName(HifiFilterMode mode);
const char* es705VoiceRouteName(VoiceCallRoute route, bool wideband, bool btNrecEnabled);
const char* es705VoipRouteName(OutputRoute outRoute, InputRoute inRoute, bool btNrecEnabled);

bool parseHifiGainMode(std::string_view value, HifiGainMode* out);
bool parseHifiFilterMode(std::string_view value, HifiFilterMode* out);

// Pure routing and Hi-Fi safety helpers (unit-testable on host without ALSA hardware).
OutputRoute resolveOutputRouteFromKinds(const std::vector<AudioDeviceKind>& devices,
                                        bool hifiEnabled);
InputRoute resolveInputRouteFromKinds(const std::vector<AudioDeviceKind>& devices);
VoiceCallRoute resolveVoiceCallRouteFromKinds(const std::vector<AudioDeviceKind>& rxSinks,
                                              const std::vector<AudioDeviceKind>& txSources);
VoiceCallRoute voiceCallRouteFromOutputRoute(OutputRoute outputRoute);
bool isFixedMaxCpVolumeRoute(VoiceCallRoute route);
bool isPdmInputRoute(InputRoute route);
bool isWm8998HeadphoneOutputRoute(OutputRoute route);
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

// Abstract control-only TinyALSA PCM session backend for codec-to-codec DAI links:
//   - hw:0,2 ("Voice Call": Shannon 333 CP <-> ES705 Port B/D <-> WM8998 AIF1, 16 kHz)
//   - hw:0,3 ("WM8998 BT-SCO": WM8998 AIF2 <-> BCM43455 BT PCM, 8 kHz NB / 16 kHz WB)
// Production: TinyAlsaPcmSessionBackend in M86AudioPlatform.cpp; host tests: mock.
class PcmSessionBackend {
  public:
    using Handle = uintptr_t;
    static constexpr Handle kInvalidHandle = 0;

    virtual ~PcmSessionBackend() = default;
    virtual Handle openAndPrepare(int card, int device, bool isCapture,
                                  const PcmSessionConfig& config) = 0;
    virtual void stopAndClose(Handle handle) = 0;
};

// Factory functions implemented in M86AudioPlatform.cpp (Android) or test harness (host).
std::unique_ptr<MixerBackend> createDefaultMixerBackend();
std::unique_ptr<PropertyStore> createDefaultPropertyStore();
std::unique_ptr<PcmSessionBackend> createDefaultPcmSessionBackend();

class M86AudioRouter {
  public:
    static constexpr int kAlsaCard = 0;
    static constexpr int kPrimaryPcmDevice = 0;
    static constexpr int kHifiPcmDevice = 1;
    static constexpr int kVoicePcmDevice = 2;
    static constexpr int kBtScoPcmDevice = 3;
    static constexpr int kVoiceMixPcmDevice = 4;

    // Canonical kernel Part B DAI link parameters (hw:0,2 Voice Call, hw:0,3 WM8998 BT-SCO,
    // hw:0,4 ES705 Port A in-call AP tone mix).
    static constexpr unsigned int kVoicePcmRateHz = 16000;
    static constexpr unsigned int kVoicePcmChannels = 2;
    static constexpr unsigned int kVoicePcmPeriodSize = 1024;
    static constexpr unsigned int kVoicePcmPeriodCount = 2;

    static constexpr unsigned int kVoiceMixRateHz = 16000;
    static constexpr unsigned int kVoiceMixPeriodSize = 320;  // 20 ms @ 16 kHz

    static constexpr unsigned int kBtScoNbRateHz = 8000;
    static constexpr unsigned int kBtScoWbRateHz = 16000;
    static constexpr unsigned int kBtScoPcmChannels = 2;
    static constexpr unsigned int kBtScoPcmPeriodSize = 1024;
    static constexpr unsigned int kBtScoPcmPeriodCount = 2;

    static constexpr int kDefaultClockSettleMs = 5;  // Flyme 8 start_call() usleep(5000)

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
    static constexpr const char* kPropVoiceCallWb = "vendor.audio.voice_call_wb";

    static constexpr const char* kVendorParamHifiEnabled = "meizu.m86.hifi.enabled";
    static constexpr const char* kVendorParamHifiGain = "meizu.m86.hifi.gain";
    static constexpr const char* kVendorParamHifiActive = "meizu.m86.hifi.active";
    static constexpr const char* kVendorParamHifiImpedance = "meizu.m86.hifi.impedance";
    static constexpr const char* kVendorParamHifiEffectiveGain = "meizu.m86.hifi.effective_gain";
    static constexpr const char* kVendorParamHifiFilter = "meizu.m86.hifi.filter";

    M86AudioRouter();
    M86AudioRouter(std::unique_ptr<MixerBackend> mixerBackend,
                   std::unique_ptr<PropertyStore> propStore,
                   std::unique_ptr<PcmSessionBackend> pcmBackend = nullptr,
                   std::shared_ptr<SitrilAudioBridge> sitrilBridge = nullptr);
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

    // Persisted Hi-Fi enable state (raw user preference) and live routing allowance
    // (disabled temporarily during voice calls, VoIP IN_COMMUNICATION, and RINGTONE).
    bool isHifiEnabled() const { return mHifiEnabled.load(std::memory_order_acquire); }
    bool isHifiRoutingAllowed() const {
        return isHifiEnabled() && audioMode() == M86AudioMode::NORMAL;
    }
    bool setHifiEnabled(bool enabled);

    // Requested Hi-Fi gain mode (auto / low / high / lineout).
    HifiGainMode getHifiGainMode() const { return mHifiGainMode.load(std::memory_order_acquire); }
    bool setHifiGainMode(HifiGainMode mode);

    // Effective applied Hi-Fi gain (false = Low Gain, true = High Gain) and effective
    // headphone impedance in ohms (raw - 35, clamped >= 1; -1 if unplugged/unknown).
    // Lock-free atomic cache refreshed on boot, jack events, gain changes, and headphone routes.
    bool isHifiEffectiveHighGain() const {
        return mCachedEffectiveHighGain.load(std::memory_order_acquire);
    }

    int getHeadphoneImpedanceOhms() const {
        return mCachedImpedanceOhms.load(std::memory_order_acquire);
    }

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

    // Cellular Voice Call & BT-SCO control (lock order: mVoiceLock -> mLock / Sitril::mApiLock).
    void setAudioMode(M86AudioMode mode);
    M86AudioMode audioMode() const { return mAudioMode.load(std::memory_order_acquire); }

    // Starts cellular voice call hardware (SetAudioClock(1) -> settle -> hw:0,2 OUT+IN -> route).
    // Caller must ensure hw:0,0 is closed before calling (wm8998-aif1 is shared with hw:0,2).
    bool startVoiceCall(VoiceCallRoute initialRoute = VoiceCallRoute::NONE);
    void endVoiceCall();

    // Updates requested voice call route; applies immediately if IN_CALL is active.
    bool setVoiceCallRoute(VoiceCallRoute route);
    // Updates cellular voice volume [0.0, 1.0]; applies CP volume and/or WM8998 HPOUT volume.
    bool setVoiceVolume(float linearVol);
    // Updates AMR-NB (false) vs AMR-WB (true) ES705 voice profile (from RIL prop or callback).
    bool setVoiceWideband(bool wideband);
    // Updates uplink mic mute (forwarded to CP SetMute during IN_CALL).
    bool setMicMute(bool muted);
    // Updates BT-SCO settings from IBluetooth::setScoConfig (affects both cellular & VoIP BT-SCO).
    bool setBtScoConfig(bool enabled, bool nrecEnabled, bool wideband);

    // Test hook: overrides Flyme 8 SetAudioClock(1) 5 ms settle delay (default 5 ms).
    void setClockSettleDelayMs(int delayMs);

    bool isVoiceCallActive() const { return mVoiceCallActive.load(std::memory_order_acquire); }
    VoiceCallRoute activeVoiceCallRoute() const;
    bool isVoiceWideband() const;
    bool isBtScoWideband() const;
    bool isBtScoNrecEnabled() const;
    bool isMicMuted() const;
    bool isVoicePcmOpen() const;
    bool isBtScoPcmOpen() const;
    unsigned int btScoActiveRateHz() const;

    std::shared_ptr<SitrilAudioBridge> sitrilBridge() const { return mSitril; }

  private:
    bool ensureMixerLocked() REQUIRES(mLock);
    void applyBootSequenceLocked() REQUIRES(mLock);
    void disablePrimaryPcmRouteLocked() REQUIRES(mLock);
    void disableHifiRouteLocked() REQUIRES(mLock);
    void disableOutputRouteLocked() REQUIRES(mLock);
    void disableInputRouteLocked() REQUIRES(mLock);
    bool enableSpeakerDspLocked() REQUIRES(mLock);
    void clearSpeakerDspLocked() REQUIRES(mLock);
    bool applyTfa9890ProfileLocked(bool speechMode) REQUIRES(mLock);
    void enableSpeakerPathLocked() REQUIRES(mLock);
    void disableSpeakerPathLocked() REQUIRES(mLock);
    void enableWm8998HeadphonePathLocked() REQUIRES(mLock);
    void disableWm8998HeadphonePathLocked() REQUIRES(mLock);
    void enableBtScoDownlinkMixerLocked() REQUIRES(mLock);
    void clearBtScoDownlinkMixerLocked() REQUIRES(mLock);
    void enableBtScoUplinkMixerLocked() REQUIRES(mLock);
    void clearBtScoUplinkMixerLocked() REQUIRES(mLock);
    bool openVoicePcmLocked() REQUIRES(mLock);
    void closeVoicePcmLocked() REQUIRES(mLock);
    bool syncBtScoPcmLocked() REQUIRES(mLock);
    void closeBtScoPcmLocked() REQUIRES(mLock);
    bool applyVoiceCallRouteLocked(VoiceCallRoute route) REQUIRES(mLock);
    void clearVoiceCallMixersLocked() REQUIRES(mLock);
    void clearVoipSpeakerAecRefLocked() REQUIRES(mLock);
    bool syncVoipEs705RouteLocked() REQUIRES(mLock);
    bool applyVoiceHeadphoneVolumeLocked() REQUIRES(mLock);
    void applyVoiceVolumeToModemLocked() REQUIRES(mVoiceLock);
    void publishCachedHifiStateLocked() REQUIRES(mLock);
    void refreshHeadphoneImpedanceLocked() REQUIRES(mLock);
    bool applyHifiGainAndVolumeLocked() REQUIRES(mLock);
    bool applyHifiFilterLocked(HifiFilterMode mode) REQUIRES(mLock);
    bool applyWm8998HeadphoneVolumeLocked() REQUIRES(mLock);

    bool setCtlIntLocked(const char* name, int value) REQUIRES(mLock);
    bool setCtlInt2Locked(const char* name, int val0, int val1) REQUIRES(mLock);
    bool setCtlEnumLocked(const char* name, const char* value) REQUIRES(mLock);
    bool setCtlBytesLocked(const char* name, const uint8_t* data, size_t size) REQUIRES(mLock);
    bool getCtlIntLocked(const char* name, int* outValue) REQUIRES(mLock);

    // Lock hierarchy: mVoiceLock -> mLock (never inverted); Sitril::mApiLock only under mVoiceLock.
    mutable std::mutex mVoiceLock;
    mutable std::mutex mLock;
    std::unique_ptr<MixerBackend> mMixer GUARDED_BY(mLock);
    std::unique_ptr<PropertyStore> mProps;
    std::unique_ptr<PcmSessionBackend> mPcm GUARDED_BY(mLock);
    std::shared_ptr<SitrilAudioBridge> mSitril;

    bool mBootSeqApplied GUARDED_BY(mLock) = false;
    OutputRoute mActivePrimaryPcmRoute GUARDED_BY(mLock) = OutputRoute::NONE;
    bool mHifiRouteActive GUARDED_BY(mLock) = false;
    InputRoute mActiveInput GUARDED_BY(mLock) = InputRoute::NONE;
    bool mVoipSpeakerAecRefActive GUARDED_BY(mLock) = false;

    // Cellular voice & BT-SCO state.
    VoiceCallRoute mRequestedVoiceRoute GUARDED_BY(mLock) = VoiceCallRoute::NONE;
    VoiceCallRoute mActiveVoiceRoute GUARDED_BY(mLock) = VoiceCallRoute::NONE;
    bool mVoiceWideband GUARDED_BY(mLock) = false;
    float mVoiceVolume GUARDED_BY(mLock) = 1.0f;
    bool mMicMuted GUARDED_BY(mLock) = false;
    bool mBtScoEnabled GUARDED_BY(mLock) = false;
    bool mBtScoNrecEnabled GUARDED_BY(mLock) = true;
    bool mBtScoWideband GUARDED_BY(mLock) = false;
    int mClockSettleDelayMs GUARDED_BY(mVoiceLock) = kDefaultClockSettleMs;

    PcmSessionBackend::Handle mVoicePcmOut GUARDED_BY(mLock) = PcmSessionBackend::kInvalidHandle;
    PcmSessionBackend::Handle mVoicePcmIn GUARDED_BY(mLock) = PcmSessionBackend::kInvalidHandle;
    PcmSessionBackend::Handle mBtScoPcmOut GUARDED_BY(mLock) = PcmSessionBackend::kInvalidHandle;
    PcmSessionBackend::Handle mBtScoPcmIn GUARDED_BY(mLock) = PcmSessionBackend::kInvalidHandle;
    unsigned int mBtScoActiveRateHz GUARDED_BY(mLock) = 0;

    int mLastRawImpedanceOhms GUARDED_BY(mLock) = 0;
    HifiGainDecision mLastGainDecision GUARDED_BY(mLock){};
    bool mDirectOutputActive GUARDED_BY(mLock) = false;
    float mDirectHwVolL GUARDED_BY(mLock) = 1.0f;
    float mDirectHwVolR GUARDED_BY(mLock) = 1.0f;

    std::atomic<bool> mHifiEnabled{false};
    std::atomic<HifiGainMode> mHifiGainMode{HifiGainMode::AUTO};
    std::atomic<HifiFilterMode> mHifiFilterMode{HifiFilterMode::CUSTOM};
    std::atomic<uint32_t> mHifiActiveMask{0};
    std::atomic<int> mCachedImpedanceOhms{-1};
    std::atomic<bool> mCachedEffectiveHighGain{false};
    std::atomic<M86AudioMode> mAudioMode{M86AudioMode::NORMAL};
    std::atomic<bool> mVoiceCallActive{false};
};

}  // namespace aidl::android::hardware::audio::core::m86
