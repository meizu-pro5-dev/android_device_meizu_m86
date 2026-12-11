/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts.mback;

import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.database.ContentObserver;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Vibrator;
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.preference.ListPreference;
import androidx.preference.Preference;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

import lineageos.providers.LineageSettings;

import org.lineageos.m86parts.R;

public class MBackSettingsFragment extends PreferenceFragmentCompat {
    private static final String TAG = "MBackSettings";
    private static final String PREF_MODE_STATUS = "mback_mode_status";
    private static final String PREF_HAPTIC = "mback_haptic_strength";
    private static final String PREF_TOUCH_SOUND = "mback_touch_sound";
    private static final String PREF_KEEP_HOME = "mback_keep_home_with_navbar";
    private static final String PREF_OPEN_BUTTONS = "mback_open_button_settings";
    private static final String ACTION_LINEAGE_BUTTON_SETTINGS =
            "org.lineageos.lineageparts.BUTTON_SETTINGS";

    private Preference mModeStatusPref;
    private ListPreference mHapticPref;
    private SwitchPreferenceCompat mTouchSoundPref;
    private SwitchPreferenceCompat mKeepHomePref;
    private Vibrator mVibrator;

    private final ContentObserver mNavbarObserver =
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

        mModeStatusPref = findPreference(PREF_MODE_STATUS);
        mHapticPref = findPreference(PREF_HAPTIC);
        mTouchSoundPref = findPreference(PREF_TOUCH_SOUND);
        mKeepHomePref = findPreference(PREF_KEEP_HOME);
        Preference openButtonsPref = findPreference(PREF_OPEN_BUTTONS);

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

        Preference.OnPreferenceClickListener openButtonsListener = pref -> {
            openButtonSettings();
            return true;
        };
        if (mModeStatusPref != null) {
            mModeStatusPref.setOnPreferenceClickListener(openButtonsListener);
        }
        if (openButtonsPref != null) {
            openButtonsPref.setOnPreferenceClickListener(openButtonsListener);
        }
    }

    @Override
    public void onResume() {
        super.onResume();
        requireContext().getContentResolver().registerContentObserver(
                LineageSettings.System.getUriFor(LineageSettings.System.FORCE_SHOW_NAVBAR),
                false,
                mNavbarObserver);
        updateModeUi();
    }

    @Override
    public void onPause() {
        super.onPause();
        requireContext().getContentResolver().unregisterContentObserver(mNavbarObserver);
    }

    private void updateModeUi() {
        if (!isAdded()) return;
        final Context context = requireContext();
        final boolean navbarEnabled = MBackSettings.isForceShowNavbarEnabled(context);

        if (mModeStatusPref != null) {
            mModeStatusPref.setSummary(navbarEnabled
                    ? R.string.mback_mode_navbar_summary
                    : R.string.mback_mode_hardware_summary);
        }
        if (mHapticPref != null) {
            mHapticPref.setEnabled(!navbarEnabled);
        }
        if (mTouchSoundPref != null) {
            mTouchSoundPref.setEnabled(!navbarEnabled);
        }
        if (mKeepHomePref != null) {
            mKeepHomePref.setEnabled(navbarEnabled);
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
