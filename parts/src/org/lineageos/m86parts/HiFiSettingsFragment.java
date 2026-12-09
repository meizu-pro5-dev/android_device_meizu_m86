/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import androidx.preference.ListPreference;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

public class HiFiSettingsFragment extends PreferenceFragmentCompat {
    private static final String PREF_ENABLE = "hifi_enable";
    private static final String PREF_GAIN = "hifi_gain";

    private AudioManager mAudioManager;
    private SwitchPreferenceCompat mEnablePref;
    private ListPreference mGainPref;
    private final Handler mHandler = new Handler(Looper.getMainLooper());

    private final BroadcastReceiver mHeadsetReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            mHandler.postDelayed(HiFiSettingsFragment.this::refreshState, 250);
        }
    };

    @Override
    public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
        setPreferencesFromResource(R.xml.hifi_preferences, rootKey);
        mAudioManager = requireContext().getSystemService(AudioManager.class);

        mEnablePref = findPreference(PREF_ENABLE);
        mGainPref = findPreference(PREF_GAIN);

        if (mEnablePref != null) {
            mEnablePref.setOnPreferenceChangeListener((pref, newValue) -> {
                boolean enabled = Boolean.TRUE.equals(newValue);
                HiFiController.setEnabled(mAudioManager, enabled);
                mHandler.postDelayed(this::refreshState, 150);
                return true;
            });
        }

        if (mGainPref != null) {
            mGainPref.setOnPreferenceChangeListener((pref, newValue) -> {
                String gain = String.valueOf(newValue);
                HiFiController.setGain(mAudioManager, gain);
                updateGainSummary(gain);
                return true;
            });
        }
    }

    @Override
    public void onResume() {
        super.onResume();
        requireContext().registerReceiver(
                mHeadsetReceiver,
                new IntentFilter(AudioManager.ACTION_HEADSET_PLUG),
                Context.RECEIVER_NOT_EXPORTED);
        refreshState();
    }

    @Override
    public void onPause() {
        super.onPause();
        mHandler.removeCallbacksAndMessages(null);
        try {
            requireContext().unregisterReceiver(mHeadsetReceiver);
        } catch (IllegalArgumentException ignored) {
            // Receiver already unregistered.
        }
    }

    private void refreshState() {
        if (!isAdded() || mAudioManager == null) return;
        boolean enabled = HiFiController.isEnabled(mAudioManager);
        boolean active = HiFiController.isActive(mAudioManager);
        String gain = HiFiController.getGain(mAudioManager);

        if (mEnablePref != null) {
            mEnablePref.setChecked(enabled);
            if (!enabled) {
                mEnablePref.setSummary(R.string.hifi_enable_summary_off);
            } else if (active) {
                mEnablePref.setSummary(R.string.hifi_enable_summary_active);
            } else {
                mEnablePref.setSummary(R.string.hifi_enable_summary_standby);
            }
        }
        if (mGainPref != null) {
            mGainPref.setValue(gain);
            updateGainSummary(gain);
        }
    }

    private void updateGainSummary(String gain) {
        if (mGainPref == null) return;
        mGainPref.setSummary(HiFiController.GAIN_HIGH.equals(gain)
                ? R.string.hifi_gain_high
                : R.string.hifi_gain_low);
    }
}
