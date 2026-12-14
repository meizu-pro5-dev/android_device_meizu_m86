/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.meizu.m86.ims;

import vendor.meizu.m86.ims.IM86ImsCallback;
import vendor.meizu.m86.ims.ImsCallInfo;
import vendor.meizu.m86.ims.ImsPdnInfo;
import vendor.meizu.m86.ims.ImsRegistrationInfo;

/**
 * Vendor extension AIDL HAL hosted by android.hardware.radio-service.m86 for
 * Shannon 333 CP-native VoLTE / IMS control and indication bridging.
 */
@VintfStability
interface IM86Ims {
    void registerCallback(in IM86ImsCallback callback);
    void unregisterCallback(in IM86ImsCallback callback);

    void setImsEnabled(int slotId, boolean enabled);
    void setFeatureCapabilities(int slotId, int capabilityMask);
    ImsRegistrationInfo getRegistrationInfo(int slotId);

    /** Initiates an MO VoLTE call; returns >= 0 callId/token or negative errno on failure. */
    int dial(int slotId, in String number, int clir, int callType, boolean isEmergency);
    int answer(int slotId, int callId, int callType);
    int hangup(int slotId, int callId, int reason);
    int reject(int slotId, int callId, int reason);
    int hold(int slotId, int callId);
    int resume(int slotId, int callId);
    int sendDtmf(int slotId, int callId, in String digit);
    int startDtmf(int slotId, int callId, in String digit);
    int stopDtmf(int slotId, int callId);
    int setMute(int slotId, boolean muted);
    ImsCallInfo[] getCurrentCalls(int slotId);

    int sendSms(int slotId, int token, int messageRef, in String smscPdu, in byte[] pdu,
            boolean isRetry);
    void acknowledgeSms(int slotId, int token, int messageRef, int result);

    void notifyPdnState(in ImsPdnInfo pdnInfo);
    void setConfigInt(int slotId, int item, int value);
    void setConfigString(int slotId, int item, in String value);
}
