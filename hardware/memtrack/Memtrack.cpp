/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Memtrack.h"

#include <string>
#include <utility>

#include <android-base/file.h>

#include "MemtrackParser.h"

namespace aidl::android::hardware::memtrack {

Memtrack::Memtrack(std::string meminfoPath) : mMeminfoPath(std::move(meminfoPath)) {}

ndk::ScopedAStatus Memtrack::getMemory(int pid, MemtrackType type,
                                       std::vector<MemtrackRecord>* _aidl_return) {
    _aidl_return->clear();

    if (pid < 0) {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                "pid must be >= 0");
    }

    if (type != MemtrackType::GL && type != MemtrackType::GRAPHICS) {
        return ndk::ScopedAStatus::ok();
    }

    // Per IMemtrack.aidl: PID 0 non-GL must report 0.
    if (pid == 0 && type == MemtrackType::GRAPHICS) {
        return ndk::ScopedAStatus::ok();
    }

    std::string content;
    if (!::android::base::ReadFileToString(mMeminfoPath, &content, /*follow_symlinks=*/true)) {
        return ndk::ScopedAStatus::ok();
    }

    m86::PanfrostMemTotals totals;
    if (!m86::parsePanfrostMeminfo(content, pid, &totals)) {
        return ndk::ScopedAStatus::ok();
    }

    if (type == MemtrackType::GL && totals.privateBytes > 0) {
        _aidl_return->push_back(MemtrackRecord{
                .flags = MemtrackRecord::FLAG_SMAPS_UNACCOUNTED | MemtrackRecord::FLAG_PRIVATE |
                         MemtrackRecord::FLAG_SYSTEM | MemtrackRecord::FLAG_NONSECURE,
                .sizeInBytes = totals.privateBytes,
        });
    } else if (type == MemtrackType::GRAPHICS && totals.sharedBytes > 0) {
        _aidl_return->push_back(MemtrackRecord{
                .flags = MemtrackRecord::FLAG_SMAPS_UNACCOUNTED | MemtrackRecord::FLAG_SHARED_PSS |
                         MemtrackRecord::FLAG_SYSTEM | MemtrackRecord::FLAG_NONSECURE,
                .sizeInBytes = totals.sharedBytes,
        });
    }

    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Memtrack::getGpuDeviceInfo(std::vector<DeviceInfo>* _aidl_return) {
    _aidl_return->clear();
    _aidl_return->push_back(DeviceInfo{.id = 0, .name = kGpuDeviceName});
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::memtrack
