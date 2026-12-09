/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-identity"

#include "private_partition.h"

#include <android-base/file.h>
#include <android-base/unique_fd.h>
#include <cutils/properties.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if.h>
#include <linux/if_arp.h>
#include <log/log.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using ::android::base::ReadFileToString;
using ::android::base::unique_fd;
using ::android::base::WriteStringToFile;
using namespace m86::identity;

namespace {

constexpr const char* kPrivateCandidates[] = {
        "/dev/block/platform/soc@0/15570000.ufs/by-name/private",
        "/dev/block/platform/15570000.ufs/by-name/private",
        "/dev/block/by-name/private",
        "/dev/block/sda1",
};

constexpr const char* kUsbSerialPath = "/config/usb_gadget/g1/strings/0x409/serialnumber";
constexpr const char* kOnboardBtCompatible = "brcm,bcm4345c5";

// Linux Bluetooth HCI / MGMT protocol constants
constexpr int kBtProtoHci = 1;
constexpr uint16_t kHciDevNone = 0xFFFF;
constexpr uint16_t kHciChannelControl = 3;

constexpr uint16_t kMgmtOpReadIndexList = 0x0003;
constexpr uint16_t kMgmtOpReadInfo = 0x0004;
constexpr uint16_t kMgmtOpReadUnconfIndexList = 0x0036;
constexpr uint16_t kMgmtOpReadConfigInfo = 0x0037;
constexpr uint16_t kMgmtOpSetPublicAddress = 0x0039;

constexpr uint16_t kMgmtEvCmdComplete = 0x0001;
constexpr uint16_t kMgmtEvCmdStatus = 0x0002;
constexpr uint16_t kMgmtEvIndexAdded = 0x0004;
constexpr uint16_t kMgmtEvUnconfIndexAdded = 0x001D;

constexpr uint32_t kMgmtOptionPublicAddress = 0x00000002;

struct SockaddrHci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

struct MgmtHeader {
    uint16_t opcode;
    uint16_t index;
    uint16_t len;
} __attribute__((packed));

struct MgmtPacket {
    MgmtHeader hdr;
    uint8_t data[1024];
} __attribute__((packed));

struct MgmtEvCmdComplete {
    uint16_t opcode;
    uint8_t status;
    uint8_t data[];
} __attribute__((packed));

struct MgmtEvCmdStatus {
    uint16_t opcode;
    uint8_t status;
} __attribute__((packed));

struct MgmtRpReadConfigInfo {
    uint16_t manufacturer;
    uint32_t supported_options;
    uint32_t missing_options;
} __attribute__((packed));

// Linux rfkill constants
constexpr uint8_t kRfkillTypeBluetooth = 2;
constexpr uint8_t kRfkillOpAdd = 0;
constexpr uint8_t kRfkillOpChange = 2;

struct RfkillEvent {
    uint32_t idx;
    uint8_t type;
    uint8_t op;
    uint8_t soft;
    uint8_t hard;
} __attribute__((packed));

void LogKmsg(int priority, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void LogKmsg(int priority, const char* fmt, ...) {
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    __android_log_print(priority, LOG_TAG, "%s", msg);

    unique_fd kmsg(open("/dev/kmsg", O_WRONLY | O_CLOEXEC));
    if (kmsg.ok()) {
        std::string line = std::string("m86-identity: ") + msg + "\n";
        (void)write(kmsg.get(), line.data(), line.size());
    }
}

bool ReadPrivatePartition(std::vector<uint8_t>* out) {
    out->assign(kMinPrivateReadSize, 0);
    for (const char* path : kPrivateCandidates) {
        unique_fd fd(open(path, O_RDONLY | O_CLOEXEC));
        if (!fd.ok()) {
            continue;
        }
        size_t total = 0;
        while (total < kMinPrivateReadSize) {
            ssize_t n = pread(fd.get(), out->data() + total, kMinPrivateReadSize - total,
                              static_cast<off_t>(total));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            total += static_cast<size_t>(n);
        }
        if (total == kMinPrivateReadSize) {
            return true;
        }
    }
    out->clear();
    return false;
}

int RunSerial() {
    std::vector<uint8_t> priv;
    bool have_priv = ReadPrivatePartition(&priv);
    auto res = ResolveSerial(have_priv ? priv.data() : nullptr, priv.size());

    if (res.source != "private-slot0") {
        LogKmsg(ANDROID_LOG_WARN, "serial fallback (%s): serial=%s",
                res.source.c_str(), res.serial.c_str());
    } else {
        LogKmsg(ANDROID_LOG_INFO, "serial source=%s serial=%s",
                res.source.c_str(), res.serial.c_str());
    }

    if (property_set("ro.vendor.serialno", res.serial.c_str()) != 0) {
        LogKmsg(ANDROID_LOG_WARN, "failed setting ro.vendor.serialno");
    }

    char existing[PROPERTY_VALUE_MAX] = {};
    if (property_get("ro.serialno", existing, "") <= 0) {
        (void)property_set("ro.serialno", res.serial.c_str());
    }

    if (access(kUsbSerialPath, W_OK) == 0) {
        if (!WriteStringToFile(res.serial, kUsbSerialPath)) {
            LogKmsg(ANDROID_LOG_WARN, "failed writing %s: %s", kUsbSerialPath, strerror(errno));
        }
    }
    return 0;
}

std::string FindBrcmfmacInterface() {
    DIR* dir = opendir("/sys/class/net");
    if (!dir) return "";

    std::string found;
    while (struct dirent* ent = readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        std::string uevent_path = std::string("/sys/class/net/") + ent->d_name + "/device/uevent";
        std::string uevent;
        if (!ReadFileToString(uevent_path, &uevent)) continue;
        if (uevent.find("DRIVER=brcmfmac") != std::string::npos) {
            found = ent->d_name;
            break;
        }
    }
    closedir(dir);
    return found;
}

int RunWifi() {
    std::vector<uint8_t> priv;
    bool have_priv = ReadPrivatePartition(&priv);
    auto res = ResolveWifiMac(have_priv ? priv.data() : nullptr, priv.size());

    if (res.source != "private-slot1") {
        LogKmsg(ANDROID_LOG_WARN, "wifi mac source=%s mac=%s",
                res.source.c_str(), RedactMac(res.mac).c_str());
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    std::string ifname;
    while (std::chrono::steady_clock::now() < deadline) {
        ifname = FindBrcmfmacInterface();
        if (!ifname.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (ifname.empty()) {
        LogKmsg(ANDROID_LOG_ERROR, "wifi: timed out waiting for brcmfmac interface");
        return 1;
    }

    unique_fd sock(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!sock.ok()) {
        LogKmsg(ANDROID_LOG_ERROR, "wifi: socket() failed: %s", strerror(errno));
        return 1;
    }

    struct ifreq ifr{};
    std::strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);
    if (ioctl(sock.get(), SIOCGIFHWADDR, &ifr) == 0 &&
        std::memcmp(ifr.ifr_hwaddr.sa_data, res.mac.data(), 6) == 0) {
        LogKmsg(ANDROID_LOG_INFO, "wifi mac source=%s iface=%s mac=%s (already set)",
                res.source.c_str(), ifname.c_str(), RedactMac(res.mac).c_str());
        return 0;
    }

    // Bring down temporarily only if already up, then restore if we changed it.
    bool was_up = false;
    struct ifreq flg{};
    std::strncpy(flg.ifr_name, ifname.c_str(), IFNAMSIZ - 1);
    if (ioctl(sock.get(), SIOCGIFFLAGS, &flg) == 0 && (flg.ifr_flags & IFF_UP)) {
        was_up = true;
        flg.ifr_flags &= ~IFF_UP;
        (void)ioctl(sock.get(), SIOCSIFFLAGS, &flg);
    }

    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, ifname.c_str(), IFNAMSIZ - 1);
    ifr.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    std::memcpy(ifr.ifr_hwaddr.sa_data, res.mac.data(), 6);
    if (ioctl(sock.get(), SIOCSIFHWADDR, &ifr) < 0) {
        LogKmsg(ANDROID_LOG_ERROR, "wifi: SIOCSIFHWADDR(%s) failed: %s",
                ifname.c_str(), strerror(errno));
        if (was_up) {
            flg.ifr_flags |= IFF_UP;
            (void)ioctl(sock.get(), SIOCSIFFLAGS, &flg);
        }
        return 1;
    }

    if (was_up) {
        flg.ifr_flags |= IFF_UP;
        (void)ioctl(sock.get(), SIOCSIFFLAGS, &flg);
    }

    if (ioctl(sock.get(), SIOCGIFHWADDR, &ifr) == 0 &&
        std::memcmp(ifr.ifr_hwaddr.sa_data, res.mac.data(), 6) == 0) {
        LogKmsg(ANDROID_LOG_INFO, "wifi mac source=%s iface=%s mac=%s",
                res.source.c_str(), ifname.c_str(), RedactMac(res.mac).c_str());
        return 0;
    }

    LogKmsg(ANDROID_LOG_ERROR, "wifi: MAC verification mismatch on %s", ifname.c_str());
    return 1;
}

void UnblockBluetoothRfkill() {
    unique_fd fd(open("/dev/rfkill", O_RDWR | O_NONBLOCK | O_CLOEXEC));
    if (!fd.ok()) {
        LogKmsg(ANDROID_LOG_WARN, "bt: unable to open /dev/rfkill: %s", strerror(errno));
        return;
    }

    for (;;) {
        RfkillEvent ev{};
        ssize_t n = read(fd.get(), &ev, sizeof(ev));
        if (n < static_cast<ssize_t>(sizeof(ev))) break;
        if (ev.op == kRfkillOpAdd && ev.type == kRfkillTypeBluetooth) {
            if (ev.soft != 0) {
                RfkillEvent unblock{
                        .idx = ev.idx,
                        .type = kRfkillTypeBluetooth,
                        .op = kRfkillOpChange,
                        .soft = 0,
                        .hard = 0,
                };
                if (write(fd.get(), &unblock, sizeof(unblock)) != sizeof(unblock)) {
                    LogKmsg(ANDROID_LOG_WARN, "bt: rfkill unblock idx=%u failed: %s",
                            ev.idx, strerror(errno));
                }
            }
            break;
        }
    }
}

bool IsOnboardBcmController(uint16_t index) {
    std::string path =
            "/sys/class/bluetooth/hci" + std::to_string(index) + "/device/of_node/compatible";
    std::string raw;
    if (!ReadFileToString(path, &raw)) {
        return false;
    }
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find('\0', pos);
        if (end == std::string::npos) end = raw.size();
        if (raw.compare(pos, end - pos, kOnboardBtCompatible) == 0) {
            return true;
        }
        pos = end + 1;
    }
    return false;
}

bool SendMgmtCommand(int fd, uint16_t opcode, uint16_t index,
                     const uint8_t* payload, uint16_t payload_len) {
    MgmtPacket pkt{};
    pkt.hdr.opcode = opcode;
    pkt.hdr.index = index;
    pkt.hdr.len = payload_len;
    if (payload && payload_len > 0) {
        std::memcpy(pkt.data, payload, payload_len);
    }
    size_t total = sizeof(MgmtHeader) + payload_len;
    ssize_t written = write(fd, &pkt, total);
    if (written != static_cast<ssize_t>(total)) {
        LogKmsg(ANDROID_LOG_ERROR, "bt: MGMT write(0x%04x, hci%u) failed: %s",
                opcode, index, strerror(errno));
        return false;
    }
    return true;
}

int RunBluetooth() {
    std::vector<uint8_t> priv;
    bool have_priv = ReadPrivatePartition(&priv);
    auto res = ResolveBluetoothMac(have_priv ? priv.data() : nullptr, priv.size());
    auto bdaddr_le = ToMgmtBdaddrLe(res.mac);

    if (res.source != "private-slot2") {
        LogKmsg(ANDROID_LOG_WARN, "bt bdaddr source=%s mac=%s",
                res.source.c_str(), RedactMac(res.mac).c_str());
    }

    UnblockBluetoothRfkill();

    unique_fd fd(socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, kBtProtoHci));
    if (!fd.ok()) {
        LogKmsg(ANDROID_LOG_ERROR, "bt: socket(AF_BLUETOOTH) failed: %s", strerror(errno));
        return 1;
    }

    SockaddrHci addr{
            .hci_family = AF_BLUETOOTH,
            .hci_dev = kHciDevNone,
            .hci_channel = kHciChannelControl,
    };
    if (bind(fd.get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LogKmsg(ANDROID_LOG_ERROR, "bt: bind(HCI_CHANNEL_CONTROL) failed: %s", strerror(errno));
        return 1;
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    int target_index = -1;
    bool config_requested = false;
    bool set_addr_in_flight = false;
    bool set_addr_succeeded = false;

    auto send_discovery = [&]() {
        (void)SendMgmtCommand(fd.get(), kMgmtOpReadIndexList, kHciDevNone, nullptr, 0);
        (void)SendMgmtCommand(fd.get(), kMgmtOpReadUnconfIndexList, kHciDevNone, nullptr, 0);
    };
    send_discovery();

    while (std::chrono::steady_clock::now() < deadline) {
        auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    deadline - std::chrono::steady_clock::now())
                                    .count();
        if (remaining_ms <= 0) break;

        struct pollfd pfd = {.fd = fd.get(), .events = POLLIN, .revents = 0};
        int poll_ms = static_cast<int>(remaining_ms > 500 ? 500 : remaining_ms);
        int pr = poll(&pfd, 1, poll_ms);
        if (pr < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            LogKmsg(ANDROID_LOG_ERROR, "bt: poll() failed: %s", strerror(errno));
            return 1;
        }
        if (pr == 0) {
            if (!set_addr_in_flight) {
                send_discovery();
            }
            continue;
        }
        if ((pfd.revents & POLLIN) == 0) continue;

        MgmtPacket ev{};
        ssize_t n = read(fd.get(), &ev, sizeof(ev));
        if (n < static_cast<ssize_t>(sizeof(MgmtHeader))) {
            continue;
        }
        uint16_t ev_opcode = ev.hdr.opcode;
        uint16_t ev_index = ev.hdr.index;
        uint16_t ev_len = ev.hdr.len;

        if (ev_opcode == kMgmtEvCmdComplete && ev_len >= sizeof(MgmtEvCmdComplete)) {
            const auto* cc = reinterpret_cast<const MgmtEvCmdComplete*>(ev.data);
            size_t body_len = ev_len - sizeof(MgmtEvCmdComplete);

            if (cc->opcode == kMgmtOpReadIndexList && cc->status == 0 && body_len >= 2) {
                uint16_t count = static_cast<uint16_t>(cc->data[0]) |
                                 (static_cast<uint16_t>(cc->data[1]) << 8);
                if (body_len >= 2 + static_cast<size_t>(count) * 2) {
                    for (uint16_t i = 0; i < count; ++i) {
                        uint16_t idx = static_cast<uint16_t>(cc->data[2 + i * 2]) |
                                       (static_cast<uint16_t>(cc->data[3 + i * 2]) << 8);
                        if (!IsOnboardBcmController(idx)) continue;
                        if (set_addr_succeeded && idx == target_index) {
                            LogKmsg(ANDROID_LOG_INFO, "bt bdaddr source=%s hci%u mac=%s",
                                    res.source.c_str(), idx, RedactMac(res.mac).c_str());
                            return 0;
                        }
                        target_index = idx;
                        (void)SendMgmtCommand(fd.get(), kMgmtOpReadInfo, idx, nullptr, 0);
                    }
                }
            } else if (cc->opcode == kMgmtOpReadInfo && cc->status == 0 && body_len >= 6) {
                if (IsOnboardBcmController(ev_index) &&
                    std::memcmp(cc->data, kBcm4345c0PlaceholderLe.data(), 6) != 0) {
                    LogKmsg(ANDROID_LOG_INFO, "bt bdaddr source=%s hci%u already configured",
                            res.source.c_str(), ev_index);
                    return 0;
                }
            } else if (cc->opcode == kMgmtOpReadUnconfIndexList && cc->status == 0 &&
                       body_len >= 2 && !config_requested && !set_addr_in_flight) {
                uint16_t count = static_cast<uint16_t>(cc->data[0]) |
                                 (static_cast<uint16_t>(cc->data[1]) << 8);
                if (body_len >= 2 + static_cast<size_t>(count) * 2) {
                    for (uint16_t i = 0; i < count; ++i) {
                        uint16_t idx = static_cast<uint16_t>(cc->data[2 + i * 2]) |
                                       (static_cast<uint16_t>(cc->data[3 + i * 2]) << 8);
                        if (!IsOnboardBcmController(idx)) continue;
                        target_index = idx;
                        config_requested = true;
                        (void)SendMgmtCommand(fd.get(), kMgmtOpReadConfigInfo, idx, nullptr, 0);
                        break;
                    }
                }
            } else if (cc->opcode == kMgmtOpReadConfigInfo) {
                config_requested = false;
                if (cc->status == 0 && body_len >= sizeof(MgmtRpReadConfigInfo)) {
                    const auto* cfg = reinterpret_cast<const MgmtRpReadConfigInfo*>(cc->data);
                    if ((cfg->missing_options & kMgmtOptionPublicAddress) != 0) {
                        set_addr_in_flight = true;
                        (void)SendMgmtCommand(fd.get(), kMgmtOpSetPublicAddress, ev_index,
                                              bdaddr_le.data(), 6);
                    } else {
                        LogKmsg(ANDROID_LOG_INFO,
                                "bt: hci%u unconfigured without PUBLIC_ADDRESS bit (missing=0x%x)",
                                ev_index, cfg->missing_options);
                    }
                } else {
                    LogKmsg(ANDROID_LOG_WARN, "bt: READ_CONFIG_INFO hci%u status=0x%02x",
                            ev_index, cc->status);
                }
            } else if (cc->opcode == kMgmtOpSetPublicAddress) {
                set_addr_in_flight = false;
                if (cc->status == 0) {
                    set_addr_succeeded = true;
                    // Kernel emits MGMT_EV_INDEX_ADDED; also query index list in case already ready.
                    (void)SendMgmtCommand(fd.get(), kMgmtOpReadIndexList, kHciDevNone, nullptr, 0);
                } else {
                    LogKmsg(ANDROID_LOG_WARN,
                            "bt: SET_PUBLIC_ADDRESS hci%u failed status=0x%02x, retrying",
                            ev_index, cc->status);
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    send_discovery();
                }
            }
        } else if (ev_opcode == kMgmtEvCmdStatus && ev_len >= sizeof(MgmtEvCmdStatus)) {
            const auto* cs = reinterpret_cast<const MgmtEvCmdStatus*>(ev.data);
            if (cs->opcode == kMgmtOpReadConfigInfo) {
                config_requested = false;
            } else if (cs->opcode == kMgmtOpSetPublicAddress) {
                set_addr_in_flight = false;
            }
            if (cs->status != 0) {
                LogKmsg(ANDROID_LOG_WARN, "bt: MGMT cmd 0x%04x hci%u rejected status=0x%02x",
                        cs->opcode, ev_index, cs->status);
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                send_discovery();
            }
        } else if (ev_opcode == kMgmtEvUnconfIndexAdded) {
            if (IsOnboardBcmController(ev_index) && !config_requested && !set_addr_in_flight) {
                target_index = ev_index;
                config_requested = true;
                (void)SendMgmtCommand(fd.get(), kMgmtOpReadConfigInfo, ev_index, nullptr, 0);
            }
        } else if (ev_opcode == kMgmtEvIndexAdded) {
            if (IsOnboardBcmController(ev_index)) {
                LogKmsg(ANDROID_LOG_INFO, "bt bdaddr source=%s hci%u mac=%s",
                        res.source.c_str(), ev_index, RedactMac(res.mac).c_str());
                return 0;
            }
        }
    }

    LogKmsg(ANDROID_LOG_ERROR, "bt: timed out configuring onboard BCM4345C0 BDADDR");
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: %s <serial|wifi|bluetooth>\n", argv[0]);
        return 2;
    }
    const std::string cmd(argv[1]);
    if (cmd == "serial") return RunSerial();
    if (cmd == "wifi") return RunWifi();
    if (cmd == "bluetooth") return RunBluetooth();
    std::fprintf(stderr, "Unknown subcommand: %s\n", argv[1]);
    return 2;
}
