/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.os.SystemProperties;
import android.text.TextUtils;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.io.IOException;

/**
 * Controls ST FTS touchscreen Double-Tap-to-Wake (DT2W) on Meizu PRO 5 (m86):
 *   - /sys/devices/platform/soc@0/13660000.i2c/i2c-18/18-0049/dt2w_enable (0/1, KEY_WAKEUP)
 *
 * Writes are bridged via a vendor_public_prop property handled by init.m86.rc
 * property triggers so M86Parts stays platform_app (no sharedUserId mutation)
 * and sysfs nodes never need world-writable permissions.
 */
final class PanelController {
    private static final String TAG = "M86PanelController";

    static final String SYSFS_DT2W =
            "/sys/devices/platform/soc@0/13660000.i2c/i2c-18/18-0049/dt2w_enable";

    static final String PROP_DT2W = "persist.vendor.m86.panel.dt2w";

    private PanelController() {}

    static boolean isDt2wAvailable() {
        return new File(SYSFS_DT2W).exists();
    }

    static boolean isDt2wEnabled() {
        String sysfs = readSingleLine(SYSFS_DT2W);
        if (!TextUtils.isEmpty(sysfs)) {
            return "1".equals(sysfs);
        }
        return "1".equals(SystemProperties.get(PROP_DT2W, "0"));
    }

    static boolean setDt2wEnabled(boolean enabled) {
        try {
            SystemProperties.set(PROP_DT2W, enabled ? "1" : "0");
            return true;
        } catch (RuntimeException e) {
            Log.e(TAG, "Failed to set " + PROP_DT2W, e);
            return false;
        }
    }

    private static String readSingleLine(String path) {
        File file = new File(path);
        if (!file.canRead()) return "";
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            String line = reader.readLine();
            return line == null ? "" : line.trim();
        } catch (IOException e) {
            return "";
        }
    }
}
