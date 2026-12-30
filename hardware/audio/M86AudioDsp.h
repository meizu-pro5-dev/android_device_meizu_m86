/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include <android-base/thread_annotations.h>

#include "M86AudioRouter.h"

namespace aidl::android::hardware::audio::core::m86 {

constexpr uint32_t kFallbackHwRateHz = 48000;
constexpr uint32_t kHwPeriodCount = 4;
constexpr uint32_t kPlaybackPeriodCount = 6;

constexpr int32_t kS24Min = -(1 << 23);     // -8388608 (0xFF800000)
constexpr int32_t kS24Max = (1 << 23) - 1;  // +8388607 (0x007FFFFF)
constexpr int16_t kS16Min = -32768;
constexpr int16_t kS16Max = 32767;

// Logical PCM sample formats exposed in audio_policy_configuration.xml.
enum class M86PcmFormat : uint8_t {
    PCM_16_BIT,
    PCM_8_24_BIT,
    PCM_24_BIT_PACKED,
    PCM_32_BIT,
    PCM_FLOAT,
};

// Playback arbitration mode granted to an active output stream.
enum class StreamPlaybackMode : uint8_t {
    HARDWARE,        // Owns target ALSA PCM device (hw:0,1 or hw:0,0)
    OVERLAY_MIX,     // Preempted by hifi_44k/hifi_96k/hifi_192k: push to M86OverlayMixer + pace
    SILENT_PREEMPT,  // Preempted by direct_pcm (bit-exact) or hw:0,0 speaker/earpiece: silent pace
    IN_CALL_MIX,     // Active cellular call: PRIMARY mixes 16 kHz AP tones into hw:0,4 (ES705 Port A)
};

struct StereoFrameS24 {
    int32_t l = 0;
    int32_t r = 0;
};

struct StreamArbitrationInput {
    bool active = false;
    OutputRoute desiredRoute = OutputRoute::NONE;
    bool hasActiveTracks = true;
};

struct StreamArbitrationDecision {
    StreamPlaybackMode mode = StreamPlaybackMode::HARDWARE;
    OutputStreamRole hwOwner = OutputStreamRole::PRIMARY;
};

const char* toString(M86PcmFormat fmt);
const char* toString(StreamPlaybackMode mode);

size_t bytesPerSample(M86PcmFormat fmt);
size_t bytesPerFrame(M86PcmFormat fmt, uint32_t channels);

// Classifies an output stream from its AudioIoFlags and nominal sample rate.
OutputStreamRole classifyOutputStream(bool isDirect, bool isPrimary, uint32_t sampleRateHz);

// Rate-scaled ALSA hardware period size: <=48k: 1024f, <=96k: 2048f, <=192k: 4096f.
uint32_t hardwarePeriodSizeForRate(uint32_t rateHz);

// Exact overflow-safe scaling from hardware PCM frames (e.g. 48 kHz on hw:0,0 fallback)
// back to logical stream frames (e.g. 44.1 / 88.2 / 96 / 176.4 / 192 kHz).
int64_t scaleHwFramesToLogical(int64_t hwFrames, uint32_t hwRateHz, uint32_t logicalRateHz);

// Sample-level zero-allocation PCM conversion helpers.
int32_t clampS24(int64_t value);
int16_t clampS16(int32_t value);
int32_t floatToS24(float value);
int16_t floatToS16(float value);
int32_t packed24ToS24(const uint8_t* bytes3);
int32_t s32ToS24(int32_t value);
int32_t s16ToS24(int16_t value);

// Bulk zero-allocation format repacking helpers.
// - repackToS24: converts interleaved samples to Q8.23 24-in-32 (ALSA S24_LE).
//   When clampQ823 is false and srcFormat == PCM_8_24_BIT, passes bits through untouched.
// - repackToS16: converts interleaved samples to ALSA S16_LE.
void repackToS24(const void* src, M86PcmFormat srcFormat, size_t sampleCount, int32_t* dst,
                 bool clampQ823 = false);
void repackToS16(const void* src, M86PcmFormat srcFormat, size_t sampleCount, int16_t* dst);

// Pure per-PCM-device arbitration across all 5 output stream roles.
// Guarantees:
// - At most one HARDWARE owner on hw:0,1 (HEADPHONE_HIFI) and at most one on hw:0,0.
// - Priority on wired headphone: DIRECT_PCM > HIFI_192K > HIFI_96K > HIFI_44K > PRIMARY.
// - DIRECT_PCM is strictly bit-exact: preempted peers get SILENT_PREEMPT (never OVERLAY_MIX).
// - HIFI_192K / HIFI_96K / HIFI_44K receive OVERLAY_MIX from lower-priority headphone peers.
// - PRIMARY routed to SPEAKER or EARPIECE stays HARDWARE (un-preempted): runs in parallel
//   with hw:0,1 HEADPHONE_HIFI, and beats hw:0,0 HEADPHONE_WM8998 (which gets SILENT_PREEMPT).
std::array<StreamArbitrationDecision, kOutputStreamRoleCount> arbitrateOutputStreams(
        const std::array<StreamArbitrationInput, kOutputStreamRoleCount>& streams);

// Thread-safe, fixed-capacity pre-allocated stereo overlay channel (Q8.23 internal storage).
// Leaf lock: mLock never calls out or acquires any other mutex (deadlock-free by construction).
// Zero heap allocations in push() / mixIntoS24() / mixIntoS16() / clear().
class M86OverlayChannel {
  public:
    M86OverlayChannel(uint32_t sourceRateHz, size_t capacityFrames);

    M86OverlayChannel(const M86OverlayChannel&) = delete;
    M86OverlayChannel& operator=(const M86OverlayChannel&) = delete;

    // Pushes interleaved audio into the ring buffer, dropping oldest frames on overflow.
    // Returns current buffered source frame count after push (for gentle producer clock pacing).
    size_t push(const void* src, M86PcmFormat fmt, size_t frameCount, uint32_t channels);

    // Drains & resamples available overlay frames (1x / 2x / 4x boundary-continuous linear
    // upsampling, 2:1 box decimation, or drift-free exact rational linear resampling such as
    // 48 -> 44.1 kHz and 44.1 -> 96/192/48 kHz) and saturating-adds into stereo S24_LE Q8.23.
    // Returns number of destination frames that received overlay contribution.
    size_t mixIntoS24(int32_t* dstStereoS24, size_t outFrameCount, uint32_t targetRateHz);

    // Same as mixIntoS24(), saturating-adding into stereo S16_LE buffer (Hi-Fi OFF 48k fallback).
    size_t mixIntoS16(int16_t* dstStereoS16, size_t outFrameCount, uint32_t targetRateHz);

    void clear();

    uint32_t sourceRateHz() const { return mSourceRateHz; }
    size_t capacityFrames() const { return mCapacity; }
    size_t bufferedFrames() const;
    uint64_t overflowFrames() const;

  private:
    template <typename AccumulateFn>
    size_t mixImplLocked(size_t outFrameCount, uint32_t targetRateHz, AccumulateFn&& accum)
            REQUIRES(mLock);

    const uint32_t mSourceRateHz;
    const size_t mCapacity;

    mutable std::mutex mLock;
    std::vector<StereoFrameS24> mRing GUARDED_BY(mLock);
    size_t mReadIdx GUARDED_BY(mLock) = 0;
    size_t mWriteIdx GUARDED_BY(mLock) = 0;
    size_t mCount GUARDED_BY(mLock) = 0;
    uint64_t mOverflowFrames GUARDED_BY(mLock) = 0;

    // Continuity state across buffer boundaries (integer + rational linear interpolation).
    StereoFrameS24 mPrevFrame GUARDED_BY(mLock){};
    StereoFrameS24 mCurrFrame GUARDED_BY(mLock){};
    uint32_t mSubPhase GUARDED_BY(mLock) = 0;
    uint32_t mLastRatio GUARDED_BY(mLock) = 1;
    uint64_t mPhaseNum GUARDED_BY(mLock) = 0;
    uint32_t mLastTargetRate GUARDED_BY(mLock) = 0;
    bool mHasCurrFrame GUARDED_BY(mLock) = false;
    bool mDrainingToZero GUARDED_BY(mLock) = false;

    std::atomic<bool> mActiveHint{false};
};

// Three-slot Option B overlay mixer owned by M86ModulePrimary:
// - Slot PRIMARY (48 kHz) mixes into active HIFI_44K (rational 48->44.1k), HIFI_96K (2x),
//   or HIFI_192K (4x), or 1x on 48k fallback.
// - Slot HIFI_44K (44.1 kHz) mixes into active HIFI_96K, HIFI_192K, or 48k fallback (rational).
// - Slot HIFI_96K (96 kHz) mixes into active HIFI_192K (2x, or 2:1 decimation on 48k fallback).
// - DIRECT_PCM never mixes overlays (strictly bit-exact).
class M86OverlayMixer {
  public:
    static constexpr size_t kPrimaryCapacityFrames = 8192;   // ~170.7 ms @ 48 kHz
    static constexpr size_t kHifi44kCapacityFrames = 8192;   // ~185.8 ms @ 44.1 kHz
    static constexpr size_t kHifi96kCapacityFrames = 16384;  // ~170.7 ms @ 96 kHz

    M86OverlayMixer();

    size_t pushOverlay(OutputStreamRole sourceRole, const void* src, M86PcmFormat fmt,
                       size_t frameCount, uint32_t channels);
    size_t mixActiveOverlaysIntoS24(OutputStreamRole consumerRole, int32_t* dstStereoS24,
                                    size_t outFrameCount, uint32_t targetRateHz);
    size_t mixActiveOverlaysIntoS16(OutputStreamRole consumerRole, int16_t* dstStereoS16,
                                    size_t outFrameCount, uint32_t targetRateHz);
    void clearSlot(OutputStreamRole sourceRole);
    void clearAll();
    size_t bufferedFrames(OutputStreamRole sourceRole) const;
    size_t capacityFrames(OutputStreamRole sourceRole) const;

  private:
    M86OverlayChannel mPrimaryChannel;
    M86OverlayChannel mHifi44kChannel;
    M86OverlayChannel mHifi96kChannel;
};

// Safe Hi-Fi OFF (HEADPHONE_WM8998 on hw:0,0) 48 kHz S16_LE resampler & decimator.
// Zero heap allocations in process().
// - 48000 -> 48000 Hz: 1:1 format conversion to S16_LE
// - 96000 -> 48000 Hz: exact 2:1 box-filter decimation with carry-over across odd chunks
// - 192000 -> 48000 Hz: exact 4:1 box-filter decimation with carry-over across arbitrary chunks
// - 44100 / 88200 / 176400 Hz (general): drift-free exact rational linear resampler
class M86FallbackResampler48k {
  public:
    static constexpr uint32_t kTargetRateHz = kFallbackHwRateHz;

    void configure(uint32_t inputRateHz, M86PcmFormat inputFormat, uint32_t channels,
                   uint32_t targetRateHz = kTargetRateHz);
    void reset();

    static size_t maxOutputFrames(size_t inputFrames, uint32_t inputRateHz,
                                  uint32_t targetRateHz = kTargetRateHz);

    size_t process(const void* input, size_t inputFrames, int16_t* outStereoS16,
                   size_t maxOutFrames);

    uint32_t inputRateHz() const { return mInputRateHz; }
    uint32_t targetRateHz() const { return mTargetRateHz; }
    M86PcmFormat inputFormat() const { return mInputFormat; }
    uint32_t channels() const { return mChannels; }

  private:
    StereoFrameS24 readFrameAsS24(const void* input, size_t frameIdx) const;

    uint32_t mInputRateHz = kTargetRateHz;
    uint32_t mTargetRateHz = kTargetRateHz;
    M86PcmFormat mInputFormat = M86PcmFormat::PCM_16_BIT;
    uint32_t mChannels = 2;

    int64_t mAccumL = 0;
    int64_t mAccumR = 0;
    uint32_t mAccumCount = 0;

    StereoFrameS24 mPrevFrame{};
    bool mHasPrevFrame = false;
    uint64_t mPhaseNum = 0;
};

}  // namespace aidl::android::hardware::audio::core::m86
