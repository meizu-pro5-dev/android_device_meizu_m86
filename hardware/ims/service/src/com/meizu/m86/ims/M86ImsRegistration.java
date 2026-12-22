/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package com.meizu.m86.ims;

import android.net.Uri;
import android.telephony.ims.ImsReasonInfo;
import android.telephony.ims.ImsRegistrationAttributes;
import android.telephony.ims.stub.ImsRegistrationImplBase;
import android.util.Log;

import vendor.meizu.m86.ims.ImsRegistrationInfo;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.Executor;

/**
 * Per-slot IMS registration state bridge between vendor IM86Ims HAL and Android 17 Telephony.
 */
public final class M86ImsRegistration extends ImsRegistrationImplBase {
    private static final String TAG = "M86ImsRegistration";

    private final int mSlotId;
    private final Object mLock = new Object();
    private int mRegState = ImsRegistrationInfo.REG_STATE_DEREGISTERED;
    private int mRegTech = REGISTRATION_TECH_NONE;

    public M86ImsRegistration(int slotId, Executor executor) {
        super(executor);
        mSlotId = slotId;
    }

    public boolean isRegistered() {
        synchronized (mLock) {
            return mRegState == ImsRegistrationInfo.REG_STATE_REGISTERED;
        }
    }

    public int getRegistrationTech() {
        synchronized (mLock) {
            return mRegTech;
        }
    }

    public void updateRegistration(ImsRegistrationInfo info) {
        if (info == null) {
            return;
        }
        final int newState = info.regState;
        final int newTech = mapTech(info.registrationTech);
        final int prevState;

        synchronized (mLock) {
            prevState = mRegState;
            mRegState = newState;
            mRegTech = (newState == ImsRegistrationInfo.REG_STATE_DEREGISTERED)
                    ? REGISTRATION_TECH_NONE
                    : newTech;
        }

        if (newState == ImsRegistrationInfo.REG_STATE_REGISTERED) {
            final int attrTech = (newTech != REGISTRATION_TECH_NONE)
                    ? newTech
                    : REGISTRATION_TECH_LTE;
            ImsRegistrationAttributes attrs = new ImsRegistrationAttributes.Builder(attrTech)
                    .build();
            Log.i(TAG, "slot" + (mSlotId + 1) + ": IMS REGISTERED (tech=" + attrTech
                    + ", caps=0x" + Integer.toHexString(info.capabilityMask) + ")");
            onRegistered(attrs);
            if (info.associatedUris != null && info.associatedUris.length > 0) {
                List<Uri> uris = new ArrayList<>(info.associatedUris.length);
                for (String raw : info.associatedUris) {
                    if (raw != null && !raw.isEmpty()) {
                        uris.add(Uri.parse(raw));
                    }
                }
                if (!uris.isEmpty()) {
                    onSubscriberAssociatedUriChanged(uris.toArray(new Uri[0]));
                }
            }
        } else if (newState == ImsRegistrationInfo.REG_STATE_REGISTERING) {
            final int attrTech = (newTech != REGISTRATION_TECH_NONE)
                    ? newTech
                    : REGISTRATION_TECH_LTE;
            ImsRegistrationAttributes attrs = new ImsRegistrationAttributes.Builder(attrTech)
                    .build();
            Log.i(TAG, "slot" + (mSlotId + 1) + ": IMS REGISTERING (tech=" + attrTech + ")");
            onRegistering(attrs);
        } else {
            if (prevState == ImsRegistrationInfo.REG_STATE_DEREGISTERED && info.sipCode == 0) {
                return;
            }
            int code = info.errorCode != 0
                    ? info.errorCode
                    : (info.sipCode > 0
                            ? ImsReasonInfo.CODE_UNSPECIFIED
                            : ImsReasonInfo.CODE_LOCAL_NETWORK_NO_LTE_COVERAGE);
            ImsReasonInfo reason = new ImsReasonInfo(code, info.sipCode,
                    info.errorMessage != null ? info.errorMessage : "");
            Log.i(TAG, "slot" + (mSlotId + 1) + ": IMS DEREGISTERED (code=" + code
                    + ", sip=" + info.sipCode + ")");
            onDeregistered(reason);
        }
    }

    public void notifyDeregisteredLocal(int reasonCode, String message) {
        synchronized (mLock) {
            if (mRegState == ImsRegistrationInfo.REG_STATE_DEREGISTERED) {
                return;
            }
            mRegState = ImsRegistrationInfo.REG_STATE_DEREGISTERED;
            mRegTech = REGISTRATION_TECH_NONE;
        }
        Log.i(TAG, "slot" + (mSlotId + 1) + ": local IMS deregistration (code=" + reasonCode + ")");
        onDeregistered(new ImsReasonInfo(reasonCode, 0, message != null ? message : ""));
    }

    private static int mapTech(int halTech) {
        switch (halTech) {
            case ImsRegistrationInfo.REG_TECH_LTE:
                return REGISTRATION_TECH_LTE;
            case ImsRegistrationInfo.REG_TECH_IWLAN:
                return REGISTRATION_TECH_IWLAN;
            case ImsRegistrationInfo.REG_TECH_NONE:
                return REGISTRATION_TECH_NONE;
            default:
                return REGISTRATION_TECH_LTE;
        }
    }
}
