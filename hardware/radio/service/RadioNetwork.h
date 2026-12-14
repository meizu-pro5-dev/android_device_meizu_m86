/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "RilBridge.h"

#include <aidl/android/hardware/radio/network/BnRadioNetwork.h>

#include <mutex>
#include <string>

namespace m86::radio {

class RadioNetwork : public aidl_network::BnRadioNetwork {
  public:
    explicit RadioNetwork(int slotId) : slotId_(slotId) {}

    ::ndk::ScopedAStatus getAllowedNetworkTypesBitmap(int32_t serial) override;
    ::ndk::ScopedAStatus getAvailableBandModes(int32_t serial) override;
    ::ndk::ScopedAStatus getAvailableNetworks(int32_t serial) override;
    ::ndk::ScopedAStatus getBarringInfo(int32_t serial) override;
    ::ndk::ScopedAStatus getCdmaRoamingPreference(int32_t serial) override;
    ::ndk::ScopedAStatus getCellInfoList(int32_t serial) override;
    ::ndk::ScopedAStatus getDataRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus getImsRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus getNetworkSelectionMode(int32_t serial) override;
    ::ndk::ScopedAStatus getOperator(int32_t serial) override;
    ::ndk::ScopedAStatus getSignalStrength(int32_t serial) override;
    ::ndk::ScopedAStatus getSystemSelectionChannels(int32_t serial) override;
    ::ndk::ScopedAStatus getVoiceRadioTechnology(int32_t serial) override;
    ::ndk::ScopedAStatus getVoiceRegistrationState(int32_t serial) override;
    ::ndk::ScopedAStatus isNrDualConnectivityEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus responseAcknowledgement() override;
    ::ndk::ScopedAStatus setAllowedNetworkTypesBitmap(int32_t serial,
                                                      int32_t networkTypeBitmap) override;
    ::ndk::ScopedAStatus setBandMode(int32_t serial, aidl_network::RadioBandMode mode) override;
    ::ndk::ScopedAStatus setBarringPassword(int32_t serial, const std::string& facility,
                                            const std::string& oldPassword,
                                            const std::string& newPassword) override;
    ::ndk::ScopedAStatus setCdmaRoamingPreference(int32_t serial,
                                                  aidl_network::CdmaRoamingType type) override;
    ::ndk::ScopedAStatus setCellInfoListRate(int32_t serial, int32_t rate) override;
    ::ndk::ScopedAStatus setIndicationFilter(int32_t serial, int32_t indicationFilter) override;
    ::ndk::ScopedAStatus setLinkCapacityReportingCriteria(
            int32_t serial, int32_t hysteresisMs, int32_t hysteresisDlKbps,
            int32_t hysteresisUlKbps, const std::vector<int32_t>& thresholdsDownlinkKbps,
            const std::vector<int32_t>& thresholdsUplinkKbps,
            aidl::android::hardware::radio::AccessNetwork accessNetwork) override;
    ::ndk::ScopedAStatus setLocationUpdates(int32_t serial, bool enable) override;
    ::ndk::ScopedAStatus setNetworkSelectionModeAutomatic(int32_t serial) override;
    ::ndk::ScopedAStatus setNetworkSelectionModeManual(
            int32_t serial, const std::string& operatorNumeric,
            aidl::android::hardware::radio::AccessNetwork ran) override;
    ::ndk::ScopedAStatus setNrDualConnectivityState(
            int32_t serial, aidl_network::NrDualConnectivityState nrSt) override;
    ::ndk::ScopedAStatus setResponseFunctions(
            const std::shared_ptr<aidl_network::IRadioNetworkResponse>& radioNetworkResponse,
            const std::shared_ptr<aidl_network::IRadioNetworkIndication>& radioNetworkIndication)
            override;
    ::ndk::ScopedAStatus setSignalStrengthReportingCriteria(
            int32_t serial,
            const std::vector<aidl_network::SignalThresholdInfo>& signalThresholdInfos) override;
    ::ndk::ScopedAStatus setSuppServiceNotifications(int32_t serial, bool enable) override;
    ::ndk::ScopedAStatus setSystemSelectionChannels(
            int32_t serial, bool specifyChannels,
            const std::vector<aidl_network::RadioAccessSpecifier>& specifiers) override;
    ::ndk::ScopedAStatus startNetworkScan(int32_t serial,
                                          const aidl_network::NetworkScanRequest& request) override;
    ::ndk::ScopedAStatus stopNetworkScan(int32_t serial) override;
    ::ndk::ScopedAStatus supplyNetworkDepersonalization(int32_t serial,
                                                        const std::string& netPin) override;
    ::ndk::ScopedAStatus setUsageSetting(int32_t serial,
                                         aidl_network::UsageSetting usageSetting) override;
    ::ndk::ScopedAStatus getUsageSetting(int32_t serial) override;
    ::ndk::ScopedAStatus setEmergencyMode(int32_t serial,
                                          aidl_network::EmergencyMode emergencyMode) override;
    ::ndk::ScopedAStatus triggerEmergencyNetworkScan(
            int32_t serial, const aidl_network::EmergencyNetworkScanTrigger& scanTrigger) override;
    ::ndk::ScopedAStatus cancelEmergencyNetworkScan(int32_t serial, bool resetScan) override;
    ::ndk::ScopedAStatus exitEmergencyMode(int32_t serial) override;
    ::ndk::ScopedAStatus isN1ModeEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus setN1ModeEnabled(int32_t serial, bool enable) override;
    ::ndk::ScopedAStatus setNullCipherAndIntegrityEnabled(int32_t serial, bool enabled) override;
    ::ndk::ScopedAStatus isNullCipherAndIntegrityEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus isCellularIdentifierTransparencyEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus setCellularIdentifierTransparencyEnabled(int32_t serial,
                                                                  bool enabled) override;
    ::ndk::ScopedAStatus setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool enabled) override;
    ::ndk::ScopedAStatus isSecurityAlgorithmsUpdatedEnabled(int32_t serial) override;
    ::ndk::ScopedAStatus setSatellitePlmn(
            int32_t serial, const std::vector<std::string>& carrierPlmnArray,
            const std::vector<std::string>& allSatellitePlmnArray) override;
    ::ndk::ScopedAStatus setSatelliteEnabledForCarrier(int32_t serial,
                                                       bool satelliteEnabled) override;
    ::ndk::ScopedAStatus isSatelliteEnabledForCarrier(int32_t serial) override;
    ::ndk::ScopedAStatus setSatelliteNetworkInfo(
            int32_t serial, const aidl_network::SatelliteNetworkInfo& satelliteNetworkInfo) override;
    ::ndk::ScopedAStatus enablePrioritizedNetworkScan(
            int32_t serial,
            const aidl_network::PrioritizedNetworkScanRequest& scanRequest) override;
    ::ndk::ScopedAStatus disablePrioritizedNetworkScan(int32_t serial) override;
    ::ndk::ScopedAStatus getSupportedNetworkAlertCategories(int32_t serial) override;

  private:
    std::shared_ptr<aidl_network::IRadioNetworkResponse> GetResponse() const;
    AckFn MakeAck() const;

    void UpdateCachedOperator(const std::string& longName, const std::string& shortName,
                              const std::string& numeric);
    void GetCachedOperator(std::string* longName, std::string* shortName,
                           std::string* numeric) const;
    aidl_network::RegStateResult ParseRegStateStrings(const char* const* strs, size_t n,
                                                      bool isData) const;

    const int slotId_;
    mutable std::mutex mu_;
    std::shared_ptr<aidl_network::IRadioNetworkResponse> resp_;
    std::string cachedLongName_;
    std::string cachedShortName_;
    std::string cachedNumeric_;
    aidl_network::UsageSetting usageSetting_ = aidl_network::UsageSetting::VOICE_CENTRIC;
};

}  // namespace m86::radio
