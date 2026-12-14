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
parcelable ImsRegistrationInfo {
  int slotId;
  int regState = REG_STATE_DEREGISTERED /* 0 */;
  int registrationTech = REG_TECH_NONE /* -1 */;
  int capabilityMask;
  int errorCode;
  int sipCode;
  String errorMessage = "";
  String[] associatedUris;
  const int REG_STATE_DEREGISTERED = 0;
  const int REG_STATE_REGISTERING = 1;
  const int REG_STATE_REGISTERED = 2;
  const int REG_TECH_NONE = (-1) /* -1 */;
  const int REG_TECH_LTE = 0;
  const int REG_TECH_IWLAN = 1;
  const int CAP_VOICE = 1;
  const int CAP_VIDEO = 2;
  const int CAP_UT = 4;
  const int CAP_SMS = 8;
}
