/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-network"

#include "RadioNetwork.h"

#include <aidl/android/hardware/radio/RadioAccessFamily.h>
#include <aidl/android/hardware/radio/RadioConst.h>
#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <aidl/android/hardware/radio/RadioTechnologyFamily.h>
#include <aidl/android/hardware/radio/network/AccessTechnologySpecificInfo.h>
#include <aidl/android/hardware/radio/network/CellIdentity.h>
#include <aidl/android/hardware/radio/network/EmergencyRegResult.h>
#include <aidl/android/hardware/radio/network/EutranRegistrationInfo.h>
#include <aidl/android/hardware/radio/network/OperatorInfo.h>
#include <aidl/android/hardware/radio/network/RegState.h>
#include <aidl/android/hardware/radio/network/RegStateResult.h>
#include <aidl/android/hardware/radio/network/RegistrationFailCause.h>
#include <android-base/properties.h>
#include <log/log.h>

#include <cstdlib>
#include <cstring>

namespace m86::radio {

using ::ndk::ScopedAStatus;
using aidl::android::hardware::radio::RadioAccessFamily;
using aidl::android::hardware::radio::RadioConst;
using aidl::android::hardware::radio::RadioTechnology;
using aidl::android::hardware::radio::RadioTechnologyFamily;

namespace {

int32_t ParseDec(const char* s, int32_t defVal) {
    if (!s || !*s) return defVal;
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    return (end != s) ? static_cast<int32_t>(v) : defVal;
}

int32_t ParseHex(const char* s, int32_t defVal) {
    if (!s || !*s) return defVal;
    char* end = nullptr;
    long v = std::strtol(s, &end, 16);
    return (end != s) ? static_cast<int32_t>(v) : defVal;
}

constexpr int32_t kRafGsm = static_cast<int32_t>(RadioAccessFamily::GSM) |
                            static_cast<int32_t>(RadioAccessFamily::GPRS) |
                            static_cast<int32_t>(RadioAccessFamily::EDGE);
constexpr int32_t kRafCdma = static_cast<int32_t>(RadioAccessFamily::IS95A) |
                             static_cast<int32_t>(RadioAccessFamily::IS95B) |
                             static_cast<int32_t>(RadioAccessFamily::ONE_X_RTT);
constexpr int32_t kRafEvdo = static_cast<int32_t>(RadioAccessFamily::EVDO_0) |
                             static_cast<int32_t>(RadioAccessFamily::EVDO_A) |
                             static_cast<int32_t>(RadioAccessFamily::EVDO_B) |
                             static_cast<int32_t>(RadioAccessFamily::EHRPD);
constexpr int32_t kRafWcdma = static_cast<int32_t>(RadioAccessFamily::UMTS) |
                              static_cast<int32_t>(RadioAccessFamily::HSDPA) |
                              static_cast<int32_t>(RadioAccessFamily::HSUPA) |
                              static_cast<int32_t>(RadioAccessFamily::HSPA) |
                              static_cast<int32_t>(RadioAccessFamily::HSPAP);
constexpr int32_t kRafLte = static_cast<int32_t>(RadioAccessFamily::LTE) |
                            static_cast<int32_t>(RadioAccessFamily::LTE_CA);
constexpr int32_t kRafTdscdma = static_cast<int32_t>(RadioAccessFamily::TD_SCDMA);

// Convert Android 17 RAF bitmap to legacy RIL_PreferredNetworkType (0..22),
// stripping NR/IWLAN bits unsupported by Shannon 333 (2G/3G/4G LTE).
int32_t RafToLegacyPrefNetType(int32_t raf) {
    // Strip NR and IWLAN; if user only asked for NR, fall back to LTE
    int32_t clean = raf & (kRafGsm | kRafWcdma | kRafLte | kRafTdscdma | kRafCdma | kRafEvdo);
    if (clean == 0 && (raf & static_cast<int32_t>(RadioAccessFamily::NR))) {
        clean = kRafLte;
    }
    if (clean & kRafGsm) clean |= kRafGsm;
    if (clean & kRafWcdma) clean |= kRafWcdma;
    if (clean & kRafLte) clean |= kRafLte;
    if (clean & kRafCdma) clean |= kRafCdma;
    if (clean & kRafEvdo) clean |= kRafEvdo;

    switch (clean) {
        case kRafGsm | kRafWcdma: return 0;  // GSM_WCDMA (WCDMA pref)
        case kRafGsm: return 1;              // GSM_ONLY
        case kRafWcdma: return 2;            // WCDMA_ONLY
        case kRafCdma | kRafEvdo: return 4;
        case kRafLte | kRafCdma | kRafEvdo: return 8;
        case kRafLte | kRafGsm | kRafWcdma: return 9;  // LTE_GSM_WCDMA
        case kRafLte | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma: return 10;
        case kRafLte: return 11;  // LTE_ONLY
        case kRafLte | kRafWcdma: return 12;
        case kRafTdscdma: return 13;
        case kRafTdscdma | kRafWcdma: return 14;
        case kRafLte | kRafTdscdma: return 15;
        case kRafTdscdma | kRafGsm: return 16;
        case kRafLte | kRafTdscdma | kRafGsm: return 17;
        case kRafTdscdma | kRafGsm | kRafWcdma: return 18;
        case kRafLte | kRafTdscdma | kRafWcdma: return 19;
        case kRafLte | kRafTdscdma | kRafGsm | kRafWcdma: return 20;
        case kRafTdscdma | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma: return 21;
        case kRafLte | kRafTdscdma | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma: return 22;
        default: return 9;  // LTE_GSM_WCDMA safe default
    }
}

int32_t LegacyPrefNetTypeToRaf(int32_t type) {
    switch (type) {
        case 0:
        case 3: return kRafGsm | kRafWcdma;
        case 1: return kRafGsm;
        case 2: return kRafWcdma;
        case 4: return kRafCdma | kRafEvdo;
        case 5: return kRafCdma;
        case 6: return kRafEvdo;
        case 7: return kRafGsm | kRafWcdma | kRafCdma | kRafEvdo;
        case 8: return kRafLte | kRafCdma | kRafEvdo;
        case 9: return kRafLte | kRafGsm | kRafWcdma;
        case 10: return kRafLte | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma;
        case 11: return kRafLte;
        case 12: return kRafLte | kRafWcdma;
        case 13: return kRafTdscdma;
        case 14: return kRafTdscdma | kRafWcdma;
        case 15: return kRafLte | kRafTdscdma;
        case 16: return kRafTdscdma | kRafGsm;
        case 17: return kRafLte | kRafTdscdma | kRafGsm;
        case 18: return kRafTdscdma | kRafGsm | kRafWcdma;
        case 19: return kRafLte | kRafTdscdma | kRafWcdma;
        case 20: return kRafLte | kRafTdscdma | kRafGsm | kRafWcdma;
        case 21: return kRafTdscdma | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma;
        case 22: return kRafLte | kRafTdscdma | kRafCdma | kRafEvdo | kRafGsm | kRafWcdma;
        default: return kRafLte | kRafGsm | kRafWcdma;
    }
}

}  // namespace

std::shared_ptr<aidl_network::IRadioNetworkResponse> RadioNetwork::GetResponse() const {
    std::lock_guard<std::mutex> lk(mu_);
    return resp_;
}

AckFn RadioNetwork::MakeAck() const {
    auto r = GetResponse();
    return [r](int32_t serial) {
        if (r) r->acknowledgeRequest(serial);
    };
}

void RadioNetwork::UpdateCachedOperator(const std::string& longName, const std::string& shortName,
                                        const std::string& numeric) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cachedLongName_ = longName;
        cachedShortName_ = shortName;
        cachedNumeric_ = numeric;
    }
    RilBridge::Instance().SetCachedPlmn(slotId_, numeric);
}

void RadioNetwork::GetCachedOperator(std::string* longName, std::string* shortName,
                                     std::string* numeric) const {
    std::lock_guard<std::mutex> lk(mu_);
    *longName = cachedLongName_;
    *shortName = cachedShortName_;
    *numeric = cachedNumeric_;
}

aidl_network::RegStateResult RadioNetwork::ParseRegStateStrings(const char* const* strs, size_t n,
                                                                bool isData) const {
    aidl_network::RegStateResult res;
    if (!strs || n == 0) return res;

    const int32_t regState = ParseDec(strs[0], 0);
    const int32_t lac = (n > 1) ? ParseHex(strs[1], RadioConst::VALUE_UNAVAILABLE)
                                : RadioConst::VALUE_UNAVAILABLE;
    const int32_t cid = (n > 2) ? ParseHex(strs[2], RadioConst::VALUE_UNAVAILABLE)
                                : RadioConst::VALUE_UNAVAILABLE;
    const int32_t rat = (n > 3) ? ParseDec(strs[3], 0) : 0;

    res.regState = static_cast<aidl_network::RegState>(regState);
    res.rat = static_cast<RadioTechnology>(rat);

    if (isData) {
        RilBridge::Instance().SetSlotDataRoaming(
                slotId_, res.regState == aidl_network::RegState::REG_ROAMING);
    }

    if (isData) {
        if (n > 4) {
            res.reasonForDenial =
                    static_cast<aidl_network::RegistrationFailCause>(ParseDec(strs[4], 0));
        }
    } else {
        if (n > 13) {
            res.reasonForDenial =
                    static_cast<aidl_network::RegistrationFailCause>(ParseDec(strs[13], 0));
        }
    }

    std::string longName, shortName, numeric;
    GetCachedOperator(&longName, &shortName, &numeric);
    if (numeric.size() < 5) {
        numeric = android::base::GetProperty("ril.context.net.current_plmn", "");
    }
    res.registeredPlmn = numeric;
    std::string mcc = (numeric.size() >= 3) ? numeric.substr(0, 3) : "";
    std::string mnc = (numeric.size() >= 5) ? numeric.substr(3) : "";

    aidl_network::OperatorInfo opInfo;
    opInfo.alphaLong = longName;
    opInfo.alphaShort = shortName;
    opInfo.operatorNumeric = numeric;
    opInfo.status = aidl_network::OperatorInfo::STATUS_CURRENT;

    const RadioTechnology rt = res.rat;
    if (rt == RadioTechnology::LTE || rt == RadioTechnology::LTE_CA) {
        aidl_network::CellIdentityLte lte;
        lte.mcc = mcc;
        lte.mnc = mnc;
        // Verified in libsitril.so NetworkDataBuilder::BuildDataRegStateResponse
        // (0xa4124): strs[1..2] are hex ("%04x"/"%08x"), whereas LTE strs[6..8]
        // (TAC, PCI, ECI) use RilDataStrings::SetString(int, int) (decimal), and
        // strs[11..12] carry "1"/"0" for VoPS / EMC bearer support.
        lte.tac = (isData && n > 6 && strs[6] && *strs[6]) ? ParseDec(strs[6], lac) : lac;
        lte.pci = (isData && n > 7 && strs[7] && *strs[7])
                          ? ParseDec(strs[7], RadioConst::VALUE_UNAVAILABLE)
                          : RadioConst::VALUE_UNAVAILABLE;
        lte.ci = (isData && n > 8 && strs[8] && *strs[8]) ? ParseDec(strs[8], cid) : cid;
        lte.earfcn = RadioConst::VALUE_UNAVAILABLE;
        lte.bandwidth = RadioConst::VALUE_UNAVAILABLE;
        lte.operatorNames = opInfo;
        res.cellIdentity = aidl_network::CellIdentity::make<aidl_network::CellIdentity::lte>(lte);

        if (isData) {
            aidl_network::EutranRegistrationInfo eutran;
            if (n > 11 && strs[11] && *strs[11]) {
                eutran.lteVopsInfo.isVopsSupported = (std::strcmp(strs[11], "1") == 0);
            } else {
                eutran.lteVopsInfo.isVopsSupported =
                        android::base::GetBoolProperty("ril.net.volte_available", false);
            }
            if (n > 12 && strs[12] && *strs[12]) {
                eutran.lteVopsInfo.isEmcBearerSupported = (std::strcmp(strs[12], "1") == 0);
            } else {
                eutran.lteVopsInfo.isEmcBearerSupported =
                        android::base::GetBoolProperty("ril.net.emc_available", false);
            }
            res.accessTechnologySpecificInfo = aidl_network::AccessTechnologySpecificInfo::make<
                    aidl_network::AccessTechnologySpecificInfo::eutranInfo>(eutran);
        }
    } else if (rt == RadioTechnology::UMTS || rt == RadioTechnology::HSDPA ||
               rt == RadioTechnology::HSUPA || rt == RadioTechnology::HSPA ||
               rt == RadioTechnology::HSPAP) {
        aidl_network::CellIdentityWcdma w;
        w.mcc = mcc;
        w.mnc = mnc;
        w.lac = lac;
        w.cid = cid;
        w.psc = (!isData && n > 14) ? ParseHex(strs[14], RadioConst::VALUE_UNAVAILABLE)
                                    : RadioConst::VALUE_UNAVAILABLE;
        w.uarfcn = RadioConst::VALUE_UNAVAILABLE;
        w.operatorNames = opInfo;
        res.cellIdentity = aidl_network::CellIdentity::make<aidl_network::CellIdentity::wcdma>(w);
    } else if (rt == RadioTechnology::TD_SCDMA) {
        aidl_network::CellIdentityTdscdma td;
        td.mcc = mcc;
        td.mnc = mnc;
        td.lac = lac;
        td.cid = cid;
        td.cpid = RadioConst::VALUE_UNAVAILABLE;
        td.uarfcn = RadioConst::VALUE_UNAVAILABLE;
        td.operatorNames = opInfo;
        res.cellIdentity =
                aidl_network::CellIdentity::make<aidl_network::CellIdentity::tdscdma>(td);
    } else if (rt == RadioTechnology::GPRS || rt == RadioTechnology::EDGE ||
               rt == RadioTechnology::GSM) {
        aidl_network::CellIdentityGsm g;
        g.mcc = mcc;
        g.mnc = mnc;
        g.lac = lac;
        g.cid = cid;
        g.arfcn = RadioConst::VALUE_UNAVAILABLE;
        g.bsic = static_cast<int8_t>(0xFF);
        g.operatorNames = opInfo;
        res.cellIdentity = aidl_network::CellIdentity::make<aidl_network::CellIdentity::gsm>(g);
    }

    return res;
}

ScopedAStatus RadioNetwork::setResponseFunctions(
        const std::shared_ptr<aidl_network::IRadioNetworkResponse>& radioNetworkResponse,
        const std::shared_ptr<aidl_network::IRadioNetworkIndication>& radioNetworkIndication) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        resp_ = radioNetworkResponse;
    }
    RilBridge::Instance().SetNetworkIndication(slotId_, radioNetworkIndication);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getVoiceRegistrationState(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_VOICE_REGISTRATION_STATE, nullptr, 0, serial,
            [this, r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_network::RegStateResult out;
                if (info.error == RadioError::NONE && resp && len >= sizeof(char*)) {
                    out = ParseRegStateStrings(static_cast<const char* const*>(resp),
                                               len / sizeof(char*), false);
                }
                if (r) r->getVoiceRegistrationStateResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getDataRegistrationState(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_DATA_REGISTRATION_STATE, nullptr, 0, serial,
            [this, r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_network::RegStateResult out;
                if (info.error == RadioError::NONE && resp && len >= sizeof(char*)) {
                    out = ParseRegStateStrings(static_cast<const char* const*>(resp),
                                               len / sizeof(char*), true);
                }
                if (r) r->getDataRegistrationStateResponse(info, out);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getOperator(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_OPERATOR, nullptr, 0, serial,
            [this, r](RadioResponseInfo info, void* resp, size_t len) {
                std::string longName, shortName, numeric;
                if (info.error == RadioError::NONE && resp && len >= sizeof(char*)) {
                    const auto* strs = static_cast<const char* const*>(resp);
                    const size_t n = len / sizeof(char*);
                    if (n >= 1) longName = SafeStr(strs[0]);
                    if (n >= 2) shortName = SafeStr(strs[1]);
                    if (n >= 3) numeric = SafeStr(strs[2]);
                    if (!numeric.empty()) {
                        UpdateCachedOperator(longName, shortName, numeric);
                    }
                }
                if (r) r->getOperatorResponse(info, longName, shortName, numeric);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSignalStrength(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SIGNAL_STRENGTH, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                aidl_network::SignalStrength ss;
                if (info.error == RadioError::NONE && resp &&
                    len >= sizeof(SitRilSignalStrength)) {
                    SitRilSignalStrength raw{};
                    std::memcpy(&raw, resp, sizeof(raw));
                    ss = ConvertSignalStrength(raw);
                }
                if (r) r->getSignalStrengthResponse(info, ss);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getCellInfoList(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_CELL_INFO_LIST, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_network::CellInfo> list;
                if (info.error == RadioError::NONE && resp && len >= sizeof(SitRilCellInfoV12)) {
                    list = ConvertCellInfoList(static_cast<const SitRilCellInfoV12*>(resp),
                                               len / sizeof(SitRilCellInfoV12));
                }
                if (r) r->getCellInfoListResponse(info, list);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCellInfoListRate(int32_t serial, int32_t rate) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_UNSOL_CELL_INFO_LIST_RATE, rate, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setCellInfoListRateResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getVoiceRadioTechnology(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_VOICE_RADIO_TECH, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t rat = 0;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    std::memcpy(&rat, resp, sizeof(rat));
                }
                if (r) {
                    r->getVoiceRadioTechnologyResponse(info, static_cast<RadioTechnology>(rat));
                }
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getNetworkSelectionMode(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_NETWORK_SELECTION_MODE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t manual = 0;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    std::memcpy(&manual, resp, sizeof(manual));
                }
                if (r) r->getNetworkSelectionModeResponse(info, manual != 0);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeAutomatic(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_NETWORK_SELECTION_AUTOMATIC, nullptr, 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setNetworkSelectionModeAutomaticResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeManual(
        int32_t serial, const std::string& operatorNumeric,
        aidl::android::hardware::radio::AccessNetwork ran) {
    (void)ran;
    // Verified in libril_sitril.so s_commands[46]: req 47 uses dispatchStrings (char**)
    std::string plmn = operatorNumeric;
    char* args[1] = {plmn.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_SET_NETWORK_SELECTION_MANUAL, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setNetworkSelectionModeManualResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAvailableNetworks(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_AVAILABLE_NETWORKS, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_network::OperatorInfo> list;
                if (info.error == RadioError::NONE && resp && len >= 4 * sizeof(char*)) {
                    const auto* strs = static_cast<const char* const*>(resp);
                    const size_t n = len / sizeof(char*);
                    for (size_t i = 0; i + 3 < n; i += 4) {
                        aidl_network::OperatorInfo op;
                        op.alphaLong = SafeStr(strs[i]);
                        op.alphaShort = SafeStr(strs[i + 1]);
                        op.operatorNumeric = SafeStr(strs[i + 2]);
                        std::string st = SafeStr(strs[i + 3]);
                        if (st == "available") {
                            op.status = aidl_network::OperatorInfo::STATUS_AVAILABLE;
                        } else if (st == "current") {
                            op.status = aidl_network::OperatorInfo::STATUS_CURRENT;
                        } else if (st == "forbidden") {
                            op.status = aidl_network::OperatorInfo::STATUS_FORBIDDEN;
                        } else {
                            op.status = aidl_network::OperatorInfo::STATUS_UNKNOWN;
                        }
                        list.push_back(std::move(op));
                    }
                }
                if (r) r->getAvailableNetworksResponse(info, list);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAllowedNetworkTypesBitmap(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_GET_PREFERRED_NETWORK_TYPE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t pref = 9;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    std::memcpy(&pref, resp, sizeof(pref));
                }
                if (r) r->getAllowedNetworkTypesBitmapResponse(info, LegacyPrefNetTypeToRaf(pref));
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setAllowedNetworkTypesBitmap(int32_t serial,
                                                         int32_t networkTypeBitmap) {
    const int32_t legacyType = RafToLegacyPrefNetType(networkTypeBitmap);
    auto& bridge = RilBridge::Instance();
    bridge.SetRequestedNetType(slotId_, legacyType);

    const int prefSlot = bridge.GetPreferredDataSlot();
    const bool radioOn = (bridge.QueryRadioState(slotId_) == SIT_RADIO_STATE_ON);
    const int slot = slotId_;
    auto r = GetResponse();
    auto ack = MakeAck();

    // On Shannon 333 4G+2G DSDS, only the preferred data slot may hold the LTE/3G stack;
    // keep the secondary slot on GSM_ONLY (1) until a DDS switch promotes it.
    const int32_t effectiveType = (prefSlot >= 0 && slot != prefSlot) ? 1 /* GSM_ONLY */ : legacyType;
    const bool isMainSlot = (prefSlot == slot);
    const int32_t dsArg = RilBridge::LegacyNetTypeToDsArg(effectiveType);
    const bool needDs = isMainSlot && radioOn && bridge.NeedsDsUpdate(slot, dsArg);
    const bool needPref = !radioOn || needDs || bridge.NeedsPrefNetTypeUpdate(slot, effectiveType);

    if (prefSlot >= 0 && slot != prefSlot && effectiveType != legacyType) {
        ALOGI("slot%d secondary slot: clamping preferred network type %d -> 1 (GSM_ONLY)",
              slot + 1, legacyType);
    }

    if (!needDs && !needPref) {
        ALOGI("slot%d setAllowedNetworkTypesBitmap(%d): already applied; skipping redundant RIL send",
              slot + 1, effectiveType);
        if (r) r->setAllowedNetworkTypesBitmapResponse(MakeResponseInfo(serial, RadioError::NONE));
        return ScopedAStatus::ok();
    }

    if (needDs) {
        bridge.SendSimpleIntRequest(
                slot, SIT_REQ_SET_DS_NETWORK_TYPE, dsArg, serial,
                [slot, dsArg, effectiveType, serial, r, ack](RadioResponseInfo dsInfo, void*,
                                                             size_t) {
                    if (dsInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NoteDsApplied(slot, dsArg);
                    }
                    RilBridge::Instance().SendSimpleIntRequest(
                            slot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, effectiveType, serial,
                            [slot, effectiveType, r](RadioResponseInfo info, void*, size_t) {
                                if (info.error == RadioError::NONE) {
                                    RilBridge::Instance().NotePrefNetTypeApplied(slot,
                                                                                 effectiveType);
                                }
                                if (r) r->setAllowedNetworkTypesBitmapResponse(info);
                            },
                            ack);
                });
        return ScopedAStatus::ok();
    }

    bridge.SendSimpleIntRequest(
            slot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, effectiveType, serial,
            [slot, effectiveType, r](RadioResponseInfo info, void*, size_t) {
                if (info.error == RadioError::NONE) {
                    RilBridge::Instance().NotePrefNetTypeApplied(slot, effectiveType);
                }
                if (r) r->setAllowedNetworkTypesBitmapResponse(info);
            },
            ack);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAvailableBandModes(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_QUERY_AVAILABLE_BAND_MODE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                std::vector<aidl_network::RadioBandMode> modes;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    const auto* ints = static_cast<const int32_t*>(resp);
                    const size_t n = len / sizeof(int32_t);
                    // Legacy RIL band mode response has count in ints[0], followed by modes
                    for (size_t i = 1; i < n; ++i) {
                        modes.push_back(static_cast<aidl_network::RadioBandMode>(ints[i]));
                    }
                }
                if (r) r->getAvailableBandModesResponse(info, modes);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setBandMode(int32_t serial, aidl_network::RadioBandMode mode) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_BAND_MODE, static_cast<int32_t>(mode), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setBandModeResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setBarringPassword(int32_t serial, const std::string& facility,
                                               const std::string& oldPassword,
                                               const std::string& newPassword) {
    std::string f = facility;
    std::string o = oldPassword;
    std::string n = newPassword;
    char* args[3] = {f.data(), o.data(), n.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_CHANGE_BARRING_PASSWORD, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setBarringPasswordResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setLocationUpdates(int32_t serial, bool enable) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_LOCATION_UPDATES, enable ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setLocationUpdatesResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSuppServiceNotifications(int32_t serial, bool enable) {
    auto r = GetResponse();
    RilBridge::Instance().SendSimpleIntRequest(
            slotId_, SIT_REQ_SET_SUPP_SVC_NOTIFICATION, enable ? 1 : 0, serial,
            [r](RadioResponseInfo info, void*, size_t) {
                if (r) r->setSuppServiceNotificationsResponse(info);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::supplyNetworkDepersonalization(int32_t serial,
                                                           const std::string& netPin) {
    std::string pin = netPin;
    char* args[1] = {pin.data()};
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_ENTER_NETWORK_DEPERSONALIZATION, args, sizeof(args), serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                int32_t retries = -1;
                if (resp && len >= sizeof(int32_t)) std::memcpy(&retries, resp, sizeof(retries));
                if (r) r->supplyNetworkDepersonalizationResponse(info, retries);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getImsRegistrationState(int32_t serial) {
    auto r = GetResponse();
    RilBridge::Instance().SendRequest(
            slotId_, SIT_REQ_IMS_REGISTRATION_STATE, nullptr, 0, serial,
            [r](RadioResponseInfo info, void* resp, size_t len) {
                bool reg = false;
                RadioTechnologyFamily fam = RadioTechnologyFamily::THREE_GPP;
                if (info.error == RadioError::NONE && resp && len >= sizeof(int32_t)) {
                    const auto* ints = static_cast<const int32_t*>(resp);
                    const size_t n = len / sizeof(int32_t);
                    reg = (ints[0] != 0);
                    if (n >= 2 && ints[1] == 2) fam = RadioTechnologyFamily::THREE_GPP2;
                }
                if (r) r->getImsRegistrationStateResponse(info, reg, fam);
            },
            MakeAck());
    return ScopedAStatus::ok();
}

// ---- Android 13-17 Optional / Modern Configuration Methods ----

ScopedAStatus RadioNetwork::setIndicationFilter(int32_t serial, int32_t indicationFilter) {
    (void)indicationFilter;
    if (auto r = GetResponse()) {
        r->setIndicationFilterResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSignalStrengthReportingCriteria(
        int32_t serial, const std::vector<aidl_network::SignalThresholdInfo>& infos) {
    (void)infos;
    if (auto r = GetResponse()) {
        r->setSignalStrengthReportingCriteriaResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setLinkCapacityReportingCriteria(
        int32_t serial, int32_t hysteresisMs, int32_t hysteresisDlKbps, int32_t hysteresisUlKbps,
        const std::vector<int32_t>& thresholdsDownlinkKbps,
        const std::vector<int32_t>& thresholdsUplinkKbps,
        aidl::android::hardware::radio::AccessNetwork accessNetwork) {
    (void)hysteresisMs;
    (void)hysteresisDlKbps;
    (void)hysteresisUlKbps;
    (void)thresholdsDownlinkKbps;
    (void)thresholdsUplinkKbps;
    (void)accessNetwork;
    if (auto r = GetResponse()) {
        r->setLinkCapacityReportingCriteriaResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getBarringInfo(int32_t serial) {
    if (auto r = GetResponse()) {
        aidl_network::CellIdentity id;
        r->getBarringInfoResponse(MakeResponseInfo(serial, RadioError::NONE), id, {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getUsageSetting(int32_t serial) {
    aidl_network::UsageSetting u;
    {
        std::lock_guard<std::mutex> lk(mu_);
        u = usageSetting_;
    }
    if (auto r = GetResponse()) {
        r->getUsageSettingResponse(MakeResponseInfo(serial, RadioError::NONE), u);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setUsageSetting(int32_t serial,
                                            aidl_network::UsageSetting usageSetting) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        usageSetting_ = usageSetting;
    }
    if (auto r = GetResponse()) {
        r->setUsageSettingResponse(MakeResponseInfo(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getCdmaRoamingPreference(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getCdmaRoamingPreferenceResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                aidl_network::CdmaRoamingType::HOME_NETWORK);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCdmaRoamingPreference(int32_t serial,
                                                     aidl_network::CdmaRoamingType type) {
    (void)type;
    if (auto r = GetResponse()) {
        r->setCdmaRoamingPreferenceResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSystemSelectionChannels(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getSystemSelectionChannelsResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSystemSelectionChannels(
        int32_t serial, bool specifyChannels,
        const std::vector<aidl_network::RadioAccessSpecifier>& specifiers) {
    (void)specifyChannels;
    (void)specifiers;
    if (auto r = GetResponse()) {
        r->setSystemSelectionChannelsResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::startNetworkScan(int32_t serial,
                                             const aidl_network::NetworkScanRequest& request) {
    (void)request;
    if (auto r = GetResponse()) {
        r->startNetworkScanResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::stopNetworkScan(int32_t serial) {
    if (auto r = GetResponse()) {
        r->stopNetworkScanResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isNrDualConnectivityEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isNrDualConnectivityEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNrDualConnectivityState(
        int32_t serial, aidl_network::NrDualConnectivityState nrSt) {
    (void)nrSt;
    if (auto r = GetResponse()) {
        r->setNrDualConnectivityStateResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setEmergencyMode(int32_t serial,
                                             aidl_network::EmergencyMode emergencyMode) {
    (void)emergencyMode;
    if (auto r = GetResponse()) {
        aidl_network::EmergencyRegResult reg{};
        r->setEmergencyModeResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                    reg);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::triggerEmergencyNetworkScan(
        int32_t serial, const aidl_network::EmergencyNetworkScanTrigger& scanTrigger) {
    (void)scanTrigger;
    if (auto r = GetResponse()) {
        r->triggerEmergencyNetworkScanResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::cancelEmergencyNetworkScan(int32_t serial, bool resetScan) {
    (void)resetScan;
    if (auto r = GetResponse()) {
        r->cancelEmergencyNetworkScanResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::exitEmergencyMode(int32_t serial) {
    if (auto r = GetResponse()) {
        r->exitEmergencyModeResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isN1ModeEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isN1ModeEnabledResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                   false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setN1ModeEnabled(int32_t serial, bool enable) {
    (void)enable;
    if (auto r = GetResponse()) {
        r->setN1ModeEnabledResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNullCipherAndIntegrityEnabled(int32_t serial, bool enabled) {
    (void)enabled;
    if (auto r = GetResponse()) {
        r->setNullCipherAndIntegrityEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isNullCipherAndIntegrityEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isNullCipherAndIntegrityEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isCellularIdentifierTransparencyEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isCellularIdentifierTransparencyEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCellularIdentifierTransparencyEnabled(int32_t serial,
                                                                     bool enabled) {
    (void)enabled;
    if (auto r = GetResponse()) {
        r->setCellularIdentifierTransparencyEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool enabled) {
    (void)enabled;
    if (auto r = GetResponse()) {
        r->setSecurityAlgorithmsUpdatedEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isSecurityAlgorithmsUpdatedEnabled(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isSecurityAlgorithmsUpdatedEnabledResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatellitePlmn(
        int32_t serial, const std::vector<std::string>& carrierPlmnArray,
        const std::vector<std::string>& allSatellitePlmnArray) {
    (void)carrierPlmnArray;
    (void)allSatellitePlmnArray;
    if (auto r = GetResponse()) {
        r->setSatellitePlmnResponse(MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatelliteEnabledForCarrier(int32_t serial, bool satelliteEnabled) {
    (void)satelliteEnabled;
    if (auto r = GetResponse()) {
        r->setSatelliteEnabledForCarrierResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isSatelliteEnabledForCarrier(int32_t serial) {
    if (auto r = GetResponse()) {
        r->isSatelliteEnabledForCarrierResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatelliteNetworkInfo(
        int32_t serial, const aidl_network::SatelliteNetworkInfo& satelliteNetworkInfo) {
    (void)satelliteNetworkInfo;
    if (auto r = GetResponse()) {
        r->setSatelliteNetworkInfoResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::enablePrioritizedNetworkScan(
        int32_t serial, const aidl_network::PrioritizedNetworkScanRequest& scanRequest) {
    (void)scanRequest;
    if (auto r = GetResponse()) {
        r->enablePrioritizedNetworkScanResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::disablePrioritizedNetworkScan(int32_t serial) {
    if (auto r = GetResponse()) {
        r->disablePrioritizedNetworkScanResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSupportedNetworkAlertCategories(int32_t serial) {
    if (auto r = GetResponse()) {
        r->getSupportedNetworkAlertCategoriesResponse(
                MakeResponseInfo(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

}  // namespace m86::radio
