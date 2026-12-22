/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Disassembly-verified RIL_VERSION 12 + Samsung System LSI (SIT) multi-SIM
 * C ABI contract for Flyme 8.0.5.0A libsitril.so (AArch64).
 *
 * Every non-standard extension below was verified directly against
 * libsitril.so and libril_sitril.so disassembly:
 *   1. Multi-SIM RIL_RadioFunctions (at 0xf9fd0):
 *        - onRequest takes 5 args (..., RIL_SOCKET_ID socket_id)
 *        - onStateRequest takes 1 arg (RIL_SOCKET_ID socket_id)
 *   2. Multi-SIM RIL_Env (verified via RilResponseListener 0xc2b08..0xc2c54):
 *        - +0x00 OnRequestComplete(t, e, response, responselen)
 *        - +0x08 OnUnsolicitedResponse(unsolResponse, data, datalen, socket_id)
 *        - +0x10 RequestTimedCallback(callback, param, relativeTime)
 *        - +0x18 OnRequestAck(t)
 *   3. SitRilDial (sizeof == 32 on AArch64, verified in CCallDialReqData::encode
 *      0xa297c & libril_sitril.so dispatchDial 0xb16c):
 *        - Extra int32_t callType at +0x18 (0=gsm voice, 1=gsm video, 2=gsm emergency)
 *   4. SitRilSignalStrength (sizeof == 60 on AArch64, verified in
 *      ProtocolMiscSigStrengthAdapter::GetSignalStrength 0xb0ba4 &
 *      libril_sitril.so responseSignalStrength 0xb378/0xed30):
 *        - Extra reserved int32_t at +0x10; EVDO at +0x14..+0x1c;
 *          LTE starts at +0x20 (+0x24 rsrp may be negative and must be negated
 *          when < -1); TD-SCDMA rscp at +0x38.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/time.h>

extern "C" {

typedef void* RIL_Token;
typedef void (*RIL_TimedCallback)(void* param);

typedef enum {
    RIL_SOCKET_1 = 0,
    RIL_SOCKET_2 = 1,
    RIL_SOCKET_NUM = 2,
} RIL_SOCKET_ID;

typedef enum {
    SIT_RADIO_STATE_OFF = 0,
    SIT_RADIO_STATE_UNAVAILABLE = 1,
    SIT_RADIO_STATE_ON = 10,
} SitRilRadioState;

typedef enum {
    SIT_RIL_E_SUCCESS = 0,
    SIT_RIL_E_RADIO_NOT_AVAILABLE = 1,
    SIT_RIL_E_GENERIC_FAILURE = 2,
    SIT_RIL_E_PASSWORD_INCORRECT = 3,
    SIT_RIL_E_SIM_PIN2 = 4,
    SIT_RIL_E_SIM_PUK2 = 5,
    SIT_RIL_E_REQUEST_NOT_SUPPORTED = 6,
    SIT_RIL_E_CANCELLED = 7,
    SIT_RIL_E_OP_NOT_ALLOWED_DURING_VOICE_CALL = 8,
    SIT_RIL_E_OP_NOT_ALLOWED_BEFORE_REG_TO_NW = 9,
    SIT_RIL_E_SMS_SEND_FAIL_RETRY = 10,
    SIT_RIL_E_SIM_ABSENT = 11,
    SIT_RIL_E_SUBSCRIPTION_NOT_AVAILABLE = 12,
    SIT_RIL_E_MODE_NOT_SUPPORTED = 13,
    SIT_RIL_E_FDN_CHECK_FAILURE = 14,
    SIT_RIL_E_ILLEGAL_SIM_OR_ME = 15,
    SIT_RIL_E_MISSING_RESOURCE = 16,
    SIT_RIL_E_NO_SUCH_ELEMENT = 17,
    SIT_RIL_E_DIAL_MODIFIED_TO_USSD = 18,
    SIT_RIL_E_DIAL_MODIFIED_TO_SS = 19,
    SIT_RIL_E_DIAL_MODIFIED_TO_DIAL = 20,
    SIT_RIL_E_USSD_MODIFIED_TO_DIAL = 21,
    SIT_RIL_E_USSD_MODIFIED_TO_SS = 22,
    SIT_RIL_E_USSD_MODIFIED_TO_USSD = 23,
    SIT_RIL_E_SS_MODIFIED_TO_DIAL = 24,
    SIT_RIL_E_SS_MODIFIED_TO_USSD = 25,
    SIT_RIL_E_SUBSCRIPTION_NOT_SUPPORTED = 26,
    SIT_RIL_E_SS_MODIFIED_TO_SS = 27,
    SIT_RIL_E_LCE_NOT_SUPPORTED = 36,
    SIT_RIL_E_NO_MEMORY = 37,
    SIT_RIL_E_INTERNAL_ERR = 38,
    SIT_RIL_E_SYSTEM_ERR = 39,
    SIT_RIL_E_MODEM_ERR = 40,
    SIT_RIL_E_INVALID_STATE = 41,
    SIT_RIL_E_NO_RESOURCES = 42,
    SIT_RIL_E_SIM_ERR = 43,
    SIT_RIL_E_INVALID_ARGUMENTS = 44,
    SIT_RIL_E_INVALID_SIM_STATE = 45,
    SIT_RIL_E_INVALID_MODEM_STATE = 46,
    SIT_RIL_E_INVALID_CALL_ID = 47,
    SIT_RIL_E_NO_SMS_TO_ACK = 48,
    SIT_RIL_E_NETWORK_ERR = 49,
    SIT_RIL_E_REQUEST_RATE_LIMITED = 50,
    SIT_RIL_E_SIM_BUSY = 51,
    SIT_RIL_E_SIM_FULL = 52,
    SIT_RIL_E_NETWORK_REJECT = 53,
    SIT_RIL_E_OPERATION_NOT_ALLOWED = 54,
    SIT_RIL_E_EMPTY_RECORD = 55,
    SIT_RIL_E_INVALID_SMS_FORMAT = 56,
    SIT_RIL_E_ENCODING_ERR = 57,
    SIT_RIL_E_INVALID_SMSC_ADDRESS = 58,
    SIT_RIL_E_NO_SUCH_ENTRY = 59,
    SIT_RIL_E_NETWORK_NOT_READY = 60,
    SIT_RIL_E_NOT_PROVISIONED = 61,
    SIT_RIL_E_NO_SUBSCRIPTION = 62,
    SIT_RIL_E_NO_NETWORK_FOUND = 63,
    SIT_RIL_E_DEVICE_IN_USE = 64,
    SIT_RIL_E_ABORTED = 65,
} SitRilErrno;

// Verified RIL_Env layout (RilResponseListener 0xc2b08..0xc2c54)
struct SitRilEnv {
    void (*OnRequestComplete)(RIL_Token t, SitRilErrno e, void* response, size_t responselen);
    void (*OnUnsolicitedResponse)(int unsolResponse, const void* data, size_t datalen,
                                  RIL_SOCKET_ID socket_id);
    void (*RequestTimedCallback)(RIL_TimedCallback callback, void* param,
                                 const struct timeval* relativeTime);
    void (*OnRequestAck)(RIL_Token t);
};
static_assert(sizeof(SitRilEnv) == 32, "SitRilEnv must be 32 bytes on AArch64");

// Verified RIL_RadioFunctions layout at 0xf9fd0 in libsitril.so
struct SitRilRadioFunctions {
    int version;  // == 12
    void (*onRequest)(int request, void* data, size_t datalen, RIL_Token t,
                      RIL_SOCKET_ID socket_id);
    SitRilRadioState (*onStateRequest)(RIL_SOCKET_ID socket_id);
    int (*supports)(int requestCode);
    void (*onCancel)(RIL_Token t);
    const char* (*getVersion)(void);
};
static_assert(sizeof(SitRilRadioFunctions) == 48, "SitRilRadioFunctions must be 48 bytes");

typedef const SitRilRadioFunctions* (*SitRilInitFn)(const SitRilEnv* env, int argc, char** argv);

// ---- Standard AOSP RIL_VERSION 12 Request IDs (verified in libril_sitril.so 1..135) ----
enum SitRilRequest : int {
    SIT_REQ_GET_SIM_STATUS = 1,
    SIT_REQ_ENTER_SIM_PIN = 2,
    SIT_REQ_ENTER_SIM_PUK = 3,
    SIT_REQ_ENTER_SIM_PIN2 = 4,
    SIT_REQ_ENTER_SIM_PUK2 = 5,
    SIT_REQ_CHANGE_SIM_PIN = 6,
    SIT_REQ_CHANGE_SIM_PIN2 = 7,
    SIT_REQ_ENTER_NETWORK_DEPERSONALIZATION = 8,
    SIT_REQ_GET_CURRENT_CALLS = 9,
    SIT_REQ_DIAL = 10,
    SIT_REQ_GET_IMSI = 11,
    SIT_REQ_HANGUP = 12,
    SIT_REQ_HANGUP_WAITING_OR_BACKGROUND = 13,
    SIT_REQ_HANGUP_FOREGROUND_RESUME_BACKGROUND = 14,
    SIT_REQ_SWITCH_WAITING_OR_HOLDING_AND_ACTIVE = 15,
    SIT_REQ_CONFERENCE = 16,
    SIT_REQ_UDUB = 17,
    SIT_REQ_LAST_CALL_FAIL_CAUSE = 18,
    SIT_REQ_SIGNAL_STRENGTH = 19,
    SIT_REQ_VOICE_REGISTRATION_STATE = 20,
    SIT_REQ_DATA_REGISTRATION_STATE = 21,
    SIT_REQ_OPERATOR = 22,
    SIT_REQ_RADIO_POWER = 23,
    SIT_REQ_DTMF = 24,
    SIT_REQ_SEND_SMS = 25,
    SIT_REQ_SEND_SMS_EXPECT_MORE = 26,
    SIT_REQ_SETUP_DATA_CALL = 27,
    SIT_REQ_SIM_IO = 28,
    SIT_REQ_SEND_USSD = 29,
    SIT_REQ_CANCEL_USSD = 30,
    SIT_REQ_GET_CLIR = 31,
    SIT_REQ_SET_CLIR = 32,
    SIT_REQ_QUERY_CALL_FORWARD_STATUS = 33,
    SIT_REQ_SET_CALL_FORWARD = 34,
    SIT_REQ_QUERY_CALL_WAITING = 35,
    SIT_REQ_SET_CALL_WAITING = 36,
    SIT_REQ_SMS_ACKNOWLEDGE = 37,
    SIT_REQ_GET_IMEI = 38,
    SIT_REQ_GET_IMEISV = 39,
    SIT_REQ_ANSWER = 40,
    SIT_REQ_DEACTIVATE_DATA_CALL = 41,
    SIT_REQ_QUERY_FACILITY_LOCK = 42,
    SIT_REQ_SET_FACILITY_LOCK = 43,
    SIT_REQ_CHANGE_BARRING_PASSWORD = 44,
    SIT_REQ_QUERY_NETWORK_SELECTION_MODE = 45,
    SIT_REQ_SET_NETWORK_SELECTION_AUTOMATIC = 46,
    SIT_REQ_SET_NETWORK_SELECTION_MANUAL = 47,
    SIT_REQ_QUERY_AVAILABLE_NETWORKS = 48,
    SIT_REQ_DTMF_START = 49,
    SIT_REQ_DTMF_STOP = 50,
    SIT_REQ_BASEBAND_VERSION = 51,
    SIT_REQ_SEPARATE_CONNECTION = 52,
    SIT_REQ_SET_MUTE = 53,
    SIT_REQ_GET_MUTE = 54,
    SIT_REQ_QUERY_CLIP = 55,
    SIT_REQ_LAST_DATA_CALL_FAIL_CAUSE = 56,
    SIT_REQ_DATA_CALL_LIST = 57,
    SIT_REQ_RESET_RADIO = 58,
    SIT_REQ_OEM_HOOK_RAW = 59,
    SIT_REQ_OEM_HOOK_STRINGS = 60,
    SIT_REQ_SCREEN_STATE = 61,
    SIT_REQ_SET_SUPP_SVC_NOTIFICATION = 62,
    SIT_REQ_WRITE_SMS_TO_SIM = 63,
    SIT_REQ_DELETE_SMS_ON_SIM = 64,
    SIT_REQ_SET_BAND_MODE = 65,
    SIT_REQ_QUERY_AVAILABLE_BAND_MODE = 66,
    SIT_REQ_STK_GET_PROFILE = 67,
    SIT_REQ_STK_SET_PROFILE = 68,
    SIT_REQ_STK_SEND_ENVELOPE_COMMAND = 69,
    SIT_REQ_STK_SEND_TERMINAL_RESPONSE = 70,
    SIT_REQ_STK_HANDLE_CALL_SETUP_REQUESTED_FROM_SIM = 71,
    SIT_REQ_EXPLICIT_CALL_TRANSFER = 72,
    SIT_REQ_SET_PREFERRED_NETWORK_TYPE = 73,
    SIT_REQ_GET_PREFERRED_NETWORK_TYPE = 74,
    SIT_REQ_GET_NEIGHBORING_CELL_IDS = 75,
    SIT_REQ_SET_LOCATION_UPDATES = 76,
    SIT_REQ_SET_TTY_MODE = 80,
    SIT_REQ_QUERY_TTY_MODE = 81,
    SIT_REQ_GSM_GET_BROADCAST_SMS_CONFIG = 89,
    SIT_REQ_GSM_SET_BROADCAST_SMS_CONFIG = 90,
    SIT_REQ_GSM_SMS_BROADCAST_ACTIVATION = 91,
    SIT_REQ_DEVICE_IDENTITY = 98,
    SIT_REQ_EXIT_EMERGENCY_CALLBACK_MODE = 99,
    SIT_REQ_GET_SMSC_ADDRESS = 100,
    SIT_REQ_SET_SMSC_ADDRESS = 101,
    SIT_REQ_REPORT_SMS_MEMORY_STATUS = 102,
    SIT_REQ_REPORT_STK_SERVICE_IS_RUNNING = 103,
    SIT_REQ_ISIM_AUTHENTICATION = 105,
    SIT_REQ_ACKNOWLEDGE_INCOMING_GSM_SMS_WITH_PDU = 106,
    SIT_REQ_STK_SEND_ENVELOPE_WITH_STATUS = 107,
    SIT_REQ_VOICE_RADIO_TECH = 108,
    SIT_REQ_GET_CELL_INFO_LIST = 109,
    SIT_REQ_SET_UNSOL_CELL_INFO_LIST_RATE = 110,
    SIT_REQ_SET_INITIAL_ATTACH_APN = 111,
    SIT_REQ_IMS_REGISTRATION_STATE = 112,
    SIT_REQ_IMS_SEND_SMS = 113,
    SIT_REQ_SIM_TRANSMIT_APDU_BASIC = 114,
    SIT_REQ_SIM_OPEN_CHANNEL = 115,
    SIT_REQ_SIM_CLOSE_CHANNEL = 116,
    SIT_REQ_SIM_TRANSMIT_APDU_CHANNEL = 117,
    SIT_REQ_NV_READ_ITEM = 118,
    SIT_REQ_NV_WRITE_ITEM = 119,
    SIT_REQ_NV_RESET_CONFIG = 121,
    SIT_REQ_SET_UICC_SUBSCRIPTION = 122,
    SIT_REQ_ALLOW_DATA = 123,
    SIT_REQ_GET_HARDWARE_CONFIG = 124,
    SIT_REQ_SIM_AUTHENTICATION = 125,
    SIT_REQ_GET_DC_RT_INFO = 126,
    SIT_REQ_SET_DC_RT_INFO_RATE = 127,
    SIT_REQ_SET_DATA_PROFILE = 128,
    SIT_REQ_SHUTDOWN = 129,
    SIT_REQ_GET_RADIO_CAPABILITY = 130,
    SIT_REQ_SET_RADIO_CAPABILITY = 131,
    SIT_REQ_START_LCE = 132,
    SIT_REQ_STOP_LCE = 133,
    SIT_REQ_PULL_LCEDATA = 134,
    SIT_REQ_GET_ACTIVITY_INFO = 135,

    // Samsung SIT custom requests (verified in libril_sitril.so 5001..5028)
    SIT_REQ_SIM_GET_ATR = 5005,
    SIT_REQ_SET_DS_NETWORK_TYPE = 5017,
    SIT_REQ_SET_WBAMR_CAPABILITY = 5018,
    SIT_REQ_GET_WBAMR_CAPABILITY = 5019,
    SIT_REQ_SET_EMERGENCY_CALL_STATUS = 5025,
};

// ---- Standard RIL_VERSION 12 + SIT Unsolicited Response IDs ----
enum SitRilUnsol : int {
    SIT_UNSOL_RESPONSE_RADIO_STATE_CHANGED = 1000,
    SIT_UNSOL_RESPONSE_CALL_STATE_CHANGED = 1001,
    SIT_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED = 1002,
    SIT_UNSOL_RESPONSE_NEW_SMS = 1003,
    SIT_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT = 1004,
    SIT_UNSOL_RESPONSE_NEW_SMS_ON_SIM = 1005,
    SIT_UNSOL_ON_USSD = 1006,
    SIT_UNSOL_NITZ_TIME_RECEIVED = 1008,
    SIT_UNSOL_SIGNAL_STRENGTH = 1009,
    SIT_UNSOL_DATA_CALL_LIST_CHANGED = 1010,
    SIT_UNSOL_SUPP_SVC_NOTIFICATION = 1011,
    SIT_UNSOL_STK_SESSION_END = 1012,
    SIT_UNSOL_STK_PROACTIVE_COMMAND = 1013,
    SIT_UNSOL_STK_EVENT_NOTIFY = 1014,
    SIT_UNSOL_STK_CALL_SETUP = 1015,
    SIT_UNSOL_SIM_SMS_STORAGE_FULL = 1016,
    SIT_UNSOL_SIM_REFRESH = 1017,
    SIT_UNSOL_CALL_RING = 1018,
    SIT_UNSOL_RESPONSE_SIM_STATUS_CHANGED = 1019,
    SIT_UNSOL_NEW_BROADCAST_SMS = 1021,
    SIT_UNSOL_RESTRICTED_STATE_CHANGED = 1023,
    SIT_UNSOL_ENTER_EMERGENCY_CALLBACK_MODE = 1024,
    SIT_UNSOL_OEM_HOOK_RAW = 1028,
    SIT_UNSOL_RINGBACK_TONE = 1029,
    SIT_UNSOL_RESEND_INCALL_MUTE = 1030,
    SIT_UNSOL_EXIT_EMERGENCY_CALLBACK_MODE = 1033,
    SIT_UNSOL_RIL_CONNECTED = 1034,
    SIT_UNSOL_VOICE_RADIO_TECH_CHANGED = 1035,
    SIT_UNSOL_CELL_INFO_LIST = 1036,
    SIT_UNSOL_RESPONSE_IMS_NETWORK_STATE_CHANGED = 1037,
    SIT_UNSOL_UICC_SUBSCRIPTION_STATUS_CHANGED = 1038,
    SIT_UNSOL_SRVCC_STATE_NOTIFY = 1039,
    SIT_UNSOL_HARDWARE_CONFIG_CHANGED = 1040,
    SIT_UNSOL_DC_RT_INFO_CHANGED = 1041,
    SIT_UNSOL_RADIO_CAPABILITY = 1042,
    SIT_UNSOL_ON_SS = 1043,
    SIT_UNSOL_STK_CC_ALPHA_NOTIFY = 1044,
    SIT_UNSOL_LCEDATA_RECV = 1045,

    // Samsung SIT custom unsolicited responses (verified in libril_sitril.so 6001..6007)
    SIT_UNSOL_SUPP_SVC_RETURN_RESULT = 6001,
    SIT_UNSOL_PB_READY = 6002,
    SIT_UNSOL_CALL_PRESENT_IND = 6003,
    SIT_UNSOL_WB_AMR_REPORT_IND = 6004,
    SIT_UNSOL_VSIM_OPERATION_INDICATION = 6005,
    SIT_UNSOL_NAS_TIMER_STATUS_IND = 6006,
    SIT_UNSOL_EMERGENCY_ACT_INFO = 6007,
};

// ---- SIM Structs (verified 408 B in SimService::BuildSimStatus 0x84ba8) ----
constexpr int kSitRilCardMaxApps = 8;

struct SitRilAppStatus {
    int32_t app_type;
    int32_t app_state;
    int32_t perso_substate;
    char* aid_ptr;
    char* app_label_ptr;
    int32_t pin1_replaced;
    int32_t pin1;
    int32_t pin2;
};
static_assert(sizeof(SitRilAppStatus) == 48, "SitRilAppStatus must be 48 bytes");

struct SitRilCardStatusV6 {
    int32_t card_state;
    int32_t universal_pin_state;
    int32_t gsm_umts_subscription_app_index;
    int32_t cdma_subscription_app_index;
    int32_t ims_subscription_app_index;
    int32_t num_applications;
    SitRilAppStatus applications[kSitRilCardMaxApps];
};
static_assert(sizeof(SitRilCardStatusV6) == 408, "SitRilCardStatusV6 must be 408 bytes");

struct SitRilSimIoV6 {
    int32_t command;
    int32_t fileid;
    char* path;
    int32_t p1;
    int32_t p2;
    int32_t p3;
    char* data;
    char* pin2;
    char* aidPtr;
};
static_assert(sizeof(SitRilSimIoV6) == 56, "SitRilSimIoV6 must be 56 bytes");

struct SitRilSimIoResponse {
    int32_t sw1;
    int32_t sw2;
    char* simResponse;
};
static_assert(sizeof(SitRilSimIoResponse) == 16, "SitRilSimIoResponse must be 16 bytes");

struct SitRilSimApdu {
    int32_t sessionid;
    int32_t cla;
    int32_t instruction;
    int32_t p1;
    int32_t p2;
    int32_t p3;
    char* data;
};
static_assert(sizeof(SitRilSimApdu) == 32, "SitRilSimApdu must be 32 bytes");

struct SitRilSimRefreshResponseV7 {
    int32_t result;
    int32_t ef_id;
    char* aid;
};
static_assert(sizeof(SitRilSimRefreshResponseV7) == 16, "SitRilSimRefreshResponseV7 must be 16 bytes");

// ---- Voice Structs ----
struct SitRilUusInfo {
    int32_t uusType;
    int32_t uusDcs;
    int32_t uusLength;
    char* uusData;
};
static_assert(sizeof(SitRilUusInfo) == 24, "SitRilUusInfo must be 24 bytes");

// Samsung SIT extended RIL_Dial (verified 32 B in CCallDialReqData::encode 0xa297c)
enum SitDialCallType : int32_t {
    SIT_DIAL_CALL_TYPE_VOICE = 0,
    SIT_DIAL_CALL_TYPE_VIDEO = 1,
    SIT_DIAL_CALL_TYPE_EMERGENCY = 2,
};

struct SitRilDial {
    char* address;
    int32_t clir;
    SitRilUusInfo* uusInfo;
    int32_t callType;  // Samsung SIT extension at +0x18
};
static_assert(sizeof(SitRilDial) == 32, "SitRilDial must be 32 bytes");
static_assert(offsetof(SitRilDial, callType) == 0x18, "SitRilDial::callType must be at +0x18");

// Verified 64 B in CCscService::BuildCallListResponse (0x791ac..0x79260)
struct SitRilCall {
    int32_t state;
    int32_t index;
    int32_t toa;
    char isMpty;
    char isMT;
    char als;
    char isVoice;
    char isVoicePrivacy;
    char* number;
    int32_t numberPresentation;
    char* name;
    int32_t namePresentation;
    SitRilUusInfo* uusInfo;
};
static_assert(sizeof(SitRilCall) == 64, "SitRilCall must be 64 bytes");

struct SitRilCallForwardInfo {
    int32_t status;
    int32_t reason;
    int32_t serviceClass;
    int32_t toa;
    char* number;
    int32_t timeSeconds;
};
static_assert(sizeof(SitRilCallForwardInfo) == 32, "SitRilCallForwardInfo must be 32 bytes");

struct SitRilLastCallFailCauseInfo {
    int32_t cause_code;
    char* vendor_cause;
};
static_assert(sizeof(SitRilLastCallFailCauseInfo) == 16, "SitRilLastCallFailCauseInfo must be 16 bytes");

struct SitRilSuppSvcNotification {
    int32_t notificationType;
    int32_t code;
    int32_t index;
    int32_t type;
    char* number;
};
static_assert(sizeof(SitRilSuppSvcNotification) == 24, "SitRilSuppSvcNotification must be 24 bytes");

// ---- Data Structs (verified 72 B in PsDataBuilder & libril_sitril.so 0xede4) ----
struct SitRilDataCallResponseV11 {
    int32_t status;
    int32_t suggestedRetryTime;
    int32_t cid;
    int32_t active;
    char* type;
    char* ifname;
    char* addresses;
    char* dnses;
    char* gateways;
    char* pcscf;
    int32_t mtu;
};
static_assert(sizeof(SitRilDataCallResponseV11) == 72, "SitRilDataCallResponseV11 must be 72 bytes");

// Verified 40 B in CSetInitialAttachApnRequestData::encode (0xa34bc)
struct SitRilInitialAttachApn {
    char* apn;
    char* protocol;
    int32_t authtype;
    char* username;
    char* password;
};
static_assert(sizeof(SitRilInitialAttachApn) == 40, "SitRilInitialAttachApn must be 40 bytes");

// Verified 72 B in libril_sitril.so dispatchSetDataProfile (0xe494)
struct SitRilDataProfileInfo {
    int32_t profileId;
    char* apn;
    char* protocol;
    int32_t authType;
    char* user;
    char* password;
    int32_t type;
    int32_t maxConnsTime;
    int32_t maxConns;
    int32_t waitTime;
    int32_t enabled;
};
static_assert(sizeof(SitRilDataProfileInfo) == 72, "SitRilDataProfileInfo must be 72 bytes");

// ---- SMS Structs (verified in libril_sitril.so 0xb5fc) ----
struct SitRilSmsResponse {
    int32_t messageRef;
    char* ackPDU;
    int32_t errorCode;
};
static_assert(sizeof(SitRilSmsResponse) == 24, "SitRilSmsResponse must be 24 bytes");

struct SitRilSmsWriteArgs {
    int32_t status;
    char* pdu;
    char* smsc;
};
static_assert(sizeof(SitRilSmsWriteArgs) == 24, "SitRilSmsWriteArgs must be 24 bytes");

struct SitRilGsmBroadcastSmsConfigInfo {
    int32_t fromServiceId;
    int32_t toServiceId;
    int32_t fromCodeScheme;
    int32_t toCodeScheme;
    unsigned char selected;
};
static_assert(sizeof(SitRilGsmBroadcastSmsConfigInfo) == 20,
              "SitRilGsmBroadcastSmsConfigInfo must be 20 bytes");

// ---- SignalStrength (verified 60 B in libsitril.so 0xb0ba4 & libril_sitril.so 0xb378/0xed30) ----
struct SitRilSignalStrength {
    int32_t gw_signalStrength;   // +0x00
    int32_t gw_bitErrorRate;     // +0x04
    int32_t cdma_dbm;            // +0x08
    int32_t cdma_ecio;           // +0x0c
    int32_t reserved_pad;        // +0x10 (Samsung SIT extra int; skipped by libril_sitril.so)
    int32_t evdo_dbm;            // +0x14
    int32_t evdo_ecio;           // +0x18
    int32_t evdo_snr;            // +0x1c
    int32_t lte_signalStrength;  // +0x20
    int32_t lte_rsrp;            // +0x24 (may be negative; negate when < -1)
    int32_t lte_rsrq;            // +0x28
    int32_t lte_rssnr;           // +0x2c
    int32_t lte_cqi;             // +0x30
    int32_t lte_timingAdvance;   // +0x34
    int32_t tdscdma_rscp;        // +0x38
};
static_assert(sizeof(SitRilSignalStrength) == 60, "SitRilSignalStrength must be 60 bytes");
static_assert(offsetof(SitRilSignalStrength, lte_signalStrength) == 0x20,
              "SitRilSignalStrength::lte_signalStrength must be at +0x20");

// ---- CellInfo_v12 (verified 72 B in NetworkDataCellInfoListBuilder::Build 0xa48e0) ----
struct SitRilCellIdentityGsmV12 {
    int32_t mcc;
    int32_t mnc;
    int32_t lac;
    int32_t cid;
    int32_t arfcn;
    int32_t bsic;
};

struct SitRilCellIdentityWcdmaV12 {
    int32_t mcc;
    int32_t mnc;
    int32_t lac;
    int32_t cid;
    int32_t psc;
    int32_t uarfcn;
};

struct SitRilCellIdentityLteV12 {
    int32_t mcc;
    int32_t mnc;
    int32_t ci;
    int32_t pci;
    int32_t tac;
    int32_t earfcn;
};

struct SitRilCellIdentityCdma {
    int32_t networkId;
    int32_t systemId;
    int32_t basestationId;
    int32_t longitude;
    int32_t latitude;
};

struct SitRilCellIdentityTdscdma {
    int32_t mcc;
    int32_t mnc;
    int32_t lac;
    int32_t cid;
    int32_t cpid;
};

struct SitRilGsmSignalStrengthV12 {
    int32_t signalStrength;
    int32_t bitErrorRate;
    int32_t timingAdvance;
};

struct SitRilLteSignalStrengthV8 {
    int32_t signalStrength;
    int32_t rsrp;
    int32_t rsrq;
    int32_t rssnr;
    int32_t cqi;
    int32_t timingAdvance;
};

struct SitRilCellInfoV12 {
    int32_t cellInfoType;  // 1=GSM, 2=CDMA, 3=LTE, 4=WCDMA, 5=TD_SCDMA
    int32_t registered;
    int32_t timeStampType;
    uint64_t timeStamp;
    union {
        struct {
            SitRilCellIdentityGsmV12 cellIdentityGsm;
            SitRilGsmSignalStrengthV12 signalStrengthGsm;
        } gsm;
        struct {
            SitRilCellIdentityCdma cellIdentityCdma;
            int32_t cdma_dbm;
            int32_t cdma_ecio;
            int32_t evdo_dbm;
            int32_t evdo_ecio;
            int32_t evdo_snr;
        } cdma;
        struct {
            SitRilCellIdentityLteV12 cellIdentityLte;
            SitRilLteSignalStrengthV8 signalStrengthLte;
        } lte;
        struct {
            SitRilCellIdentityWcdmaV12 cellIdentityWcdma;
            int32_t signalStrength;
            int32_t bitErrorRate;
        } wcdma;
        struct {
            SitRilCellIdentityTdscdma cellIdentityTdscdma;
            int32_t rscp;
        } tdscdma;
    } CellInfo;
};
static_assert(sizeof(SitRilCellInfoV12) == 72, "SitRilCellInfoV12 must be 72 bytes");

// ---- Modem Capability / Activity / Subscription Structs ----
// Verified 84 B in libril_sitril.so dispatchSetRadioCapability (0xe840)
struct SitRilRadioCapability {
    int32_t version;
    int32_t session;
    int32_t phase;
    int32_t rat;
    char logicalModemUuid[64];
    int32_t status;
};
static_assert(sizeof(SitRilRadioCapability) == 84, "SitRilRadioCapability must be 84 bytes");

struct SitRilActivityStatsInfo {
    uint32_t sleep_mode_time_ms;
    uint32_t idle_mode_time_ms;
    uint32_t tx_mode_time_ms[5];
    uint32_t rx_mode_time_ms;
};
static_assert(sizeof(SitRilActivityStatsInfo) == 32, "SitRilActivityStatsInfo must be 32 bytes");

struct SitRilSelectUiccSub {
    int32_t slot;
    int32_t app_index;
    int32_t sub_type;
    int32_t act_status;
};
static_assert(sizeof(SitRilSelectUiccSub) == 16, "SitRilSelectUiccSub must be 16 bytes");

struct SitRilSimAuthentication {
    int32_t authContext;
    char* authData;
    char* aid;
};
static_assert(sizeof(SitRilSimAuthentication) == 24,
              "SitRilSimAuthentication must be 24 bytes");

struct SitRilHardwareConfigModem {
    int32_t rilModel;
    uint32_t rat;
    int32_t maxVoice;
    int32_t maxData;
    int32_t maxStandby;
};

struct SitRilHardwareConfigSim {
    char modemUuid[64];
};

// Verified 136 B in libril_sitril.so responseHardwareConfig (0xe110)
struct SitRilHardwareConfig {
    int32_t type;  // 0=MODEM, 1=SIM
    char uuid[64];
    int32_t state;
    union {
        SitRilHardwareConfigModem modem;
        SitRilHardwareConfigSim sim;
    } cfg;
};
static_assert(sizeof(SitRilHardwareConfig) == 136, "SitRilHardwareConfig must be 136 bytes");

struct SitRilLceDataInfo {
    uint32_t last_hop_capacity_kbps;
    uint8_t confidence_level;
    uint8_t lce_suspended;
};

// ---- Shannon 333 RIL-CLIENT Abstract Socket & CP-Native AIMS Protocol ----
// Disassembly-verified against Flyme 8.0.5.0A libsitril.so, libsitril-client.so,
// libsitril-ims.so, lib_aims_volte.so, and modem.bin (scratch/volte_route_c_spec.md).

constexpr uint32_t kRilClientUnsolToken = 0xFFFFFFFFu;
constexpr uint32_t kRilClientMaxPayloadLen = 4096u;

enum RilClientReqMsgId : uint32_t {
    RILC_REQ_SET_IMS_CONFIG = 0x1eu,
    RILC_REQ_GET_IMS_CONFIG = 0x1fu,
    RILC_REQ_SET_EMERGENCY_CALL_STATUS = 0x21u,
    RILC_REQ_SET_SRVCC_CALL_LIST = 0x22u,
    RILC_REQ_SET_PREFERRED_CALL_CAP = 0x24u,
    RILC_REQ_AIMS_DIAL = 0x64u,
    RILC_REQ_AIMS_ANSWER = 0x65u,
    RILC_REQ_AIMS_HANGUP = 0x66u,
    RILC_REQ_AIMS_DEREGISTRATION = 0x67u,
    RILC_REQ_AIMS_HIDDEN_MENU = 0x68u,
    RILC_REQ_AIMS_PDN_INFO = 0x69u,
    RILC_REQ_AIMS_CALL_MANAGE = 0x6au,
    RILC_REQ_AIMS_SEND_DTMF = 0x6bu,
    RILC_REQ_AIMS_SEND_SMS = 0x79u,
    RILC_REQ_AIMS_SEND_SMS_EXPECT_MORE = 0x7au,
    RILC_REQ_AIMS_SEND_SMS_ACK = 0x7bu,
    RILC_REQ_AIMS_ACK_INCOMING_GSM_SMS = 0x7cu,
    RILC_REQ_AIMS_SET_SELF_CAPABILITY = 0x81u,
    RILC_REQ_AIMS_MEDIA_STATE_IND = 0x87u,
};

enum RilClientUnsolMsgId : uint32_t {
    RILC_UNSOL_AUDIO_RINGBACK = 2003u,
    RILC_UNSOL_IMS_CONFIGURATION = 3000u,
    RILC_UNSOL_IMS_DEDICATED_PDN_INFO = 3001u,
    RILC_UNSOL_IMS_EMERGENCY_ACT_INFO = 3002u,
    RILC_UNSOL_IMS_SRVCC_HO = 3003u,
    RILC_UNSOL_IMS_EMERGENCY_CALL_LIST = 3004u,
    RILC_UNSOL_IMS_SUPPORT_SERVICE = 3005u,
    RILC_UNSOL_AIMS_CALL_RING = 3010u,
    RILC_UNSOL_AIMS_CALL_STATUS = 3011u,
    RILC_UNSOL_AIMS_REGISTRATION = 3012u,
    RILC_UNSOL_AIMS_CALL_MODIFY = 3013u,
    RILC_UNSOL_AIMS_FRAME_TIME = 3014u,
    RILC_UNSOL_AIMS_SUPP_SVC_NOTIFICATION = 3015u,
    RILC_UNSOL_AIMS_NEW_SMS = 3016u,
    RILC_UNSOL_AIMS_NEW_SMS_STATUS_REPORT = 3017u,
    RILC_UNSOL_AIMS_ON_USSD = 3018u,
    RILC_UNSOL_AIMS_CONFERENCE_CALL_EVENT = 3019u,
    RILC_UNSOL_AIMS_CALL_MANAGE = 3023u,
};

enum AimsCallTypeWire : uint16_t {
    AIMS_CALL_TYPE_VOICE = 0x0105u,
    AIMS_CALL_TYPE_VIDEO = 0x0301u,
    AIMS_CALL_TYPE_EMC_VOICE = 0x0703u,
    AIMS_CALL_TYPE_USSD = 0x0801u,
};

enum AimsPdnTypeWire : uint8_t {
    AIMS_PDN_TYPE_INTERNET = 0u,
    AIMS_PDN_TYPE_EMERGENCY_IMS = 1u,
    AIMS_PDN_TYPE_IMS = 2u,
};

enum AimsOperatorIdWire : uint8_t {
    AIMS_OPERATOR_UNKNOWN = 0u,
    AIMS_OPERATOR_CMCC = 1u,
    AIMS_OPERATOR_TMO = 2u,
    AIMS_OPERATOR_ATT = 3u,
    AIMS_OPERATOR_VZW = 4u,
};

enum AimsCallStateWire : uint8_t {
    AIMS_CALL_STATE_ACTIVE = 0u,
    AIMS_CALL_STATE_HOLDING = 1u,
    AIMS_CALL_STATE_DIALING = 2u,
    AIMS_CALL_STATE_ALERTING = 3u,
    AIMS_CALL_STATE_INCOMING = 4u,
    AIMS_CALL_STATE_WAITING = 5u,
    AIMS_CALL_STATE_RELEASED = 6u,
    AIMS_CALL_STATE_REMOTE_HOLD = 7u,
    AIMS_CALL_STATE_DISCONNECTING = 8u,
};

struct __attribute__((packed)) RilClientReqHdr {
    uint8_t channel;       // +0x00: explicit 0 (Slot 0) or 1 (Slot 1); NEVER 2 (AUTO)
    uint32_t token;        // +0x01: 1..254 monotonic request token
    uint32_t msgId;        // +0x05: RilClientReqMsgId
    uint32_t payloadLen;   // +0x09: payload bytes following header
};
static_assert(sizeof(RilClientReqHdr) == 13, "RilClientReqHdr must be 13 bytes");

struct __attribute__((packed)) RilClientRespHdr {
    uint8_t channel;       // +0x00: 0 (Slot 0) or 1 (Slot 1)
    uint32_t token;        // +0x01: 0xFFFFFFFF for unsol, else echoed request token
    uint32_t msgId;        // +0x05: RilClientUnsolMsgId or echoed request msgId
    uint32_t result;       // +0x09: RIL_Errno (0 = success)
    uint32_t payloadLen;   // +0x0d: payload bytes following header (<= 4096)
};
static_assert(sizeof(RilClientRespHdr) == 17, "RilClientRespHdr must be 17 bytes");

struct __attribute__((packed)) AimsPdnInfoWire {
    uint8_t pdn_type;                  // +0x00: 2=IMS, 1=Emergency IMS
    uint8_t ip_type;                   // +0x01: 1=IPv4, 2=IPv6, 3=IPv4v6
    uint8_t ipv4_addr[4];              // +0x02: network-order IPv4 bytes or zeros
    uint8_t ipv6_addr[16];             // +0x06: network-order IPv6 bytes or zeros
    uint8_t hd_voice_flags;            // +0x16: 0x10=HD Voice/VoLTE enabled
    uint8_t operator_id;               // +0x17: 0=UNKNOWN, 1=CMCC
    uint8_t reg_style;                 // +0x18: 0=INITIAL_REGISTER, 1=RE_REGISTER
    uint8_t pdn_new;                   // +0x19: 0=Same IP, 1=New IP
    uint8_t require_volte_autoconfig;  // +0x1a: 0=FALSE
    uint8_t require_rcs_autoconfig;    // +0x1b: 0=FALSE
    uint8_t offering_type;             // +0x1c: 0x01=VoLTE, 0x02=SMSIP, 0x04=RCS, 0x08=PSVT
    uint8_t reg_type;                  // +0x1d: 0=IMSVOLTE, 1=EMC
    uint8_t init_type;                 // +0x1e: 0=Normal Init, 1=Handover Init
};
static_assert(sizeof(AimsPdnInfoWire) == 31, "AimsPdnInfoWire must be 31 bytes");

struct __attribute__((packed)) AimsDeregWire {
    uint8_t apn_type;       // +0x00: 2=IMS, 1=Emergency IMS
    uint16_t feature_mask;  // +0x01: LE feature bitmask (0x0003=VoLTE+SMSIP)
    uint8_t dereg_reason;   // +0x03: 0=Normal
};
static_assert(sizeof(AimsDeregWire) == 4, "AimsDeregWire must be 4 bytes");

struct __attribute__((packed)) AimsHiddenMenuWire {
    uint8_t more_ipc;       // +0x00: 0=last chunk, 1=more chunks
    uint16_t tlv_len;       // +0x01: LE valid byte length in tlv_data (<= 900)
    uint8_t tlv_data[900];  // +0x03: zero-padded TLV payload
};
static_assert(sizeof(AimsHiddenMenuWire) == 903, "AimsHiddenMenuWire must be 903 bytes");

struct __attribute__((packed)) AimsRegIndWireHdr {
    uint8_t state;                  // +0x00: 2=REGISTERED, else DEREGISTERED
    uint8_t feature;                // +0x01: 0x01=VoLTE, 0x02=SMSIP, 0x04=RCS, 0x08=PSVT
    uint32_t rcs_capability_mask;   // +0x02: LE
    uint16_t error_response;        // +0x06: LE SIP status code
    uint16_t p_associated_uri_len;  // +0x08: LE URI length (<= 250)
};
static_assert(sizeof(AimsRegIndWireHdr) == 10, "AimsRegIndWireHdr must be 10 bytes");

struct __attribute__((packed)) ImsSupportServiceIndWire {
    uint8_t volte_supported;  // +0x00: 1=VoPS supported
    uint8_t emc_supported;    // +0x01: 1=EMC bearer supported
    uint8_t ril_socket_id;    // +0x02: 0=Slot 0, 1=Slot 1
    uint8_t rat;              // +0x03
    uint8_t extra;            // +0x04
};
static_assert(sizeof(ImsSupportServiceIndWire) == 5, "ImsSupportServiceIndWire must be 5 bytes");

struct __attribute__((packed)) AimsDialVoiceWire {
    uint16_t call_type;       // +0x000: LE 0x0105=Voice, 0x0703=EMC Voice, 0x0301=Video
    uint8_t clir_status;      // +0x002: 0=Default, 1=Restrict, 2=Allow
    uint16_t num_len;         // +0x003: LE strlen(number), <= 512 (no NUL)
    uint8_t number[513];      // +0x005: ASCII number zero-padded to 513 bytes
    uint8_t is_cug;           // +0x206: 0
    uint8_t cug_index_hi;     // +0x207: 0
    uint8_t cug_index_lo;     // +0x208: 0
    uint8_t sub_call_type;    // +0x209: 0
    uint8_t ecc_category;     // +0x20a: 0
    uint8_t ussd_lang;        // +0x20b: 0
    uint8_t ussd_len;         // +0x20c: 0 for voice calls
    uint16_t video_rtp_port;  // +0x20d: LE 0 for voice calls
};
static_assert(sizeof(AimsDialVoiceWire) == 527, "AimsDialVoiceWire must be 527 bytes");
static_assert(offsetof(AimsDialVoiceWire, number) == 0x005, "AimsDialVoiceWire::number offset");
static_assert(offsetof(AimsDialVoiceWire, is_cug) == 0x206, "AimsDialVoiceWire::is_cug offset");
static_assert(offsetof(AimsDialVoiceWire, video_rtp_port) == 0x20d,
              "AimsDialVoiceWire::video_rtp_port offset");

struct __attribute__((packed)) AimsAnswerWire {
    uint16_t call_type;       // +0x00: LE 0x0105=Voice, 0x0301=Video
    uint8_t accept_type;      // +0x02: 0x0d=NORMAL_ACCEPT (SIP 200 OK), 0x00=VIDEO_TO_VOICE_DOWNGRADE
    uint16_t video_rtp_port;  // +0x03: LE 0 for voice
};
static_assert(sizeof(AimsAnswerWire) == 5, "AimsAnswerWire must be 5 bytes");

struct __attribute__((packed)) AimsHangupWire {
    uint8_t call_id;     // +0x00: CP-assigned 0-based call ID (0..6)
    uint8_t is_release;  // +0x01: always 1
    uint8_t cause;       // +0x02: Q.850 cause (0x10=NORMAL, 0x11=BUSY, 0x15=REJECTED)
};
static_assert(sizeof(AimsHangupWire) == 3, "AimsHangupWire must be 3 bytes");

struct __attribute__((packed)) AimsCallManageWire {
    uint8_t ss_type;    // +0x00: 1=HOLD, 2=RESUME, 6=MERGE
    uint8_t call_id_1;  // +0x01: primary call_id
    uint8_t call_id_2;  // +0x02: secondary call_id (0 for HOLD/RESUME)
};
static_assert(sizeof(AimsCallManageWire) == 3, "AimsCallManageWire must be 3 bytes");

struct __attribute__((packed)) AimsDtmfWire {
    uint8_t call_id;      // +0x00: active 0-based call_id (0..6)
    uint8_t dtmf_type;    // +0x01: 0=Burst, 1=Start, 2=Stop
    uint8_t digit_ascii;  // +0x02: ASCII '0'..'9', '*', '#', 'A'..'D'
};
static_assert(sizeof(AimsDtmfWire) == 3, "AimsDtmfWire must be 3 bytes");

struct __attribute__((packed)) AimsMediaStateIndWire {
    uint8_t call_id;      // +0x00
    uint8_t media_state;  // +0x01: 0=Stopped, 1=Started
};
static_assert(sizeof(AimsMediaStateIndWire) == 2, "AimsMediaStateIndWire must be 2 bytes");

struct __attribute__((packed)) AimsSrvccHoIndWire {
    uint8_t hdr;          // +0x00: RIL-CLIENT wire header / reserved byte
    uint8_t srvcc_state;  // +0x01: 0=STARTED, 1=COMPLETED, 2=FAILED, 3=CANCELED
};
static_assert(sizeof(AimsSrvccHoIndWire) == 2, "AimsSrvccHoIndWire must be 2 bytes");

// Verified against modem.bin smiProcessAimsSendSms (0x40403ed2):
// [0]=smsc_bcd_len, [1..12]=smsc_bcd[12], [13]=sms_pdu_len, [14..257]=sms_pdu[244].
struct __attribute__((packed)) AimsSendSmsWire {
    uint8_t smsc_bcd_len;   // +0x00: 2..12 (modem rejects <= 1 with "SMSC Length is Zero")
    uint8_t smsc_bcd[12];   // +0x01: zero-padded BCD SMSC (TON/NPI + semi-octets, no length byte)
    uint8_t sms_pdu_len;    // +0x0d: <= 244
    uint8_t sms_pdu[244];   // +0x0e: zero-padded 3GPP TPDU
};
static_assert(sizeof(AimsSendSmsWire) == 258, "AimsSendSmsWire must be 258 bytes");

// Verified against modem.bin smiTxAimsSendSms (0x404040ac) & lib_aims_volte.so decodeData (0x4b9ea):
struct __attribute__((packed)) AimsSendSmsRspWire {
    uint32_t msg_ref;       // +0x00: LE TP-MR
    uint8_t ack_pdu_len;    // +0x04: 0..244
    uint8_t ack_pdu[244];   // +0x05: optional RP-ACK/RP-ERROR TPDU
    uint32_t error_code;    // +0xf9: LE 0 or 0xFFFFFFFF = OK, else network/SIP error
};
static_assert(sizeof(AimsSendSmsRspWire) == 253, "AimsSendSmsRspWire must be 253 bytes");

// Verified against modem.bin smiRxAimsSendAckIncomingSms (0x40404478) & 0x7b (0x40404318):
// Result=1 is RP-ACK (SUCCESS); Result=0 is RP-ERROR (FAILURE).
struct __attribute__((packed)) AimsAckGsmSmsWire {
    uint32_t result;     // +0x00: LE 1=RP-ACK (SUCCESS), 0=RP-ERROR (FAILURE)
    uint8_t msg_tpid;    // +0x04
    uint8_t tpdu_len;    // +0x05: 0 for simple ack
    uint8_t tpdu[244];   // +0x06: zero-padded optional TPDU
};
static_assert(sizeof(AimsAckGsmSmsWire) == 250, "AimsAckGsmSmsWire must be 250 bytes");

struct __attribute__((packed)) AimsNewSmsIndWire {
    uint8_t msg_tpid;      // +0x00
    uint8_t sms_pdu_len;   // +0x01: <= 244
    uint8_t sms_pdu[244];  // +0x02
};
static_assert(sizeof(AimsNewSmsIndWire) == 246, "AimsNewSmsIndWire must be 246 bytes");

}  // extern "C"
