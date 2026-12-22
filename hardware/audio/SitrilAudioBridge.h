/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include <android-base/thread_annotations.h>

namespace aidl::android::hardware::audio::core::m86 {

// Exact C ABI audio path ranges validated by Flyme 8 libsitril-audio.so
// (RilAudioApi::SetAudioPath): [1..11] (NB) and [0x41..0x4a] (WB/VoLTE).
// Note: Flyme 8 audio.primary.m86.so routes all acoustic paths via ES705 Port B/D
// + WM8998 and only calls Open(), SetAudioClock(), SetAudioVolume(), and factory
// SetAudioLoopback(). SetAudioPath/SetMute/SetMultiMic/RegisterEventCallback are
// also bound here for full C ABI coverage and WB-AMR event delivery.
enum class SitrilAudioPath : int32_t {
    HANDSET = 1,
    HEADSET = 2,
    SPEAKER = 3,
    BLUETOOTH = 4,
    STEREO_BLUETOOTH = 5,
    SPEAKER_HANDSFREE = 6,
    HEADPHONE = 7,
    BLUETOOTH_NO_NR = 8,
    WB_HANDSET = 0x41,
    WB_HEADSET = 0x42,
    WB_SPEAKER = 0x43,
    WB_BLUETOOTH = 0x44,
    WB_HEADPHONE = 0x47,
    WB_BLUETOOTH_NO_NR = 0x48,
};

// Unsolicited event IDs emitted by libsitril-audio.so HandleUnsolicitedResponse():
//   RIL-CLIENT msgId 0x7d3 (2003, RILC_UNSOL_AUDIO_RINGBACK) -> 10001 (0x2711)
//   RIL-CLIENT msgId 0xbbb (3003, RILC_UNSOL_IMS_SRVCC_HO)   -> 10002 (0x2712)
// Note: WB-AMR state is delivered separately via standard RIL unsol 6004
// (SIT_UNSOL_WB_AMR_REPORT_IND) -> vendor.audio.voice_call_wb, NOT via 10001.
inline constexpr int kSitrilEventRingback = 10001;
inline constexpr int kSitrilEventSrvcc = 10002;

inline constexpr int kSitrilAudioOk = 0;
inline constexpr int kSitrilAudioErrHelperInit = 1;
inline constexpr int kSitrilAudioErrOpen = 2;
inline constexpr int kSitrilAudioErrSend = 3;
inline constexpr int kSitrilAudioErrNotInitialized = 4;
inline constexpr int kSitrilAudioErrOutOfRange = 5;

inline constexpr int kSitrilVoiceVolumeMin = 1;
inline constexpr int kSitrilVoiceVolumeMax = 15;  // 0 dB full-scale CP voice output

// Pure host-testable helpers matching Flyme 8 libsitril-audio.so / audio.primary.m86.so.
const char* toString(SitrilAudioPath path);
bool isValidSitrilAudioPath(int32_t rawPath);

// Maps Android linear voice volume [0.0, 1.0] to Flyme 8 CP volume level [1..15].
// Note: libsitril-audio.so CustomProductFeature::ModuleAudio_VolumeStartFrom1() is true,
// so libsitril-audio.so subtracts 1 (clamped >= 0) before sending to libsitril.so.
// For wired headset/headphone and BT-SCO, Flyme 8 fixes CP volume at 15 (0 dB) so codec
// HPOUT Digital Volume or BT HFP +VGS controls gain cleanly without double attenuation.
int computeSitrilVoiceVolumeLevel(float linearVol, bool fixedMaxForAccessory);

// Abstract backend over Flyme 8 libsitril-audio.so C ABI (production: dlopen/dlsym in
// M86AudioPlatform.cpp; host tests: mock).
class SitrilAudioBackend {
  public:
    using EventCallback = int (*)(void* handle, int eventId, const void* data,
                                  unsigned int dataLen);

    virtual ~SitrilAudioBackend() = default;

    virtual bool load() = 0;
    virtual void unload() = 0;
    virtual bool isLoaded() const = 0;

    virtual int open() = 0;
    virtual int close() = 0;
    virtual int registerEventCallback(void* handle, EventCallback cb) = 0;
    virtual int setAudioClock(int onOff) = 0;
    virtual int setAudioVolume(int level) = 0;
    virtual int setAudioPath(int audioPath) = 0;
    virtual int setMute(int mute) = 0;
    virtual int setMultiMic(int mode) = 0;
    virtual int setAudioLoopback(int onOff, int path) = 0;
};

// Factory implemented in M86AudioPlatform.cpp (Android) or test harness (host).
std::unique_ptr<SitrilAudioBackend> createDefaultSitrilAudioBackend();

// Thread-safe bridge to Flyme 8 libsitril-audio.so (abstract Unix socket "\0RIL-CLIENT"
// hosted by libsitril.so OemClientReceiver).
//
// Graceful offline fallback: if libsitril-audio.so is missing, fails to load, or the
// modem/RIL service is offline, every method safely no-ops and returns false without
// blocking audio playback or crashing audioserver.
//
// Lock discipline (deadlock-free with RILC_Reader callback thread):
//   - mApiLock serializes all backend operations (including Close/pthread_join).
//   - mCallbackLock is a leaf lock protecting ONLY mRingbackCallback; the callback
//     trampoline NEVER acquires mApiLock, and user callbacks are invoked outside locks.
class SitrilAudioBridge {
  public:
    using RingbackCallback = std::function<void(bool active)>;

    SitrilAudioBridge();
    explicit SitrilAudioBridge(std::unique_ptr<SitrilAudioBackend> backend);
    ~SitrilAudioBridge();

    SitrilAudioBridge(const SitrilAudioBridge&) = delete;
    SitrilAudioBridge& operator=(const SitrilAudioBridge&) = delete;

    // Best-effort startup initialization: loads libsitril-audio.so and opens RIL-CLIENT.
    // Returns true if connected; returns false gracefully when blob or modem is offline.
    bool init();

    // Enables or disables Shannon 333 CP voice I2S clock (SetAudioClock(1|0)).
    // Retries Open() once on send failure, matching Flyme 8 start_call()/end_call().
    bool setAudioClock(bool enable);

    // Sets Shannon 333 CP voice downlink volume from Android linear [0.0, 1.0].
    bool setVoiceVolume(float linearVol, bool fixedMaxForAccessory);

    // Sets raw Flyme 8 CP voice volume level [1..15] (15 = 0 dB).
    bool setAudioVolumeLevel(int level);

    // Optional CP audio path control (range-validated against libsitril-audio.so ABI).
    bool setAudioPath(SitrilAudioPath path);

    // Sets CP uplink mute (SetMute(1|0)).
    bool setMute(bool muted);

    // Sets CP multi-mic mode (SetMultiMic(1|0)).
    bool setMultiMic(bool enabled);

    // Registers a callback notified when libsitril-audio.so delivers a ringback event (10001).
    void setRingbackCallback(RingbackCallback cb);

    // Forces reconnection on the next command (e.g. after modem crash recovery).
    void resetConnectionState();

    bool isLoaded() const { return mLoaded.load(std::memory_order_acquire); }
    bool isConnected() const { return mConnected.load(std::memory_order_acquire); }
    bool isClockEnabled() const { return mClockEnabled.load(std::memory_order_acquire); }
    bool isRingbackActive() const { return mRingbackActive.load(std::memory_order_acquire); }

  private:
    static int onSitrilEvent(void* handle, int eventId, const void* data, unsigned int dataLen);
    void handleSitrilEvent(int eventId, const void* data, unsigned int dataLen);

    bool ensureLoadedLocked() REQUIRES(mApiLock);
    bool ensureConnectedLocked() REQUIRES(mApiLock);
    int callWithReconnectLocked(const char* opName, const std::function<int()>& fn)
            REQUIRES(mApiLock);

    std::mutex mApiLock;
    std::unique_ptr<SitrilAudioBackend> mBackend GUARDED_BY(mApiLock);
    bool mLoadFailedLogged GUARDED_BY(mApiLock) = false;
    bool mOfflineLogged GUARDED_BY(mApiLock) = false;

    mutable std::mutex mCallbackLock;
    RingbackCallback mRingbackCallback GUARDED_BY(mCallbackLock);

    std::atomic<bool> mLoaded{false};
    std::atomic<bool> mConnected{false};
    std::atomic<bool> mClockEnabled{false};
    std::atomic<bool> mRingbackActive{false};
};

}  // namespace aidl::android::hardware::audio::core::m86
