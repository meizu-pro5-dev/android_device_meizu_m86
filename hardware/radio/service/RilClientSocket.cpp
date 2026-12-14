/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-ril-client"

#include "RilClientSocket.h"

#include <log/log.h>

#include <chrono>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace m86::radio {

namespace {

constexpr char kRilClientSocketName[] = "RIL-CLIENT";
constexpr uint32_t kMinToken = 1;
constexpr uint32_t kMaxToken = 254;
constexpr int kInitialBackoffMs = 100;
constexpr int kMaxBackoffMs = 1000;

}  // namespace

RilClientSocket& RilClientSocket::Instance() {
    static RilClientSocket inst;
    return inst;
}

RilClientSocket::~RilClientSocket() {
    Stop();
}

void RilClientSocket::Start(UnsolHandler unsolHandler, ConnectedHandler connectedHandler) {
    {
        std::lock_guard<std::mutex> lk(unsolMu_);
        unsolHandler_ = std::move(unsolHandler);
        connectedHandler_ = std::move(connectedHandler);
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    readerThread_ = std::thread(&RilClientSocket::ReaderLoop, this);
}

void RilClientSocket::Stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(fdMu_);
        if (fd_ >= 0) {
            shutdown(fd_, SHUT_RDWR);
        }
    }
    stopCv_.notify_all();
    if (readerThread_.joinable()) {
        readerThread_.join();
    }
    CloseFd();
    FailAllPending();
}

int RilClientSocket::ConnectOnce() {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGW("socket(AF_UNIX) failed: errno=%d", errno);
        return -1;
    }

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    constexpr size_t kNameLen = sizeof(kRilClientSocketName) - 1;
    std::memcpy(addr.sun_path + 1, kRilClientSocketName, kNameLen);
    const socklen_t addrLen =
            static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + kNameLen);

    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), addrLen) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void RilClientSocket::CloseFd() {
    int fd = -1;
    {
        std::lock_guard<std::mutex> sendLk(sendMu_);
        std::lock_guard<std::mutex> fdLk(fdMu_);
        fd = fd_;
        fd_ = -1;
    }
    connected_.store(false, std::memory_order_release);
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
}

void RilClientSocket::FailAllPending() {
    std::unordered_map<uint32_t, std::shared_ptr<PendingCall>> drained;
    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        drained.swap(pending_);
    }
    for (auto& kv : drained) {
        auto& call = kv.second;
        RilClientResponse errRsp{};
        errRsp.transportOk = false;
        errRsp.result = SIT_RIL_E_RADIO_NOT_AVAILABLE;
        if (call->asyncCb) {
            call->asyncCb(errRsp);
        } else {
            std::lock_guard<std::mutex> lk(call->mu);
            call->rsp = std::move(errRsp);
            call->done = true;
            call->cv.notify_all();
        }
    }
}

bool RilClientSocket::WriteAll(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool RilClientSocket::ReadAll(int fd, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

uint32_t RilClientSocket::AllocateTokenLocked() {
    for (uint32_t attempt = 0; attempt < (kMaxToken - kMinToken + 1); ++attempt) {
        uint32_t tok = nextToken_++;
        if (nextToken_ > kMaxToken) {
            nextToken_ = kMinToken;
        }
        if (pending_.find(tok) == pending_.end()) {
            return tok;
        }
    }
    return 0;
}

bool RilClientSocket::SendFrame(uint8_t channel, uint32_t token, uint32_t msgId,
                                const void* payload, size_t payloadLen) {
    if (channel >= static_cast<uint8_t>(RIL_SOCKET_NUM)) {
        ALOGE("Refusing invalid RIL-CLIENT channel=%u (must be 0 or 1)", channel);
        return false;
    }
    if (payloadLen > kRilClientMaxPayloadLen || (payloadLen > 0 && payload == nullptr)) {
        ALOGE("Invalid RIL-CLIENT payload len=%zu for msgId=0x%x", payloadLen, msgId);
        return false;
    }

    RilClientReqHdr hdr{};
    hdr.channel = channel;
    hdr.token = token;
    hdr.msgId = msgId;
    hdr.payloadLen = static_cast<uint32_t>(payloadLen);

    std::vector<uint8_t> frame(sizeof(hdr) + payloadLen);
    std::memcpy(frame.data(), &hdr, sizeof(hdr));
    if (payloadLen > 0) {
        std::memcpy(frame.data() + sizeof(hdr), payload, payloadLen);
    }

    std::lock_guard<std::mutex> sendLk(sendMu_);
    int fd = -1;
    {
        std::lock_guard<std::mutex> fdLk(fdMu_);
        fd = fd_;
    }
    if (fd < 0) {
        return false;
    }
    if (!WriteAll(fd, frame.data(), frame.size())) {
        ALOGW("RIL-CLIENT write failed (channel=%u msgId=0x%x len=%zu errno=%d)", channel, msgId,
              payloadLen, errno);
        shutdown(fd, SHUT_RDWR);
        return false;
    }
    return true;
}

RilClientResponse RilClientSocket::SendRequestSync(uint8_t channel, uint32_t msgId,
                                                   const void* payload, size_t payloadLen,
                                                   int timeoutMs) {
    RilClientResponse out{};
    if (!connected_.load(std::memory_order_acquire)) {
        out.result = SIT_RIL_E_RADIO_NOT_AVAILABLE;
        return out;
    }

    auto call = std::make_shared<PendingCall>();
    uint32_t token = 0;
    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        token = AllocateTokenLocked();
        if (token == 0) {
            ALOGE("RIL-CLIENT token table exhausted");
            out.result = SIT_RIL_E_NO_RESOURCES;
            return out;
        }
        pending_.emplace(token, call);
    }

    if (!SendFrame(channel, token, msgId, payload, payloadLen)) {
        std::lock_guard<std::mutex> lk(pendingMu_);
        pending_.erase(token);
        out.result = SIT_RIL_E_RADIO_NOT_AVAILABLE;
        return out;
    }

    std::unique_lock<std::mutex> lk(call->mu);
    const bool completed =
            call->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return call->done; });
    if (!completed) {
        {
            std::lock_guard<std::mutex> plk(pendingMu_);
            pending_.erase(token);
        }
        ALOGW("RIL-CLIENT timeout (channel=%u msgId=0x%x token=%u)", channel, msgId, token);
        out.result = SIT_RIL_E_GENERIC_FAILURE;
        return out;
    }
    return std::move(call->rsp);
}

bool RilClientSocket::SendRequestAsync(uint8_t channel, uint32_t msgId, const void* payload,
                                       size_t payloadLen, ResponseCallback cb) {
    if (!connected_.load(std::memory_order_acquire)) {
        if (cb) {
            RilClientResponse err{};
            err.result = SIT_RIL_E_RADIO_NOT_AVAILABLE;
            cb(err);
        }
        return false;
    }

    auto call = std::make_shared<PendingCall>();
    call->asyncCb = std::move(cb);
    uint32_t token = 0;
    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        token = AllocateTokenLocked();
        if (token == 0) {
            if (call->asyncCb) {
                RilClientResponse err{};
                err.result = SIT_RIL_E_NO_RESOURCES;
                call->asyncCb(err);
            }
            return false;
        }
        pending_.emplace(token, call);
    }

    if (!SendFrame(channel, token, msgId, payload, payloadLen)) {
        {
            std::lock_guard<std::mutex> lk(pendingMu_);
            pending_.erase(token);
        }
        if (call->asyncCb) {
            RilClientResponse err{};
            err.result = SIT_RIL_E_RADIO_NOT_AVAILABLE;
            call->asyncCb(err);
        }
        return false;
    }
    return true;
}

void RilClientSocket::ReaderLoop() {
    int backoffMs = kInitialBackoffMs;

    while (running_.load(std::memory_order_acquire)) {
        int fd = ConnectOnce();
        if (fd < 0) {
            std::unique_lock<std::mutex> lk(stopMu_);
            stopCv_.wait_for(lk, std::chrono::milliseconds(backoffMs),
                             [this] { return !running_.load(std::memory_order_acquire); });
            backoffMs = std::min(backoffMs * 2, kMaxBackoffMs);
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(fdMu_);
            fd_ = fd;
        }
        connected_.store(true, std::memory_order_release);
        backoffMs = kInitialBackoffMs;
        ALOGI("Connected to abstract socket \"\\0%s\"", kRilClientSocketName);
        {
            ConnectedHandler cb;
            {
                std::lock_guard<std::mutex> lk(unsolMu_);
                cb = connectedHandler_;
            }
            if (cb) {
                cb();
            }
        }

        while (running_.load(std::memory_order_acquire)) {
            RilClientRespHdr hdr{};
            if (!ReadAll(fd, reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) {
                break;
            }
            if (hdr.payloadLen > kRilClientMaxPayloadLen) {
                ALOGE("RIL-CLIENT invalid payloadLen=%u (msgId=%u); reconnecting", hdr.payloadLen,
                      hdr.msgId);
                break;
            }
            std::vector<uint8_t> payload(hdr.payloadLen);
            if (hdr.payloadLen > 0 && !ReadAll(fd, payload.data(), hdr.payloadLen)) {
                break;
            }

            if (hdr.token == kRilClientUnsolToken) {
                UnsolHandler handler;
                {
                    std::lock_guard<std::mutex> lk(unsolMu_);
                    handler = unsolHandler_;
                }
                if (handler) {
                    handler(hdr.channel, hdr.msgId, payload.empty() ? nullptr : payload.data(),
                            payload.size());
                }
                continue;
            }

            std::shared_ptr<PendingCall> call;
            {
                std::lock_guard<std::mutex> lk(pendingMu_);
                auto it = pending_.find(hdr.token);
                if (it != pending_.end()) {
                    call = std::move(it->second);
                    pending_.erase(it);
                }
            }
            if (!call) {
                ALOGW("RIL-CLIENT response for unknown token=%u msgId=0x%x", hdr.token, hdr.msgId);
                continue;
            }

            RilClientResponse rsp{};
            rsp.transportOk = true;
            rsp.channel = hdr.channel;
            rsp.msgId = hdr.msgId;
            rsp.result = hdr.result;
            rsp.payload = std::move(payload);

            if (call->asyncCb) {
                call->asyncCb(rsp);
            } else {
                std::lock_guard<std::mutex> lk(call->mu);
                call->rsp = std::move(rsp);
                call->done = true;
                call->cv.notify_all();
            }
        }

        if (running_.load(std::memory_order_acquire)) {
            ALOGW("RIL-CLIENT connection dropped; failing pending requests and reconnecting");
        }
        CloseFd();
        FailAllPending();
    }
}

}  // namespace m86::radio
