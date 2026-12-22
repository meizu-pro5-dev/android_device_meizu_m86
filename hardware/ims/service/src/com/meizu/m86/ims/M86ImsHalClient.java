/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.RemoteException;
import android.os.ServiceManager;
import android.util.Log;

import vendor.meizu.m86.ims.IM86Ims;
import vendor.meizu.m86.ims.IM86ImsCallback;
import vendor.meizu.m86.ims.ImsCallInfo;
import vendor.meizu.m86.ims.ImsPdnInfo;
import vendor.meizu.m86.ims.ImsRegistrationInfo;

import java.util.NoSuchElementException;

/**
 * Thread-safe VINTF AIDL client connecting M86ImsService to vendor.meizu.m86.ims.IM86Ims/default
 * hosted inside android.hardware.radio-service.m86. Automatically recovers across vendor HAL /
 * CP restarts using IBinder.DeathRecipient and bounded exponential backoff.
 */
public final class M86ImsHalClient {
    private static final String TAG = "M86ImsHalClient";
    private static final String SERVICE_FQNAME = IM86Ims.DESCRIPTOR + "/default";
    private static final long INITIAL_RETRY_MS = 500L;
    private static final long MAX_RETRY_MS = 5000L;

    public interface EventListener {
        void onHalConnected();
        void onHalDisconnected();
        void onRegistrationChanged(ImsRegistrationInfo info);
        void onCapabilitiesChanged(int slotId, int capabilityMask);
        void onCallsChanged(int slotId, ImsCallInfo[] calls);
        void onRingbackTone(int slotId, boolean playTone);
        void onSrvccStateChanged(int slotId, int srvccState);
        void onAudioCodecChanged(int slotId, int audioQuality);
        void onSmsSendResult(int slotId, int token, int messageRef, int status, int reason,
                int networkErrorCode);
        void onSmsReceived(int slotId, int token, String format, byte[] pdu);
    }

    private final Object mLock = new Object();
    private final EventListener mListener;
    private final HandlerThread mReconnectThread;
    private final Handler mReconnectHandler;

    private IM86Ims mService;
    private IBinder mBinder;
    private IBinder.DeathRecipient mActiveDeathRecipient;
    private boolean mStarted;
    private long mRetryDelayMs = INITIAL_RETRY_MS;

    private final IM86ImsCallback.Stub mCallback = new IM86ImsCallback.Stub() {
        @Override
        public void onRegistrationChanged(ImsRegistrationInfo info) {
            if (info != null) {
                mListener.onRegistrationChanged(info);
            }
        }

        @Override
        public void onCapabilitiesChanged(int slotId, int capabilityMask) {
            mListener.onCapabilitiesChanged(slotId, capabilityMask);
        }

        @Override
        public void onCallsChanged(int slotId, ImsCallInfo[] calls) {
            mListener.onCallsChanged(slotId, calls != null ? calls : new ImsCallInfo[0]);
        }

        @Override
        public void onRingbackTone(int slotId, boolean playTone) {
            mListener.onRingbackTone(slotId, playTone);
        }

        @Override
        public void onSrvccStateChanged(int slotId, int srvccState) {
            mListener.onSrvccStateChanged(slotId, srvccState);
        }

        @Override
        public void onAudioCodecChanged(int slotId, int audioQuality) {
            mListener.onAudioCodecChanged(slotId, audioQuality);
        }

        @Override
        public void onSmsSendResult(int slotId, int token, int messageRef, int status, int reason,
                int networkErrorCode) {
            mListener.onSmsSendResult(slotId, token, messageRef, status, reason, networkErrorCode);
        }

        @Override
        public void onSmsReceived(int slotId, int token, String format, byte[] pdu) {
            mListener.onSmsReceived(slotId, token, format, pdu);
        }

        @Override
        public int getInterfaceVersion() {
            return IM86ImsCallback.VERSION;
        }

        @Override
        public String getInterfaceHash() {
            return IM86ImsCallback.HASH;
        }
    };

    private final Runnable mConnectTask = this::tryConnect;

    public M86ImsHalClient(EventListener listener) {
        mListener = listener;
        mReconnectThread = new HandlerThread("M86ImsHalReconnect");
        mReconnectThread.start();
        mReconnectHandler = new Handler(mReconnectThread.getLooper());
    }

    public void start() {
        synchronized (mLock) {
            if (mStarted) {
                return;
            }
            mStarted = true;
            mRetryDelayMs = INITIAL_RETRY_MS;
        }
        mReconnectHandler.removeCallbacks(mConnectTask);
        mReconnectHandler.post(mConnectTask);
    }

    public void stop() {
        IM86Ims svc;
        IBinder binder;
        IBinder.DeathRecipient dr;
        synchronized (mLock) {
            mStarted = false;
            svc = mService;
            binder = mBinder;
            dr = mActiveDeathRecipient;
            mService = null;
            mBinder = null;
            mActiveDeathRecipient = null;
        }
        mReconnectHandler.removeCallbacksAndMessages(null);
        if (svc != null) {
            try {
                svc.unregisterCallback(mCallback);
            } catch (RemoteException e) {
                Log.w(TAG, "unregisterCallback failed during stop: " + e.getMessage());
            }
        }
        if (binder != null && dr != null) {
            try {
                binder.unlinkToDeath(dr, 0);
            } catch (NoSuchElementException ignored) {
            }
        }
        mReconnectThread.quitSafely();
    }

    public boolean isConnected() {
        synchronized (mLock) {
            return mService != null;
        }
    }

    private void tryConnect() {
        synchronized (mLock) {
            if (!mStarted || mService != null) {
                return;
            }
        }

        IBinder binder = ServiceManager.checkService(SERVICE_FQNAME);
        if (binder == null) {
            scheduleReconnect();
            return;
        }

        IM86Ims svc = IM86Ims.Stub.asInterface(binder);
        if (svc == null) {
            scheduleReconnect();
            return;
        }

        final IBinder targetBinder = binder;
        final IBinder.DeathRecipient dr = () -> {
            Log.w(TAG, "Vendor IM86Ims HAL died; scheduling reconnect");
            handleDisconnectForBinder(targetBinder);
        };

        try {
            targetBinder.linkToDeath(dr, 0);
            svc.registerCallback(mCallback);
        } catch (RemoteException e) {
            Log.w(TAG, "Failed to bind IM86Ims HAL: " + e.getMessage());
            try {
                targetBinder.unlinkToDeath(dr, 0);
            } catch (NoSuchElementException ignored) {
            }
            scheduleReconnect();
            return;
        }

        synchronized (mLock) {
            if (!mStarted) {
                try {
                    svc.unregisterCallback(mCallback);
                    targetBinder.unlinkToDeath(dr, 0);
                } catch (RemoteException | NoSuchElementException ignored) {
                }
                return;
            }
            if (!targetBinder.isBinderAlive()) {
                Log.w(TAG, "Vendor IM86Ims HAL died during connect; scheduling reconnect");
                try {
                    targetBinder.unlinkToDeath(dr, 0);
                } catch (NoSuchElementException ignored) {
                }
                scheduleReconnect();
                return;
            }
            mBinder = targetBinder;
            mActiveDeathRecipient = dr;
            mService = svc;
            mRetryDelayMs = INITIAL_RETRY_MS;
        }

        Log.i(TAG, "Connected to " + SERVICE_FQNAME);
        mListener.onHalConnected();
    }

    private void handleDisconnectForBinder(IBinder deadBinder) {
        boolean wasConnected;
        synchronized (mLock) {
            if (deadBinder != null && mBinder != deadBinder) {
                return;
            }
            wasConnected = (mService != null);
            if (mBinder != null && mActiveDeathRecipient != null) {
                try {
                    mBinder.unlinkToDeath(mActiveDeathRecipient, 0);
                } catch (NoSuchElementException ignored) {
                }
            }
            mBinder = null;
            mActiveDeathRecipient = null;
            mService = null;
        }
        if (wasConnected) {
            mListener.onHalDisconnected();
        }
        scheduleReconnect();
    }

    private void scheduleReconnect() {
        long delay;
        synchronized (mLock) {
            if (!mStarted) {
                return;
            }
            delay = mRetryDelayMs;
            mRetryDelayMs = Math.min(mRetryDelayMs * 2L, MAX_RETRY_MS);
        }
        mReconnectHandler.removeCallbacks(mConnectTask);
        mReconnectHandler.postDelayed(mConnectTask, delay);
    }

    private IM86Ims getService() {
        synchronized (mLock) {
            return mService;
        }
    }

    public void setImsEnabled(int slotId, boolean enabled) {
        IM86Ims svc = getService();
        if (svc == null) {
            Log.w(TAG, "setImsEnabled(slot=" + slotId + ", enabled=" + enabled + "): HAL offline");
            return;
        }
        try {
            svc.setImsEnabled(slotId, enabled);
        } catch (RemoteException e) {
            Log.w(TAG, "setImsEnabled failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }

    public void setFeatureCapabilities(int slotId, int capabilityMask) {
        IM86Ims svc = getService();
        if (svc == null) {
            return;
        }
        try {
            svc.setFeatureCapabilities(slotId, capabilityMask);
        } catch (RemoteException e) {
            Log.w(TAG, "setFeatureCapabilities failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }

    public ImsRegistrationInfo getRegistrationInfo(int slotId) {
        IM86Ims svc = getService();
        if (svc == null) {
            return null;
        }
        try {
            return svc.getRegistrationInfo(slotId);
        } catch (RemoteException e) {
            Log.w(TAG, "getRegistrationInfo failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return null;
        }
    }

    public int dial(int slotId, String number, int clir, int callType, boolean isEmergency) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.dial(slotId, number != null ? number : "", clir, callType, isEmergency);
        } catch (RemoteException e) {
            Log.w(TAG, "dial failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int answer(int slotId, int callId, int callType) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.answer(slotId, callId, callType);
        } catch (RemoteException e) {
            Log.w(TAG, "answer failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int hangup(int slotId, int callId, int reason) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.hangup(slotId, callId, reason);
        } catch (RemoteException e) {
            Log.w(TAG, "hangup failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int reject(int slotId, int callId, int reason) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.reject(slotId, callId, reason);
        } catch (RemoteException e) {
            Log.w(TAG, "reject failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int hold(int slotId, int callId) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.hold(slotId, callId);
        } catch (RemoteException e) {
            Log.w(TAG, "hold failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int resume(int slotId, int callId) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.resume(slotId, callId);
        } catch (RemoteException e) {
            Log.w(TAG, "resume failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int sendDtmf(int slotId, int callId, String digit) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.sendDtmf(slotId, callId, digit != null ? digit : "");
        } catch (RemoteException e) {
            Log.w(TAG, "sendDtmf failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int startDtmf(int slotId, int callId, String digit) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.startDtmf(slotId, callId, digit != null ? digit : "");
        } catch (RemoteException e) {
            Log.w(TAG, "startDtmf failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int stopDtmf(int slotId, int callId) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.stopDtmf(slotId, callId);
        } catch (RemoteException e) {
            Log.w(TAG, "stopDtmf failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public int setMute(int slotId, boolean muted) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.setMute(slotId, muted);
        } catch (RemoteException e) {
            Log.w(TAG, "setMute failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public ImsCallInfo[] getCurrentCalls(int slotId) {
        IM86Ims svc = getService();
        if (svc == null) {
            return new ImsCallInfo[0];
        }
        try {
            ImsCallInfo[] calls = svc.getCurrentCalls(slotId);
            return calls != null ? calls : new ImsCallInfo[0];
        } catch (RemoteException e) {
            Log.w(TAG, "getCurrentCalls failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return new ImsCallInfo[0];
        }
    }

    public int sendSms(int slotId, int token, int messageRef, String smscPdu, byte[] pdu,
            boolean isRetry) {
        IM86Ims svc = getService();
        if (svc == null) {
            return -1;
        }
        try {
            return svc.sendSms(slotId, token, messageRef, smscPdu != null ? smscPdu : "",
                    pdu != null ? pdu : new byte[0], isRetry);
        } catch (RemoteException e) {
            Log.w(TAG, "sendSms failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
            return -1;
        }
    }

    public void acknowledgeSms(int slotId, int token, int messageRef, int result) {
        IM86Ims svc = getService();
        if (svc == null) {
            return;
        }
        try {
            svc.acknowledgeSms(slotId, token, messageRef, result);
        } catch (RemoteException e) {
            Log.w(TAG, "acknowledgeSms failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }

    public void notifyPdnState(ImsPdnInfo pdnInfo) {
        IM86Ims svc = getService();
        if (svc == null || pdnInfo == null) {
            return;
        }
        try {
            svc.notifyPdnState(pdnInfo);
        } catch (RemoteException e) {
            Log.w(TAG, "notifyPdnState failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }

    public void setConfigInt(int slotId, int item, int value) {
        IM86Ims svc = getService();
        if (svc == null) {
            return;
        }
        try {
            svc.setConfigInt(slotId, item, value);
        } catch (RemoteException e) {
            Log.w(TAG, "setConfigInt failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }

    public void setConfigString(int slotId, int item, String value) {
        IM86Ims svc = getService();
        if (svc == null) {
            return;
        }
        try {
            svc.setConfigString(slotId, item, value != null ? value : "");
        } catch (RemoteException e) {
            Log.w(TAG, "setConfigString failed: " + e.getMessage());
            handleDisconnectForBinder(svc.asBinder());
        }
    }
}
