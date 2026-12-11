/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts.mback;

import android.content.Context;
import android.os.VibrationAttributes;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.provider.Settings;

import lineageos.providers.LineageSettings;

/**
 * Shared Secure/Lineage setting keys and TI DRV2605 haptic helper for Meizu PRO 5 mBack.
 */
public final class MBackSettings {
    public static final String KEY_HAPTIC_STRENGTH = "m86_mback_haptic_strength";
    public static final String KEY_TOUCH_SOUND = "m86_mback_touch_sound";
    public static final String KEY_KEEP_HOME_WITH_NAVBAR = "m86_mback_keep_home_with_navbar";

    public static final int HAPTIC_OFF = 0;
    public static final int HAPTIC_LIGHT = 1;
    public static final int HAPTIC_MEDIUM = 2;
    public static final int HAPTIC_STRONG = 3;
    public static final int DEFAULT_HAPTIC_STRENGTH = HAPTIC_MEDIUM;

    private static final VibrationAttributes HARDWARE_FEEDBACK_ATTRS =
            VibrationAttributes.createForUsage(VibrationAttributes.USAGE_HARDWARE_FEEDBACK);

    private MBackSettings() {}

    public static int getHapticStrength(Context context) {
        return Settings.Secure.getInt(
                context.getContentResolver(), KEY_HAPTIC_STRENGTH, DEFAULT_HAPTIC_STRENGTH);
    }

    public static void setHapticStrength(Context context, int strength) {
        Settings.Secure.putInt(context.getContentResolver(), KEY_HAPTIC_STRENGTH, strength);
    }

    public static boolean isTouchSoundEnabled(Context context) {
        return Settings.Secure.getInt(context.getContentResolver(), KEY_TOUCH_SOUND, 0) != 0;
    }

    public static void setTouchSoundEnabled(Context context, boolean enabled) {
        Settings.Secure.putInt(context.getContentResolver(), KEY_TOUCH_SOUND, enabled ? 1 : 0);
    }

    public static boolean isKeepHomeWithNavbarEnabled(Context context) {
        return Settings.Secure.getInt(
                context.getContentResolver(), KEY_KEEP_HOME_WITH_NAVBAR, 0) != 0;
    }

    public static void setKeepHomeWithNavbarEnabled(Context context, boolean enabled) {
        Settings.Secure.putInt(
                context.getContentResolver(), KEY_KEEP_HOME_WITH_NAVBAR, enabled ? 1 : 0);
    }

    public static boolean isForceShowNavbarEnabled(Context context) {
        return LineageSettings.System.getInt(
                context.getContentResolver(), LineageSettings.System.FORCE_SHOW_NAVBAR, 0) != 0;
    }

    public static void vibrate(Vibrator vibrator, int strength) {
        if (vibrator == null || !vibrator.hasVibrator() || strength == HAPTIC_OFF) {
            return;
        }
        final int effectId;
        switch (strength) {
            case HAPTIC_LIGHT:
                effectId = VibrationEffect.EFFECT_TICK;
                break;
            case HAPTIC_STRONG:
                effectId = VibrationEffect.EFFECT_HEAVY_CLICK;
                break;
            case HAPTIC_MEDIUM:
            default:
                effectId = VibrationEffect.EFFECT_CLICK;
                break;
        }
        vibrator.vibrate(VibrationEffect.createPredefined(effectId), HARDWARE_FEEDBACK_ATTRS);
    }
}
