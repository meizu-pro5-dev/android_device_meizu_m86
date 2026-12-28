/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <aidl/android/hardware/power/stats/BnPowerStats.h>

#include "PowerStatsCollectors.h"

namespace aidl::android::hardware::power::stats {

class PowerStats : public BnPowerStats {
  public:
    PowerStats();

    ndk::ScopedAStatus getPowerEntityInfo(std::vector<PowerEntity>* _aidl_return) override;
    ndk::ScopedAStatus getStateResidency(const std::vector<int32_t>& powerEntityIds,
                                         std::vector<StateResidencyResult>* _aidl_return) override;
    ndk::ScopedAStatus getEnergyConsumerInfo(std::vector<EnergyConsumer>* _aidl_return) override;
    ndk::ScopedAStatus getEnergyConsumed(const std::vector<int32_t>& energyConsumerIds,
                                         std::vector<EnergyConsumerResult>* _aidl_return) override;
    ndk::ScopedAStatus getEnergyMeterInfo(std::vector<Channel>* _aidl_return) override;
    ndk::ScopedAStatus readEnergyMeter(const std::vector<int32_t>& channelIds,
                                       std::vector<EnergyMeasurement>* _aidl_return) override;

  private:
    struct EntityDesc {
        PowerEntity info;
        std::string devfreqPath;
        int firstCpu = -1;
        int lastCpu = -1;
    };

    void discoverEntities();
    bool collectEntityResidency(const EntityDesc& desc, StateResidencyResult* out) const;

    std::vector<EntityDesc> mEntities;
    std::unordered_map<int32_t, size_t> mEntityIndex;

    bool mHasBatteryChannel = false;
    mutable std::mutex mMeterLock;
    m86::MonotonicBatteryEnergyMeter mBatteryMeter;
};

}  // namespace aidl::android::hardware::power::stats
