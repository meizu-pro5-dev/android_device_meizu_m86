/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/data/BnRadioData.h>

#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace m86::radio {

class RadioData : public aidl_data::BnRadioData {
  public:
    explicit RadioData(int slotId) : slotId_(slotId) {}

    ::ndk::ScopedAStatus allocatePduSessionId(int32_t serial) override;
    ::ndk::ScopedAStatus cancelHandover(int32_t serial, int32_t callId) override;
    ::ndk::ScopedAStatus deactivateDataCall(int32_t serial, int32_t cid,
                                            aidl_data::DataRequestReason reason) override;
    ::ndk::ScopedAStatus getDataCallList(int32_t serial) override;
    ::ndk::ScopedAStatus getSlicingConfig(int32_t serial) override;
    ::ndk::ScopedAStatus releasePduSessionId(int32_t serial, int32_t id) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus setDataAllowed(int32_t serial, bool allow) override;
    ::ndk::ScopedAStatus setDataProfile(
            int32_t serial, const std::vector<aidl_data::DataProfileInfo>& profiles) override;
    ::ndk::ScopedAStatus setDataThrottling(int32_t serial,
                                           aidl_data::DataThrottlingAction dataThrottlingAction,
                                           int64_t completionDurationMillis) override;
    ::ndk::ScopedAStatus setInitialAttachApn(
            int32_t serial, const std::optional<aidl_data::DataProfileInfo>& dpInfo) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_data::IRadioDataResponse>& radioDataResponse,
            const std::shared_ptr<aidl_data::IRadioDataIndication>& radioDataIndication) override;
    ::ndk::ScopedAStatus setupDataCall(
            int32_t serial, aidl::android::hardware::radio::AccessNetwork accessNetwork,
            const aidl_data::DataProfileInfo& dataProfileInfo, bool roamingAllowed,
            aidl_data::DataRequestReason reason,
            const std::vector<aidl_data::LinkAddress>& addresses,
            const std::vector<std::string>& dnses, int32_t pduSessionId,
            const std::optional<aidl_data::SliceInfo>& sliceInfo,
            bool matchAllRuleAllowed) override;
    ::ndk::ScopedAStatus startHandover(int32_t serial, int32_t callId) override;
    ::ndk::ScopedAStatus startKeepalive(int32_t serial,
                                        const aidl_data::KeepaliveRequest& keepalive) override;
    ::ndk::ScopedAStatus stopKeepalive(int32_t serial, int32_t sessionHandle) override;
    ::ndk::ScopedAStatus setUserDataEnabled(int32_t serial, bool enabled) override;
    ::ndk::ScopedAStatus setUserDataRoamingEnabled(int32_t serial, bool enabled) override;
    ::ndk::ScopedAStatus notifyImsDataNetwork(int32_t serial,
                                              const aidl_data::ImsDataNetworkInfo& info) override;

  private:
    std::shared_ptr<aidl_data::IRadioDataResponse> GetResponse() const;
    AckFn MakeAck() const;

    const int slotId_;
    mutable std::mutex mu_;
    std::shared_ptr<aidl_data::IRadioDataResponse> resp_;
};

}  // namespace m86::radio
