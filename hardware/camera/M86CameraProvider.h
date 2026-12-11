/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "FlashController.h"
#include "M86CameraDevice.h"
#include "V4L2Camera.h"

#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace m86::camera {

using aidl::android::hardware::camera::common::TorchModeStatus;
using aidl::android::hardware::camera::common::VendorTagSection;
using aidl::android::hardware::camera::device::ICameraDevice;
using aidl::android::hardware::camera::provider::BnCameraProvider;
using aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using aidl::android::hardware::camera::provider::ICameraProviderCallback;

class M86CameraProvider : public BnCameraProvider {
  public:
    M86CameraProvider();
    ~M86CameraProvider() override = default;

    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<ICameraProviderCallback>& in_callback) override;
    ndk::ScopedAStatus getVendorTags(std::vector<VendorTagSection>* _aidl_return) override;
    ndk::ScopedAStatus getCameraIdList(std::vector<std::string>* _aidl_return) override;
    ndk::ScopedAStatus getCameraDeviceInterface(
            const std::string& in_cameraDeviceName,
            std::shared_ptr<ICameraDevice>* _aidl_return) override;
    ndk::ScopedAStatus notifyDeviceStateChange(int64_t in_deviceState) override;
    ndk::ScopedAStatus getConcurrentCameraIds(
            std::vector<ConcurrentCameraIdCombination>* _aidl_return) override;
    ndk::ScopedAStatus isConcurrentStreamCombinationSupported(
            const std::vector<CameraIdAndStreamCombination>& in_configs,
            bool* _aidl_return) override;

  private:
    void notifyTorchStatus(const std::string& deviceName, TorchModeStatus status);

    std::shared_ptr<FlashController> mFlash;
    std::vector<std::string> mDeviceNames;
    std::map<std::string, std::shared_ptr<M86CameraDevice>> mDevices;

    std::mutex mCbLock;
    std::shared_ptr<ICameraProviderCallback> mCallback;
};

}  // namespace m86::camera
