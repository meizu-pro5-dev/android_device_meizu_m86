/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#define LOG_TAG "WifiHAL"

#include <errno.h>
#include <fcntl.h>
#include <linux/ethtool.h>
#include <linux/genetlink.h>
#include <linux/nl80211.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <netlink/attr.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/msg.h>
#include <netlink/netlink.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <log/log.h>
#include <hardware_legacy/wifi_hal.h>

#ifndef BIT
#define BIT(x) (1U << (x))
#endif

namespace {

constexpr const char* kPrimaryIfaceName = "wlan0";
constexpr int kDriverReadyPollIntervalUs = 50 * 1000;
constexpr int kDriverReadyTimeoutMs = 5000;
constexpr int kEventLoopStopTimeoutMs = 500;
constexpr uint16_t kHtCapSupWidth2040 = 0x0002;

struct BandCaps {
    bool ht40 = false;
    bool vht80 = false;
};

struct ChannelInfo {
    uint32_t freq = 0;
    int band_idx = -1;
    bool no_ir = false;
    bool radar = false;
    bool indoor_only = false;
    bool no_ht40_minus = false;
    bool no_ht40_plus = false;
    bool no_80mhz = false;
    wifi_channel_width max_width = WIFI_CHAN_WIDTH_20;
};

struct WiphySnapshot {
    bool has_2g = false;
    bool has_5g = false;
    bool has_6g = false;
    std::map<uint32_t, ChannelInfo> channels;
};

wifi_error mapErrnoToWifiError(int err) {
    if (err >= 0) return WIFI_SUCCESS;
    switch (-err) {
        case EOPNOTSUPP:
            return WIFI_ERROR_NOT_SUPPORTED;
        case EINVAL:
        case ERANGE:
            return WIFI_ERROR_INVALID_ARGS;
        case EBUSY:
        case EAGAIN:
            return WIFI_ERROR_BUSY;
        case ENOMEM:
            return WIFI_ERROR_OUT_OF_MEMORY;
        case ETIMEDOUT:
            return WIFI_ERROR_TIMED_OUT;
        case ENODEV:
        case ENOENT:
            return WIFI_ERROR_NOT_AVAILABLE;
        default:
            return WIFI_ERROR_UNKNOWN;
    }
}

void closeIfValid(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

bool setFdFlags(int fd, int fd_flags, int status_flags) {
    if (fd_flags != 0 && ::fcntl(fd, F_SETFD, fd_flags) != 0) return false;
    if (status_flags != 0) {
        int cur = ::fcntl(fd, F_GETFL, 0);
        if (cur < 0 || ::fcntl(fd, F_SETFL, cur | status_flags) != 0) return false;
    }
    return true;
}

bool createPipePair(int pipe_fds[2], bool nonblock_write) {
    if (::pipe(pipe_fds) != 0) return false;
    if (!setFdFlags(pipe_fds[0], FD_CLOEXEC, O_NONBLOCK) ||
        !setFdFlags(pipe_fds[1], FD_CLOEXEC, nonblock_write ? O_NONBLOCK : 0)) {
        closeIfValid(pipe_fds[0]);
        closeIfValid(pipe_fds[1]);
        return false;
    }
    return true;
}

bool isIsoAlpha2(const char* code) {
    return code && std::isalpha(static_cast<unsigned char>(code[0])) &&
           std::isalpha(static_cast<unsigned char>(code[1]));
}

}  // namespace

struct wifi_interface_info {
    wifi_handle handle = nullptr;
    std::string name;
    unsigned int ifindex = 0;
    std::mutex cb_lock;
    wifi_event_handler event_handler{};
    bool has_event_handler = false;
};

struct wifi_info {
    std::mutex cmd_lock;
    std::mutex ifaces_lock;
    std::mutex lifecycle_lock;
    std::condition_variable lifecycle_cv;

    struct nl_sock* cmd_sock = nullptr;
    struct nl_sock* event_sock = nullptr;
    int nl80211_family_id = -1;
    int cleanup_pipe[2] = {-1, -1};
    int notify_pipe[2] = {-1, -1};
    char last_country_code[2] = {0, 0};
    bool has_last_country_code = false;

    bool event_loop_running = false;
    std::atomic<bool> stop_requested{false};

    std::vector<std::unique_ptr<wifi_interface_info>> ifaces;
    std::vector<wifi_interface_handle> iface_handles;
};

namespace {

wifi_info* asWifiInfo(wifi_handle h) {
    return reinterpret_cast<wifi_info*>(h);
}

wifi_interface_info* asIfaceInfo(wifi_interface_handle h) {
    return reinterpret_cast<wifi_interface_info*>(h);
}

struct NlSyncContext {
    int err = 1;
    std::function<int(struct nl_msg*)> valid_cb;
};

int onNlValid(struct nl_msg* msg, void* arg) {
    auto* ctx = static_cast<NlSyncContext*>(arg);
    if (ctx->valid_cb) {
        return ctx->valid_cb(msg);
    }
    return NL_OK;
}

int onNlFinish(struct nl_msg* /*msg*/, void* arg) {
    auto* ctx = static_cast<NlSyncContext*>(arg);
    ctx->err = 0;
    return NL_SKIP;
}

int onNlAck(struct nl_msg* /*msg*/, void* arg) {
    auto* ctx = static_cast<NlSyncContext*>(arg);
    ctx->err = 0;
    return NL_STOP;
}

int onNlErr(struct sockaddr_nl* /*nla*/, struct nlmsgerr* nlerr, void* arg) {
    auto* ctx = static_cast<NlSyncContext*>(arg);
    ctx->err = nlerr->error;
    return NL_STOP;
}

int sendNlSync(wifi_info* info, struct nl_msg* msg, std::function<int(struct nl_msg*)> valid_cb) {
    std::lock_guard<std::mutex> lock(info->cmd_lock);
    if (!info->cmd_sock) return -ENODEV;

    struct nl_cb* cb = nl_cb_alloc(NL_CB_DEFAULT);
    if (!cb) return -ENOMEM;

    NlSyncContext ctx;
    ctx.valid_cb = std::move(valid_cb);
    nl_cb_set(cb, NL_CB_VALID, NL_CB_CUSTOM, onNlValid, &ctx);
    nl_cb_set(cb, NL_CB_FINISH, NL_CB_CUSTOM, onNlFinish, &ctx);
    nl_cb_set(cb, NL_CB_ACK, NL_CB_CUSTOM, onNlAck, &ctx);
    nl_cb_err(cb, NL_CB_CUSTOM, onNlErr, &ctx);

    int ret = nl_send_auto(info->cmd_sock, msg);
    if (ret < 0) {
        nl_cb_put(cb);
        return ret;
    }

    while (ctx.err > 0) {
        int recv_ret = nl_recvmsgs(info->cmd_sock, cb);
        if (recv_ret < 0) {
            ctx.err = recv_ret;
            break;
        }
    }

    nl_cb_put(cb);
    return ctx.err;
}

int resolveNl80211MulticastGroup(wifi_info* info, const char* group_name) {
    struct nl_msg* msg = nlmsg_alloc();
    if (!msg) return -ENOMEM;

    if (!genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, GENL_ID_CTRL, 0, 0, CTRL_CMD_GETFAMILY, 0) ||
        nla_put_string(msg, CTRL_ATTR_FAMILY_NAME, "nl80211") != 0) {
        nlmsg_free(msg);
        return -ENOMEM;
    }

    int group_id = -ENOENT;
    int err = sendNlSync(info, msg, [group_name, &group_id](struct nl_msg* reply) -> int {
        struct nlattr* tb[CTRL_ATTR_MAX + 1]{};
        struct genlmsghdr* gnlh = static_cast<struct genlmsghdr*>(nlmsg_data(nlmsg_hdr(reply)));
        nla_parse(tb, CTRL_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0), nullptr);
        if (!tb[CTRL_ATTR_MCAST_GROUPS]) return NL_SKIP;

        struct nlattr* mcgrp = nullptr;
        int rem = 0;
        nla_for_each_nested(mcgrp, tb[CTRL_ATTR_MCAST_GROUPS], rem) {
            struct nlattr* tb_grp[CTRL_ATTR_MCAST_GRP_MAX + 1]{};
            nla_parse_nested(tb_grp, CTRL_ATTR_MCAST_GRP_MAX, mcgrp, nullptr);
            if (!tb_grp[CTRL_ATTR_MCAST_GRP_NAME] || !tb_grp[CTRL_ATTR_MCAST_GRP_ID]) continue;
            const char* name = nla_get_string(tb_grp[CTRL_ATTR_MCAST_GRP_NAME]);
            if (name && std::strcmp(name, group_name) == 0) {
                group_id = static_cast<int>(nla_get_u32(tb_grp[CTRL_ATTR_MCAST_GRP_ID]));
                break;
            }
        }
        return NL_OK;
    });

    nlmsg_free(msg);
    if (err < 0) return err;
    return group_id;
}

void refreshInterfacesLocked(wifi_info* info) {
    info->iface_handles.clear();

    auto ensure_iface = [info](const char* name) {
        unsigned int idx = if_nametoindex(name);
        auto it = std::find_if(info->ifaces.begin(), info->ifaces.end(),
                               [name](const auto& item) { return item->name == name; });
        if (idx == 0) {
            if (it != info->ifaces.end()) {
                info->ifaces.erase(it);
            }
            return;
        }
        if (it == info->ifaces.end()) {
            auto iface = std::make_unique<wifi_interface_info>();
            iface->handle = reinterpret_cast<wifi_handle>(info);
            iface->name = name;
            iface->ifindex = idx;
            info->ifaces.push_back(std::move(iface));
        } else {
            (*it)->ifindex = idx;
        }
    };

    // Keep tracked dynamically-created interfaces synced, and always probe primary/AP names.
    std::vector<std::string> known_names = {kPrimaryIfaceName, "wlan1", "ap0"};
    for (const auto& existing : info->ifaces) {
        if (std::find(known_names.begin(), known_names.end(), existing->name) == known_names.end()) {
            known_names.push_back(existing->name);
        }
    }
    for (const auto& name : known_names) {
        ensure_iface(name.c_str());
    }
    for (const auto& iface : info->ifaces) {
        info->iface_handles.push_back(reinterpret_cast<wifi_interface_handle>(iface.get()));
    }
}

wifi_error queryWiphyInfo(wifi_info* info, WiphySnapshot* snapshot) {
    struct nl_msg* msg = nlmsg_alloc();
    if (!msg) return WIFI_ERROR_OUT_OF_MEMORY;

    if (!genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, info->nl80211_family_id, 0, NLM_F_DUMP,
                     NL80211_CMD_GET_WIPHY, 0) ||
        nla_put_flag(msg, NL80211_ATTR_SPLIT_WIPHY_DUMP) != 0 ||
        nla_put_u32(msg, NL80211_ATTR_WIPHY, 0) != 0) {
        nlmsg_free(msg);
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    std::map<int, BandCaps> band_caps;
    int err = sendNlSync(info, msg, [snapshot, &band_caps](struct nl_msg* reply) -> int {
        struct nlattr* tb[NL80211_ATTR_MAX + 1]{};
        struct genlmsghdr* gnlh = static_cast<struct genlmsghdr*>(nlmsg_data(nlmsg_hdr(reply)));
        nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0),
                  nullptr);
        if (!tb[NL80211_ATTR_WIPHY_BANDS]) return NL_OK;

        struct nlattr* nl_band = nullptr;
        int rem_band = 0;
        nla_for_each_nested(nl_band, tb[NL80211_ATTR_WIPHY_BANDS], rem_band) {
            int band_idx = nla_type(nl_band);
            struct nlattr* tb_band[NL80211_BAND_ATTR_MAX + 1]{};
            nla_parse_nested(tb_band, NL80211_BAND_ATTR_MAX, nl_band, nullptr);

            // Split wiphy dumps carry HT/VHT capabilities in an earlier message than FREQS.
            BandCaps& caps = band_caps[band_idx];
            if (tb_band[NL80211_BAND_ATTR_HT_CAPA]) {
                uint16_t ht_capa = nla_get_u16(tb_band[NL80211_BAND_ATTR_HT_CAPA]);
                caps.ht40 = (ht_capa & kHtCapSupWidth2040) != 0;
            }
            if (tb_band[NL80211_BAND_ATTR_VHT_CAPA] &&
                nla_get_u32(tb_band[NL80211_BAND_ATTR_VHT_CAPA]) != 0) {
                caps.vht80 = true;
            }

            if (!tb_band[NL80211_BAND_ATTR_FREQS]) continue;

            struct nlattr* nl_freq = nullptr;
            int rem_freq = 0;
            nla_for_each_nested(nl_freq, tb_band[NL80211_BAND_ATTR_FREQS], rem_freq) {
                struct nlattr* tb_freq[NL80211_FREQUENCY_ATTR_MAX + 1]{};
                nla_parse_nested(tb_freq, NL80211_FREQUENCY_ATTR_MAX, nl_freq, nullptr);
                if (!tb_freq[NL80211_FREQUENCY_ATTR_FREQ]) continue;
                if (tb_freq[NL80211_FREQUENCY_ATTR_DISABLED]) continue;

                uint32_t freq = nla_get_u32(tb_freq[NL80211_FREQUENCY_ATTR_FREQ]);
                if (freq >= 2400 && freq <= 2499) {
                    snapshot->has_2g = true;
                } else if (freq >= 4900 && freq <= 5900) {
                    snapshot->has_5g = true;
                } else if (freq >= 5925 && freq <= 7125) {
                    snapshot->has_6g = true;
                }

                ChannelInfo& ch = snapshot->channels[freq];
                ch.freq = freq;
                ch.band_idx = band_idx;
                ch.no_ir = tb_freq[NL80211_FREQUENCY_ATTR_NO_IR] != nullptr;
                ch.radar = tb_freq[NL80211_FREQUENCY_ATTR_RADAR] != nullptr;
                ch.indoor_only = tb_freq[NL80211_FREQUENCY_ATTR_INDOOR_ONLY] != nullptr;
                ch.no_ht40_minus = tb_freq[NL80211_FREQUENCY_ATTR_NO_HT40_MINUS] != nullptr;
                ch.no_ht40_plus = tb_freq[NL80211_FREQUENCY_ATTR_NO_HT40_PLUS] != nullptr;
                ch.no_80mhz = tb_freq[NL80211_FREQUENCY_ATTR_NO_80MHZ] != nullptr;
            }
        }
        return NL_OK;
    });

    nlmsg_free(msg);
    if (err < 0) {
        ALOGE("NL80211_CMD_GET_WIPHY failed: %s (%d)", strerror(-err), err);
        return mapErrnoToWifiError(err);
    }

    for (auto& [freq, ch] : snapshot->channels) {
        const BandCaps caps = band_caps[ch.band_idx];
        wifi_channel_width width = WIFI_CHAN_WIDTH_20;
        if (caps.ht40 && !(ch.no_ht40_minus && ch.no_ht40_plus)) {
            width = WIFI_CHAN_WIDTH_40;
        }
        if (freq >= 4900 && caps.vht80 && !ch.no_80mhz && width >= WIFI_CHAN_WIDTH_40) {
            width = WIFI_CHAN_WIDTH_80;
        }
        ch.max_width = width;
    }
    return WIFI_SUCCESS;
}

void notifyCountryCodeChanged(wifi_info* info, char c0, char c1) {
    char code[2] = {
            static_cast<char>(std::toupper(static_cast<unsigned char>(c0))),
            static_cast<char>(std::toupper(static_cast<unsigned char>(c1))),
    };
    if (!isIsoAlpha2(code)) return;

    std::lock_guard<std::mutex> lk(info->ifaces_lock);
    info->last_country_code[0] = code[0];
    info->last_country_code[1] = code[1];
    info->has_last_country_code = true;
    for (const auto& iface : info->ifaces) {
        std::lock_guard<std::mutex> cb_lk(iface->cb_lock);
        if (iface->has_event_handler && iface->event_handler.on_country_code_changed) {
            iface->event_handler.on_country_code_changed(code);
        }
    }
}

void queueCountryCodeNotificationLocked(wifi_info* info, char c0, char c1) {
    if (info->notify_pipe[1] >= 0) {
        char buf[2] = {c0, c1};
        ssize_t ignored = ::write(info->notify_pipe[1], buf, sizeof(buf));
        (void)ignored;
    }
}

int onEventMsg(struct nl_msg* msg, void* arg) {
    auto* info = static_cast<wifi_info*>(arg);
    struct genlmsghdr* gnlh = static_cast<struct genlmsghdr*>(nlmsg_data(nlmsg_hdr(msg)));
    if (!gnlh) return NL_OK;

    if (gnlh->cmd == NL80211_CMD_REG_CHANGE || gnlh->cmd == NL80211_CMD_WIPHY_REG_CHANGE) {
        struct nlattr* tb[NL80211_ATTR_MAX + 1]{};
        nla_parse(tb, NL80211_ATTR_MAX, genlmsg_attrdata(gnlh, 0), genlmsg_attrlen(gnlh, 0),
                  nullptr);
        if (tb[NL80211_ATTR_REG_ALPHA2]) {
            const char* alpha2 = nla_get_string(tb[NL80211_ATTR_REG_ALPHA2]);
            // Ignore brcmfmac custom "99" and world "00" regdom events so WifiCountryCode
            // never gets poisoned with a non-ISO3166 country code.
            if (alpha2 && std::strlen(alpha2) >= 2 && isIsoAlpha2(alpha2)) {
                notifyCountryCodeChanged(info, alpha2[0], alpha2[1]);
            }
        }
    }
    return NL_OK;
}

int mapIfaceTypeToNl80211(wifi_interface_type iface_type, uint32_t* nl_type) {
    switch (iface_type) {
        case WIFI_INTERFACE_TYPE_STA:
            *nl_type = NL80211_IFTYPE_STATION;
            return 0;
        case WIFI_INTERFACE_TYPE_AP:
            *nl_type = NL80211_IFTYPE_AP;
            return 0;
        case WIFI_INTERFACE_TYPE_P2P:
            *nl_type = NL80211_IFTYPE_P2P_DEVICE;
            return 0;
        default:
            return -EOPNOTSUPP;
    }
}

void cleanupInfo(wifi_info* info) {
    if (!info) return;
    if (info->cmd_sock) {
        nl_socket_free(info->cmd_sock);
        info->cmd_sock = nullptr;
    }
    if (info->event_sock) {
        nl_socket_free(info->event_sock);
        info->event_sock = nullptr;
    }
    closeIfValid(info->cleanup_pipe[0]);
    closeIfValid(info->cleanup_pipe[1]);
    closeIfValid(info->notify_pipe[0]);
    closeIfValid(info->notify_pipe[1]);
    delete info;
}

// --- Legacy Wi-Fi HAL C API implementations ---

wifi_error m86_wifi_wait_for_driver_ready() {
    std::string sysfs_path = std::string("/sys/class/net/") + kPrimaryIfaceName;
    const int max_attempts = (kDriverReadyTimeoutMs * 1000) / kDriverReadyPollIntervalUs;
    for (int i = 0; i < max_attempts; ++i) {
        struct stat st{};
        if (::stat(sysfs_path.c_str(), &st) == 0 && if_nametoindex(kPrimaryIfaceName) != 0) {
            return WIFI_SUCCESS;
        }
        ::usleep(kDriverReadyPollIntervalUs);
    }
    ALOGE("Timed out waiting for %s netdev", kPrimaryIfaceName);
    return WIFI_ERROR_TIMED_OUT;
}

wifi_error m86_wifi_initialize(wifi_handle* handle) {
    if (!handle) return WIFI_ERROR_INVALID_ARGS;

    auto info = std::make_unique<wifi_info>();
    if (!createPipePair(info->cleanup_pipe, false) || !createPipePair(info->notify_pipe, true)) {
        ALOGE("pipe creation failed: %s", strerror(errno));
        cleanupInfo(info.release());
        return WIFI_ERROR_UNKNOWN;
    }

    info->cmd_sock = nl_socket_alloc();
    info->event_sock = nl_socket_alloc();
    if (!info->cmd_sock || !info->event_sock) {
        cleanupInfo(info.release());
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    if (nl_connect(info->cmd_sock, NETLINK_GENERIC) != 0 ||
        nl_connect(info->event_sock, NETLINK_GENERIC) != 0) {
        ALOGE("nl_connect(NETLINK_GENERIC) failed");
        cleanupInfo(info.release());
        return WIFI_ERROR_UNKNOWN;
    }

    info->nl80211_family_id = genl_ctrl_resolve(info->cmd_sock, "nl80211");
    if (info->nl80211_family_id < 0) {
        ALOGE("Failed to resolve nl80211 family: %d", info->nl80211_family_id);
        cleanupInfo(info.release());
        return WIFI_ERROR_NOT_AVAILABLE;
    }

    int reg_grp = resolveNl80211MulticastGroup(info.get(), "regulatory");
    if (reg_grp >= 0) {
        if (nl_socket_add_membership(info->event_sock, reg_grp) < 0) {
            ALOGW("Failed to join nl80211 regulatory multicast group");
        }
    }

    nl_socket_disable_seq_check(info->event_sock);
    nl_socket_modify_cb(info->event_sock, NL_CB_VALID, NL_CB_CUSTOM, onEventMsg, info.get());
    setFdFlags(nl_socket_get_fd(info->event_sock), 0, O_NONBLOCK);

    {
        std::lock_guard<std::mutex> lk(info->ifaces_lock);
        refreshInterfacesLocked(info.get());
        if (info->iface_handles.empty()) {
            ALOGE("No Wi-Fi interfaces found");
            cleanupInfo(info.release());
            return WIFI_ERROR_NOT_AVAILABLE;
        }
    }

    *handle = reinterpret_cast<wifi_handle>(info.release());
    ALOGI("Initialized standard mainline nl80211 Wi-Fi HAL");
    return WIFI_SUCCESS;
}

void m86_wifi_event_loop(wifi_handle handle) {
    wifi_info* info = asWifiInfo(handle);
    if (!info) return;

    {
        std::lock_guard<std::mutex> lk(info->lifecycle_lock);
        info->event_loop_running = true;
    }

    struct pollfd fds[3]{};
    fds[0].fd = nl_socket_get_fd(info->event_sock);
    fds[0].events = POLLIN;
    fds[1].fd = info->cleanup_pipe[0];
    fds[1].events = POLLIN;
    fds[2].fd = info->notify_pipe[0];
    fds[2].events = POLLIN;

    while (!info->stop_requested.load()) {
        int ret = ::poll(fds, 3, -1);
        if (ret < 0) {
            if (errno == EINTR) continue;
            ALOGE("poll error in wifi_event_loop: %s", strerror(errno));
            break;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            char buf[32];
            while (::read(info->cleanup_pipe[0], buf, sizeof(buf)) > 0) {
            }
            break;
        }
        if (fds[2].revents & POLLIN) {
            char code[2]{};
            while (::read(info->notify_pipe[0], code, sizeof(code)) == sizeof(code)) {
                notifyCountryCodeChanged(info, code[0], code[1]);
            }
        }
        if (fds[0].revents & POLLIN) {
            nl_recvmsgs_default(info->event_sock);
        }
    }

    {
        std::lock_guard<std::mutex> lk(info->lifecycle_lock);
        info->event_loop_running = false;
        info->lifecycle_cv.notify_all();
    }
}

void m86_wifi_cleanup(wifi_handle handle, wifi_cleaned_up_handler cleaned_up_handler) {
    wifi_info* info = asWifiInfo(handle);
    if (!info) return;

    info->stop_requested.store(true);
    if (info->cleanup_pipe[1] >= 0) {
        char byte = 1;
        ssize_t ignored = ::write(info->cleanup_pipe[1], &byte, sizeof(byte));
        (void)ignored;
    }

    {
        std::unique_lock<std::mutex> lk(info->lifecycle_lock);
        info->lifecycle_cv.wait_for(lk, std::chrono::milliseconds(kEventLoopStopTimeoutMs),
                                    [info]() { return !info->event_loop_running; });
    }

    if (cleaned_up_handler) {
        cleaned_up_handler(handle);
    }
    cleanupInfo(info);
}

wifi_error m86_wifi_get_ifaces(wifi_handle handle, int* num_ifaces,
                               wifi_interface_handle** ifaces) {
    wifi_info* info = asWifiInfo(handle);
    if (!info || !num_ifaces || !ifaces) return WIFI_ERROR_INVALID_ARGS;

    std::lock_guard<std::mutex> lk(info->ifaces_lock);
    refreshInterfacesLocked(info);
    *num_ifaces = static_cast<int>(info->iface_handles.size());
    *ifaces = info->iface_handles.data();
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_iface_name(wifi_interface_handle iface, char* name, size_t size) {
    wifi_interface_info* if_info = asIfaceInfo(iface);
    if (!if_info || !name || size == 0) return WIFI_ERROR_INVALID_ARGS;
    if (if_info->name.size() + 1 > size) return WIFI_ERROR_INVALID_ARGS;
    std::memcpy(name, if_info->name.c_str(), if_info->name.size() + 1);
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_virtual_interface_create(wifi_handle handle, const char* ifname,
                                             wifi_interface_type iface_type) {
    wifi_info* info = asWifiInfo(handle);
    if (!info || !ifname || ifname[0] == '\0') return WIFI_ERROR_INVALID_ARGS;

    if (if_nametoindex(ifname) != 0) {
        std::lock_guard<std::mutex> lk(info->ifaces_lock);
        refreshInterfacesLocked(info);
        return WIFI_SUCCESS;
    }

    uint32_t nl_iftype = 0;
    int map_err = mapIfaceTypeToNl80211(iface_type, &nl_iftype);
    if (map_err != 0) return mapErrnoToWifiError(map_err);

    struct nl_msg* msg = nlmsg_alloc();
    if (!msg) return WIFI_ERROR_OUT_OF_MEMORY;

    if (!genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, info->nl80211_family_id, 0, 0,
                     NL80211_CMD_NEW_INTERFACE, 0) ||
        nla_put_u32(msg, NL80211_ATTR_WIPHY, 0) != 0 ||
        nla_put_string(msg, NL80211_ATTR_IFNAME, ifname) != 0 ||
        nla_put_u32(msg, NL80211_ATTR_IFTYPE, nl_iftype) != 0) {
        nlmsg_free(msg);
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    int err = sendNlSync(info, msg, nullptr);
    nlmsg_free(msg);
    if (err < 0 && -err != EEXIST) {
        ALOGE("Failed to create virtual interface %s (type=%d): %s (%d)", ifname, iface_type,
              strerror(-err), err);
        return mapErrnoToWifiError(err);
    }

    std::lock_guard<std::mutex> lk(info->ifaces_lock);
    refreshInterfacesLocked(info);
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_virtual_interface_delete(wifi_handle handle, const char* ifname) {
    wifi_info* info = asWifiInfo(handle);
    if (!info || !ifname || ifname[0] == '\0') return WIFI_ERROR_INVALID_ARGS;

    if (std::strcmp(ifname, kPrimaryIfaceName) == 0) {
        return WIFI_SUCCESS;
    }

    unsigned int ifindex = if_nametoindex(ifname);
    if (ifindex == 0) {
        return WIFI_SUCCESS;
    }

    struct nl_msg* msg = nlmsg_alloc();
    if (!msg) return WIFI_ERROR_OUT_OF_MEMORY;

    if (!genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, info->nl80211_family_id, 0, 0,
                     NL80211_CMD_DEL_INTERFACE, 0) ||
        nla_put_u32(msg, NL80211_ATTR_IFINDEX, ifindex) != 0) {
        nlmsg_free(msg);
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    int err = sendNlSync(info, msg, nullptr);
    nlmsg_free(msg);
    if (err < 0 && -err != ENODEV) {
        ALOGE("Failed to delete virtual interface %s: %s (%d)", ifname, strerror(-err), err);
        return mapErrnoToWifiError(err);
    }

    std::lock_guard<std::mutex> lk(info->ifaces_lock);
    refreshInterfacesLocked(info);
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_set_country_code(wifi_interface_handle handle, const char* country_code) {
    wifi_interface_info* if_info = asIfaceInfo(handle);
    if (!if_info || !if_info->handle || !country_code || std::strlen(country_code) < 2) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    char alpha2[3] = {
            static_cast<char>(std::toupper(static_cast<unsigned char>(country_code[0]))),
            static_cast<char>(std::toupper(static_cast<unsigned char>(country_code[1]))),
            '\0',
    };
    const bool is_world = (alpha2[0] == '0' && alpha2[1] == '0');
    if (!isIsoAlpha2(alpha2) && !is_world) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    wifi_info* info = asWifiInfo(if_info->handle);
    struct nl_msg* msg = nlmsg_alloc();
    if (!msg) return WIFI_ERROR_OUT_OF_MEMORY;

    if (!genlmsg_put(msg, NL_AUTO_PORT, NL_AUTO_SEQ, info->nl80211_family_id, 0, 0,
                     NL80211_CMD_REQ_SET_REG, 0) ||
        nla_put_string(msg, NL80211_ATTR_REG_ALPHA2, alpha2) != 0) {
        nlmsg_free(msg);
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    int err = sendNlSync(info, msg, nullptr);
    nlmsg_free(msg);
    if (err < 0 && err != -EALREADY) {
        ALOGE("NL80211_CMD_REQ_SET_REG(%s) failed: %s (%d)", alpha2, strerror(-err), err);
        return mapErrnoToWifiError(err);
    }

    if (isIsoAlpha2(alpha2)) {
        std::lock_guard<std::mutex> lk(info->ifaces_lock);
        info->last_country_code[0] = alpha2[0];
        info->last_country_code[1] = alpha2[1];
        info->has_last_country_code = true;
        queueCountryCodeNotificationLocked(info, alpha2[0], alpha2[1]);
    }
    ALOGI("Set regulatory country code to %s via nl80211%s", alpha2,
          err == -EALREADY ? " (already active)" : "");
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_usable_channels(wifi_handle handle, u32 band_mask, u32 iface_mode_mask,
                                        u32 /*filter_mask*/, u32 max_size, u32* size,
                                        wifi_usable_channel* channels) {
    wifi_info* info = asWifiInfo(handle);
    if (!info || !size || (max_size > 0 && !channels)) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    WiphySnapshot snapshot;
    wifi_error status = queryWiphyInfo(info, &snapshot);
    if (status != WIFI_SUCCESS) {
        return status;
    }

    u32 count = 0;
    for (const auto& [freq, ch] : snapshot.channels) {
        u32 ch_band = 0;
        if (freq >= 2400 && freq <= 2499) {
            ch_band = WLAN_MAC_2_4_BAND;
        } else if (freq >= 4900 && freq <= 5900) {
            ch_band = WLAN_MAC_5_0_BAND;
        } else if (freq >= 5925 && freq <= 7125) {
            ch_band = WLAN_MAC_6_0_BAND;
        } else {
            continue;
        }
        if (band_mask != 0 && (band_mask & ch_band) == 0) {
            continue;
        }

        u32 allowed_modes = BIT(WIFI_INTERFACE_STA) | BIT(WIFI_INTERFACE_P2P_CLIENT);
        if (!ch.no_ir && !ch.radar && !ch.indoor_only) {
            allowed_modes |= BIT(WIFI_INTERFACE_SOFTAP) | BIT(WIFI_INTERFACE_P2P_GO) |
                             BIT(WIFI_INTERFACE_NAN);
        }
        if (!ch.no_ir) {
            allowed_modes |= BIT(WIFI_INTERFACE_TDLS);
        }

        u32 effective_modes = (iface_mode_mask != 0) ? (allowed_modes & iface_mode_mask)
                                                   : allowed_modes;
        if (effective_modes == 0) {
            continue;
        }
        if (count >= max_size) {
            break;
        }
        // BCM43455C0 FW 7.45.71.r8 supports VHT80 on STA but rejects 80 MHz in AP mode (-52).
        wifi_channel_width width = ch.max_width;
        if ((iface_mode_mask & (BIT(WIFI_INTERFACE_SOFTAP) | BIT(WIFI_INTERFACE_P2P_GO))) != 0 &&
            width > WIFI_CHAN_WIDTH_40) {
            width = WIFI_CHAN_WIDTH_40;
        }
        channels[count].freq = static_cast<wifi_channel>(freq);
        channels[count].width = width;
        channels[count].iface_mode_mask = effective_modes;
        ++count;
    }

    *size = count;
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_valid_channels(wifi_interface_handle handle, int band, int max_channels,
                                       wifi_channel* channels, int* num_channels) {
    wifi_interface_info* if_info = asIfaceInfo(handle);
    if (!if_info || !if_info->handle || !num_channels || max_channels < 0 ||
        (max_channels > 0 && !channels)) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    WiphySnapshot snapshot;
    wifi_error status = queryWiphyInfo(asWifiInfo(if_info->handle), &snapshot);
    if (status != WIFI_SUCCESS) {
        return status;
    }

    const bool want_2g = (band == WIFI_BAND_UNSPECIFIED) || ((band & WIFI_BAND_BG) != 0);
    const bool want_5g_nodfs = (band == WIFI_BAND_UNSPECIFIED) || ((band & WIFI_BAND_A) != 0);
    const bool want_5g_dfs = (band == WIFI_BAND_UNSPECIFIED) || ((band & WIFI_BAND_A_DFS) != 0);

    int count = 0;
    for (const auto& [freq, ch] : snapshot.channels) {
        bool match = false;
        if (freq >= 2400 && freq <= 2499) {
            match = want_2g;
        } else if (freq >= 4900 && freq <= 5900) {
            match = ch.radar ? want_5g_dfs : want_5g_nodfs;
        }
        if (!match) continue;
        if (count >= max_channels) break;
        channels[count++] = static_cast<wifi_channel>(freq);
    }

    *num_channels = count;
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_supported_feature_set(wifi_interface_handle handle, feature_set* set) {
    wifi_interface_info* if_info = asIfaceInfo(handle);
    if (!if_info || !if_info->handle || !set) return WIFI_ERROR_INVALID_ARGS;

    WiphySnapshot snapshot;
    feature_set features = WIFI_FEATURE_INFRA | WIFI_FEATURE_SOFT_AP | WIFI_FEATURE_P2P;
    if (queryWiphyInfo(asWifiInfo(if_info->handle), &snapshot) == WIFI_SUCCESS && snapshot.has_5g) {
        features |= WIFI_FEATURE_INFRA_5G;
    }
    *set = features;
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_chip_feature_set(wifi_handle handle, feature_set* set) {
    if (!handle || !set) return WIFI_ERROR_INVALID_ARGS;
    *set = 0;
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_chip_capabilities(wifi_handle handle,
                                          wifi_chip_capabilities* chip_capabilities) {
    if (!handle || !chip_capabilities) return WIFI_ERROR_INVALID_ARGS;
    *chip_capabilities = {};
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_supported_radio_combinations_matrix(
        wifi_handle handle, u32 max_size, u32* size,
        wifi_radio_combination_matrix* radio_combination_matrix) {
    wifi_info* info = asWifiInfo(handle);
    if (!info || !size || !radio_combination_matrix) return WIFI_ERROR_INVALID_ARGS;

    WiphySnapshot snapshot;
    wifi_error status = queryWiphyInfo(info, &snapshot);
    if (status != WIFI_SUCCESS) return status;

    std::vector<wlan_mac_band> bands;
    if (snapshot.has_2g) bands.push_back(WLAN_MAC_2_4_BAND);
    if (snapshot.has_5g) bands.push_back(WLAN_MAC_5_0_BAND);
    if (bands.empty()) return WIFI_ERROR_NOT_AVAILABLE;

    const size_t entry_size = sizeof(wifi_radio_combination) + sizeof(wifi_radio_configuration);
    const size_t needed_size = sizeof(wifi_radio_combination_matrix) + bands.size() * entry_size;
    if (needed_size > max_size) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    radio_combination_matrix->num_radio_combinations = static_cast<u32>(bands.size());
    u8* cursor = reinterpret_cast<u8*>(radio_combination_matrix->radio_combinations);
    for (wlan_mac_band band : bands) {
        auto* comb = reinterpret_cast<wifi_radio_combination*>(cursor);
        comb->num_radio_configurations = 1;
        comb->radio_configurations[0].band = band;
        comb->radio_configurations[0].antenna_cfg = WIFI_ANTENNA_1X1;
        cursor += entry_size;
    }

    *size = static_cast<u32>(needed_size);
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_set_iface_event_handler(wifi_request_id /*id*/, wifi_interface_handle iface,
                                            wifi_event_handler eh) {
    wifi_interface_info* if_info = asIfaceInfo(iface);
    if (!if_info || !if_info->handle) return WIFI_ERROR_INVALID_ARGS;
    {
        std::lock_guard<std::mutex> lk(if_info->cb_lock);
        if_info->event_handler = eh;
        if_info->has_event_handler = true;
    }
    wifi_info* info = asWifiInfo(if_info->handle);
    std::lock_guard<std::mutex> lk(info->ifaces_lock);
    if (info->has_last_country_code) {
        queueCountryCodeNotificationLocked(info, info->last_country_code[0],
                                           info->last_country_code[1]);
    }
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_reset_iface_event_handler(wifi_request_id /*id*/, wifi_interface_handle iface) {
    wifi_interface_info* if_info = asIfaceInfo(iface);
    if (!if_info) return WIFI_ERROR_INVALID_ARGS;
    std::lock_guard<std::mutex> lk(if_info->cb_lock);
    if_info->event_handler = {};
    if_info->has_event_handler = false;
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_driver_or_fw_version(wifi_interface_handle iface, char* buffer,
                                             int buffer_size, bool firmware) {
    wifi_interface_info* if_info = asIfaceInfo(iface);
    if (!if_info || !buffer || buffer_size <= 0) return WIFI_ERROR_INVALID_ARGS;

    int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return WIFI_ERROR_UNKNOWN;
    (void)setFdFlags(sock, FD_CLOEXEC, 0);

    struct ethtool_drvinfo drvinfo{};
    drvinfo.cmd = ETHTOOL_GDRVINFO;

    struct ifreq ifr{};
    std::snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", if_info->name.c_str());
    ifr.ifr_data = reinterpret_cast<char*>(&drvinfo);

    int ret = ::ioctl(sock, SIOCETHTOOL, &ifr);
    ::close(sock);
    if (ret < 0) {
        std::snprintf(buffer, static_cast<size_t>(buffer_size), "%s",
                      firmware ? "brcmfmac-fw" : "brcmfmac");
        return WIFI_SUCCESS;
    }

    if (firmware) {
        std::snprintf(buffer, static_cast<size_t>(buffer_size), "%s",
                      drvinfo.fw_version[0] != '\0' ? drvinfo.fw_version : "unknown");
    } else {
        std::snprintf(buffer, static_cast<size_t>(buffer_size), "%s %s", drvinfo.driver,
                      drvinfo.version);
    }
    return WIFI_SUCCESS;
}

wifi_error m86_wifi_get_driver_version(wifi_interface_handle iface, char* buffer, int buffer_size) {
    return m86_wifi_get_driver_or_fw_version(iface, buffer, buffer_size, false);
}

wifi_error m86_wifi_get_firmware_version(wifi_interface_handle iface, char* buffer,
                                         int buffer_size) {
    return m86_wifi_get_driver_or_fw_version(iface, buffer, buffer_size, true);
}

wifi_error m86_wifi_set_nodfs_flag(wifi_interface_handle handle, u32 /*nodfs*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_set_scanning_mac_oui(wifi_interface_handle handle, oui /*scan_oui*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_configure_nd_offload(wifi_interface_handle handle, u8 /*enable*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_set_scan_mode(wifi_interface_handle handle, bool /*enable*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_set_alert_handler(wifi_request_id /*id*/, wifi_interface_handle handle,
                                      wifi_alert_handler /*handler*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_reset_alert_handler(wifi_request_id /*id*/, wifi_interface_handle handle) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_set_subsystem_restart_handler(wifi_handle handle,
                                                  wifi_subsystem_restart_handler /*handler*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_set_radio_mode_change_handler(wifi_request_id /*id*/,
                                                  wifi_interface_handle handle,
                                                  wifi_radio_mode_change_handler /*eh*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

wifi_error m86_wifi_enable_sta_channel_for_peer_network(wifi_handle handle,
                                                        u32 /*channelCategoryEnableFlag*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

// IWifiStaIface::setDtimMultiplier() (framework screen-off path).
// Intentional no-op ack: the kernel already does DTIM skipping and RX filtering
// itself. Brcmfmac's brcmf_cfg80211_suspend() (kernel K8, 926eb6985 + cea5a5c15)
// programs bcn_li_dtim and the unicast-only RX packet filter on every system
// suspend (s2idle today, S2R later) and restores them on resume. The only knobs
// are the brcmfmac module params suspend_rx_filter and suspend_listen_interval.
// There is no nl80211/vendor command for a per-call DTIM multiplier, so
// re-implementing it here would only race the kernel suspend path.
wifi_error m86_wifi_set_dtim_config(wifi_interface_handle handle, u32 /*multiplier*/) {
    return handle ? WIFI_SUCCESS : WIFI_ERROR_INVALID_ARGS;
}

// STA+AP is legal for brcmfmac only as single-channel concurrency (SCC).
// Live `iw list` on BCM43455 fw 7.45.71 shows the combination
// "#{managed}<=1, #{AP}<=1, #{P2P-client}<=1, #{P2P-device}<=1, #channels<=1".
// Advertising it makes the framework keep STA up while starting a hotspot on
// wlan1. When the configured SoftAP band/channel differs from the STA channel,
// that AP start can fail where today the framework tears STA down first.
// Keep it off until a live STA+hotspot SCC test passes, then flip to true.
constexpr bool kAdvertiseStaApConcurrency = false;

// IWifiChip dynamic iface combinations (WifiChip::retrieveDynamicIfaceCombination).
// These mirror the brcmfmac wiphy combinations from brcmf_setup_ifmodes(),
// which builds two combos for p2p && !rsdb chips:
//   combo0: STA<=2 (mchan), P2P-device<=1, P2P-client/GO<=1, #channels<=2
//   combo1: STA<=1, AP<=1, P2P-client<=1, P2P-device<=1,     #channels<=1
// Android's P2P concurrency type is the p2p-dev iface (wpa_supplicant then
// creates the GO/GC group iface itself), so combo0 maps to STA<=1 + P2P<=1.
// Dual-STA is not advertised: no framework use case, and it would push the
// AP index to wlan2. The AP-only entry keeps today's single-AP hotspot behavior.
wifi_error m86_wifi_get_supported_iface_concurrency_matrix(
        wifi_handle handle, wifi_iface_concurrency_matrix* matrix) {
    if (!handle || !matrix) return WIFI_ERROR_INVALID_ARGS;
    *matrix = {};

    auto add_combo = [matrix](u32 max_ifaces,
                              std::initializer_list<wifi_iface_limit> limits) {
        if (matrix->num_iface_combinations >= MAX_IFACE_COMBINATIONS) return;
        wifi_iface_combination& comb = matrix->iface_combinations[matrix->num_iface_combinations];
        comb.max_ifaces = max_ifaces;
        for (const wifi_iface_limit& limit : limits) {
            if (comb.num_iface_limits >= MAX_IFACE_LIMITS) break;
            comb.iface_limits[comb.num_iface_limits++] = limit;
        }
        matrix->num_iface_combinations++;
    };

    // STA + P2P (Wi-Fi Direct while connected)
    add_combo(2, {{1, BIT(WIFI_INTERFACE_TYPE_STA)}, {1, BIT(WIFI_INTERFACE_TYPE_P2P)}});
    if (kAdvertiseStaApConcurrency) {
        // STA + AP (single channel)
        add_combo(2, {{1, BIT(WIFI_INTERFACE_TYPE_STA)}, {1, BIT(WIFI_INTERFACE_TYPE_AP)}});
    } else {
        // AP alone (SoftAP / tethering)
        add_combo(1, {{1, BIT(WIFI_INTERFACE_TYPE_AP)}});
    }
    return WIFI_SUCCESS;
}

}  // namespace

extern "C" wifi_error init_wifi_vendor_hal_func_table(wifi_hal_fn* fn) {
    if (!fn) {
        return WIFI_ERROR_INVALID_ARGS;
    }

    fn->wifi_initialize = m86_wifi_initialize;
    fn->wifi_wait_for_driver_ready = m86_wifi_wait_for_driver_ready;
    fn->wifi_cleanup = m86_wifi_cleanup;
    fn->wifi_event_loop = m86_wifi_event_loop;
    fn->wifi_get_supported_feature_set = m86_wifi_get_supported_feature_set;
    fn->wifi_get_chip_feature_set = m86_wifi_get_chip_feature_set;
    fn->wifi_get_ifaces = m86_wifi_get_ifaces;
    fn->wifi_get_iface_name = m86_wifi_get_iface_name;
    fn->wifi_virtual_interface_create = m86_wifi_virtual_interface_create;
    fn->wifi_virtual_interface_delete = m86_wifi_virtual_interface_delete;
    fn->wifi_set_country_code = m86_wifi_set_country_code;
    fn->wifi_get_usable_channels = m86_wifi_get_usable_channels;
    fn->wifi_get_valid_channels = m86_wifi_get_valid_channels;
    fn->wifi_get_driver_version = m86_wifi_get_driver_version;
    fn->wifi_get_firmware_version = m86_wifi_get_firmware_version;
    fn->wifi_get_chip_capabilities = m86_wifi_get_chip_capabilities;
    fn->wifi_get_supported_radio_combinations_matrix =
            m86_wifi_get_supported_radio_combinations_matrix;
    fn->wifi_set_iface_event_handler = m86_wifi_set_iface_event_handler;
    fn->wifi_reset_iface_event_handler = m86_wifi_reset_iface_event_handler;
    fn->wifi_set_nodfs_flag = m86_wifi_set_nodfs_flag;
    fn->wifi_set_scanning_mac_oui = m86_wifi_set_scanning_mac_oui;
    fn->wifi_configure_nd_offload = m86_wifi_configure_nd_offload;
    fn->wifi_set_scan_mode = m86_wifi_set_scan_mode;
    fn->wifi_set_alert_handler = m86_wifi_set_alert_handler;
    fn->wifi_reset_alert_handler = m86_wifi_reset_alert_handler;
    fn->wifi_set_subsystem_restart_handler = m86_wifi_set_subsystem_restart_handler;
    fn->wifi_set_radio_mode_change_handler = m86_wifi_set_radio_mode_change_handler;
    fn->wifi_enable_sta_channel_for_peer_network =
            m86_wifi_enable_sta_channel_for_peer_network;
    fn->wifi_set_dtim_config = m86_wifi_set_dtim_config;
    fn->wifi_get_supported_iface_concurrency_matrix =
            m86_wifi_get_supported_iface_concurrency_matrix;

    return WIFI_SUCCESS;
}
