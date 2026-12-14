/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Self-contained 64-bit legacy hardware/gps.h ABI matching Flyme 8.0.5.0A
 * Broadcom BCM47531 gps.default.so (Android 7.0, AArch64 LP64).
 *
 * Every struct size and key field offset is static_assert-verified against
 * disassembly of Flyme 8 gps.default.so so the AIDL HAL has zero dependency
 * on deprecated libhardware headers.
 */

#pragma once

#include <pthread.h>
#include <sys/socket.h>

#include <cstddef>
#include <cstdint>

namespace m86::gps::legacy {

constexpr uint32_t kHwModuleTag = 0x48574d54u;  // 'HWMT'
constexpr uint32_t kHwDeviceTag = 0x48574454u;  // 'HWDT'

constexpr const char* kGpsHardwareModuleId = "gps";
constexpr const char* kGpsXtraInterface = "gps-xtra";
constexpr const char* kGpsDebugInterface = "gps-debug";
constexpr const char* kAGpsInterface = "agps";
constexpr const char* kGpsNiInterface = "gps-ni";
constexpr const char* kAGpsRilInterface = "agps_ril";
constexpr const char* kGnssConfigurationInterface = "gnss_configuration";

constexpr int kGpsMaxSvs = 32;
constexpr int kGnssMaxSvs = 64;

// GpsLocationFlags
constexpr uint16_t kGpsLocationHasLatLong = 0x0001u;
constexpr uint16_t kGpsLocationHasAltitude = 0x0002u;
constexpr uint16_t kGpsLocationHasSpeed = 0x0004u;
constexpr uint16_t kGpsLocationHasBearing = 0x0008u;
constexpr uint16_t kGpsLocationHasAccuracy = 0x0010u;

// GpsStatusValue
constexpr uint16_t kGpsStatusNone = 0u;
constexpr uint16_t kGpsStatusSessionBegin = 1u;
constexpr uint16_t kGpsStatusSessionEnd = 2u;
constexpr uint16_t kGpsStatusEngineOn = 3u;
constexpr uint16_t kGpsStatusEngineOff = 4u;

// GpsCapability bits (Android 7.0)
constexpr uint32_t kGpsCapabilityScheduling = 0x0000001u;
constexpr uint32_t kGpsCapabilityMsb = 0x0000002u;
constexpr uint32_t kGpsCapabilityMsa = 0x0000004u;
constexpr uint32_t kGpsCapabilitySingleShot = 0x0000008u;
constexpr uint32_t kGpsCapabilityOnDemandTime = 0x0000010u;

// GnssSvFlags (Android 7.0)
constexpr uint8_t kGnssSvFlagsNone = 0u;
constexpr uint8_t kGnssSvFlagsHasEphemerisData = (1u << 0);
constexpr uint8_t kGnssSvFlagsHasAlmanacData = (1u << 1);
constexpr uint8_t kGnssSvFlagsUsedInFix = (1u << 2);

// GnssConstellationType (Android 7.0)
constexpr uint8_t kGnssConstellationUnknown = 0u;
constexpr uint8_t kGnssConstellationGps = 1u;
constexpr uint8_t kGnssConstellationSbas = 2u;
constexpr uint8_t kGnssConstellationGlonass = 3u;
constexpr uint8_t kGnssConstellationQzss = 4u;
constexpr uint8_t kGnssConstellationBeidou = 5u;
constexpr uint8_t kGnssConstellationGalileo = 6u;

// AGpsType & AGpsStatusValue
constexpr uint16_t kAGpsTypeSupl = 1u;
constexpr uint16_t kAGpsTypeC2k = 2u;

constexpr uint16_t kGpsRequestAGpsDataConn = 1u;
constexpr uint16_t kGpsReleaseAGpsDataConn = 2u;
constexpr uint16_t kGpsAGpsDataConnected = 3u;
constexpr uint16_t kGpsAGpsDataConnDone = 4u;
constexpr uint16_t kGpsAGpsDataConnFailed = 5u;

// ApnIpType
constexpr uint16_t kApnIpInvalid = 0u;
constexpr uint16_t kApnIpV4 = 1u;
constexpr uint16_t kApnIpV6 = 2u;
constexpr uint16_t kApnIpV4V6 = 3u;

// AGpsRil constants
constexpr uint16_t kAGpsRefLocationTypeGsmCellid = 1u;
constexpr uint16_t kAGpsRefLocationTypeUmtsCellid = 2u;
constexpr uint16_t kAGpsRefLocationTypeLteCellid = 4u;

constexpr uint32_t kAGpsSetIdTypeNone = 0u;
constexpr uint32_t kAGpsSetIdTypeImsi = 1u;
constexpr uint32_t kAGpsSetIdTypeMsisdn = 2u;

constexpr int kAGpsRilNetworkTypeMobile = 0;
constexpr int kAGpsRilNetworkTypeWifi = 1;

struct LegacyHwModule;
struct LegacyHwDevice;

struct LegacyHwModuleMethods {
    int (*open)(const LegacyHwModule* module, const char* id, LegacyHwDevice** device);
};

struct LegacyHwModule {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char* id;
    const char* name;
    const char* author;
    LegacyHwModuleMethods* methods;
    void* dso;
    uint64_t reserved[32 - 7];
};

struct LegacyHwDevice {
    uint32_t tag;
    uint32_t version;
    LegacyHwModule* module;
    uint64_t reserved[12];
    int (*close)(LegacyHwDevice* device);
};
static_assert(sizeof(LegacyHwDevice) == 0x78, "LegacyHwDevice must be 0x78 bytes");

struct LegacyGpsLocation {
    size_t size;
    uint16_t flags;
    double latitude;
    double longitude;
    double altitude;
    float speed;
    float bearing;
    float accuracy;
    int64_t timestamp;
};
static_assert(sizeof(LegacyGpsLocation) == 0x40, "LegacyGpsLocation must be 64 bytes");
static_assert(offsetof(LegacyGpsLocation, accuracy) == 0x30,
              "LegacyGpsLocation.accuracy must be at offset 0x30");

struct LegacyGpsStatus {
    size_t size;
    uint16_t status;
};
static_assert(sizeof(LegacyGpsStatus) == 0x10, "LegacyGpsStatus must be 16 bytes");

struct LegacyGpsSvInfo {
    size_t size;
    int prn;
    float snr;
    float elevation;
    float azimuth;
};
static_assert(sizeof(LegacyGpsSvInfo) == 0x18, "LegacyGpsSvInfo must be 24 bytes");

struct LegacyGpsSvStatus {
    size_t size;
    int num_svs;
    LegacyGpsSvInfo sv_list[kGpsMaxSvs];
    uint32_t ephemeris_mask;
    uint32_t almanac_mask;
    uint32_t used_in_fix_mask;
};
static_assert(sizeof(LegacyGpsSvStatus) == 0x320, "LegacyGpsSvStatus must be 800 bytes");

struct LegacyGnssSvInfo {
    size_t size;
    int16_t svid;
    uint8_t constellation;
    float c_n0_dbhz;
    float elevation;
    float azimuth;
    uint8_t flags;
};
static_assert(sizeof(LegacyGnssSvInfo) == 0x20, "LegacyGnssSvInfo must be 32 bytes");

struct LegacyGnssSvStatus {
    size_t size;
    int num_svs;
    LegacyGnssSvInfo gnss_sv_list[kGnssMaxSvs];
};
static_assert(sizeof(LegacyGnssSvStatus) == 0x810, "LegacyGnssSvStatus must be 2064 bytes");

struct LegacyGnssSystemInfo {
    size_t size;
    uint16_t year_of_hw;
};
static_assert(sizeof(LegacyGnssSystemInfo) == 0x10, "LegacyGnssSystemInfo must be 16 bytes");

using GpsLocationCallback = void (*)(LegacyGpsLocation* location);
using GpsStatusCallback = void (*)(LegacyGpsStatus* status);
using GpsSvStatusCallback = void (*)(LegacyGpsSvStatus* sv_info);
using GpsNmeaCallback = void (*)(int64_t timestamp, const char* nmea, int length);
using GpsSetCapabilitiesCallback = void (*)(uint32_t capabilities);
using GpsAcquireWakelockCallback = void (*)();
using GpsReleaseWakelockCallback = void (*)();
using GpsCreateThreadCallback = pthread_t (*)(const char* name, void (*start)(void*), void* arg);
using GpsRequestUtcTimeCallback = void (*)();
using GnssSetSystemInfoCallback = void (*)(const LegacyGnssSystemInfo* info);
using GnssSvStatusCallback = void (*)(LegacyGnssSvStatus* sv_info);

struct LegacyGpsCallbacks {
    size_t size;
    GpsLocationCallback location_cb;
    GpsStatusCallback status_cb;
    GpsSvStatusCallback sv_status_cb;
    GpsNmeaCallback nmea_cb;
    GpsSetCapabilitiesCallback set_capabilities_cb;
    GpsAcquireWakelockCallback acquire_wakelock_cb;
    GpsReleaseWakelockCallback release_wakelock_cb;
    GpsCreateThreadCallback create_thread_cb;
    GpsRequestUtcTimeCallback request_utc_time_cb;
    GnssSetSystemInfoCallback set_system_info_cb;
    GnssSvStatusCallback gnss_sv_status_cb;
};
static_assert(sizeof(LegacyGpsCallbacks) == 0x60, "LegacyGpsCallbacks must be 96 bytes");
static_assert(offsetof(LegacyGpsCallbacks, create_thread_cb) == 0x40,
              "create_thread_cb offset mismatch");
static_assert(offsetof(LegacyGpsCallbacks, set_system_info_cb) == 0x50,
              "set_system_info_cb offset mismatch");
static_assert(offsetof(LegacyGpsCallbacks, gnss_sv_status_cb) == 0x58,
              "gnss_sv_status_cb offset mismatch");

struct LegacyGpsInterface {
    size_t size;
    int (*init)(LegacyGpsCallbacks* callbacks);
    int (*start)();
    int (*stop)();
    void (*cleanup)();
    int (*inject_time)(int64_t time, int64_t timeReference, int uncertainty);
    int (*inject_location)(double latitude, double longitude, float accuracy);
    void (*delete_aiding_data)(uint16_t flags);
    int (*set_position_mode)(uint32_t mode, uint32_t recurrence, uint32_t min_interval,
                             uint32_t preferred_accuracy, uint32_t preferred_time);
    const void* (*get_extension)(const char* name);
};
static_assert(sizeof(LegacyGpsInterface) == 0x50, "LegacyGpsInterface must be 80 bytes");

struct LegacyGpsDevice {
    LegacyHwDevice common;
    const LegacyGpsInterface* (*get_gps_interface)(LegacyGpsDevice* dev);
};
static_assert(offsetof(LegacyGpsDevice, get_gps_interface) == 0x78,
              "LegacyGpsDevice.get_gps_interface must be at offset 0x78");

// ---- Legacy Extensions ----

struct LegacyGpsXtraCallbacks {
    void (*download_request_cb)();
    GpsCreateThreadCallback create_thread_cb;
};
static_assert(sizeof(LegacyGpsXtraCallbacks) == 0x10, "LegacyGpsXtraCallbacks must be 16 bytes");

struct LegacyGpsXtraInterface {
    size_t size;
    int (*init)(LegacyGpsXtraCallbacks* callbacks);
    int (*inject_xtra_data)(char* data, int length);
};
static_assert(sizeof(LegacyGpsXtraInterface) == 0x18, "LegacyGpsXtraInterface must be 24 bytes");

struct LegacyAGpsStatus {
    size_t size;
    uint16_t type;
    uint16_t status;
    uint32_t ipaddr;
    struct sockaddr_storage addr;
};
static_assert(sizeof(LegacyAGpsStatus) == 0x90, "LegacyAGpsStatus must be 144 bytes");

struct LegacyAGpsCallbacks {
    void (*status_cb)(LegacyAGpsStatus* status);
    GpsCreateThreadCallback create_thread_cb;
};
static_assert(sizeof(LegacyAGpsCallbacks) == 0x10, "LegacyAGpsCallbacks must be 16 bytes");

struct LegacyAGpsInterface {
    size_t size;
    void (*init)(LegacyAGpsCallbacks* callbacks);
    int (*data_conn_open)(const char* apn);
    int (*data_conn_closed)();
    int (*data_conn_failed)();
    int (*set_server)(uint16_t type, const char* hostname, int port);
    int (*data_conn_open_with_apn_ip_type)(const char* apn, uint16_t apnIpType);
};
static_assert(sizeof(LegacyAGpsInterface) == 0x38, "LegacyAGpsInterface must be 56 bytes");

struct LegacyAGpsRefLocationCellID {
    uint16_t type;
    uint16_t mcc;
    uint16_t mnc;
    uint16_t lac;
    uint32_t cid;
    uint16_t tac;
    uint16_t pcid;
};
static_assert(sizeof(LegacyAGpsRefLocationCellID) == 0x10,
              "LegacyAGpsRefLocationCellID must be 16 bytes");

struct LegacyAGpsRefLocationMac {
    uint8_t mac[6];
};

struct LegacyAGpsRefLocation {
    uint16_t type;
    union {
        LegacyAGpsRefLocationCellID cellID;
        LegacyAGpsRefLocationMac mac;
    } u;
};
static_assert(sizeof(LegacyAGpsRefLocation) == 0x14,
              "LegacyAGpsRefLocation must be 20 bytes (verified at gpsd 0x7a930 & gps.default.so 0x17034)");
static_assert(offsetof(LegacyAGpsRefLocation, u) == 0x04,
              "LegacyAGpsRefLocation.u must be at offset 0x04");
static_assert(offsetof(LegacyAGpsRefLocation, u) + offsetof(LegacyAGpsRefLocationCellID, mcc) == 0x06,
              "LegacyAGpsRefLocation.u.cellID.mcc must be at offset 0x06");
static_assert(offsetof(LegacyAGpsRefLocation, u) + offsetof(LegacyAGpsRefLocationCellID, mnc) == 0x08,
              "LegacyAGpsRefLocation.u.cellID.mnc must be at offset 0x08");
static_assert(offsetof(LegacyAGpsRefLocation, u) + offsetof(LegacyAGpsRefLocationCellID, lac) == 0x0a,
              "LegacyAGpsRefLocation.u.cellID.lac must be at offset 0x0a");
static_assert(offsetof(LegacyAGpsRefLocation, u) + offsetof(LegacyAGpsRefLocationCellID, cid) == 0x0c,
              "LegacyAGpsRefLocation.u.cellID.cid must be at offset 0x0c");

struct LegacyAGpsRilCallbacks {
    void (*request_setid)(uint32_t flags);
    void (*request_refloc)(uint32_t flags);
    GpsCreateThreadCallback create_thread_cb;
};
static_assert(sizeof(LegacyAGpsRilCallbacks) == 0x18, "LegacyAGpsRilCallbacks must be 24 bytes");

struct LegacyAGpsRilInterface {
    size_t size;
    void (*init)(LegacyAGpsRilCallbacks* callbacks);
    void (*set_ref_location)(const LegacyAGpsRefLocation* agps_reflocation, size_t sz_struct);
    void (*set_set_id)(uint16_t type, const char* setid);
    void (*ni_message)(uint8_t* msg, size_t len);
    int (*update_network_state)(int connected, int type, int roaming, const char* extra_info);
    int (*update_network_availability)(int available, const char* apn);
};
static_assert(sizeof(LegacyAGpsRilInterface) == 0x38, "LegacyAGpsRilInterface must be 56 bytes");

struct LegacyGnssConfigurationInterface {
    size_t size;
    void (*configuration_update)(const char* config_data, int32_t length);
};
static_assert(sizeof(LegacyGnssConfigurationInterface) == 0x10,
              "LegacyGnssConfigurationInterface must be 16 bytes");

}  // namespace m86::gps::legacy
