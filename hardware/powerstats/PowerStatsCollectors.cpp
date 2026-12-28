/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "PowerStatsCollectors.h"

#include <charconv>
#include <filesystem>
#include <limits>
#include <string>

#include <android-base/file.h>
#include <android-base/strings.h>

namespace aidl::android::hardware::power::stats::m86 {
namespace {

bool parseInt64(std::string_view token, int64_t* value) {
    if (token.empty()) return false;
    int64_t parsed = 0;
    auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), parsed);
    if (ec != std::errc{} || ptr != token.data() + token.size() || parsed < 0) {
        return false;
    }
    *value = parsed;
    return true;
}

bool readTrimmedInt64(const std::filesystem::path& path, int64_t* out) {
    std::string raw;
    if (!::android::base::ReadFileToString(path.string(), &raw, /*follow_symlinks=*/true)) {
        return false;
    }
    return parseInt64(::android::base::Trim(raw), out);
}

std::string formatFreqLabel(int64_t freqHz) {
    if (freqHz >= 1000000) {
        return std::to_string(freqHz / 1000000) + "MHz";
    }
    return std::to_string(freqHz) + "Hz";
}

}  // namespace

bool parseDevfreqTransStat(std::string_view content, std::vector<DevfreqStateRow>* rows) {
    if (rows == nullptr) return false;
    rows->clear();

    std::vector<int64_t> freqs;
    std::vector<std::vector<int64_t>> matrix;
    std::vector<int64_t> timesMs;

    size_t pos = 0;
    while (pos < content.size()) {
        size_t nl = content.find('\n', pos);
        if (nl == std::string_view::npos) nl = content.size();
        std::string line = ::android::base::Trim(std::string(content.substr(pos, nl - pos)));
        pos = nl + 1;

        if (line.empty()) continue;
        if (::android::base::StartsWith(line, "From")) continue;
        if (::android::base::StartsWith(line, "Total")) break;

        if (line[0] == ':') {
            continue;  // Header column list
        }

        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;

        std::string lhs = ::android::base::Trim(line.substr(0, colon));
        if (!lhs.empty() && lhs[0] == '*') {
            lhs = ::android::base::Trim(lhs.substr(1));
        }

        int64_t freqHz = 0;
        if (!parseInt64(lhs, &freqHz)) continue;

        auto rhsTokens = ::android::base::Tokenize(line.substr(colon + 1), " \t\r");
        if (rhsTokens.size() < 2) continue;

        std::vector<int64_t> nums;
        nums.reserve(rhsTokens.size());
        bool valid = true;
        for (const auto& tok : rhsTokens) {
            int64_t val = 0;
            if (!parseInt64(tok, &val)) {
                valid = false;
                break;
            }
            nums.push_back(val);
        }
        if (!valid) continue;

        int64_t timeMs = nums.back();
        nums.pop_back();
        freqs.push_back(freqHz);
        timesMs.push_back(timeMs);
        matrix.push_back(std::move(nums));
    }

    const size_t n = freqs.size();
    if (n == 0) return false;

    for (const auto& row : matrix) {
        if (row.size() != n) return false;
    }

    rows->resize(n);
    for (size_t i = 0; i < n; ++i) {
        int64_t entries = 0;
        for (size_t r = 0; r < n; ++r) {
            if (r == i) continue;
            entries += matrix[r][i];
        }
        (*rows)[i] = DevfreqStateRow{
                .name = formatFreqLabel(freqs[i]),
                .timeMs = timesMs[i],
                .entryCount = entries,
        };
    }

    return true;
}

bool readCpuClusterIdleStats(const std::string& sysfsCpuRoot, int firstCpu, int lastCpu,
                             std::vector<CpuIdleStateRow>* rows) {
    if (rows == nullptr || firstCpu < 0 || lastCpu < firstCpu) return false;
    rows->clear();

    struct Accum {
        std::string name;
        int64_t totalTimeUs = 0;
        int64_t totalUsage = 0;
        int samples = 0;
    };
    std::vector<Accum> accums;

    for (int cpu = firstCpu; cpu <= lastCpu; ++cpu) {
        const std::filesystem::path idleDir =
                std::filesystem::path(sysfsCpuRoot) / ("cpu" + std::to_string(cpu)) / "cpuidle";
        if (!std::filesystem::is_directory(idleDir)) continue;

        for (int state = 0; state < 16; ++state) {
            const std::filesystem::path stateDir = idleDir / ("state" + std::to_string(state));
            if (!std::filesystem::is_directory(stateDir)) break;

            int64_t timeUs = 0;
            int64_t usage = 0;
            if (!readTrimmedInt64(stateDir / "time", &timeUs) ||
                !readTrimmedInt64(stateDir / "usage", &usage)) {
                continue;
            }

            std::string name;
            if (::android::base::ReadFileToString((stateDir / "name").string(), &name, true)) {
                name = ::android::base::Trim(name);
            }
            if (name.empty()) {
                name = "state" + std::to_string(state);
            }

            if (static_cast<size_t>(state) >= accums.size()) {
                accums.resize(static_cast<size_t>(state) + 1);
            }
            auto& acc = accums[static_cast<size_t>(state)];
            if (acc.name.empty()) acc.name = name;
            acc.totalTimeUs += timeUs;
            acc.totalUsage += usage;
            acc.samples += 1;
        }
    }

    for (const auto& acc : accums) {
        if (acc.samples == 0) continue;
        rows->push_back(CpuIdleStateRow{
                .name = acc.name,
                .timeMs = (acc.totalTimeUs / acc.samples) / 1000,
                .entryCount = acc.totalUsage / acc.samples,
        });
    }

    return !rows->empty();
}

void MonotonicBatteryEnergyMeter::update(int64_t chargeCounterUah, int64_t voltageUv) {
    if (chargeCounterUah <= 0 || voltageUv <= 0) {
        return;
    }
    if (!mHasBaseline) {
        mPrevChargeUah = chargeCounterUah;
        mHasBaseline = true;
        return;
    }
    if (chargeCounterUah < mPrevChargeUah) {
        // 3600 / 1000000 == 9 / 2500: split into (q, r) for portable overflow-safe 64-bit math.
        const uint64_t deltaUah = static_cast<uint64_t>(mPrevChargeUah - chargeCounterUah);
        const uint64_t vUv = static_cast<uint64_t>(voltageUv);
        const uint64_t q = deltaUah / 2500ULL;
        const uint64_t r = deltaUah % 2500ULL;
        const uint64_t deltaUWs = q * 9ULL * vUv + (r * 9ULL * vUv) / 2500ULL;
        const uint64_t cur = static_cast<uint64_t>(mTotalEnergyUWs);
        const uint64_t maxVal = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
        mTotalEnergyUWs = (deltaUWs > maxVal - cur) ? std::numeric_limits<int64_t>::max()
                                                    : static_cast<int64_t>(cur + deltaUWs);
    }
    mPrevChargeUah = chargeCounterUah;
}

}  // namespace aidl::android::hardware::power::stats::m86
