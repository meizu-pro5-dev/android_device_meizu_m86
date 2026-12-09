/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Stream"

#include "M86Stream.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include <Utils.h>
#include <android-base/logging.h>

using aidl::android::hardware::audio::common::getChannelCount;
using aidl::android::hardware::audio::common::SinkMetadata;
using aidl::android::hardware::audio::common::SourceMetadata;
using aidl::android::media::audio::common::AudioOffloadInfo;
using aidl::android::media::audio::common::MicrophoneInfo;

namespace aidl::android::hardware::audio::core::m86 {

namespace {
constexpr int kAlsaReadWriteRetries = 3;
// Brief settle delay when crossing between WM8998 (hw:0,0) and ES9018K2M (hw:0,1)
// so analog switch / DAC soft-ramp finishes cleanly without audible pop.
constexpr auto kHifiSwitchSettleDelay = std::chrono::milliseconds(15);
constexpr int32_t kPreemptedPrimaryLatencyMs = 20;
}  // namespace

M86Stream::M86Stream(StreamContext* context, const Metadata& metadata,
                     std::shared_ptr<M86AudioRouter> router, bool isDirect,
                     DirectLifecycleCallback onDirectLifecycle)
    : StreamAlsa(context, metadata, kAlsaReadWriteRetries),
      mRouter(std::move(router)),
      mIsDirect(isDirect),
      mOnDirectLifecycle(std::move(onDirectLifecycle)) {
    std::lock_guard<std::mutex> guard(mRouteLock);
    mDesiredOutputRoute = defaultOutputRoute();
}

M86Stream::~M86Stream() {
    cleanupWorker();
    if (mIsDirect) {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        releaseDirectPreemptionLocked();
    }
}

OutputRoute M86Stream::defaultOutputRoute() const {
    if (mIsDirect) {
        return mRouter->isHifiEnabled() ? OutputRoute::HEADPHONE_HIFI
                                        : OutputRoute::HEADPHONE_WM8998;
    }
    return OutputRoute::SPEAKER;
}

ndk::ScopedAStatus M86Stream::setConnectedDevices(const ConnectedDevices& devices) {
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        mDesiredDevices = devices;
        if (mIsInput) {
            const InputRoute next = resolveInputRoute(devices);
            if (next != mDesiredInputRoute) {
                LOG(INFO) << "Input route change requested: " << toString(mDesiredInputRoute)
                          << " -> " << toString(next);
                mDesiredInputRoute = next;
                mRouteDirty.store(true, std::memory_order_release);
            }
        } else {
            const OutputRoute next = devices.empty()
                                             ? defaultOutputRoute()
                                             : resolveOutputRoute(devices, mRouter->isHifiEnabled());
            if (next != mDesiredOutputRoute) {
                LOG(INFO) << "Output route change requested (direct=" << mIsDirect
                          << "): " << toString(mDesiredOutputRoute) << " -> " << toString(next);
                mDesiredOutputRoute = next;
                mRouteDirty.store(true, std::memory_order_release);
            }
        }
    }
    return StreamAlsa::setConnectedDevices(devices);
}

void M86Stream::notifyHifiConfigChanged() {
    if (mIsInput) return;
    std::lock_guard<std::mutex> guard(mRouteLock);
    const OutputRoute next = mDesiredDevices.empty()
                                     ? defaultOutputRoute()
                                     : resolveOutputRoute(mDesiredDevices, mRouter->isHifiEnabled());
    if (next != mDesiredOutputRoute) {
        LOG(INFO) << "Hi-Fi toggle route change (direct=" << mIsDirect
                  << "): " << toString(mDesiredOutputRoute) << " -> " << toString(next);
        mDesiredOutputRoute = next;
        mRouteDirty.store(true, std::memory_order_release);
    }
}

void M86Stream::preemptByDirect() {
    if (mIsInput || mIsDirect) return;
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    if (mPreemptedByDirect) return;

    LOG(INFO) << "Preempting primary output for direct_pcm (was route="
              << toString(mActiveOutputRoute) << ")";
    mPreemptedByDirect = true;
    mRouter->setPrimaryHifiActive(false);

    if (!mAlsaDeviceProxies.empty()) {
        if (mActiveOutputRoute == OutputRoute::HEADPHONE_HIFI) {
            StreamAlsa::shutdown();
            mRouter->disableOutputRoute();
        } else {
            mRouter->disableOutputRoute();
            StreamAlsa::shutdown();
        }
    } else if (mActiveOutputRoute != OutputRoute::NONE) {
        mRouter->disableOutputRoute();
    }
    mActiveOutputRoute = OutputRoute::NONE;
}

void M86Stream::resumeFromDirect() {
    if (mIsInput || mIsDirect) return;
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    if (!mPreemptedByDirect) return;

    LOG(INFO) << "Resuming primary output after direct_pcm release";
    mPreemptedByDirect = false;
    mRouteDirty.store(true, std::memory_order_release);
}

void M86Stream::releaseDirectPreemptionLocked() {
    if (!mIsDirect || !mDirectPreemptionHeld) return;
    mRouter->setDirectOutputActive(false);
    mDirectPreemptionHeld = false;
    if (mOnDirectLifecycle) {
        mOnDirectLifecycle(false);
    }
}

std::vector<alsa::DeviceProfile> M86Stream::getDeviceProfiles() {
    int pcmDevice = M86AudioRouter::kPrimaryPcmDevice;
    if (!mIsInput) {
        pcmDevice = pcmDeviceForOutputRoute(mActiveOutputRoute);
    }
    return {alsa::DeviceProfile{
            .card = M86AudioRouter::kAlsaCard,
            .device = pcmDevice,
            .direction = mIsInput ? PCM_IN : PCM_OUT,
            .isExternal = false,
    }};
}

::android::status_t M86Stream::start() {
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    return startLocked();
}

::android::status_t M86Stream::startLocked() {
    if (mIsInput) {
        InputRoute target;
        {
            std::lock_guard<std::mutex> guard(mRouteLock);
            target = mDesiredInputRoute;
            mRouteDirty.store(false, std::memory_order_release);
        }
        if (target == InputRoute::NONE) {
            target = InputRoute::MAIN_MIC;
        }
        if (!mAlsaDeviceProxies.empty() && target != mActiveInputRoute) {
            return reopenForRouteChangeLocked();
        }
        if (!mRouter->enableInputRoute(target)) {
            LOG(ERROR) << "Failed to enable input route " << toString(target);
            mActiveInputRoute = InputRoute::NONE;
            return ::android::NO_INIT;
        }
        mActiveInputRoute = target;
        ::android::status_t status = StreamAlsa::start();
        if (status != ::android::OK) {
            LOG(ERROR) << "Failed to open capture PCM hw:0,0 for route " << toString(target)
                       << ": " << status;
            mRouter->disableInputRoute();
            mActiveInputRoute = InputRoute::NONE;
        }
        return status;
    }

    if (mPreemptedByDirect) {
        // Direct PCM currently owns the DAC; remain quiescent until resumed.
        mActiveOutputRoute = OutputRoute::NONE;
        return ::android::OK;
    }

    OutputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredOutputRoute;
        mRouteDirty.store(false, std::memory_order_release);
    }
    if (target == OutputRoute::NONE) {
        target = defaultOutputRoute();
    }
    if (!mAlsaDeviceProxies.empty() && target != mActiveOutputRoute) {
        return reopenForRouteChangeLocked();
    }

    if (mIsDirect && !mDirectPreemptionHeld) {
        if (mOnDirectLifecycle) {
            mOnDirectLifecycle(true);
        }
        mDirectPreemptionHeld = true;
        mRouter->setDirectOutputActive(true);
    }

    mActiveOutputRoute = target;
    if (!mRouter->enableOutputRoute(target)) {
        LOG(ERROR) << "Failed to enable output route " << toString(target);
        mActiveOutputRoute = OutputRoute::NONE;
        releaseDirectPreemptionLocked();
        return ::android::NO_INIT;
    }

    ::android::status_t status = StreamAlsa::start();
    if (status != ::android::OK) {
        LOG(ERROR) << "Failed to open playback PCM hw:0," << pcmDeviceForOutputRoute(target)
                   << " for route " << toString(target) << " (direct=" << mIsDirect
                   << "): " << status;
        if (mIsDirect) {
            mRouter->setDirectHifiActive(false);
        } else {
            mRouter->setPrimaryHifiActive(false);
        }
        mRouter->disableOutputRoute();
        mActiveOutputRoute = OutputRoute::NONE;
        releaseDirectPreemptionLocked();
        return status;
    }

    const bool hifiActive = (target == OutputRoute::HEADPHONE_HIFI);
    if (mIsDirect) {
        mRouter->setDirectHifiActive(hifiActive);
    } else {
        mRouter->setPrimaryHifiActive(hifiActive);
    }
    LOG(INFO) << "Playback started on route " << toString(target) << " (hw:0,"
              << pcmDeviceForOutputRoute(target) << ", direct=" << mIsDirect
              << ", rate=" << mSampleRate << ")";
    return ::android::OK;
}

::android::status_t M86Stream::reopenForRouteChangeLocked() {
    if (mIsInput) {
        InputRoute target;
        {
            std::lock_guard<std::mutex> guard(mRouteLock);
            target = mDesiredInputRoute;
        }
        if (target == InputRoute::NONE) {
            target = InputRoute::MAIN_MIC;
        }
        if (target == mActiveInputRoute && !mAlsaDeviceProxies.empty()) {
            return ::android::OK;
        }

        const bool crossingPdmBoundary =
                (isPdmInputRoute(mActiveInputRoute) != isPdmInputRoute(target));
        if (!crossingPdmBoundary && !mAlsaDeviceProxies.empty()) {
            if (!mRouter->enableInputRoute(target)) {
                LOG(ERROR) << "Failed to switch input route to " << toString(target);
                return ::android::NO_INIT;
            }
            mActiveInputRoute = target;
            return ::android::OK;
        }

        // Crossing between built-in ES705 PDM capture and analog DHWPT headset mic requires
        // closing and reopening hw:0,0 so ES705 route and clocks reconfigure cleanly.
        LOG(INFO) << "Hot-switching capture across PDM/DHWPT boundary: "
                  << toString(mActiveInputRoute) << " -> " << toString(target);
        StreamAlsa::shutdown();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return startLocked();
    }

    if (mPreemptedByDirect) {
        return ::android::OK;
    }

    OutputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredOutputRoute;
    }
    if (target == OutputRoute::NONE) {
        target = defaultOutputRoute();
    }
    if (target == mActiveOutputRoute && !mAlsaDeviceProxies.empty()) {
        return ::android::OK;
    }

    const int oldPcm = pcmDeviceForOutputRoute(mActiveOutputRoute);
    const int newPcm = pcmDeviceForOutputRoute(target);
    const bool switchingPcm = (oldPcm != newPcm);

    LOG(INFO) << "Hot-switching playback route (direct=" << mIsDirect
              << "): " << toString(mActiveOutputRoute) << " -> " << toString(target)
              << " (switchingPcm=" << switchingPcm << ")";

    if (!switchingPcm && !mAlsaDeviceProxies.empty()) {
        if (!mRouter->enableOutputRoute(target)) {
            LOG(ERROR) << "Failed to switch output route to " << toString(target);
            return ::android::NO_INIT;
        }
        mActiveOutputRoute = target;
        return ::android::OK;
    }

    // Anti-pop close/reopen sequence when crossing between hw:0,0 and hw:0,1.
    if (mIsDirect) {
        mRouter->setDirectHifiActive(false);
    } else {
        mRouter->setPrimaryHifiActive(false);
    }
    if (mActiveOutputRoute == OutputRoute::HEADPHONE_HIFI) {
        // Closing hw:0,1 first lets es9018k2m_dai_shutdown mute & power down ES9018K2M cleanly.
        StreamAlsa::shutdown();
        mRouter->disableOutputRoute();
    } else {
        mRouter->disableOutputRoute();
        StreamAlsa::shutdown();
    }
    mActiveOutputRoute = OutputRoute::NONE;

    std::this_thread::sleep_for(kHifiSwitchSettleDelay);

    return startLocked();
}

::android::status_t M86Stream::transfer(void* buffer, size_t frameCount, size_t* actualFrameCount,
                                        int32_t* latencyMs) {
    bool preempted = false;
    {
        std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
        if (!mIsInput && mPreemptedByDirect) {
            preempted = true;
        } else {
            if (mRouteDirty.exchange(false, std::memory_order_acq_rel)) {
                if (::android::status_t status = reopenForRouteChangeLocked();
                    status != ::android::OK) {
                    *actualFrameCount = 0;
                    *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
                    return status;
                }
            }
            if (mAlsaDeviceProxies.empty()) {
                if (::android::status_t status = startLocked(); status != ::android::OK) {
                    *actualFrameCount = 0;
                    *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
                    return status;
                }
            }
            return StreamAlsa::transfer(buffer, frameCount, actualFrameCount, latencyMs);
        }
    }

    // Primary output is preempted by direct_pcm: pace silently outside mStreamIoLock so
    // AudioFlinger's MixerThread neither busy-loops nor errors out, and resumeFromDirect()
    // is never blocked.
    if (preempted) {
        const uint64_t rate = static_cast<uint64_t>(std::max(1, mSampleRate));
        const uint64_t durationUs = std::clamp<uint64_t>((frameCount * 1000000ULL) / rate, 1000ULL,
                                                         40000ULL);
        std::this_thread::sleep_for(std::chrono::microseconds(durationUs));
        *actualFrameCount = frameCount;
        *latencyMs = kPreemptedPrimaryLatencyMs;
        return ::android::OK;
    }
    return ::android::OK;
}

::android::status_t M86Stream::standby() {
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    if (mIsInput) {
        ::android::status_t status = StreamAlsa::standby();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return status;
    }

    if (mIsDirect) {
        mRouter->setDirectHifiActive(false);
        ::android::status_t status = StreamAlsa::standby();
        mRouter->disableOutputRoute();
        mActiveOutputRoute = OutputRoute::NONE;
        releaseDirectPreemptionLocked();
        return status;
    }

    mRouter->setPrimaryHifiActive(false);
    ::android::status_t status = StreamAlsa::standby();
    if (!mPreemptedByDirect) {
        mRouter->disableOutputRoute();
    }
    mActiveOutputRoute = OutputRoute::NONE;
    return status;
}

void M86Stream::shutdown() {
    std::lock_guard<std::mutex> ioGuard(mStreamIoLock);
    if (mIsInput) {
        StreamAlsa::shutdown();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return;
    }

    if (mIsDirect) {
        mRouter->setDirectHifiActive(false);
        StreamAlsa::shutdown();
        mRouter->disableOutputRoute();
        mActiveOutputRoute = OutputRoute::NONE;
        releaseDirectPreemptionLocked();
        return;
    }

    mRouter->setPrimaryHifiActive(false);
    StreamAlsa::shutdown();
    if (!mPreemptedByDirect) {
        mRouter->disableOutputRoute();
    }
    mActiveOutputRoute = OutputRoute::NONE;
}

M86StreamIn::M86StreamIn(StreamContext&& context, const SinkMetadata& sinkMetadata,
                         const std::vector<MicrophoneInfo>& microphones,
                         std::shared_ptr<M86AudioRouter> router)
    : StreamIn(std::move(context), microphones),
      M86Stream(&mContextInstance, sinkMetadata, std::move(router)) {}

M86StreamOut::M86StreamOut(StreamContext&& context, const SourceMetadata& sourceMetadata,
                           const std::optional<AudioOffloadInfo>& offloadInfo,
                           std::shared_ptr<M86AudioRouter> router, bool isDirect,
                           DirectLifecycleCallback onDirectLifecycle)
    : StreamOut(std::move(context), offloadInfo),
      M86Stream(&mContextInstance, sourceMetadata, router, isDirect, std::move(onDirectLifecycle)),
      mOutRouter(std::move(router)),
      mIsDirectOut(isDirect),
      mChannelCount(std::max<size_t>(1, getChannelCount(mContextInstance.getChannelLayout()))),
      mHwVolumes(mChannelCount, static_cast<float>(StreamOut::HW_VOLUME_MAX)) {
    if (mIsDirectOut) {
        // Reset router's cached direct HW volume to full scale for the new stream lifetime
        // without disturbing any currently active primary stream (mDirectOutputActive == false).
        const float maxVol = static_cast<float>(StreamOut::HW_VOLUME_MAX);
        mOutRouter->setDirectHwVolume(maxVol, maxVol);
    }
}

ndk::ScopedAStatus M86StreamOut::getHwVolume(std::vector<float>* _aidl_return) {
    if (!mIsDirectOut) {
        return StreamOut::getHwVolume(_aidl_return);
    }
    if (_aidl_return == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::lock_guard<std::mutex> guard(mHwVolumeLock);
    *_aidl_return = mHwVolumes;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86StreamOut::setHwVolume(const std::vector<float>& in_channelVolumes) {
    if (!mIsDirectOut) {
        return StreamOut::setHwVolume(in_channelVolumes);
    }
    if (in_channelVolumes.size() != mChannelCount) {
        LOG(ERROR) << __func__ << ": channel count mismatch (" << in_channelVolumes.size()
                   << " != " << mChannelCount << ")";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const float minVol = static_cast<float>(StreamOut::HW_VOLUME_MIN);
    const float maxVol = static_cast<float>(StreamOut::HW_VOLUME_MAX);
    for (float v : in_channelVolumes) {
        if (!std::isfinite(v) || v < minVol || v > maxVol) {
            LOG(ERROR) << __func__ << ": invalid volume " << v;
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }

    const float volL = in_channelVolumes[0];
    const float volR = in_channelVolumes.size() > 1 ? in_channelVolumes[1] : volL;
    {
        std::lock_guard<std::mutex> guard(mHwVolumeLock);
        mHwVolumes = in_channelVolumes;
    }
    mOutRouter->setDirectHwVolume(volL, volR);
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::audio::core::m86
