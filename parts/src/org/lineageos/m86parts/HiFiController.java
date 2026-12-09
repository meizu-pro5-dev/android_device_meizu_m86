/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.text.TextUtils;

final class HiFiController {
    static final String KEY_ENABLE = "m86_hifi_enable";
    static final String KEY_GAIN = "m86_hifi_gain";
    static final String KEY_ACTIVE = "m86_hifi_active";
    static final String KEY_IMPEDANCE = "m86_hifi_impedance";
    static final String KEY_EFFECTIVE_GAIN = "m86_hifi_effective_gain";
    static final String KEY_FILTER = "m86_hifi_filter";

    static final String GAIN_AUTO = "auto";
    static final String GAIN_LOW = "low";
    static final String GAIN_HIGH = "high";
    static final String GAIN_LINEOUT = "lineout";

    static final String FILTER_CUSTOM = "custom";
    static final String FILTER_FAST = "fast";
    static final String FILTER_SLOW = "slow";
    static final String FILTER_MIN_PHASE = "min_phase";

    static final int IMPEDANCE_UNKNOWN = -1;
    static final int HIGH_GAIN_MIN_IMPEDANCE_OHMS = 20;

    private HiFiController() {}

    static boolean isEnabled(AudioManager am) {
        return "1".equals(getValue(am, KEY_ENABLE));
    }

    static void setEnabled(AudioManager am, boolean enabled) {
        if (am != null) {
            am.setParameters(KEY_ENABLE + "=" + (enabled ? "1" : "0"));
        }
    }

    static String getGainMode(AudioManager am) {
        return normalizeGainMode(getValue(am, KEY_GAIN));
    }

    static void setGainMode(AudioManager am, String mode) {
        if (am != null) {
            am.setParameters(KEY_GAIN + "=" + normalizeGainMode(mode));
        }
    }

    static String normalizeGainMode(String mode) {
        if (mode == null) return GAIN_AUTO;
        switch (mode) {
            case GAIN_AUTO:
                return GAIN_AUTO;
            case GAIN_LOW:
                return GAIN_LOW;
            case GAIN_HIGH:
                return GAIN_HIGH;
            case GAIN_LINEOUT:
                return GAIN_LINEOUT;
            default:
                return GAIN_AUTO;
        }
    }

    static boolean isActive(AudioManager am) {
        return "1".equals(getValue(am, KEY_ACTIVE));
    }

    static int getImpedanceOhms(AudioManager am) {
        String val = getValue(am, KEY_IMPEDANCE);
        if (TextUtils.isEmpty(val)) return IMPEDANCE_UNKNOWN;
        try {
            int ohms = Integer.parseInt(val);
            return ohms > 0 ? ohms : IMPEDANCE_UNKNOWN;
        } catch (NumberFormatException e) {
            return IMPEDANCE_UNKNOWN;
        }
    }

    static String getEffectiveGain(AudioManager am) {
        return GAIN_HIGH.equals(getValue(am, KEY_EFFECTIVE_GAIN)) ? GAIN_HIGH : GAIN_LOW;
    }

    static boolean isGainClamped(String gainMode, String effectiveGain) {
        return GAIN_HIGH.equals(gainMode) && GAIN_LOW.equals(effectiveGain);
    }

    static String getFilter(AudioManager am) {
        return normalizeFilter(getValue(am, KEY_FILTER));
    }

    static void setFilter(AudioManager am, String filter) {
        if (am != null) {
            am.setParameters(KEY_FILTER + "=" + normalizeFilter(filter));
        }
    }

    static String normalizeFilter(String filter) {
        if (filter == null) return FILTER_CUSTOM;
        switch (filter) {
            case FILTER_CUSTOM:
                return FILTER_CUSTOM;
            case FILTER_FAST:
                return FILTER_FAST;
            case FILTER_SLOW:
                return FILTER_SLOW;
            case FILTER_MIN_PHASE:
                return FILTER_MIN_PHASE;
            default:
                return FILTER_CUSTOM;
        }
    }

    static boolean isWiredHeadphoneConnected(AudioManager am) {
        if (am == null) return false;
        for (AudioDeviceInfo device : am.getDevices(AudioManager.GET_DEVICES_OUTPUTS)) {
            int type = device.getType();
            if (type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES
                    || type == AudioDeviceInfo.TYPE_WIRED_HEADSET
                    || type == AudioDeviceInfo.TYPE_LINE_ANALOG) {
                return true;
            }
        }
        return false;
    }

    private static String getValue(AudioManager am, String key) {
        if (am == null || TextUtils.isEmpty(key)) return "";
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
