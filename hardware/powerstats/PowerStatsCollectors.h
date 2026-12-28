/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aidl::android::hardware::power::stats::m86 {

struct DevfreqStateRow {
    std::string name;
    int64_t timeMs = 0;
    int64_t entryCount = 0;
};

struct CpuIdleStateRow {
    std::string name;
    int64_t timeMs = 0;
    int64_t entryCount = 0;
};

// Parses Linux devfreq trans_stat_show() output into per-frequency residency & entries.
// Column sums (r != c) yield entries into state c; the last column yields time in ms.
bool parseDevfreqTransStat(std::string_view content, std::vector<DevfreqStateRow>* rows);

// Reads cpuidle states under <sysfsCpuRoot>/cpu<c>/cpuidle/state<s>/{name,time,usage}
// for c in [firstCpu..lastCpu], averaging time (us -> ms) and usage across readable CPUs.
bool readCpuClusterIdleStats(const std::string& sysfsCpuRoot, int firstCpu, int lastCpu,
                             std::vector<CpuIdleStateRow>* rows);

// Monotonically accumulates discharged battery energy in microwatt-seconds (uWs)
// from (charge_counter_uAh, voltage_now_uV) samples; recharging never subtracts energy.
class MonotonicBatteryEnergyMeter {
  public:
    void update(int64_t chargeCounterUah, int64_t voltageUv);
    int64_t totalEnergyUWs() const { return mTotalEnergyUWs; }
    bool hasBaseline() const { return mHasBaseline; }

  private:
    bool mHasBaseline = false;
    int64_t mPrevChargeUah = 0;
    int64_t mTotalEnergyUWs = 0;
};

}  // namespace aidl::android::hardware::power::stats::m86
