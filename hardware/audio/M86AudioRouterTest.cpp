/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "M86AudioRouter.h"
#include "vendor_ext/M86VendorParamCodec.h"

namespace aidl::android::hardware::audio::core::m86 {
namespace {

class MockMixerBackend final : public MixerBackend {
  public:
    bool isOpen() const override { return opened; }
    bool open(int /*card*/) override {
        if (failOpen) return false;
        opened = true;
        return true;
    }
    void close() override { opened = false; }

    bool setInt(const char* name, int value) override {
        writes.emplace_back(name, std::to_string(value));
        if (failControls.count(name) > 0) return false;
        ints[name] = value;
        return true;
    }

    bool setInt2(const char* name, int val0, int val1) override {
        writes.emplace_back(name, std::to_string(val0) + "," + std::to_string(val1));
        if (failControls.count(name) > 0) return false;
        int2s[name] = {val0, val1};
        return true;
    }

    bool setEnum(const char* name, const char* value) override {
        writes.emplace_back(name, value);
        if (failControls.count(name) > 0) return false;
        enums[name] = value;
        return true;
    }

    bool setBytes(const char* name, const uint8_t* data, size_t size) override {
        writes.emplace_back(name, "bytes:" + std::to_string(size));
        if (failControls.count(name) > 0) return false;
        bytes[name] = std::vector<uint8_t>(data, data + size);
        return true;
    }

    bool getInt(const char* name, int* outValue) override {
        auto it = readableInts.find(name);
        if (it == readableInts.end()) return false;
        *outValue = it->second;
        return true;
    }

    bool opened = false;
    bool failOpen = false;
    std::set<std::string> failControls;
    std::map<std::string, int> ints;
    std::map<std::string, std::pair<int, int>> int2s;
    std::map<std::string, std::string> enums;
    std::map<std::string, std::vector<uint8_t>> bytes;
    std::map<std::string, int> readableInts;
    std::vector<std::pair<std::string, std::string>> writes;
};

class MockPropertyStore final : public PropertyStore {
  public:
    std::string get(const char* key, const std::string& defaultValue) const override {
        auto it = props.find(key);
        return it != props.end() ? it->second : defaultValue;
    }

    bool getBool(const char* key, bool defaultValue) const override {
        auto it = props.find(key);
        if (it == props.end()) return defaultValue;
        return it->second == "1" || it->second == "true";
    }

    bool set(const char* key, const std::string& value) override {
        props[key] = value;
        return true;
    }

    std::map<std::string, std::string> props;
};

struct RouterHarness {
    MockMixerBackend* mixer = nullptr;
    MockPropertyStore* props = nullptr;
    std::unique_ptr<M86AudioRouter> router;

    RouterHarness() {
        auto m = std::make_unique<MockMixerBackend>();
        auto p = std::make_unique<MockPropertyStore>();
        mixer = m.get();
        props = p.get();
        router = std::make_unique<M86AudioRouter>(std::move(m), std::move(p));
    }
};

// -----------------------------------------------------------------------------
// Pure Routing & PCM Mapping Tests
// -----------------------------------------------------------------------------

TEST(M86RoutingTest, OutputRoutePrecedence) {
    EXPECT_EQ(resolveOutputRouteFromKinds({}, false), OutputRoute::SPEAKER);
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::SPEAKER}, true), OutputRoute::SPEAKER);
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::EARPIECE}, true), OutputRoute::EARPIECE);
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::WIRED_HEADPHONE}, false),
              OutputRoute::HEADPHONE_WM8998);
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::WIRED_HEADPHONE}, true),
              OutputRoute::HEADPHONE_HIFI);
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::SPEAKER, AudioDeviceKind::WIRED_HEADSET},
                                          true),
              OutputRoute::HEADPHONE_HIFI);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::HEADPHONE_HIFI), 1);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::HEADPHONE_WM8998), 0);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::SPEAKER), 0);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::EARPIECE), 0);
}

TEST(M86RoutingTest, InputRoutePrecedenceAndPdmClassification) {
    EXPECT_EQ(resolveInputRouteFromKinds({}), InputRoute::MAIN_MIC);
    EXPECT_EQ(resolveInputRouteFromKinds({AudioDeviceKind::BUILTIN_MIC}), InputRoute::MAIN_MIC);
    EXPECT_EQ(resolveInputRouteFromKinds({AudioDeviceKind::BACK_MIC}), InputRoute::BACK_MIC);
    EXPECT_EQ(resolveInputRouteFromKinds({AudioDeviceKind::BUILTIN_MIC, AudioDeviceKind::BACK_MIC}),
              InputRoute::BACK_MIC);
    EXPECT_EQ(resolveInputRouteFromKinds({AudioDeviceKind::BACK_MIC, AudioDeviceKind::HEADSET_MIC}),
              InputRoute::HEADSET_MIC);

    EXPECT_TRUE(isPdmInputRoute(InputRoute::MAIN_MIC));
    EXPECT_TRUE(isPdmInputRoute(InputRoute::BACK_MIC));
    EXPECT_FALSE(isPdmInputRoute(InputRoute::HEADSET_MIC));
    EXPECT_FALSE(isPdmInputRoute(InputRoute::NONE));
}

// -----------------------------------------------------------------------------
// Hi-Fi Gain Safety, Impedance, & Hardware Volume Tests (NO EN50332)
// -----------------------------------------------------------------------------

TEST(M86HifiSafetyTest, EffectiveImpedanceOffset) {
    EXPECT_EQ(computeEffectiveImpedanceOhms(-5), -1);
    EXPECT_EQ(computeEffectiveImpedanceOhms(0), -1);
    EXPECT_EQ(computeEffectiveImpedanceOhms(10), 1);
    EXPECT_EQ(computeEffectiveImpedanceOhms(35), 1);
    EXPECT_EQ(computeEffectiveImpedanceOhms(51), 16);
    EXPECT_EQ(computeEffectiveImpedanceOhms(67), 32);
    EXPECT_EQ(computeEffectiveImpedanceOhms(100), 65);
    EXPECT_EQ(computeEffectiveImpedanceOhms(335), 300);
}

TEST(M86HifiSafetyTest, UnknownImpedanceFailsSafeNeverHighGain) {
    for (int raw : {-1, 0}) {
        auto dAuto = computeHifiGainDecision(HifiGainMode::AUTO, raw);
        EXPECT_FALSE(dAuto.highGain);
        EXPECT_EQ(dAuto.ceilingVolume, 243);
        EXPECT_EQ(dAuto.effectiveImpedanceOhms, -1);
        EXPECT_FALSE(dAuto.clampedLowGain);

        auto dLow = computeHifiGainDecision(HifiGainMode::LOW, raw);
        EXPECT_FALSE(dLow.highGain);
        EXPECT_EQ(dLow.ceilingVolume, 243);
        EXPECT_EQ(dLow.effectiveImpedanceOhms, -1);

        auto dHigh = computeHifiGainDecision(HifiGainMode::HIGH, raw);
        EXPECT_FALSE(dHigh.highGain);
        EXPECT_EQ(dHigh.ceilingVolume, 243);
        EXPECT_EQ(dHigh.effectiveImpedanceOhms, -1);
        EXPECT_TRUE(dHigh.clampedLowGain);

        auto dLine = computeHifiGainDecision(HifiGainMode::LINEOUT, raw);
        EXPECT_FALSE(dLine.highGain);
        EXPECT_EQ(dLine.ceilingVolume, 255);
        EXPECT_EQ(dLine.effectiveImpedanceOhms, -1);
    }
}

TEST(M86HifiSafetyTest, AutoLowHighLineOutImpedanceMatrixNoEn50332) {
    // AUTO mode thresholds (eff = raw - 35): <=7, 8..12, 13..64, >=65
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::AUTO, 42).ceilingVolume, 243);  // eff=7
    EXPECT_FALSE(computeHifiGainDecision(HifiGainMode::AUTO, 42).highGain);
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::AUTO, 43).ceilingVolume, 249);  // eff=8
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::AUTO, 47).ceilingVolume, 249);  // eff=12
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::AUTO, 48).ceilingVolume, 255);  // eff=13
    EXPECT_FALSE(computeHifiGainDecision(HifiGainMode::AUTO, 99).highGain);         // eff=64
    EXPECT_TRUE(computeHifiGainDecision(HifiGainMode::AUTO, 100).highGain);         // eff=65
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::AUTO, 335).ceilingVolume, 255); // eff=300 (no EN50332)

    // LOW mode never engages High Gain even at 600 ohm
    auto low600 = computeHifiGainDecision(HifiGainMode::LOW, 635);
    EXPECT_FALSE(low600.highGain);
    EXPECT_EQ(low600.ceilingVolume, 255);

    // HIGH mode mandatory <20 ohm IEM safety clamp
    auto high16 = computeHifiGainDecision(HifiGainMode::HIGH, 51);  // eff=16
    EXPECT_FALSE(high16.highGain);
    EXPECT_EQ(high16.ceilingVolume, 255);
    EXPECT_TRUE(high16.clampedLowGain);

    auto high19 = computeHifiGainDecision(HifiGainMode::HIGH, 54);  // eff=19
    EXPECT_FALSE(high19.highGain);
    EXPECT_TRUE(high19.clampedLowGain);

    auto high20 = computeHifiGainDecision(HifiGainMode::HIGH, 55);  // eff=20
    EXPECT_TRUE(high20.highGain);
    EXPECT_EQ(high20.ceilingVolume, 243);
    EXPECT_FALSE(high20.clampedLowGain);

    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::HIGH, 67).ceilingVolume, 247);  // eff=32 (-4 dB)
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::HIGH, 75).ceilingVolume, 251);  // eff=40 (-2 dB)
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::HIGH, 85).ceilingVolume, 253);  // eff=50 (-1 dB)
    EXPECT_EQ(computeHifiGainDecision(HifiGainMode::HIGH, 95).ceilingVolume, 255);  // eff=60 (0 dB)

    // LINEOUT mode: 0 dB fixed ceiling; High Gain iff eff >= 50
    auto line49 = computeHifiGainDecision(HifiGainMode::LINEOUT, 84);  // eff=49
    EXPECT_FALSE(line49.highGain);
    EXPECT_EQ(line49.ceilingVolume, 255);
    auto line50 = computeHifiGainDecision(HifiGainMode::LINEOUT, 85);  // eff=50
    EXPECT_TRUE(line50.highGain);
    EXPECT_EQ(line50.ceilingVolume, 255);
}

TEST(M86HifiSafetyTest, DirectHardwareVolumeMapping) {
    // Mute always maps to 0, even in Line Out
    EXPECT_EQ(computeHifiHardwareVolume(255, 0.0f, false), 0);
    EXPECT_EQ(computeHifiHardwareVolume(255, 0.0f, true), 0);
    EXPECT_EQ(computeHifiHardwareVolume(255, -0.5f, false), 0);
    EXPECT_EQ(computeHifiHardwareVolume(255, std::numeric_limits<float>::quiet_NaN(), true), 0);

    // Line Out holds 255 (0 dB) for any positive linear volume
    EXPECT_EQ(computeHifiHardwareVolume(243, 0.25f, true), 255);
    EXPECT_EQ(computeHifiHardwareVolume(255, 1.0f, true), 255);

    // Normal mode applies 0.5 dB/step attenuation beneath ceilingVolume
    EXPECT_EQ(computeHifiHardwareVolume(255, 1.0f, false), 255);
    EXPECT_EQ(computeHifiHardwareVolume(255, 0.5f, false), 243);   // -6 dB = 12 steps
    EXPECT_EQ(computeHifiHardwareVolume(255, 0.1f, false), 215);   // -20 dB = 40 steps
    EXPECT_EQ(computeHifiHardwareVolume(243, 1.0f, false), 243);
    EXPECT_EQ(computeHifiHardwareVolume(243, 0.5f, false), 231);

    // WM8998 HPOUT Digital Volume for direct_pcm when Hi-Fi is OFF
    EXPECT_EQ(computeWm8998DigitalVolume(0.0f), 0);
    EXPECT_EQ(computeWm8998DigitalVolume(1.0f), 128);
    EXPECT_EQ(computeWm8998DigitalVolume(0.5f), 116);
}

// -----------------------------------------------------------------------------
// M86AudioRouter Stateful & Kcontrol Contract Tests
// -----------------------------------------------------------------------------

TEST(M86RouterStateTest, BootSequenceCleanAndResetsLineOut) {
    RouterHarness h;
    h.props->props[M86AudioRouter::kPropHifiEnabled] = "1";
    h.props->props[M86AudioRouter::kPropHifiGain] = "lineout";
    h.props->props[M86AudioRouter::kPropHifiFilter] = "custom";

    ASSERT_TRUE(h.router->init());
    EXPECT_TRUE(h.router->isHifiEnabled());
    // Persisted lineout MUST auto-reset to auto on boot.
    EXPECT_EQ(h.router->getHifiGainMode(), HifiGainMode::AUTO);
    EXPECT_EQ(h.props->props[M86AudioRouter::kPropHifiGain], "auto");
    EXPECT_EQ(h.router->getHifiFilterMode(), HifiFilterMode::CUSTOM);

    EXPECT_EQ(h.mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(h.mixer->enums["Headphone Path"], "WM8998");
    EXPECT_EQ(h.mixer->enums["HiFi Gain"], "Low Gain");
    EXPECT_EQ(h.mixer->enums["HiFi Filter"], "Meizu Custom FIR");
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(243, 243));
    EXPECT_EQ(h.mixer->ints["IN2 Volume"], 31);
    EXPECT_EQ(h.mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(h.mixer->enums["AIF1TX2 Input 1"], "None");

    // Verify NO redundant HiFi Left/Right Volume or floating IN1L writes occurred.
    EXPECT_EQ(h.mixer->ints.count("HiFi Left Volume"), 0u);
    EXPECT_EQ(h.mixer->ints.count("HiFi Right Volume"), 0u);
    EXPECT_EQ(h.mixer->ints.count("IN1L Volume"), 0u);
    EXPECT_EQ(h.mixer->enums.count("IN1L Mux"), 0u);
}

TEST(M86RouterStateTest, BuiltinPdmMicsAndEs705Rollback) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());

    // Normal MAIN_MIC activation
    ASSERT_TRUE(h.router->enableInputRoute(InputRoute::MAIN_MIC));
    EXPECT_EQ(h.router->activeInputRoute(), InputRoute::MAIN_MIC);
    EXPECT_EQ(h.mixer->ints["Headset Mic Switch"], 0);
    EXPECT_EQ(h.mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(h.mixer->enums["AIF1TX2 Input 1"], "None");
    EXPECT_EQ(h.mixer->ints["Main Mic Switch"], 1);
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "Board Mic");

    // MAIN_MIC -> BACK_MIC avoids redundant SPI ES705 Route writes
    const size_t writesBefore = h.mixer->writes.size();
    ASSERT_TRUE(h.router->enableInputRoute(InputRoute::BACK_MIC));
    EXPECT_EQ(h.router->activeInputRoute(), InputRoute::BACK_MIC);
    EXPECT_EQ(h.mixer->writes.size(), writesBefore);

    // Disable restores DHWPT and powers off MICBIAS2
    h.router->disableInputRoute();
    EXPECT_EQ(h.router->activeInputRoute(), InputRoute::NONE);
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(h.mixer->ints["Main Mic Switch"], 0);

    // Fault injection: ES705 Route failure must fail enableInputRoute() and roll back cleanly
    h.mixer->failControls.insert("ES705 Route");
    EXPECT_FALSE(h.router->enableInputRoute(InputRoute::MAIN_MIC));
    EXPECT_EQ(h.router->activeInputRoute(), InputRoute::NONE);
    EXPECT_EQ(h.mixer->ints["Main Mic Switch"], 0);
}

TEST(M86RouterStateTest, HeadsetMicAndSimultaneousPlaybackOrthogonality) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());

    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER));
    ASSERT_TRUE(h.router->enableInputRoute(InputRoute::HEADSET_MIC));
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(h.mixer->enums["IN2 Mux"], "B");
    EXPECT_EQ(h.mixer->ints["IN2 Volume"], 31);
    EXPECT_EQ(h.mixer->ints["IN2 Digital Volume"], 128);
    EXPECT_EQ(h.mixer->ints["IN2 HPF Switch"], 1);
    EXPECT_EQ(h.mixer->enums["AIF1TX1 Input 1"], "IN2L");
    EXPECT_EQ(h.mixer->enums["AIF1TX2 Input 1"], "IN2L");
    EXPECT_EQ(h.mixer->ints["Headset Mic Switch"], 1);

    // Disabling capture must not disturb active Speaker playback
    h.router->disableInputRoute();
    EXPECT_EQ(h.router->activeOutputRoute(), OutputRoute::SPEAKER);
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 1);
    EXPECT_EQ(h.mixer->ints["Headset Mic Switch"], 0);
    EXPECT_EQ(h.mixer->enums["AIF1TX1 Input 1"], "None");
}

TEST(M86RouterStateTest, SpeakerSafeDspChainAndFallbackAndEarpieceDownmix) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());

    // Speaker full WM8998 DSP chain: LHPF1 -> EQ3 -> DRC1L -> AIF3TX1 (net gain <= 0 dB)
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(h.mixer->enums["LHPF1 Mode"], "High-pass");
    ASSERT_EQ(h.mixer->bytes["LHPF1 Coefficients"].size(), 2u);
    EXPECT_EQ(h.mixer->bytes["LHPF1 Coefficients"][0], 0xF0);
    EXPECT_EQ(h.mixer->bytes["LHPF1 Coefficients"][1], 0x4A);
    EXPECT_EQ(h.mixer->ints["LHPF1 Input 1 Volume"], 26);
    EXPECT_EQ(h.mixer->ints["LHPF1 Input 2 Volume"], 26);
    EXPECT_EQ(h.mixer->enums["EQ3 Input"], "LHPF1");
    EXPECT_LE(h.mixer->ints["EQ3 B1 Volume"], 12);
    EXPECT_LE(h.mixer->ints["EQ3 B2 Volume"], 12);
    EXPECT_LE(h.mixer->ints["EQ3 B3 Volume"], 12);
    EXPECT_EQ(h.mixer->ints["EQ3 B4 Volume"], 5);  // -7 dB notch
    EXPECT_LE(h.mixer->ints["EQ3 B5 Volume"], 12);
    ASSERT_EQ(h.mixer->bytes["DRC1"].size(), 10u);
    EXPECT_EQ(h.mixer->enums["DRC1L Input"], "EQ3");
    EXPECT_EQ(h.mixer->enums["AIF3TX1 Input 1"], "DRC1L");
    EXPECT_EQ(h.mixer->enums["Amp Input"], "Left");
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 1);

    h.router->disableOutputRoute();
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 0);
    EXPECT_EQ(h.mixer->enums["DRC1L Input"], "None");
    EXPECT_EQ(h.mixer->enums["EQ3 Input"], "None");
    EXPECT_EQ(h.mixer->enums["LHPF1 Input 1"], "None");

    // Fallback: if DRC1 bytes control fails, cleanly falls back to direct -6 dB mono sum
    h.mixer->failControls.insert("DRC1");
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(h.mixer->enums["AIF3TX1 Input 1"], "AIF1RX1");
    EXPECT_EQ(h.mixer->enums["AIF3TX1 Input 2"], "AIF1RX2");
    EXPECT_EQ(h.mixer->ints["AIF3TX1 Input 1 Volume"], 26);
    EXPECT_EQ(h.mixer->ints["AIF3TX1 Input 2 Volume"], 26);
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 1);

    // Earpiece uses -6 dB stereo-to-mono downmix
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::EARPIECE));
    EXPECT_EQ(h.mixer->ints["EPOUT Input 1 Volume"], 26);
    EXPECT_EQ(h.mixer->ints["EPOUT Input 2 Volume"], 26);
    EXPECT_EQ(h.mixer->ints["EPOUT Digital Volume"], 128);
    EXPECT_EQ(h.mixer->ints["Earpiece Switch"], 1);
}

TEST(M86RouterStateTest, HifiImpedanceLineOutAutoResetDirectVolumeAndFilter) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());

    // 1. Unknown impedance + HIGH request -> fail-SAFE Low Gain -6 dB
    h.router->setHifiGainMode(HifiGainMode::HIGH);
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(h.router->getHeadphoneImpedanceOhms(), -1);
    EXPECT_FALSE(h.router->isHifiEffectiveHighGain());
    EXPECT_EQ(h.mixer->enums["HiFi Gain"], "Low Gain");
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(243, 243));

    // 2. 16 ohm IEM (raw=51) + HIGH -> mandatory Low-Gain clamp @ 0 dB
    h.mixer->readableInts["Headphone Impedance"] = 51;
    h.router->onHeadphoneConnectionChanged(true);
    EXPECT_EQ(h.router->getHeadphoneImpedanceOhms(), 16);
    EXPECT_FALSE(h.router->isHifiEffectiveHighGain());
    EXPECT_EQ(h.mixer->enums["HiFi Gain"], "Low Gain");
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(255, 255));

    // 3. 300 ohm headphone (raw=335) + AUTO -> High Gain @ 0 dB
    h.mixer->readableInts["Headphone Impedance"] = 335;
    h.router->setHifiGainMode(HifiGainMode::AUTO);
    EXPECT_EQ(h.router->getHeadphoneImpedanceOhms(), 300);
    EXPECT_TRUE(h.router->isHifiEffectiveHighGain());
    EXPECT_EQ(h.mixer->enums["HiFi Gain"], "High Gain");
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(255, 255));

    // 4. Direct PCM HW volume scales ES9018K2M; leaving direct restores ceiling for primary
    h.router->setDirectOutputActive(true);
    h.router->setDirectHwVolume(0.5f, 0.5f);
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(243, 243));

    // 5. Line Out holds 0 dB (255) on Direct PCM (unless muted), does NOT persist "lineout",
    //    and auto-resets to AUTO on disconnect
    h.router->setHifiGainMode(HifiGainMode::LINEOUT);
    EXPECT_EQ(h.props->props[M86AudioRouter::kPropHifiGain], "auto");
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(255, 255));
    h.router->setDirectHwVolume(0.0f, 0.0f);
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(0, 0));

    h.router->setDirectHwVolume(1.0f, 1.0f);
    h.router->setDirectOutputActive(false);
    h.mixer->readableInts["Headphone Impedance"] = 0;
    h.router->onHeadphoneConnectionChanged(false);
    EXPECT_EQ(h.router->getHifiGainMode(), HifiGainMode::AUTO);
    EXPECT_EQ(h.router->getHeadphoneImpedanceOhms(), -1);
    EXPECT_EQ(h.mixer->enums["HiFi Gain"], "Low Gain");

    // 6. Primary vs Direct Hi-Fi active refcounting
    h.router->setPrimaryHifiActive(true);
    h.router->setDirectHifiActive(true);
    h.router->setPrimaryHifiActive(false);
    EXPECT_TRUE(h.router->isHifiActive());
    h.router->setDirectHifiActive(false);
    EXPECT_FALSE(h.router->isHifiActive());

    // 7. ES9018K2M Digital Filter modes
    ASSERT_TRUE(h.router->setHifiFilterMode(HifiFilterMode::FAST));
    EXPECT_EQ(h.mixer->enums["HiFi Filter"], "Fast Roll-Off");
    EXPECT_EQ(h.props->props[M86AudioRouter::kPropHifiFilter], "fast");
    ASSERT_TRUE(h.router->setHifiFilterMode(HifiFilterMode::SLOW));
    EXPECT_EQ(h.mixer->enums["HiFi Filter"], "Slow Roll-Off");
    ASSERT_TRUE(h.router->setHifiFilterMode(HifiFilterMode::MIN_PHASE));
    EXPECT_EQ(h.mixer->enums["HiFi Filter"], "Minimum Phase");
    ASSERT_TRUE(h.router->setHifiFilterMode(HifiFilterMode::CUSTOM));
    EXPECT_EQ(h.mixer->enums["HiFi Filter"], "Meizu Custom FIR");
}

TEST(M86RouterStateTest, DirectHwVolumeResetAcrossStreamLifetimesDoesNotDisturbPrimary) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());
    h.mixer->readableInts["Headphone Impedance"] = 100;  // eff=65 -> High Gain, 255

    // Direct stream 1 runs and is muted (0.0f) before closing.
    h.router->setDirectOutputActive(true);
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    ASSERT_TRUE(h.router->setDirectHwVolume(0.0f, 0.0f));
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(0, 0));
    h.router->disableOutputRoute();
    h.router->setDirectOutputActive(false);

    // Primary resumes on HEADPHONE_HIFI at full ceiling (255, 255).
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(255, 255));

    // New direct stream construction resets cached HW volume to 1.0f without writing mixer.
    const size_t writesBefore = h.mixer->writes.size();
    ASSERT_TRUE(h.router->setDirectHwVolume(1.0f, 1.0f));
    EXPECT_EQ(h.mixer->writes.size(), writesBefore);

    // When new direct stream starts without re-calling setHwVolume(), it gets 255 (not stale 0).
    h.router->disableOutputRoute();
    h.router->setDirectOutputActive(true);
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(h.mixer->int2s["HiFi Playback Volume"], std::make_pair(255, 255));
}

// -----------------------------------------------------------------------------
// 6-Key Vendor Extension Codec Contract Tests
// -----------------------------------------------------------------------------

TEST(M86VendorParamCodecTest, SixKeyMappingAndValidation) {
    using namespace vendor_codec;

    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_enable"), "meizu.m86.hifi.enabled");
    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_gain"), "meizu.m86.hifi.gain");
    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_active"), "meizu.m86.hifi.active");
    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_impedance"), "meizu.m86.hifi.impedance");
    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_effective_gain"), "meizu.m86.hifi.effective_gain");
    EXPECT_STREQ(mapKeyToVendorParamId("m86_hifi_filter"), "meizu.m86.hifi.filter");
    EXPECT_EQ(mapKeyToVendorParamId("unknown_key"), nullptr);

    EXPECT_TRUE(isReadOnlyKey("m86_hifi_active"));
    EXPECT_TRUE(isReadOnlyKey("m86_hifi_impedance"));
    EXPECT_TRUE(isReadOnlyKey("m86_hifi_effective_gain"));
    EXPECT_FALSE(isReadOnlyKey("m86_hifi_enable"));
    EXPECT_FALSE(isReadOnlyKey("m86_hifi_gain"));
    EXPECT_FALSE(isReadOnlyKey("m86_hifi_filter"));

    int32_t out = -1;
    EXPECT_TRUE(parseGainValue("auto", &out));
    EXPECT_EQ(out, kGainAuto);
    EXPECT_STREQ(formatGainValue(out), "auto");
    EXPECT_TRUE(parseGainValue("low", &out));
    EXPECT_EQ(out, kGainLow);
    EXPECT_STREQ(formatGainValue(out), "low");
    EXPECT_TRUE(parseGainValue("high", &out));
    EXPECT_EQ(out, kGainHigh);
    EXPECT_STREQ(formatGainValue(out), "high");
    EXPECT_TRUE(parseGainValue("lineout", &out));
    EXPECT_EQ(out, kGainLineOut);
    EXPECT_STREQ(formatGainValue(out), "lineout");
    EXPECT_FALSE(parseGainValue("turbo", &out));

    EXPECT_TRUE(parseFilterValue("fast", &out));
    EXPECT_EQ(out, kFilterFast);
    EXPECT_STREQ(formatFilterValue(out), "fast");
    EXPECT_TRUE(parseFilterValue("slow", &out));
    EXPECT_EQ(out, kFilterSlow);
    EXPECT_STREQ(formatFilterValue(out), "slow");
    EXPECT_TRUE(parseFilterValue("min_phase", &out));
    EXPECT_EQ(out, kFilterMinPhase);
    EXPECT_STREQ(formatFilterValue(out), "min_phase");
    EXPECT_TRUE(parseFilterValue("custom", &out));
    EXPECT_EQ(out, kFilterCustom);
    EXPECT_STREQ(formatFilterValue(out), "custom");
    EXPECT_FALSE(parseFilterValue("brickwall", &out));

    EXPECT_STREQ(formatEffectiveGainValue(0), "low");
    EXPECT_STREQ(formatEffectiveGainValue(1), "high");
    EXPECT_EQ(formatImpedanceValue(32), "32");
    EXPECT_EQ(formatImpedanceValue(0), "-1");
    EXPECT_EQ(formatImpedanceValue(-1), "-1");
}

}  // namespace
}  // namespace aidl::android::hardware::audio::core::m86
