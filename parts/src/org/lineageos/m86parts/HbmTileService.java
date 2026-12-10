/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package org.lineageos.m86parts;

import android.os.Handler;
import android.os.Looper;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

public class HbmTileService extends TileService {
    private static final long TOGGLE_REFRESH_DELAY_MS = 100;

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
        if (!PanelController.isHbmAvailable()) {
            updateTile();
            return;
        }
        boolean next = !PanelController.isHbmEnabled();
        PanelController.setHbmEnabled(next);
        updateTileState(next);
        mHandler.removeCallbacks(mUpdateRunnable);
        mHandler.postDelayed(mUpdateRunnable, TOGGLE_REFRESH_DELAY_MS);
    }

    private void updateTile() {
        if (!PanelController.isHbmAvailable()) {
            Tile tile = getQsTile();
            if (tile == null) return;
            tile.setLabel(getString(R.string.display_hbm_tile_label));
            tile.setState(Tile.STATE_UNAVAILABLE);
            tile.setSubtitle(getString(R.string.display_hbm_tile_unavailable));
            tile.updateTile();
            return;
        }
        updateTileState(PanelController.isHbmEnabled());
    }

    private void updateTileState(boolean enabled) {
        Tile tile = getQsTile();
        if (tile == null) return;
        tile.setLabel(getString(R.string.display_hbm_tile_label));
        tile.setState(enabled ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(getString(enabled
                ? R.string.display_hbm_tile_on
                : R.string.display_hbm_tile_off));
        tile.updateTile();
    }
}
