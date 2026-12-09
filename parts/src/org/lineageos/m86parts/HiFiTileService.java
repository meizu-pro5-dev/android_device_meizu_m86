/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.media.AudioManager;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

public class HiFiTileService extends TileService {
    @Override
    public void onStartListening() {
        super.onStartListening();
        updateTile();
    }

    @Override
    public void onClick() {
        super.onClick();
        AudioManager am = getSystemService(AudioManager.class);
        if (am == null) return;
        boolean next = !HiFiController.isEnabled(am);
        HiFiController.setEnabled(am, next);
        updateTile();
    }

    private void updateTile() {
        Tile tile = getQsTile();
        AudioManager am = getSystemService(AudioManager.class);
        if (tile == null || am == null) return;

        boolean enabled = HiFiController.isEnabled(am);
        boolean active = HiFiController.isActive(am);
        String gain = HiFiController.getGain(am);

        tile.setLabel(getString(R.string.hifi_tile_label));
        tile.setState(enabled ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        if (!enabled) {
            tile.setSubtitle(getString(R.string.hifi_tile_subtitle_off));
        } else if (active) {
            tile.setSubtitle(getString(
                    HiFiController.GAIN_HIGH.equals(gain)
                            ? R.string.hifi_tile_subtitle_active_high
                            : R.string.hifi_tile_subtitle_active_low));
        } else {
            tile.setSubtitle(getString(R.string.hifi_tile_subtitle_standby));
        }
        tile.updateTile();
    }
}
