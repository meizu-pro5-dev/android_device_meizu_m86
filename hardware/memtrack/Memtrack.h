/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <string>
#include <vector>

#include <aidl/android/hardware/memtrack/BnMemtrack.h>
#include <aidl/android/hardware/memtrack/DeviceInfo.h>
#include <aidl/android/hardware/memtrack/MemtrackRecord.h>
#include <aidl/android/hardware/memtrack/MemtrackType.h>

namespace aidl::android::hardware::memtrack {

class Memtrack : public BnMemtrack {
  public:
    static constexpr const char* kDefaultMeminfoPath =
            "/sys/devices/platform/soc@0/14ac0000.gpu/panfrost_meminfo";
    static constexpr const char* kGpuDeviceName = "14ac0000.gpu";

    explicit Memtrack(std::string meminfoPath = kDefaultMeminfoPath);

    ndk::ScopedAStatus getMemory(int pid, MemtrackType type,
                                 std::vector<MemtrackRecord>* _aidl_return) override;

    ndk::ScopedAStatus getGpuDeviceInfo(std::vector<DeviceInfo>* _aidl_return) override;

  private:
    std::string mMeminfoPath;
};

}  // namespace aidl::android::hardware::memtrack
