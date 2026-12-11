/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include "Fingerprint.h"

#include <aidl/android/hardware/biometrics/common/CommonProps.h>
#include <aidl/android/hardware/biometrics/common/ComponentInfo.h>
#include <aidl/android/hardware/biometrics/common/SensorStrength.h>
#include <aidl/android/hardware/biometrics/fingerprint/FingerprintSensorType.h>
#include <aidl/android/hardware/biometrics/fingerprint/SensorLocation.h>
#include <aidl/android/hardware/biometrics/fingerprint/SensorLocationData.h>
#include <aidl/android/hardware/biometrics/fingerprint/SensorShape.h>
#include <aidl/android/hardware/biometrics/fingerprint/location/HomeButtonLocation.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <unistd.h>

#include <optional>
#include <vector>

namespace aidl::android::hardware::biometrics::fingerprint {

namespace {

constexpr int32_t kSensorId = 0;

}  // namespace

M86Fingerprint::M86Fingerprint() : engine_(std::make_unique<::m86::fp::FpcEngine>()) {}

ndk::ScopedAStatus M86Fingerprint::getSensorProps(std::vector<SensorProps>* out) {
    if (out == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    common::ComponentInfo hw_info;
    hw_info.componentId = "fingerprintSensor";
    hw_info.hardwareVersion = "FPC/FPC1150B/0x150b";
    hw_info.firmwareVersion = "fpc_android_sw23.0.0";
    hw_info.serialNumber = "";
    hw_info.softwareVersion = "";

    common::ComponentInfo sw_info;
    sw_info.componentId = "matchingAlgorithm";
    sw_info.hardwareVersion = "";
    sw_info.firmwareVersion = "";
    sw_info.serialNumber = "";
    sw_info.softwareVersion = "0401.tlbin";

    common::CommonProps common_props;
    common_props.sensorId = kSensorId;
    common_props.sensorStrength = common::SensorStrength::STRONG;
    common_props.maxEnrollmentsPerUser = ::m86::fp::FpcEngine::kMaxEnrollmentsPerUser;
    common_props.componentInfo = {hw_info, sw_info};

    SensorLocation loc;
    loc.displayId = 0;
    loc.sensorLocationX = 540;
    loc.sensorLocationY = 1920;
    loc.sensorRadius = 120;
    loc.display = "";
    loc.sensorShape = SensorShape::CIRCLE;
    loc.sensorLocationData =
            SensorLocationData::make<SensorLocationData::homeButtonLocation>(
                    location::HomeButtonLocation{});

    SensorProps props;
    props.commonProps = std::move(common_props);
    props.sensorType = FingerprintSensorType::HOME_BUTTON;
    props.sensorLocations = {std::move(loc)};
    props.supportsNavigationGestures = false;
    props.supportsDetectInteraction = false;
    props.halHandlesDisplayTouches = false;
    props.halControlsIllumination = false;
    props.touchDetectionParameters = std::nullopt;

    *out = {std::move(props)};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Fingerprint::createSession(int32_t sensor_id, int32_t user_id,
                                                 const std::shared_ptr<ISessionCallback>& cb,
                                                 std::shared_ptr<ISession>* out) {
    if (cb == nullptr || out == nullptr || sensor_id != kSensorId || user_id < 0) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> lock(session_mutex_);
    if (session_ != nullptr && !session_->isClosed()) {
        LOG(WARNING) << "createSession called while previous session still open; closing old";
        session_->close();
    }

    session_ = ndk::SharedRefBase::make<M86Session>(sensor_id, user_id, cb, engine_.get());
    session_->linkToDeath(cb->asBinder().get());
    *out = session_;

    LOG(INFO) << "Created Class 3 STRONG Fingerprint session: sensorId=" << sensor_id
              << " userId=" << user_id;
    return ndk::ScopedAStatus::ok();
}

binder_status_t M86Fingerprint::dump(int fd, const char** /*args*/, uint32_t /*num_args*/) {
    if (fd < 0) return STATUS_BAD_VALUE;
    ::android::base::WriteStringToFd(engine_->DumpStatus(), fd);
    fsync(fd);
    return STATUS_OK;
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
