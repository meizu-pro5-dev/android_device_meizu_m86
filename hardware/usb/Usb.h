/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/usb/BnUsb.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace aidl {
namespace android {
namespace hardware {
namespace usb {

/*
 * Pure-AIDL USB Type-C IUsb V4 HAL for Meizu PRO 5 (m86 / Exynos 7420).
 *
 * Monitors Linux TCPM / FUSB302 Type-C ports under /sys/class/typec/port*
 * via NETLINK_KOBJECT_UEVENT (SUBSYSTEM=typec) and implements real PD/Type-C
 * power role, data role, and port mode switching.
 */
class Usb : public BnUsb {
  public:
    Usb();
    ~Usb() override;

    ::ndk::ScopedAStatus enableContaminantPresenceDetection(const std::string& in_portName,
                                                            bool in_enable,
                                                            int64_t in_transactionId) override;
    ::ndk::ScopedAStatus enableUsbData(const std::string& in_portName, bool in_enable,
                                       int64_t in_transactionId) override;
    ::ndk::ScopedAStatus enableUsbDataWhileDocked(const std::string& in_portName,
                                                  int64_t in_transactionId) override;
    ::ndk::ScopedAStatus limitPowerTransfer(const std::string& in_portName, bool in_limit,
                                            int64_t in_transactionId) override;
    ::ndk::ScopedAStatus queryPortStatus(int64_t in_transactionId) override;
    ::ndk::ScopedAStatus queryStaticPortInformation(const std::string& in_portName,
                                                    int64_t in_transactionId) override;
    ::ndk::ScopedAStatus resetUsbPort(const std::string& in_portName,
                                      int64_t in_transactionId) override;
    ::ndk::ScopedAStatus setCallback(const std::shared_ptr<IUsbCallback>& in_callback) override;
    ::ndk::ScopedAStatus switchRole(const std::string& in_portName, const PortRole& in_role,
                                    int64_t in_transactionId) override;

  private:
    std::shared_ptr<IUsbCallback> getCallback();
    Status readAllPortStatuses(std::vector<PortStatus>* outStatuses) const;
    Status notifyCurrentPortStatus();
    bool switchPortMode(const std::string& portName, PortMode targetMode);
    void restoreDualRoleIfNeeded(const std::string& portName) const;

    void startMonitor();
    void stopMonitor();
    void monitorLoop();
    void handleUeventMessage(const char* buf, size_t len);

    mutable std::mutex mCallbackMutex;
    std::shared_ptr<IUsbCallback> mCallback;

    std::mutex mRoleSwitchMutex;
    std::mutex mPartnerMutex;
    std::condition_variable mPartnerCv;
    bool mPartnerAdded = false;

    std::atomic<bool> mUsbDataEnabled{true};

    std::mutex mMonitorMutex;
    int mWakeFd = -1;
    std::atomic<bool> mStopMonitor{false};
    std::thread mMonitorThread;
};

}  // namespace usb
}  // namespace hardware
}  // namespace android
}  // namespace aidl
