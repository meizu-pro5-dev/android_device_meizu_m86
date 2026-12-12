/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "FlashController.h"
#include "MetadataHelper.h"
#include "SoftIsp.h"
#include "V4L2Camera.h"

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <fmq/AidlMessageQueue.h>

#include <atomic>
#include <condition_variable>
#include <cutils/native_handle.h>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace m86::camera {

using aidl::android::hardware::camera::common::Status;
using aidl::android::hardware::camera::device::BnCameraDeviceSession;
using aidl::android::hardware::camera::device::BufferCache;
using aidl::android::hardware::camera::device::CameraMetadata;
using aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using aidl::android::hardware::camera::device::CaptureRequest;
using aidl::android::hardware::camera::device::HalStream;
using aidl::android::hardware::camera::device::ICameraDeviceCallback;
using aidl::android::hardware::camera::device::ICameraOfflineSession;
using aidl::android::hardware::camera::device::RequestTemplate;
using aidl::android::hardware::camera::device::Stream;
using aidl::android::hardware::camera::device::StreamConfiguration;
using aidl::android::hardware::common::fmq::MQDescriptor;
using aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using android::AidlMessageQueue;

class M86CameraDeviceSession : public BnCameraDeviceSession {
  public:
    using OnCloseCb = std::function<void()>;

    M86CameraDeviceSession(const CameraHwInfo& hwInfo,
                           const std::shared_ptr<FlashController>& flash,
                           const std::shared_ptr<ICameraDeviceCallback>& callback,
                           OnCloseCb onClose);
    ~M86CameraDeviceSession() override;

    bool initOk() const { return mInitOk; }
    bool isClosed() const { return mClosed.load(); }

    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus configureStreams(const StreamConfiguration& in_requestedConfiguration,
                                        std::vector<HalStream>* _aidl_return) override;
    ndk::ScopedAStatus constructDefaultRequestSettings(RequestTemplate in_type,
                                                       CameraMetadata* _aidl_return) override;
    ndk::ScopedAStatus flush() override;
    ndk::ScopedAStatus getCaptureRequestMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) override;
    ndk::ScopedAStatus getCaptureResultMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* _aidl_return) override;
    ndk::ScopedAStatus isReconfigurationRequired(const CameraMetadata& in_oldSessionParams,
                                                 const CameraMetadata& in_newSessionParams,
                                                 bool* _aidl_return) override;
    ndk::ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest>& in_requests,
                                             const std::vector<BufferCache>& in_cachesToRemove,
                                             int32_t* _aidl_return) override;
    ndk::ScopedAStatus signalStreamFlush(const std::vector<int32_t>& in_streamIds,
                                         int32_t in_streamConfigCounter) override;
    ndk::ScopedAStatus switchToOffline(
            const std::vector<int32_t>& in_streamsToKeep,
            CameraOfflineSessionInfo* out_offlineSessionInfo,
            std::shared_ptr<ICameraOfflineSession>* _aidl_return) override;
    ndk::ScopedAStatus repeatingRequestEnd(int32_t in_frameNumber,
                                           const std::vector<int32_t>& in_streamIds) override;

    static Status validateStreamConfiguration(const CameraHwInfo& hwInfo,
                                              const StreamConfiguration& cfg);

  private:
    struct QueuedBuffer {
        int32_t streamId = -1;
        int64_t bufferId = 0;
        buffer_handle_t handle = nullptr;
        int acquireFenceFd = -1;
    };

    struct QueuedRequest {
        int32_t frameNumber = 0;
        CameraMeta settings;
        std::vector<QueuedBuffer> buffers;
    };

    struct ConfiguredStream {
        Stream stream;
        int32_t effectiveHalFormat = 0;
        size_t blobBufferSize = 0;
    };

    using MetadataFmq = AidlMessageQueue<int8_t, SynchronizedReadWrite>;

    void workerLoop();
    void processOneRequest(QueuedRequest& req);
    void failRequest(QueuedRequest& req);
    void stopWorkerAndStreamLocked();
    void removeBufferCachesLocked(const std::vector<BufferCache>& cachesToRemove);
    void freeStreamBuffersLocked(int32_t streamId);
    void freeAllBuffersLocked();
    buffer_handle_t getOrImportBufferLocked(
            int32_t streamId, int64_t bufferId,
            const aidl::android::hardware::common::NativeHandle& aidlHandle);

    enum class AfPhase {
        IDLE,
        SWEEPING,
        REFINING,
        LOCKED,
    };

    CameraHwInfo mHwInfo;
    std::shared_ptr<FlashController> mFlash;
    std::shared_ptr<ICameraDeviceCallback> mCallback;
    OnCloseCb mOnClose;

    std::unique_ptr<V4L2Camera> mV4l2;
    SoftIsp mIsp;
    std::unique_ptr<MetadataFmq> mRequestFmq;
    std::unique_ptr<MetadataFmq> mResultFmq;

    bool mInitOk = false;
    std::atomic<bool> mClosed{false};
    std::atomic<bool> mFlushing{false};
    std::atomic<bool> mStopWorker{false};

    std::mutex mIfaceLock;
    std::mutex mBufLock;
    std::unordered_map<int32_t, ConfiguredStream> mStreams;
    std::unordered_map<int32_t, std::unordered_map<int64_t, buffer_handle_t>> mBufferCache;
    CameraMeta mLastSettings;
    bool mTorchActiveInSession = false;

    // Hybrid VL6180 ToF + CDAF tap-to-focus state machine
    AfPhase mAfPhase = AfPhase::IDLE;
    std::vector<int32_t> mAfSweepPositions;
    size_t mAfSweepIdx = 0;
    int32_t mAfSettleFrames = 0;
    int32_t mAfBestPos = 236;
    double mAfBestScore = -1.0;
    NormRect mAfActiveRoi;
    float mLastMeanLuma = 120.0f;

    std::mutex mQueueLock;
    std::condition_variable mQueueCv;
    std::condition_variable mDrainCv;
    std::deque<QueuedRequest> mPendingReqs;
    bool mWorkerBusy = false;
    std::thread mWorkerThread;
};

}  // namespace m86::camera
