/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86CamSession"

#include "M86CameraDeviceSession.h"

#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/CameraBlobId.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamConfigurationMode.h>
#include <aidl/android/hardware/camera/device/StreamType.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <hardware/gralloc.h>
#include <log/log.h>
#include <sync/sync.h>
#include <time.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace m86::camera {

using aidl::android::hardware::camera::device::BufferStatus;
using aidl::android::hardware::camera::device::CameraBlob;
using aidl::android::hardware::camera::device::CameraBlobId;
using aidl::android::hardware::camera::device::CaptureResult;
using aidl::android::hardware::camera::device::ErrorCode;
using aidl::android::hardware::camera::device::ErrorMsg;
using aidl::android::hardware::camera::device::NotifyMsg;
using aidl::android::hardware::camera::device::ShutterMsg;
using aidl::android::hardware::camera::device::StreamBuffer;
using aidl::android::hardware::camera::device::StreamConfigurationMode;
using aidl::android::hardware::camera::device::StreamType;
using aidl::android::hardware::common::NativeHandle;
using aidl::android::hardware::graphics::common::BufferUsage;
using aidl::android::hardware::graphics::common::PixelFormat;
using android::GraphicBufferMapper;
using android::Rect;

namespace {

constexpr size_t kMetadataFmqSize = 1024 * 1024;  // 1 MiB

inline ndk::ScopedAStatus toAStatus(Status s) {
    return s == Status::OK ? ndk::ScopedAStatus::ok()
                           : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

int64_t monotonicNowNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

native_handle_t* makeTempNativeHandle(const NativeHandle& aidlHandle) {
    if (aidlHandle.fds.empty() && aidlHandle.ints.empty()) return nullptr;
    native_handle_t* h = native_handle_create(static_cast<int>(aidlHandle.fds.size()),
                                              static_cast<int>(aidlHandle.ints.size()));
    if (!h) return nullptr;
    for (size_t i = 0; i < aidlHandle.fds.size(); ++i) {
        h->data[i] = aidlHandle.fds[i].get();
    }
    for (size_t i = 0; i < aidlHandle.ints.size(); ++i) {
        h->data[aidlHandle.fds.size() + i] = aidlHandle.ints[i];
    }
    return h;
}

}  // namespace

M86CameraDeviceSession::M86CameraDeviceSession(
        const CameraHwInfo& hwInfo, const std::shared_ptr<FlashController>& flash,
        const std::shared_ptr<ICameraDeviceCallback>& callback, OnCloseCb onClose)
    : mHwInfo(hwInfo), mFlash(flash), mCallback(callback), mOnClose(std::move(onClose)) {
    mV4l2 = std::make_unique<V4L2Camera>(mHwInfo);
    if (!mV4l2->open()) {
        ALOGE("Cam%d: failed to open V4L2 camera pipeline", mHwInfo.cameraId);
        return;
    }

    mRequestFmq = std::make_unique<MetadataFmq>(kMetadataFmqSize, false);
    mResultFmq = std::make_unique<MetadataFmq>(kMetadataFmqSize, false);
    if (!mRequestFmq->isValid() || !mResultFmq->isValid()) {
        ALOGE("Cam%d: failed to create metadata FMQs", mHwInfo.cameraId);
        mV4l2->close();
        return;
    }

    mLastSettings = buildDefaultRequestSettings(mHwInfo, RequestTemplate::PREVIEW);
    mInitOk = true;
    ALOGI("Cam%d (%s): session opened", mHwInfo.cameraId, mHwInfo.sensorName.c_str());
}

M86CameraDeviceSession::~M86CameraDeviceSession() {
    close();
}

Status M86CameraDeviceSession::validateStreamConfiguration(const CameraHwInfo& hwInfo,
                                                           const StreamConfiguration& cfg) {
    if (cfg.operationMode != StreamConfigurationMode::NORMAL_MODE) {
        ALOGW("Cam%d: unsupported operationMode %d", hwInfo.cameraId,
              static_cast<int>(cfg.operationMode));
        return Status::ILLEGAL_ARGUMENT;
    }
    if (cfg.streams.empty()) {
        return Status::ILLEGAL_ARGUMENT;
    }

    int numProcessed = 0;
    int numStall = 0;
    for (const auto& s : cfg.streams) {
        if (s.streamType != StreamType::OUTPUT) {
            ALOGW("Cam%d: input streams not supported", hwInfo.cameraId);
            return Status::ILLEGAL_ARGUMENT;
        }
        int32_t fmt = static_cast<int32_t>(s.format);
        if (!isStreamFormatAndSizeSupported(hwInfo, fmt, s.width, s.height)) {
            ALOGW("Cam%d: unsupported stream fmt=0x%x %dx%d", hwInfo.cameraId, fmt, s.width,
                  s.height);
            return Status::ILLEGAL_ARGUMENT;
        }
        if (s.format == PixelFormat::BLOB) {
            numStall++;
        } else {
            numProcessed++;
        }
    }
    if (numProcessed > 3 || numStall > 1) {
        ALOGW("Cam%d: too many streams (processed=%d, stall=%d)", hwInfo.cameraId, numProcessed,
              numStall);
        return Status::ILLEGAL_ARGUMENT;
    }
    return Status::OK;
}

void M86CameraDeviceSession::stopWorkerAndStreamLocked() {
    mFlushing.store(true);
    mStopWorker.store(true);
    mQueueCv.notify_all();
    if (mWorkerThread.joinable()) {
        mWorkerThread.join();
    }
    // Fail any leftover requests if worker wasn't running
    {
        std::lock_guard<std::mutex> qlk(mQueueLock);
        while (!mPendingReqs.empty()) {
            auto r = std::move(mPendingReqs.front());
            mPendingReqs.pop_front();
            failRequest(r);
        }
    }
    mStopWorker.store(false);
    mFlushing.store(false);

    if (mV4l2) {
        mV4l2->stopStream();
    }
    if (mTorchActiveInSession && mFlash) {
        mFlash->setTorchMode(false);
        mTorchActiveInSession = false;
    }
}

ndk::ScopedAStatus M86CameraDeviceSession::close() {
    std::lock_guard<std::mutex> lk(mIfaceLock);
    if (mClosed.exchange(true)) {
        return toAStatus(Status::OK);
    }

    stopWorkerAndStreamLocked();
    if (mV4l2) {
        mV4l2->close();
    }
    {
        std::lock_guard<std::mutex> blk(mBufLock);
        freeAllBuffersLocked();
        mStreams.clear();
    }

    if (mOnClose) {
        auto cb = std::move(mOnClose);
        cb();
    }
    ALOGI("Cam%d: session closed", mHwInfo.cameraId);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::configureStreams(
        const StreamConfiguration& in_requestedConfiguration,
        std::vector<HalStream>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    _aidl_return->clear();

    std::lock_guard<std::mutex> lk(mIfaceLock);
    if (mClosed.load()) return toAStatus(Status::INTERNAL_ERROR);

    Status st = validateStreamConfiguration(mHwInfo, in_requestedConfiguration);
    if (st != Status::OK) return toAStatus(st);

    stopWorkerAndStreamLocked();

    // Update stream map & free buffers of removed streams
    {
        std::lock_guard<std::mutex> blk(mBufLock);
        std::unordered_map<int32_t, bool> keepIds;
        for (const auto& s : in_requestedConfiguration.streams) {
            keepIds[s.id] = true;
        }
        for (auto it = mStreams.begin(); it != mStreams.end();) {
            if (keepIds.find(it->first) == keepIds.end()) {
                freeStreamBuffersLocked(it->first);
                it = mStreams.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Choose optimal native V4L2 sensor resolution for this stream set
    int32_t maxW = 0, maxH = 0;
    for (const auto& s : in_requestedConfiguration.streams) {
        maxW = std::max(maxW, s.width);
        maxH = std::max(maxH, s.height);
    }

    uint32_t sensorW = mHwInfo.nativeWidth;
    uint32_t sensorH = mHwInfo.nativeHeight;
    if (!mHwInfo.isRear && maxW <= 1296 && maxH <= 972) {
        // OV5670 fast 2x2 binned 1296x972 mode when no >1296p stream is configured
        sensorW = 1296;
        sensorH = 972;
    }

    mIsp.reset();
    mAfLocked = false;
    if (!mV4l2->startStream(sensorW, sensorH)) {
        ALOGE("Cam%d: startStream(%ux%u) failed", mHwInfo.cameraId, sensorW, sensorH);
        return toAStatus(Status::INTERNAL_ERROR);
    }

    // Build HalStream responses & store configured streams
    std::vector<HalStream>& out = *_aidl_return;
    out.resize(in_requestedConfiguration.streams.size());
    {
        std::lock_guard<std::mutex> blk(mBufLock);
        for (size_t i = 0; i < in_requestedConfiguration.streams.size(); ++i) {
            const auto& reqS = in_requestedConfiguration.streams[i];
            HalStream& hs = out[i];
            hs.id = reqS.id;
            hs.overrideDataSpace = reqS.dataSpace;
            hs.consumerUsage = static_cast<BufferUsage>(0);
            hs.maxBuffers = 4;

            int64_t prodUsage = static_cast<int64_t>(BufferUsage::CPU_WRITE_OFTEN) |
                                static_cast<int64_t>(BufferUsage::CAMERA_OUTPUT);
            hs.producerUsage = static_cast<BufferUsage>(prodUsage);

            // Preserve IMPLEMENTATION_DEFINED so Exynos minigbm resolves it to linear NV12
            // without BO_USE_SCANOUT (required for SurfaceView / BLAST GPU composition).
            hs.overrideFormat = reqS.format;

            ConfiguredStream cs;
            cs.stream = reqS;
            cs.effectiveHalFormat = static_cast<int32_t>(hs.overrideFormat);
            cs.blobBufferSize = (reqS.bufferSize > 0) ? static_cast<size_t>(reqS.bufferSize)
                                                      : static_cast<size_t>(kJpegMaxSizeBytes);
            mStreams[reqS.id] = cs;
            ALOGI("Cam%d: configured stream id=%d %dx%d fmt=0x%x -> 0x%x (blobSz=%zu)",
                  mHwInfo.cameraId, reqS.id, reqS.width, reqS.height,
                  static_cast<int32_t>(reqS.format), cs.effectiveHalFormat, cs.blobBufferSize);
        }
    }

    mStopWorker.store(false);
    mFlushing.store(false);
    mWorkerThread = std::thread(&M86CameraDeviceSession::workerLoop, this);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::constructDefaultRequestSettings(
        RequestTemplate in_type, CameraMetadata* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    if (mClosed.load()) return toAStatus(Status::INTERNAL_ERROR);
    CameraMeta meta = buildDefaultRequestSettings(mHwInfo, in_type);
    meta.toAidl(_aidl_return);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::flush() {
    std::lock_guard<std::mutex> lk(mIfaceLock);
    if (mClosed.load()) return toAStatus(Status::INTERNAL_ERROR);

    mFlushing.store(true);
    mQueueCv.notify_all();
    {
        std::unique_lock<std::mutex> qlk(mQueueLock);
        mDrainCv.wait_for(qlk, std::chrono::milliseconds(900),
                          [&] { return mPendingReqs.empty() && !mWorkerBusy; });
    }
    mFlushing.store(false);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::getCaptureRequestMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    *_aidl_return = mRequestFmq->dupeDesc();
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::getCaptureResultMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    *_aidl_return = mResultFmq->dupeDesc();
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::isReconfigurationRequired(
        const CameraMetadata&, const CameraMetadata&, bool* _aidl_return) {
    if (_aidl_return) *_aidl_return = false;
    return toAStatus(Status::OK);
}

void M86CameraDeviceSession::removeBufferCachesLocked(
        const std::vector<BufferCache>& cachesToRemove) {
    auto& mapper = GraphicBufferMapper::get();
    for (const auto& c : cachesToRemove) {
        auto sit = mBufferCache.find(c.streamId);
        if (sit == mBufferCache.end()) continue;
        auto bit = sit->second.find(c.bufferId);
        if (bit != sit->second.end()) {
            if (bit->second) {
                mapper.freeBuffer(bit->second);
            }
            sit->second.erase(bit);
        }
    }
}

void M86CameraDeviceSession::freeStreamBuffersLocked(int32_t streamId) {
    auto sit = mBufferCache.find(streamId);
    if (sit == mBufferCache.end()) return;
    auto& mapper = GraphicBufferMapper::get();
    for (auto& kv : sit->second) {
        if (kv.second) {
            mapper.freeBuffer(kv.second);
        }
    }
    mBufferCache.erase(sit);
}

void M86CameraDeviceSession::freeAllBuffersLocked() {
    auto& mapper = GraphicBufferMapper::get();
    for (auto& skv : mBufferCache) {
        for (auto& bkv : skv.second) {
            if (bkv.second) {
                mapper.freeBuffer(bkv.second);
            }
        }
    }
    mBufferCache.clear();
}

buffer_handle_t M86CameraDeviceSession::getOrImportBufferLocked(
        int32_t streamId, int64_t bufferId, const NativeHandle& aidlHandle) {
    auto& streamMap = mBufferCache[streamId];
    auto it = streamMap.find(bufferId);
    if (it != streamMap.end() && it->second != nullptr) {
        return it->second;
    }

    native_handle_t* raw = makeTempNativeHandle(aidlHandle);
    if (!raw) {
        ALOGE("Cam%d: missing handle for uncached stream=%d bufId=%lld", mHwInfo.cameraId,
              streamId, static_cast<long long>(bufferId));
        return nullptr;
    }

    buffer_handle_t imported = nullptr;
    android::status_t rc = GraphicBufferMapper::get().importBufferNoValidate(raw, &imported);
    native_handle_delete(raw);
    if (rc != android::OK || !imported) {
        ALOGE("Cam%d: importBufferNoValidate failed rc=%d stream=%d", mHwInfo.cameraId, rc,
              streamId);
        return nullptr;
    }

    streamMap[bufferId] = imported;
    return imported;
}

ndk::ScopedAStatus M86CameraDeviceSession::processCaptureRequest(
        const std::vector<CaptureRequest>& in_requests,
        const std::vector<BufferCache>& in_cachesToRemove, int32_t* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    *_aidl_return = 0;

    if (mClosed.load()) return toAStatus(Status::INTERNAL_ERROR);

    {
        std::lock_guard<std::mutex> blk(mBufLock);
        removeBufferCachesLocked(in_cachesToRemove);
    }

    int32_t processed = 0;
    for (const auto& req : in_requests) {
        if (req.outputBuffers.empty()) {
            *_aidl_return = processed;
            return toAStatus(Status::ILLEGAL_ARGUMENT);
        }

        // Parse request settings from FMQ or inline metadata (keep sticky mLastSettings if empty)
        CameraMeta reqMeta;
        if (req.fmqSettingsSize > 0) {
            std::vector<uint8_t> rawBytes(static_cast<size_t>(req.fmqSettingsSize));
            if (!mRequestFmq->read(reinterpret_cast<int8_t*>(rawBytes.data()),
                                   static_cast<size_t>(req.fmqSettingsSize))) {
                ALOGE("Cam%d: failed to read %lld bytes from request FMQ", mHwInfo.cameraId,
                      static_cast<long long>(req.fmqSettingsSize));
                *_aidl_return = processed;
                return toAStatus(Status::INTERNAL_ERROR);
            }
            if (!reqMeta.fromBytes(rawBytes.data(), rawBytes.size())) {
                *_aidl_return = processed;
                return toAStatus(Status::ILLEGAL_ARGUMENT);
            }
            mLastSettings = reqMeta;
        } else if (!req.settings.metadata.empty()) {
            if (!reqMeta.fromAidl(req.settings)) {
                *_aidl_return = processed;
                return toAStatus(Status::ILLEGAL_ARGUMENT);
            }
            mLastSettings = reqMeta;
        } else {
            reqMeta = mLastSettings;
        }

        QueuedRequest qreq;
        qreq.frameNumber = req.frameNumber;
        qreq.settings = std::move(reqMeta);
        qreq.buffers.reserve(req.outputBuffers.size());

        {
            std::lock_guard<std::mutex> blk(mBufLock);
            for (const auto& ob : req.outputBuffers) {
                if (mStreams.find(ob.streamId) == mStreams.end()) {
                    ALOGE("Cam%d: unknown streamId %d", mHwInfo.cameraId, ob.streamId);
                    *_aidl_return = processed;
                    return toAStatus(Status::ILLEGAL_ARGUMENT);
                }
                buffer_handle_t h = getOrImportBufferLocked(ob.streamId, ob.bufferId, ob.buffer);
                if (!h) {
                    *_aidl_return = processed;
                    return toAStatus(Status::INTERNAL_ERROR);
                }
                int fenceFd = -1;
                if (!ob.acquireFence.fds.empty() && ob.acquireFence.fds[0].get() >= 0) {
                    fenceFd = ::dup(ob.acquireFence.fds[0].get());
                }
                qreq.buffers.push_back({ob.streamId, ob.bufferId, h, fenceFd});
            }
        }

        {
            std::lock_guard<std::mutex> qlk(mQueueLock);
            mPendingReqs.push_back(std::move(qreq));
        }
        mQueueCv.notify_one();
        processed++;
    }

    *_aidl_return = processed;
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::signalStreamFlush(const std::vector<int32_t>&,
                                                             int32_t) {
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDeviceSession::switchToOffline(
        const std::vector<int32_t>&, CameraOfflineSessionInfo*,
        std::shared_ptr<ICameraOfflineSession>* _aidl_return) {
    if (_aidl_return) *_aidl_return = nullptr;
    return toAStatus(Status::ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus M86CameraDeviceSession::repeatingRequestEnd(int32_t,
                                                               const std::vector<int32_t>&) {
    return toAStatus(Status::OK);
}

void M86CameraDeviceSession::workerLoop() {
    while (true) {
        QueuedRequest req;
        {
            std::unique_lock<std::mutex> qlk(mQueueLock);
            mQueueCv.wait(qlk, [&] { return !mPendingReqs.empty() || mStopWorker.load(); });
            if (mPendingReqs.empty() && mStopWorker.load()) {
                mDrainCv.notify_all();
                break;
            }
            req = std::move(mPendingReqs.front());
            mPendingReqs.pop_front();
            mWorkerBusy = true;
        }

        if (mFlushing.load() || mStopWorker.load()) {
            failRequest(req);
        } else {
            processOneRequest(req);
        }

        {
            std::lock_guard<std::mutex> qlk(mQueueLock);
            mWorkerBusy = false;
            if (mPendingReqs.empty()) {
                mDrainCv.notify_all();
            }
        }
    }
}

void M86CameraDeviceSession::failRequest(QueuedRequest& req) {
    for (auto& b : req.buffers) {
        if (b.acquireFenceFd >= 0) {
            ::close(b.acquireFenceFd);
            b.acquireFenceFd = -1;
        }
    }
    if (!mCallback) return;

    std::vector<NotifyMsg> msgs(1);
    msgs[0].set<NotifyMsg::Tag::error>(
            ErrorMsg{.frameNumber = req.frameNumber,
                     .errorStreamId = -1,
                     .errorCode = ErrorCode::ERROR_REQUEST});
    mCallback->notify(msgs);

    std::vector<CaptureResult> results(1);
    CaptureResult& res = results[0];
    res.frameNumber = req.frameNumber;
    res.fmqResultSize = 0;
    res.partialResult = 1;
    res.inputBuffer.streamId = -1;
    res.outputBuffers.resize(req.buffers.size());
    for (size_t i = 0; i < req.buffers.size(); ++i) {
        res.outputBuffers[i].streamId = req.buffers[i].streamId;
        res.outputBuffers[i].bufferId = req.buffers[i].bufferId;
        res.outputBuffers[i].status = BufferStatus::ERROR;
    }
    mCallback->processCaptureResult(results);
}

void M86CameraDeviceSession::processOneRequest(QueuedRequest& req) {
    // 1. Wait on all acquire fences
    for (auto& b : req.buffers) {
        if (b.acquireFenceFd >= 0) {
            sync_wait(b.acquireFenceFd, 1000);
            ::close(b.acquireFenceFd);
            b.acquireFenceFd = -1;
        }
    }

    // 2. Extract ISP / 3A / Flash / AF settings from request metadata
    IspSettings ispCfg;
    uint8_t ctrlMode = ANDROID_CONTROL_MODE_AUTO;
    uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
    uint8_t aeLock = ANDROID_CONTROL_AE_LOCK_OFF;
    uint8_t awbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    uint8_t awbLock = ANDROID_CONTROL_AWB_LOCK_OFF;
    uint8_t afMode = mHwInfo.hasAf ? ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE
                                   : ANDROID_CONTROL_AF_MODE_OFF;
    uint8_t afTrigger = ANDROID_CONTROL_AF_TRIGGER_IDLE;
    uint8_t flashMode = ANDROID_FLASH_MODE_OFF;
    uint8_t captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    float focusDistance = 0.0f;

    camera_metadata_ro_entry_t e;
    if (req.settings.find(ANDROID_CONTROL_MODE, &e) && e.count > 0) ctrlMode = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AE_MODE, &e) && e.count > 0) aeMode = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AE_LOCK, &e) && e.count > 0) aeLock = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AWB_MODE, &e) && e.count > 0) awbMode = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AWB_LOCK, &e) && e.count > 0) awbLock = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AF_MODE, &e) && e.count > 0) afMode = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_AF_TRIGGER, &e) && e.count > 0) afTrigger = e.data.u8[0];
    if (req.settings.find(ANDROID_FLASH_MODE, &e) && e.count > 0) flashMode = e.data.u8[0];
    if (req.settings.find(ANDROID_CONTROL_CAPTURE_INTENT, &e) && e.count > 0) {
        captureIntent = e.data.u8[0];
    }
    if (req.settings.find(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &e) && e.count > 0) {
        ispCfg.aeCompEv = static_cast<float>(e.data.i32[0]) / 3.0f;
    }
    if (req.settings.find(ANDROID_CONTROL_ZOOM_RATIO, &e) && e.count > 0) {
        ispCfg.zoomRatio = std::clamp(e.data.f[0], 1.0f, 4.0f);
    }
    if (req.settings.find(ANDROID_JPEG_QUALITY, &e) && e.count > 0) {
        ispCfg.jpegQuality = e.data.u8[0];
    }
    if (req.settings.find(ANDROID_JPEG_ORIENTATION, &e) && e.count > 0) {
        ispCfg.jpegOrientation = e.data.i32[0];
    }
    if (req.settings.find(ANDROID_LENS_FOCUS_DISTANCE, &e) && e.count > 0) {
        focusDistance = e.data.f[0];
    }

    ispCfg.aeEnabled = (ctrlMode != ANDROID_CONTROL_MODE_OFF) &&
                       (aeMode != ANDROID_CONTROL_AE_MODE_OFF) &&
                       (aeLock == ANDROID_CONTROL_AE_LOCK_OFF);
    ispCfg.awbEnabled = (ctrlMode != ANDROID_CONTROL_MODE_OFF) &&
                        (awbMode != ANDROID_CONTROL_AWB_MODE_OFF) &&
                        (awbLock == ANDROID_CONTROL_AWB_LOCK_OFF);

    // Apply IMX230 Hall VCM + VL6180 laser ToF AF control
    if (afTrigger == ANDROID_CONTROL_AF_TRIGGER_START) {
        mAfLocked = true;
    } else if (afTrigger == ANDROID_CONTROL_AF_TRIGGER_CANCEL ||
               afMode == ANDROID_CONTROL_AF_MODE_OFF) {
        mAfLocked = false;
    }
    if (mHwInfo.hasAf) {
        if (afMode == ANDROID_CONTROL_AF_MODE_OFF) {
            // Map diopters 0.0 (inf) .. 10.0 (macro) -> EEPROM range ~153..637
            int32_t pos = 153 + static_cast<int32_t>(std::clamp(focusDistance, 0.0f, 10.0f) * 48.4f);
            mV4l2->setAutoFocus(false, pos);
        } else {
            mV4l2->setAutoFocus(true);
        }
    }

    // Apply LM3644 in-session flash / torch control
    uint8_t flashState = (mHwInfo.hasFlash && mFlash && mFlash->isAvailable())
                                 ? ANDROID_FLASH_STATE_READY
                                 : ANDROID_FLASH_STATE_UNAVAILABLE;
    if (mHwInfo.hasFlash && mFlash && mFlash->isAvailable()) {
        if (flashMode == ANDROID_FLASH_MODE_TORCH) {
            if (!mTorchActiveInSession) {
                mFlash->setTorchMode(true);
                mTorchActiveInSession = true;
            }
            flashState = ANDROID_FLASH_STATE_FIRED;
        } else {
            if (mTorchActiveInSession) {
                mFlash->setTorchMode(false);
                mTorchActiveInSession = false;
            }
            bool wantStrobe = (flashMode == ANDROID_FLASH_MODE_SINGLE) ||
                              (aeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH &&
                               captureIntent == ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE);
            if (wantStrobe) {
                mFlash->triggerFlashStrobe();
                flashState = ANDROID_FLASH_STATE_FIRED;
            }
        }
    }

    // 3. Dequeue fresh RAW10 frame from FIMC-BNS
    RawFrame raw;
    if (!mV4l2->dequeueFrame(raw, 1500)) {
        ALOGE("Cam%d: dequeueFrame failed on frame %d", mHwInfo.cameraId, req.frameNumber);
        failRequest(req);
        return;
    }

    int64_t tsNs = (raw.timestampNs > 0) ? raw.timestampNs : monotonicNowNs();

    // 4. Emit ShutterMsg BEFORE returning any buffers or result metadata
    if (mCallback) {
        std::vector<NotifyMsg> msgs(1);
        msgs[0].set<NotifyMsg::Tag::shutter>(
                ShutterMsg{.frameNumber = req.frameNumber, .timestamp = tsNs});
        mCallback->notify(msgs);
    }

    // 5. Update AE/AWB stats & apply new exposure/gain for subsequent frames
    AeAwbResult aeRes = mIsp.updateStatsAndControl(
            raw, mHwInfo.bayer, ispCfg, mV4l2->getCurExposure(), mV4l2->getExposureMin(),
            mV4l2->getExposureMax(), mV4l2->getCurGain());
    if (ispCfg.aeEnabled) {
        mV4l2->setExposureAndGain(aeRes.nextExposureLines, aeRes.nextGainLinear);
    }

    // 6. Render each requested output buffer
    auto& mapper = GraphicBufferMapper::get();
    std::vector<StreamBuffer> outBufs(req.buffers.size());

    for (size_t i = 0; i < req.buffers.size(); ++i) {
        const auto& qb = req.buffers[i];
        outBufs[i].streamId = qb.streamId;
        outBufs[i].bufferId = qb.bufferId;
        outBufs[i].status = BufferStatus::ERROR;

        ConfiguredStream cs;
        {
            std::lock_guard<std::mutex> blk(mBufLock);
            auto it = mStreams.find(qb.streamId);
            if (it == mStreams.end()) continue;
            cs = it->second;
        }

        if (cs.effectiveHalFormat == HAL_PIXEL_FORMAT_BLOB) {
            void* ptr = nullptr;
            size_t blobSz = cs.blobBufferSize;
            if (blobSz <= sizeof(CameraBlob)) continue;

            android::status_t rc = mapper.lock(qb.handle, GRALLOC_USAGE_SW_WRITE_OFTEN,
                                               Rect(0, 0, static_cast<int32_t>(blobSz), 1), &ptr);
            if (rc == android::OK && ptr) {
                size_t maxJpeg = blobSz - sizeof(CameraBlob);
                size_t jpegBytes = mIsp.renderToJpeg(
                        raw, mHwInfo.bayer, ispCfg, static_cast<uint32_t>(cs.stream.width),
                        static_cast<uint32_t>(cs.stream.height), static_cast<uint8_t*>(ptr),
                        maxJpeg);
                if (jpegBytes > 0) {
                    CameraBlob blob{CameraBlobId::JPEG, static_cast<int32_t>(jpegBytes)};
                    std::memcpy(static_cast<uint8_t*>(ptr) + blobSz - sizeof(CameraBlob), &blob,
                                sizeof(CameraBlob));
                    outBufs[i].status = BufferStatus::OK;
                }
                mapper.unlock(qb.handle);
            } else {
                ALOGE("Cam%d: lock(BLOB, %zu) failed rc=%d", mHwInfo.cameraId, blobSz, rc);
            }
        } else {
            android_ycbcr ycbcr {};
            android::status_t rc = mapper.lockYCbCr(
                    qb.handle, GRALLOC_USAGE_SW_WRITE_OFTEN,
                    Rect(0, 0, cs.stream.width, cs.stream.height), &ycbcr);
            if (rc == android::OK && ycbcr.y && ycbcr.cb && ycbcr.cr) {
                mIsp.renderToYCbCr(raw, mHwInfo.bayer, ispCfg,
                                   static_cast<uint32_t>(cs.stream.width),
                                   static_cast<uint32_t>(cs.stream.height), ycbcr);
                outBufs[i].status = BufferStatus::OK;
                mapper.unlock(qb.handle);
            } else {
                ALOGE("Cam%d: lockYCbCr(%dx%d) failed rc=%d", mHwInfo.cameraId, cs.stream.width,
                      cs.stream.height, rc);
            }
        }
    }

    // 7. Requeue V4L2 buffer immediately
    mV4l2->requeueFrame(raw.bufferIndex);

    // 8. Build CaptureResult metadata & deliver to CameraService
    CameraMeta resMeta = req.settings;
    const uint8_t aeState = (aeLock == ANDROID_CONTROL_AE_LOCK_ON)
                                    ? ANDROID_CONTROL_AE_STATE_LOCKED
                                    : (aeRes.aeConverged ? ANDROID_CONTROL_AE_STATE_CONVERGED
                                                         : ANDROID_CONTROL_AE_STATE_SEARCHING);
    const uint8_t awbState = (awbLock == ANDROID_CONTROL_AWB_LOCK_ON)
                                     ? ANDROID_CONTROL_AWB_STATE_LOCKED
                                     : (aeRes.awbConverged ? ANDROID_CONTROL_AWB_STATE_CONVERGED
                                                           : ANDROID_CONTROL_AWB_STATE_SEARCHING);
    const uint8_t afState =
            !mHwInfo.hasAf || afMode == ANDROID_CONTROL_AF_MODE_OFF
                    ? ANDROID_CONTROL_AF_STATE_INACTIVE
                    : ((mAfLocked || afMode == ANDROID_CONTROL_AF_MODE_AUTO)
                               ? ANDROID_CONTROL_AF_STATE_FOCUSED_LOCKED
                               : ANDROID_CONTROL_AF_STATE_PASSIVE_FOCUSED);
    const uint8_t pipeDepth = 2;
    const uint8_t offByte = 0;

    resMeta.update(ANDROID_SENSOR_TIMESTAMP, &tsNs, 1);
    resMeta.update(ANDROID_CONTROL_AE_STATE, &aeState, 1);
    resMeta.update(ANDROID_CONTROL_AWB_STATE, &awbState, 1);
    resMeta.update(ANDROID_CONTROL_AF_STATE, &afState, 1);
    resMeta.update(ANDROID_FLASH_STATE, &flashState, 1);
    resMeta.update(ANDROID_REQUEST_PIPELINE_DEPTH, &pipeDepth, 1);
    resMeta.update(ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, &offByte, 1);
    resMeta.update(ANDROID_STATISTICS_SCENE_FLICKER, &offByte, 1);

    CameraMetadata aidlMeta;
    resMeta.toAidl(&aidlMeta);

    std::vector<CaptureResult> results(1);
    CaptureResult& result = results[0];
    result.frameNumber = req.frameNumber;
    result.partialResult = 1;
    result.inputBuffer.streamId = -1;
    result.outputBuffers = std::move(outBufs);

    if (mResultFmq && !aidlMeta.metadata.empty() &&
        mResultFmq->availableToWrite() >= aidlMeta.metadata.size() &&
        mResultFmq->write(reinterpret_cast<const int8_t*>(aidlMeta.metadata.data()),
                          aidlMeta.metadata.size())) {
        result.fmqResultSize = static_cast<int64_t>(aidlMeta.metadata.size());
    } else {
        result.fmqResultSize = 0;
        result.result = std::move(aidlMeta);
    }

    if (mCallback) {
        mCallback->processCaptureResult(results);
    }
}

}  // namespace m86::camera
