/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts.mback;

import android.content.ActivityNotFoundException;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.ContentObserver;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Vibrator;
import android.provider.Settings;
import android.util.Log;

import androidx.preference.ListPreference;
import androidx.preference.Preference;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

import lineageos.providers.LineageSettings;

import org.lineageos.m86parts.R;

public class MBackSettingsFragment extends PreferenceFragmentCompat {
    private static final String TAG = "MBackSettings";
    private static final String PREF_MBACK_NAV = "mback_navigation";
    private static final String PREF_SWIPE_UP_RECENTS = "mback_swipe_up_recents";
    private static final String PREF_HAPTIC = "mback_haptic_strength";
    private static final String PREF_TOUCH_SOUND = "mback_touch_sound";
    private static final String PREF_KEEP_HOME = "mback_keep_home_with_navbar";
    private static final String PREF_OPEN_BUTTONS = "mback_open_button_settings";
    private static final String ACTION_LINEAGE_BUTTON_SETTINGS =
            "org.lineageos.lineageparts.BUTTON_SETTINGS";

    private SwitchPreferenceCompat mMbackNavPref;
    private SwitchPreferenceCompat mSwipeUpRecentsPref;
    private ListPreference mHapticPref;
    private SwitchPreferenceCompat mTouchSoundPref;
    private SwitchPreferenceCompat mKeepHomePref;
    private Vibrator mVibrator;

    private final ContentObserver mNavObserver =
            new ContentObserver(new Handler(Looper.getMainLooper())) {
                @Override
                public void onChange(boolean selfChange) {
                    updateModeUi();
                }
            };

    @Override
    public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
        setPreferencesFromResource(R.xml.mback_preferences, rootKey);
        final Context context = requireContext();
        mVibrator = context.getSystemService(Vibrator.class);

        mMbackNavPref = findPreference(PREF_MBACK_NAV);
        mSwipeUpRecentsPref = findPreference(PREF_SWIPE_UP_RECENTS);
        mHapticPref = findPreference(PREF_HAPTIC);
        mTouchSoundPref = findPreference(PREF_TOUCH_SOUND);
        mKeepHomePref = findPreference(PREF_KEEP_HOME);
        Preference openButtonsPref = findPreference(PREF_OPEN_BUTTONS);

        if (mMbackNavPref != null) {
            mMbackNavPref.setOnPreferenceChangeListener((pref, newValue) -> {
                boolean enabled = (Boolean) newValue;
                if (!MBackSettings.setMbackNavigationEnabled(context, enabled)) {
                    return false;
                }
                updateModeUi(enabled, MBackSettings.isSwipeUpRecentsEnabled(context));
                return true;
            });
        }

        if (mSwipeUpRecentsPref != null) {
            mSwipeUpRecentsPref.setOnPreferenceChangeListener((pref, newValue) -> {
                boolean enabled = (Boolean) newValue;
                if (!MBackSettings.setSwipeUpRecentsEnabled(context, enabled)) {
                    return false;
                }
                updateModeUi(MBackSettings.isMbackNavigationEnabled(context), enabled);
                return true;
            });
        }

        if (mHapticPref != null) {
            mHapticPref.setValue(String.valueOf(MBackSettings.getHapticStrength(context)));
            mHapticPref.setOnPreferenceChangeListener((pref, newValue) -> {
                int strength = Integer.parseInt((String) newValue);
                MBackSettings.setHapticStrength(context, strength);
                MBackSettings.vibrate(mVibrator, strength);
                return true;
            });
        }

        if (mTouchSoundPref != null) {
            mTouchSoundPref.setChecked(MBackSettings.isTouchSoundEnabled(context));
            mTouchSoundPref.setOnPreferenceChangeListener((pref, newValue) -> {
                MBackSettings.setTouchSoundEnabled(context, (Boolean) newValue);
                return true;
            });
        }

        if (mKeepHomePref != null) {
            mKeepHomePref.setChecked(MBackSettings.isKeepHomeWithNavbarEnabled(context));
            mKeepHomePref.setOnPreferenceChangeListener((pref, newValue) -> {
                MBackSettings.setKeepHomeWithNavbarEnabled(context, (Boolean) newValue);
                return true;
            });
        }

        if (openButtonsPref != null) {
            openButtonsPref.setOnPreferenceClickListener(pref -> {
                openButtonSettings();
                return true;
            });
        }
    }

    @Override
    public void onResume() {
        super.onResume();
        final ContentResolver resolver = requireContext().getContentResolver();
        resolver.registerContentObserver(
                LineageSettings.System.getUriFor(LineageSettings.System.FORCE_SHOW_NAVBAR),
                false,
                mNavObserver);
        resolver.registerContentObserver(
                Settings.Secure.getUriFor(MBackSettings.KEY_NAVIGATION_MODE),
                false,
                mNavObserver);
        updateModeUi();
    }

    @Override
    public void onPause() {
        super.onPause();
        requireContext().getContentResolver().unregisterContentObserver(mNavObserver);
    }

    private void updateModeUi() {
        if (!isAdded()) return;
        final Context context = requireContext();
        updateModeUi(
                MBackSettings.isMbackNavigationEnabled(context),
                MBackSettings.isSwipeUpRecentsEnabled(context));
    }

    private void updateModeUi(boolean mbackEnabled, boolean swipeUpRecents) {
        if (!isAdded()) return;

        if (mMbackNavPref != null) {
            mMbackNavPref.setChecked(mbackEnabled);
            if (mbackEnabled) {
                mMbackNavPref.setSummary(swipeUpRecents
                        ? R.string.mback_nav_enabled_flyme_summary
                        : R.string.mback_nav_enabled_hw_summary);
            } else {
                mMbackNavPref.setSummary(R.string.mback_nav_disabled_summary);
            }
        }
        if (mSwipeUpRecentsPref != null) {
            mSwipeUpRecentsPref.setEnabled(mbackEnabled);
            mSwipeUpRecentsPref.setChecked(swipeUpRecents);
        }
        if (mHapticPref != null) {
            mHapticPref.setEnabled(mbackEnabled);
        }
        if (mTouchSoundPref != null) {
            mTouchSoundPref.setEnabled(mbackEnabled);
        }
        if (mKeepHomePref != null) {
            mKeepHomePref.setEnabled(!mbackEnabled);
        }
    }

    private void openButtonSettings() {
        try {
            startActivity(new Intent(ACTION_LINEAGE_BUTTON_SETTINGS));
        } catch (ActivityNotFoundException e) {
            Log.w(TAG, "LineageParts ButtonSettings activity not found", e);
        }
    }
}
