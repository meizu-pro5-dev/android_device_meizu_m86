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
import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

import java.util.List;

public class HiFiTileService extends TileService {
    private static final long RECONCILE_INTERVAL_MS = 1500L;

    private boolean mListening;
    private String mLastSnapshot;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mUpdateRunnable = this::updateTile;
    private final Runnable mReconcileRunnable = new Runnable() {
        @Override
        public void run() {
            if (!mListening) return;
            updateTile();
            mHandler.postDelayed(this, RECONCILE_INTERVAL_MS);
        }
    };
    private final Runnable mControllerListener = () -> {
        if (!mListening) return;
        updateTile();
        scheduleStaggeredRefresh();
    };
    private final AudioManager.OnModeChangedListener mModeChangedListener = mode -> {
        if (!mListening) return;
        updateTile();
        scheduleStaggeredRefresh();
    };
    private final BroadcastReceiver mHeadsetReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (!mListening) return;
            updateTile();
            scheduleStaggeredRefresh();
        }
    };
    private final AudioDeviceCallback mAudioDeviceCallback = new AudioDeviceCallback() {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
            if (mListening && HiFiController.hasWiredAnalogOutput(addedDevices)) {
                updateTile();
                scheduleStaggeredRefresh();
            }
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
            if (mListening && HiFiController.hasWiredAnalogOutput(removedDevices)) {
                updateTile();
                scheduleStaggeredRefresh();
            }
        }
    };
    private final AudioManager.AudioPlaybackCallback mAudioPlaybackCallback =
            new AudioManager.AudioPlaybackCallback() {
                @Override
                public void onPlaybackConfigChanged(List<AudioPlaybackConfiguration> configs) {
                    if (mListening) {
                        scheduleStaggeredRefresh();
                    }
                }
            };

    @Override
    public void onStartListening() {
        super.onStartListening();
        if (mListening) return;
        mListening = true;
        mLastSnapshot = null;
        registerReceiver(
                mHeadsetReceiver,
                new IntentFilter(AudioManager.ACTION_HEADSET_PLUG),
                Context.RECEIVER_NOT_EXPORTED);
        HiFiController.addListener(mControllerListener);
        AudioManager am = getSystemService(AudioManager.class);
        if (am != null) {
            am.registerAudioDeviceCallback(mAudioDeviceCallback, mHandler);
            am.registerAudioPlaybackCallback(mAudioPlaybackCallback, mHandler);
            am.addOnModeChangedListener(getMainExecutor(), mModeChangedListener);
        }
        updateTile();
        mHandler.postDelayed(mReconcileRunnable, RECONCILE_INTERVAL_MS);
    }

    @Override
    public void onStopListening() {
        super.onStopListening();
        mListening = false;
        mHandler.removeCallbacksAndMessages(null);
        HiFiController.removeListener(mControllerListener);
        try {
            unregisterReceiver(mHeadsetReceiver);
        } catch (IllegalArgumentException ignored) {
            // Receiver already unregistered.
        }
        AudioManager am = getSystemService(AudioManager.class);
        if (am != null) {
            am.unregisterAudioDeviceCallback(mAudioDeviceCallback);
            am.unregisterAudioPlaybackCallback(mAudioPlaybackCallback);
            am.removeOnModeChangedListener(mModeChangedListener);
        }
    }

    @Override
    public void onClick() {
        super.onClick();
        AudioManager am = getSystemService(AudioManager.class);
        if (am == null) return;
        boolean next = !HiFiController.isEnabled(am);
        HiFiController.setEnabled(am, next);
        updateTile();
        scheduleStaggeredRefresh();
    }

    private void scheduleStaggeredRefresh() {
        HiFiController.scheduleStaggeredRefresh(mHandler, mUpdateRunnable);
    }

    private void updateTile() {
        Tile tile = getQsTile();
        AudioManager am = getSystemService(AudioManager.class);
        if (tile == null || am == null) return;

        HiFiController.State state = HiFiController.readTileState(am);
        boolean enabled = state.enabled;
        boolean active = state.active;
        boolean bypassed = HiFiController.isBypassedByCallOrRingtone(am);
        String gainMode = state.gainMode;
        String effectiveGain = state.effectiveGain;

        String snapshot = enabled + "|" + active + "|" + bypassed + "|"
                + gainMode + "|" + effectiveGain;
        if (snapshot.equals(mLastSnapshot)) {
            return;
        }
        mLastSnapshot = snapshot;

        tile.setLabel(getString(R.string.hifi_tile_label));
        tile.setState(enabled ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(formatSubtitle(enabled, active, bypassed, gainMode, effectiveGain));
        tile.updateTile();
    }

    private String formatSubtitle(
            boolean enabled, boolean active, boolean bypassed,
            String gainMode, String effectiveGain) {
        if (!enabled) {
            return getString(R.string.hifi_tile_subtitle_off);
        }
        if (active) {
            switch (gainMode) {
                case HiFiController.GAIN_LINEOUT:
                    return getString(R.string.hifi_tile_subtitle_active_lineout);
                case HiFiController.GAIN_LOW:
                    return getString(R.string.hifi_tile_subtitle_active_low);
                case HiFiController.GAIN_HIGH:
                    return getString(HiFiController.isGainClamped(gainMode, effectiveGain)
                            ? R.string.hifi_tile_subtitle_active_clamped
                            : R.string.hifi_tile_subtitle_active_high);
                case HiFiController.GAIN_AUTO:
                default:
                    return getString(HiFiController.GAIN_HIGH.equals(effectiveGain)
                            ? R.string.hifi_tile_subtitle_active_auto_high
                            : R.string.hifi_tile_subtitle_active_auto_low);
            }
        }
        if (bypassed) {
            return getString(R.string.hifi_tile_subtitle_bypassed);
        }
        switch (gainMode) {
            case HiFiController.GAIN_LINEOUT:
                return getString(R.string.hifi_tile_subtitle_standby_lineout);
            case HiFiController.GAIN_LOW:
                return getString(R.string.hifi_tile_subtitle_standby_low);
            case HiFiController.GAIN_HIGH:
                return getString(R.string.hifi_tile_subtitle_standby_high);
            case HiFiController.GAIN_AUTO:
            default:
                return getString(R.string.hifi_tile_subtitle_standby_auto);
        }
    }
}
