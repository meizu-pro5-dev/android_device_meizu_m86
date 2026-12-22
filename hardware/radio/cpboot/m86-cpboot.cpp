/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Native Android 17 Shannon 333 (SS333) baseband boot & crash-recovery daemon
 * for Meizu PRO 5 (m86 / Exynos 7420).
 *
 * Reimplements the disassembly-verified Flyme 8 cbd / mainline pro5-cpboot
 * download protocol without root privileges or SELinux-forbidden paths:
 *   STATUS -> RESET (if != OFFLINE) -> SEC_CP_INIT(2) -> MODEM_ON -> BOOT_ON
 *   -> DL_START -> BOOT over /dev/spi_boot_link (IOCTL_MODEM_XMIT_BOOT)
 *   -> stages 0..5 over /dev/umts_boot0 (TOC, MAIN + CRC, NV_NORM, NV_PROT)
 *   -> BOOT_OFF -> BOOT_DONE -> STATE_MONITORING (poll crash recovery).
 */

#define LOG_TAG "m86-cpboot"

#include <android-base/properties.h>
#include <android-base/unique_fd.h>
#include <log/log.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

// Kernel drivers/misc/modem_v1/modem_prj.h ioctls
constexpr unsigned long kIoctlModemOn = _IO('o', 0x19);
constexpr unsigned long kIoctlModemOff = _IO('o', 0x20);
constexpr unsigned long kIoctlModemReset = _IO('o', 0x21);
constexpr unsigned long kIoctlModemBootOn = _IO('o', 0x22);
constexpr unsigned long kIoctlModemBootOff = _IO('o', 0x23);
constexpr unsigned long kIoctlModemBootDone = _IO('o', 0x24);
constexpr unsigned long kIoctlModemStatus = _IO('o', 0x27);
constexpr unsigned long kIoctlModemDlStart = _IO('o', 0x28);
constexpr unsigned long kIoctlModemXmitBoot = _IO('o', 0x40);
constexpr unsigned long kIoctlSecCpInit = _IO('o', 0x61);

// Kernel drivers/misc/modem_v1/modem_prj.h enum modem_state
enum ModemState : int {
    STATE_OFFLINE = 0,
    STATE_CRASH_RESET = 1,
    STATE_CRASH_EXIT = 2,
    STATE_BOOTING = 3,
    STATE_ONLINE = 4,
    STATE_NV_REBUILDING = 5,
    STATE_LOADER_DONE = 6,
    STATE_SIM_ATTACH = 7,
    STATE_SIM_DETACH = 8,
};

constexpr unsigned long kCpBootModeNormal = 2;
constexpr size_t kMaxBootloaderSize = 16384;  // SZ_16K in boot_device_spi.c
constexpr size_t kFrameMaxPayload = 0x8000;   // 32 KiB per stage frame
constexpr int kRespTimeoutMs = 50000;         // 50 s (matches cbd/pro5-cpboot)
constexpr int kMaxTocEntries = 8;
constexpr int kWaitDeviceTimeoutSec = 20;

// Matches kernel struct modem_firmware in drivers/misc/modem_v1/modem_prj.h
struct ModemFirmware {
    const char* binary;
    uint32_t size;
};

struct __attribute__((packed)) TocEntry {
    char name[12];
    uint32_t b_off;
    uint32_t m_off;
    uint32_t size;
    uint32_t crc;
    uint32_t count;
};
static_assert(sizeof(TocEntry) == 32, "TocEntry must be 32 bytes");

struct __attribute__((packed)) StageFrameHeader {
    uint16_t cmd;
    uint16_t len;  // payload_len + 8
    uint8_t reserved[8];
};
static_assert(sizeof(StageFrameHeader) == 12, "StageFrameHeader must be 12 bytes");

struct Config {
    std::string modem_bin = "/vendor/firmware/modem.bin";
    std::string nv_normal = "/mnt/vendor/efs/nv_data/nv_normal.bin";
    std::string nv_protected = "/mnt/vendor/efs/nv_data/nv_protected.bin";
    std::string boot_dev = "/dev/umts_boot0";
    std::string spi_dev = "/dev/spi_boot_link";
    bool oneshot = false;
};

volatile sig_atomic_t g_stop = 0;

void SignalHandler(int) {
    g_stop = 1;
}

const char* ModemStateName(int state) {
    switch (state) {
        case STATE_OFFLINE: return "OFFLINE";
        case STATE_CRASH_RESET: return "CRASH_RESET";
        case STATE_CRASH_EXIT: return "CRASH_EXIT";
        case STATE_BOOTING: return "BOOTING";
        case STATE_ONLINE: return "ONLINE";
        case STATE_NV_REBUILDING: return "NV_REBUILDING";
        case STATE_LOADER_DONE: return "LOADER_DONE";
        case STATE_SIM_ATTACH: return "SIM_ATTACH";
        case STATE_SIM_DETACH: return "SIM_DETACH";
        default: return "UNKNOWN";
    }
}

void SetModemStateProp(const char* value) {
    if (!android::base::SetProperty("vendor.m86.modem.state", value)) {
        ALOGW("Failed to set vendor.m86.modem.state=%s", value);
    }
}

bool WaitForPath(const std::string& path, int timeout_sec) {
    const int attempts = timeout_sec * 5;  // 200 ms per attempt
    for (int i = 0; i < attempts && !g_stop; ++i) {
        if (access(path.c_str(), R_OK) == 0) {
            return true;
        }
        usleep(200 * 1000);
    }
    return access(path.c_str(), R_OK) == 0;
}

bool ReadExactAt(int fd, off_t offset, void* dst, size_t len) {
    uint8_t* out = static_cast<uint8_t*>(dst);
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, out + done, len - done, offset + static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) continue;
            ALOGE("pread(offset=0x%llx, rem=%zu) failed: %s",
                  static_cast<unsigned long long>(offset + done), len - done, strerror(errno));
            return false;
        }
        if (n == 0) {
            ALOGE("Unexpected EOF at offset=0x%llx (got %zu/%zu bytes)",
                  static_cast<unsigned long long>(offset + done), done, len);
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool LoadNvImage(const std::string& path, size_t expected_size, std::vector<uint8_t>* out) {
    android::base::unique_fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (fd < 0) {
        ALOGE("Failed to open NV image %s: %s", path.c_str(), strerror(errno));
        return false;
    }

    struct stat st {};
    if (fstat(fd.get(), &st) != 0) {
        ALOGE("fstat(%s) failed: %s", path.c_str(), strerror(errno));
        return false;
    }

    const size_t file_size = st.st_size > 0 ? static_cast<size_t>(st.st_size) : 0;
    if (file_size == 0) {
        ALOGE("NV image %s is empty (expected %zu bytes)", path.c_str(), expected_size);
        return false;
    }

    // Never modify /mnt/vendor/efs on disk; pad short images with zeros in RAM only.
    out->assign(expected_size, 0);
    const size_t to_read = file_size < expected_size ? file_size : expected_size;
    if (file_size != expected_size) {
        ALOGW("NV image %s size %zu differs from TOC size %zu (reading %zu bytes)",
              path.c_str(), file_size, expected_size, to_read);
    }
    return ReadExactAt(fd.get(), 0, out->data(), to_read);
}

bool ParseToc(int fw_fd, size_t fw_size, std::unordered_map<std::string, TocEntry>* toc) {
    TocEntry entries[kMaxTocEntries] {};
    if (!ReadExactAt(fw_fd, 0, entries, sizeof(entries))) {
        ALOGE("Failed to read modem TOC header");
        return false;
    }

    toc->clear();
    for (int i = 0; i < kMaxTocEntries; ++i) {
        char name_buf[13] {};
        std::memcpy(name_buf, entries[i].name, 12);
        std::string name(name_buf);
        if (name.empty()) break;

        ALOGI("TOC[%d] %-8s b_off=0x%08x m_off=0x%08x size=0x%08x crc=0x%08x",
              i, name.c_str(), entries[i].b_off, entries[i].m_off,
              entries[i].size, entries[i].crc);
        (*toc)[name] = entries[i];
    }

    for (const char* req : {"TOC", "BOOT", "MAIN", "NV_NORM", "NV_PROT"}) {
        if (toc->find(req) == toc->end()) {
            ALOGE("modem.bin TOC missing required entry '%s'", req);
            return false;
        }
    }

    // Bounds-check entries read directly from modem.bin
    for (const char* bin_entry : {"TOC", "BOOT", "MAIN"}) {
        const TocEntry& e = toc->at(bin_entry);
        const uint64_t end = static_cast<uint64_t>(e.b_off) + static_cast<uint64_t>(e.size);
        if (e.size == 0 || end > fw_size) {
            ALOGE("TOC entry '%s' out of bounds (off=0x%x size=0x%x file=%zu)",
                  bin_entry, e.b_off, e.size, fw_size);
            return false;
        }
    }

    if (toc->at("BOOT").size > kMaxBootloaderSize) {
        ALOGE("TOC BOOT size 0x%x exceeds kernel limit %zu",
              toc->at("BOOT").size, kMaxBootloaderSize);
        return false;
    }
    if (toc->at("NV_NORM").size == 0 || toc->at("NV_PROT").size == 0) {
        ALOGE("TOC NV sizes must be non-zero");
        return false;
    }

    return true;
}

class BootLink {
  public:
    explicit BootLink(int fd) : fd_(fd) {}

    bool ExpectResp(uint32_t expected) {
        struct pollfd pfd {
            .fd = fd_,
            .events = POLLIN,
            .revents = 0,
        };
        int ret = 0;
        do {
            ret = poll(&pfd, 1, kRespTimeoutMs);
        } while (ret < 0 && errno == EINTR && !g_stop);

        if (ret <= 0) {
            ALOGE("poll() waiting for resp 0x%04x failed (ret=%d, errno=%d: %s)",
                  expected, ret, errno, strerror(errno));
            return false;
        }

        uint32_t got = 0;
        ssize_t n = 0;
        do {
            n = read(fd_, &got, sizeof(got));
        } while (n < 0 && errno == EINTR && !g_stop);

        if (n != static_cast<ssize_t>(sizeof(got))) {
            ALOGE("read() resp expected 0x%04x failed (n=%zd, errno=%d: %s)",
                  expected, n, errno, strerror(errno));
            return false;
        }
        if (got != expected) {
            ALOGE("Boot response mismatch: got 0x%08x != expected 0x%08x", got, expected);
            return false;
        }
        return true;
    }

    bool WritePacket(const void* buf, size_t len) {
        ssize_t n = 0;
        do {
            n = write(fd_, buf, len);
        } while (n < 0 && errno == EINTR && !g_stop);

        if (n != static_cast<ssize_t>(len)) {
            ALOGE("write(len=%zu) failed (n=%zd, errno=%d: %s)",
                  len, n, errno, strerror(errno));
            return false;
        }
        return true;
    }

    bool SendCmd(uint32_t word) {
        if (!WritePacket(&word, sizeof(word))) return false;
        const uint32_t expect = (word & 0x0FFFu) | 0xC000u;
        return ExpectResp(expect);
    }

    bool SendStageFromMemory(uint32_t stage, const uint8_t* data, size_t size,
                             bool send_crc, uint32_t crc) {
        if (!SendCmd(0xA100u | (stage << 4))) {
            ALOGE("Stage %u start failed", stage);
            return false;
        }

        std::vector<uint8_t> frame;
        frame.reserve(sizeof(StageFrameHeader) + kFrameMaxPayload);

        size_t sent = 0;
        while (sent < size) {
            const size_t chunk = (size - sent) > kFrameMaxPayload ? kFrameMaxPayload : (size - sent);
            frame.resize(sizeof(StageFrameHeader) + chunk);
            StageFrameHeader hdr {};
            hdr.cmd = static_cast<uint16_t>(0xA10Bu | (stage << 4));
            hdr.len = static_cast<uint16_t>(chunk + 8);
            std::memcpy(frame.data(), &hdr, sizeof(hdr));
            std::memcpy(frame.data() + sizeof(hdr), data + sent, chunk);

            if (!WritePacket(frame.data(), frame.size())) {
                ALOGE("Stage %u frame write failed at offset 0x%zx", stage, sent);
                return false;
            }
            if (!ExpectResp(0xC10Bu | (stage << 4))) {
                ALOGE("Stage %u frame ack failed at offset 0x%zx", stage, sent);
                return false;
            }
            sent += chunk;
        }

        ALOGI("Stage %u transferred 0x%zx bytes", stage, sent);

        if (send_crc) {
            const uint32_t crc_pkt[2] = {0xA301u, crc};
            if (!WritePacket(crc_pkt, sizeof(crc_pkt))) return false;
            if (!ExpectResp(0xC300u)) {
                ALOGE("Stage %u CRC check rejected by CP (crc=0x%08x)", stage, crc);
                return false;
            }
            ALOGI("Stage %u CRC 0x%08x verified by CP", stage, crc);
        }

        if (!SendCmd(0xA10Du | (stage << 4))) {
            ALOGE("Stage %u finish failed", stage);
            return false;
        }
        return true;
    }

    bool SendStageFromFile(uint32_t stage, int src_fd, off_t offset, size_t size,
                           bool send_crc, uint32_t crc) {
        if (!SendCmd(0xA100u | (stage << 4))) {
            ALOGE("Stage %u start failed", stage);
            return false;
        }

        std::vector<uint8_t> frame(sizeof(StageFrameHeader) + kFrameMaxPayload);
        size_t sent = 0;
        while (sent < size) {
            const size_t chunk = (size - sent) > kFrameMaxPayload ? kFrameMaxPayload : (size - sent);
            StageFrameHeader hdr {};
            hdr.cmd = static_cast<uint16_t>(0xA10Bu | (stage << 4));
            hdr.len = static_cast<uint16_t>(chunk + 8);
            std::memcpy(frame.data(), &hdr, sizeof(hdr));
            if (!ReadExactAt(src_fd, offset + static_cast<off_t>(sent),
                             frame.data() + sizeof(hdr), chunk)) {
                ALOGE("Stage %u read failed at offset 0x%zx", stage, sent);
                return false;
            }
            if (!WritePacket(frame.data(), sizeof(hdr) + chunk)) {
                ALOGE("Stage %u frame write failed at offset 0x%zx", stage, sent);
                return false;
            }
            if (!ExpectResp(0xC10Bu | (stage << 4))) {
                ALOGE("Stage %u frame ack failed at offset 0x%zx", stage, sent);
                return false;
            }
            sent += chunk;
        }

        ALOGI("Stage %u transferred 0x%zx bytes", stage, sent);

        if (send_crc) {
            const uint32_t crc_pkt[2] = {0xA301u, crc};
            if (!WritePacket(crc_pkt, sizeof(crc_pkt))) return false;
            if (!ExpectResp(0xC300u)) {
                ALOGE("Stage %u CRC check rejected by CP (crc=0x%08x)", stage, crc);
                return false;
            }
            ALOGI("Stage %u CRC 0x%08x verified by CP", stage, crc);
        }

        if (!SendCmd(0xA10Du | (stage << 4))) {
            ALOGE("Stage %u finish failed", stage);
            return false;
        }
        return true;
    }

  private:
    int fd_;
};

int DoIoctl(int fd, unsigned long req, unsigned long arg, const char* name) {
    const int ret = ioctl(fd, req, arg);
    if (ret < 0) {
        ALOGE("ioctl(%s / 0x%lx) failed: %s (errno=%d)", name, req, strerror(errno), errno);
    } else {
        ALOGI("ioctl(%s) -> %d", name, ret);
    }
    return ret;
}

bool BootModem(const Config& cfg, int boot_fd) {
    SetModemStateProp("booting");

    android::base::unique_fd fw_fd(open(cfg.modem_bin.c_str(), O_RDONLY | O_CLOEXEC));
    if (fw_fd < 0) {
        ALOGE("Failed to open modem image %s: %s", cfg.modem_bin.c_str(), strerror(errno));
        return false;
    }

    struct stat fw_st {};
    if (fstat(fw_fd.get(), &fw_st) != 0 || fw_st.st_size <= 0) {
        ALOGE("Invalid modem image %s: %s", cfg.modem_bin.c_str(), strerror(errno));
        return false;
    }

    std::unordered_map<std::string, TocEntry> toc;
    if (!ParseToc(fw_fd.get(), static_cast<size_t>(fw_st.st_size), &toc)) {
        return false;
    }

    std::vector<uint8_t> boot_img(toc["BOOT"].size);
    if (!ReadExactAt(fw_fd.get(), toc["BOOT"].b_off, boot_img.data(), boot_img.size())) {
        ALOGE("Failed to read BOOT section from modem.bin");
        return false;
    }

    std::vector<uint8_t> nv_norm;
    std::vector<uint8_t> nv_prot;
    if (!LoadNvImage(cfg.nv_normal, toc["NV_NORM"].size, &nv_norm) ||
        !LoadNvImage(cfg.nv_protected, toc["NV_PROT"].size, &nv_prot)) {
        return false;
    }

    android::base::unique_fd spi_fd(open(cfg.spi_dev.c_str(), O_RDWR | O_CLOEXEC));
    if (spi_fd < 0) {
        ALOGE("Failed to open %s: %s", cfg.spi_dev.c_str(), strerror(errno));
        return false;
    }

    const int status = DoIoctl(boot_fd, kIoctlModemStatus, 0, "IOCTL_MODEM_STATUS");
    if (status < 0) return false;
    if (status != STATE_OFFLINE) {
        ALOGI("Modem not OFFLINE (state=%s/%d), issuing IOCTL_MODEM_RESET",
              ModemStateName(status), status);
        if (DoIoctl(boot_fd, kIoctlModemReset, 0, "IOCTL_MODEM_RESET") < 0) return false;
    }

    if (DoIoctl(boot_fd, kIoctlSecCpInit, kCpBootModeNormal, "IOCTL_SEC_CP_INIT") < 0) return false;
    if (DoIoctl(boot_fd, kIoctlModemOn, 0, "IOCTL_MODEM_ON") < 0) return false;
    if (DoIoctl(boot_fd, kIoctlModemBootOn, 0, "IOCTL_MODEM_BOOT_ON") < 0) return false;
    if (DoIoctl(boot_fd, kIoctlModemDlStart, 0, "IOCTL_MODEM_DL_START") < 0) return false;

    ModemFirmware fw_desc {
        .binary = reinterpret_cast<const char*>(boot_img.data()),
        .size = static_cast<uint32_t>(boot_img.size()),
    };
    ALOGI("Transmitting BOOT (%zu bytes) over %s", boot_img.size(), cfg.spi_dev.c_str());
    if (ioctl(spi_fd.get(), kIoctlModemXmitBoot, &fw_desc) < 0) {
        ALOGE("ioctl(IOCTL_MODEM_XMIT_BOOT) failed: %s (errno=%d)", strerror(errno), errno);
        return false;
    }
    spi_fd.reset();  // SPI boot link no longer needed after BOOT handoff

    BootLink link(boot_fd);

    // Stage 0: CP boot handshake
    if (!link.SendCmd(0xA00Bu)) {
        ALOGE("Stage 0 handshake (0xA00B) failed");
        return false;
    }

    // Stage 1: TOC
    if (!link.SendStageFromFile(1, fw_fd.get(), toc["TOC"].b_off, toc["TOC"].size, false, 0)) {
        return false;
    }

    // Stage 2: MAIN firmware + CRC verification
    if (!link.SendStageFromFile(2, fw_fd.get(), toc["MAIN"].b_off, toc["MAIN"].size,
                                true, toc["MAIN"].crc)) {
        return false;
    }

    // Stage 3: NV_NORM
    if (!link.SendStageFromMemory(3, nv_norm.data(), nv_norm.size(), false, 0)) {
        return false;
    }

    // Stage 4: NV_PROT
    if (!link.SendStageFromMemory(4, nv_prot.data(), nv_prot.size(), false, 0)) {
        return false;
    }

    // Stage 5: Finalize CP boot
    if (!link.SendCmd(0xA400u)) {
        ALOGE("Stage 5 finalize (0xA400) failed");
        return false;
    }

    if (DoIoctl(boot_fd, kIoctlModemBootOff, 0, "IOCTL_MODEM_BOOT_OFF") < 0) return false;
    if (DoIoctl(boot_fd, kIoctlModemBootDone, 0, "IOCTL_MODEM_BOOT_DONE") < 0) return false;

    const int final_state = DoIoctl(boot_fd, kIoctlModemStatus, 0, "IOCTL_MODEM_STATUS");
    if (final_state != STATE_ONLINE) {
        ALOGE("Modem failed to reach ONLINE after BOOT_DONE (state=%s/%d)",
              ModemStateName(final_state), final_state);
        return false;
    }

    SetModemStateProp("online");
    ALOGI("Shannon 333 CP boot complete -> ONLINE");
    return true;
}

void MonitorModem(const Config& cfg, int boot_fd) {
    ALOGI("Entering STATE_MONITORING on %s", cfg.boot_dev.c_str());
    int reset_count = android::base::GetIntProperty("vendor.m86.modem.reset_count", 0);
    int consecutive_failures = 0;

    while (!g_stop) {
        struct pollfd pfd {
            .fd = boot_fd,
            .events = POLLIN | POLLHUP | POLLERR,
            .revents = 0,
        };
        const int ret = poll(&pfd, 1, 5000);
        if (ret < 0) {
            if (errno == EINTR) continue;
            ALOGE("poll(%s) error: %s", cfg.boot_dev.c_str(), strerror(errno));
            sleep(2);
            continue;
        }
        if (ret == 0) {
            // Normal idle timeout while ONLINE — do NOT call IOCTL_MODEM_STATUS
            // here so we never race SIM hot-swap state with libsitril.so.
            continue;
        }

        const int state = ioctl(boot_fd, kIoctlModemStatus, 0);
        if (state < 0) {
            ALOGE("IOCTL_MODEM_STATUS failed during monitoring: %s", strerror(errno));
            usleep(200 * 1000);
            continue;
        }

        if (state == STATE_ONLINE || state == STATE_SIM_ATTACH ||
            state == STATE_SIM_DETACH || state == STATE_NV_REBUILDING ||
            state == STATE_LOADER_DONE) {
            ALOGI("Monitoring wakeup: state=%s (%d), remaining ONLINE",
                  ModemStateName(state), state);
            usleep(100 * 1000);
            continue;
        }

        ALOGW("Modem exited ONLINE -> state=%s (%d); starting CP crash recovery",
              ModemStateName(state), state);
        SetModemStateProp("recovering");
        ++reset_count;
        android::base::SetProperty("vendor.m86.modem.reset_count", std::to_string(reset_count));

        // Cleanly power off CP before re-downloading firmware
        (void)DoIoctl(boot_fd, kIoctlModemOff, 0, "IOCTL_MODEM_OFF");
        sleep(1);

        if (BootModem(cfg, boot_fd)) {
            consecutive_failures = 0;
            // Signal init.m86.modem.rc to clear WB-AMR and restart vendor.radio-m86
            android::base::SetProperty("vendor.m86.modem.reset_needed", "1");
        } else {
            SetModemStateProp("offline");
            ++consecutive_failures;
            const int backoff = consecutive_failures > 5 ? 30 : (consecutive_failures * 3);
            ALOGE("CP recovery failed (attempt %d); retrying in %ds",
                  consecutive_failures, backoff);
            for (int s = 0; s < backoff && !g_stop; ++s) {
                sleep(1);
            }
        }
    }
}

void PrintUsage(const char* argv0) {
    std::fprintf(stderr,
                 "Usage: %s [options]\n"
                 "  --bin <path>           Modem firmware image (default: /vendor/firmware/modem.bin)\n"
                 "  --nv-normal <path>     NV normal file (default: /mnt/vendor/efs/nv_data/nv_normal.bin)\n"
                 "  --nv-protected <path>  NV protected file (default: /mnt/vendor/efs/nv_data/nv_protected.bin)\n"
                 "  --boot-dev <path>      Boot device (default: /dev/umts_boot0)\n"
                 "  --spi-dev <path>       SPI boot device (default: /dev/spi_boot_link)\n"
                 "  --oneshot              Exit after CP reaches ONLINE instead of monitoring\n",
                 argv0);
}

}  // namespace

int main(int argc, char** argv) {
    Config cfg;
    static const struct option kLongOpts[] = {
        {"bin", required_argument, nullptr, 'b'},
        {"nv-normal", required_argument, nullptr, 'n'},
        {"nv-protected", required_argument, nullptr, 'p'},
        {"boot-dev", required_argument, nullptr, 'd'},
        {"spi-dev", required_argument, nullptr, 's'},
        {"oneshot", no_argument, nullptr, '1'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0},
    };

    int opt = 0;
    while ((opt = getopt_long(argc, argv, "b:n:p:d:s:1h", kLongOpts, nullptr)) != -1) {
        switch (opt) {
            case 'b': cfg.modem_bin = optarg; break;
            case 'n': cfg.nv_normal = optarg; break;
            case 'p': cfg.nv_protected = optarg; break;
            case 'd': cfg.boot_dev = optarg; break;
            case 's': cfg.spi_dev = optarg; break;
            case '1': cfg.oneshot = true; break;
            case 'h': PrintUsage(argv[0]); return 0;
            default: PrintUsage(argv[0]); return 2;
        }
    }

    std::signal(SIGTERM, SignalHandler);
    std::signal(SIGINT, SignalHandler);

    ALOGI("Starting m86-cpboot (bin=%s, boot=%s, spi=%s, oneshot=%d)",
          cfg.modem_bin.c_str(), cfg.boot_dev.c_str(), cfg.spi_dev.c_str(), cfg.oneshot ? 1 : 0);

    if (!WaitForPath(cfg.boot_dev, kWaitDeviceTimeoutSec) ||
        !WaitForPath(cfg.spi_dev, kWaitDeviceTimeoutSec)) {
        ALOGE("Timed out waiting for modem devices (%s, %s)",
              cfg.boot_dev.c_str(), cfg.spi_dev.c_str());
        SetModemStateProp("offline");
        return 1;
    }

    if (!WaitForPath(cfg.nv_normal, kWaitDeviceTimeoutSec) ||
        !WaitForPath(cfg.nv_protected, kWaitDeviceTimeoutSec)) {
        ALOGE("Timed out waiting for /mnt/vendor/efs NV files (%s, %s)",
              cfg.nv_normal.c_str(), cfg.nv_protected.c_str());
        SetModemStateProp("offline");
        return 1;
    }

    android::base::unique_fd boot_fd(open(cfg.boot_dev.c_str(), O_RDWR | O_CLOEXEC));
    if (boot_fd < 0) {
        ALOGE("Failed to open %s: %s", cfg.boot_dev.c_str(), strerror(errno));
        SetModemStateProp("offline");
        return 1;
    }

    if (!BootModem(cfg, boot_fd.get())) {
        ALOGE("Initial Shannon 333 CP boot failed");
        SetModemStateProp("offline");
        return 1;
    }

    if (cfg.oneshot) {
        return 0;
    }

    MonitorModem(cfg, boot_fd.get());
    ALOGI("m86-cpboot stopping cleanly");
    return 0;
}
