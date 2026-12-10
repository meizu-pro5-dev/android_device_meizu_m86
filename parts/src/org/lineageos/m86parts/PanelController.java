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
 * Controls verified Samsung S6E3FA3 AMOLED panel attributes and ST FTS DT2W on
 * Meizu PRO 5 (m86):
 *   - /sys/devices/platform/13900000.dsi/13900000.dsi.0/hbm  (0/1, DCS 0x53 0x20/0xe0)
 *   - /sys/devices/platform/13900000.dsi/13900000.dsi.0/acl  (0..3, DCS 0x55 0..3)
 *   - /sys/devices/platform/soc@0/13660000.i2c/i2c-18/18-0049/dt2w_enable (0/1, KEY_WAKEUP)
 *
 * Writes are bridged via vendor_public_prop properties handled by init.m86.rc
 * property triggers so M86Parts stays platform_app (no sharedUserId mutation)
 * and sysfs nodes never need world-writable permissions.
 */
final class PanelController {
    private static final String TAG = "M86PanelController";

    static final String PANEL_DIR = "/sys/devices/platform/13900000.dsi/13900000.dsi.0";
    static final String SYSFS_HBM = PANEL_DIR + "/hbm";
    static final String SYSFS_ACL = PANEL_DIR + "/acl";
    static final String SYSFS_PANEL_COLOR = PANEL_DIR + "/panel_color";
    static final String SYSFS_PANEL_ID = PANEL_DIR + "/panel_id";
    static final String SYSFS_DT2W =
            "/sys/devices/platform/soc@0/13660000.i2c/i2c-18/18-0049/dt2w_enable";

    static final String PROP_HBM = "vendor.m86.panel.hbm";
    static final String PROP_ACL = "persist.vendor.m86.panel.acl";
    static final String PROP_DT2W = "persist.vendor.m86.panel.dt2w";

    static final String ACL_OFF = "0";
    static final String ACL_LOW = "1";
    static final String ACL_MEDIUM = "2";
    static final String ACL_HIGH = "3";

    private PanelController() {}

    static boolean isHbmAvailable() {
        return new File(SYSFS_HBM).exists();
    }

    static boolean isAclAvailable() {
        return new File(SYSFS_ACL).exists();
    }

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

    static boolean isHbmEnabled() {
        String sysfs = readSingleLine(SYSFS_HBM);
        if (!TextUtils.isEmpty(sysfs)) {
            return "1".equals(sysfs);
        }
        return "1".equals(SystemProperties.get(PROP_HBM, "0"));
    }

    static boolean setHbmEnabled(boolean enabled) {
        try {
            SystemProperties.set(PROP_HBM, enabled ? "1" : "0");
            return true;
        } catch (RuntimeException e) {
            Log.e(TAG, "Failed to set " + PROP_HBM, e);
            return false;
        }
    }

    static String getAclLevel() {
        String sysfs = readSingleLine(SYSFS_ACL);
        if (!TextUtils.isEmpty(sysfs)) {
            return normalizeAclLevel(sysfs);
        }
        return normalizeAclLevel(SystemProperties.get(PROP_ACL, ACL_OFF));
    }

    static boolean setAclLevel(String level) {
        String normalized = normalizeAclLevel(level);
        try {
            SystemProperties.set(PROP_ACL, normalized);
            return true;
        } catch (RuntimeException e) {
            Log.e(TAG, "Failed to set " + PROP_ACL, e);
            return false;
        }
    }

    static String normalizeAclLevel(String level) {
        if (level == null) return ACL_OFF;
        switch (level.trim()) {
            case ACL_LOW:
                return ACL_LOW;
            case ACL_MEDIUM:
                return ACL_MEDIUM;
            case ACL_HIGH:
                return ACL_HIGH;
            case ACL_OFF:
            default:
                return ACL_OFF;
        }
    }

    static String getPanelColor() {
        String color = readSingleLine(SYSFS_PANEL_COLOR);
        return TextUtils.isEmpty(color) ? "unknown" : color;
    }

    static String getPanelId() {
        String id = readSingleLine(SYSFS_PANEL_ID);
        return TextUtils.isEmpty(id) ? "unknown" : id;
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
