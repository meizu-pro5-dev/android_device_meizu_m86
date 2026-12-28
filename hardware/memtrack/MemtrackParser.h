/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string_view>

namespace aidl::android::hardware::memtrack::m86 {

struct PanfrostMemTotals {
    int64_t privateBytes = 0;
    int64_t sharedBytes = 0;
    int64_t residentBytes = 0;
};

// Parses /sys/devices/platform/soc@0/14ac0000.gpu/panfrost_meminfo lines of:
//   "<pid> <private_bytes> <shared_bytes> <resident_bytes>"
// targetPid == 0 sums all valid rows (global GPU totals).
// targetPid > 0 sums all rows matching targetPid (handles multi-client PIDs).
bool parsePanfrostMeminfo(std::string_view content, int targetPid, PanfrostMemTotals* out);

}  // namespace aidl::android::hardware::memtrack::m86
