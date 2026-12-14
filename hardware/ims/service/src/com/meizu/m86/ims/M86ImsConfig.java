/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.telephony.ims.ProvisioningManager;
import android.telephony.ims.stub.ImsConfigImplBase;
import android.util.SparseArray;
import android.util.SparseIntArray;

import java.util.concurrent.Executor;

/**
 * Per-slot IMS provisioning/configuration store backed by vendor IM86Ims HAL.
 * Defaults VoLTE provisioning to enabled so Telephony and Settings expose VoLTE immediately
 * for carriers that do not require an external entitlement server (e.g. CMCC).
 */
public final class M86ImsConfig extends ImsConfigImplBase {
    private final int mSlotId;
    private final M86ImsHalClient mHalClient;
    private final Object mLock = new Object();
    private final SparseIntArray mIntConfigs = new SparseIntArray();
    private final SparseArray<String> mStringConfigs = new SparseArray<>();

    public M86ImsConfig(int slotId, M86ImsHalClient halClient, Executor executor) {
        super(executor);
        mSlotId = slotId;
        mHalClient = halClient;
        synchronized (mLock) {
            mIntConfigs.put(ProvisioningManager.KEY_VOLTE_PROVISIONING_STATUS,
                    ProvisioningManager.PROVISIONING_VALUE_ENABLED);
            mIntConfigs.put(ProvisioningManager.KEY_VT_PROVISIONING_STATUS,
                    ProvisioningManager.PROVISIONING_VALUE_DISABLED);
            mIntConfigs.put(ProvisioningManager.KEY_VOICE_OVER_WIFI_ROAMING_ENABLED_OVERRIDE,
                    ProvisioningManager.PROVISIONING_VALUE_DISABLED);
            mIntConfigs.put(ProvisioningManager.KEY_VOICE_OVER_WIFI_ENABLED_OVERRIDE,
                    ProvisioningManager.PROVISIONING_VALUE_DISABLED);
        }
    }

    @Override
    public int setConfig(int item, int value) {
        synchronized (mLock) {
            mIntConfigs.put(item, value);
        }
        mHalClient.setConfigInt(mSlotId, item, value);
        notifyProvisionedValueChanged(item, value);
        return CONFIG_RESULT_SUCCESS;
    }

    @Override
    public int setConfig(int item, String value) {
        synchronized (mLock) {
            mStringConfigs.put(item, value);
        }
        mHalClient.setConfigString(mSlotId, item, value);
        notifyProvisionedValueChanged(item, value);
        return CONFIG_RESULT_SUCCESS;
    }

    @Override
    public int getConfigInt(int item) {
        synchronized (mLock) {
            return mIntConfigs.get(item, CONFIG_RESULT_UNKNOWN);
        }
    }

    @Override
    public String getConfigString(int item) {
        synchronized (mLock) {
            return mStringConfigs.get(item, null);
        }
    }
}
