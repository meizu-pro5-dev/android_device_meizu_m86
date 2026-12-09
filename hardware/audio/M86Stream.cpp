/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Stream"

#include "M86Stream.h"

#include <chrono>
#include <thread>

#include <android-base/logging.h>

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
}  // namespace

M86Stream::M86Stream(StreamContext* context, const Metadata& metadata,
                     std::shared_ptr<M86AudioRouter> router)
    : StreamAlsa(context, metadata, kAlsaReadWriteRetries), mRouter(std::move(router)) {}

M86Stream::~M86Stream() {
    cleanupWorker();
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
            const OutputRoute next = resolveOutputRoute(devices, mRouter->isHifiEnabled());
            if (next != mDesiredOutputRoute) {
                LOG(INFO) << "Output route change requested: " << toString(mDesiredOutputRoute)
                          << " -> " << toString(next);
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
    const OutputRoute next = resolveOutputRoute(mDesiredDevices, mRouter->isHifiEnabled());
    if (next != mDesiredOutputRoute) {
        LOG(INFO) << "Hi-Fi toggle route change: " << toString(mDesiredOutputRoute) << " -> "
                  << toString(next);
        mDesiredOutputRoute = next;
        mRouteDirty.store(true, std::memory_order_release);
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
        mActiveInputRoute = target;
        mRouter->enableInputRoute(target);
        ::android::status_t status = StreamAlsa::start();
        if (status != ::android::OK) {
            LOG(ERROR) << "Failed to open capture PCM hw:0,0: " << status;
            mRouter->disableInputRoute();
            mActiveInputRoute = InputRoute::NONE;
        }
        return status;
    }

    OutputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredOutputRoute;
        mRouteDirty.store(false, std::memory_order_release);
    }
    if (target == OutputRoute::NONE) {
        target = OutputRoute::SPEAKER;
    }
    if (!mAlsaDeviceProxies.empty() && target != mActiveOutputRoute) {
        return reopenForRouteChange();
    }
    mActiveOutputRoute = target;
    mRouter->enableOutputRoute(target);

    ::android::status_t status = StreamAlsa::start();
    if (status != ::android::OK) {
        LOG(ERROR) << "Failed to open playback PCM hw:0," << pcmDeviceForOutputRoute(target)
                   << " for route " << toString(target) << ": " << status;
        mRouter->setHifiActive(false);
        mRouter->disableOutputRoute();
        mActiveOutputRoute = OutputRoute::NONE;
        return status;
    }

    mRouter->setHifiActive(target == OutputRoute::HEADPHONE_HIFI);
    LOG(INFO) << "Playback started on route " << toString(target) << " (hw:0,"
              << pcmDeviceForOutputRoute(target) << ")";
    return ::android::OK;
}

::android::status_t M86Stream::reopenForRouteChange() {
    if (mIsInput) {
        InputRoute target;
        {
            std::lock_guard<std::mutex> guard(mRouteLock);
            target = mDesiredInputRoute;
        }
        if (target == mActiveInputRoute) {
            return ::android::OK;
        }
        // Capture stays on hw:0,0; simply switch WM8998 mic route cleanly.
        mRouter->enableInputRoute(target);
        mActiveInputRoute = target;
        return ::android::OK;
    }

    OutputRoute target;
    {
        std::lock_guard<std::mutex> guard(mRouteLock);
        target = mDesiredOutputRoute;
    }
    if (target == mActiveOutputRoute && !mAlsaDeviceProxies.empty()) {
        return ::android::OK;
    }

    const int oldPcm = pcmDeviceForOutputRoute(mActiveOutputRoute);
    const int newPcm = pcmDeviceForOutputRoute(target);
    const bool switchingPcm = (oldPcm != newPcm);

    LOG(INFO) << "Hot-switching playback route: " << toString(mActiveOutputRoute) << " -> "
              << toString(target) << " (switchingPcm=" << switchingPcm << ")";

    if (!switchingPcm && !mAlsaDeviceProxies.empty()) {
        // Same PCM (hw:0,0 -> hw:0,0, e.g. Speaker <-> Earpiece <-> WM8998 Headphone):
        // switch WM8998 mixer controls cleanly without tearing down PCM.
        mRouter->enableOutputRoute(target);
        mActiveOutputRoute = target;
        return ::android::OK;
    }

    // Anti-pop close/reopen sequence when crossing between hw:0,0 and hw:0,1.
    mRouter->setHifiActive(false);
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

    return start();
}

::android::status_t M86Stream::transfer(void* buffer, size_t frameCount, size_t* actualFrameCount,
                                        int32_t* latencyMs) {
    if (mRouteDirty.exchange(false, std::memory_order_acq_rel)) {
        if (::android::status_t status = reopenForRouteChange(); status != ::android::OK) {
            *actualFrameCount = 0;
            *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
            return status;
        }
    }
    if (mAlsaDeviceProxies.empty()) {
        if (::android::status_t status = start(); status != ::android::OK) {
            *actualFrameCount = 0;
            *latencyMs = StreamDescriptor::LATENCY_UNKNOWN;
            return status;
        }
    }
    return StreamAlsa::transfer(buffer, frameCount, actualFrameCount, latencyMs);
}

::android::status_t M86Stream::standby() {
    if (mIsInput) {
        ::android::status_t status = StreamAlsa::standby();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return status;
    }

    mRouter->setHifiActive(false);
    ::android::status_t status = StreamAlsa::standby();
    mRouter->disableOutputRoute();
    mActiveOutputRoute = OutputRoute::NONE;
    return status;
}

void M86Stream::shutdown() {
    if (mIsInput) {
        StreamAlsa::shutdown();
        mRouter->disableInputRoute();
        mActiveInputRoute = InputRoute::NONE;
        return;
    }

    mRouter->setHifiActive(false);
    StreamAlsa::shutdown();
    mRouter->disableOutputRoute();
    mActiveOutputRoute = OutputRoute::NONE;
}

M86StreamIn::M86StreamIn(StreamContext&& context, const SinkMetadata& sinkMetadata,
                         const std::vector<MicrophoneInfo>& microphones,
                         std::shared_ptr<M86AudioRouter> router)
    : StreamIn(std::move(context), microphones),
      M86Stream(&mContextInstance, sinkMetadata, std::move(router)) {}

M86StreamOut::M86StreamOut(StreamContext&& context, const SourceMetadata& sourceMetadata,
                           const std::optional<AudioOffloadInfo>& offloadInfo,
                           std::shared_ptr<M86AudioRouter> router)
    : StreamOut(std::move(context), offloadInfo),
      M86Stream(&mContextInstance, sourceMetadata, std::move(router)) {}

}  // namespace aidl::android::hardware::audio::core::m86
