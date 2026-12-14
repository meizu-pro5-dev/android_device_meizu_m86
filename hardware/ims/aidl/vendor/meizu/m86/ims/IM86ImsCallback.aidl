/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.meizu.m86.ims;

import vendor.meizu.m86.ims.ImsCallInfo;
import vendor.meizu.m86.ims.ImsRegistrationInfo;

/**
 * Asynchronous unsolicited callback from android.hardware.radio-service.m86 to M86ImsService.
 * All methods are oneway so the vendor radio HAL never blocks on framework binder threads.
 */
@VintfStability
oneway interface IM86ImsCallback {
    void onRegistrationChanged(in ImsRegistrationInfo info);
    void onCapabilitiesChanged(int slotId, int capabilityMask);
    void onCallsChanged(int slotId, in ImsCallInfo[] calls);
    void onRingbackTone(int slotId, boolean playTone);
    void onSrvccStateChanged(int slotId, int srvccState);
    void onAudioCodecChanged(int slotId, int audioQuality);
    void onSmsSendResult(int slotId, int token, int messageRef, int status, int reason,
            int networkErrorCode);
    void onSmsReceived(int slotId, int token, in String format, in byte[] pdu);
}
