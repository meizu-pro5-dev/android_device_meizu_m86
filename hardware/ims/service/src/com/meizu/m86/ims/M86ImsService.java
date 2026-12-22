/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.telephony.SubscriptionManager;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsService;
import android.telephony.ims.feature.ImsFeature;
import android.telephony.ims.feature.MmTelFeature;
import android.telephony.ims.stub.ImsConfigImplBase;
import android.telephony.ims.stub.ImsFeatureConfiguration;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.util.Log;

import vendor.meizu.m86.ims.ImsCallInfo;
import vendor.meizu.m86.ims.ImsRegistrationInfo;

import java.util.concurrent.Executor;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Native Android 17 ImsService for Meizu PRO 5 (m86 / Exynos 7420 / Shannon 333).
 *
 * Supports both DSDS slots (slot 0 and slot 1 — critical since outer Slot 1 carries the
 * active China Mobile CMCC LTE/VoLTE SIM). Bridges Android Telephony ImsResolver /
 * ImsPhoneCallTracker to the vendor IM86Ims AIDL HAL hosted inside
 * android.hardware.radio-service.m86.
 */
public final class M86ImsService extends ImsService implements M86ImsHalClient.EventListener {
    private static final String TAG = "M86ImsService";
    public static final int NUM_SLOTS = 2;

    private final Object mLock = new Object();
    private final M86MmTelFeature[] mFeatures = new M86MmTelFeature[NUM_SLOTS];
    private final M86ImsRegistration[] mRegistrations = new M86ImsRegistration[NUM_SLOTS];
    private final M86ImsConfig[] mConfigs = new M86ImsConfig[NUM_SLOTS];
    private final boolean[] mImsEnabled = new boolean[NUM_SLOTS];
    private final int[] mEnabledSubIds = new int[] {
            SubscriptionManager.INVALID_SUBSCRIPTION_ID,
            SubscriptionManager.INVALID_SUBSCRIPTION_ID,
    };

    private static final Executor INBOUND_EXECUTOR = Runnable::run;

    private ExecutorService mEventExecutor;
    private ExecutorService mRpcExecutor;
    private final Executor mSafeRpcExecutor = this::executeHalRpc;
    private M86ImsHalClient mHalClient;
    private M86ImsPdnManager mPdnManager;

    private void executeHalEvent(Runnable task) {
        ExecutorService exec = mEventExecutor;
        if (exec == null || exec.isShutdown()) {
            return;
        }
        exec.execute(() -> {
            try {
                task.run();
            } catch (Throwable t) {
                Log.e(TAG, "Uncaught exception on M86ImsEventWorker", t);
            }
        });
    }

    private void executeHalRpc(Runnable task) {
        ExecutorService exec = mRpcExecutor;
        if (exec == null || exec.isShutdown()) {
            return;
        }
        exec.execute(() -> {
            try {
                task.run();
            } catch (Throwable t) {
                Log.e(TAG, "Uncaught exception on M86ImsRpcWorker", t);
            }
        });
    }

    @Override
    public void onCreate() {
        super.onCreate();
        Log.i(TAG, "Creating M86ImsService (slots=" + NUM_SLOTS + ")");
        mEventExecutor = Executors.newSingleThreadExecutor(r -> {
            Thread t = new Thread(r, "M86ImsEventWorker");
            t.setDaemon(true);
            return t;
        });
        mRpcExecutor = Executors.newSingleThreadExecutor(r -> {
            Thread t = new Thread(r, "M86ImsRpcWorker");
            t.setDaemon(true);
            return t;
        });
        mHalClient = new M86ImsHalClient(this);
        mPdnManager = new M86ImsPdnManager(this, mHalClient, NUM_SLOTS);

        synchronized (mLock) {
            for (int slot = 0; slot < NUM_SLOTS; slot++) {
                mRegistrations[slot] = new M86ImsRegistration(slot, INBOUND_EXECUTOR);
                mConfigs[slot] = new M86ImsConfig(slot, mHalClient, INBOUND_EXECUTOR);
            }
        }
        mHalClient.start();
    }

    @Override
    public void onDestroy() {
        Log.i(TAG, "Destroying M86ImsService");
        if (mPdnManager != null) {
            mPdnManager.releaseAll();
        }
        if (mHalClient != null) {
            mHalClient.stop();
        }
        if (mRpcExecutor != null) {
            mRpcExecutor.shutdownNow();
        }
        if (mEventExecutor != null) {
            mEventExecutor.shutdownNow();
        }
        super.onDestroy();
    }

    @Override
    public Executor getExecutor() {
        return INBOUND_EXECUTOR;
    }

    @Override
    public long getImsServiceCapabilities() {
        return 0L;
    }

    @Override
    public ImsFeatureConfiguration querySupportedImsFeatures() {
        ImsFeatureConfiguration.Builder builder = new ImsFeatureConfiguration.Builder();
        for (int slot = 0; slot < NUM_SLOTS; slot++) {
            builder.addFeature(slot, ImsFeature.FEATURE_MMTEL);
        }
        return builder.build();
    }

    @Override
    public void readyForFeatureCreation() {
        Log.i(TAG, "readyForFeatureCreation()");
        if (mHalClient != null) {
            mHalClient.start();
        }
    }

    @Override
    public MmTelFeature createMmTelFeatureForSubscription(int slotId, int subscriptionId) {
        if (!isValidSlot(slotId)) {
            Log.w(TAG, "createMmTelFeatureForSubscription: invalid slotId=" + slotId);
            return null;
        }
        Log.i(TAG, "createMmTelFeatureForSubscription(slot=" + slotId
                + ", subId=" + subscriptionId + ")");
        M86MmTelFeature oldFeature;
        M86MmTelFeature feature;
        synchronized (mLock) {
            oldFeature = mFeatures[slotId];
            feature = new M86MmTelFeature(slotId, subscriptionId, mHalClient,
                    mRegistrations[slotId], INBOUND_EXECUTOR, mSafeRpcExecutor,
                    () -> executeHalRpc(() -> syncSlotStateFromHal(slotId)));
            mFeatures[slotId] = feature;
        }
        if (oldFeature != null) {
            oldFeature.clearAllSessions(ImsReasonInfo.CODE_LOCAL_IMS_SERVICE_DOWN,
                    "MmTelFeature replaced");
            oldFeature.getSmsImpl().failAllPendingSms();
        }
        return feature;
    }

    @Override
    public ImsRegistrationImplBase getRegistrationForSubscription(int slotId, int subscriptionId) {
        if (!isValidSlot(slotId)) {
            return null;
        }
        synchronized (mLock) {
            return mRegistrations[slotId];
        }
    }

    @Override
    public ImsConfigImplBase getConfigForSubscription(int slotId, int subscriptionId) {
        if (!isValidSlot(slotId)) {
            return null;
        }
        synchronized (mLock) {
            return mConfigs[slotId];
        }
    }

    @Override
    public void enableImsForSubscription(int slotId, int subscriptionId) {
        if (!isValidSlot(slotId)) {
            return;
        }
        Log.i(TAG, "enableImsForSubscription(slot=" + slotId + ", subId=" + subscriptionId + ")");
        M86MmTelFeature feature;
        synchronized (mLock) {
            mImsEnabled[slotId] = true;
            mEnabledSubIds[slotId] = subscriptionId;
            feature = mFeatures[slotId];
        }
        if (mPdnManager != null) {
            mPdnManager.requestImsPdn(slotId, subscriptionId);
        }
        executeHalRpc(() -> {
            if (mHalClient != null) {
                mHalClient.setImsEnabled(slotId, true);
                if (feature != null) {
                    feature.pushEnabledCapabilitiesToHal();
                }
                syncSlotStateFromHal(slotId);
            }
        });
    }

    @Override
    public void disableImsForSubscription(int slotId, int subscriptionId) {
        if (!isValidSlot(slotId)) {
            return;
        }
        Log.i(TAG, "disableImsForSubscription(slot=" + slotId + ", subId=" + subscriptionId + ")");
        M86ImsRegistration reg;
        M86MmTelFeature feature;
        synchronized (mLock) {
            mImsEnabled[slotId] = false;
            mEnabledSubIds[slotId] = SubscriptionManager.INVALID_SUBSCRIPTION_ID;
            reg = mRegistrations[slotId];
            feature = mFeatures[slotId];
        }
        if (mPdnManager != null) {
            mPdnManager.releaseImsPdn(slotId);
        }
        executeHalRpc(() -> {
            if (mHalClient != null) {
                mHalClient.setImsEnabled(slotId, false);
            }
        });
        executeHalEvent(() -> {
            boolean stillDisabled;
            synchronized (mLock) {
                stillDisabled = !mImsEnabled[slotId];
            }
            if (!stillDisabled) {
                return;
            }
            if (feature != null) {
                feature.updateHalCapabilities(0);
                feature.clearAllSessions(ImsReasonInfo.CODE_LOCAL_POWER_OFF, "IMS disabled");
                feature.getSmsImpl().failAllPendingSms();
            }
            if (reg != null) {
                reg.notifyDeregisteredLocal(ImsReasonInfo.CODE_LOCAL_POWER_OFF, "IMS disabled");
            }
        });
    }

    // ---- M86ImsHalClient.EventListener ----

    @Override
    public void onHalConnected() {
        executeHalRpc(() -> {
            Log.i(TAG, "IM86Ims HAL connected; re-syncing enabled slots");
            if (mPdnManager != null) {
                mPdnManager.resendActivePdnsToHal();
            }
            for (int slot = 0; slot < NUM_SLOTS; slot++) {
                boolean enabled;
                M86MmTelFeature feature;
                synchronized (mLock) {
                    enabled = mImsEnabled[slot];
                    feature = mFeatures[slot];
                }
                if (enabled) {
                    mHalClient.setImsEnabled(slot, true);
                    if (feature != null) {
                        feature.pushEnabledCapabilitiesToHal();
                    }
                }
                syncSlotStateFromHal(slot);
            }
        });
    }

    @Override
    public void onHalDisconnected() {
        executeHalEvent(() -> {
            Log.w(TAG, "IM86Ims HAL disconnected; marking slots deregistered");
            for (int slot = 0; slot < NUM_SLOTS; slot++) {
                M86ImsRegistration reg;
                M86MmTelFeature feature;
                synchronized (mLock) {
                    reg = mRegistrations[slot];
                    feature = mFeatures[slot];
                }
                if (feature != null) {
                    feature.updateHalCapabilities(0);
                    feature.clearAllSessions(ImsReasonInfo.CODE_LOCAL_IMS_SERVICE_DOWN,
                            "Vendor IMS HAL disconnected");
                    feature.getSmsImpl().failAllPendingSms();
                }
                if (reg != null) {
                    reg.notifyDeregisteredLocal(ImsReasonInfo.CODE_LOCAL_IMS_SERVICE_DOWN,
                            "Vendor IMS HAL disconnected");
                }
            }
        });
    }

    @Override
    public void onRegistrationChanged(ImsRegistrationInfo info) {
        if (info == null || !isValidSlot(info.slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86ImsRegistration reg;
            M86MmTelFeature feature;
            synchronized (mLock) {
                reg = mRegistrations[info.slotId];
                feature = mFeatures[info.slotId];
            }
            if (reg != null) {
                reg.updateRegistration(info);
            }
            if (feature != null) {
                feature.updateHalCapabilities(
                        info.regState == ImsRegistrationInfo.REG_STATE_REGISTERED
                                ? info.capabilityMask
                                : 0);
            }
        });
    }

    @Override
    public void onCapabilitiesChanged(int slotId, int capabilityMask) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.updateHalCapabilities(capabilityMask);
            }
        });
    }

    @Override
    public void onCallsChanged(int slotId, ImsCallInfo[] calls) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.handleCallsChanged(calls);
            }
        });
    }

    @Override
    public void onRingbackTone(int slotId, boolean playTone) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.handleRingbackTone(playTone);
            }
        });
    }

    @Override
    public void onSrvccStateChanged(int slotId, int srvccState) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.handleSrvccStateChanged(srvccState);
            }
        });
    }

    @Override
    public void onAudioCodecChanged(int slotId, int audioQuality) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.handleAudioCodecChanged(audioQuality);
            }
        });
    }

    @Override
    public void onSmsSendResult(int slotId, int token, int messageRef, int status, int reason,
            int networkErrorCode) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.getSmsImpl().handleSendSmsResult(token, messageRef, status, reason,
                        networkErrorCode);
            }
        });
    }

    @Override
    public void onSmsReceived(int slotId, int token, String format, byte[] pdu) {
        if (!isValidSlot(slotId)) {
            return;
        }
        executeHalEvent(() -> {
            M86MmTelFeature feature;
            synchronized (mLock) {
                feature = mFeatures[slotId];
            }
            if (feature != null) {
                feature.getSmsImpl().handleIncomingSms(token, format, pdu);
            }
        });
    }

    private void syncSlotStateFromHal(int slotId) {
        final ImsRegistrationInfo info = mHalClient.getRegistrationInfo(slotId);
        final ImsCallInfo[] calls = mHalClient.getCurrentCalls(slotId);
        executeHalEvent(() -> {
            M86ImsRegistration reg;
            M86MmTelFeature feature;
            synchronized (mLock) {
                reg = mRegistrations[slotId];
                feature = mFeatures[slotId];
            }
            if (info != null) {
                if (reg != null) {
                    reg.updateRegistration(info);
                }
                if (feature != null) {
                    feature.updateHalCapabilities(
                            info.regState == ImsRegistrationInfo.REG_STATE_REGISTERED
                                    ? info.capabilityMask
                                    : 0);
                }
            }
            if (calls != null && calls.length > 0 && feature != null) {
                feature.handleCallsChanged(calls);
            }
        });
    }

    private static boolean isValidSlot(int slotId) {
        return slotId >= 0 && slotId < NUM_SLOTS;
    }
}
