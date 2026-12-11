/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86CamProvider"

#include "M86CameraProvider.h"

#include <aidl/android/hardware/camera/common/Status.h>
#include <log/log.h>

namespace m86::camera {

using aidl::android::hardware::camera::common::Status;

namespace {
inline ndk::ScopedAStatus toAStatus(Status s) {
    return s == Status::OK ? ndk::ScopedAStatus::ok()
                           : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}
}  // namespace

M86CameraProvider::M86CameraProvider() : mFlash(std::make_shared<FlashController>()) {
    auto cams = V4L2Camera::discoverCameras();
    for (const auto& hw : cams) {
        std::string devName = "device@1.1/internal/" + std::to_string(hw.cameraId);
        auto dev = ndk::SharedRefBase::make<M86CameraDevice>(
                hw, devName, mFlash,
                [this](const std::string& name, TorchModeStatus st) {
                    notifyTorchStatus(name, st);
                });
        mDeviceNames.push_back(devName);
        mDevices[devName] = dev;
        ALOGI("Registered %s (%s, flash=%d, af=%d)", devName.c_str(), hw.sensorName.c_str(),
              dev->hasFlash(), hw.hasAf);
    }
    ALOGI("M86CameraProvider initialized with %zu camera(s)", mDeviceNames.size());
}

void M86CameraProvider::notifyTorchStatus(const std::string& deviceName, TorchModeStatus status) {
    std::shared_ptr<ICameraProviderCallback> cb;
    {
        std::lock_guard<std::mutex> lk(mCbLock);
        cb = mCallback;
    }
    if (cb) {
        cb->torchModeStatusChange(deviceName, status);
    }
}

ndk::ScopedAStatus M86CameraProvider::setCallback(
        const std::shared_ptr<ICameraProviderCallback>& in_callback) {
    if (!in_callback) return toAStatus(Status::ILLEGAL_ARGUMENT);
    {
        std::lock_guard<std::mutex> lk(mCbLock);
        mCallback = in_callback;
    }
    for (const auto& kv : mDevices) {
        if (kv.second->hasFlash()) {
            in_callback->torchModeStatusChange(kv.first, TorchModeStatus::AVAILABLE_OFF);
        }
    }
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::getVendorTags(std::vector<VendorTagSection>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    _aidl_return->clear();
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::getCameraIdList(std::vector<std::string>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    *_aidl_return = mDeviceNames;
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::getCameraDeviceInterface(
        const std::string& in_cameraDeviceName, std::shared_ptr<ICameraDevice>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    auto it = mDevices.find(in_cameraDeviceName);
    if (it == mDevices.end()) {
        *_aidl_return = nullptr;
        return toAStatus(Status::ILLEGAL_ARGUMENT);
    }
    *_aidl_return = it->second;
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::notifyDeviceStateChange(int64_t) {
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::getConcurrentCameraIds(
        std::vector<ConcurrentCameraIdCombination>* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    _aidl_return->clear();
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraProvider::isConcurrentStreamCombinationSupported(
        const std::vector<CameraIdAndStreamCombination>&, bool* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    *_aidl_return = false;
    return toAStatus(Status::OK);
}

}  // namespace m86::camera
