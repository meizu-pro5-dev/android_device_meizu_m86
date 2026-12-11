/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "M86CamDev"

#include "M86CameraDevice.h"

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

M86CameraDevice::M86CameraDevice(const CameraHwInfo& hwInfo, const std::string& deviceName,
                                 const std::shared_ptr<FlashController>& flash,
                                 TorchStatusCb torchStatusCb)
    : mHwInfo(hwInfo),
      mDeviceName(deviceName),
      mFlash(flash),
      mTorchStatusCb(std::move(torchStatusCb)),
      mCharacteristics(buildStaticCharacteristics(hwInfo, flash && flash->isAvailable())) {}

bool M86CameraDevice::isSessionActiveLocked() const {
    auto sp = mActiveSession.lock();
    return sp != nullptr && !sp->isClosed();
}

void M86CameraDevice::onSessionClosed() {
    if (hasFlash() && mTorchStatusCb) {
        mTorchStatusCb(mDeviceName, TorchModeStatus::AVAILABLE_OFF);
    }
}

ndk::ScopedAStatus M86CameraDevice::getCameraCharacteristics(CameraMetadata* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    mCharacteristics.toAidl(_aidl_return);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::getPhysicalCameraCharacteristics(const std::string&,
                                                                     CameraMetadata*) {
    return toAStatus(Status::ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus M86CameraDevice::getResourceCost(CameraResourceCost* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    // Rear and front share pd-cam0; keep resourceCost=100 so only one streams at a time.
    _aidl_return->resourceCost = 100;
    _aidl_return->conflictingDevices.clear();
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::isStreamCombinationSupported(
        const StreamConfiguration& in_streams, bool* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    Status s = M86CameraDeviceSession::validateStreamConfiguration(mHwInfo, in_streams);
    *_aidl_return = (s == Status::OK);
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::open(const std::shared_ptr<ICameraDeviceCallback>& in_callback,
                                         std::shared_ptr<ICameraDeviceSession>* _aidl_return) {
    if (!in_callback || !_aidl_return) {
        return toAStatus(Status::ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> lk(mLock);
    if (isSessionActiveLocked()) {
        ALOGW("Cam%d already open", mHwInfo.cameraId);
        return toAStatus(Status::CAMERA_IN_USE);
    }

    if (hasFlash()) {
        mFlash->setTorchMode(false);
        if (mTorchStatusCb) {
            mTorchStatusCb(mDeviceName, TorchModeStatus::NOT_AVAILABLE);
        }
    }

    auto session = ndk::SharedRefBase::make<M86CameraDeviceSession>(
            mHwInfo, mFlash, in_callback, [this]() { onSessionClosed(); });
    if (!session || !session->initOk()) {
        if (hasFlash() && mTorchStatusCb) {
            mTorchStatusCb(mDeviceName, TorchModeStatus::AVAILABLE_OFF);
        }
        return toAStatus(Status::INTERNAL_ERROR);
    }

    mActiveSession = session;
    *_aidl_return = session;
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::openInjectionSession(
        const std::shared_ptr<ICameraDeviceCallback>&,
        std::shared_ptr<ICameraInjectionSession>*) {
    return toAStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus M86CameraDevice::setTorchMode(bool in_on) {
    if (!hasFlash()) return toAStatus(Status::OPERATION_NOT_SUPPORTED);

    std::lock_guard<std::mutex> lk(mLock);
    if (isSessionActiveLocked()) {
        return toAStatus(Status::CAMERA_IN_USE);
    }
    if (!mFlash->setTorchMode(in_on)) {
        return toAStatus(Status::INTERNAL_ERROR);
    }
    if (mTorchStatusCb) {
        mTorchStatusCb(mDeviceName,
                       in_on ? TorchModeStatus::AVAILABLE_ON : TorchModeStatus::AVAILABLE_OFF);
    }
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::turnOnTorchWithStrengthLevel(int32_t in_torchStrength) {
    if (!hasFlash()) return toAStatus(Status::OPERATION_NOT_SUPPORTED);
    if (in_torchStrength < 1 || in_torchStrength > mFlash->getMaxTorchLevel()) {
        return toAStatus(Status::ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> lk(mLock);
    if (isSessionActiveLocked()) {
        return toAStatus(Status::CAMERA_IN_USE);
    }
    if (!mFlash->setTorchStrength(in_torchStrength)) {
        return toAStatus(Status::INTERNAL_ERROR);
    }
    if (mTorchStatusCb) {
        mTorchStatusCb(mDeviceName, TorchModeStatus::AVAILABLE_ON);
    }
    return toAStatus(Status::OK);
}

ndk::ScopedAStatus M86CameraDevice::getTorchStrengthLevel(int32_t* _aidl_return) {
    if (!_aidl_return) return toAStatus(Status::ILLEGAL_ARGUMENT);
    if (!hasFlash()) return toAStatus(Status::OPERATION_NOT_SUPPORTED);
    *_aidl_return = mFlash->getTorchStrength();
    return toAStatus(Status::OK);
}

}  // namespace m86::camera
