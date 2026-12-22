/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.telephony.SmsManager;
import android.telephony.SmsMessage;
import android.telephony.ims.stub.ImsSmsImplBase;
import android.util.Log;

import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.Executor;

/**
 * Per-slot SMS-over-IMS implementation bridging Android ImsSmsDispatcher to IM86Ims HAL.
 * Falls back cleanly to CS/LTE NAS SMS (SEND_STATUS_ERROR_FALLBACK) if IMS SMS is unavailable.
 */
public final class M86ImsSmsImpl extends ImsSmsImplBase {
    private static final String TAG = "M86ImsSmsImpl";

    public static final String FORMAT_3GPP_STATUS_REPORT = "3gpp-status-report";

    private final int mSlotId;
    private final M86ImsHalClient mHalClient;
    private final Executor mWorkerExecutor;
    private final Object mLock = new Object();
    private final Map<Integer, Integer> mPendingSms = new HashMap<>();

    public M86ImsSmsImpl(int slotId, M86ImsHalClient halClient, Executor inboundExecutor,
            Executor workerExecutor) {
        super(inboundExecutor);
        mSlotId = slotId;
        mHalClient = halClient;
        mWorkerExecutor = workerExecutor;
    }

    @Override
    public String getSmsFormat() {
        return SmsMessage.FORMAT_3GPP;
    }

    @Override
    public void onReady() {
        Log.i(TAG, "slot" + (mSlotId + 1) + ": ImsSmsImpl ready");
    }

    @Override
    public void sendSms(int token, int messageRef, String format, String smsc, boolean isRetry,
            byte[] pdu) {
        if (!SmsMessage.FORMAT_3GPP.equals(format) || pdu == null || pdu.length == 0) {
            onSendSmsResultError(token, messageRef, SEND_STATUS_ERROR_FALLBACK,
                    SmsManager.RESULT_ERROR_GENERIC_FAILURE, RESULT_NO_NETWORK_ERROR);
            return;
        }
        synchronized (mLock) {
            mPendingSms.put(token, messageRef);
        }
        mWorkerExecutor.execute(() -> {
            int rc = mHalClient.sendSms(mSlotId, token, messageRef, smsc != null ? smsc : "", pdu,
                    isRetry);
            if (rc < 0) {
                boolean removed;
                synchronized (mLock) {
                    removed = (mPendingSms.remove(token) != null);
                }
                if (removed) {
                    Log.w(TAG, "slot" + (mSlotId + 1) + ": HAL sendSms failed (rc=" + rc
                            + "), falling back to CS SMS");
                    onSendSmsResultError(token, messageRef, SEND_STATUS_ERROR_FALLBACK,
                            SmsManager.RESULT_ERROR_GENERIC_FAILURE, RESULT_NO_NETWORK_ERROR);
                }
            }
        });
    }

    @Override
    public void acknowledgeSms(int token, int messageRef, int result) {
        mWorkerExecutor.execute(
                () -> mHalClient.acknowledgeSms(mSlotId, token, messageRef, result));
    }

    @Override
    public void acknowledgeSmsReport(int token, int messageRef, int result) {
        mWorkerExecutor.execute(
                () -> mHalClient.acknowledgeSms(mSlotId, token, messageRef, result));
    }

    public void handleSendSmsResult(int token, int messageRef, int status, int reason,
            int networkErrorCode) {
        synchronized (mLock) {
            if (mPendingSms.remove(token) == null) {
                Log.w(TAG, "slot" + (mSlotId + 1) + ": ignoring duplicate/unknown SMS result token="
                        + token);
                return;
            }
        }
        if (status == SEND_STATUS_OK) {
            onSendSmsResultSuccess(token, messageRef);
        } else {
            onSendSmsResultError(token, messageRef, status, reason, networkErrorCode);
        }
    }

    public void failAllPendingSms() {
        Map<Integer, Integer> snapshot;
        synchronized (mLock) {
            if (mPendingSms.isEmpty()) {
                return;
            }
            snapshot = new HashMap<>(mPendingSms);
            mPendingSms.clear();
        }
        Log.w(TAG, "slot" + (mSlotId + 1) + ": failing " + snapshot.size()
                + " pending IMS SMS");
        for (Map.Entry<Integer, Integer> entry : snapshot.entrySet()) {
            onSendSmsResultError(entry.getKey(), entry.getValue(), SEND_STATUS_ERROR_FALLBACK,
                    SmsManager.RESULT_ERROR_GENERIC_FAILURE, RESULT_NO_NETWORK_ERROR);
        }
    }

    public void handleIncomingSms(int token, String format, byte[] pdu) {
        if (pdu == null || pdu.length == 0) {
            return;
        }
        if (FORMAT_3GPP_STATUS_REPORT.equals(format)) {
            onSmsStatusReportReceived(token, SmsMessage.FORMAT_3GPP, pdu);
            return;
        }
        String fmt = (format != null && !format.isEmpty()) ? format : SmsMessage.FORMAT_3GPP;
        onSmsReceived(token, fmt, pdu);
    }
}
