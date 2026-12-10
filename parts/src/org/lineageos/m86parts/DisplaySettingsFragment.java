/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

public class DisplaySettingsFragment extends PreferenceFragmentCompat {
    private static final String PREF_DT2W = "touch_dt2w";
    private static final long REFRESH_DELAY_MS = 100;

    private SwitchPreferenceCompat mDt2wPref;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mRefreshRunnable = this::refreshState;

    @Override
    public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
        setPreferencesFromResource(R.xml.display_preferences, rootKey);

        mDt2wPref = findPreference(PREF_DT2W);
        if (mDt2wPref != null) {
            if (!PanelController.isDt2wAvailable()) {
                mDt2wPref.setVisible(false);
            } else {
                mDt2wPref.setOnPreferenceChangeListener((pref, newValue) -> {
                    boolean enabled = Boolean.TRUE.equals(newValue);
                    if (!PanelController.setDt2wEnabled(enabled)) {
                        return false;
                    }
                    scheduleRefresh();
                    return true;
                });
            }
        }
    }

    @Override
    public void onResume() {
        super.onResume();
        refreshState();
    }

    @Override
    public void onPause() {
        super.onPause();
        mHandler.removeCallbacks(mRefreshRunnable);
    }

    private void scheduleRefresh() {
        mHandler.removeCallbacks(mRefreshRunnable);
        mHandler.postDelayed(mRefreshRunnable, REFRESH_DELAY_MS);
    }

    private void refreshState() {
        if (!isAdded()) return;

        if (mDt2wPref != null && mDt2wPref.isVisible()) {
            boolean dt2w = PanelController.isDt2wEnabled();
            mDt2wPref.setChecked(dt2w);
            mDt2wPref.setSummary(dt2w
                    ? R.string.display_dt2w_summary_on
                    : R.string.display_dt2w_summary_off);
        }
    }
}
