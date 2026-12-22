/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;

import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.CopyOnWriteArrayList;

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

    static final class State {
        final boolean enabled;
        final boolean active;
        final String gainMode;
        final int impedanceOhms;
        final String effectiveGain;
        final String filter;

        State(boolean enabled, boolean active, String gainMode,
                int impedanceOhms, String effectiveGain, String filter) {
            this.enabled = enabled;
            this.active = active;
            this.gainMode = gainMode;
            this.impedanceOhms = impedanceOhms;
            this.effectiveGain = effectiveGain;
            this.filter = filter;
        }
    }

    private static final String ALL_STATE_KEYS =
            KEY_ENABLE + ";" + KEY_ACTIVE + ";" + KEY_GAIN + ";"
                    + KEY_IMPEDANCE + ";" + KEY_EFFECTIVE_GAIN + ";" + KEY_FILTER;
    private static final String TILE_STATE_KEYS =
            KEY_ENABLE + ";" + KEY_ACTIVE + ";" + KEY_GAIN + ";" + KEY_EFFECTIVE_GAIN;

    // Cover immediate switch settling (80ms), initial buffer fill (300ms),
    // WM8998 HPDET settle (1200ms), and AudioFlinger 3s output standby timeout (3400ms).
    static final long[] STAGGER_REFRESH_DELAYS_MS = {80L, 300L, 1200L, 3400L};

    private static final CopyOnWriteArrayList<Runnable> sListeners = new CopyOnWriteArrayList<>();
    private static final Handler sMainHandler = new Handler(Looper.getMainLooper());

    private HiFiController() {}

    static void scheduleStaggeredRefresh(Handler handler, Runnable runnable) {
        if (handler == null || runnable == null) return;
        handler.removeCallbacks(runnable);
        for (long delayMs : STAGGER_REFRESH_DELAYS_MS) {
            handler.postDelayed(runnable, delayMs);
        }
    }

    static void addListener(Runnable listener) {
        if (listener != null) {
            sListeners.addIfAbsent(listener);
        }
    }

    static void removeListener(Runnable listener) {
        if (listener != null) {
            sListeners.remove(listener);
        }
    }

    private static void notifyListeners() {
        sMainHandler.post(() -> {
            for (Runnable listener : sListeners) {
                listener.run();
            }
        });
    }

    static boolean isEnabled(AudioManager am) {
        return "1".equals(getValue(am, KEY_ENABLE));
    }

    static void setEnabled(AudioManager am, boolean enabled) {
        if (am != null) {
            am.setParameters(KEY_ENABLE + "=" + (enabled ? "1" : "0"));
            notifyListeners();
        }
    }

    static String getGainMode(AudioManager am) {
        return normalizeGainMode(getValue(am, KEY_GAIN));
    }

    static void setGainMode(AudioManager am, String mode) {
        if (am != null) {
            am.setParameters(KEY_GAIN + "=" + normalizeGainMode(mode));
            notifyListeners();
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
        return parseImpedance(getValue(am, KEY_IMPEDANCE));
    }

    static State readAllState(AudioManager am) {
        return parseState(getValues(am, ALL_STATE_KEYS));
    }

    static State readTileState(AudioManager am) {
        return parseState(getValues(am, TILE_STATE_KEYS));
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
            notifyListeners();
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

    static boolean isBypassedByCallOrRingtone(AudioManager am) {
        if (am == null) return false;
        int mode = am.getMode();
        return mode == AudioManager.MODE_IN_CALL
                || mode == AudioManager.MODE_IN_COMMUNICATION
                || mode == AudioManager.MODE_RINGTONE;
    }

    static boolean isWiredHeadphoneConnected(AudioManager am) {
        if (am == null) return false;
        return hasWiredAnalogOutput(am.getDevices(AudioManager.GET_DEVICES_OUTPUTS));
    }

    static boolean hasWiredAnalogOutput(AudioDeviceInfo[] devices) {
        if (devices == null) return false;
        for (AudioDeviceInfo device : devices) {
            if (!device.isSink()) continue;
            int type = device.getType();
            if (type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES
                    || type == AudioDeviceInfo.TYPE_WIRED_HEADSET
                    || type == AudioDeviceInfo.TYPE_LINE_ANALOG) {
                return true;
            }
        }
        return false;
    }

    private static int parseImpedance(String val) {
        if (TextUtils.isEmpty(val)) return IMPEDANCE_UNKNOWN;
        try {
            int ohms = Integer.parseInt(val);
            return ohms > 0 ? ohms : IMPEDANCE_UNKNOWN;
        } catch (NumberFormatException e) {
            return IMPEDANCE_UNKNOWN;
        }
    }

    private static State parseState(Map<String, String> values) {
        boolean enabled = "1".equals(values.get(KEY_ENABLE));
        boolean active = "1".equals(values.get(KEY_ACTIVE));
        String gainMode = normalizeGainMode(values.get(KEY_GAIN));
        int impedanceOhms = parseImpedance(values.get(KEY_IMPEDANCE));
        String effectiveGain = GAIN_HIGH.equals(values.get(KEY_EFFECTIVE_GAIN))
                ? GAIN_HIGH : GAIN_LOW;
        String filter = normalizeFilter(values.get(KEY_FILTER));
        return new State(enabled, active, gainMode, impedanceOhms, effectiveGain, filter);
    }

    private static Map<String, String> getValues(AudioManager am, String keys) {
        Map<String, String> values = new HashMap<>();
        if (am == null || TextUtils.isEmpty(keys)) return values;
        String raw = am.getParameters(keys);
        if (TextUtils.isEmpty(raw)) return values;
        for (String pair : raw.split(";")) {
            int eq = pair.indexOf('=');
            if (eq > 0) {
                values.put(pair.substring(0, eq).trim(), pair.substring(eq + 1).trim());
            }
        }
        return values;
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
