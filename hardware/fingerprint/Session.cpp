/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.fingerprint-service.m86"

#include "Session.h"

#include <aidl/android/hardware/biometrics/fingerprint/Error.h>
#include <android-base/logging.h>

#include <algorithm>
#include <utility>

namespace aidl::android::hardware::biometrics::fingerprint {

namespace {

class M86CancellationSignal : public common::BnCancellationSignal {
  public:
    M86CancellationSignal(std::shared_ptr<std::atomic<bool>> flag, ::m86::fp::FpcEngine* engine)
        : flag_(std::move(flag)), engine_(engine) {}

    ndk::ScopedAStatus cancel() override {
        flag_->store(true, std::memory_order_release);
        engine_->CancelOperation(flag_);
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::shared_ptr<std::atomic<bool>> flag_;
    ::m86::fp::FpcEngine* engine_;
};

}  // namespace

M86Session::M86Session(int32_t sensor_id, int32_t user_id, std::shared_ptr<ISessionCallback> cb,
                       ::m86::fp::FpcEngine* engine)
    : sensor_id_(sensor_id),
      user_id_(user_id),
      cb_(std::move(cb)),
      engine_(engine),
      closed_(std::make_shared<std::atomic<bool>>(false)) {
    death_recipient_ = AIBinder_DeathRecipient_new(&M86Session::OnClientDied);
    AIBinder_DeathRecipient_setOnUnlinked(death_recipient_, &M86Session::OnClientUnlinked);
    LOG(INFO) << "M86Session opened (sensor=" << sensor_id_ << ", user=" << user_id_ << ")";
}

M86Session::~M86Session() {
    if (cb_ && death_recipient_ != nullptr && death_cookie_ != nullptr) {
        AIBinder_unlinkToDeath(cb_->asBinder().get(), death_recipient_, death_cookie_);
        death_cookie_ = nullptr;
    }
    if (death_recipient_ != nullptr) {
        AIBinder_DeathRecipient_delete(death_recipient_);
        death_recipient_ = nullptr;
    }
}

void M86Session::OnClientDied(void* cookie) {
    auto* weak = static_cast<std::weak_ptr<M86Session>*>(cookie);
    if (weak == nullptr) return;
    if (auto session = weak->lock(); session != nullptr && !session->isClosed()) {
        LOG(WARNING) << "FingerprintService client died; closing session";
        session->close();
    }
}

void M86Session::OnClientUnlinked(void* cookie) {
    delete static_cast<std::weak_ptr<M86Session>*>(cookie);
}

binder_status_t M86Session::linkToDeath(AIBinder* binder) {
    auto* cookie = new std::weak_ptr<M86Session>(ref<M86Session>());
    const binder_status_t status = AIBinder_linkToDeath(binder, death_recipient_, cookie);
    if (status != STATUS_OK) {
        delete cookie;
        return status;
    }
    death_cookie_ = cookie;
    return status;
}

void M86Session::TrackCancelFlag(const std::shared_ptr<std::atomic<bool>>& flag) {
    std::lock_guard<std::mutex> lock(op_mutex_);
    if (closed_->load(std::memory_order_acquire)) {
        flag->store(true, std::memory_order_release);
        return;
    }
    cancel_flags_.erase(
            std::remove_if(cancel_flags_.begin(), cancel_flags_.end(),
                           [](const std::weak_ptr<std::atomic<bool>>& w) { return w.expired(); }),
            cancel_flags_.end());
    cancel_flags_.push_back(flag);
}

ndk::ScopedAStatus M86Session::generateChallenge() {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, cb]() { engine->GenerateChallenge(uid, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::revokeChallenge(int64_t challenge) {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask(
            [engine = engine_, uid, challenge, cb]() { engine->RevokeChallenge(uid, challenge, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::enroll(const keymaster::HardwareAuthToken& hat,
                                      std::shared_ptr<common::ICancellationSignal>* out) {
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    TrackCancelFlag(cancel_flag);
    auto cb = cb_;
    auto closed = closed_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, hat, cancel_flag, closed, cb]() {
        if (closed->load(std::memory_order_acquire)) {
            cancel_flag->store(true, std::memory_order_release);
        }
        engine->Enroll(uid, hat, cancel_flag, cb);
    });
    *out = ndk::SharedRefBase::make<M86CancellationSignal>(cancel_flag, engine_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::authenticate(int64_t operation_id,
                                            std::shared_ptr<common::ICancellationSignal>* out) {
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    TrackCancelFlag(cancel_flag);
    auto cb = cb_;
    auto closed = closed_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, operation_id, cancel_flag, closed, cb]() {
        if (closed->load(std::memory_order_acquire)) {
            cancel_flag->store(true, std::memory_order_release);
        }
        engine->Authenticate(uid, operation_id, cancel_flag, cb);
    });
    *out = ndk::SharedRefBase::make<M86CancellationSignal>(cancel_flag, engine_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::detectInteraction(
        std::shared_ptr<common::ICancellationSignal>* out) {
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    TrackCancelFlag(cancel_flag);
    auto cb = cb_;
    auto closed = closed_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, cancel_flag, closed, cb]() {
        if (closed->load(std::memory_order_acquire)) {
            cancel_flag->store(true, std::memory_order_release);
        }
        engine->DetectInteraction(uid, cancel_flag, cb);
    });
    *out = ndk::SharedRefBase::make<M86CancellationSignal>(cancel_flag, engine_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::enumerateEnrollments() {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, cb]() { engine->EnumerateEnrollments(uid, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::removeEnrollments(const std::vector<int32_t>& enrollment_ids) {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, enrollment_ids, cb]() {
        engine->RemoveEnrollments(uid, enrollment_ids, cb);
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::getAuthenticatorId() {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, cb]() { engine->GetAuthenticatorId(uid, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::invalidateAuthenticatorId() {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask(
            [engine = engine_, uid, cb]() { engine->InvalidateAuthenticatorId(uid, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::resetLockout(const keymaster::HardwareAuthToken& hat) {
    auto cb = cb_;
    const int32_t uid = user_id_;
    engine_->EnqueueTask([engine = engine_, uid, hat, cb]() { engine->ResetLockout(uid, hat, cb); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::close() {
    if (closed_->exchange(true, std::memory_order_acq_rel)) {
        return ndk::ScopedAStatus::ok();
    }
    LOG(INFO) << "M86Session closing (sensor=" << sensor_id_ << ", user=" << user_id_ << ")";
    {
        std::lock_guard<std::mutex> lock(op_mutex_);
        for (const auto& weak_flag : cancel_flags_) {
            if (auto flag = weak_flag.lock()) {
                flag->store(true, std::memory_order_release);
            }
        }
        cancel_flags_.clear();
    }
    engine_->CancelSensor();
    auto cb = cb_;
    if (cb && death_recipient_ != nullptr && death_cookie_ != nullptr) {
        AIBinder_unlinkToDeath(cb->asBinder().get(), death_recipient_, death_cookie_);
        death_cookie_ = nullptr;
    }
    engine_->EnqueueTask([cb]() {
        if (cb) cb->onSessionClosed();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::onPointerDown(int32_t, int32_t, int32_t, float, float) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::onPointerUp(int32_t) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::onUiReady() {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86Session::authenticateWithContext(
        int64_t operation_id, const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return authenticate(operation_id, out);
}

ndk::ScopedAStatus M86Session::enrollWithContext(
        const keymaster::HardwareAuthToken& hat, const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return enroll(hat, out);
}

ndk::ScopedAStatus M86Session::detectInteractionWithContext(
        const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return detectInteraction(out);
}

ndk::ScopedAStatus M86Session::onPointerDownWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::onPointerUpWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::onContextChanged(const common::OperationContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::onPointerCancelWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus M86Session::setIgnoreDisplayTouches(bool) {
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::fingerprint
