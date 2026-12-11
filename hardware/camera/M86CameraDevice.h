/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "FlashController.h"
#include "M86CameraDeviceSession.h"
#include "MetadataHelper.h"
#include "V4L2Camera.h"

#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/common/TorchModeStatus.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace m86::camera {

using aidl::android::hardware::camera::common::CameraResourceCost;
using aidl::android::hardware::camera::common::TorchModeStatus;
using aidl::android::hardware::camera::device::BnCameraDevice;
using aidl::android::hardware::camera::device::CameraMetadata;
using aidl::android::hardware::camera::device::ICameraDeviceCallback;
using aidl::android::hardware::camera::device::ICameraDeviceSession;
using aidl::android::hardware::camera::device::ICameraInjectionSession;
using aidl::android::hardware::camera::device::StreamConfiguration;

class M86CameraDevice : public BnCameraDevice {
  public:
    using TorchStatusCb = std::function<void(const std::string&, TorchModeStatus)>;

    M86CameraDevice(const CameraHwInfo& hwInfo, const std::string& deviceName,
                    const std::shared_ptr<FlashController>& flash,
                    TorchStatusCb torchStatusCb);
    ~M86CameraDevice() override = default;

    const std::string& deviceName() const { return mDeviceName; }
    bool hasFlash() const { return mHwInfo.hasFlash && mFlash && mFlash->isAvailable(); }

    ndk::ScopedAStatus getCameraCharacteristics(CameraMetadata* _aidl_return) override;
    ndk::ScopedAStatus getPhysicalCameraCharacteristics(const std::string& in_physicalCameraId,
                                                        CameraMetadata* _aidl_return) override;
    ndk::ScopedAStatus getResourceCost(CameraResourceCost* _aidl_return) override;
    ndk::ScopedAStatus isStreamCombinationSupported(const StreamConfiguration& in_streams,
                                                    bool* _aidl_return) override;
    ndk::ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback>& in_callback,
                            std::shared_ptr<ICameraDeviceSession>* _aidl_return) override;
    ndk::ScopedAStatus openInjectionSession(
            const std::shared_ptr<ICameraDeviceCallback>& in_callback,
            std::shared_ptr<ICameraInjectionSession>* _aidl_return) override;
    ndk::ScopedAStatus setTorchMode(bool in_on) override;
    ndk::ScopedAStatus turnOnTorchWithStrengthLevel(int32_t in_torchStrength) override;
    ndk::ScopedAStatus getTorchStrengthLevel(int32_t* _aidl_return) override;

  private:
    bool isSessionActiveLocked() const;
    void onSessionClosed();

    CameraHwInfo mHwInfo;
    std::string mDeviceName;
    std::shared_ptr<FlashController> mFlash;
    TorchStatusCb mTorchStatusCb;
    CameraMeta mCharacteristics;

    mutable std::mutex mLock;
    std::weak_ptr<M86CameraDeviceSession> mActiveSession;
};

}  // namespace m86::camera
