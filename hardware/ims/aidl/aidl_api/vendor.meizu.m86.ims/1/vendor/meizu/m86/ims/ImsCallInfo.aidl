/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */
///////////////////////////////////////////////////////////////////////////////
// THIS FILE IS IMMUTABLE. DO NOT EDIT IN ANY CASE.                          //
///////////////////////////////////////////////////////////////////////////////

// This file is a snapshot of an AIDL file. Do not edit it manually. There are
// two cases:
// 1). this is a frozen version file - do not edit this in any case.
// 2). this is a 'current' file. If you make a backwards compatible change to
//     the interface (from the latest frozen version), the build system will
//     prompt you to update this file with `m <name>-update-api`.
//
// You must not make a backward incompatible change to any AIDL file built
// with the aidl_interface module type with versions property set. The module
// type is used to build AIDL files in a way that they can be used across
// independently updatable components of the system. If a device is shipped
// with such a backward incompatible change, it has a high risk of breaking
// later when a module using the interface is updated, e.g., Mainline modules.

package vendor.meizu.m86.ims;
@VintfStability
parcelable ImsCallInfo {
  int callId;
  int slotId;
  int state = STATE_IDLE /* 0 */;
  boolean isIncoming;
  boolean isMultiparty;
  boolean isEmergency;
  boolean isEarlyMedia;
  String number = "";
  String name = "";
  int numberPresentation = PRESENTATION_ALLOWED /* 1 */;
  int callType = CALL_TYPE_VOICE /* 2 */;
  int audioQuality = AUDIO_QUALITY_AMR_WB /* 2 */;
  int disconnectCause;
  int sipCode;
  String disconnectMessage = "";
  const int STATE_IDLE = 0;
  const int STATE_DIALING = 1;
  const int STATE_ALERTING = 2;
  const int STATE_INCOMING = 3;
  const int STATE_WAITING = 4;
  const int STATE_ACTIVE = 5;
  const int STATE_HOLDING = 6;
  const int STATE_DISCONNECTING = 7;
  const int STATE_TERMINATED = 8;
  const int CALL_TYPE_VOICE = 2;
  const int CALL_TYPE_VT = 4;
  const int AUDIO_QUALITY_NONE = 0;
  const int AUDIO_QUALITY_AMR = 1;
  const int AUDIO_QUALITY_AMR_WB = 2;
  const int AUDIO_QUALITY_EVS_NB = 17;
  const int AUDIO_QUALITY_EVS_WB = 18;
  const int PRESENTATION_ALLOWED = 1;
  const int PRESENTATION_RESTRICTED = 2;
  const int PRESENTATION_UNKNOWN = 3;
  const int PRESENTATION_PAYPHONE = 4;
}
