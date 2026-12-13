/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts.mback;

import android.content.Context;
import android.content.om.IOverlayManager;
import android.os.RemoteException;
import android.os.ServiceManager;
import android.os.UserHandle;
import android.os.VibrationAttributes;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.provider.Settings;
import android.util.Log;

import lineageos.hardware.LineageHardwareManager;
import lineageos.providers.LineageSettings;

/**
 * Settings contract and helpers for Meizu PRO 5 mBack navigation and feedback.
 */
public final class MBackSettings {
    private static final String TAG = "MBackSettings";

    public static final String KEY_HAPTIC_STRENGTH = "m86_mback_haptic_strength";
    public static final String KEY_TOUCH_SOUND = "m86_mback_touch_sound";
    public static final String KEY_KEEP_HOME_WITH_NAVBAR = "m86_mback_keep_home_with_navbar";

    public static final String KEY_NAVIGATION_MODE = "navigation_mode";
    public static final int NAV_MODE_THREE_BUTTON = 0;
    public static final int NAV_MODE_GESTURAL = 2;

    public static final String OVERLAY_NAV_GESTURAL =
            "com.android.internal.systemui.navbar.gestural";
    public static final String OVERLAY_NAV_THREE_BUTTON =
            "com.android.internal.systemui.navbar.threebutton";

    public static final int HAPTIC_OFF = 0;
    public static final int HAPTIC_LIGHT = 1;
    public static final int HAPTIC_MEDIUM = 2;
    public static final int HAPTIC_STRONG = 3;
    public static final int DEFAULT_HAPTIC_STRENGTH = HAPTIC_MEDIUM;

    private static final VibrationAttributes HARDWARE_FEEDBACK_ATTRS =
            new VibrationAttributes.Builder()
                    .setUsage(VibrationAttributes.USAGE_HARDWARE_FEEDBACK)
                    .build();

    private MBackSettings() {}

    public static int getHapticStrength(Context context) {
        return Settings.Secure.getIntForUser(
                context.getContentResolver(),
                KEY_HAPTIC_STRENGTH,
                DEFAULT_HAPTIC_STRENGTH,
                UserHandle.myUserId());
    }

    public static void setHapticStrength(Context context, int strength) {
        Settings.Secure.putIntForUser(
                context.getContentResolver(),
                KEY_HAPTIC_STRENGTH,
                strength,
                UserHandle.myUserId());
    }

    public static boolean isTouchSoundEnabled(Context context) {
        return Settings.Secure.getIntForUser(
                context.getContentResolver(),
                KEY_TOUCH_SOUND,
                0,
                UserHandle.myUserId()) != 0;
    }

    public static void setTouchSoundEnabled(Context context, boolean enabled) {
        Settings.Secure.putIntForUser(
                context.getContentResolver(),
                KEY_TOUCH_SOUND,
                enabled ? 1 : 0,
                UserHandle.myUserId());
    }

    public static boolean isKeepHomeWithNavbarEnabled(Context context) {
        return Settings.Secure.getIntForUser(
                context.getContentResolver(),
                KEY_KEEP_HOME_WITH_NAVBAR,
                0,
                UserHandle.myUserId()) != 0;
    }

    public static void setKeepHomeWithNavbarEnabled(Context context, boolean enabled) {
        Settings.Secure.putIntForUser(
                context.getContentResolver(),
                KEY_KEEP_HOME_WITH_NAVBAR,
                enabled ? 1 : 0,
                UserHandle.myUserId());
    }

    public static boolean isForceShowNavbarEnabled(Context context) {
        return LineageSettings.System.getIntForUser(
                context.getContentResolver(),
                LineageSettings.System.FORCE_SHOW_NAVBAR,
                1,
                UserHandle.myUserId()) != 0;
    }

    public static boolean isMbackNavigationEnabled(Context context) {
        return !isForceShowNavbarEnabled(context);
    }

    /**
     * Toggle mBack hardware navigation directly without resetting the active
     * navigation mode overlay (preserving gestural bottom swipe-up Recents for
     * authentic Flyme mBack behavior). Synchronizes IKeyDisabler alongside
     * LineageSettings.System.FORCE_SHOW_NAVBAR.
     */
    public static boolean setMbackNavigationEnabled(Context context, boolean enabled) {
        final boolean forceShowNavbar = !enabled;
        final boolean wrote;
        try {
            wrote = LineageSettings.System.putIntForUser(
                    context.getContentResolver(),
                    LineageSettings.System.FORCE_SHOW_NAVBAR,
                    forceShowNavbar ? 1 : 0,
                    UserHandle.myUserId());
        } catch (SecurityException e) {
            Log.e(TAG, "Failed to update FORCE_SHOW_NAVBAR", e);
            return false;
        }
        if (!wrote) {
            return false;
        }
        try {
            final LineageHardwareManager hardware = LineageHardwareManager.getInstance(context);
            if (hardware != null
                    && hardware.isSupported(LineageHardwareManager.FEATURE_KEY_DISABLE)) {
                hardware.set(LineageHardwareManager.FEATURE_KEY_DISABLE, forceShowNavbar);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Failed to sync IKeyDisabler state", e);
        }
        return true;
    }

    public static boolean isSwipeUpRecentsEnabled(Context context) {
        return Settings.Secure.getIntForUser(
                context.getContentResolver(),
                KEY_NAVIGATION_MODE,
                NAV_MODE_THREE_BUTTON,
                UserHandle.myUserId()) == NAV_MODE_GESTURAL;
    }

    public static boolean setSwipeUpRecentsEnabled(Context context, boolean enabled) {
        final String targetOverlay = enabled ? OVERLAY_NAV_GESTURAL : OVERLAY_NAV_THREE_BUTTON;
        try {
            final IOverlayManager om = IOverlayManager.Stub.asInterface(
                    ServiceManager.getService(Context.OVERLAY_SERVICE));
            if (om == null) {
                Log.w(TAG, "OverlayManager service unavailable");
                return false;
            }
            return om.setEnabledExclusiveInCategory(targetOverlay, UserHandle.myUserId());
        } catch (RemoteException | SecurityException e) {
            Log.w(TAG, "Failed to switch nav overlay to " + targetOverlay, e);
            return false;
        }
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
