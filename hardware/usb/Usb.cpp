/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.usb-service.m86"

#include "Usb.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include <dirent.h>
#include <errno.h>
#include <linux/netlink.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>

namespace aidl {
namespace android {
namespace hardware {
namespace usb {

using ::android::base::ReadFileToString;
using ::android::base::StartsWith;
using ::android::base::Trim;
using ::android::base::WriteStringToFile;

namespace {

constexpr char kTypecBasePath[] = "/sys/class/typec";
constexpr char kDenyNewUsbPath[] = "/proc/sys/kernel/deny_new_usb";
constexpr int kPortModeSwitchTimeoutSec = 3;
constexpr size_t kUeventBufSize = 4096;

bool isValidPortName(const std::string& name) {
    if (!StartsWith(name, "port") || name.size() <= 4) return false;
    for (size_t i = 4; i < name.size(); i++) {
        if (name[i] < '0' || name[i] > '9') return false;
    }
    return true;
}

bool pathExists(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0;
}

bool readTrimmed(const std::string& path, std::string* out) {
    if (!ReadFileToString(path, out)) return false;
    *out = Trim(*out);
    return true;
}

/*
 * Linux Type-C class formats selectable roles with brackets around the active
 * role, e.g. "source [sink]" or "host [device]" or "[dual] source sink".
 */
std::string extractActiveToken(const std::string& raw) {
    const size_t open = raw.find('[');
    const size_t close = raw.find(']');
    if (open != std::string::npos && close != std::string::npos && close > open + 1) {
        return raw.substr(open + 1, close - open - 1);
    }
    return raw;
}

bool hasToken(const std::string& raw, const std::string& token) {
    size_t pos = 0;
    while (pos < raw.size()) {
        while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '[' ||
                                    raw[pos] == ']')) {
            pos++;
        }
        size_t end = pos;
        while (end < raw.size() && raw[end] != ' ' && raw[end] != '\t' && raw[end] != '[' &&
               raw[end] != ']') {
            end++;
        }
        if (end > pos && raw.compare(pos, end - pos, token) == 0) {
            return true;
        }
        pos = end;
    }
    return false;
}

void signalEventFd(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    ssize_t ret;
    do {
        ret = write(fd, &one, sizeof(one));
    } while (ret < 0 && errno == EINTR);
}

void drainEventFd(int fd) {
    if (fd < 0) return;
    uint64_t val = 0;
    ssize_t ret;
    do {
        ret = read(fd, &val, sizeof(val));
    } while (ret < 0 && errno == EINTR);
}

int openUeventSocket() {
    const int fd = socket(PF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
                          NETLINK_KOBJECT_UEVENT);
    if (fd < 0) {
        PLOG(ERROR) << "socket(NETLINK_KOBJECT_UEVENT) failed";
        return -1;
    }

    int rcvbuf = 64 * 1024;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    struct sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_pid = static_cast<uint32_t>(getpid());
    addr.nl_groups = 0xffffffff;

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        PLOG(ERROR) << "bind(NETLINK_KOBJECT_UEVENT) failed";
        close(fd);
        return -1;
    }
    return fd;
}

PlugOrientation readPlugOrientation(const std::string& portDir, bool connected) {
    if (!connected) return PlugOrientation::UNPLUGGED;

    std::string orient;
    if (!readTrimmed(portDir + "/orientation", &orient)) {
        return PlugOrientation::PLUGGED_UNKNOWN;
    }
    if (orient == "normal") return PlugOrientation::PLUGGED_NORMAL;
    if (orient == "reverse") return PlugOrientation::PLUGGED_FLIPPED;
    return PlugOrientation::PLUGGED_UNKNOWN;
}

bool partnerSupportsPd(const std::string& portName) {
    std::string val;
    if (!readTrimmed(std::string(kTypecBasePath) + "/" + portName +
                             "-partner/supports_usb_power_delivery",
                     &val)) {
        return false;
    }
    return val == "yes";
}

}  // namespace

Usb::Usb() {}

Usb::~Usb() {
    stopMonitor();
}

std::shared_ptr<IUsbCallback> Usb::getCallback() {
    std::lock_guard<std::mutex> lock(mCallbackMutex);
    return mCallback;
}

Status Usb::readAllPortStatuses(std::vector<PortStatus>* outStatuses) const {
    outStatuses->clear();

    std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(kTypecBasePath), closedir);
    if (!dir) {
        PLOG(ERROR) << "Cannot open " << kTypecBasePath;
        return Status::ERROR;
    }

    std::map<std::string, bool> ports;
    while (struct dirent* entry = readdir(dir.get())) {
        const std::string name = entry->d_name;
        if (isValidPortName(name)) {
            ports.emplace(name, false);
        }
    }

    for (auto& [portName, connected] : ports) {
        const std::string partnerPath =
                std::string(kTypecBasePath) + "/" + portName + "-partner";
        connected = pathExists(partnerPath);
    }

    for (const auto& [portName, connected] : ports) {
        const std::string portDir = std::string(kTypecBasePath) + "/" + portName;

        PortStatus ps;
        ps.portName = portName;
        ps.currentPowerRole = PortPowerRole::NONE;
        ps.currentDataRole = PortDataRole::NONE;
        ps.currentMode = PortMode::NONE;

        std::string portTypeRaw;
        if (readTrimmed(portDir + "/port_type", &portTypeRaw)) {
            if (hasToken(portTypeRaw, "dual")) {
                ps.supportedModes = {PortMode::DRP};
                ps.canChangeMode = true;
            } else if (hasToken(portTypeRaw, "source")) {
                ps.supportedModes = {PortMode::DFP};
                ps.canChangeMode = false;
            } else {
                ps.supportedModes = {PortMode::UFP};
                ps.canChangeMode = false;
            }
        } else {
            ps.supportedModes = {PortMode::DRP};
            ps.canChangeMode = true;
        }

        std::string powerRoleRaw;
        std::string dataRoleRaw;
        const bool havePowerRaw = readTrimmed(portDir + "/power_role", &powerRoleRaw);
        const bool haveDataRaw = readTrimmed(portDir + "/data_role", &dataRoleRaw);

        if (connected) {
            if (havePowerRaw) {
                const std::string activePower = extractActiveToken(powerRoleRaw);
                if (activePower == "source") {
                    ps.currentPowerRole = PortPowerRole::SOURCE;
                } else if (activePower == "sink") {
                    ps.currentPowerRole = PortPowerRole::SINK;
                }
            }

            if (haveDataRaw) {
                const std::string activeData = extractActiveToken(dataRoleRaw);
                if (activeData == "host") {
                    ps.currentDataRole = PortDataRole::HOST;
                } else if (activeData == "device") {
                    ps.currentDataRole = PortDataRole::DEVICE;
                }
            }

            std::string accessory;
            readTrimmed(std::string(kTypecBasePath) + "/" + portName + "-partner/accessory_mode",
                        &accessory);
            if (accessory == "analog_audio") {
                ps.currentMode = PortMode::AUDIO_ACCESSORY;
            } else if (accessory == "debug") {
                ps.currentMode = PortMode::DEBUG_ACCESSORY;
            } else if (ps.currentDataRole == PortDataRole::HOST) {
                ps.currentMode = PortMode::DFP;
            } else if (ps.currentDataRole == PortDataRole::DEVICE) {
                ps.currentMode = PortMode::UFP;
            } else if (ps.currentPowerRole == PortPowerRole::SOURCE) {
                ps.currentMode = PortMode::DFP;
            } else if (ps.currentPowerRole == PortPowerRole::SINK) {
                ps.currentMode = PortMode::UFP;
            }

            const bool pdCapable = partnerSupportsPd(portName);
            ps.canChangePowerRole = pdCapable && havePowerRaw &&
                                    hasToken(powerRoleRaw, "source") &&
                                    hasToken(powerRoleRaw, "sink");
            ps.canChangeDataRole = pdCapable && haveDataRaw && hasToken(dataRoleRaw, "host") &&
                                   hasToken(dataRoleRaw, "device");
        } else {
            ps.canChangePowerRole = false;
            ps.canChangeDataRole = false;
        }

        ps.supportedContaminantProtectionModes = {ContaminantProtectionMode::NONE};
        ps.supportsEnableContaminantPresenceProtection = false;
        ps.contaminantProtectionStatus = ContaminantProtectionStatus::NONE;
        ps.supportsEnableContaminantPresenceDetection = false;
        ps.contaminantDetectionStatus = ContaminantDetectionStatus::NOT_SUPPORTED;
        ps.usbDataStatus = {mUsbDataEnabled.load() ? UsbDataStatus::ENABLED
                                                   : UsbDataStatus::DISABLED_FORCE};
        ps.powerTransferLimited = false;
        ps.powerBrickStatus = PowerBrickStatus::UNKNOWN;
        ps.supportsComplianceWarnings = false;
        ps.plugOrientation = readPlugOrientation(portDir, connected);

        outStatuses->push_back(std::move(ps));
    }

    return Status::SUCCESS;
}

Status Usb::notifyCurrentPortStatus() {
    std::vector<PortStatus> statuses;
    const Status status = readAllPortStatuses(&statuses);

    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyPortStatusChange(statuses, status);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyPortStatusChange error: " << ret.getDescription();
        }
    }
    return status;
}

void Usb::restoreDualRoleIfNeeded(const std::string& portName) const {
    if (!isValidPortName(portName)) return;
    const std::string portTypePath = std::string(kTypecBasePath) + "/" + portName + "/port_type";
    std::string raw;
    if (!readTrimmed(portTypePath, &raw)) return;
    if (extractActiveToken(raw) == "dual") return;
    if (!hasToken(raw, "dual")) return;

    LOG(INFO) << portName << ": restoring port_type to dual";
    if (!WriteStringToFile("dual", portTypePath)) {
        PLOG(ERROR) << portName << ": failed to restore port_type to dual";
    }
}

bool Usb::switchPortMode(const std::string& portName, PortMode targetMode) {
    const char* modeStr = nullptr;
    switch (targetMode) {
        case PortMode::UFP:
            modeStr = "sink";
            break;
        case PortMode::DFP:
            modeStr = "source";
            break;
        case PortMode::DRP:
            modeStr = "dual";
            break;
        default:
            return false;
    }

    const std::string portTypePath = std::string(kTypecBasePath) + "/" + portName + "/port_type";
    std::string currentRaw;
    if (readTrimmed(portTypePath, &currentRaw) && extractActiveToken(currentRaw) == modeStr) {
        return true;
    }

    if (targetMode == PortMode::DRP) {
        return WriteStringToFile("dual", portTypePath);
    }

    bool switched = false;
    {
        std::unique_lock<std::mutex> lock(mPartnerMutex);
        mPartnerAdded = false;
        if (WriteStringToFile(modeStr, portTypePath)) {
            switched = mPartnerCv.wait_for(lock, std::chrono::seconds(kPortModeSwitchTimeoutSec),
                                           [this] { return mPartnerAdded; });
        } else {
            PLOG(ERROR) << portName << ": write(" << modeStr << ") to " << portTypePath
                        << " failed";
        }
    }

    if (!switched) {
        LOG(WARNING) << portName << ": mode switch to " << modeStr
                     << " timed out; restoring dual-role";
        restoreDualRoleIfNeeded(portName);
    }
    return switched;
}

::ndk::ScopedAStatus Usb::switchRole(const std::string& in_portName, const PortRole& in_role,
                                     int64_t in_transactionId) {
    Status result = Status::ERROR;

    if (!isValidPortName(in_portName) ||
        !pathExists(std::string(kTypecBasePath) + "/" + in_portName)) {
        result = Status::INVALID_ARGUMENT;
    } else {
        std::lock_guard<std::mutex> roleLock(mRoleSwitchMutex);
        const std::string portDir = std::string(kTypecBasePath) + "/" + in_portName;

        switch (in_role.getTag()) {
            case PortRole::powerRole: {
                const PortPowerRole pr = in_role.get<PortRole::powerRole>();
                const char* target = (pr == PortPowerRole::SOURCE)
                                             ? "source"
                                             : (pr == PortPowerRole::SINK ? "sink" : nullptr);
                if (target == nullptr) {
                    result = Status::UNRECOGNIZED_ROLE;
                    break;
                }
                const std::string path = portDir + "/power_role";
                std::string current;
                if (readTrimmed(path, &current) && extractActiveToken(current) == target) {
                    result = Status::SUCCESS;
                    break;
                }
                if (WriteStringToFile(target, path) && readTrimmed(path, &current) &&
                    extractActiveToken(current) == target) {
                    result = Status::SUCCESS;
                } else {
                    LOG(WARNING) << in_portName << ": power_role switch to " << target << " failed";
                    result = Status::ERROR;
                }
                break;
            }
            case PortRole::dataRole: {
                const PortDataRole dr = in_role.get<PortRole::dataRole>();
                const char* target = (dr == PortDataRole::HOST)
                                             ? "host"
                                             : (dr == PortDataRole::DEVICE ? "device" : nullptr);
                if (target == nullptr) {
                    result = Status::UNRECOGNIZED_ROLE;
                    break;
                }
                const std::string path = portDir + "/data_role";
                std::string current;
                if (readTrimmed(path, &current) && extractActiveToken(current) == target) {
                    result = Status::SUCCESS;
                    break;
                }
                if (WriteStringToFile(target, path) && readTrimmed(path, &current) &&
                    extractActiveToken(current) == target) {
                    result = Status::SUCCESS;
                } else {
                    LOG(WARNING) << in_portName << ": data_role switch to " << target << " failed";
                    result = Status::ERROR;
                }
                break;
            }
            case PortRole::mode: {
                const PortMode mode = in_role.get<PortRole::mode>();
                if (mode != PortMode::UFP && mode != PortMode::DFP && mode != PortMode::DRP) {
                    result = Status::UNRECOGNIZED_ROLE;
                    break;
                }
                result = switchPortMode(in_portName, mode) ? Status::SUCCESS : Status::ERROR;
                break;
            }
            default:
                result = Status::UNRECOGNIZED_ROLE;
                break;
        }
    }

    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyRoleSwitchStatus(in_portName, in_role, result, in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyRoleSwitchStatus error: " << ret.getDescription();
        }
    }
    notifyCurrentPortStatus();
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::queryPortStatus(int64_t in_transactionId) {
    const Status status = notifyCurrentPortStatus();
    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyQueryPortStatus("all", status, in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyQueryPortStatus error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::setCallback(const std::shared_ptr<IUsbCallback>& in_callback) {
    bool wantMonitor = false;
    {
        std::lock_guard<std::mutex> lock(mCallbackMutex);
        mCallback = in_callback;
        wantMonitor = (mCallback != nullptr);
    }

    if (wantMonitor) {
        LOG(INFO) << "Registered IUsbCallback; starting Type-C uevent monitor";
        startMonitor();
    } else {
        LOG(INFO) << "Cleared IUsbCallback; stopping Type-C uevent monitor";
        stopMonitor();
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::enableContaminantPresenceDetection(const std::string& in_portName,
                                                             bool /*in_enable*/,
                                                             int64_t in_transactionId) {
    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyContaminantEnabledStatus(in_portName, false, Status::NOT_SUPPORTED,
                                                      in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyContaminantEnabledStatus error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::enableUsbData(const std::string& in_portName, bool in_enable,
                                        int64_t in_transactionId) {
    Status status = Status::NOT_SUPPORTED;
    if (pathExists(kDenyNewUsbPath)) {
        if (WriteStringToFile(in_enable ? "0" : "1", kDenyNewUsbPath)) {
            mUsbDataEnabled.store(in_enable);
            status = Status::SUCCESS;
        } else {
            PLOG(ERROR) << "Failed writing " << kDenyNewUsbPath;
            status = Status::ERROR;
        }
    }

    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyEnableUsbDataStatus(in_portName, mUsbDataEnabled.load(), status,
                                                 in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyEnableUsbDataStatus error: " << ret.getDescription();
        }
    }
    if (status == Status::SUCCESS) {
        notifyCurrentPortStatus();
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::enableUsbDataWhileDocked(const std::string& in_portName,
                                                   int64_t in_transactionId) {
    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyEnableUsbDataWhileDockedStatus(in_portName, Status::NOT_SUPPORTED,
                                                            in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyEnableUsbDataWhileDockedStatus error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::limitPowerTransfer(const std::string& in_portName, bool /*in_limit*/,
                                             int64_t in_transactionId) {
    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret = cb->notifyLimitPowerTransferStatus(in_portName, false, Status::NOT_SUPPORTED,
                                                      in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyLimitPowerTransferStatus error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::resetUsbPort(const std::string& in_portName, int64_t in_transactionId) {
    auto cb = getCallback();
    if (cb != nullptr) {
        auto ret =
                cb->notifyResetUsbPortStatus(in_portName, Status::NOT_SUPPORTED, in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyResetUsbPortStatus error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Usb::queryStaticPortInformation(const std::string& in_portName,
                                                     int64_t in_transactionId) {
    auto cb = getCallback();
    if (cb != nullptr) {
        StaticPortInformation info;
        auto ret = cb->notifyQueryStaticPortInformation(in_portName, info, Status::NOT_SUPPORTED,
                                                        in_transactionId);
        if (!ret.isOk()) {
            LOG(ERROR) << "notifyQueryStaticPortInformation error: " << ret.getDescription();
        }
    }
    return ::ndk::ScopedAStatus::ok();
}

void Usb::startMonitor() {
    std::lock_guard<std::mutex> lock(mMonitorMutex);
    if (mMonitorThread.joinable()) return;

    mWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (mWakeFd < 0) {
        PLOG(ERROR) << "eventfd failed";
        return;
    }
    mStopMonitor.store(false);
    mMonitorThread = std::thread(&Usb::monitorLoop, this);
}

void Usb::stopMonitor() {
    std::thread toJoin;
    int wakeFd = -1;
    {
        std::lock_guard<std::mutex> lock(mMonitorMutex);
        mStopMonitor.store(true);
        wakeFd = mWakeFd;
        if (wakeFd >= 0) signalEventFd(wakeFd);
        toJoin = std::move(mMonitorThread);
    }

    if (toJoin.joinable()) {
        toJoin.join();
    }

    std::lock_guard<std::mutex> lock(mMonitorMutex);
    if (mWakeFd >= 0) {
        close(mWakeFd);
        mWakeFd = -1;
    }
}

void Usb::handleUeventMessage(const char* buf, size_t len) {
    bool isTypec = false;
    bool isPartner = false;
    std::string action;
    std::string portName;

    size_t offset = 0;
    while (offset < len) {
        const char* field = buf + offset;
        const size_t flen = strnlen(field, len - offset);
        if (flen == 0) break;

        if (strcmp(field, "SUBSYSTEM=typec") == 0) {
            isTypec = true;
        } else if (strncmp(field, "DEVTYPE=typec_", 14) == 0) {
            isTypec = true;
            if (strcmp(field, "DEVTYPE=typec_partner") == 0) {
                isPartner = true;
            }
        } else if (strncmp(field, "ACTION=", 7) == 0) {
            action = field + 7;
        } else if (strncmp(field, "TYPEC_PORT=", 11) == 0) {
            portName = field + 11;
        } else if (strncmp(field, "DEVPATH=", 8) == 0) {
            const std::string devpath(field + 8);
            const size_t pos = devpath.find("/typec/port");
            if (pos != std::string::npos) {
                const size_t start = pos + 7;
                size_t end = start + 4;
                while (end < devpath.size() && devpath[end] >= '0' && devpath[end] <= '9') {
                    end++;
                }
                if (end > start + 4) {
                    portName = devpath.substr(start, end - start);
                }
                if (devpath.find("-partner", end) != std::string::npos) {
                    isPartner = true;
                }
            }
        }

        offset += flen + 1;
    }

    if (!isTypec) return;

    if (isPartner && action == "add") {
        LOG(INFO) << "Type-C partner attached (" << portName << ")";
        {
            std::lock_guard<std::mutex> lock(mPartnerMutex);
            mPartnerAdded = true;
        }
        mPartnerCv.notify_all();
    }

    if (isPartner && action == "remove" && isValidPortName(portName)) {
        LOG(INFO) << "Type-C partner detached (" << portName << ")";
        if (mRoleSwitchMutex.try_lock()) {
            restoreDualRoleIfNeeded(portName);
            mRoleSwitchMutex.unlock();
        }
    }

    notifyCurrentPortStatus();
}

void Usb::monitorLoop() {
    const int ueventFd = openUeventSocket();
    if (ueventFd < 0) return;

    char buf[kUeventBufSize + 2];
    while (!mStopMonitor.load()) {
        struct pollfd fds[2] = {
                {mWakeFd, POLLIN, 0},
                {ueventFd, POLLIN, 0},
        };
        const int rc = poll(fds, 2, -1);
        if (rc < 0) {
            if (errno != EINTR) {
                PLOG(ERROR) << "Type-C uevent poll failed";
                usleep(100000);
            }
            continue;
        }

        if (fds[0].revents & POLLIN) {
            drainEventFd(mWakeFd);
        }

        if (fds[1].revents & POLLIN) {
            for (;;) {
                const ssize_t n = recv(ueventFd, buf, kUeventBufSize, 0);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                buf[n] = '\0';
                buf[n + 1] = '\0';
                handleUeventMessage(buf, static_cast<size_t>(n));
            }
        }
    }

    close(ueventFd);
}

}  // namespace usb
}  // namespace hardware
}  // namespace android
}  // namespace aidl
