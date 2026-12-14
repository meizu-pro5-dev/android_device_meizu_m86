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
interface IM86Ims {
  void registerCallback(in vendor.meizu.m86.ims.IM86ImsCallback callback);
  void unregisterCallback(in vendor.meizu.m86.ims.IM86ImsCallback callback);
  void setImsEnabled(int slotId, boolean enabled);
  void setFeatureCapabilities(int slotId, int capabilityMask);
  vendor.meizu.m86.ims.ImsRegistrationInfo getRegistrationInfo(int slotId);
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
  vendor.meizu.m86.ims.ImsCallInfo[] getCurrentCalls(int slotId);
  int sendSms(int slotId, int token, int messageRef, in String smscPdu, in byte[] pdu, boolean isRetry);
  void acknowledgeSms(int slotId, int token, int messageRef, int result);
  void notifyPdnState(in vendor.meizu.m86.ims.ImsPdnInfo pdnInfo);
  void setConfigInt(int slotId, int item, int value);
  void setConfigString(int slotId, int item, in String value);
}
