/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "AHAL_M86Primary"

#include "M86ModulePrimary.h"

#include <aidl/android/media/audio/common/Boolean.h>
#include <aidl/android/media/audio/common/Int.h>
#include <android-base/logging.h>

#include "core-impl/Telephony.h"

using aidl::android::hardware::audio::common::SinkMetadata;
using aidl::android::hardware::audio::common::SourceMetadata;
using aidl::android::media::audio::common::AudioDeviceDescription;
using aidl::android::media::audio::common::AudioOffloadInfo;
using aidl::android::media::audio::common::AudioPort;
using aidl::android::media::audio::common::AudioPortConfig;
using aidl::android::media::audio::common::AudioPortExt;
using aidl::android::media::audio::common::Boolean;
using aidl::android::media::audio::common::Int;
using aidl::android::media::audio::common::MicrophoneInfo;

namespace aidl::android::hardware::audio::core::m86 {

M86ModulePrimary::M86ModulePrimary(std::unique_ptr<Configuration>&& config,
                                   std::shared_ptr<M86AudioRouter> router)
    : Module(Type::DEFAULT, std::move(config)), mRouter(std::move(router)) {}

ndk::ScopedAStatus M86ModulePrimary::getTelephony(std::shared_ptr<ITelephony>* _aidl_return) {
    if (!mTelephony) {
        mTelephony = ndk::SharedRefBase::make<Telephony>();
    }
    *_aidl_return = mTelephony.getInstance();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86ModulePrimary::populateConnectedDevicePort(AudioPort* audioPort,
                                                                 int32_t nextPortId) {
    if (audioPort == nullptr || audioPort->ext.getTag() != AudioPortExt::device) {
        LOG(ERROR) << __func__ << ": not a device port";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const auto& devType = audioPort->ext.get<AudioPortExt::device>().device.type;
    if (devType.connection == AudioDeviceDescription::CONNECTION_ANALOG) {
        // 3.5mm wired headphone / headset / headset mic ports carry static profiles
        // declared on their template ports in audio_policy_configuration.xml.
        LOG(INFO) << __func__ << ": connected analog external device port id=" << nextPortId
                  << " type=" << toString(devType.type);
        return ndk::ScopedAStatus::ok();
    }
    return Module::populateConnectedDevicePort(audioPort, nextPortId);
}

ndk::ScopedAStatus M86ModulePrimary::createInputStream(
        StreamContext&& context, const SinkMetadata& sinkMetadata,
        const std::vector<MicrophoneInfo>& microphones, std::shared_ptr<StreamIn>* result) {
    return createStreamInstance<M86StreamIn>(result, std::move(context), sinkMetadata, microphones,
                                             mRouter);
}

ndk::ScopedAStatus M86ModulePrimary::createOutputStream(
        StreamContext&& context, const SourceMetadata& sourceMetadata,
        const std::optional<AudioOffloadInfo>& offloadInfo, std::shared_ptr<StreamOut>* result) {
    ndk::ScopedAStatus status = createStreamInstance<M86StreamOut>(
            result, std::move(context), sourceMetadata, offloadInfo, mRouter);
    if (status.isOk() && result != nullptr && *result != nullptr) {
        std::lock_guard<std::mutex> guard(mStreamLock);
        mActiveOutStream = std::static_pointer_cast<M86StreamOut>(*result);
    }
    return status;
}

int32_t M86ModulePrimary::getNominalLatencyMs(const AudioPortConfig& /*portConfig*/) {
    // Hardware ALSA direct I/O nominal latency (4 periods @ 48 kHz).
    return 20;
}

ndk::ScopedAStatus M86ModulePrimary::getVendorParameters(
        const std::vector<std::string>& in_ids, std::vector<VendorParameter>* _aidl_return) {
    std::vector<std::string> baseIds;
    for (const auto& id : in_ids) {
        if (id == M86AudioRouter::kVendorParamHifiEnabled) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Boolean{mRouter->isHifiEnabled()});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiGain) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Int{mRouter->isHifiHighGain() ? 1 : 0});
            _aidl_return->push_back(std::move(p));
        } else if (id == M86AudioRouter::kVendorParamHifiActive) {
            VendorParameter p{.id = id};
            p.ext.setParcelable(Boolean{mRouter->isHifiActive()});
            _aidl_return->push_back(std::move(p));
        } else {
            baseIds.push_back(id);
        }
    }
    if (!baseIds.empty()) {
        std::vector<VendorParameter> baseResult;
        ndk::ScopedAStatus status = Module::getVendorParameters(baseIds, &baseResult);
        if (!status.isOk()) {
            return status;
        }
        for (auto& p : baseResult) {
            _aidl_return->push_back(std::move(p));
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus M86ModulePrimary::setVendorParameters(
        const std::vector<VendorParameter>& in_parameters, bool in_async) {
    std::vector<VendorParameter> baseParams;
    for (const auto& param : in_parameters) {
        if (param.id == M86AudioRouter::kVendorParamHifiEnabled) {
            std::optional<Boolean> val;
            if (param.ext.getParcelable(&val) != STATUS_OK || !val.has_value()) {
                LOG(ERROR) << "Invalid Boolean payload for " << param.id;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            mRouter->setHifiEnabled(val->value);
            std::shared_ptr<M86StreamOut> outStream;
            {
                std::lock_guard<std::mutex> guard(mStreamLock);
                outStream = mActiveOutStream.lock();
            }
            if (outStream != nullptr) {
                outStream->notifyHifiConfigChanged();
            }
        } else if (param.id == M86AudioRouter::kVendorParamHifiGain) {
            std::optional<Int> val;
            if (param.ext.getParcelable(&val) != STATUS_OK || !val.has_value()) {
                LOG(ERROR) << "Invalid Int payload for " << param.id;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            if (val->value != 0 && val->value != 1) {
                LOG(ERROR) << "Out-of-range gain value for " << param.id << ": " << val->value;
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            mRouter->setHifiHighGain(val->value == 1);
        } else if (param.id == M86AudioRouter::kVendorParamHifiActive) {
            LOG(WARNING) << "Rejecting write to read-only parameter " << param.id;
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        } else {
            baseParams.push_back(param);
        }
    }
    if (!baseParams.empty()) {
        return Module::setVendorParameters(baseParams, in_async);
    }
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::audio::core::m86
