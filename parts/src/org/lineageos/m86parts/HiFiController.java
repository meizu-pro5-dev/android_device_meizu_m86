/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.media.AudioManager;
import android.text.TextUtils;

final class HiFiController {
    static final String KEY_ENABLE = "m86_hifi_enable";
    static final String KEY_GAIN = "m86_hifi_gain";
    static final String KEY_ACTIVE = "m86_hifi_active";

    static final String GAIN_LOW = "low";
    static final String GAIN_HIGH = "high";

    private HiFiController() {}

    static boolean isEnabled(AudioManager am) {
        return "1".equals(getValue(am, KEY_ENABLE));
    }

    static void setEnabled(AudioManager am, boolean enabled) {
        if (am != null) {
            am.setParameters(KEY_ENABLE + "=" + (enabled ? "1" : "0"));
        }
    }

    static String getGain(AudioManager am) {
        String val = getValue(am, KEY_GAIN);
        return GAIN_HIGH.equals(val) ? GAIN_HIGH : GAIN_LOW;
    }

    static void setGain(AudioManager am, String gain) {
        if (am != null) {
            String normalized = GAIN_HIGH.equals(gain) ? GAIN_HIGH : GAIN_LOW;
            am.setParameters(KEY_GAIN + "=" + normalized);
        }
    }

    static boolean isActive(AudioManager am) {
        return "1".equals(getValue(am, KEY_ACTIVE));
    }

    private static String getValue(AudioManager am, String key) {
        if (am == null) return "";
        String raw = am.getParameters(key);
        if (TextUtils.isEmpty(raw)) return "";
        for (String pair : raw.split(";")) {
            int eq = pair.indexOf('=');
            if (eq > 0 && key.equals(pair.substring(0, eq).trim())) {
                return pair.substring(eq + 1).trim();
            }
        }
        return "";
    }
}
