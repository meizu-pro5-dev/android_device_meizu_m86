/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "M86AudioDsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace aidl::android::hardware::audio::core::m86 {

namespace {

inline int32_t readSampleAsS24Unclamped(const void* src, M86PcmFormat fmt, size_t sampleIdx) {
    switch (fmt) {
        case M86PcmFormat::PCM_16_BIT: {
            const auto* s16 = static_cast<const int16_t*>(src);
            return s16ToS24(s16[sampleIdx]);
        }
        case M86PcmFormat::PCM_8_24_BIT: {
            const auto* s24 = static_cast<const int32_t*>(src);
            return clampS24(s24[sampleIdx]);
        }
        case M86PcmFormat::PCM_24_BIT_PACKED: {
            const auto* bytes = static_cast<const uint8_t*>(src);
            return packed24ToS24(bytes + sampleIdx * 3);
        }
        case M86PcmFormat::PCM_32_BIT: {
            const auto* s32 = static_cast<const int32_t*>(src);
            return s32ToS24(s32[sampleIdx]);
        }
        case M86PcmFormat::PCM_FLOAT: {
            const auto* flt = static_cast<const float*>(src);
            return floatToS24(flt[sampleIdx]);
        }
    }
    return 0;
}

inline StereoFrameS24 readStereoFrameAsS24(const void* src, M86PcmFormat fmt, size_t frameIdx,
                                           uint32_t channels) {
    if (channels <= 1) {
        const int32_t mono = readSampleAsS24Unclamped(src, fmt, frameIdx);
        return StereoFrameS24{mono, mono};
    }
    const size_t base = frameIdx * static_cast<size_t>(channels);
    return StereoFrameS24{
            readSampleAsS24Unclamped(src, fmt, base),
            readSampleAsS24Unclamped(src, fmt, base + 1),
    };
}

}  // namespace

const char* toString(M86PcmFormat fmt) {
    switch (fmt) {
        case M86PcmFormat::PCM_16_BIT:
            return "PCM_16_BIT";
        case M86PcmFormat::PCM_8_24_BIT:
            return "PCM_8_24_BIT";
        case M86PcmFormat::PCM_24_BIT_PACKED:
            return "PCM_24_BIT_PACKED";
        case M86PcmFormat::PCM_32_BIT:
            return "PCM_32_BIT";
        case M86PcmFormat::PCM_FLOAT:
            return "PCM_FLOAT";
    }
    return "UNKNOWN";
}

const char* toString(StreamPlaybackMode mode) {
    switch (mode) {
        case StreamPlaybackMode::HARDWARE:
            return "HARDWARE";
        case StreamPlaybackMode::OVERLAY_MIX:
            return "OVERLAY_MIX";
        case StreamPlaybackMode::SILENT_PREEMPT:
            return "SILENT_PREEMPT";
        case StreamPlaybackMode::IN_CALL_MIX:
            return "IN_CALL_MIX";
    }
    return "UNKNOWN";
}

size_t bytesPerSample(M86PcmFormat fmt) {
    switch (fmt) {
        case M86PcmFormat::PCM_16_BIT:
            return 2;
        case M86PcmFormat::PCM_24_BIT_PACKED:
            return 3;
        case M86PcmFormat::PCM_8_24_BIT:
        case M86PcmFormat::PCM_32_BIT:
        case M86PcmFormat::PCM_FLOAT:
            return 4;
    }
    return 2;
}

size_t bytesPerFrame(M86PcmFormat fmt, uint32_t channels) {
    return bytesPerSample(fmt) * std::max<uint32_t>(1, channels);
}

OutputStreamRole classifyOutputStream(bool isDirect, bool isPrimary, uint32_t sampleRateHz) {
    if (isDirect) {
        return OutputStreamRole::DIRECT_PCM;
    }
    if (isPrimary) {
        return OutputStreamRole::PRIMARY;
    }
    if (sampleRateHz >= 176400) {
        return OutputStreamRole::HIFI_192K;
    }
    if (sampleRateHz > 48000) {
        return OutputStreamRole::HIFI_96K;
    }
    if (sampleRateHz == 44100) {
        return OutputStreamRole::HIFI_44K;
    }
    return OutputStreamRole::PRIMARY;
}

uint32_t hardwarePeriodSizeForRate(uint32_t rateHz) {
    if (rateHz <= 48000) {
        return 1024;
    }
    if (rateHz <= 96000) {
        return 2048;
    }
    return 4096;
}

int64_t scaleHwFramesToLogical(int64_t hwFrames, uint32_t hwRateHz, uint32_t logicalRateHz) {
    if (hwFrames <= 0 || hwRateHz == 0 || logicalRateHz == 0) {
        return 0;
    }
    if (hwRateHz == logicalRateHz) {
        return hwFrames;
    }
    // Split into quotient and remainder so multiplication never overflows 64-bit signed int
    // even across multi-year continuous playback sessions.
    const int64_t hwRate = static_cast<int64_t>(hwRateHz);
    const int64_t logRate = static_cast<int64_t>(logicalRateHz);
    const int64_t wholeSeconds = hwFrames / hwRate;
    const int64_t remFrames = hwFrames % hwRate;
    return wholeSeconds * logRate + (remFrames * logRate + (hwRate / 2)) / hwRate;
}

int32_t clampS24(int64_t value) {
    return static_cast<int32_t>(std::clamp<int64_t>(value, kS24Min, kS24Max));
}

int16_t clampS16(int32_t value) {
    return static_cast<int16_t>(std::clamp<int32_t>(value, kS16Min, kS16Max));
}

int32_t floatToS24(float value) {
    if (std::isnan(value)) {
        return 0;
    }
    if (value >= 1.0f) {
        return kS24Max;
    }
    if (value <= -1.0f) {
        return kS24Min;
    }
    const double scaled = static_cast<double>(value) * 8388608.0;
    return clampS24(static_cast<int64_t>(std::llround(scaled)));
}

int16_t floatToS16(float value) {
    if (std::isnan(value)) {
        return 0;
    }
    if (value >= 1.0f) {
        return kS16Max;
    }
    if (value <= -1.0f) {
        return kS16Min;
    }
    const double scaled = static_cast<double>(value) * 32768.0;
    return clampS16(static_cast<int32_t>(std::llround(scaled)));
}

int32_t packed24ToS24(const uint8_t* bytes3) {
    const uint32_t raw = static_cast<uint32_t>(bytes3[0]) |
                         (static_cast<uint32_t>(bytes3[1]) << 8u) |
                         (static_cast<uint32_t>(bytes3[2]) << 16u);
    if ((raw & 0x00800000u) != 0u) {
        return static_cast<int32_t>(raw | 0xFF000000u);
    }
    return static_cast<int32_t>(raw);
}

int32_t s32ToS24(int32_t value) {
    return value >> 8;
}

int32_t s16ToS24(int16_t value) {
    return static_cast<int32_t>(value) * 256;
}

void repackToS24(const void* src, M86PcmFormat srcFormat, size_t sampleCount, int32_t* dst,
                 bool clampQ823) {
    if (src == nullptr || dst == nullptr || sampleCount == 0) {
        return;
    }
    switch (srcFormat) {
        case M86PcmFormat::PCM_8_24_BIT: {
            const auto* in = static_cast<const int32_t*>(src);
            if (!clampQ823) {
                if (in != dst) {
                    std::memcpy(dst, in, sampleCount * sizeof(int32_t));
                }
            } else {
                for (size_t i = 0; i < sampleCount; ++i) {
                    dst[i] = clampS24(in[i]);
                }
            }
            break;
        }
        case M86PcmFormat::PCM_FLOAT: {
            const auto* in = static_cast<const float*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = floatToS24(in[i]);
            }
            break;
        }
        case M86PcmFormat::PCM_24_BIT_PACKED: {
            const auto* in = static_cast<const uint8_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = packed24ToS24(in + i * 3);
            }
            break;
        }
        case M86PcmFormat::PCM_32_BIT: {
            const auto* in = static_cast<const int32_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = s32ToS24(in[i]);
            }
            break;
        }
        case M86PcmFormat::PCM_16_BIT: {
            const auto* in = static_cast<const int16_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = s16ToS24(in[i]);
            }
            break;
        }
    }
}

void repackToS16(const void* src, M86PcmFormat srcFormat, size_t sampleCount, int16_t* dst) {
    if (src == nullptr || dst == nullptr || sampleCount == 0) {
        return;
    }
    switch (srcFormat) {
        case M86PcmFormat::PCM_16_BIT: {
            const auto* in = static_cast<const int16_t*>(src);
            if (in != dst) {
                std::memcpy(dst, in, sampleCount * sizeof(int16_t));
            }
            break;
        }
        case M86PcmFormat::PCM_8_24_BIT: {
            const auto* in = static_cast<const int32_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = clampS16(clampS24(in[i]) >> 8);
            }
            break;
        }
        case M86PcmFormat::PCM_24_BIT_PACKED: {
            const auto* in = static_cast<const uint8_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = clampS16(packed24ToS24(in + i * 3) >> 8);
            }
            break;
        }
        case M86PcmFormat::PCM_32_BIT: {
            const auto* in = static_cast<const int32_t*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = clampS16(in[i] >> 16);
            }
            break;
        }
        case M86PcmFormat::PCM_FLOAT: {
            const auto* in = static_cast<const float*>(src);
            for (size_t i = 0; i < sampleCount; ++i) {
                dst[i] = floatToS16(in[i]);
            }
            break;
        }
    }
}

std::array<StreamArbitrationDecision, kOutputStreamRoleCount> arbitrateOutputStreams(
        const std::array<StreamArbitrationInput, kOutputStreamRoleCount>& streams) {
    std::array<StreamArbitrationDecision, kOutputStreamRoleCount> decisions{};
    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        decisions[i].mode = StreamPlaybackMode::HARDWARE;
        decisions[i].hwOwner = static_cast<OutputStreamRole>(i);
    }

    int pcm1Winner = -1;
    bool pcm1HasActiveTracks = false;
    int pcm0Winner = -1;
    bool pcm0HasNonHeadphone = false;
    bool pcm0HasActiveTracks = false;

    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (!streams[i].active || streams[i].desiredRoute == OutputRoute::NONE) {
            continue;
        }
        const OutputRoute route = streams[i].desiredRoute;
        const bool hasTracks = streams[i].hasActiveTracks;
        if (route == OutputRoute::HEADPHONE_HIFI) {
            // Active-track streams always outrank streams idling in AudioFlinger's 3s silent
            // standby tail; equal track activity preserves DIRECT_PCM > HIFI_192K > HIFI_96K >
            // PRIMARY precedence.
            if (pcm1Winner < 0 || (hasTracks && !pcm1HasActiveTracks) ||
                (hasTracks == pcm1HasActiveTracks)) {
                pcm1Winner = static_cast<int>(i);
                pcm1HasActiveTracks = hasTracks;
            }
        } else {
            const bool isNonHeadphonePrimary =
                    (route == OutputRoute::SPEAKER || route == OutputRoute::EARPIECE ||
                     route == OutputRoute::BT_SCO || route == OutputRoute::SPEAKER_AND_HEADPHONE);
            if (isNonHeadphonePrimary) {
                if (!pcm0HasNonHeadphone || (hasTracks && !pcm0HasActiveTracks) ||
                    (hasTracks == pcm0HasActiveTracks)) {
                    pcm0Winner = static_cast<int>(i);
                    pcm0HasNonHeadphone = true;
                    pcm0HasActiveTracks = hasTracks;
                }
            } else if (!pcm0HasNonHeadphone) {
                if (pcm0Winner < 0 || (hasTracks && !pcm0HasActiveTracks) ||
                    (hasTracks == pcm0HasActiveTracks)) {
                    pcm0Winner = static_cast<int>(i);
                    pcm0HasActiveTracks = hasTracks;
                }
            }
        }
    }

    // Defensive jack-switch check: HEADPHONE_HIFI (hw:0,1) and WM8998 headphone routes (hw:0,0)
    // share the 3.5mm analog switch and cannot be active simultaneously.
    // Alerts/ringtones requesting SPEAKER_AND_HEADPHONE always preempt HEADPHONE_HIFI so
    // external speaker ringing works alongside wired headphones.
    if (pcm1Winner >= 0 && pcm0Winner >= 0) {
        const OutputRoute pcm0Route = streams[pcm0Winner].desiredRoute;
        if (pcm0Route == OutputRoute::SPEAKER_AND_HEADPHONE) {
            pcm1Winner = -1;
        } else if (pcm0Route == OutputRoute::HEADPHONE_WM8998) {
            if (pcm1HasActiveTracks != pcm0HasActiveTracks) {
                if (pcm1HasActiveTracks) {
                    pcm0Winner = -1;
                } else {
                    pcm1Winner = -1;
                }
            } else if (pcm1Winner >= pcm0Winner) {
                pcm0Winner = -1;
            } else {
                pcm1Winner = -1;
            }
        }
    }

    for (size_t i = 0; i < kOutputStreamRoleCount; ++i) {
        if (!streams[i].active || streams[i].desiredRoute == OutputRoute::NONE) {
            continue;
        }
        const OutputRoute route = streams[i].desiredRoute;
        if (route == OutputRoute::HEADPHONE_HIFI) {
            if (static_cast<int>(i) == pcm1Winner) {
                decisions[i].mode = StreamPlaybackMode::HARDWARE;
                decisions[i].hwOwner = static_cast<OutputStreamRole>(i);
            } else if (pcm1Winner >= 0) {
                const auto winnerRole = static_cast<OutputStreamRole>(pcm1Winner);
                decisions[i].hwOwner = winnerRole;
                const bool overlayEligible =
                        (winnerRole == OutputStreamRole::HIFI_44K ||
                         winnerRole == OutputStreamRole::HIFI_96K ||
                         winnerRole == OutputStreamRole::HIFI_192K) &&
                        (static_cast<int>(i) < pcm1Winner);
                decisions[i].mode = overlayEligible ? StreamPlaybackMode::OVERLAY_MIX
                                                    : StreamPlaybackMode::SILENT_PREEMPT;
            } else {
                // Preempted across jack switch by a higher-priority HEADPHONE_WM8998 stream.
                decisions[i].hwOwner = static_cast<OutputStreamRole>(pcm0Winner);
                decisions[i].mode = StreamPlaybackMode::SILENT_PREEMPT;
            }
        } else {
            if (static_cast<int>(i) == pcm0Winner) {
                decisions[i].mode = StreamPlaybackMode::HARDWARE;
                decisions[i].hwOwner = static_cast<OutputStreamRole>(i);
            } else if (pcm0Winner >= 0) {
                const auto winnerRole = static_cast<OutputStreamRole>(pcm0Winner);
                decisions[i].hwOwner = winnerRole;
                const bool overlayEligible =
                        (route == OutputRoute::HEADPHONE_WM8998 &&
                         streams[pcm0Winner].desiredRoute == OutputRoute::HEADPHONE_WM8998 &&
                         (winnerRole == OutputStreamRole::HIFI_44K ||
                          winnerRole == OutputStreamRole::HIFI_96K ||
                          winnerRole == OutputStreamRole::HIFI_192K) &&
                         static_cast<int>(i) < pcm0Winner);
                decisions[i].mode = overlayEligible ? StreamPlaybackMode::OVERLAY_MIX
                                                    : StreamPlaybackMode::SILENT_PREEMPT;
            } else {
                // Preempted across jack switch by a higher-priority HEADPHONE_HIFI stream.
                decisions[i].hwOwner = static_cast<OutputStreamRole>(pcm1Winner);
                decisions[i].mode = StreamPlaybackMode::SILENT_PREEMPT;
            }
        }
    }

    return decisions;
}

// -----------------------------------------------------------------------------
// M86OverlayChannel & M86OverlayMixer (Option B HAL Overlay Mixer)
// -----------------------------------------------------------------------------

M86OverlayChannel::M86OverlayChannel(uint32_t sourceRateHz, size_t capacityFrames)
    : mSourceRateHz(sourceRateHz),
      mCapacity(std::max<size_t>(1, capacityFrames)),
      mRing(mCapacity) {}

size_t M86OverlayChannel::push(const void* src, M86PcmFormat fmt, size_t frameCount,
                               uint32_t channels) {
    if (src == nullptr || frameCount == 0) {
        return bufferedFrames();
    }
    const uint32_t safeChannels = std::max<uint32_t>(1, channels);

    std::lock_guard<std::mutex> guard(mLock);
    if (frameCount >= mCapacity) {
        const size_t skip = frameCount - mCapacity;
        mOverflowFrames += mCount + skip;
        if (skip > 0) {
            mPrevFrame = readStereoFrameAsS24(src, fmt, skip - 1, safeChannels);
        } else if (mCount > 0) {
            const size_t lastOld = (mWriteIdx + mCapacity - 1) % mCapacity;
            mPrevFrame = mRing[lastOld];
        }
        for (size_t i = 0; i < mCapacity; ++i) {
            mRing[i] = readStereoFrameAsS24(src, fmt, skip + i, safeChannels);
        }
        mReadIdx = 0;
        mWriteIdx = 0;
        mCount = mCapacity;
        mSubPhase = 0;
        mPhaseNum = 0;
        mHasCurrFrame = false;
        mDrainingToZero = false;
        mActiveHint.store(true, std::memory_order_release);
        return mCount;
    }

    if (mCount + frameCount > mCapacity) {
        const size_t drop = (mCount + frameCount) - mCapacity;
        const size_t lastDropped = (mReadIdx + drop - 1) % mCapacity;
        mPrevFrame = mRing[lastDropped];
        mReadIdx = (mReadIdx + drop) % mCapacity;
        mCount -= drop;
        mOverflowFrames += drop;
        mSubPhase = 0;
        mPhaseNum = 0;
        mHasCurrFrame = false;
        mDrainingToZero = false;
    }

    for (size_t i = 0; i < frameCount; ++i) {
        mRing[mWriteIdx] = readStereoFrameAsS24(src, fmt, i, safeChannels);
        mWriteIdx = (mWriteIdx + 1) % mCapacity;
    }
    mCount += frameCount;
    mActiveHint.store(true, std::memory_order_release);
    return mCount;
}

template <typename AccumulateFn>
size_t M86OverlayChannel::mixImplLocked(size_t outFrameCount, uint32_t targetRateHz,
                                        AccumulateFn&& accum) {
    if (outFrameCount == 0 || targetRateHz == 0) {
        return 0;
    }

    size_t mixedFrames = 0;

    // 1x, 2x, 4x integer linear upsampling (e.g., 48->48k, 48->96k, 48->192k, 96->192k).
    if (targetRateHz >= mSourceRateHz && (targetRateHz % mSourceRateHz) == 0) {
        const uint32_t ratio = targetRateHz / mSourceRateHz;
        if (mLastRatio != ratio) {
            mSubPhase = 0;
            mLastRatio = ratio;
        }

        for (size_t outIdx = 0; outIdx < outFrameCount; ++outIdx) {
            if (mSubPhase == 0) {
                if (mCount > 0) {
                    mCurrFrame = mRing[mReadIdx];
                    mReadIdx = (mReadIdx + 1) % mCapacity;
                    mCount--;
                    mDrainingToZero = false;
                } else if (mPrevFrame.l != 0 || mPrevFrame.r != 0) {
                    // Ramp smoothly back to zero on underrun / end of overlay sound to avoid pop.
                    mCurrFrame = StereoFrameS24{0, 0};
                    mDrainingToZero = true;
                } else {
                    break;
                }
            }

            const int64_t wCurr = static_cast<int64_t>(mSubPhase + 1);
            const int64_t wPrev = static_cast<int64_t>(ratio) - wCurr;
            const int32_t mixL =
                    clampS24((wPrev * mPrevFrame.l + wCurr * mCurrFrame.l) /
                             static_cast<int64_t>(ratio));
            const int32_t mixR =
                    clampS24((wPrev * mPrevFrame.r + wCurr * mCurrFrame.r) /
                             static_cast<int64_t>(ratio));

            accum(outIdx, mixL, mixR);
            mixedFrames++;

            mSubPhase++;
            if (mSubPhase >= ratio) {
                mSubPhase = 0;
                mPrevFrame = mCurrFrame;
                if (mDrainingToZero) {
                    mDrainingToZero = false;
                }
            }
        }

        if (mCount == 0 && mSubPhase == 0 && mPrevFrame.l == 0 && mPrevFrame.r == 0) {
            mActiveHint.store(false, std::memory_order_release);
        }
        return mixedFrames;
    }

    // 2:1 box-filter decimation (e.g., 96 kHz overlay into 48 kHz Hi-Fi OFF fallback).
    if (mSourceRateHz == targetRateHz * 2) {
        mSubPhase = 0;
        mLastRatio = 1;
        for (size_t outIdx = 0; outIdx < outFrameCount; ++outIdx) {
            if (mCount >= 2) {
                const StereoFrameS24 f0 = mRing[mReadIdx];
                mReadIdx = (mReadIdx + 1) % mCapacity;
                const StereoFrameS24 f1 = mRing[mReadIdx];
                mReadIdx = (mReadIdx + 1) % mCapacity;
                mCount -= 2;
                mPrevFrame = f1;

                const int32_t mixL = clampS24((static_cast<int64_t>(f0.l) + f1.l) / 2);
                const int32_t mixR = clampS24((static_cast<int64_t>(f0.r) + f1.r) / 2);
                accum(outIdx, mixL, mixR);
                mixedFrames++;
            } else if (mCount == 1) {
                const StereoFrameS24 f0 = mRing[mReadIdx];
                mReadIdx = (mReadIdx + 1) % mCapacity;
                mCount = 0;
                const int32_t mixL = clampS24((static_cast<int64_t>(f0.l) + mPrevFrame.l) / 2);
                const int32_t mixR = clampS24((static_cast<int64_t>(f0.r) + mPrevFrame.r) / 2);
                mPrevFrame = StereoFrameS24{0, 0};
                accum(outIdx, mixL, mixR);
                mixedFrames++;
            } else {
                mPrevFrame = StereoFrameS24{0, 0};
                break;
            }
        }
        if (mCount == 0 && mPrevFrame.l == 0 && mPrevFrame.r == 0) {
            mActiveHint.store(false, std::memory_order_release);
        }
        return mixedFrames;
    }

    // Drift-free exact rational linear resampler for non-integer ratios
    // (e.g., 48 -> 44.1 kHz PRIMARY overlay into HIFI_44K, or 44.1 -> 96/192/48 kHz).
    if (mLastTargetRate != targetRateHz) {
        mSubPhase = 0;
        mPhaseNum = 0;
        mHasCurrFrame = false;
        mLastTargetRate = targetRateHz;
        mDrainingToZero = false;
    }

    const uint64_t srcRate = static_cast<uint64_t>(mSourceRateHz);
    const uint64_t dstRate = static_cast<uint64_t>(targetRateHz);

    for (size_t outIdx = 0; outIdx < outFrameCount; ++outIdx) {
        const uint64_t nextPhase = mPhaseNum + srcRate;
        const size_t advances = static_cast<size_t>((nextPhase - 1) / dstRate);
        const size_t needed = advances + 1 - (mHasCurrFrame ? 1 : 0);

        if (mCount < needed) {
            if (mCount > 0) {
                // Keep partial tail buffered for the next producer chunk with zero drift.
                break;
            }
            if (mHasCurrFrame) {
                mPrevFrame = mCurrFrame;
                mHasCurrFrame = false;
            }
            if (mPrevFrame.l != 0 || mPrevFrame.r != 0) {
                // Single half-step ramp to zero on underrun / end of overlay sound to avoid pop.
                const int32_t mixL = clampS24(static_cast<int64_t>(mPrevFrame.l) / 2);
                const int32_t mixR = clampS24(static_cast<int64_t>(mPrevFrame.r) / 2);
                accum(outIdx, mixL, mixR);
                mixedFrames++;
                mPrevFrame = StereoFrameS24{0, 0};
                mPhaseNum = 0;
                mDrainingToZero = false;
            }
            break;
        }

        uint64_t phase = nextPhase;
        for (size_t step = 0; step < advances; ++step) {
            if (mHasCurrFrame) {
                mPrevFrame = mCurrFrame;
                mHasCurrFrame = false;
            } else {
                mPrevFrame = mRing[mReadIdx];
                mReadIdx = (mReadIdx + 1) % mCapacity;
                mCount--;
            }
            phase -= dstRate;
        }

        if (!mHasCurrFrame) {
            mCurrFrame = mRing[mReadIdx];
            mReadIdx = (mReadIdx + 1) % mCapacity;
            mCount--;
            mHasCurrFrame = true;
        }
        mDrainingToZero = false;

        const int64_t wCurr = static_cast<int64_t>(phase);
        const int64_t wPrev = static_cast<int64_t>(dstRate - phase);
        const int32_t mixL = clampS24((wPrev * mPrevFrame.l + wCurr * mCurrFrame.l) /
                                      static_cast<int64_t>(dstRate));
        const int32_t mixR = clampS24((wPrev * mPrevFrame.r + wCurr * mCurrFrame.r) /
                                      static_cast<int64_t>(dstRate));

        accum(outIdx, mixL, mixR);
        mixedFrames++;

        if (phase >= dstRate) {
            mPrevFrame = mCurrFrame;
            mHasCurrFrame = false;
            mPhaseNum = 0;
        } else {
            mPhaseNum = phase;
        }
    }

    if (mCount == 0 && !mHasCurrFrame && mPrevFrame.l == 0 && mPrevFrame.r == 0) {
        mActiveHint.store(false, std::memory_order_release);
    }
    return mixedFrames;
}

size_t M86OverlayChannel::mixIntoS24(int32_t* dstStereoS24, size_t outFrameCount,
                                     uint32_t targetRateHz) {
    if (dstStereoS24 == nullptr || outFrameCount == 0 ||
        !mActiveHint.load(std::memory_order_acquire)) {
        return 0;
    }
    std::lock_guard<std::mutex> guard(mLock);
    return mixImplLocked(outFrameCount, targetRateHz,
                         [dstStereoS24](size_t outIdx, int32_t mixL, int32_t mixR) {
                             const size_t base = outIdx * 2;
                             dstStereoS24[base + 0] =
                                     clampS24(static_cast<int64_t>(dstStereoS24[base + 0]) + mixL);
                             dstStereoS24[base + 1] =
                                     clampS24(static_cast<int64_t>(dstStereoS24[base + 1]) + mixR);
                         });
}

size_t M86OverlayChannel::mixIntoS16(int16_t* dstStereoS16, size_t outFrameCount,
                                     uint32_t targetRateHz) {
    if (dstStereoS16 == nullptr || outFrameCount == 0 ||
        !mActiveHint.load(std::memory_order_acquire)) {
        return 0;
    }
    std::lock_guard<std::mutex> guard(mLock);
    return mixImplLocked(outFrameCount, targetRateHz,
                         [dstStereoS16](size_t outIdx, int32_t mixL, int32_t mixR) {
                             const size_t base = outIdx * 2;
                             const int16_t addL = clampS16(mixL >> 8);
                             const int16_t addR = clampS16(mixR >> 8);
                             dstStereoS16[base + 0] =
                                     clampS16(static_cast<int32_t>(dstStereoS16[base + 0]) + addL);
                             dstStereoS16[base + 1] =
                                     clampS16(static_cast<int32_t>(dstStereoS16[base + 1]) + addR);
                         });
}

void M86OverlayChannel::clear() {
    std::lock_guard<std::mutex> guard(mLock);
    mReadIdx = 0;
    mWriteIdx = 0;
    mCount = 0;
    mPrevFrame = StereoFrameS24{};
    mCurrFrame = StereoFrameS24{};
    mSubPhase = 0;
    mPhaseNum = 0;
    mLastTargetRate = 0;
    mHasCurrFrame = false;
    mDrainingToZero = false;
    mActiveHint.store(false, std::memory_order_release);
}

size_t M86OverlayChannel::bufferedFrames() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mCount;
}

uint64_t M86OverlayChannel::overflowFrames() const {
    std::lock_guard<std::mutex> guard(mLock);
    return mOverflowFrames;
}

M86OverlayMixer::M86OverlayMixer()
    : mPrimaryChannel(48000, kPrimaryCapacityFrames),
      mHifi44kChannel(44100, kHifi44kCapacityFrames),
      mHifi96kChannel(96000, kHifi96kCapacityFrames) {}

size_t M86OverlayMixer::pushOverlay(OutputStreamRole sourceRole, const void* src, M86PcmFormat fmt,
                                    size_t frameCount, uint32_t channels) {
    switch (sourceRole) {
        case OutputStreamRole::PRIMARY:
            return mPrimaryChannel.push(src, fmt, frameCount, channels);
        case OutputStreamRole::HIFI_44K:
            return mHifi44kChannel.push(src, fmt, frameCount, channels);
        case OutputStreamRole::HIFI_96K:
            return mHifi96kChannel.push(src, fmt, frameCount, channels);
        case OutputStreamRole::HIFI_192K:
        case OutputStreamRole::DIRECT_PCM:
            return 0;
    }
    return 0;
}

size_t M86OverlayMixer::mixActiveOverlaysIntoS24(OutputStreamRole consumerRole,
                                                 int32_t* dstStereoS24, size_t outFrameCount,
                                                 uint32_t targetRateHz) {
    if (consumerRole == OutputStreamRole::DIRECT_PCM ||
        consumerRole == OutputStreamRole::PRIMARY) {
        // direct_pcm is strictly bit-exact; primary is never an overlay consumer.
        return 0;
    }
    size_t mixed = mPrimaryChannel.mixIntoS24(dstStereoS24, outFrameCount, targetRateHz);
    if (consumerRole == OutputStreamRole::HIFI_96K ||
        consumerRole == OutputStreamRole::HIFI_192K) {
        const size_t mixed44 =
                mHifi44kChannel.mixIntoS24(dstStereoS24, outFrameCount, targetRateHz);
        mixed = std::max(mixed, mixed44);
    }
    if (consumerRole == OutputStreamRole::HIFI_192K) {
        const size_t mixed96 =
                mHifi96kChannel.mixIntoS24(dstStereoS24, outFrameCount, targetRateHz);
        mixed = std::max(mixed, mixed96);
    }
    return mixed;
}

size_t M86OverlayMixer::mixActiveOverlaysIntoS16(OutputStreamRole consumerRole,
                                                 int16_t* dstStereoS16, size_t outFrameCount,
                                                 uint32_t targetRateHz) {
    if (consumerRole == OutputStreamRole::DIRECT_PCM ||
        consumerRole == OutputStreamRole::PRIMARY) {
        return 0;
    }
    size_t mixed = mPrimaryChannel.mixIntoS16(dstStereoS16, outFrameCount, targetRateHz);
    if (consumerRole == OutputStreamRole::HIFI_96K ||
        consumerRole == OutputStreamRole::HIFI_192K) {
        const size_t mixed44 =
                mHifi44kChannel.mixIntoS16(dstStereoS16, outFrameCount, targetRateHz);
        mixed = std::max(mixed, mixed44);
    }
    if (consumerRole == OutputStreamRole::HIFI_192K) {
        const size_t mixed96 =
                mHifi96kChannel.mixIntoS16(dstStereoS16, outFrameCount, targetRateHz);
        mixed = std::max(mixed, mixed96);
    }
    return mixed;
}

void M86OverlayMixer::clearSlot(OutputStreamRole sourceRole) {
    if (sourceRole == OutputStreamRole::PRIMARY) {
        mPrimaryChannel.clear();
    } else if (sourceRole == OutputStreamRole::HIFI_44K) {
        mHifi44kChannel.clear();
    } else if (sourceRole == OutputStreamRole::HIFI_96K) {
        mHifi96kChannel.clear();
    }
}

void M86OverlayMixer::clearAll() {
    mPrimaryChannel.clear();
    mHifi44kChannel.clear();
    mHifi96kChannel.clear();
}

size_t M86OverlayMixer::bufferedFrames(OutputStreamRole sourceRole) const {
    if (sourceRole == OutputStreamRole::PRIMARY) {
        return mPrimaryChannel.bufferedFrames();
    }
    if (sourceRole == OutputStreamRole::HIFI_44K) {
        return mHifi44kChannel.bufferedFrames();
    }
    if (sourceRole == OutputStreamRole::HIFI_96K) {
        return mHifi96kChannel.bufferedFrames();
    }
    return 0;
}

size_t M86OverlayMixer::capacityFrames(OutputStreamRole sourceRole) const {
    if (sourceRole == OutputStreamRole::PRIMARY) {
        return mPrimaryChannel.capacityFrames();
    }
    if (sourceRole == OutputStreamRole::HIFI_44K) {
        return mHifi44kChannel.capacityFrames();
    }
    if (sourceRole == OutputStreamRole::HIFI_96K) {
        return mHifi96kChannel.capacityFrames();
    }
    return 0;
}

// -----------------------------------------------------------------------------
// M86FallbackResampler48k (Hi-Fi OFF safe hw:0,0 48 kHz S16_LE conversion)
// -----------------------------------------------------------------------------

void M86FallbackResampler48k::configure(uint32_t inputRateHz, M86PcmFormat inputFormat,
                                        uint32_t channels, uint32_t targetRateHz) {
    mInputRateHz = std::max<uint32_t>(1, inputRateHz);
    mTargetRateHz = std::max<uint32_t>(1, targetRateHz);
    mInputFormat = inputFormat;
    mChannels = std::max<uint32_t>(1, channels);
    reset();
}

void M86FallbackResampler48k::reset() {
    mAccumL = 0;
    mAccumR = 0;
    mAccumCount = 0;
    mPrevFrame = StereoFrameS24{};
    mHasPrevFrame = false;
    mPhaseNum = 0;
}

size_t M86FallbackResampler48k::maxOutputFrames(size_t inputFrames, uint32_t inputRateHz,
                                                uint32_t targetRateHz) {
    if (inputFrames == 0) {
        return 0;
    }
    const uint64_t inRate = std::max<uint32_t>(1, inputRateHz);
    const uint64_t outRate = std::max<uint32_t>(1, targetRateHz);
    return static_cast<size_t>((static_cast<uint64_t>(inputFrames) * outRate + inRate - 1) /
                               inRate) +
           2;
}

StereoFrameS24 M86FallbackResampler48k::readFrameAsS24(const void* input, size_t frameIdx) const {
    return readStereoFrameAsS24(input, mInputFormat, frameIdx, mChannels);
}

size_t M86FallbackResampler48k::process(const void* input, size_t inputFrames,
                                        int16_t* outStereoS16, size_t maxOutFrames) {
    if (input == nullptr || outStereoS16 == nullptr || inputFrames == 0 || maxOutFrames == 0) {
        return 0;
    }

    // 1:1 exact rate path (48 -> 48 kHz or 16 -> 16 kHz).
    if (mInputRateHz == mTargetRateHz) {
        const size_t frames = std::min(inputFrames, maxOutFrames);
        if (mChannels == 2) {
            repackToS16(input, mInputFormat, frames * 2, outStereoS16);
        } else {
            for (size_t i = 0; i < frames; ++i) {
                const StereoFrameS24 f = readFrameAsS24(input, i);
                outStereoS16[i * 2 + 0] = clampS16(f.l >> 8);
                outStereoS16[i * 2 + 1] = clampS16(f.r >> 8);
            }
        }
        return frames;
    }

    // Exact integer box-filter decimation with carry-over (e.g. 48 -> 16 kHz 3:1 for in-call
    // ES705 Port A tone mix, 96 -> 48 kHz 2:1, or 192 -> 48 kHz 4:1).
    if (mInputRateHz > mTargetRateHz && (mInputRateHz % mTargetRateHz) == 0) {
        const uint32_t factor = mInputRateHz / mTargetRateHz;
        size_t outFrames = 0;
        for (size_t i = 0; i < inputFrames; ++i) {
            const StereoFrameS24 f = readFrameAsS24(input, i);
            mAccumL += f.l;
            mAccumR += f.r;
            mAccumCount++;
            if (mAccumCount == factor) {
                if (outFrames < maxOutFrames) {
                    const int32_t avgL = clampS24(mAccumL / static_cast<int64_t>(factor));
                    const int32_t avgR = clampS24(mAccumR / static_cast<int64_t>(factor));
                    outStereoS16[outFrames * 2 + 0] = clampS16(avgL >> 8);
                    outStereoS16[outFrames * 2 + 1] = clampS16(avgR >> 8);
                    outFrames++;
                }
                mAccumL = 0;
                mAccumR = 0;
                mAccumCount = 0;
            }
        }
        return outFrames;
    }

    // Exact rational linear resampler for non-integer ratios (e.g. 44.1 / 88.2 / 176.4 kHz).
    if (!mHasPrevFrame) {
        mPrevFrame = readFrameAsS24(input, 0);
        mHasPrevFrame = true;
    }

    const uint64_t outRate = static_cast<uint64_t>(mTargetRateHz);
    const uint64_t limit = static_cast<uint64_t>(inputFrames) * outRate;
    size_t outFrames = 0;
    while (mPhaseNum < limit && outFrames < maxOutFrames) {
        const size_t idx = static_cast<size_t>(mPhaseNum / outRate);
        const uint64_t rem = mPhaseNum % outRate;
        const StereoFrameS24 a = (idx == 0) ? mPrevFrame : readFrameAsS24(input, idx - 1);
        const StereoFrameS24 b = readFrameAsS24(input, idx);
        const int64_t wA = static_cast<int64_t>(outRate - rem);
        const int64_t wB = static_cast<int64_t>(rem);
        const int32_t s24L = clampS24((wA * a.l + wB * b.l) / static_cast<int64_t>(outRate));
        const int32_t s24R = clampS24((wA * a.r + wB * b.r) / static_cast<int64_t>(outRate));
        outStereoS16[outFrames * 2 + 0] = clampS16(s24L >> 8);
        outStereoS16[outFrames * 2 + 1] = clampS16(s24R >> 8);
        outFrames++;
        mPhaseNum += mInputRateHz;
    }

    mPrevFrame = readFrameAsS24(input, inputFrames - 1);
    mPhaseNum = (mPhaseNum >= limit) ? (mPhaseNum - limit) : 0;
    return outFrames;
}

}  // namespace aidl::android::hardware::audio::core::m86
