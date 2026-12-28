/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "PowerStats.h"

#include <algorithm>
#include <charconv>
#include <ctime>
#include <filesystem>

#include <android-base/file.h>
#include <android-base/strings.h>

namespace aidl::android::hardware::power::stats {
namespace {

constexpr const char* kCpuSysfsRoot = "/sys/devices/system/cpu";
constexpr const char* kSuspendSuccessPath = "/sys/power/suspend_stats/success";
constexpr const char* kGpuTransStatPath =
        "/sys/devices/platform/soc@0/14ac0000.gpu/devfreq/14ac0000.gpu/trans_stat";
constexpr const char* kMifTransStatPath =
        "/sys/devices/platform/bus-mif/devfreq/bus-mif/trans_stat";
constexpr const char* kIntTransStatPath =
        "/sys/devices/platform/bus-int/devfreq/bus-int/trans_stat";
constexpr const char* kBatteryChargePath =
        "/sys/class/power_supply/m86-bq27532/charge_counter";
constexpr const char* kBatteryVoltagePath =
        "/sys/class/power_supply/m86-bq27532/voltage_now";

enum EntityId : int32_t {
    kEntitySoc = 0,
    kEntityCpuLittle = 1,
    kEntityCpuBig = 2,
    kEntityGpu = 3,
    kEntityBusMif = 4,
    kEntityBusInt = 5,
};

constexpr int32_t kBatteryChannelId = 0;

int64_t getClockMs(clockid_t clk) {
    struct timespec ts {};
    if (clock_gettime(clk, &ts) != 0) return 0;
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
}

bool readSysfsInt64(const char* path, int64_t* out) {
    std::string raw;
    if (!::android::base::ReadFileToString(path, &raw, /*follow_symlinks=*/true)) {
        return false;
    }
    raw = ::android::base::Trim(raw);
    if (raw.empty()) return false;
    int64_t parsed = 0;
    auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), parsed);
    if (ec != std::errc{} || ptr != raw.data() + raw.size()) return false;
    *out = parsed;
    return true;
}

}  // namespace

PowerStats::PowerStats() {
    discoverEntities();
    if (std::filesystem::exists(kBatteryChargePath) &&
        std::filesystem::exists(kBatteryVoltagePath)) {
        mHasBatteryChannel = true;
        int64_t chargeUah = 0;
        int64_t voltageUv = 0;
        if (readSysfsInt64(kBatteryChargePath, &chargeUah) &&
            readSysfsInt64(kBatteryVoltagePath, &voltageUv)) {
            mBatteryMeter.update(chargeUah, voltageUv);
        }
    }
}

void PowerStats::discoverEntities() {
    auto addEntity = [this](EntityDesc desc) {
        mEntityIndex[desc.info.id] = mEntities.size();
        mEntities.push_back(std::move(desc));
    };

    // 0: SoC S2R sleep residency (CLOCK_BOOTTIME - CLOCK_MONOTONIC)
    addEntity(EntityDesc{
            .info = PowerEntity{
                    .id = kEntitySoc,
                    .name = "SoC",
                    .states = {State{.id = 0, .name = "S2R_Sleep"}},
            },
    });

    // 1: CPU_LITTLE_A53 (cpu0..3)
    std::vector<m86::CpuIdleStateRow> littleStates;
    if (m86::readCpuClusterIdleStats(kCpuSysfsRoot, 0, 3, &littleStates)) {
        EntityDesc desc;
        desc.info.id = kEntityCpuLittle;
        desc.info.name = "CPU_LITTLE_A53";
        desc.firstCpu = 0;
        desc.lastCpu = 3;
        for (size_t i = 0; i < littleStates.size(); ++i) {
            desc.info.states.push_back(
                    State{.id = static_cast<int32_t>(i), .name = littleStates[i].name});
        }
        addEntity(std::move(desc));
    }

    // 2: CPU_BIG_A57 (cpu4..7)
    std::vector<m86::CpuIdleStateRow> bigStates;
    if (m86::readCpuClusterIdleStats(kCpuSysfsRoot, 4, 7, &bigStates)) {
        EntityDesc desc;
        desc.info.id = kEntityCpuBig;
        desc.info.name = "CPU_BIG_A57";
        desc.firstCpu = 4;
        desc.lastCpu = 7;
        for (size_t i = 0; i < bigStates.size(); ++i) {
            desc.info.states.push_back(
                    State{.id = static_cast<int32_t>(i), .name = bigStates[i].name});
        }
        addEntity(std::move(desc));
    }

    auto tryAddDevfreq = [&](int32_t id, const char* name, const char* path) {
        std::string content;
        std::vector<m86::DevfreqStateRow> rows;
        if (!::android::base::ReadFileToString(path, &content, /*follow_symlinks=*/true)) return;
        if (!m86::parseDevfreqTransStat(content, &rows)) return;
        EntityDesc desc;
        desc.info.id = id;
        desc.info.name = name;
        desc.devfreqPath = path;
        for (size_t i = 0; i < rows.size(); ++i) {
            desc.info.states.push_back(
                    State{.id = static_cast<int32_t>(i), .name = rows[i].name});
        }
        addEntity(std::move(desc));
    };

    tryAddDevfreq(kEntityGpu, "GPU_Mali_T760", kGpuTransStatPath);
    tryAddDevfreq(kEntityBusMif, "Bus_MIF", kMifTransStatPath);
    tryAddDevfreq(kEntityBusInt, "Bus_INT", kIntTransStatPath);
}

bool PowerStats::collectEntityResidency(const EntityDesc& desc, StateResidencyResult* out) const {
    out->id = desc.info.id;
    out->stateResidencyData.clear();

    if (desc.info.id == kEntitySoc) {
        const int64_t boottimeMs = getClockMs(CLOCK_BOOTTIME);
        const int64_t monoMs = getClockMs(CLOCK_MONOTONIC);
        const int64_t sleepMs = std::max<int64_t>(0, boottimeMs - monoMs);
        int64_t entries = 0;
        (void)readSysfsInt64(kSuspendSuccessPath, &entries);
        out->stateResidencyData.push_back(StateResidency{
                .id = 0,
                .totalTimeInStateMs = sleepMs,
                .totalStateEntryCount = std::max<int64_t>(0, entries),
                .lastEntryTimestampMs = 0,
        });
        return true;
    }

    if (desc.firstCpu >= 0) {
        std::vector<m86::CpuIdleStateRow> rows;
        if (!m86::readCpuClusterIdleStats(kCpuSysfsRoot, desc.firstCpu, desc.lastCpu, &rows)) {
            return false;
        }
        const size_t count = std::min(rows.size(), desc.info.states.size());
        for (size_t i = 0; i < count; ++i) {
            out->stateResidencyData.push_back(StateResidency{
                    .id = desc.info.states[i].id,
                    .totalTimeInStateMs = rows[i].timeMs,
                    .totalStateEntryCount = rows[i].entryCount,
                    .lastEntryTimestampMs = 0,
            });
        }
        return true;
    }

    if (!desc.devfreqPath.empty()) {
        std::string content;
        std::vector<m86::DevfreqStateRow> rows;
        if (!::android::base::ReadFileToString(desc.devfreqPath, &content, /*follow_symlinks=*/true)) {
            return false;
        }
        if (!m86::parseDevfreqTransStat(content, &rows)) {
            return false;
        }
        const size_t count = std::min(rows.size(), desc.info.states.size());
        for (size_t i = 0; i < count; ++i) {
            out->stateResidencyData.push_back(StateResidency{
                    .id = desc.info.states[i].id,
                    .totalTimeInStateMs = rows[i].timeMs,
                    .totalStateEntryCount = rows[i].entryCount,
                    .lastEntryTimestampMs = 0,
            });
        }
        return true;
    }

    return false;
}

ndk::ScopedAStatus PowerStats::getPowerEntityInfo(std::vector<PowerEntity>* _aidl_return) {
    _aidl_return->clear();
    _aidl_return->reserve(mEntities.size());
    for (const auto& desc : mEntities) {
        _aidl_return->push_back(desc.info);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus PowerStats::getStateResidency(
        const std::vector<int32_t>& powerEntityIds,
        std::vector<StateResidencyResult>* _aidl_return) {
    _aidl_return->clear();

    if (powerEntityIds.empty()) {
        for (const auto& desc : mEntities) {
            StateResidencyResult res;
            if (collectEntityResidency(desc, &res)) {
                _aidl_return->push_back(std::move(res));
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    for (int32_t id : powerEntityIds) {
        if (mEntityIndex.find(id) == mEntityIndex.end()) {
            return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                    "invalid powerEntityId");
        }
    }
    for (int32_t id : powerEntityIds) {
        auto it = mEntityIndex.find(id);
        if (it == mEntityIndex.end()) continue;
        const auto& desc = mEntities[it->second];
        StateResidencyResult res;
        if (collectEntityResidency(desc, &res)) {
            _aidl_return->push_back(std::move(res));
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus PowerStats::getEnergyConsumerInfo(std::vector<EnergyConsumer>* _aidl_return) {
    _aidl_return->clear();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus PowerStats::getEnergyConsumed(
        const std::vector<int32_t>& energyConsumerIds,
        std::vector<EnergyConsumerResult>* _aidl_return) {
    _aidl_return->clear();
    if (!energyConsumerIds.empty()) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                "invalid energyConsumerId");
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus PowerStats::getEnergyMeterInfo(std::vector<Channel>* _aidl_return) {
    _aidl_return->clear();
    if (mHasBatteryChannel) {
        _aidl_return->push_back(Channel{
                .id = kBatteryChannelId,
                .name = "VBAT_BQ27532",
                .subsystem = "Battery",
        });
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus PowerStats::readEnergyMeter(const std::vector<int32_t>& channelIds,
                                               std::vector<EnergyMeasurement>* _aidl_return) {
    _aidl_return->clear();
    if (!mHasBatteryChannel) {
        if (!channelIds.empty()) {
            return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                    "invalid channelId");
        }
        return ndk::ScopedAStatus::ok();
    }

    for (int32_t id : channelIds) {
        if (id != kBatteryChannelId) {
            return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                    "invalid channelId");
        }
    }

    int64_t chargeUah = 0;
    int64_t voltageUv = 0;
    int64_t totalUWs = 0;
    {
        std::lock_guard<std::mutex> lock(mMeterLock);
        if (readSysfsInt64(kBatteryChargePath, &chargeUah) &&
            readSysfsInt64(kBatteryVoltagePath, &voltageUv)) {
            mBatteryMeter.update(chargeUah, voltageUv);
        }
        totalUWs = mBatteryMeter.totalEnergyUWs();
    }

    const int64_t nowMs = getClockMs(CLOCK_BOOTTIME);
    _aidl_return->push_back(EnergyMeasurement{
            .id = kBatteryChannelId,
            .timestampMs = nowMs,
            .durationMs = nowMs,
            .energyUWs = totalUWs,
    });
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::power::stats
