/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Pure-AIDL Lineage Touch V1 HAL (IKeyDisabler) for Meizu PRO 5 (m86):
 * - Binds FPC1155 mBack capacitive Back key enablement to
 *   /sys/devices/platform/soc@0/14d70000.spi/spi_master/spi4/spi4.0/mback_nav_enable
 *   (read by android.hardware.biometrics.fingerprint-service.m86 before emitting
 *   KEY_BACK via /dev/uinput "uinput-fpc").
 * - Polarity (verified against LineageParts ButtonSettings):
 *     IKeyDisabler::setEnabled(true)  -> keys DISABLED -> write "0"
 *     IKeyDisabler::setEnabled(false) -> keys ENABLED  -> write "1"
 *
 * Double-Tap-to-Wake (ST FTS dt2w_enable -> KEY_WAKEUP=143) is intentionally
 * handled by native Android 17 Settings -> Display -> Tap to wake
 * (config_supportDoubleTapWake + Pixel IPower::setMode(DOUBLE_TAP_TO_WAKE)
 * in powerhint.json) rather than ITouchscreenGesture, because LineageParts
 * TouchscreenGestureSettings has no "Wake screen" action and its BootReceiver
 * resets unmapped gestures to disabled on boot.
 */

#define LOG_TAG "touch.m86"

#include "KeyDisabler.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include <string>

using ::android::base::ReadFileToString;
using ::android::base::Trim;
using ::android::base::WriteStringToFile;

namespace aidl {
namespace vendor {
namespace lineage {
namespace touch {

namespace {

constexpr const char* kControlPath =
        "/sys/devices/platform/soc@0/14d70000.spi/spi_master/spi4/spi4.0/mback_nav_enable";

}  // namespace

ndk::ScopedAStatus KeyDisabler::getEnabled(bool* _aidl_return) {
    if (_aidl_return == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> lock(mLock);

    std::string raw;
    if (!ReadFileToString(kControlPath, &raw)) {
        PLOG(ERROR) << "Failed reading " << kControlPath;
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    const std::string val = Trim(raw);
    if (val == "0") {
        *_aidl_return = true;  // hardware mBack key is disabled
    } else if (val == "1") {
        *_aidl_return = false;  // hardware mBack key is enabled
    } else {
        LOG(ERROR) << "Unexpected value '" << val << "' in " << kControlPath;
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }

    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus KeyDisabler::setEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mLock);

    // Inverted polarity: enabled=true disables mBack input ("0").
    const char* value = enabled ? "0" : "1";
    if (!WriteStringToFile(value, kControlPath)) {
        PLOG(ERROR) << "Failed writing '" << value << "' to " << kControlPath;
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }

    return ndk::ScopedAStatus::ok();
}

}  // namespace touch
}  // namespace lineage
}  // namespace vendor
}  // namespace aidl
