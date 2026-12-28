/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <filesystem>
#include <fstream>
#include <vector>

#include <android-base/file.h>
#include <gtest/gtest.h>

#include "PowerStatsCollectors.h"

namespace aidl::android::hardware::power::stats::m86 {
namespace {

void writeTextFile(const std::filesystem::path& path, const char* content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path);
    ofs << content;
}

TEST(M86PowerStatsTest, ParseDevfreqTransStat) {
    constexpr const char* kSample =
            "     From  :   To\n"
            "           : 266000000 350000000 420000000   time(ms)\n"
            "*266000000:         0        10         2       50000\n"
            " 350000000:         8         0         5       12000\n"
            " 420000000:         3         4         0        3000\n"
            "Total transition : 32\n";

    std::vector<DevfreqStateRow> rows;
    ASSERT_TRUE(parseDevfreqTransStat(kSample, &rows));
    ASSERT_EQ(rows.size(), 3u);

    EXPECT_EQ(rows[0].name, "266MHz");
    EXPECT_EQ(rows[0].timeMs, 50000);
    EXPECT_EQ(rows[0].entryCount, 8 + 3);

    EXPECT_EQ(rows[1].name, "350MHz");
    EXPECT_EQ(rows[1].timeMs, 12000);
    EXPECT_EQ(rows[1].entryCount, 10 + 4);

    EXPECT_EQ(rows[2].name, "420MHz");
    EXPECT_EQ(rows[2].timeMs, 3000);
    EXPECT_EQ(rows[2].entryCount, 2 + 5);

    EXPECT_FALSE(parseDevfreqTransStat("Not Supported.\n", &rows));
}

TEST(M86PowerStatsTest, ReadCpuClusterIdleStats) {
    TemporaryDir tmp;
    const std::filesystem::path root(tmp.path);
    writeTextFile(root / "cpu0/cpuidle/state0/name", "WFI\n");
    writeTextFile(root / "cpu0/cpuidle/state0/time", "1000000\n");
    writeTextFile(root / "cpu0/cpuidle/state0/usage", "100\n");
    writeTextFile(root / "cpu0/cpuidle/state1/name", "C2\n");
    writeTextFile(root / "cpu0/cpuidle/state1/time", "4000000\n");
    writeTextFile(root / "cpu0/cpuidle/state1/usage", "50\n");

    writeTextFile(root / "cpu1/cpuidle/state0/name", "WFI\n");
    writeTextFile(root / "cpu1/cpuidle/state0/time", "3000000\n");
    writeTextFile(root / "cpu1/cpuidle/state0/usage", "300\n");
    writeTextFile(root / "cpu1/cpuidle/state1/name", "C2\n");
    writeTextFile(root / "cpu1/cpuidle/state1/time", "6000000\n");
    writeTextFile(root / "cpu1/cpuidle/state1/usage", "70\n");

    std::vector<CpuIdleStateRow> rows;
    ASSERT_TRUE(readCpuClusterIdleStats(tmp.path, 0, 3, &rows));
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].name, "WFI");
    EXPECT_EQ(rows[0].timeMs, 2000);
    EXPECT_EQ(rows[0].entryCount, 200);
    EXPECT_EQ(rows[1].name, "C2");
    EXPECT_EQ(rows[1].timeMs, 5000);
    EXPECT_EQ(rows[1].entryCount, 60);
}

TEST(M86PowerStatsTest, MonotonicBatteryEnergyMeterDischargeRechargeDischarge) {
    MonotonicBatteryEnergyMeter meter;
    // Baseline: 2,000,000 uAh @ 4.0 V
    meter.update(2000000, 4000000);
    EXPECT_TRUE(meter.hasBaseline());
    EXPECT_EQ(meter.totalEnergyUWs(), 0);

    // Discharge 10,000 uAh @ 4.0 V => 10000 * 4.0 * 3600 = 144,000,000 uWs
    meter.update(1990000, 4000000);
    EXPECT_EQ(meter.totalEnergyUWs(), 144000000LL);

    // Recharge +50,000 uAh => energy must stay monotonic
    meter.update(2040000, 4200000);
    EXPECT_EQ(meter.totalEnergyUWs(), 144000000LL);

    // Second discharge 5,000 uAh @ 3.8 V => 5000 * 3.8 * 3600 = 68,400,000 uWs
    meter.update(2035000, 3800000);
    EXPECT_EQ(meter.totalEnergyUWs(), 144000000LL + 68400000LL);
}

}  // namespace
}  // namespace aidl::android::hardware::power::stats::m86
