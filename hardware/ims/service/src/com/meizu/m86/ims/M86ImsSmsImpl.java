/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.telephony.SmsManager;
import android.telephony.SmsMessage;
import android.telephony.ims.stub.ImsSmsImplBase;
import android.util.Log;

import java.util.concurrent.Executor;

/**
 * Per-slot SMS-over-IMS implementation bridging Android ImsSmsDispatcher to IM86Ims HAL.
 * Falls back cleanly to CS/LTE NAS SMS (SEND_STATUS_ERROR_FALLBACK) if IMS SMS is unavailable.
 */
public final class M86ImsSmsImpl extends ImsSmsImplBase {
    private static final String TAG = "M86ImsSmsImpl";

    private final int mSlotId;
    private final M86ImsHalClient mHalClient;

    public M86ImsSmsImpl(int slotId, M86ImsHalClient halClient, Executor executor) {
        super(executor);
        mSlotId = slotId;
        mHalClient = halClient;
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
        int rc = mHalClient.sendSms(mSlotId, token, messageRef, smsc != null ? smsc : "", pdu,
                isRetry);
        if (rc < 0) {
            Log.w(TAG, "slot" + (mSlotId + 1) + ": HAL sendSms failed (rc=" + rc
                    + "), falling back to CS SMS");
            onSendSmsResultError(token, messageRef, SEND_STATUS_ERROR_FALLBACK,
                    SmsManager.RESULT_ERROR_GENERIC_FAILURE, RESULT_NO_NETWORK_ERROR);
        }
    }

    @Override
    public void acknowledgeSms(int token, int messageRef, int result) {
        mHalClient.acknowledgeSms(mSlotId, token, messageRef, result);
    }

    @Override
    public void acknowledgeSmsReport(int token, int messageRef, int result) {
        mHalClient.acknowledgeSms(mSlotId, token, messageRef, result);
    }

    public void handleSendSmsResult(int token, int messageRef, int status, int reason,
            int networkErrorCode) {
        if (status == SEND_STATUS_OK) {
            onSendSmsResultSuccess(token, messageRef);
        } else {
            onSendSmsResultError(token, messageRef, status, reason, networkErrorCode);
        }
    }

    public void handleIncomingSms(int token, String format, byte[] pdu) {
        if (pdu == null || pdu.length == 0) {
            return;
        }
        String fmt = (format != null && !format.isEmpty()) ? format : SmsMessage.FORMAT_3GPP;
        onSmsReceived(token, fmt, pdu);
    }
}
