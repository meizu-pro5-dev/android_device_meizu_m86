/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Oneshot CAP_NET_ADMIN helper for Meizu PRO 5 (m86 / Exynos 7420) rmnet0..7
 * RPS/RFS setup.
 *
 * Linux net/core/net-sysfs.c enforces capable(CAP_NET_ADMIN) on store_rps_map()
 * and store_rps_dev_flow_table_cnt(), which vendor_init lacks. Running as a
 * dedicated root+CAP_NET_ADMIN oneshot helper also tolerates -EPROBE_DEFER
 * races on modem_if/exynos-mipi-lli netdev registration.
 */

#define LOG_TAG "m86-net-tune"

#include <android-base/logging.h>
#include <android-base/unique_fd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

constexpr int kRmnetCount = 8;
constexpr int kMaxWaitAttempts = 100;  // 100 * 100 ms = 10 s bounded wait
constexpr auto kWaitStep = std::chrono::milliseconds(100);

// CPU1-3 (Cortex-A53 little cluster, excluding CPU0 where MIPI-LLI IRQ 136
// fires) keeps the 20nm Cortex-A57 big cluster asleep during idle keepalives
// and 20 ms VoLTE RTP packets while offloading RX softirq work off CPU0.
constexpr const char* kRmnetRpsCpus = "0e\n";
constexpr const char* kRmnetRpsFlowCnt = "4096\n";
constexpr const char* kGlobalRpsSockFlowEntries = "32768\n";
constexpr const char* kLastRmnetProbePath =
        "/sys/class/net/rmnet7/queues/rx-0/rps_flow_cnt";

bool WriteNode(const std::string& path, const char* value) {
    ::android::base::unique_fd fd(TEMP_FAILURE_RETRY(open(path.c_str(), O_WRONLY | O_CLOEXEC)));
    if (fd.get() < 0) {
        LOG(WARNING) << "open(" << path << ") failed: " << strerror(errno);
        return false;
    }

    const size_t len = strlen(value);
    const ssize_t n = TEMP_FAILURE_RETRY(write(fd.get(), value, len));
    if (n < 0 || static_cast<size_t>(n) != len) {
        LOG(WARNING) << "write(" << path << ") failed: " << strerror(errno);
        return false;
    }
    return true;
}

bool WaitForRmnetInterfaces() {
    for (int attempt = 0; attempt < kMaxWaitAttempts; ++attempt) {
        if (access(kLastRmnetProbePath, F_OK) == 0) {
            return true;
        }
        std::this_thread::sleep_for(kWaitStep);
    }
    LOG(WARNING) << kLastRmnetProbePath
                 << " did not appear within 10s; applying RPS/RFS to available rmnet interfaces";
    return false;
}

}  // namespace

int main(int, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger(::android::base::RADIO));

    WaitForRmnetInterfaces();

    // Ensure the global RFS flow table is initialized before per-queue flow
    // tables are configured (m86-net-tune runs in early-boot before init.m86.rc
    // on boot writes proc_net sysctls).
    WriteNode("/proc/sys/net/core/rps_sock_flow_entries", kGlobalRpsSockFlowEntries);

    int configured = 0;
    for (int i = 0; i < kRmnetCount; ++i) {
        const std::string base = "/sys/class/net/rmnet" + std::to_string(i) + "/queues/rx-0/";
        const bool okCpus = WriteNode(base + "rps_cpus", kRmnetRpsCpus);
        const bool okFlow = WriteNode(base + "rps_flow_cnt", kRmnetRpsFlowCnt);
        if (okCpus && okFlow) {
            ++configured;
        }
    }

    LOG(INFO) << "Configured RPS (0e) / RFS (4096) on " << configured << "/" << kRmnetCount
              << " rmnet interfaces";
    return 0;
}
