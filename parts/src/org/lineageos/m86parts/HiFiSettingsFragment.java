/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.media.AudioPlaybackConfiguration;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;

import androidx.appcompat.app.AlertDialog;
import androidx.preference.ListPreference;
import androidx.preference.Preference;
import androidx.preference.PreferenceFragmentCompat;
import androidx.preference.SwitchPreferenceCompat;

import com.google.android.material.dialog.MaterialAlertDialogBuilder;

import java.util.List;

public class HiFiSettingsFragment extends PreferenceFragmentCompat {
    private static final String PREF_ENABLE = "hifi_enable";
    private static final String PREF_STATUS = "hifi_status";
    private static final String PREF_GAIN = "hifi_gain";
    private static final String PREF_FILTER = "hifi_filter";

    private static final long RECONCILE_INTERVAL_MS = 1500L;

    private AudioManager mAudioManager;
    private SwitchPreferenceCompat mEnablePref;
    private Preference mStatusPref;
    private ListPreference mGainPref;
    private ListPreference mFilterPref;
    private AlertDialog mLineOutDialog;
    private String mLastSnapshot;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mRefreshRunnable = this::refreshState;
    private final Runnable mReconcileRunnable = new Runnable() {
        @Override
        public void run() {
            if (!isAdded()) return;
            refreshState();
            mHandler.postDelayed(this, RECONCILE_INTERVAL_MS);
        }
    };
    private final Runnable mControllerListener = () -> {
        if (!isAdded()) return;
        refreshState();
        scheduleStaggeredRefresh();
    };
    private final AudioManager.OnModeChangedListener mModeChangedListener = mode -> {
        if (!isAdded()) return;
        refreshState();
        scheduleStaggeredRefresh();
    };

    private final BroadcastReceiver mHeadsetReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            refreshState();
            scheduleStaggeredRefresh();
        }
    };

    private final AudioDeviceCallback mAudioDeviceCallback = new AudioDeviceCallback() {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
            if (HiFiController.hasWiredAnalogOutput(addedDevices)) {
                refreshState();
                scheduleStaggeredRefresh();
            }
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
            if (HiFiController.hasWiredAnalogOutput(removedDevices)) {
                refreshState();
                scheduleStaggeredRefresh();
            }
        }
    };

    private final AudioManager.AudioPlaybackCallback mAudioPlaybackCallback =
            new AudioManager.AudioPlaybackCallback() {
                @Override
                public void onPlaybackConfigChanged(List<AudioPlaybackConfiguration> configs) {
                    scheduleStaggeredRefresh();
                }
            };

    @Override
    public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
        setPreferencesFromResource(R.xml.hifi_preferences, rootKey);
        mAudioManager = requireContext().getSystemService(AudioManager.class);

        mEnablePref = findPreference(PREF_ENABLE);
        mStatusPref = findPreference(PREF_STATUS);
        mGainPref = findPreference(PREF_GAIN);
        mFilterPref = findPreference(PREF_FILTER);

        if (mEnablePref != null) {
            mEnablePref.setOnPreferenceChangeListener((pref, newValue) -> {
                boolean enabled = Boolean.TRUE.equals(newValue);
                HiFiController.setEnabled(mAudioManager, enabled);
                scheduleStaggeredRefresh();
                return true;
            });
        }

        if (mGainPref != null) {
            mGainPref.setOnPreferenceChangeListener((pref, newValue) -> {
                String requestedMode = HiFiController.normalizeGainMode(String.valueOf(newValue));
                if (HiFiController.GAIN_LINEOUT.equals(requestedMode)) {
                    if (HiFiController.GAIN_LINEOUT.equals(
                            HiFiController.getGainMode(mAudioManager))) {
                        return true;
                    }
                    showLineOutConfirmDialog();
                    return false;
                }
                HiFiController.setGainMode(mAudioManager, requestedMode);
                updateGainSummary(requestedMode);
                scheduleStaggeredRefresh();
                return true;
            });
        }

        if (mFilterPref != null) {
            mFilterPref.setOnPreferenceChangeListener((pref, newValue) -> {
                String filter = HiFiController.normalizeFilter(String.valueOf(newValue));
                HiFiController.setFilter(mAudioManager, filter);
                updateFilterSummary(filter);
                scheduleStaggeredRefresh();
                return true;
            });
        }
    }

    @Override
    public void onResume() {
        super.onResume();
        mLastSnapshot = null;
        requireContext().registerReceiver(
                mHeadsetReceiver,
                new IntentFilter(AudioManager.ACTION_HEADSET_PLUG),
                Context.RECEIVER_NOT_EXPORTED);
        HiFiController.addListener(mControllerListener);
        if (mAudioManager != null) {
            mAudioManager.registerAudioDeviceCallback(mAudioDeviceCallback, mHandler);
            mAudioManager.registerAudioPlaybackCallback(mAudioPlaybackCallback, mHandler);
            mAudioManager.addOnModeChangedListener(
                    requireContext().getMainExecutor(), mModeChangedListener);
        }
        refreshState();
        mHandler.postDelayed(mReconcileRunnable, RECONCILE_INTERVAL_MS);
    }

    @Override
    public void onPause() {
        super.onPause();
        mHandler.removeCallbacksAndMessages(null);
        HiFiController.removeListener(mControllerListener);
        dismissLineOutDialog();
        try {
            requireContext().unregisterReceiver(mHeadsetReceiver);
        } catch (IllegalArgumentException ignored) {
            // Receiver already unregistered.
        }
        if (mAudioManager != null) {
            mAudioManager.unregisterAudioDeviceCallback(mAudioDeviceCallback);
            mAudioManager.unregisterAudioPlaybackCallback(mAudioPlaybackCallback);
            mAudioManager.removeOnModeChangedListener(mModeChangedListener);
        }
    }

    private void scheduleStaggeredRefresh() {
        HiFiController.scheduleStaggeredRefresh(mHandler, mRefreshRunnable);
    }

    private void showLineOutConfirmDialog() {
        if (!isAdded()) return;
        dismissLineOutDialog();
        mLineOutDialog = new MaterialAlertDialogBuilder(requireContext())
                .setTitle(R.string.hifi_lineout_confirm_title)
                .setMessage(R.string.hifi_lineout_confirm_message)
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.hifi_lineout_confirm_positive, (dialog, which) -> {
                    if (!isAdded() || mAudioManager == null) return;
                    HiFiController.setGainMode(mAudioManager, HiFiController.GAIN_LINEOUT);
                    if (mGainPref != null) {
                        mGainPref.setValue(HiFiController.GAIN_LINEOUT);
                        updateGainSummary(HiFiController.GAIN_LINEOUT);
                    }
                    scheduleStaggeredRefresh();
                })
                .show();
    }

    private void dismissLineOutDialog() {
        if (mLineOutDialog != null) {
            if (mLineOutDialog.isShowing()) {
                mLineOutDialog.dismiss();
            }
            mLineOutDialog = null;
        }
    }

    private void refreshState() {
        if (!isAdded() || mAudioManager == null) return;

        HiFiController.State state = HiFiController.readAllState(mAudioManager);
        boolean enabled = state.enabled;
        boolean active = state.active;
        boolean bypassed = HiFiController.isBypassedByCallOrRingtone(mAudioManager);
        String gainMode = state.gainMode;
        int impedanceOhms = state.impedanceOhms;
        String effectiveGain = state.effectiveGain;
        String filter = state.filter;
        boolean wiredConnected = HiFiController.isWiredHeadphoneConnected(mAudioManager);

        String snapshot = enabled + "|" + active + "|" + bypassed + "|" + gainMode + "|"
                + impedanceOhms + "|" + effectiveGain + "|" + filter + "|" + wiredConnected;
        if (snapshot.equals(mLastSnapshot)) {
            return;
        }
        mLastSnapshot = snapshot;

        if (mEnablePref != null) {
            if (mEnablePref.isChecked() != enabled) {
                mEnablePref.setChecked(enabled);
            }
            if (!enabled) {
                mEnablePref.setSummary(R.string.hifi_enable_summary_off);
            } else if (active) {
                mEnablePref.setSummary(R.string.hifi_enable_summary_active);
            } else if (bypassed) {
                mEnablePref.setSummary(R.string.hifi_enable_summary_bypassed);
            } else {
                mEnablePref.setSummary(R.string.hifi_enable_summary_standby);
            }
        }

        if (mStatusPref != null) {
            int stateResId;
            if (!enabled) {
                stateResId = R.string.hifi_status_state_off;
            } else if (active) {
                stateResId = R.string.hifi_status_state_active;
            } else if (bypassed) {
                stateResId = R.string.hifi_status_state_bypassed;
            } else {
                stateResId = R.string.hifi_status_state_standby;
            }
            String stateText = getString(stateResId);
            String impedanceText = formatImpedance(impedanceOhms, wiredConnected);
            String gainText = formatAppliedGain(
                    enabled, gainMode, effectiveGain, impedanceOhms, wiredConnected);
            mStatusPref.setSummary(getString(
                    R.string.hifi_status_summary_format, stateText, impedanceText, gainText));
        }

        if (mGainPref != null) {
            if (!TextUtils.equals(mGainPref.getValue(), gainMode)) {
                mGainPref.setValue(gainMode);
            }
            updateGainSummary(gainMode);
        }

        if (mFilterPref != null) {
            if (!TextUtils.equals(mFilterPref.getValue(), filter)) {
                mFilterPref.setValue(filter);
            }
            updateFilterSummary(filter);
        }
    }

    private String formatImpedance(int impedanceOhms, boolean wiredConnected) {
        if (impedanceOhms > 0) {
            return getString(R.string.hifi_status_impedance_ohms, impedanceOhms);
        }
        return getString(wiredConnected
                ? R.string.hifi_status_impedance_unknown
                : R.string.hifi_status_impedance_unplugged);
    }

    private String formatAppliedGain(boolean enabled, String gainMode, String effectiveGain,
            int impedanceOhms, boolean wiredConnected) {
        if (!enabled) {
            return getString(R.string.hifi_status_gain_inactive);
        }
        if (HiFiController.GAIN_LINEOUT.equals(gainMode)) {
            return getString(HiFiController.GAIN_HIGH.equals(effectiveGain)
                    ? R.string.hifi_status_gain_lineout_high
                    : R.string.hifi_status_gain_lineout_low);
        }
        if (HiFiController.isGainClamped(gainMode, effectiveGain)) {
            if (impedanceOhms > 0 && impedanceOhms < HiFiController.HIGH_GAIN_MIN_IMPEDANCE_OHMS) {
                return getString(R.string.hifi_status_gain_clamped_low_impedance);
            }
            if (impedanceOhms <= 0 && !wiredConnected) {
                return getString(R.string.hifi_status_gain_clamped_unplugged);
            }
            return getString(R.string.hifi_status_gain_clamped_unknown);
        }
        return getString(HiFiController.GAIN_HIGH.equals(effectiveGain)
                ? R.string.hifi_status_gain_high
                : R.string.hifi_status_gain_low);
    }

    private void updateGainSummary(String gainMode) {
        if (mGainPref == null) return;
        switch (HiFiController.normalizeGainMode(gainMode)) {
            case HiFiController.GAIN_LOW:
                mGainPref.setSummary(R.string.hifi_gain_low);
                break;
            case HiFiController.GAIN_HIGH:
                mGainPref.setSummary(R.string.hifi_gain_high);
                break;
            case HiFiController.GAIN_LINEOUT:
                mGainPref.setSummary(R.string.hifi_gain_lineout);
                break;
            case HiFiController.GAIN_AUTO:
            default:
                mGainPref.setSummary(R.string.hifi_gain_auto);
                break;
        }
    }

    private void updateFilterSummary(String filter) {
        if (mFilterPref == null) return;
        switch (HiFiController.normalizeFilter(filter)) {
            case HiFiController.FILTER_FAST:
                mFilterPref.setSummary(R.string.hifi_filter_fast);
                break;
            case HiFiController.FILTER_SLOW:
                mFilterPref.setSummary(R.string.hifi_filter_slow);
                break;
            case HiFiController.FILTER_MIN_PHASE:
                mFilterPref.setSummary(R.string.hifi_filter_min_phase);
                break;
            case HiFiController.FILTER_CUSTOM:
            default:
                mFilterPref.setSummary(R.string.hifi_filter_custom);
                break;
        }
    }
}
