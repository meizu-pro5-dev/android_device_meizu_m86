/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.gatekeeper-service.m86"

#include "GatekeeperService.h"

#include <android-base/logging.h>
#include <endian.h>
#include <hardware/hw_auth_token.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace aidl::android::hardware::gatekeeper {

namespace {

using ::gatekeeper::DeleteAllUsersRequest;
using ::gatekeeper::DeleteAllUsersResponse;
using ::gatekeeper::DeleteUserRequest;
using ::gatekeeper::DeleteUserResponse;
using ::gatekeeper::EnrollRequest;
using ::gatekeeper::EnrollResponse;
using ::gatekeeper::ERROR_NONE;
using ::gatekeeper::ERROR_RETRY;
using ::gatekeeper::SizedBuffer;
using ::gatekeeper::VerifyRequest;
using ::gatekeeper::VerifyResponse;

SizedBuffer VecToSizedBuffer(const std::vector<uint8_t>& vec) {
    if (vec.empty() || vec.size() > std::numeric_limits<uint32_t>::max()) {
        return {};
    }
    auto* buf = new uint8_t[vec.size()];
    std::copy(vec.begin(), vec.end(), buf);
    return {buf, static_cast<uint32_t>(vec.size())};
}

bool IsAllZero(const uint8_t* data, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) {
        acc |= data[i];
    }
    return acc == 0;
}

bool SizedBufferToAidlHwToken(
        const SizedBuffer& buffer,
        android::hardware::security::keymint::HardwareAuthToken* aidl_token) {
    if (buffer.size() != sizeof(hw_auth_token_t)) {
        LOG(ERROR) << "Unexpected hw_auth_token_t size: " << buffer.size();
        return false;
    }

    hw_auth_token_t auth_token{};
    std::memcpy(&auth_token, buffer.Data<uint8_t>(), sizeof(auth_token));

    if (IsAllZero(auth_token.hmac, sizeof(auth_token.hmac))) {
        LOG(ERROR) << "Refusing to emit HardwareAuthToken with all-zero HMAC";
        return false;
    }

    aidl_token->challenge = static_cast<int64_t>(auth_token.challenge);
    aidl_token->userId = static_cast<int64_t>(auth_token.user_id);
    aidl_token->authenticatorId = static_cast<int64_t>(auth_token.authenticator_id);
    // authenticator_type and timestamp are stored in network byte order in hw_auth_token_t.
    aidl_token->authenticatorType =
            static_cast<android::hardware::security::keymint::HardwareAuthenticatorType>(
                    be32toh(auth_token.authenticator_type));
    aidl_token->timestamp.milliSeconds = static_cast<int64_t>(be64toh(auth_token.timestamp));
    aidl_token->mac.assign(std::begin(auth_token.hmac), std::end(auth_token.hmac));
    return true;
}

}  // namespace

M86GatekeeperService::M86GatekeeperService(::m86::gatekeeper::TeeGateKeeper& impl)
    : impl_(impl) {}

::ndk::ScopedAStatus M86GatekeeperService::enroll(
        int32_t uid, const std::vector<uint8_t>& currentPasswordHandle,
        const std::vector<uint8_t>& currentPassword,
        const std::vector<uint8_t>& desiredPassword, GatekeeperEnrollResponse* rsp) {
    if (rsp == nullptr || desiredPassword.empty()) {
        LOG(ERROR) << "enroll: invalid arguments (desiredPassword empty or null rsp)";
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    if (!currentPasswordHandle.empty() &&
        currentPasswordHandle.size() != sizeof(::gatekeeper::password_handle_t)) {
        LOG(ERROR) << "enroll: currentPasswordHandle has wrong length "
                   << currentPasswordHandle.size();
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    impl_.ResetTeeError();

    EnrollRequest request(static_cast<uint32_t>(uid), VecToSizedBuffer(currentPasswordHandle),
                          VecToSizedBuffer(desiredPassword), VecToSizedBuffer(currentPassword));
    EnrollResponse response;
    impl_.Enroll(request, &response);

    if (impl_.HadTeeError()) {
        LOG(ERROR) << "enroll: TrustZone error during Enroll";
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    if (response.error == ERROR_RETRY) {
        *rsp = {ERROR_RETRY_TIMEOUT, static_cast<int32_t>(response.retry_timeout), 0, {}};
        return ndk::ScopedAStatus::ok();
    }
    if (response.error != ERROR_NONE) {
        LOG(ERROR) << "enroll: GateKeeper::Enroll failed with error " << response.error;
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }
    if (response.enrolled_password_handle.size() != sizeof(::gatekeeper::password_handle_t)) {
        LOG(ERROR) << "enroll: unexpected handle size " << response.enrolled_password_handle.size();
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    ::gatekeeper::password_handle_t handle_copy{};
    std::memcpy(&handle_copy, response.enrolled_password_handle.Data<uint8_t>(),
                sizeof(handle_copy));
    if (IsAllZero(handle_copy.signature, sizeof(handle_copy.signature))) {
        LOG(ERROR) << "enroll: refusing all-zero password handle signature";
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    const uint8_t* raw = response.enrolled_password_handle.Data<uint8_t>();
    *rsp = {STATUS_OK,
            0,
            static_cast<int64_t>(handle_copy.user_id),
            std::vector<uint8_t>(raw, raw + response.enrolled_password_handle.size())};
    return ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus M86GatekeeperService::verify(
        int32_t uid, int64_t challenge, const std::vector<uint8_t>& enrolledPasswordHandle,
        const std::vector<uint8_t>& providedPassword, GatekeeperVerifyResponse* rsp) {
    if (rsp == nullptr ||
        enrolledPasswordHandle.size() != sizeof(::gatekeeper::password_handle_t)) {
        LOG(ERROR) << "verify: invalid enrolledPasswordHandle length "
                   << enrolledPasswordHandle.size();
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    impl_.ResetTeeError();

    VerifyRequest request(static_cast<uint32_t>(uid), static_cast<uint64_t>(challenge),
                          VecToSizedBuffer(enrolledPasswordHandle),
                          VecToSizedBuffer(providedPassword));
    VerifyResponse response;
    impl_.Verify(request, &response);

    if (impl_.HadTeeError()) {
        LOG(ERROR) << "verify: TrustZone error during Verify";
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    if (response.error == ERROR_RETRY) {
        *rsp = {ERROR_RETRY_TIMEOUT, static_cast<int32_t>(response.retry_timeout), {}};
        return ndk::ScopedAStatus::ok();
    }
    if (response.error != ERROR_NONE) {
        LOG(ERROR) << "verify: GateKeeper::Verify failed with error " << response.error;
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }

    GatekeeperVerifyResponse out{response.request_reenroll ? STATUS_REENROLL : STATUS_OK, 0, {}};
    if (!SizedBufferToAidlHwToken(response.auth_token, &out.hardwareAuthToken)) {
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
    }
    *rsp = std::move(out);
    return ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus M86GatekeeperService::deleteUser(int32_t uid) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeleteUserRequest request(static_cast<uint32_t>(uid));
    DeleteUserResponse response;
    impl_.DeleteUser(request, &response);
    if (response.error == ERROR_NONE) {
        return ndk::ScopedAStatus::ok();
    }
    if (response.error == ::gatekeeper::ERROR_NOT_IMPLEMENTED) {
        return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_NOT_IMPLEMENTED);
    }
    return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
}

::ndk::ScopedAStatus M86GatekeeperService::deleteAllUsers() {
    std::lock_guard<std::mutex> lock(mutex_);
    DeleteAllUsersRequest request;
    DeleteAllUsersResponse response;
    impl_.DeleteAllUsers(request, &response);
    if (response.error == ERROR_NONE) {
        return ndk::ScopedAStatus::ok();
    }
    if (response.error == ::gatekeeper::ERROR_NOT_IMPLEMENTED) {
        return ndk::ScopedAStatus::fromServiceSpecificError(IGatekeeper::ERROR_NOT_IMPLEMENTED);
    }
    return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_GENERAL_FAILURE);
}

}  // namespace aidl::android::hardware::gatekeeper
