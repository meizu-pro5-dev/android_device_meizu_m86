/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

package vendor.meizu.m86.ims;

/**
 * Snapshot of IMS registration state and active MMTEL capabilities for one SIM slot.
 */
@VintfStability
parcelable ImsRegistrationInfo {
    /** Registration state constants. */
    const int REG_STATE_DEREGISTERED = 0;
    const int REG_STATE_REGISTERING = 1;
    const int REG_STATE_REGISTERED = 2;

    /** Radio technology constants matching ImsRegistrationImplBase.REGISTRATION_TECH_*. */
    const int REG_TECH_NONE = -1;
    const int REG_TECH_LTE = 0;
    const int REG_TECH_IWLAN = 1;

    /** MMTEL capability bitmask flags. */
    const int CAP_VOICE = 1;
    const int CAP_VIDEO = 2;
    const int CAP_UT = 4;
    const int CAP_SMS = 8;

    int slotId;
    int regState = REG_STATE_DEREGISTERED;
    int registrationTech = REG_TECH_NONE;
    int capabilityMask;
    int errorCode;
    int sipCode;
    String errorMessage = "";
    String[] associatedUris;
}
