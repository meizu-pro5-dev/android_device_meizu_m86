/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Same-process abstract Unix socket ("\0RIL-CLIENT") transport between M86ImsHal
 * and libsitril.so OemClientReceiver inside android.hardware.radio-service.m86.
 */

#pragma once

#include "sitril_abi.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace m86::radio {

struct RilClientResponse {
    bool transportOk = false;
    uint8_t channel = 0;
    uint32_t msgId = 0;
    uint32_t result = 0;
    std::vector<uint8_t> payload;
};

class RilClientSocket {
  public:
    using UnsolHandler =
            std::function<void(uint8_t channel, uint32_t msgId, const uint8_t* payload, size_t len)>;
    using ConnectedHandler = std::function<void()>;
    using ResponseCallback = std::function<void(const RilClientResponse& rsp)>;

    static RilClientSocket& Instance();

    void Start(UnsolHandler unsolHandler, ConnectedHandler connectedHandler = nullptr);
    void Stop();
    bool IsConnected() const { return connected_.load(std::memory_order_acquire); }

    // Synchronous request with bounded wait (default 5000 ms).
    // channel MUST be explicit slotId (0 or 1), NEVER 2 (AUTO).
    RilClientResponse SendRequestSync(uint8_t channel, uint32_t msgId, const void* payload,
                                      size_t payloadLen, int timeoutMs = 5000);

    // Asynchronous request whose callback executes on the reader thread (or immediately on
    // send failure).
    bool SendRequestAsync(uint8_t channel, uint32_t msgId, const void* payload, size_t payloadLen,
                          ResponseCallback cb);

  private:
    RilClientSocket() = default;
    ~RilClientSocket();
    RilClientSocket(const RilClientSocket&) = delete;
    RilClientSocket& operator=(const RilClientSocket&) = delete;

    struct PendingCall {
        ResponseCallback asyncCb;
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        RilClientResponse rsp;
    };

    void ReaderLoop();
    int ConnectOnce();
    void CloseFd();
    void FailAllPending();
    bool SendFrame(uint8_t channel, uint32_t token, uint32_t msgId, const void* payload,
                   size_t payloadLen);
    uint32_t AllocateTokenLocked();

    static bool WriteAll(int fd, const uint8_t* buf, size_t len);
    static bool ReadAll(int fd, uint8_t* buf, size_t len);

    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};

    mutable std::mutex fdMu_;
    int fd_ = -1;

    std::mutex sendMu_;
    std::mutex pendingMu_;
    uint32_t nextToken_ = 1;
    std::unordered_map<uint32_t, std::shared_ptr<PendingCall>> pending_;

    std::mutex unsolMu_;
    UnsolHandler unsolHandler_;
    ConnectedHandler connectedHandler_;

    std::mutex stopMu_;
    std::condition_variable stopCv_;
    std::thread readerThread_;
};

}  // namespace m86::radio
