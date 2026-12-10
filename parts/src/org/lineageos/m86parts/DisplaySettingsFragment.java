/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

import androidx.preference.ListPreference;
import androidx.preference.Preference;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

public class DisplaySettingsFragment extends PreferenceFragmentCompat {
    private static final String PREF_HBM = "panel_hbm";
    private static final String PREF_ACL = "panel_acl";
    private static final String PREF_DT2W = "touch_dt2w";
    private static final String PREF_PANEL_INFO = "panel_info";

    private static final long REFRESH_DELAY_MS = 100;

    private SwitchPreferenceCompat mHbmPref;
    private ListPreference mAclPref;
    private SwitchPreferenceCompat mDt2wPref;
    private Preference mPanelInfoPref;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mRefreshRunnable = this::refreshState;

    @Override
    public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
        setPreferencesFromResource(R.xml.display_preferences, rootKey);

        mHbmPref = findPreference(PREF_HBM);
        mAclPref = findPreference(PREF_ACL);
        mDt2wPref = findPreference(PREF_DT2W);
        mPanelInfoPref = findPreference(PREF_PANEL_INFO);

        if (mHbmPref != null) {
            if (!PanelController.isHbmAvailable()) {
                mHbmPref.setVisible(false);
            } else {
                mHbmPref.setOnPreferenceChangeListener((pref, newValue) -> {
                    boolean enabled = Boolean.TRUE.equals(newValue);
                    if (!PanelController.setHbmEnabled(enabled)) {
                        return false;
                    }
                    scheduleRefresh();
                    return true;
                });
            }
        }

        if (mAclPref != null) {
            if (!PanelController.isAclAvailable()) {
                mAclPref.setVisible(false);
            } else {
                mAclPref.setOnPreferenceChangeListener((pref, newValue) -> {
                    String level = PanelController.normalizeAclLevel(String.valueOf(newValue));
                    if (!PanelController.setAclLevel(level)) {
                        return false;
                    }
                    updateAclSummary(level);
                    scheduleRefresh();
                    return true;
                });
            }
        }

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

        boolean hbm = PanelController.isHbmEnabled();
        String acl = PanelController.getAclLevel();

        if (mHbmPref != null && mHbmPref.isVisible()) {
            mHbmPref.setChecked(hbm);
            mHbmPref.setSummary(hbm
                    ? R.string.display_hbm_summary_on
                    : R.string.display_hbm_summary_off);
        }

        if (mAclPref != null && mAclPref.isVisible()) {
            mAclPref.setValue(acl);
            updateAclSummary(acl);
        }

        if (mDt2wPref != null && mDt2wPref.isVisible()) {
            boolean dt2w = PanelController.isDt2wEnabled();
            mDt2wPref.setChecked(dt2w);
            mDt2wPref.setSummary(dt2w
                    ? R.string.display_dt2w_summary_on
                    : R.string.display_dt2w_summary_off);
        }

        if (mPanelInfoPref != null) {
            String colorText = formatPanelColor(PanelController.getPanelColor());
            String idText = PanelController.getPanelId();
            mPanelInfoPref.setSummary(
                    getString(R.string.display_panel_info_summary, colorText, idText));
        }
    }

    private void updateAclSummary(String level) {
        if (mAclPref == null) return;
        switch (PanelController.normalizeAclLevel(level)) {
            case PanelController.ACL_LOW:
                mAclPref.setSummary(R.string.display_acl_low);
                break;
            case PanelController.ACL_MEDIUM:
                mAclPref.setSummary(R.string.display_acl_medium);
                break;
            case PanelController.ACL_HIGH:
                mAclPref.setSummary(R.string.display_acl_high);
                break;
            case PanelController.ACL_OFF:
            default:
                mAclPref.setSummary(R.string.display_acl_off);
                break;
        }
    }

    private String formatPanelColor(String raw) {
        if ("white".equals(raw)) return getString(R.string.display_panel_color_white);
        if ("black".equals(raw)) return getString(R.string.display_panel_color_black);
        return getString(R.string.display_panel_color_unknown);
    }
}
