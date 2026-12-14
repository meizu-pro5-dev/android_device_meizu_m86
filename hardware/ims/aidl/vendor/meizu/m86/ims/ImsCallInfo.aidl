/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.meizu.m86.ims;

/**
 * State snapshot of a single IMS (VoLTE) call leg reported by Shannon 333 CP.
 */
@VintfStability
parcelable ImsCallInfo {
    /** Normalized IMS call state constants. */
    const int STATE_IDLE = 0;
    const int STATE_DIALING = 1;
    const int STATE_ALERTING = 2;
    const int STATE_INCOMING = 3;
    const int STATE_WAITING = 4;
    const int STATE_ACTIVE = 5;
    const int STATE_HOLDING = 6;
    const int STATE_DISCONNECTING = 7;
    const int STATE_TERMINATED = 8;

    /** Call type constants matching ImsCallProfile.CALL_TYPE_*. */
    const int CALL_TYPE_VOICE = 2;
    const int CALL_TYPE_VT = 4;

    /** Audio quality constants matching ImsStreamMediaProfile.AUDIO_QUALITY_*. */
    const int AUDIO_QUALITY_NONE = 0;
    const int AUDIO_QUALITY_AMR = 1;
    const int AUDIO_QUALITY_AMR_WB = 2;
    const int AUDIO_QUALITY_EVS_NB = 17;
    const int AUDIO_QUALITY_EVS_WB = 18;

    /** Number presentation constants matching ImsCallProfile.PRESENTATION_*. */
    const int PRESENTATION_ALLOWED = 1;
    const int PRESENTATION_RESTRICTED = 2;
    const int PRESENTATION_UNKNOWN = 3;
    const int PRESENTATION_PAYPHONE = 4;

    int callId;
    int slotId;
    int state = STATE_IDLE;
    boolean isIncoming;
    boolean isMultiparty;
    boolean isEmergency;
    boolean isEarlyMedia;
    String number = "";
    String name = "";
    int numberPresentation = PRESENTATION_ALLOWED;
    int callType = CALL_TYPE_VOICE;
    int audioQuality = AUDIO_QUALITY_AMR_WB;
    int disconnectCause;
    int sipCode;
    String disconnectMessage = "";
}
