/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "m86-radio-bridge"

#include "RilBridge.h"
#include "M86ImsHal.h"
#include "sitril_compat_shim.h"

#include <aidl/android/hardware/radio/RadioConst.h>
#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <aidl/android/hardware/radio/config/MultipleEnabledProfilesMode.h>
#include <aidl/android/hardware/radio/config/SimPortInfo.h>
#include <aidl/android/hardware/radio/data/DataCallFailCause.h>
#include <aidl/android/hardware/radio/data/LinkAddress.h>
#include <aidl/android/hardware/radio/data/PdpProtocolType.h>
#include <aidl/android/hardware/radio/network/CellConnectionStatus.h>
#include <aidl/android/hardware/radio/network/PhoneRestrictedState.h>
#include <aidl/android/hardware/radio/network/SuppSvcNotification.h>
#include <aidl/android/hardware/radio/sim/AppStatus.h>
#include <aidl/android/hardware/radio/sim/PersoSubstate.h>
#include <aidl/android/hardware/radio/sim/PinState.h>
#include <aidl/android/hardware/radio/sim/SimRefreshResult.h>
#include <aidl/android/hardware/radio/voice/CdmaSignalInfoRecord.h>
#include <aidl/android/hardware/radio/voice/SrvccState.h>
#include <aidl/android/hardware/radio/voice/UssdModeType.h>

#include <android-base/properties.h>
#include <log/log.h>

#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <sstream>

namespace m86::radio {

using aidl::android::hardware::radio::RadioConst;
using aidl::android::hardware::radio::RadioTechnology;

namespace {

int HexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

aidl_data::PdpProtocolType ParsePdpProtocol(const char* proto) {
    if (!proto) return aidl_data::PdpProtocolType::IP;
    if (std::strcmp(proto, "IPV4V6") == 0) return aidl_data::PdpProtocolType::IPV4V6;
    if (std::strcmp(proto, "IPV6") == 0) return aidl_data::PdpProtocolType::IPV6;
    if (std::strcmp(proto, "PPP") == 0) return aidl_data::PdpProtocolType::PPP;
    if (std::strcmp(proto, "IP") == 0) return aidl_data::PdpProtocolType::IP;
    return aidl_data::PdpProtocolType::IP;
}

std::string FormatMccMnc(int32_t v, bool isMnc) {
    if (v == INT32_MAX || v < 0) return {};
    char buf[16];
    if (isMnc && v < 100) {
        std::snprintf(buf, sizeof(buf), "%02d", v);
    } else {
        std::snprintf(buf, sizeof(buf), "%03d", v);
    }
    return buf;
}

}  // namespace

std::vector<uint8_t> HexToBytes(const char* hex) {
    std::vector<uint8_t> out;
    if (!hex) return out;
    const size_t len = std::strlen(hex);
    out.reserve(len / 2);
    for (size_t i = 0; i + 1 < len; i += 2) {
        const int hi = HexNibble(hex[i]);
        const int lo = HexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string BytesToHex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    if (!data || len == 0) return out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

std::vector<std::string> SplitWhitespace(const char* s) {
    std::vector<std::string> res;
    if (!s || !*s) return res;
    std::istringstream iss(s);
    std::string tok;
    while (iss >> tok) {
        res.push_back(std::move(tok));
    }
    return res;
}

aidl_network::SignalStrength ConvertSignalStrength(const SitRilSignalStrength& src) {
    aidl_network::SignalStrength dst;

    dst.gsm.signalStrength = src.gw_signalStrength;
    dst.gsm.bitErrorRate = src.gw_bitErrorRate;
    dst.gsm.timingAdvance = RadioConst::VALUE_UNAVAILABLE;

    dst.cdma.dbm = src.cdma_dbm > 0 ? src.cdma_dbm : RadioConst::VALUE_UNAVAILABLE;
    dst.cdma.ecio = src.cdma_ecio > 0 ? src.cdma_ecio : RadioConst::VALUE_UNAVAILABLE;

    dst.evdo.dbm = src.evdo_dbm > 0 ? src.evdo_dbm : RadioConst::VALUE_UNAVAILABLE;
    dst.evdo.ecio = src.evdo_ecio > 0 ? src.evdo_ecio : RadioConst::VALUE_UNAVAILABLE;
    dst.evdo.signalNoiseRatio = src.evdo_snr > 0 ? src.evdo_snr : RadioConst::VALUE_UNAVAILABLE;

    // Matches libril_sitril.so 0xed40..0xeda0 normalization
    dst.lte.signalStrength = (src.lte_signalStrength == -1) ? 99 : src.lte_signalStrength;
    if (src.lte_rsrp == -1) {
        dst.lte.rsrp = RadioConst::VALUE_UNAVAILABLE;
    } else if (src.lte_rsrp < -1) {
        dst.lte.rsrp = -src.lte_rsrp;
    } else {
        dst.lte.rsrp = src.lte_rsrp;
    }
    if (src.lte_rsrq == -1) {
        dst.lte.rsrq = RadioConst::VALUE_UNAVAILABLE;
    } else if (src.lte_rsrq < -1) {
        dst.lte.rsrq = -src.lte_rsrq;
    } else {
        dst.lte.rsrq = src.lte_rsrq;
    }
    dst.lte.rssnr = src.lte_rssnr;
    dst.lte.cqi = (src.lte_cqi == -1) ? RadioConst::VALUE_UNAVAILABLE : src.lte_cqi;
    dst.lte.timingAdvance =
            (src.lte_timingAdvance == -1) ? RadioConst::VALUE_UNAVAILABLE : src.lte_timingAdvance;
    dst.lte.cqiTableIndex = RadioConst::VALUE_UNAVAILABLE;

    dst.tdscdma.signalStrength = RadioConst::VALUE_UNAVAILABLE;
    dst.tdscdma.bitErrorRate = RadioConst::VALUE_UNAVAILABLE;
    dst.tdscdma.rscp = (src.tdscdma_rscp == -1) ? RadioConst::VALUE_UNAVAILABLE : src.tdscdma_rscp;

    dst.wcdma.signalStrength = src.gw_signalStrength;
    dst.wcdma.bitErrorRate = src.gw_bitErrorRate;
    dst.wcdma.rscp = RadioConst::VALUE_UNAVAILABLE;
    dst.wcdma.ecno = RadioConst::VALUE_UNAVAILABLE;

    dst.nr.ssRsrp = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.ssRsrq = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.ssSinr = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.csiRsrp = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.csiRsrq = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.csiSinr = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.csiCqiTableIndex = RadioConst::VALUE_UNAVAILABLE;
    dst.nr.timingAdvance = RadioConst::VALUE_UNAVAILABLE;

    return dst;
}

std::vector<aidl_network::CellInfo> ConvertCellInfoList(const SitRilCellInfoV12* src,
                                                        size_t count) {
    std::vector<aidl_network::CellInfo> out;
    if (!src || count == 0) return out;
    out.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        const SitRilCellInfoV12& c = src[i];
        aidl_network::CellInfo item;
        item.registered = (c.registered != 0);
        item.connectionStatus = item.registered
                                        ? aidl_network::CellConnectionStatus::PRIMARY_SERVING
                                        : aidl_network::CellConnectionStatus::NONE;

        switch (c.cellInfoType) {
            case 1: {  // GSM
                aidl_network::CellInfoGsm g;
                g.cellIdentityGsm.mcc = FormatMccMnc(c.CellInfo.gsm.cellIdentityGsm.mcc, false);
                g.cellIdentityGsm.mnc = FormatMccMnc(c.CellInfo.gsm.cellIdentityGsm.mnc, true);
                g.cellIdentityGsm.lac = c.CellInfo.gsm.cellIdentityGsm.lac;
                g.cellIdentityGsm.cid = c.CellInfo.gsm.cellIdentityGsm.cid;
                g.cellIdentityGsm.arfcn = c.CellInfo.gsm.cellIdentityGsm.arfcn;
                g.cellIdentityGsm.bsic =
                        static_cast<int8_t>(c.CellInfo.gsm.cellIdentityGsm.bsic & 0xFF);
                g.signalStrengthGsm.signalStrength =
                        c.CellInfo.gsm.signalStrengthGsm.signalStrength;
                g.signalStrengthGsm.bitErrorRate = c.CellInfo.gsm.signalStrengthGsm.bitErrorRate;
                g.signalStrengthGsm.timingAdvance = c.CellInfo.gsm.signalStrengthGsm.timingAdvance;
                item.ratSpecificInfo = aidl_network::CellInfoRatSpecificInfo::make<
                        aidl_network::CellInfoRatSpecificInfo::gsm>(std::move(g));
                out.push_back(std::move(item));
                break;
            }
            case 3: {  // LTE
                aidl_network::CellInfoLte l;
                l.cellIdentityLte.mcc = FormatMccMnc(c.CellInfo.lte.cellIdentityLte.mcc, false);
                l.cellIdentityLte.mnc = FormatMccMnc(c.CellInfo.lte.cellIdentityLte.mnc, true);
                l.cellIdentityLte.ci = c.CellInfo.lte.cellIdentityLte.ci;
                l.cellIdentityLte.pci = c.CellInfo.lte.cellIdentityLte.pci;
                l.cellIdentityLte.tac = c.CellInfo.lte.cellIdentityLte.tac;
                l.cellIdentityLte.earfcn = c.CellInfo.lte.cellIdentityLte.earfcn;
                l.cellIdentityLte.bandwidth = RadioConst::VALUE_UNAVAILABLE;
                l.signalStrengthLte.signalStrength =
                        c.CellInfo.lte.signalStrengthLte.signalStrength;
                int32_t rsrp = c.CellInfo.lte.signalStrengthLte.rsrp;
                l.signalStrengthLte.rsrp =
                        (rsrp == -1) ? RadioConst::VALUE_UNAVAILABLE : (rsrp < -1 ? -rsrp : rsrp);
                int32_t rsrq = c.CellInfo.lte.signalStrengthLte.rsrq;
                l.signalStrengthLte.rsrq =
                        (rsrq == -1) ? RadioConst::VALUE_UNAVAILABLE : (rsrq < -1 ? -rsrq : rsrq);
                l.signalStrengthLte.rssnr = c.CellInfo.lte.signalStrengthLte.rssnr;
                l.signalStrengthLte.cqi = c.CellInfo.lte.signalStrengthLte.cqi;
                l.signalStrengthLte.timingAdvance = c.CellInfo.lte.signalStrengthLte.timingAdvance;
                l.signalStrengthLte.cqiTableIndex = RadioConst::VALUE_UNAVAILABLE;
                item.ratSpecificInfo = aidl_network::CellInfoRatSpecificInfo::make<
                        aidl_network::CellInfoRatSpecificInfo::lte>(std::move(l));
                out.push_back(std::move(item));
                break;
            }
            case 4: {  // WCDMA
                aidl_network::CellInfoWcdma w;
                w.cellIdentityWcdma.mcc =
                        FormatMccMnc(c.CellInfo.wcdma.cellIdentityWcdma.mcc, false);
                w.cellIdentityWcdma.mnc =
                        FormatMccMnc(c.CellInfo.wcdma.cellIdentityWcdma.mnc, true);
                w.cellIdentityWcdma.lac = c.CellInfo.wcdma.cellIdentityWcdma.lac;
                w.cellIdentityWcdma.cid = c.CellInfo.wcdma.cellIdentityWcdma.cid;
                w.cellIdentityWcdma.psc = c.CellInfo.wcdma.cellIdentityWcdma.psc;
                w.cellIdentityWcdma.uarfcn = c.CellInfo.wcdma.cellIdentityWcdma.uarfcn;
                w.signalStrengthWcdma.signalStrength = c.CellInfo.wcdma.signalStrength;
                w.signalStrengthWcdma.bitErrorRate = c.CellInfo.wcdma.bitErrorRate;
                w.signalStrengthWcdma.rscp = RadioConst::VALUE_UNAVAILABLE;
                w.signalStrengthWcdma.ecno = RadioConst::VALUE_UNAVAILABLE;
                item.ratSpecificInfo = aidl_network::CellInfoRatSpecificInfo::make<
                        aidl_network::CellInfoRatSpecificInfo::wcdma>(std::move(w));
                out.push_back(std::move(item));
                break;
            }
            case 5: {  // TD-SCDMA
                aidl_network::CellInfoTdscdma t;
                t.cellIdentityTdscdma.mcc =
                        FormatMccMnc(c.CellInfo.tdscdma.cellIdentityTdscdma.mcc, false);
                t.cellIdentityTdscdma.mnc =
                        FormatMccMnc(c.CellInfo.tdscdma.cellIdentityTdscdma.mnc, true);
                t.cellIdentityTdscdma.lac = c.CellInfo.tdscdma.cellIdentityTdscdma.lac;
                t.cellIdentityTdscdma.cid = c.CellInfo.tdscdma.cellIdentityTdscdma.cid;
                t.cellIdentityTdscdma.cpid = c.CellInfo.tdscdma.cellIdentityTdscdma.cpid;
                t.cellIdentityTdscdma.uarfcn = RadioConst::VALUE_UNAVAILABLE;
                t.signalStrengthTdscdma.signalStrength = RadioConst::VALUE_UNAVAILABLE;
                t.signalStrengthTdscdma.bitErrorRate = RadioConst::VALUE_UNAVAILABLE;
                t.signalStrengthTdscdma.rscp = c.CellInfo.tdscdma.rscp;
                item.ratSpecificInfo = aidl_network::CellInfoRatSpecificInfo::make<
                        aidl_network::CellInfoRatSpecificInfo::tdscdma>(std::move(t));
                out.push_back(std::move(item));
                break;
            }
            default:
                break;
        }
    }
    return out;
}

aidl_data::SetupDataCallResult ConvertDataCall(const SitRilDataCallResponseV11& src) {
    aidl_data::SetupDataCallResult dst;
    dst.cause = static_cast<aidl_data::DataCallFailCause>(src.status);
    dst.suggestedRetryTime = src.suggestedRetryTime;
    dst.cid = src.cid;
    dst.active = src.active;
    dst.type = ParsePdpProtocol(src.type);
    dst.ifname = SafeStr(src.ifname);

    for (const auto& addr : SplitWhitespace(src.addresses)) {
        aidl_data::LinkAddress la;
        la.address = addr;
        la.addressProperties = aidl_data::LinkAddress::ADDRESS_PROPERTY_NONE;
        la.deprecationTime = -1;
        la.expirationTime = -1;
        dst.addresses.push_back(std::move(la));
    }
    dst.dnses = SplitWhitespace(src.dnses);
    dst.gateways = SplitWhitespace(src.gateways);
    dst.pcscf = SplitWhitespace(src.pcscf);

    // Shannon 333 / libsitril.so brings up POINTOPOINT rmnet* interfaces with a
    // bare IPv4 address (interpreted by Android as /32) alongside a synthetic
    // off-link .1 gateway (e.g. 10.x.y.1). On Android 14+, netd adds routes
    // strictly inside per-interface table rmnetN where only the /32 local route
    // exists, causing ENETUNREACH (101) for 0.0.0.0/0 via 10.x.y.1.
    // Use unspecified on-link gateways ("0.0.0.0" / "::") on rmnet* links so
    // netd installs direct point-to-point default routes (dev rmnetN).
    if (src.status == 0 && dst.ifname.rfind("rmnet", 0) == 0 && !dst.addresses.empty()) {
        bool hasV4 = false;
        bool hasV6 = false;
        for (const auto& la : dst.addresses) {
            if (la.address.find(':') != std::string::npos) {
                hasV6 = true;
            } else if (!la.address.empty()) {
                hasV4 = true;
            }
        }
        std::vector<std::string> ptpGateways;
        if (hasV4) ptpGateways.emplace_back("0.0.0.0");
        if (hasV6) ptpGateways.emplace_back("::");
        if (!ptpGateways.empty()) {
            dst.gateways = std::move(ptpGateways);
        }
    }

    const int32_t mtu = src.mtu > 0 ? src.mtu : 1500;
    dst.mtuV4 = (dst.type == aidl_data::PdpProtocolType::IPV6) ? 0 : mtu;
    dst.mtuV6 = (dst.type == aidl_data::PdpProtocolType::IP) ? 0 : mtu;
    dst.handoverFailureMode = aidl_data::SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY;
    dst.pduSessionId = 0;
    return dst;
}

std::vector<aidl_data::SetupDataCallResult> ConvertDataCallList(const void* data, size_t datalen) {
    std::vector<aidl_data::SetupDataCallResult> out;
    if (!data || datalen < sizeof(SitRilDataCallResponseV11)) return out;
    const size_t count = datalen / sizeof(SitRilDataCallResponseV11);
    const auto* arr = static_cast<const SitRilDataCallResponseV11*>(data);
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        out.push_back(ConvertDataCall(arr[i]));
    }
    return out;
}

aidl_modem::RadioCapability ConvertRadioCapability(const SitRilRadioCapability& src) {
    aidl_modem::RadioCapability dst;
    dst.session = src.session;
    dst.phase = src.phase;
    dst.raf = src.rat;
    char uuid[65] {};
    std::memcpy(uuid, src.logicalModemUuid, 64);
    dst.logicalModemUuid = uuid;
    dst.status = src.status;
    return dst;
}

aidl_sim::CardStatus ConvertCardStatus(const SitRilCardStatusV6& src, int slotId) {
    aidl_sim::CardStatus dst;
    dst.cardState = src.card_state;
    dst.universalPinState = static_cast<aidl_sim::PinState>(src.universal_pin_state);
    dst.gsmUmtsSubscriptionAppIndex = src.gsm_umts_subscription_app_index;
    dst.cdmaSubscriptionAppIndex = src.cdma_subscription_app_index;
    dst.imsSubscriptionAppIndex = src.ims_subscription_app_index;
    dst.slotMap.physicalSlotId = slotId;
    dst.slotMap.portId = 0;
    dst.atr = RilBridge::Instance().GetCachedSlotAtr(slotId);
    dst.iccid = RilBridge::Instance().GetSlotIccid(slotId);

    const int n = (src.num_applications >= 0 && src.num_applications <= kSitRilCardMaxApps)
                          ? src.num_applications
                          : 0;
    dst.applications.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const SitRilAppStatus& a = src.applications[i];
        aidl_sim::AppStatus app;
        app.appType = a.app_type;
        app.appState = a.app_state;
        app.persoSubstate = static_cast<aidl_sim::PersoSubstate>(a.perso_substate);
        app.aidPtr = SafeStr(a.aid_ptr);
        app.appLabelPtr = SafeStr(a.app_label_ptr);
        app.pin1Replaced = (a.pin1_replaced != 0);
        app.pin1 = static_cast<aidl_sim::PinState>(a.pin1);
        app.pin2 = static_cast<aidl_sim::PinState>(a.pin2);
        dst.applications.push_back(std::move(app));
    }
    return dst;
}

const SitRilEnv RilBridge::kRilEnv = {
    .OnRequestComplete = &RilBridge::OnRequestCompleteStatic,
    .OnUnsolicitedResponse = &RilBridge::OnUnsolicitedResponseStatic,
    .RequestTimedCallback = &RilBridge::RequestTimedCallbackStatic,
    .OnRequestAck = &RilBridge::OnRequestAckStatic,
};

RilBridge& RilBridge::Instance() {
    static RilBridge inst;
    return inst;
}

RilBridge::RilBridge() {
    timerThread_ = std::thread(&RilBridge::TimerLoop, this);
}

RilBridge::~RilBridge() {
    {
        std::lock_guard<std::mutex> lk(timerMu_);
        timerStop_ = true;
    }
    timerCv_.notify_all();
    if (timerThread_.joinable()) {
        timerThread_.join();
    }
}

bool RilBridge::Init(const char* libPath) {
    if (funcs_ != nullptr) return true;

    ALOGI("Loading vendor RIL library: %s", libPath);
    dlHandle_ = dlopen(libPath, RTLD_NOW);
    if (!dlHandle_) {
        ALOGE("dlopen(%s) failed: %s", libPath, dlerror());
        return false;
    }

    auto initFn = reinterpret_cast<SitRilInitFn>(dlsym(dlHandle_, "RIL_Init"));
    if (!initFn) {
        ALOGE("dlsym(RIL_Init) failed: %s", dlerror());
        dlclose(dlHandle_);
        dlHandle_ = nullptr;
        return false;
    }

    char arg0[] = "m86-radio";
    char* argv[] = {arg0, nullptr};
    const SitRilRadioFunctions* f = initFn(&kRilEnv, 1, argv);
    if (!f || !f->onRequest || !f->onStateRequest) {
        ALOGE("RIL_Init returned invalid RIL_RadioFunctions (ptr=%p)", f);
        return false;
    }

    funcs_ = f;
    const char* ver = f->getVersion ? f->getVersion() : "(unknown)";
    ALOGI("libsitril.so initialized: RIL_VERSION=%d, version='%s'", f->version,
          ver ? ver : "(null)");
    ResetWbAmr();
    return true;
}

void RilBridge::SendRequest(int slotId, int rilRequest, void* data, size_t datalen, int32_t serial,
                            CompletionFn completion, AckFn ack) {
    if (slotId < 0 || slotId >= kNumSlots) {
        if (completion) {
            completion(MakeResponseInfo(serial, RadioError::INVALID_ARGUMENTS), nullptr, 0);
        }
        return;
    }
    if (!funcs_ || !funcs_->onRequest) {
        if (completion) {
            completion(MakeResponseInfo(serial, RadioError::RADIO_NOT_AVAILABLE), nullptr, 0);
        }
        return;
    }

    auto req = std::make_unique<PendingRequest>();
    req->slotId = slotId;
    req->rilRequest = rilRequest;
    req->serial = serial;
    req->completion = std::move(completion);
    req->ack = std::move(ack);
    RIL_Token tok = req.get();

    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        pending_.emplace(tok, std::move(req));
    }

    funcs_->onRequest(rilRequest, data, datalen, tok, static_cast<RIL_SOCKET_ID>(slotId));
}

void RilBridge::SendSimpleIntRequest(int slotId, int rilRequest, int32_t value, int32_t serial,
                                     CompletionFn completion, AckFn ack) {
    int32_t arg = value;
    SendRequest(slotId, rilRequest, &arg, sizeof(arg), serial, std::move(completion),
                std::move(ack));
}

SitRilRadioState RilBridge::QueryRadioState(int slotId) const {
    if (!funcs_ || !funcs_->onStateRequest || slotId < 0 || slotId >= kNumSlots) {
        return SIT_RADIO_STATE_UNAVAILABLE;
    }
    return funcs_->onStateRequest(static_cast<RIL_SOCKET_ID>(slotId));
}

void RilBridge::ResetWbAmr() {
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        wbAmrSlot_ = -1;
        for (int i = 0; i < kNumSlots; ++i) {
            slotDataRoaming_[i] = false;
        }
    }
    android::base::SetProperty("vendor.audio.voice_call_wb", "0");
}

void RilBridge::SetWbAmrForSlot(int slotId, bool wideband) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    bool shouldUpdate = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (wideband) {
            wbAmrSlot_ = slotId;
            shouldUpdate = true;
        } else if (wbAmrSlot_ == slotId || wbAmrSlot_ == -1) {
            wbAmrSlot_ = -1;
            shouldUpdate = true;
        }
    }
    if (shouldUpdate) {
        android::base::SetProperty("vendor.audio.voice_call_wb", wideband ? "1" : "0");
    }
}

void RilBridge::ClearWbAmrForSlot(int slotId, bool force) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    if (!force && M86ImsHal::Instance()->HasActiveCalls(slotId)) {
        // Active VoLTE calls are invisible to CS GET_CURRENT_CALLS; keep WB-AMR intact.
        return;
    }
    bool shouldClear = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (wbAmrSlot_ == slotId) {
            wbAmrSlot_ = -1;
            shouldClear = true;
        }
    }
    if (shouldClear) {
        android::base::SetProperty("vendor.audio.voice_call_wb", "0");
    }
}

bool RilBridge::IsWbAmrActiveForSlot(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return false;
    std::lock_guard<std::mutex> lk(cacheMu_);
    return wbAmrSlot_ == slotId;
}

void RilBridge::SetSlotDataRoaming(int slotId, bool roaming) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    slotDataRoaming_[slotId] = roaming;
}

bool RilBridge::IsSlotDataRoaming(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return false;
    std::lock_guard<std::mutex> lk(cacheMu_);
    return slotDataRoaming_[slotId];
}

void RilBridge::SetCachedPlmn(int slotId, const std::string& plmn) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    cachedPlmn_[slotId] = plmn;
}

std::string RilBridge::GetCachedPlmn(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return {};
    std::lock_guard<std::mutex> lk(cacheMu_);
    return cachedPlmn_[slotId];
}

std::string RilBridge::GetSimOperatorNumeric(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return {};

    auto isValidNumeric = [](const std::string& s) {
        if (s.size() < 5 || s.size() > 6) return false;
        for (unsigned char c : s) {
            if (!std::isdigit(c)) return false;
        }
        return true;
    };

    const std::string csv = android::base::GetProperty("gsm.sim.operator.numeric", "");
    size_t start = 0;
    int idx = 0;
    while (start <= csv.size()) {
        size_t comma = csv.find(',', start);
        if (comma == std::string::npos) comma = csv.size();
        if (idx == slotId) {
            std::string tok = csv.substr(start, comma - start);
            if (isValidNumeric(tok)) {
                return tok;
            }
            break;
        }
        if (comma == csv.size()) break;
        start = comma + 1;
        ++idx;
    }

    std::string fallback = GetCachedPlmn(slotId);
    return isValidNumeric(fallback) ? fallback : std::string();
}

void RilBridge::SetCachedSmsc(int slotId, const std::string& smsc) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    cachedSmsc_[slotId] = smsc;
}

std::string RilBridge::GetCachedSmsc(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return {};
    std::lock_guard<std::mutex> lk(cacheMu_);
    return cachedSmsc_[slotId];
}

void RilBridge::SetPreferredDataSlot(int slotId) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    preferredDataSlot_ = slotId;
}

int RilBridge::GetPreferredDataSlot() const {
    std::lock_guard<std::mutex> lk(cacheMu_);
    return preferredDataSlot_;
}

void RilBridge::SetRequestedNetType(int slotId, int32_t legacyType) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    requestedNetType_[slotId] = legacyType;
}

int32_t RilBridge::GetRequestedNetType(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return 9;
    std::lock_guard<std::mutex> lk(cacheMu_);
    return requestedNetType_[slotId];
}

void RilBridge::NoteDsApplied(int slotId, int32_t dsArg) {
    std::lock_guard<std::mutex> lk(cacheMu_);
    lastDsSlot_ = slotId;
    lastDsArg_ = dsArg;
    // DoSetDSNetworkType resets m_allowData=-1 inside libsitril.so
    lastAllowDataSlot_ = -1;
}

bool RilBridge::NeedsDsUpdate(int slotId, int32_t dsArg) const {
    std::lock_guard<std::mutex> lk(cacheMu_);
    return lastDsSlot_ != slotId || lastDsArg_ != dsArg;
}

void RilBridge::NotePrefNetTypeApplied(int slotId, int32_t netType) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(cacheMu_);
    lastAppliedNetType_[slotId] = netType;
}

bool RilBridge::NeedsPrefNetTypeUpdate(int slotId, int32_t netType) const {
    if (slotId < 0 || slotId >= kNumSlots) return true;
    std::lock_guard<std::mutex> lk(cacheMu_);
    return lastAppliedNetType_[slotId] != netType;
}

void RilBridge::NoteAllowDataApplied(int slotId) {
    std::lock_guard<std::mutex> lk(cacheMu_);
    lastAllowDataSlot_ = slotId;
}

bool RilBridge::NeedsAllowDataUpdate(int slotId) const {
    std::lock_guard<std::mutex> lk(cacheMu_);
    return lastAllowDataSlot_ != slotId;
}

void RilBridge::ClearDsAppliedForSlot(int slotId) {
    std::lock_guard<std::mutex> lk(cacheMu_);
    if (slotId >= 0 && slotId < kNumSlots) {
        lastAppliedNetType_[slotId] = -1;
    }
    if (lastDsSlot_ == slotId) {
        lastDsSlot_ = -1;
        lastDsArg_ = -1;
    }
    if (lastAllowDataSlot_ == slotId) {
        lastAllowDataSlot_ = -1;
    }
}

int32_t RilBridge::LegacyNetTypeToDsArg(int32_t legacyType) {
    // Verified in libsitril.so ProtocolNetworkBuilder::BuildSetDSNetworkType (0xb3d54):
    //   arg == 9 -> RCM 0x0716 payload 1 (4G LTE main slot)
    //   arg == 0 -> RCM 0x0716 payload 0 (3G WCDMA main slot)
    //   other    -> RCM 0x0716 payload 2 (2G GSM)
    switch (legacyType) {
        case 8:
        case 9:
        case 10:
        case 11:
        case 12:
        case 15:
        case 17:
        case 19:
        case 20:
        case 22:
            return 9;
        case 0:
        case 2:
        case 3:
        case 4:
        case 6:
        case 7:
        case 13:
        case 14:
        case 16:
        case 18:
        case 21:
            return 0;
        default:
            return 1;
    }
}

void RilBridge::SetConfigIndication(std::shared_ptr<aidl_config::IRadioConfigIndication> ind) {
    std::lock_guard<std::mutex> lk(indMu_);
    configInd_ = std::move(ind);
}

void RilBridge::SetModemIndication(int slotId,
                                   std::shared_ptr<aidl_modem::IRadioModemIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    {
        std::lock_guard<std::mutex> lk(indMu_);
        modemInd_[slotId] = ind;
    }
    if (ind) {
        ind->rilConnected(RadioIndicationType::UNSOLICITED);
        const SitRilRadioState st = QueryRadioState(slotId);
        ind->radioStateChanged(RadioIndicationType::UNSOLICITED,
                               static_cast<aidl_modem::RadioState>(st));
    }
}

void RilBridge::SetSimIndication(int slotId, std::shared_ptr<aidl_sim::IRadioSimIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(indMu_);
    simInd_[slotId] = std::move(ind);
}

void RilBridge::SetNetworkIndication(int slotId,
                                     std::shared_ptr<aidl_network::IRadioNetworkIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(indMu_);
    networkInd_[slotId] = std::move(ind);
}

void RilBridge::SetDataIndication(int slotId,
                                  std::shared_ptr<aidl_data::IRadioDataIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(indMu_);
    dataInd_[slotId] = std::move(ind);
}

void RilBridge::SetMessagingIndication(
        int slotId, std::shared_ptr<aidl_messaging::IRadioMessagingIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(indMu_);
    messagingInd_[slotId] = std::move(ind);
}

void RilBridge::SetVoiceIndication(int slotId,
                                   std::shared_ptr<aidl_voice::IRadioVoiceIndication> ind) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::lock_guard<std::mutex> lk(indMu_);
    voiceInd_[slotId] = std::move(ind);
}

namespace {

std::string NormalizeValidIccid(const std::string& raw) {
    if (raw.size() < 10 || raw.size() > 24) return {};
    std::string out;
    out.reserve(raw.size());
    bool anyNonFiller = false;
    for (unsigned char c : raw) {
        if (!std::isxdigit(c)) return {};
        char lc = static_cast<char>(std::tolower(c));
        if (lc != 'f' && lc != '0') anyNonFiller = true;
        out.push_back(lc);
    }
    while (!out.empty() && out.back() == 'f') {
        out.pop_back();
    }
    if (!anyNonFiller || out.size() < 10) return {};
    return out;
}

std::string ReadPropIccid(int slotId) {
    if (slotId == 0) return NormalizeValidIccid(android::base::GetProperty("ril.iccid.sim1", ""));
    if (slotId == 1) return NormalizeValidIccid(android::base::GetProperty("ril.iccid.sim2", ""));
    return {};
}

void IccidRefreshTimerCb(void* param) {
    const int slotId = static_cast<int>(reinterpret_cast<intptr_t>(param));
    const std::string prop = ReadPropIccid(slotId);
    if (!prop.empty()) {
        RilBridge::Instance().UpdateCachedSlotIccid(slotId, prop);
    }
}

}  // namespace

void RilBridge::UpdateCachedCardState(int slotId, int32_t cardState) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    bool changed = false;
    bool simNotPresent = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (cachedCardState_[slotId] != cardState) {
            cachedCardState_[slotId] = cardState;
            changed = true;
        }
        if (cardState == aidl_sim::CardStatus::STATE_PRESENT) {
            if (cachedIccid_[slotId].empty()) {
                const std::string prop = ReadPropIccid(slotId);
                if (!prop.empty()) {
                    cachedIccid_[slotId] = prop;
                    changed = true;
                }
            }
        } else {
            simNotPresent = true;
            if (!cachedIccid_[slotId].empty() || !cachedAtr_[slotId].empty()) {
                cachedIccid_[slotId].clear();
                cachedAtr_[slotId].clear();
                changed = true;
            }
            cachedPlmn_[slotId].clear();
            cachedSmsc_[slotId].clear();
        }
    }
    if (simNotPresent) {
        sitril_shim_clear_initial_attach_apn(slotId);
    }
    if (changed) {
        NotifySimSlotsStatusChanged();
    }
}

int32_t RilBridge::GetCachedCardState(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return 0;
    std::lock_guard<std::mutex> lk(cacheMu_);
    return cachedCardState_[slotId];
}

void RilBridge::SetCachedSlotAttr(int slotId, const std::string& atr) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (cachedAtr_[slotId] != atr) {
            cachedAtr_[slotId] = atr;
            changed = true;
        }
    }
    if (changed) {
        NotifySimSlotsStatusChanged();
    }
}

std::string RilBridge::GetCachedSlotAtr(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return {};
    std::lock_guard<std::mutex> lk(cacheMu_);
    return cachedAtr_[slotId];
}

void RilBridge::UpdateCachedSlotIccid(int slotId, const std::string& iccid) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    const std::string norm = NormalizeValidIccid(iccid);
    if (norm.empty()) return;

    bool changed = false;
    bool simSwapped = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (cachedCardState_[slotId] != aidl_sim::CardStatus::STATE_PRESENT) {
            return;
        }
        if (cachedIccid_[slotId] != norm) {
            if (!cachedIccid_[slotId].empty()) {
                cachedPlmn_[slotId].clear();
                cachedSmsc_[slotId].clear();
                simSwapped = true;
            }
            cachedIccid_[slotId] = norm;
            changed = true;
        }
    }
    if (simSwapped) {
        sitril_shim_clear_initial_attach_apn(slotId);
    }
    if (changed) {
        ALOGI("slot%d ICCID populated (len=%zu); notifying slot & SIM status change", slotId + 1,
              norm.size());
        NotifySimSlotsStatusChanged();
        NotifySimStatusChanged(slotId);
    }
}

std::string RilBridge::GetSlotIccid(int slotId) const {
    if (slotId < 0 || slotId >= kNumSlots) return {};
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (cachedCardState_[slotId] != aidl_sim::CardStatus::STATE_PRESENT) {
            return {};
        }
        if (!cachedIccid_[slotId].empty()) {
            return cachedIccid_[slotId];
        }
    }
    return ReadPropIccid(slotId);
}

std::vector<aidl_config::SimSlotStatus> RilBridge::BuildSimSlotStatuses() const {
    std::vector<aidl_config::SimSlotStatus> statuses;
    statuses.reserve(kNumSlots);
    for (int slot = 0; slot < kNumSlots; ++slot) {
        aidl_config::SimSlotStatus st;
        st.cardState = GetCachedCardState(slot);
        st.atr = GetCachedSlotAtr(slot);
        st.eid = "";
        st.supportedMepMode = aidl_config::MultipleEnabledProfilesMode::NONE;

        aidl_config::SimPortInfo port;
        port.iccId = GetSlotIccid(slot);
        port.logicalSlotId = slot;
        port.portActive = true;
        st.portInfo.push_back(std::move(port));
        statuses.push_back(std::move(st));
    }
    return statuses;
}

void RilBridge::NotifySimSlotsStatusChanged() {
    std::shared_ptr<aidl_config::IRadioConfigIndication> ind;
    {
        std::lock_guard<std::mutex> lk(indMu_);
        ind = configInd_;
    }
    if (ind) {
        ind->simSlotsStatusChanged(RadioIndicationType::UNSOLICITED, BuildSimSlotStatuses());
    }
}

void RilBridge::NotifySimStatusChanged(int slotId) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    std::shared_ptr<aidl_sim::IRadioSimIndication> ind;
    {
        std::lock_guard<std::mutex> lk(indMu_);
        ind = simInd_[slotId];
    }
    if (ind) {
        ind->simStatusChanged(RadioIndicationType::UNSOLICITED);
    }
}

void RilBridge::ScheduleIccidRefresh(int slotId, int delayMs) {
    if (slotId < 0 || slotId >= kNumSlots) return;
    struct timeval tv{};
    tv.tv_sec = delayMs / 1000;
    tv.tv_usec = (delayMs % 1000) * 1000;
    ScheduleTimedCallback(&IccidRefreshTimerCb,
                          reinterpret_cast<void*>(static_cast<intptr_t>(slotId)), &tv);
}

void RilBridge::OnRequestCompleteStatic(RIL_Token t, SitRilErrno e, void* response,
                                        size_t responselen) {
    Instance().HandleRequestComplete(t, e, response, responselen);
}

void RilBridge::OnUnsolicitedResponseStatic(int unsolResponse, const void* data, size_t datalen,
                                            RIL_SOCKET_ID socketId) {
    Instance().HandleUnsolicited(unsolResponse, data, datalen, static_cast<int>(socketId));
}

void RilBridge::RequestTimedCallbackStatic(RIL_TimedCallback callback, void* param,
                                           const struct timeval* relativeTime) {
    Instance().ScheduleTimedCallback(callback, param, relativeTime);
}

void RilBridge::OnRequestAckStatic(RIL_Token t) {
    Instance().HandleRequestAck(t);
}

void RilBridge::HandleRequestComplete(RIL_Token t, SitRilErrno e, void* response,
                                      size_t responselen) {
    std::unique_ptr<PendingRequest> req;
    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        auto it = pending_.find(t);
        if (it == pending_.end()) {
            ALOGW("OnRequestComplete for unknown token %p", t);
            return;
        }
        req = std::move(it->second);
        pending_.erase(it);
    }
    if (req->completion) {
        req->completion(MakeResponseInfo(req->serial, ToRadioError(e)), response, responselen);
    }
}

void RilBridge::HandleRequestAck(RIL_Token t) {
    AckFn ack;
    int32_t serial = 0;
    {
        std::lock_guard<std::mutex> lk(pendingMu_);
        auto it = pending_.find(t);
        if (it == pending_.end()) return;
        ack = it->second->ack;
        serial = it->second->serial;
    }
    if (ack) ack(serial);
}

void RilBridge::ScheduleTimedCallback(RIL_TimedCallback cb, void* param,
                                      const struct timeval* relativeTime) {
    if (!cb) return;
    auto when = std::chrono::steady_clock::now();
    if (relativeTime) {
        when += std::chrono::seconds(relativeTime->tv_sec) +
                std::chrono::microseconds(relativeTime->tv_usec);
    }
    {
        std::lock_guard<std::mutex> lk(timerMu_);
        timerQueue_.push(TimedTask{when, ++timerSeq_, cb, param});
    }
    timerCv_.notify_one();
}

void RilBridge::TimerLoop() {
    while (true) {
        TimedTask task{};
        {
            std::unique_lock<std::mutex> lk(timerMu_);
            timerCv_.wait(lk, [this] { return timerStop_ || !timerQueue_.empty(); });
            if (timerStop_) return;
            auto now = std::chrono::steady_clock::now();
            if (timerQueue_.top().when > now) {
                timerCv_.wait_until(lk, timerQueue_.top().when);
                continue;
            }
            task = timerQueue_.top();
            timerQueue_.pop();
        }
        if (task.cb) {
            task.cb(task.param);
        }
    }
}

void RilBridge::HandleUnsolicited(int unsolResponse, const void* data, size_t datalen, int slotId) {
    if (slotId < 0 || slotId >= kNumSlots) slotId = 0;

    // Samsung SIT WB-AMR notification (AudioService::OnWBAMRReportNtf -> unsol 6004)
    if (unsolResponse == SIT_UNSOL_WB_AMR_REPORT_IND) {
        int32_t wb = 0;
        if (data && datalen >= sizeof(int32_t)) {
            std::memcpy(&wb, data, sizeof(wb));
        }
        ALOGI("slot%d WB-AMR report: %d (%s)", slotId + 1, wb, wb ? "WB 16kHz" : "NB 8kHz");
        SetWbAmrForSlot(slotId, wb != 0);
        M86ImsHal::Instance()->OnWbAmrChanged(slotId, wb != 0);
        return;
    }

    std::shared_ptr<aidl_modem::IRadioModemIndication> modemInd;
    std::shared_ptr<aidl_sim::IRadioSimIndication> simInd;
    std::shared_ptr<aidl_network::IRadioNetworkIndication> netInd;
    std::shared_ptr<aidl_data::IRadioDataIndication> dataInd;
    std::shared_ptr<aidl_messaging::IRadioMessagingIndication> msgInd;
    std::shared_ptr<aidl_voice::IRadioVoiceIndication> voiceInd;
    {
        std::lock_guard<std::mutex> lk(indMu_);
        modemInd = modemInd_[slotId];
        simInd = simInd_[slotId];
        netInd = networkInd_[slotId];
        dataInd = dataInd_[slotId];
        msgInd = messagingInd_[slotId];
        voiceInd = voiceInd_[slotId];
    }

    constexpr auto kUnsol = RadioIndicationType::UNSOLICITED;

    switch (unsolResponse) {
        // ---- Modem ----
        case SIT_UNSOL_RESPONSE_RADIO_STATE_CHANGED: {
            const SitRilRadioState st = QueryRadioState(slotId);
            if (st != SIT_RADIO_STATE_ON) {
                ClearWbAmrForSlot(slotId, /*force=*/true);
                SetSlotDataRoaming(slotId, false);
                ClearDsAppliedForSlot(slotId);
            }
            M86ImsHal::Instance()->OnRadioStateChanged(slotId, st);
            if (modemInd) {
                modemInd->radioStateChanged(kUnsol, static_cast<aidl_modem::RadioState>(st));
            }
            if (st == SIT_RADIO_STATE_ON) {
                ReconcilePreferredDataModemOnRadioOn(slotId);
            }
            break;
        }
        case SIT_UNSOL_RIL_CONNECTED:
            if (modemInd) modemInd->rilConnected(kUnsol);
            break;
        case SIT_UNSOL_RADIO_CAPABILITY:
            if (modemInd && data && datalen >= sizeof(SitRilRadioCapability)) {
                SitRilRadioCapability rc{};
                std::memcpy(&rc, data, sizeof(rc));
                modemInd->radioCapabilityIndication(kUnsol, ConvertRadioCapability(rc));
            }
            break;

        // ---- SIM ----
        case SIT_UNSOL_RESPONSE_SIM_STATUS_CHANGED:
            if (simInd) simInd->simStatusChanged(kUnsol);
            break;
        case SIT_UNSOL_SIM_REFRESH:
            if (simInd && data && datalen >= sizeof(SitRilSimRefreshResponseV7)) {
                const auto* r = static_cast<const SitRilSimRefreshResponseV7*>(data);
                aidl_sim::SimRefreshResult res;
                res.type = r->result;
                res.efId = r->ef_id;
                res.aid = SafeStr(r->aid);
                simInd->simRefresh(kUnsol, res);
            }
            break;
        case SIT_UNSOL_STK_SESSION_END:
            if (simInd) simInd->stkSessionEnd(kUnsol);
            break;
        case SIT_UNSOL_STK_PROACTIVE_COMMAND:
            if (simInd && data) {
                simInd->stkProactiveCommand(kUnsol, SafeStr(static_cast<const char*>(data)));
            }
            break;
        case SIT_UNSOL_STK_EVENT_NOTIFY:
            if (simInd && data) {
                simInd->stkEventNotify(kUnsol, SafeStr(static_cast<const char*>(data)));
            }
            break;
        case SIT_UNSOL_UICC_SUBSCRIPTION_STATUS_CHANGED:
            if (simInd && data && datalen >= sizeof(int32_t)) {
                int32_t act = 0;
                std::memcpy(&act, data, sizeof(act));
                simInd->subscriptionStatusChanged(kUnsol, act != 0);
            }
            break;

        // ---- Network ----
        case SIT_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED:
            if (netInd) netInd->networkStateChanged(kUnsol);
            break;
        case SIT_UNSOL_SIGNAL_STRENGTH:
            if (netInd && data && datalen >= sizeof(SitRilSignalStrength)) {
                SitRilSignalStrength ss{};
                std::memcpy(&ss, data, sizeof(ss));
                netInd->currentSignalStrength(kUnsol, ConvertSignalStrength(ss));
            }
            break;
        case SIT_UNSOL_NITZ_TIME_RECEIVED:
            if (netInd && data) {
                struct timespec ts{};
                clock_gettime(CLOCK_BOOTTIME, &ts);
                const int64_t nowMs = static_cast<int64_t>(ts.tv_sec) * 1000LL +
                                      static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
                netInd->nitzTimeReceived(kUnsol, SafeStr(static_cast<const char*>(data)), nowMs, 0);
            }
            break;
        case SIT_UNSOL_VOICE_RADIO_TECH_CHANGED:
            if (netInd && data && datalen >= sizeof(int32_t)) {
                int32_t rat = 0;
                std::memcpy(&rat, data, sizeof(rat));
                netInd->voiceRadioTechChanged(kUnsol, static_cast<RadioTechnology>(rat));
            }
            break;
        case SIT_UNSOL_CELL_INFO_LIST:
            if (netInd && data && datalen >= sizeof(SitRilCellInfoV12)) {
                netInd->cellInfoList(
                        kUnsol,
                        ConvertCellInfoList(static_cast<const SitRilCellInfoV12*>(data),
                                            datalen / sizeof(SitRilCellInfoV12)));
            }
            break;
        case SIT_UNSOL_RESTRICTED_STATE_CHANGED:
            if (netInd && data && datalen >= sizeof(int32_t)) {
                int32_t st = 0;
                std::memcpy(&st, data, sizeof(st));
                netInd->restrictedStateChanged(
                        kUnsol, static_cast<aidl_network::PhoneRestrictedState>(st));
            }
            break;
        case SIT_UNSOL_SUPP_SVC_NOTIFICATION:
            if (netInd && data && datalen >= sizeof(SitRilSuppSvcNotification)) {
                const auto* ssn = static_cast<const SitRilSuppSvcNotification*>(data);
                aidl_network::SuppSvcNotification out;
                out.isMT = (ssn->notificationType != 0);
                out.code = ssn->code;
                out.index = ssn->index;
                out.type = ssn->type;
                out.number = SafeStr(ssn->number);
                netInd->suppSvcNotify(kUnsol, out);
            }
            break;
        case SIT_UNSOL_RESPONSE_IMS_NETWORK_STATE_CHANGED:
            if (netInd) netInd->imsNetworkStateChanged(kUnsol);
            break;

        // ---- Data ----
        case SIT_UNSOL_DATA_CALL_LIST_CHANGED:
            if (dataInd) {
                dataInd->dataCallListChanged(kUnsol, ConvertDataCallList(data, datalen));
            }
            break;

        // ---- Messaging ----
        case SIT_UNSOL_RESPONSE_NEW_SMS:
            if (msgInd && data) {
                msgInd->newSms(kUnsol, HexToBytes(static_cast<const char*>(data)));
            }
            break;
        case SIT_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT:
            if (msgInd && data) {
                msgInd->newSmsStatusReport(kUnsol, HexToBytes(static_cast<const char*>(data)));
            }
            break;
        case SIT_UNSOL_RESPONSE_NEW_SMS_ON_SIM:
            if (msgInd && data && datalen >= sizeof(int32_t)) {
                int32_t idx = 0;
                std::memcpy(&idx, data, sizeof(idx));
                msgInd->newSmsOnSim(kUnsol, idx);
            }
            break;
        case SIT_UNSOL_NEW_BROADCAST_SMS:
            if (msgInd && data && datalen > 0) {
                const auto* p = static_cast<const uint8_t*>(data);
                msgInd->newBroadcastSms(kUnsol, std::vector<uint8_t>(p, p + datalen));
            }
            break;
        case SIT_UNSOL_SIM_SMS_STORAGE_FULL:
            if (msgInd) msgInd->simSmsStorageFull(kUnsol);
            break;

        // ---- Voice ----
        case SIT_UNSOL_RESPONSE_CALL_STATE_CHANGED:
            if (voiceInd) voiceInd->callStateChanged(kUnsol);
            break;
        case SIT_UNSOL_CALL_RING:
            if (voiceInd) {
                aidl_voice::CdmaSignalInfoRecord rec{};
                voiceInd->callRing(kUnsol, true /* isGsm */, rec);
            }
            break;
        case SIT_UNSOL_RINGBACK_TONE:
            if (voiceInd && data && datalen >= sizeof(int32_t)) {
                int32_t start = 0;
                std::memcpy(&start, data, sizeof(start));
                voiceInd->indicateRingbackTone(kUnsol, start != 0);
            }
            break;
        case SIT_UNSOL_RESEND_INCALL_MUTE:
            if (voiceInd) voiceInd->resendIncallMute(kUnsol);
            break;
        case SIT_UNSOL_ON_USSD:
            if (voiceInd && data && datalen >= sizeof(char*)) {
                const auto* strs = static_cast<const char* const*>(data);
                const size_t n = datalen / sizeof(char*);
                int mode = (n >= 1 && strs[0]) ? std::atoi(strs[0]) : 0;
                std::string msg = (n >= 2) ? SafeStr(strs[1]) : std::string();
                voiceInd->onUssd(kUnsol, static_cast<aidl_voice::UssdModeType>(mode), msg);
            }
            break;
        case SIT_UNSOL_SRVCC_STATE_NOTIFY:
            if (data && datalen >= sizeof(int32_t)) {
                int32_t st = 0;
                std::memcpy(&st, data, sizeof(st));
                // Do NOT forward 1039 to M86ImsHal: libsitril.so ImsService::OnImsSetSrvccInfo
                // already delivers RILC_UNSOL_IMS_SRVCC_HO (3003) with full state fidelity
                // (preserving CANCELED=3, whereas 1039 collapses 3 -> 2).
                if (voiceInd) {
                    voiceInd->srvccStateNotify(kUnsol, static_cast<aidl_voice::SrvccState>(st));
                }
            }
            break;
        case SIT_UNSOL_STK_CALL_SETUP:
            if (voiceInd && data && datalen >= sizeof(int32_t)) {
                int32_t timeout = 0;
                std::memcpy(&timeout, data, sizeof(timeout));
                voiceInd->stkCallSetup(kUnsol, timeout);
            }
            break;
        case SIT_UNSOL_STK_CC_ALPHA_NOTIFY:
            if (voiceInd && data) {
                voiceInd->stkCallControlAlphaNotify(kUnsol,
                                                    SafeStr(static_cast<const char*>(data)));
            }
            break;
        case SIT_UNSOL_ENTER_EMERGENCY_CALLBACK_MODE:
            if (voiceInd) voiceInd->enterEmergencyCallbackMode(kUnsol);
            break;
        case SIT_UNSOL_EXIT_EMERGENCY_CALLBACK_MODE:
            if (voiceInd) voiceInd->exitEmergencyCallbackMode(kUnsol);
            break;
        default:
            ALOGV("slot%d unhandled unsolicited event %d (len=%zu)", slotId + 1, unsolResponse,
                  datalen);
            break;
    }
}

void RilBridge::FinishPreferredDataModemApply(std::function<void(RadioResponseInfo)> onDone,
                                              RadioResponseInfo info) {
    if (onDone) {
        onDone(info);
    }

    PendingDataModemApply next{};
    bool hasNext = false;
    bool doReconcile = false;
    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        applyPreferredDataInFlight_ = false;
        if (!pendingDataModemApplies_.empty()) {
            next = std::move(pendingDataModemApplies_.front());
            pendingDataModemApplies_.pop_front();
            hasNext = true;
        } else if (pendingDataModemReconcile_) {
            pendingDataModemReconcile_ = false;
            doReconcile = true;
        }
    }

    if (hasNext) {
        ApplyPreferredDataModem(next.targetSlot, next.serial, std::move(next.onDone));
    } else if (doReconcile) {
        ReconcilePreferredDataModemOnRadioOn(-1);
    }
}

void RilBridge::ApplyPreferredDataModem(int targetSlot, int32_t serial,
                                        std::function<void(RadioResponseInfo)> onDone) {
    if (targetSlot < 0 || targetSlot >= kNumSlots) {
        if (onDone) {
            onDone(MakeResponseInfo(serial, RadioError::INVALID_ARGUMENTS));
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lk(cacheMu_);
        if (applyPreferredDataInFlight_) {
            if (onDone) {
                pendingDataModemApplies_.push_back(
                        PendingDataModemApply{targetSlot, serial, std::move(onDone)});
                ALOGI("ApplyPreferredDataModem: queueing slot%d (serial=%d) behind in-flight switch",
                      targetSlot + 1, serial);
            } else {
                pendingDataModemReconcile_ = true;
                ALOGI("ApplyPreferredDataModem: coalescing slot%d reconcile behind in-flight switch",
                      targetSlot + 1);
            }
            return;
        }
        applyPreferredDataInFlight_ = true;
    }

    const int otherSlot = (targetSlot == 0) ? 1 : 0;
    const int32_t mainNetType = GetRequestedNetType(targetSlot);
    const int32_t dsArg = LegacyNetTypeToDsArg(mainNetType);
    const bool otherIsOn = (QueryRadioState(otherSlot) == SIT_RADIO_STATE_ON);
    const bool needDemote = otherIsOn && NeedsPrefNetTypeUpdate(otherSlot, 1 /* GSM_ONLY */);
    const bool needDs = NeedsDsUpdate(targetSlot, dsArg);
    const bool needMainPref = needDs || NeedsPrefNetTypeUpdate(targetSlot, mainNetType);
    const bool needAllowData = needDs || NeedsAllowDataUpdate(targetSlot);

    if (!needDemote && !needDs && !needMainPref && !needAllowData) {
        ALOGI("ApplyPreferredDataModem: slot%d already active (dsArg=%d, mainNetType=%d); no-op",
              targetSlot + 1, dsArg, mainNetType);
        FinishPreferredDataModemApply(std::move(onDone), MakeResponseInfo(serial, RadioError::NONE));
        return;
    }

    ALOGI("ApplyPreferredDataModem: switching Shannon 333 4G main stack to slot%d "
          "(demote=%d, ds=%d, pref=%d, allow=%d, dsArg=%d, mainNetType=%d)",
          targetSlot + 1, needDemote ? 1 : 0, needDs ? 1 : 0, needMainPref ? 1 : 0,
          needAllowData ? 1 : 0, dsArg, mainNetType);

    auto runStep4 = [targetSlot, otherSlot, needAllowData, serial, onDone]() {
        if (!needAllowData) {
            RilBridge::Instance().FinishPreferredDataModemApply(
                    onDone, MakeResponseInfo(serial, RadioError::NONE));
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                otherSlot, SIT_REQ_ALLOW_DATA, 0, serial,
                [targetSlot, serial, onDone](RadioResponseInfo /*ignored*/, void*, size_t) {
                    RilBridge::Instance().SendSimpleIntRequest(
                            targetSlot, SIT_REQ_ALLOW_DATA, 1, serial,
                            [targetSlot, onDone](RadioResponseInfo info, void*, size_t) {
                                ALOGI("slot%d SIT_REQ_ALLOW_DATA(1) -> err=%d", targetSlot + 1,
                                      static_cast<int>(info.error));
                                if (info.error == RadioError::NONE) {
                                    RilBridge::Instance().NoteAllowDataApplied(targetSlot);
                                }
                                RilBridge::Instance().FinishPreferredDataModemApply(onDone, info);
                            });
                });
    };

    auto runStep3 = [targetSlot, mainNetType, needMainPref, serial, runStep4]() {
        if (!needMainPref) {
            runStep4();
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                targetSlot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, mainNetType, serial,
                [targetSlot, mainNetType, runStep4](RadioResponseInfo prefInfo, void*, size_t) {
                    ALOGI("slot%d SIT_REQ_SET_PREFERRED_NETWORK_TYPE(%d) -> err=%d",
                          targetSlot + 1, mainNetType, static_cast<int>(prefInfo.error));
                    if (prefInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NotePrefNetTypeApplied(targetSlot, mainNetType);
                    }
                    runStep4();
                });
    };

    auto runStep2 = [targetSlot, dsArg, needDs, serial, runStep3]() {
        if (!needDs) {
            runStep3();
            return;
        }
        RilBridge::Instance().SendSimpleIntRequest(
                targetSlot, SIT_REQ_SET_DS_NETWORK_TYPE, dsArg, serial,
                [targetSlot, dsArg, runStep3](RadioResponseInfo dsInfo, void*, size_t) {
                    ALOGI("slot%d SIT_REQ_SET_DS_NETWORK_TYPE(%d) -> err=%d", targetSlot + 1,
                          dsArg, static_cast<int>(dsInfo.error));
                    if (dsInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NoteDsApplied(targetSlot, dsArg);
                    }
                    runStep3();
                });
    };

    if (needDemote) {
        SendSimpleIntRequest(
                otherSlot, SIT_REQ_SET_PREFERRED_NETWORK_TYPE, 1 /* GSM_ONLY */, serial,
                [otherSlot, runStep2](RadioResponseInfo otherInfo, void*, size_t) {
                    ALOGI("slot%d demote SIT_REQ_SET_PREFERRED_NETWORK_TYPE(1/GSM_ONLY) -> err=%d",
                          otherSlot + 1, static_cast<int>(otherInfo.error));
                    if (otherInfo.error == RadioError::NONE) {
                        RilBridge::Instance().NotePrefNetTypeApplied(otherSlot, 1 /* GSM_ONLY */);
                    }
                    runStep2();
                });
    } else {
        runStep2();
    }
}

void RilBridge::ReconcilePreferredDataModemOnRadioOn(int slotId) {
    (void)slotId;
    const int targetSlot = GetPreferredDataSlot();
    if (targetSlot < 0 || targetSlot >= kNumSlots) {
        return;
    }
    if (QueryRadioState(targetSlot) != SIT_RADIO_STATE_ON) {
        return;
    }
    ApplyPreferredDataModem(targetSlot, 0 /* serial */);
}

}  // namespace m86::radio
