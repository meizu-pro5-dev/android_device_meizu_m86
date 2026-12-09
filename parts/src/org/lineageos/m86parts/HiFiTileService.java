/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.media.AudioManager;
import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

public class HiFiTileService extends TileService {
    private static final long TOGGLE_REFRESH_DELAY_MS = 200;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mUpdateRunnable = this::updateTile;

    @Override
    public void onStartListening() {
        super.onStartListening();
        updateTile();
    }

    @Override
    public void onStopListening() {
        super.onStopListening();
        mHandler.removeCallbacks(mUpdateRunnable);
    }

    @Override
    public void onClick() {
        super.onClick();
        AudioManager am = getSystemService(AudioManager.class);
        if (am == null) return;
        boolean next = !HiFiController.isEnabled(am);
        HiFiController.setEnabled(am, next);
        updateTile();
        mHandler.removeCallbacks(mUpdateRunnable);
        mHandler.postDelayed(mUpdateRunnable, TOGGLE_REFRESH_DELAY_MS);
    }

    private void updateTile() {
        Tile tile = getQsTile();
        AudioManager am = getSystemService(AudioManager.class);
        if (tile == null || am == null) return;

        boolean enabled = HiFiController.isEnabled(am);
        boolean active = HiFiController.isActive(am);
        String gainMode = HiFiController.getGainMode(am);
        String effectiveGain = HiFiController.getEffectiveGain(am);

        tile.setLabel(getString(R.string.hifi_tile_label));
        tile.setState(enabled ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(formatSubtitle(enabled, active, gainMode, effectiveGain));
        tile.updateTile();
    }

    private String formatSubtitle(
            boolean enabled, boolean active, String gainMode, String effectiveGain) {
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
