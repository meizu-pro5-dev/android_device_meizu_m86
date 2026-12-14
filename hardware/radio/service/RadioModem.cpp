/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-modem"

#include "RadioModem.h"

#include <aidl/android/hardware/radio/AccessNetwork.h>
#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <aidl/android/hardware/radio/modem/ActivityStatsInfo.h>
#include <aidl/android/hardware/radio/modem/ActivityStatsTechSpecificInfo.h>
#include <aidl/android/hardware/radio/modem/HardwareConfig.h>
#include <aidl/android/hardware/radio/modem/ImeiInfo.h>
#include <log/log.h>

#include <cstdio>
#include <cstring>
#include <optional>

namespace m86::radio {

using ::ndk::ScopedAStatus;

std::shared_ptr<aidl_modem::IRadioModemResponse> RadioModem::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioModem::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

ScopedAStatus RadioModem::setResponseFunctions(
        const std::shared_ptr<aidl_modem::IRadioModemResponse>& radioModemResponse,
        const std::shared_ptr<aidl_modem::IRadioModemIndication>& radioModemIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioModemResponse;
    }
    RilBridge::Instance().SetModemIndication(slotId_, radioModemIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::enableModem(int32_t serial, bool on) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stackEnabled_ = on;
    }
    if (auto r = GetResponse()) {
        r->enableModemResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getModemStackStatus(int32_t serial) {
    bool enabled = true;
    {
        std::lock_guard<std::mutex> lk(mu_);
        enabled = stackEnabled_;
    }
    if (auto r = GetResponse()) {
        r->getModemStackStatusResponse(MakeResponseInfo(serial, RadioError::NONE), enabled);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getBasebandVersion(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_BASEBAND_VERSION, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string ver = (resp && len > 0) ? SafeStr(static_cast<const char*>(resp)) : "";
                if (r) r->getBasebandVersionResponse(info, ver);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getDeviceIdentity(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DEVICE_IDENTITY, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string imei, imeisv, esn, meid;
                if (resp && len >= sizeof(char*)) {
                    const auto* strs = static_cast<const char* const*>(resp);
                    const size_t n = len / sizeof(char*);
                    if (n >= 1) imei = SafeStr(strs[0]);
                    if (n >= 2) imeisv = SafeStr(strs[1]);
                    if (n >= 3) esn = SafeStr(strs[2]);
                    if (n >= 4) meid = SafeStr(strs[3]);
                }
                if (r) r->getDeviceIdentityResponse(info, imei, imeisv, esn, meid);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getImei(int32_t serial) {
    auto r = GetResponse();
    const int slot = slotId_;
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DEVICE_IDENTITY, nullptr, 0, serial,
            [r, slot](RadioResponseInfo info, void* resp, size_t len) {
                std::optional<aidl_modem::ImeiInfo> imeiInfo;
                if (info.error == RadioError::NONE && resp && len >= sizeof(char*)) {
                    const auto* strs = static_cast<const char* const*>(resp);
                    const size_t n = len / sizeof(char*);
                    aidl_modem::ImeiInfo ii;
                    ii.type = (slot == 0) ? aidl_modem::ImeiInfo::ImeiType::PRIMARY
                                          : aidl_modem::ImeiInfo::ImeiType::SECONDARY;
                    if (n >= 1) ii.imei = SafeStr(strs[0]);
                    if (n >= 2) ii.svn = SafeStr(strs[1]);
                    if (!ii.imei.empty()) {
                        imeiInfo = std::move(ii);
                    }
                }
                if (r) r->getImeiResponse(info, imeiInfo);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getHardwareConfig(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_HARDWARE_CONFIG, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_modem::HardwareConfig> out;
                if (info.error == RadioError::NONE && resp && len >= sizeof(SitRilHardwareConfig)) {
                    const size_t n = len / sizeof(SitRilHardwareConfig);
                    const auto* cfgs = static_cast<const SitRilHardwareConfig*>(resp);
                    out.reserve(n);
                    for (size_t i = 0; i < n; ++i) {
                        aidl_modem::HardwareConfig hc;
                        hc.type = cfgs[i].type;
                        char uuid[65] {};
                        std::memcpy(uuid, cfgs[i].uuid, 64);
                        hc.uuid = uuid;
                        hc.state = cfgs[i].state;
                        if (cfgs[i].type == aidl_modem::HardwareConfig::TYPE_MODEM) {
                            aidl_modem::HardwareConfigModem m;
                            m.rilModel = cfgs[i].cfg.modem.rilModel;
                            m.rat = static_cast<aidl::android::hardware::radio::RadioTechnology>(
                                    cfgs[i].cfg.modem.rat);
                            m.maxVoiceCalls = cfgs[i].cfg.modem.maxVoice;
                            m.maxDataCalls = cfgs[i].cfg.modem.maxData;
                            m.maxStandby = cfgs[i].cfg.modem.maxStandby;
                            hc.modem.push_back(std::move(m));
                        } else if (cfgs[i].type == aidl_modem::HardwareConfig::TYPE_SIM) {
                            aidl_modem::HardwareConfigSim s;
                            char mUuid[65] {};
                            std::memcpy(mUuid, cfgs[i].cfg.sim.modemUuid, 64);
                            s.modemUuid = mUuid;
                            hc.sim.push_back(std::move(s));
                        }
                        out.push_back(std::move(hc));
                    }
                }
                if (r) r->getHardwareConfigResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getModemActivityInfo(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_ACTIVITY_INFO, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_modem::ActivityStatsInfo out;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilActivityStatsInfo)) {
                    const auto* src = static_cast<const SitRilActivityStatsInfo*>(resp);
                    out.sleepModeTimeMs = static_cast<int32_t>(src->sleep_mode_time_ms);
                    out.idleModeTimeMs = static_cast<int32_t>(src->idle_mode_time_ms);
                    aidl_modem::ActivityStatsTechSpecificInfo tech;
                    tech.rat = aidl::android::hardware::radio::AccessNetwork::UNKNOWN;
                    tech.frequencyRange =
                            aidl_modem::ActivityStatsTechSpecificInfo::FREQUENCY_RANGE_UNKNOWN;
                    tech.txmModetimeMs.assign(5, 0);
                    for (int i = 0; i < 5; ++i) {
                        tech.txmModetimeMs[i] = static_cast<int32_t>(src->tx_mode_time_ms[i]);
                    }
                    tech.rxModeTimeMs = static_cast<int32_t>(src->rx_mode_time_ms);
                    out.techSpecificInfo.push_back(std::move(tech));
                }
                if (r) r->getModemActivityInfoResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getRadioCapability(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_RADIO_CAPABILITY, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_modem::RadioCapability rc;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilRadioCapability)) {
                    SitRilRadioCapability raw{};
                    std::memcpy(&raw, resp, sizeof(raw));
                    rc = ConvertRadioCapability(raw);
                }
                if (r) r->getRadioCapabilityResponse(info, rc);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::setRadioCapability(int32_t serial,
                                             const aidl_modem::RadioCapability& rc) {
    SitRilRadioCapability raw{};
    raw.version = 1;
    raw.session = rc.session;
    raw.phase = rc.phase;
    raw.rat = rc.raf;
    std::snprintf(raw.logicalModemUuid, sizeof(raw.logicalModemUuid), "%s",
                  rc.logicalModemUuid.c_str());
    raw.status = rc.status;

    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_RADIO_CAPABILITY, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_modem::RadioCapability out;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilRadioCapability)) {
                    SitRilRadioCapability rawOut{};
                    std::memcpy(&rawOut, resp, sizeof(rawOut));
                    out = ConvertRadioCapability(rawOut);
                }
                if (r) r->setRadioCapabilityResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall,
                                        bool preferredForEmergencyCall) {
    (void)forEmergencyCall;
    (void)preferredForEmergencyCall;
    if (!powerOn) {
        RilBridge::Instance().ClearWbAmrForSlot(slotId_);
        RilBridge::Instance().SetSlotDataRoaming(slotId_, false);
        RilBridge::Instance().ClearDsAppliedForSlot(slotId_);
    }
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_RADIO_POWER, powerOn ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setRadioPowerResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::requestShutdown(int32_t serial) {
    RilBridge::Instance().ClearWbAmrForSlot(slotId_);
    RilBridge::Instance().SetSlotDataRoaming(slotId_, false);
    RilBridge::Instance().ClearDsAppliedForSlot(slotId_);
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SHUTDOWN, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->requestShutdownResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::sendDeviceState(int32_t serial, aidl_modem::DeviceStateType stateType,
                                          bool state) {
    auto r = GetResponse();
    if (stateType == aidl_modem::DeviceStateType::LOW_DATA_EXPECTED) {
        // Legacy RIL_REQUEST_SCREEN_STATE: 1 = screen on / active, 0 = screen off / low data
        RilBridge::Instance().SendSimpleIntRequest(
                slotId_, SIT_REQ_SCREEN_STATE, state ? 0 : 1, serial,
                [r](RadioResponseInfo info, void*, size_t) {
                    if (r) r->sendDeviceStateResponse(info);
                },
                MakeAck());
        return ScopedAStatus::ok();
    }
    if (r) {
        r->sendDeviceStateResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvReadItem(int32_t serial, aidl_modem::NvItem itemId) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_NV_READ_ITEM, static_cast<int32_t>(itemId), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::string val = (resp && len > 0) ? SafeStr(static_cast<const char*>(resp)) : "";
                if (r) r->nvReadItemResponse(info, val);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvWriteItem(int32_t serial, const aidl_modem::NvWriteItem& item) {
    struct SitNvWriteItem {
        int32_t itemID;
        char* value;
    };
    std::string val = item.value;
    SitNvWriteItem raw{static_cast<int32_t>(item.itemId), val.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_NV_WRITE_ITEM, &raw, sizeof(raw), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->nvWriteItemResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvResetConfig(int32_t serial, aidl_modem::ResetNvType type) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_NV_RESET_CONFIG, static_cast<int32_t>(type), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->nvResetConfigResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& prl) {
    (void)prl;
    if (auto r = GetResponse()) {
        r->nvWriteCdmaPrlResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
