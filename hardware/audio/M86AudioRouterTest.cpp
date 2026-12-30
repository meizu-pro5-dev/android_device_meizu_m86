/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "M86AudioDsp.h"
#include "M86AudioRouter.h"
#include "SitrilAudioBridge.h"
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
        const std::string valStr = std::to_string(value);
        writes.emplace_back(name, valStr);
        if (eventLog != nullptr) {
            eventLog->push_back(std::string("mixer:") + name + "=" + valStr);
        }
        if (failControls.count(name) > 0) return false;
        ints[name] = value;
        return true;
    }

    bool setInt2(const char* name, int val0, int val1) override {
        const std::string valStr = std::to_string(val0) + "," + std::to_string(val1);
        writes.emplace_back(name, valStr);
        if (eventLog != nullptr) {
            eventLog->push_back(std::string("mixer:") + name + "=" + valStr);
        }
        if (failControls.count(name) > 0) return false;
        int2s[name] = {val0, val1};
        return true;
    }

    bool setEnum(const char* name, const char* value) override {
        writes.emplace_back(name, value);
        if (eventLog != nullptr) {
            eventLog->push_back(std::string("mixer:") + name + "=" + value);
        }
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
    std::vector<std::string>* eventLog = nullptr;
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
              OutputRoute::SPEAKER_AND_HEADPHONE);
    EXPECT_EQ(resolveOutputRouteFromKinds(
                      {AudioDeviceKind::SPEAKER, AudioDeviceKind::WIRED_HEADPHONE}, false),
              OutputRoute::SPEAKER_AND_HEADPHONE);
    EXPECT_EQ(voiceCallRouteFromOutputRoute(OutputRoute::SPEAKER_AND_HEADPHONE),
              VoiceCallRoute::WIRED_HEADPHONE);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::HEADPHONE_HIFI), 1);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::SPEAKER_AND_HEADPHONE), 0);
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

// -----------------------------------------------------------------------------
// Option B DSP: Format Repacking, Overlay Mixer, Hi-Fi OFF 48k Fallback & Arbitration
// -----------------------------------------------------------------------------

TEST(M86DspFormatRepackTest, AllFormatsToS24AndS16WithClamping) {
    // PCM_FLOAT -> S24_LE (Q8.23) with NaN/Inf/Out-of-range clamping.
    const std::vector<float> fltIn = {
            0.0f, -0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.5f, -2.5f,
            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(),
    };
    std::vector<int32_t> s24Out(fltIn.size(), 0);
    repackToS24(fltIn.data(), M86PcmFormat::PCM_FLOAT, fltIn.size(), s24Out.data());
    EXPECT_EQ(s24Out[0], 0);
    EXPECT_EQ(s24Out[1], 0);
    EXPECT_EQ(s24Out[2], 4194304);
    EXPECT_EQ(s24Out[3], -4194304);
    EXPECT_EQ(s24Out[4], kS24Max);
    EXPECT_EQ(s24Out[5], kS24Min);
    EXPECT_EQ(s24Out[6], kS24Max);
    EXPECT_EQ(s24Out[7], kS24Min);
    EXPECT_EQ(s24Out[8], kS24Max);
    EXPECT_EQ(s24Out[9], kS24Min);
    EXPECT_EQ(s24Out[10], 0);

    // PCM_24_BIT_PACKED (3-byte LE) -> S24_LE with proper 24->32 sign extension.
    const uint8_t p24In[] = {
            0x00, 0x00, 0x00,  // 0
            0x01, 0x00, 0x00,  // +1
            0xFF, 0xFF, 0x7F,  // +8388607 (kS24Max)
            0x00, 0x00, 0x80,  // -8388608 (kS24Min)
            0xFF, 0xFF, 0xFF,  // -1
            0x34, 0x12, 0x80,  // 0xFF801234 = -8383948
    };
    std::vector<int32_t> p24Out(6, 0);
    repackToS24(p24In, M86PcmFormat::PCM_24_BIT_PACKED, 6, p24Out.data());
    EXPECT_EQ(p24Out[0], 0);
    EXPECT_EQ(p24Out[1], 1);
    EXPECT_EQ(p24Out[2], kS24Max);
    EXPECT_EQ(p24Out[3], kS24Min);
    EXPECT_EQ(p24Out[4], -1);
    EXPECT_EQ(p24Out[5], -8383948);

    // PCM_32_BIT -> S24_LE (>> 8).
    const int32_t s32In[] = {0, std::numeric_limits<int32_t>::max(),
                             std::numeric_limits<int32_t>::min(), 0x12345600, -256};
    int32_t s32Out[5] = {};
    repackToS24(s32In, M86PcmFormat::PCM_32_BIT, 5, s32Out);
    EXPECT_EQ(s32Out[0], 0);
    EXPECT_EQ(s32Out[1], kS24Max);
    EXPECT_EQ(s32Out[2], kS24Min);
    EXPECT_EQ(s32Out[3], 0x00123456);
    EXPECT_EQ(s32Out[4], -1);

    // PCM_8_24_BIT pass-through vs clamped.
    const int32_t q823In[] = {0x00123456, 0x01000000, -0x01000000};
    int32_t q823Pass[3] = {};
    int32_t q823Clamped[3] = {};
    repackToS24(q823In, M86PcmFormat::PCM_8_24_BIT, 3, q823Pass, false);
    repackToS24(q823In, M86PcmFormat::PCM_8_24_BIT, 3, q823Clamped, true);
    EXPECT_EQ(q823Pass[0], 0x00123456);
    EXPECT_EQ(q823Pass[1], 0x01000000);
    EXPECT_EQ(q823Pass[2], -0x01000000);
    EXPECT_EQ(q823Clamped[0], 0x00123456);
    EXPECT_EQ(q823Clamped[1], kS24Max);
    EXPECT_EQ(q823Clamped[2], kS24Min);

    // PCM_16_BIT -> S24_LE (<< 8).
    const int16_t s16In[] = {0, 1, -1, kS16Max, kS16Min};
    int32_t s16To24Out[5] = {};
    repackToS24(s16In, M86PcmFormat::PCM_16_BIT, 5, s16To24Out);
    EXPECT_EQ(s16To24Out[0], 0);
    EXPECT_EQ(s16To24Out[1], 256);
    EXPECT_EQ(s16To24Out[2], -256);
    EXPECT_EQ(s16To24Out[3], 32767 * 256);
    EXPECT_EQ(s16To24Out[4], kS24Min);

    // All formats -> S16_LE.
    int16_t s16FromFloat[4] = {};
    const float f4[] = {0.0f, 0.5f, 1.5f, -1.5f};
    repackToS16(f4, M86PcmFormat::PCM_FLOAT, 4, s16FromFloat);
    EXPECT_EQ(s16FromFloat[0], 0);
    EXPECT_EQ(s16FromFloat[1], 16384);
    EXPECT_EQ(s16FromFloat[2], kS16Max);
    EXPECT_EQ(s16FromFloat[3], kS16Min);

    int16_t s16FromP24[2] = {};
    repackToS16(p24In + 6, M86PcmFormat::PCM_24_BIT_PACKED, 2, s16FromP24);
    EXPECT_EQ(s16FromP24[0], kS16Max);
    EXPECT_EQ(s16FromP24[1], kS16Min);

    int16_t s16From32[2] = {};
    repackToS16(s32In + 1, M86PcmFormat::PCM_32_BIT, 2, s16From32);
    EXPECT_EQ(s16From32[0], kS16Max);
    EXPECT_EQ(s16From32[1], kS16Min);
}

TEST(M86DspOverlayMixerTest, LinearUpsample2xAnd4xBoundaryContinuity) {
    // 2x (48 -> 96 kHz): push linear ramp across 2 separate calls and drain with odd chunk sizes.
    M86OverlayChannel ch2x(48000, 64);
    const int16_t ramp1[] = {200, -200, 400, -400};  // 2 stereo frames
    const int16_t ramp2[] = {600, -600, 800, -800};  // 2 stereo frames
    ch2x.push(ramp1, M86PcmFormat::PCM_16_BIT, 2, 2);
    ch2x.push(ramp2, M86PcmFormat::PCM_16_BIT, 2, 2);

    // Drain 3 output frames (1.5 source frames!), then 5 output frames across boundary.
    std::vector<int32_t> out(8 * 2, 0);
    EXPECT_EQ(ch2x.mixIntoS24(out.data(), 3, 96000), 3u);
    EXPECT_EQ(ch2x.mixIntoS24(out.data() + 3 * 2, 5, 96000), 5u);

    // Expected L channel (prev starts at 0): 100, 200, 300, 400, 500, 600, 700, 800 (all * 256).
    for (size_t i = 0; i < 8; ++i) {
        const int32_t expectedL = static_cast<int32_t>((i + 1) * 100 * 256);
        EXPECT_EQ(out[i * 2 + 0], expectedL) << "frame " << i;
        EXPECT_EQ(out[i * 2 + 1], -expectedL) << "frame " << i;
    }

    // Drain tail: ramps smoothly from 800*256 -> 400*256 -> 0, then stops cleanly.
    std::vector<int32_t> tail(6 * 2, 0);
    EXPECT_EQ(ch2x.mixIntoS24(tail.data(), 6, 96000), 2u);
    EXPECT_EQ(tail[0], 400 * 256);
    EXPECT_EQ(tail[2], 0);
    EXPECT_EQ(ch2x.mixIntoS24(tail.data(), 6, 96000), 0u);

    // 4x (48 -> 192 kHz): push 3 stereo frames and drain in non-multiple-of-4 chunks (5 + 7 = 12).
    M86OverlayChannel ch4x(48000, 64);
    const int16_t ramp4[] = {400, 0, 800, 0, 1200, 0};
    ch4x.push(ramp4, M86PcmFormat::PCM_16_BIT, 3, 2);
    std::vector<int32_t> out4(12 * 2, 0);
    EXPECT_EQ(ch4x.mixIntoS24(out4.data(), 5, 192000), 5u);
    EXPECT_EQ(ch4x.mixIntoS24(out4.data() + 5 * 2, 7, 192000), 7u);
    for (size_t i = 0; i < 12; ++i) {
        const int32_t expectedL = static_cast<int32_t>((i + 1) * 100 * 256);
        EXPECT_EQ(out4[i * 2 + 0], expectedL) << "4x frame " << i;
    }
}

TEST(M86DspOverlayMixerTest, SaturationOverflowDirectIsolationAndFallback1x) {
    // Ring overflow drops oldest frames cleanly without heap allocation or corruption.
    M86OverlayChannel smallCh(48000, 4);
    const int16_t sixFrames[] = {10, 10, 20, 20, 30, 30, 40, 40, 50, 50, 60, 60};
    EXPECT_EQ(smallCh.push(sixFrames, M86PcmFormat::PCM_16_BIT, 6, 2), 4u);
    EXPECT_EQ(smallCh.overflowFrames(), 2u);
    std::vector<int32_t> out(4 * 2, 0);
    EXPECT_EQ(smallCh.mixIntoS24(out.data(), 4, 48000), 4u);
    EXPECT_EQ(out[0], 30 * 256);
    EXPECT_EQ(out[2], 40 * 256);
    EXPECT_EQ(out[4], 50 * 256);
    EXPECT_EQ(out[6], 60 * 256);

    // Multi-slot M86OverlayMixer: DIRECT_PCM stays strictly bit-exact, HIFI_96K mixes PRIMARY,
    // HIFI_192K mixes both PRIMARY (4x) and HIFI_96K (2x), with Q8.23 saturation.
    M86OverlayMixer mixer;
    const int16_t loudPrimary[] = {kS16Max, kS16Min, kS16Max, kS16Min};
    mixer.pushOverlay(OutputStreamRole::PRIMARY, loudPrimary, M86PcmFormat::PCM_16_BIT, 2, 2);

    // DIRECT_PCM must never mix overlays and must not consume buffered frames.
    std::vector<int32_t> directBuf = {12345, -54321, 99999, -99999};
    EXPECT_EQ(mixer.mixActiveOverlaysIntoS24(OutputStreamRole::DIRECT_PCM, directBuf.data(), 2,
                                             96000),
              0u);
    EXPECT_EQ(directBuf[0], 12345);
    EXPECT_EQ(directBuf[1], -54321);
    EXPECT_EQ(mixer.bufferedFrames(OutputStreamRole::PRIMARY), 2u);

    // HIFI_96K saturates cleanly at kS24Max / kS24Min.
    std::vector<int32_t> hifiBuf = {6000000, -6000000, 6000000, -6000000,
                                    6000000, -6000000, 6000000, -6000000};
    EXPECT_EQ(mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_96K, hifiBuf.data(), 4, 96000),
              4u);
    EXPECT_EQ(hifiBuf[2], kS24Max);
    EXPECT_EQ(hifiBuf[3], kS24Min);

    // Hi-Fi OFF 48 kHz S16_LE fallback: PRIMARY (1x) + HIFI_96K (2:1) into HIFI_192K.
    mixer.clearAll();
    const int16_t p16[] = {1000, -1000};
    const int32_t h96[] = {2000 * 256, -2000 * 256, 2000 * 256, -2000 * 256};
    mixer.pushOverlay(OutputStreamRole::PRIMARY, p16, M86PcmFormat::PCM_16_BIT, 1, 2);
    mixer.pushOverlay(OutputStreamRole::HIFI_96K, h96, M86PcmFormat::PCM_8_24_BIT, 2, 2);
    int16_t fb16[2] = {500, -500};
    EXPECT_EQ(mixer.mixActiveOverlaysIntoS16(OutputStreamRole::HIFI_192K, fb16, 1, 48000), 1u);
    EXPECT_EQ(fb16[0], 3500);
    EXPECT_EQ(fb16[1], -3500);

    // PRIMARY 24-bit (PCM_8_24_BIT @ 48 kHz) overlay into HIFI_96K preserves full 24-bit LSBs
    // and clamps out-of-range Q8.23 guard-bit values cleanly.
    mixer.clearAll();
    const int32_t p24[] = {
            0x00000105, -0x00000105,  // sub-16-bit precision preserved
            0x01000000, -0x01000000,  // Q8.23 headroom overflow clamped to kS24Max/Min
    };
    mixer.pushOverlay(OutputStreamRole::PRIMARY, p24, M86PcmFormat::PCM_8_24_BIT, 2, 2);
    std::vector<int32_t> h96From24(4 * 2, 0);
    EXPECT_EQ(mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_96K, h96From24.data(), 4,
                                             96000),
              4u);
    EXPECT_EQ(h96From24[2], 0x00000105);
    EXPECT_EQ(h96From24[3], -0x00000105);
    EXPECT_EQ(h96From24[6], kS24Max);
    EXPECT_EQ(h96From24[7], kS24Min);

    // Rational 48 -> 44.1 kHz overlay (PRIMARY notifications mixed into HIFI_44K):
    // Stream 1 full second (48,000 frames) in 1024-frame chunks with realistic ring cushion ->
    // must emit exact 44,100 frames (+ at most 1 final fade-to-zero sample on drain) with zero
    // drift, accurate DC amplitude, and clean idle reset once drained.
    {
        mixer.clearAll();
        std::vector<int32_t> in48(48000 * 2);
        for (size_t i = 0; i < 48000; ++i) {
            in48[i * 2 + 0] = 8000 * 256;
            in48[i * 2 + 1] = -6000 * 256;
        }
        size_t totalMixed = 0;
        std::vector<int32_t> dst44(1024 * 2, 0);
        for (size_t off = 0; off < 48000; off += 1024) {
            const size_t chunk = std::min<size_t>(1024, 48000 - off);
            mixer.pushOverlay(OutputStreamRole::PRIMARY, in48.data() + off * 2,
                              M86PcmFormat::PCM_8_24_BIT, chunk, 2);
            // Keep a small cushion while streaming, then drain completely after the last chunk.
            while (mixer.bufferedFrames(OutputStreamRole::PRIMARY) >= 1200) {
                std::fill(dst44.begin(), dst44.end(), 0);
                const size_t n = mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_44K,
                                                                dst44.data(), 512, 44100);
                ASSERT_EQ(n, 512u);
                if (totalMixed > 2) {
                    EXPECT_EQ(dst44[2], 8000 * 256);
                    EXPECT_EQ(dst44[3], -6000 * 256);
                }
                totalMixed += n;
            }
        }
        while (true) {
            std::fill(dst44.begin(), dst44.end(), 0);
            const size_t n = mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_44K,
                                                            dst44.data(), 1024, 44100);
            if (n == 0) break;
            totalMixed += n;
            if (n < 1024) break;
        }
        EXPECT_GE(totalMixed, 44100u);
        EXPECT_LE(totalMixed, 44101u);
        // Once faded to zero, subsequent calls must return 0 (active hint cleared).
        std::fill(dst44.begin(), dst44.end(), 0);
        EXPECT_EQ(mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_44K, dst44.data(), 64,
                                                 44100),
                  0u);
    }

    // Rational 44.1 -> 96 kHz overlay (HIFI_44K mixed into HIFI_96K) & 44.1 -> 48 kHz S16 fallback.
    {
        mixer.clearAll();
        std::vector<int32_t> in44(44100 * 2);
        for (size_t i = 0; i < 44100; ++i) {
            in44[i * 2 + 0] = 4000 * 256;
            in44[i * 2 + 1] = -2000 * 256;
        }
        size_t total96 = 0;
        std::vector<int32_t> dst96(2048 * 2, 0);
        for (size_t off = 0; off < 44100; off += 1024) {
            const size_t chunk = std::min<size_t>(1024, 44100 - off);
            mixer.pushOverlay(OutputStreamRole::HIFI_44K, in44.data() + off * 2,
                              M86PcmFormat::PCM_8_24_BIT, chunk, 2);
            while (mixer.bufferedFrames(OutputStreamRole::HIFI_44K) >= 1200) {
                std::fill(dst96.begin(), dst96.end(), 0);
                const size_t n = mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_96K,
                                                                dst96.data(), 1024, 96000);
                ASSERT_EQ(n, 1024u);
                if (total96 > 4) {
                    EXPECT_EQ(dst96[4], 4000 * 256);
                    EXPECT_EQ(dst96[5], -2000 * 256);
                }
                total96 += n;
            }
        }
        while (true) {
            std::fill(dst96.begin(), dst96.end(), 0);
            const size_t n = mixer.mixActiveOverlaysIntoS24(OutputStreamRole::HIFI_96K,
                                                            dst96.data(), 2048, 96000);
            if (n == 0) break;
            total96 += n;
            if (n < 2048) break;
        }
        EXPECT_GE(total96, 96000u);
        EXPECT_LE(total96, 96001u);

        // Hi-Fi OFF 48 kHz S16_LE fallback: HIFI_44K overlay into HIFI_96K at 48 kHz.
        mixer.clearAll();
        size_t total48 = 0;
        std::vector<int16_t> dst48(1024 * 2, 0);
        for (size_t off = 0; off < 44100; off += 1024) {
            const size_t chunk = std::min<size_t>(1024, 44100 - off);
            mixer.pushOverlay(OutputStreamRole::HIFI_44K, in44.data() + off * 2,
                              M86PcmFormat::PCM_8_24_BIT, chunk, 2);
            while (mixer.bufferedFrames(OutputStreamRole::HIFI_44K) >= 1200) {
                std::fill(dst48.begin(), dst48.end(), 0);
                const size_t n = mixer.mixActiveOverlaysIntoS16(OutputStreamRole::HIFI_96K,
                                                                dst48.data(), 512, 48000);
                ASSERT_EQ(n, 512u);
                if (total48 > 4) {
                    EXPECT_EQ(dst48[4], 4000);
                    EXPECT_EQ(dst48[5], -2000);
                }
                total48 += n;
            }
        }
        while (true) {
            std::fill(dst48.begin(), dst48.end(), 0);
            const size_t n = mixer.mixActiveOverlaysIntoS16(OutputStreamRole::HIFI_96K,
                                                            dst48.data(), 1024, 48000);
            if (n == 0) break;
            total48 += n;
            if (n < 1024) break;
        }
        EXPECT_GE(total48, 48000u);
        EXPECT_LE(total48, 48001u);
    }
}

TEST(M86DspFallback48kTest, DecimationRationalResamplingAndPositionScaling) {
    // 48 kHz PCM_8_24_BIT -> 48 kHz S16_LE 1:1 fast path (PRIMARY on Speaker/Earpiece/WM8998).
    {
        M86FallbackResampler48k r48;
        r48.configure(48000, M86PcmFormat::PCM_8_24_BIT, 2);
        const int32_t in48[] = {
                0, 0,
                10000 * 256, -12000 * 256,
                0x01000000, -0x01000000,  // Q8.23 headroom overflow -> S16 clamp
        };
        int16_t out48[6] = {};
        EXPECT_EQ(r48.process(in48, 3, out48, 3), 3u);
        EXPECT_EQ(out48[0], 0);
        EXPECT_EQ(out48[1], 0);
        EXPECT_EQ(out48[2], 10000);
        EXPECT_EQ(out48[3], -12000);
        EXPECT_EQ(out48[4], kS16Max);
        EXPECT_EQ(out48[5], kS16Min);
    }

    // 96 -> 48 kHz (2:1 box filter) across odd chunk boundary.
    M86FallbackResampler48k r96;
    r96.configure(96000, M86PcmFormat::PCM_8_24_BIT, 2);
    std::vector<int32_t> in96(960 * 2);
    for (size_t i = 0; i < 960; ++i) {
        in96[i * 2 + 0] = 10000 * 256;
        in96[i * 2 + 1] = -12000 * 256;
    }
    std::vector<int16_t> out96(1000 * 2, 0);
    const size_t n1 = r96.process(in96.data(), 333, out96.data(), 1000);
    const size_t n2 = r96.process(in96.data() + 333 * 2, 627, out96.data() + n1 * 2, 1000 - n1);
    EXPECT_EQ(n1 + n2, 480u);
    EXPECT_EQ(out96[0], 10000);
    EXPECT_EQ(out96[1], -12000);
    EXPECT_EQ(out96[479 * 2 + 0], 10000);
    EXPECT_EQ(out96[479 * 2 + 1], -12000);

    // 192 -> 48 kHz (4:1 box filter) across non-multiple-of-4 chunks.
    M86FallbackResampler48k r192;
    r192.configure(192000, M86PcmFormat::PCM_8_24_BIT, 2);
    std::vector<int32_t> in192(1920 * 2, 4000 * 256);
    std::vector<int16_t> out192(600 * 2, 0);
    const size_t m1 = r192.process(in192.data(), 137, out192.data(), 600);
    const size_t m2 = r192.process(in192.data() + 137 * 2, 500, out192.data() + m1 * 2, 600 - m1);
    const size_t m3 = r192.process(in192.data() + 637 * 2, 1283, out192.data() + (m1 + m2) * 2,
                                   600 - m1 - m2);
    EXPECT_EQ(m1 + m2 + m3, 480u);
    EXPECT_EQ(out192[0], 4000);
    EXPECT_EQ(out192[479 * 2], 4000);

    // Exact rational resampler for 44.1 / 88.2 / 176.4 -> 48 kHz (1 full second in 1024f chunks).
    for (uint32_t inRate : {44100u, 88200u, 176400u}) {
        M86FallbackResampler48k r;
        r.configure(inRate, M86PcmFormat::PCM_FLOAT, 2);
        std::vector<float> in(inRate * 2);
        for (size_t i = 0; i < inRate; ++i) {
            in[i * 2 + 0] = 0.5f;   // DC +16384 in S16
            in[i * 2 + 1] = -0.25f; // DC -8192 in S16
        }
        std::vector<int16_t> chunkOut(M86FallbackResampler48k::maxOutputFrames(1024, inRate) * 2);
        size_t totalOut = 0;
        for (size_t off = 0; off < inRate; off += 1024) {
            const size_t count = std::min<size_t>(1024, inRate - off);
            const size_t produced = r.process(in.data() + off * 2, count, chunkOut.data(),
                                              chunkOut.size() / 2);
            ASSERT_GT(produced, 0u);
            EXPECT_EQ(chunkOut[0], 16384) << "rate=" << inRate << " off=" << off;
            EXPECT_EQ(chunkOut[1], -8192) << "rate=" << inRate << " off=" << off;
            totalOut += produced;
        }
        EXPECT_EQ(totalOut, 48000u) << "Exact 1-second output frame count for rate=" << inRate;
    }

    // Position scaling & hardware period sizes.
    EXPECT_EQ(scaleHwFramesToLogical(48000, 48000, 96000), 96000);
    EXPECT_EQ(scaleHwFramesToLogical(48000, 48000, 192000), 192000);
    EXPECT_EQ(scaleHwFramesToLogical(48000, 48000, 44100), 44100);
    EXPECT_EQ(scaleHwFramesToLogical(24000, 48000, 88200), 44100);
    EXPECT_EQ(scaleHwFramesToLogical(48000, 48000, 176400), 176400);
    EXPECT_EQ(scaleHwFramesToLogical(1000000000LL, 48000, 192000), 4000000000LL);
    EXPECT_EQ(hardwarePeriodSizeForRate(44100), 1024u);
    EXPECT_EQ(hardwarePeriodSizeForRate(48000), 1024u);
    EXPECT_EQ(hardwarePeriodSizeForRate(88200), 2048u);
    EXPECT_EQ(hardwarePeriodSizeForRate(96000), 2048u);
    EXPECT_EQ(hardwarePeriodSizeForRate(176400), 4096u);
    EXPECT_EQ(hardwarePeriodSizeForRate(192000), 4096u);
    EXPECT_EQ(kHwPeriodCount, 4u);
    EXPECT_EQ(kPlaybackPeriodCount, 6u);
}

TEST(M86DspArbitrationTest, MultiStreamPriorityOverlayDirectAndSpeakerCoexistence) {
    EXPECT_EQ(classifyOutputStream(false, true, 48000), OutputStreamRole::PRIMARY);
    EXPECT_EQ(classifyOutputStream(false, false, 44100), OutputStreamRole::HIFI_44K);
    EXPECT_EQ(classifyOutputStream(false, false, 96000), OutputStreamRole::HIFI_96K);
    EXPECT_EQ(classifyOutputStream(false, false, 192000), OutputStreamRole::HIFI_192K);
    EXPECT_EQ(classifyOutputStream(true, false, 44100), OutputStreamRole::DIRECT_PCM);
    EXPECT_EQ(classifyOutputStream(true, false, 192000), OutputStreamRole::DIRECT_PCM);

    // 1. PRIMARY + HIFI_96K on HEADPHONE_HIFI -> HIFI_96K owns HW, PRIMARY overlays.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].hwOwner,
                  OutputStreamRole::HIFI_96K);
    }

    // 2. PRIMARY + HIFI_96K + HIFI_192K on HEADPHONE_HIFI -> HIFI_192K owns HW, both overlay.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI};
        in[static_cast<size_t>(OutputStreamRole::HIFI_192K)] = {true, OutputRoute::HEADPHONE_HIFI};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_192K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
    }

    // 3. Adding DIRECT_PCM -> DIRECT_PCM owns HW, all others SILENT_PREEMPT (bit-exact!).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI};
        in[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)] = {true, OutputRoute::HEADPHONE_HIFI};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 4. PRIMARY on SPEAKER + HIFI_96K on HEADPHONE_HIFI -> BOTH own their separate PCMs!
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::SPEAKER};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
    }

    // 5. Hi-Fi OFF: PRIMARY + HIFI_96K on HEADPHONE_WM8998 -> HIFI_96K owns hw:0,0, PRIMARY overlays.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_WM8998};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_WM8998};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
    }

    // 6. Hi-Fi OFF + Speaker alarm: PRIMARY on SPEAKER stays un-preempted on hw:0,0!
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::SPEAKER};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_WM8998};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 7. Combo ringtone ({SPEAKER, WIRED_HEADSET} -> SPEAKER_AND_HEADPHONE) preempts active
    //    ES9018K2M DIRECT_PCM / HIFI_96K across the shared 3.5mm jack switch so Speaker rings!
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {
                true, OutputRoute::SPEAKER_AND_HEADPHONE};
        in[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)] = {true, OutputRoute::HEADPHONE_HIFI};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 8. Hi-Fi OFF + combo ringtone: PRIMARY(SPEAKER_AND_HEADPHONE) vs HIFI_96K/HIFI_192K on
    //    HEADPHONE_WM8998 -> both losing Hi-Res streams MUST get SILENT_PREEMPT (never OVERLAY_MIX,
    //    because PRIMARY never drains M86OverlayMixer).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {
                true, OutputRoute::SPEAKER_AND_HEADPHONE};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_WM8998};
        in[static_cast<size_t>(OutputStreamRole::HIFI_192K)] = {true,
                                                                OutputRoute::HEADPHONE_WM8998};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_192K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {
                true, OutputRoute::SPEAKER_AND_HEADPHONE};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_WM8998};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {
                true, OutputRoute::SPEAKER_AND_HEADPHONE};
        in[static_cast<size_t>(OutputStreamRole::HIFI_192K)] = {true,
                                                                OutputRoute::HEADPHONE_WM8998};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_192K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 9. Silent standby tail handoff: HIFI_96K paused (hasActiveTracks=false, still in 3s
    //    AudioFlinger standby delay) while PRIMARY is actively playing -> PRIMARY immediately
    //    owns hw:0,1 HARDWARE and HIFI_96K yields to SILENT_PREEMPT (preventing 3s mid-song cut).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/false};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 10. Silent standby tail with HIFI_192K idle and HIFI_96K active -> HIFI_96K wins HARDWARE,
    //     HIFI_192K gets SILENT_PREEMPT (never OVERLAY_MIX, because HIFI_96K doesn't drain 192k),
    //     and PRIMARY (if also active) overlays into HIFI_96K.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_192K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                                /*hasActiveTracks=*/false};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_192K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 11. Both HIFI_96K and PRIMARY in silent standby tail (hasActiveTracks=false) -> standard
    //     priority preserved (HIFI_96K keeps HARDWARE, zero ping-pong on pause).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/false};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/false};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
    }

    // 12. Single paused HIFI_96K alone (hasActiveTracks=false) keeps HARDWARE until standby().
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/false};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
    }

    // 13. PRIMARY + HIFI_44K active on HEADPHONE_HIFI -> HIFI_44K owns hw:0,1 (45.1584 MHz),
    //     PRIMARY notifications overlay via rational 48 -> 44.1 kHz resampling.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_44K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/true};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_44K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].hwOwner,
                  OutputStreamRole::HIFI_44K);
    }

    // 14. PRIMARY + HIFI_44K + HIFI_96K active -> HIFI_96K owns HW, both PRIMARY & HIFI_44K overlay.
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_44K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/true};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_44K)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::OVERLAY_MIX);
    }

    // 15. HIFI_44K silent standby tail yields immediately to active PRIMARY (48 kHz video/app).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                              /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::HIFI_44K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/false};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_44K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }

    // 16. DIRECT_PCM stays strictly bit-exact over HIFI_44K (SILENT_PREEMPT, never OVERLAY_MIX).
    {
        std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
        in[static_cast<size_t>(OutputStreamRole::HIFI_44K)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                               /*hasActiveTracks=*/true};
        in[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)] = {true, OutputRoute::HEADPHONE_HIFI,
                                                                 /*hasActiveTracks=*/true};
        auto out = arbitrateOutputStreams(in);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::DIRECT_PCM)].mode,
                  StreamPlaybackMode::HARDWARE);
        EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_44K)].mode,
                  StreamPlaybackMode::SILENT_PREEMPT);
    }
}

TEST(M86RouterStateTest, SpeakerAndHeadphoneComboAndVoipHifiBypass) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());
    ASSERT_TRUE(h.router->setHifiEnabled(true));

    // Hi-Fi enabled -> routing allowed in NORMAL, bypassed in IN_COMMUNICATION / RINGTONE / IN_CALL,
    // while persisted isHifiEnabled() never gets overwritten.
    EXPECT_TRUE(h.router->isHifiEnabled());
    EXPECT_TRUE(h.router->isHifiRoutingAllowed());
    h.router->setAudioMode(M86AudioMode::IN_COMMUNICATION);
    EXPECT_TRUE(h.router->isHifiEnabled());
    EXPECT_FALSE(h.router->isHifiRoutingAllowed());
    h.router->setAudioMode(M86AudioMode::RINGTONE);
    EXPECT_FALSE(h.router->isHifiRoutingAllowed());
    h.router->setAudioMode(M86AudioMode::IN_CALL);
    EXPECT_FALSE(h.router->isHifiRoutingAllowed());
    h.router->setAudioMode(M86AudioMode::NORMAL);
    EXPECT_TRUE(h.router->isHifiRoutingAllowed());

    // Activating SPEAKER_AND_HEADPHONE tears down HEADPHONE_HIFI and drives both Speaker + WM8998 HP.
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_TRUE(h.router->isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER_AND_HEADPHONE));
    EXPECT_FALSE(h.router->isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
    EXPECT_TRUE(h.router->isOutputRouteActive(OutputRoute::SPEAKER_AND_HEADPHONE));
    EXPECT_EQ(h.mixer->enums["Headphone Path"], "WM8998");
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 1);
    EXPECT_EQ(h.mixer->ints["Headphone Switch"], 1);

    h.router->disableOutputRoute(OutputRoute::SPEAKER_AND_HEADPHONE);
    EXPECT_FALSE(h.router->isOutputRouteActive(OutputRoute::SPEAKER_AND_HEADPHONE));
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 0);
    EXPECT_EQ(h.mixer->ints["Headphone Switch"], 0);
}

TEST(M86RouterStateTest, OrthogonalSpeakerAndHifiRoutesAndMultiStreamRefcount) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());
    h.mixer->readableInts["Headphone Impedance"] = 100;  // eff=65

    // Enable HEADPHONE_HIFI on hw:0,1, then SPEAKER on hw:0,0 simultaneously.
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    h.mixer->writes.clear();
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_TRUE(h.router->isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
    EXPECT_TRUE(h.router->isOutputRouteActive(OutputRoute::SPEAKER));
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 1);
    // Enabling SPEAKER must NEVER revert Headphone Path or power off ES9018K2M!
    for (const auto& [ctl, val] : h.mixer->writes) {
        EXPECT_NE(ctl, "Headphone Path");
        EXPECT_NE(ctl, "HiFi DAC Power Switch");
    }

    // Disabling SPEAKER leaves HEADPHONE_HIFI intact.
    h.router->disableOutputRoute(OutputRoute::SPEAKER);
    EXPECT_FALSE(h.router->isOutputRouteActive(OutputRoute::SPEAKER));
    EXPECT_TRUE(h.router->isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(h.mixer->ints["Speaker Switch"], 0);

    // Disabling HEADPHONE_HIFI cleanly restores Headphone Path -> WM8998.
    h.router->disableOutputRoute(OutputRoute::HEADPHONE_HIFI);
    EXPECT_FALSE(h.router->isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(h.mixer->enums["Headphone Path"], "WM8998");

    // Multi-stream Hi-Fi active refcounting across all 4 roles (idempotent set/clear).
    EXPECT_FALSE(h.router->isHifiActive());
    EXPECT_EQ(h.router->hifiActiveStreamCount(), 0u);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_96K, true);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_96K, true);  // idempotent
    EXPECT_TRUE(h.router->isHifiActive());
    EXPECT_EQ(h.router->hifiActiveStreamCount(), 1u);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_192K, true);
    h.router->setStreamHifiActive(OutputStreamRole::DIRECT_PCM, true);
    EXPECT_EQ(h.router->hifiActiveStreamCount(), 3u);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_96K, false);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_96K, false);  // idempotent
    EXPECT_EQ(h.router->hifiActiveStreamCount(), 2u);
    h.router->setStreamHifiActive(OutputStreamRole::HIFI_192K, false);
    h.router->setStreamHifiActive(OutputStreamRole::DIRECT_PCM, false);
    EXPECT_FALSE(h.router->isHifiActive());
    EXPECT_EQ(h.router->hifiActiveStreamCount(), 0u);
}

// -----------------------------------------------------------------------------
// Cellular Voice Call, SitrilAudioBridge & Standalone BT-SCO Tests
// -----------------------------------------------------------------------------

class MockPcmSessionBackend final : public PcmSessionBackend {
  public:
    struct OpenRecord {
        Handle handle = kInvalidHandle;
        int card = 0;
        int device = 0;
        bool isCapture = false;
        PcmSessionConfig config{};
    };

    Handle openAndPrepare(int card, int device, bool isCapture,
                          const PcmSessionConfig& config) override {
        if (failDevice == device && (!failCaptureOnly || isCapture)) {
            return kInvalidHandle;
        }
        const Handle h = nextHandle++;
        OpenRecord rec{h, card, device, isCapture, config};
        activeHandles[h] = rec;
        openHistory.push_back(rec);
        if (eventLog != nullptr) {
            eventLog->push_back(std::string("pcm_open:") + std::to_string(device) + ":" +
                                (isCapture ? "IN" : "OUT") + ":" + std::to_string(config.rate));
        }
        return h;
    }

    void stopAndClose(Handle handle) override {
        auto it = activeHandles.find(handle);
        if (it != activeHandles.end()) {
            if (eventLog != nullptr) {
                eventLog->push_back(std::string("pcm_close:") +
                                    std::to_string(it->second.device) + ":" +
                                    (it->second.isCapture ? "IN" : "OUT"));
            }
            activeHandles.erase(it);
        }
    }

    int failDevice = -1;
    bool failCaptureOnly = false;
    Handle nextHandle = 100;
    std::map<Handle, OpenRecord> activeHandles;
    std::vector<OpenRecord> openHistory;
    std::vector<std::string>* eventLog = nullptr;
};

class MockSitrilAudioBackend final : public SitrilAudioBackend {
  public:
    bool load() override {
        if (failLoad) return false;
        loaded = true;
        return true;
    }
    void unload() override {
        loaded = false;
        unloadedCount++;
    }
    bool isLoaded() const override { return loaded; }

    int open() override {
        openCalls++;
        if (failOpen) return kSitrilAudioErrOpen;
        return kSitrilAudioOk;
    }
    int close() override {
        closeCalls++;
        return kSitrilAudioOk;
    }
    int registerEventCallback(void* handle, EventCallback cb) override {
        cbHandle = handle;
        cbFn = cb;
        return kSitrilAudioOk;
    }
    int setAudioClock(int onOff) override {
        if (failClockCount > 0) {
            failClockCount--;
            return kSitrilAudioErrSend;
        }
        if (failNextClockOnce) {
            failNextClockOnce = false;
            return kSitrilAudioErrSend;
        }
        clockCalls.push_back(onOff);
        if (eventLog != nullptr) {
            eventLog->push_back(std::string("sitril_clock:") + std::to_string(onOff));
        }
        return kSitrilAudioOk;
    }
    int setAudioVolume(int level) override {
        volumeCalls.push_back(level);
        return kSitrilAudioOk;
    }
    int setAudioPath(int audioPath) override {
        pathCalls.push_back(audioPath);
        return kSitrilAudioOk;
    }
    int setMute(int mute) override {
        muteCalls.push_back(mute);
        return kSitrilAudioOk;
    }
    int setMultiMic(int mode) override {
        multiMicCalls.push_back(mode);
        return kSitrilAudioOk;
    }
    int setAudioLoopback(int /*onOff*/, int /*path*/) override { return kSitrilAudioOk; }

    void emitEvent(int eventId, const void* data, unsigned int dataLen) {
        if (cbFn != nullptr) {
            cbFn(cbHandle, eventId, data, dataLen);
        }
    }

    bool loaded = false;
    bool failLoad = false;
    bool failOpen = false;
    bool failNextClockOnce = false;
    int failClockCount = 0;
    int openCalls = 0;
    int closeCalls = 0;
    int unloadedCount = 0;
    void* cbHandle = nullptr;
    EventCallback cbFn = nullptr;
    std::vector<int> clockCalls;
    std::vector<int> volumeCalls;
    std::vector<int> pathCalls;
    std::vector<int> muteCalls;
    std::vector<int> multiMicCalls;
    std::vector<std::string>* eventLog = nullptr;
};

TEST(SitrilAudioBridgeTest, VolumeCurveAndPathValidation) {
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(0.0f, false), 1);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(-0.5f, false), 1);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(std::numeric_limits<float>::quiet_NaN(), false), 1);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(0.5f, false), 8);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(1.0f, false), 15);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(1.5f, false), 15);
    // Wired headset/headphone & BT-SCO fix CP downlink at 15 (0 dB).
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(0.1f, true), 15);
    EXPECT_EQ(computeSitrilVoiceVolumeLevel(0.0f, true), 15);

    EXPECT_FALSE(isValidSitrilAudioPath(0));
    EXPECT_TRUE(isValidSitrilAudioPath(1));
    EXPECT_TRUE(isValidSitrilAudioPath(11));
    EXPECT_FALSE(isValidSitrilAudioPath(12));
    EXPECT_FALSE(isValidSitrilAudioPath(0x40));
    EXPECT_TRUE(isValidSitrilAudioPath(0x41));
    EXPECT_TRUE(isValidSitrilAudioPath(0x4a));
    EXPECT_FALSE(isValidSitrilAudioPath(0x4b));
}

TEST(SitrilAudioBridgeTest, OfflineFallbackAndReconnectAndRingbackCallback) {
    // 1. Missing library gracefully no-ops without crashing.
    {
        auto backend = std::make_unique<MockSitrilAudioBackend>();
        backend->failLoad = true;
        SitrilAudioBridge bridge(std::move(backend));
        EXPECT_FALSE(bridge.init());
        EXPECT_FALSE(bridge.isLoaded());
        EXPECT_FALSE(bridge.setAudioClock(true));
        EXPECT_FALSE(bridge.setVoiceVolume(0.8f, false));
        EXPECT_FALSE(bridge.setMute(true));
    }

    // 2. Reconnect retry on SetAudioClock failure + ringback event callback + clean teardown.
    auto backendOwned = std::make_unique<MockSitrilAudioBackend>();
    auto* backend = backendOwned.get();
    bool callbackFired = false;
    bool callbackRingbackValue = false;
    {
        SitrilAudioBridge bridge(std::move(backendOwned));
        bridge.setRingbackCallback([&](bool active) {
            callbackFired = true;
            callbackRingbackValue = active;
        });

        ASSERT_TRUE(bridge.init());
        EXPECT_TRUE(bridge.isLoaded());
        EXPECT_TRUE(bridge.isConnected());
        EXPECT_EQ(backend->openCalls, 1);

        // Simulate dropped RIL socket on first SetAudioClock(1): bridge must close, reopen & retry.
        backend->failNextClockOnce = true;
        EXPECT_TRUE(bridge.setAudioClock(true));
        EXPECT_GE(backend->closeCalls, 1);
        EXPECT_EQ(backend->openCalls, 2);
        ASSERT_EQ(backend->clockCalls.size(), 1u);
        EXPECT_EQ(backend->clockCalls[0], 1);
        EXPECT_TRUE(bridge.isClockEnabled());

        EXPECT_TRUE(bridge.setVoiceVolume(0.5f, false));
        EXPECT_TRUE(bridge.setVoiceVolume(0.2f, true));
        ASSERT_EQ(backend->volumeCalls.size(), 2u);
        EXPECT_EQ(backend->volumeCalls[0], 8);
        EXPECT_EQ(backend->volumeCalls[1], 15);

        EXPECT_TRUE(bridge.setMute(true));
        ASSERT_EQ(backend->muteCalls.size(), 1u);
        EXPECT_EQ(backend->muteCalls[0], 1);

        EXPECT_TRUE(bridge.setAudioPath(SitrilAudioPath::WB_SPEAKER));
        ASSERT_EQ(backend->pathCalls.size(), 1u);
        EXPECT_EQ(backend->pathCalls[0], 0x43);

        // Ringback tone unsolicited callback (eventId 10001) & SRVCC (10002).
        int32_t rbOn = 1;
        backend->emitEvent(kSitrilEventRingback, &rbOn, sizeof(rbOn));
        EXPECT_TRUE(callbackFired);
        EXPECT_TRUE(callbackRingbackValue);
        EXPECT_TRUE(bridge.isRingbackActive());

        int32_t srvccState = 2;
        backend->emitEvent(kSitrilEventSrvcc, &srvccState, sizeof(srvccState));
        EXPECT_TRUE(bridge.isRingbackActive());

        int32_t rbOff = 0;
        backend->emitEvent(kSitrilEventRingback, &rbOff, sizeof(rbOff));
        EXPECT_FALSE(callbackRingbackValue);
        EXPECT_FALSE(bridge.isRingbackActive());
    }
    // Note: backend was destroyed with bridge; verified destructor ran cleanly without deadlock.
}

TEST(SitrilAudioBridgeTest, RetryFailureClosesHandleAndSubsequentCallReconnectsCleanly) {
    auto backendOwned = std::make_unique<MockSitrilAudioBackend>();
    auto* backend = backendOwned.get();

    SitrilAudioBridge bridge(std::move(backendOwned));
    ASSERT_TRUE(bridge.init());
    EXPECT_TRUE(bridge.isConnected());
    EXPECT_EQ(backend->openCalls, 1);
    EXPECT_EQ(backend->closeCalls, 0);

    // Fail BOTH initial send and post-reconnect retry: bridge MUST close the stale handle on
    // retry failure so the next call's ensureConnectedLocked() actually reconnects.
    backend->failClockCount = 2;
    EXPECT_FALSE(bridge.setAudioClock(true));
    EXPECT_FALSE(bridge.isConnected());
    EXPECT_FALSE(bridge.isClockEnabled());
    EXPECT_EQ(backend->openCalls, 2);
    EXPECT_EQ(backend->closeCalls, 2);

    // Subsequent call must cleanly reopen and succeed.
    EXPECT_TRUE(bridge.setAudioClock(true));
    EXPECT_TRUE(bridge.isConnected());
    EXPECT_TRUE(bridge.isClockEnabled());
    EXPECT_EQ(backend->openCalls, 3);
    ASSERT_EQ(backend->clockCalls.size(), 1u);
    EXPECT_EQ(backend->clockCalls[0], 1);

    // resetConnectionState() must also clear stale ringback active state.
    int32_t rbOn = 1;
    backend->emitEvent(kSitrilEventRingback, &rbOn, sizeof(rbOn));
    EXPECT_TRUE(bridge.isRingbackActive());
    bridge.resetConnectionState();
    EXPECT_FALSE(bridge.isConnected());
    EXPECT_FALSE(bridge.isClockEnabled());
    EXPECT_FALSE(bridge.isRingbackActive());
    EXPECT_EQ(backend->closeCalls, 3);
}

TEST(M86VoiceAndBtScoRoutingTest, DeviceResolutionEs705NamesAndArbitration) {
    // BT-SCO output & input resolution + hw:0,0 PCM mapping.
    EXPECT_EQ(resolveOutputRouteFromKinds({AudioDeviceKind::BT_SCO_OUT}, true),
              OutputRoute::BT_SCO);
    EXPECT_EQ(resolveOutputRouteFromKinds(
                      {AudioDeviceKind::SPEAKER, AudioDeviceKind::BT_SCO_OUT}, false),
              OutputRoute::BT_SCO);
    EXPECT_EQ(pcmDeviceForOutputRoute(OutputRoute::BT_SCO), M86AudioRouter::kPrimaryPcmDevice);

    EXPECT_EQ(resolveInputRouteFromKinds({AudioDeviceKind::BT_SCO_MIC}), InputRoute::BT_SCO_MIC);
    EXPECT_FALSE(isPdmInputRoute(InputRoute::BT_SCO_MIC));

    // Voice call patch resolution (RX sinks + TX sources).
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::EARPIECE},
                                             {AudioDeviceKind::BUILTIN_MIC}),
              VoiceCallRoute::EARPIECE);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::SPEAKER},
                                             {AudioDeviceKind::BUILTIN_MIC}),
              VoiceCallRoute::SPEAKER);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::WIRED_HEADPHONE},
                                             {AudioDeviceKind::BUILTIN_MIC}),
              VoiceCallRoute::WIRED_HEADPHONE);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::WIRED_HEADSET},
                                             {AudioDeviceKind::HEADSET_MIC}),
              VoiceCallRoute::WIRED_HEADSET);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::WIRED_HEADSET},
                                             {AudioDeviceKind::BUILTIN_MIC}),
              VoiceCallRoute::WIRED_HEADPHONE);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({AudioDeviceKind::BT_SCO_OUT},
                                             {AudioDeviceKind::BT_SCO_MIC}),
              VoiceCallRoute::BT_SCO);
    EXPECT_EQ(resolveVoiceCallRouteFromKinds({}, {AudioDeviceKind::BT_SCO_MIC}),
              VoiceCallRoute::BT_SCO);

    // Exact Part B kernel ES705 route strings for all 12 cellular NB/WB modes.
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::EARPIECE, false, true), "Voice NB Handset");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::SPEAKER, false, true), "Voice NB Speaker");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::WIRED_HEADPHONE, false, true),
                 "Voice NB Headphone");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::WIRED_HEADSET, false, true),
                 "Voice NB Headset");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::BT_SCO, false, true), "Voice NB BT");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::BT_SCO, false, false), "Voice NB BT NREC Off");

    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::EARPIECE, true, true), "Voice WB Handset");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::SPEAKER, true, true), "Voice WB Speaker");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::WIRED_HEADPHONE, true, true),
                 "Voice WB Headphone");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::WIRED_HEADSET, true, true),
                 "Voice WB Headset");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::BT_SCO, true, true), "Voice WB BT");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::BT_SCO, true, false), "Voice WB BT NREC Off");
    EXPECT_STREQ(es705VoiceRouteName(VoiceCallRoute::NONE, false, true), "DHWPT");

    // Stream arbitration: BT_SCO (hw:0,0) coexists orthogonally with HEADPHONE_HIFI (hw:0,1).
    std::array<StreamArbitrationInput, kOutputStreamRoleCount> in{};
    in[static_cast<size_t>(OutputStreamRole::PRIMARY)] = {true, OutputRoute::BT_SCO};
    in[static_cast<size_t>(OutputStreamRole::HIFI_96K)] = {true, OutputRoute::HEADPHONE_HIFI};
    auto out = arbitrateOutputStreams(in);
    EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::PRIMARY)].mode,
              StreamPlaybackMode::HARDWARE);
    EXPECT_EQ(out[static_cast<size_t>(OutputStreamRole::HIFI_96K)].mode,
              StreamPlaybackMode::HARDWARE);
}

TEST(M86VoiceCallLifecycleTest, FullCellularVoiceCallAllRoutesWbAmrAndCleanTeardown) {
    std::vector<std::string> eventLog;
    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto sitrilBackendOwned = std::make_unique<MockSitrilAudioBackend>();

    auto* mixer = mixerOwned.get();
    auto* props = propsOwned.get();
    auto* pcm = pcmOwned.get();
    auto* sitrilBackend = sitrilBackendOwned.get();
    pcm->eventLog = &eventLog;
    sitrilBackend->eventLog = &eventLog;

    props->props[M86AudioRouter::kPropHifiEnabled] = "1";
    props->props[M86AudioRouter::kPropHifiGain] = "high";
    props->props[M86AudioRouter::kPropHifiFilter] = "min_phase";
    props->props[M86AudioRouter::kPropVoiceCallWb] = "0";
    mixer->readableInts["Headphone Impedance"] = 100;  // eff=65

    auto sitril = std::make_shared<SitrilAudioBridge>(std::move(sitrilBackendOwned));
    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          sitril);
    router.setClockSettleDelayMs(0);
    ASSERT_TRUE(router.init());

    // Start Hi-Fi 2.0 playback prior to call to verify clean handoff and preservation.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_TRUE(router.isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));

    // 1. Enter IN_CALL on Earpiece (NB): SetAudioClock(1) MUST precede hw:0,2 open.
    eventLog.clear();
    ASSERT_TRUE(router.startVoiceCall(VoiceCallRoute::EARPIECE));
    EXPECT_TRUE(router.isVoiceCallActive());
    EXPECT_TRUE(router.isVoicePcmOpen());
    EXPECT_FALSE(router.isBtScoPcmOpen());
    EXPECT_EQ(router.activeVoiceCallRoute(), VoiceCallRoute::EARPIECE);
    ASSERT_GE(eventLog.size(), 3u);
    EXPECT_EQ(eventLog[0], "sitril_clock:1");
    EXPECT_EQ(eventLog[1], "pcm_open:2:OUT:16000");
    EXPECT_EQ(eventLog[2], "pcm_open:2:IN:16000");
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice NB Handset");
    EXPECT_EQ(mixer->ints["Earpiece Switch"], 1);
    EXPECT_EQ(mixer->enums["EPOUT Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["EPOUT Input 2"], "AIF1RX2");
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 1);
    EXPECT_EQ(mixer->enums["Headphone Path"], "WM8998");
    ASSERT_FALSE(sitrilBackend->volumeCalls.empty());
    EXPECT_EQ(sitrilBackend->volumeCalls.back(), 15);

    // 2. Adjust voice volume mid-call on Earpiece -> CP level 8.
    EXPECT_TRUE(router.setVoiceVolume(0.5f));
    EXPECT_EQ(sitrilBackend->volumeCalls.back(), 8);

    // 3. Switch to Speakerphone -> ISRC2 16k->48k + bit-exact AIF1RX1->AIF1TX1 AEC ref.
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::SPEAKER));
    EXPECT_EQ(mixer->ints["Earpiece Switch"], 0);
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice NB Speaker");
    EXPECT_EQ(mixer->enums["ISRC2INT1 Input"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["AIF3TX1 Input 1"], "ISRC2INT1");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->ints["Speaker Switch"], 1);
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 1);

    // 4. Mid-call NB -> WB switch (AMR-WB) updates ES705 route seamlessly without reopening hw:0,2.
    const size_t openCountBeforeWb = pcm->openHistory.size();
    ASSERT_TRUE(router.setVoiceWideband(true));
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB Speaker");
    EXPECT_EQ(pcm->openHistory.size(), openCountBeforeWb);

    // 5. Switch to Wired Headphone (3-pole): dual-ear AIF1RX1, built-in mic, CP fixed 15, HPOUT scaled.
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::WIRED_HEADPHONE));
    EXPECT_EQ(mixer->ints["Speaker Switch"], 0);
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB Headphone");
    EXPECT_EQ(mixer->enums["Headphone Path"], "WM8998");
    EXPECT_EQ(mixer->enums["HPOUTL Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["HPOUTR Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->ints["Headphone Switch"], 1);
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 1);
    EXPECT_EQ(mixer->ints["Headset Mic Switch"], 0);
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(sitrilBackend->volumeCalls.back(), 15);
    const int expectedHpVol = computeWm8998DigitalVolume(0.5f);
    EXPECT_EQ(mixer->int2s["HPOUT Digital Volume"], std::make_pair(expectedHpVol, expectedHpVol));

    // 6. Switch to Wired Headset (4-pole): IN2B mic uplink + dual-ear AIF1RX1 downlink.
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::WIRED_HEADSET));
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB Headset");
    EXPECT_EQ(mixer->ints["Headset Mic Switch"], 1);
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 0);
    EXPECT_EQ(mixer->enums["IN2 Mux"], "B");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "IN2L");
    EXPECT_EQ(mixer->enums["AIF1TX2 Input 1"], "IN2L");
    EXPECT_EQ(sitrilBackend->volumeCalls.back(), 15);

    // 7. Switch to BT-SCO (8 kHz NB SCO, NREC ON -> toggle NREC OFF & 16 kHz WB SCO).
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/false));
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::BT_SCO));
    EXPECT_TRUE(router.isBtScoPcmOpen());
    EXPECT_EQ(router.btScoActiveRateHz(), 8000u);
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB BT");
    EXPECT_EQ(mixer->enums["ISRC1DEC1 Input"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["AIF2TX1 Input 1"], "ISRC1DEC1");
    EXPECT_EQ(mixer->enums["ISRC1INT1 Input"], "AIF2RX1");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "ISRC1INT1");
    EXPECT_EQ(sitrilBackend->volumeCalls.back(), 15);

    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/false, /*wideband=*/true));
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB BT NREC Off");
    EXPECT_TRUE(router.isBtScoPcmOpen());
    EXPECT_EQ(router.btScoActiveRateHz(), 16000u);

    // 8. Mic mute forwards to CP SetMute(1); media route calls cannot clobber active voice call.
    EXPECT_TRUE(router.setMicMute(true));
    ASSERT_FALSE(sitrilBackend->muteCalls.empty());
    EXPECT_EQ(sitrilBackend->muteCalls.back(), 1);
    EXPECT_TRUE(router.enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice WB BT NREC Off");
    EXPECT_EQ(mixer->enums["Headphone Path"], "WM8998");

    // 9. End voice call: hw:0,2 & hw:0,3 close BEFORE SetAudioClock(0); Hi-Fi 2.0 preserved!
    eventLog.clear();
    router.endVoiceCall();
    EXPECT_FALSE(router.isVoiceCallActive());
    EXPECT_FALSE(router.isVoicePcmOpen());
    EXPECT_FALSE(router.isBtScoPcmOpen());
    EXPECT_TRUE(pcm->activeHandles.empty());
    EXPECT_EQ(mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(mixer->enums["AIF2TX1 Input 1"], "None");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(sitrilBackend->muteCalls.back(), 0);
    ASSERT_FALSE(eventLog.empty());
    EXPECT_EQ(eventLog.back(), "sitril_clock:0");

    // Hi-Fi 2.0 settings remain intact and resume cleanly after call ends.
    EXPECT_TRUE(router.isHifiEnabled());
    EXPECT_EQ(router.getHifiGainMode(), HifiGainMode::HIGH);
    EXPECT_EQ(router.getHifiFilterMode(), HifiFilterMode::MIN_PHASE);
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::HEADPHONE_HIFI));
    EXPECT_TRUE(router.isOutputRouteActive(OutputRoute::HEADPHONE_HIFI));
}

TEST(M86VoiceCallLifecycleTest, StandaloneBtScoVoipFullDuplexAndRateSwitch) {
    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto* mixer = mixerOwned.get();
    auto* pcm = pcmOwned.get();

    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          nullptr);
    ASSERT_TRUE(router.init());

    // WeChat/VoIP over BT-SCO (NB 8 kHz): output opens hw:0,3; input shares same hw:0,3 handle.
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/false));
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::BT_SCO));
    EXPECT_TRUE(router.isBtScoPcmOpen());
    EXPECT_EQ(router.btScoActiveRateHz(), 8000u);
    EXPECT_EQ(pcm->activeHandles.size(), 2u);  // hw:0,3 OUT + IN
    EXPECT_EQ(mixer->enums["ISRC1DEC1 Input"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["AIF2TX1 Input 1"], "ISRC1DEC1");

    const size_t opensAfterOut = pcm->openHistory.size();
    ASSERT_TRUE(router.enableInputRoute(InputRoute::BT_SCO_MIC));
    EXPECT_EQ(pcm->openHistory.size(), opensAfterOut);  // Shared hw:0,3, zero duplicate opens!
    EXPECT_EQ(mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(mixer->enums["ISRC1INT1 Input"], "AIF2RX1");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "ISRC1INT1");

    // Live NB 8 kHz -> WB 16 kHz SCO mode switch reopens hw:0,3 cleanly at 16 kHz.
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/true));
    EXPECT_TRUE(router.isBtScoPcmOpen());
    EXPECT_EQ(router.btScoActiveRateHz(), 16000u);
    EXPECT_EQ(pcm->activeHandles.size(), 2u);

    // Stopping output alone keeps hw:0,3 open while BT-SCO mic is still capturing.
    router.disableOutputRoute(OutputRoute::BT_SCO);
    EXPECT_EQ(mixer->enums["AIF2TX1 Input 1"], "None");
    EXPECT_TRUE(router.isBtScoPcmOpen());

    // Stopping input closes hw:0,3 with zero leaked PCM handles.
    router.disableInputRoute();
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_FALSE(router.isBtScoPcmOpen());
    EXPECT_TRUE(pcm->activeHandles.empty());
}

TEST(M86VoiceMixDspTest, Decimate48kTo16kBoxFilterAndCarryOver) {
    EXPECT_STREQ(toString(StreamPlaybackMode::IN_CALL_MIX), "IN_CALL_MIX");
    EXPECT_EQ(M86AudioRouter::kVoiceMixPcmDevice, 4);
    EXPECT_EQ(M86AudioRouter::kVoiceMixRateHz, 16000u);

    M86FallbackResampler48k resampler;
    resampler.configure(48000, M86PcmFormat::PCM_16_BIT, 2, M86AudioRouter::kVoiceMixRateHz);
    EXPECT_EQ(resampler.targetRateHz(), 16000u);

    // 1024-frame primary chunks (not divisible by 3): 3 consecutive chunks = 3072 -> exact 1024 out.
    std::vector<int16_t> inChunk(1024 * 2);
    for (size_t i = 0; i < 1024; ++i) {
        inChunk[i * 2 + 0] = 12000;
        inChunk[i * 2 + 1] = -9000;
    }
    std::vector<int16_t> out(512 * 2, 0);
    size_t totalOut = 0;
    for (int c = 0; c < 3; ++c) {
        const size_t n = resampler.process(inChunk.data(), 1024, out.data(), out.size() / 2);
        EXPECT_TRUE(n == 341u || n == 342u);
        for (size_t i = 0; i < n; ++i) {
            EXPECT_EQ(out[i * 2 + 0], 12000);
            EXPECT_EQ(out[i * 2 + 1], -9000);
        }
        totalOut += n;
    }
    EXPECT_EQ(totalOut, 1024u);

    // Verify 425 Hz ringback tone preservation @ 48 kHz -> 16 kHz with PCM_8_24_BIT input.
    resampler.configure(48000, M86PcmFormat::PCM_8_24_BIT, 2, M86AudioRouter::kVoiceMixRateHz);
    constexpr size_t kToneInFrames = 960;  // 20 ms @ 48 kHz -> exact 320 frames @ 16 kHz
    std::vector<int32_t> toneIn(kToneInFrames * 2);
    for (size_t i = 0; i < kToneInFrames; ++i) {
        const double s = std::sin(2.0 * M_PI * 425.0 * static_cast<double>(i) / 48000.0);
        const int32_t q823 = floatToS24(static_cast<float>(0.5 * s));
        toneIn[i * 2 + 0] = q823;
        toneIn[i * 2 + 1] = q823;
    }
    std::vector<int16_t> toneOut(320 * 2, 0);
    const size_t toneOutFrames =
            resampler.process(toneIn.data(), kToneInFrames, toneOut.data(), 320);
    EXPECT_EQ(toneOutFrames, 320u);
    int16_t peak = 0;
    for (size_t i = 0; i < toneOutFrames; ++i) {
        EXPECT_EQ(toneOut[i * 2 + 0], toneOut[i * 2 + 1]);
        peak = std::max<int16_t>(peak, static_cast<int16_t>(std::abs(toneOut[i * 2 + 0])));
    }
    // 0.5 * 32768 = 16384; 3-tap box attenuation at 425 Hz is < 0.2%.
    EXPECT_GT(peak, 15500);
    EXPECT_LE(peak, 16500);
}

TEST(M86VoiceMixDspTest, Reconfigure48kTo16kBackTo48kProducesExact1To1FrameCount) {
    M86FallbackResampler48k resampler;

    // 1. Run 48 -> 16 kHz decimation across an odd frame count so internal carry-over is non-zero.
    resampler.configure(48000, M86PcmFormat::PCM_8_24_BIT, 2, M86AudioRouter::kVoiceMixRateHz);
    EXPECT_EQ(resampler.targetRateHz(), 16000u);
    std::vector<int32_t> voiceIn(1024 * 2, 8000 * 256);
    std::vector<int16_t> voiceOut(512 * 2, 0);
    const size_t decimated =
            resampler.process(voiceIn.data(), 1024, voiceOut.data(), voiceOut.size() / 2);
    EXPECT_EQ(decimated, 341u);  // 1 frame left in carry-over accumulator

    // 2. Reconfigure back to 48 -> 48 kHz (explicit targetRateHz = kFallbackHwRateHz):
    //    must reset accumulator and produce exact 1:1 output frame count and samples.
    resampler.configure(48000, M86PcmFormat::PCM_8_24_BIT, 2, kFallbackHwRateHz);
    EXPECT_EQ(resampler.targetRateHz(), 48000u);

    constexpr size_t kFrames = 1024;
    std::vector<int32_t> mediaIn(kFrames * 2);
    for (size_t i = 0; i < kFrames; ++i) {
        const int16_t l = static_cast<int16_t>((i % 200) * 100 - 10000);
        const int16_t r = static_cast<int16_t>(-l);
        mediaIn[i * 2 + 0] = static_cast<int32_t>(l) * 256;
        mediaIn[i * 2 + 1] = static_cast<int32_t>(r) * 256;
    }
    std::vector<int16_t> mediaOut(kFrames * 2, 0);
    const size_t outFrames =
            resampler.process(mediaIn.data(), kFrames, mediaOut.data(), kFrames);
    EXPECT_EQ(outFrames, kFrames);
    for (size_t i = 0; i < kFrames; ++i) {
        const int16_t expectedL = static_cast<int16_t>((i % 200) * 100 - 10000);
        EXPECT_EQ(mediaOut[i * 2 + 0], expectedL) << "frame " << i;
        EXPECT_EQ(mediaOut[i * 2 + 1], static_cast<int16_t>(-expectedL)) << "frame " << i;
    }
}

TEST(M86VoiceCallLifecycleTest, MidCallRouteTransitionsNeverWriteDhwpt) {
    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto sitrilBackendOwned = std::make_unique<MockSitrilAudioBackend>();

    auto* mixer = mixerOwned.get();
    auto sitril = std::make_shared<SitrilAudioBridge>(std::move(sitrilBackendOwned));
    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          sitril);
    router.setClockSettleDelayMs(0);
    ASSERT_TRUE(router.init());

    ASSERT_TRUE(router.startVoiceCall(VoiceCallRoute::EARPIECE));
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/false));
    mixer->writes.clear();

    // Exercise every mid-call voice route transition (plus return to EARPIECE).
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::SPEAKER));
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::WIRED_HEADPHONE));
    // Leaving SPEAKER must clear the full WM8998 speaker DSP chain (including AIF3TX1 Input 2).
    EXPECT_EQ(mixer->enums["AIF3TX1 Input 1"], "None");
    EXPECT_EQ(mixer->enums["AIF3TX1 Input 2"], "None");
    EXPECT_EQ(mixer->enums["ISRC2INT1 Input"], "None");
    EXPECT_EQ(mixer->enums["DRC1L Input"], "None");
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::WIRED_HEADSET));
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::BT_SCO));
    ASSERT_TRUE(router.setVoiceCallRoute(VoiceCallRoute::EARPIECE));

    // ZERO mid-call writes may flip "ES705 Route" back to "DHWPT".
    for (const auto& [ctl, val] : mixer->writes) {
        EXPECT_FALSE(ctl == "ES705 Route" && val == "DHWPT")
                << "Unexpected mid-call DHWPT flip during voice route transition";
    }
    EXPECT_EQ(mixer->enums["ES705 Route"], "Voice NB Handset");
    router.endVoiceCall();
}

TEST(M86VoiceCallLifecycleTest, EndVoiceCallOrderMutesThenClosesPcmThenDhwptThenClockOff) {
    std::vector<std::string> eventLog;
    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto sitrilBackendOwned = std::make_unique<MockSitrilAudioBackend>();

    auto* mixer = mixerOwned.get();
    auto* pcm = pcmOwned.get();
    auto* sitrilBackend = sitrilBackendOwned.get();
    mixer->eventLog = &eventLog;
    pcm->eventLog = &eventLog;
    sitrilBackend->eventLog = &eventLog;

    auto sitril = std::make_shared<SitrilAudioBridge>(std::move(sitrilBackendOwned));
    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          sitril);
    router.setClockSettleDelayMs(0);
    ASSERT_TRUE(router.init());

    auto findIndex = [&](const std::string& entry) -> size_t {
        auto it = std::find(eventLog.begin(), eventLog.end(), entry);
        return (it == eventLog.end()) ? eventLog.size()
                                      : static_cast<size_t>(it - eventLog.begin());
    };

    // Case 1: Speakerphone call hangup -> Speaker muted & DSP cleared -> hw:0,2 closed ->
    //         ES705 Route = DHWPT -> SetAudioClock(0).
    ASSERT_TRUE(router.startVoiceCall(VoiceCallRoute::SPEAKER));
    eventLog.clear();
    router.endVoiceCall();

    const size_t idxSpkMute = findIndex("mixer:Speaker Switch=0");
    const size_t idxSpkDspClear = findIndex("mixer:AIF3TX1 Input 2=None");
    const size_t idxPcmCloseOut = findIndex("pcm_close:2:OUT");
    const size_t idxPcmCloseIn = findIndex("pcm_close:2:IN");
    const size_t idxDhwpt = findIndex("mixer:ES705 Route=DHWPT");
    const size_t idxClockOff = findIndex("sitril_clock:0");

    ASSERT_LT(idxSpkMute, eventLog.size());
    ASSERT_LT(idxSpkDspClear, eventLog.size());
    ASSERT_LT(idxPcmCloseOut, eventLog.size());
    ASSERT_LT(idxPcmCloseIn, eventLog.size());
    ASSERT_LT(idxDhwpt, eventLog.size());
    ASSERT_LT(idxClockOff, eventLog.size());

    EXPECT_LT(idxSpkMute, idxPcmCloseOut);
    EXPECT_LT(idxSpkDspClear, idxPcmCloseOut);
    EXPECT_LT(idxPcmCloseOut, idxDhwpt);
    EXPECT_LT(idxPcmCloseIn, idxDhwpt);
    EXPECT_LT(idxDhwpt, idxClockOff);

    // Case 2: BT-SCO call hangup -> BT mixers cleared -> hw:0,2 closed -> DHWPT -> hw:0,3 closed
    //         -> SetAudioClock(0).
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/false));
    ASSERT_TRUE(router.startVoiceCall(VoiceCallRoute::BT_SCO));
    eventLog.clear();
    router.endVoiceCall();

    const size_t idxBtClear = findIndex("mixer:AIF2TX1 Input 1=None");
    const size_t idxVoiceOutClose = findIndex("pcm_close:2:OUT");
    const size_t idxVoiceInClose = findIndex("pcm_close:2:IN");
    const size_t idxBtDhwpt = findIndex("mixer:ES705 Route=DHWPT");
    const size_t idxBtPcmClose = findIndex("pcm_close:3:OUT");
    const size_t idxBtClockOff = findIndex("sitril_clock:0");

    ASSERT_LT(idxBtClear, eventLog.size());
    ASSERT_LT(idxVoiceOutClose, eventLog.size());
    ASSERT_LT(idxVoiceInClose, eventLog.size());
    ASSERT_LT(idxBtDhwpt, eventLog.size());
    ASSERT_LT(idxBtPcmClose, eventLog.size());
    ASSERT_LT(idxBtClockOff, eventLog.size());

    EXPECT_LT(idxBtClear, idxVoiceOutClose);
    EXPECT_LT(idxVoiceOutClose, idxBtDhwpt);
    EXPECT_LT(idxVoiceInClose, idxBtDhwpt);
    EXPECT_LT(idxBtDhwpt, idxBtPcmClose);
    EXPECT_LT(idxBtPcmClose, idxBtClockOff);
}

TEST(M86RouterStateTest, PrimaryOutputSelfHealsDhwptWithoutDisturbingPdmMic) {
    RouterHarness h;
    ASSERT_TRUE(h.router->init());

    // Simulate stale ES705 Route value; enabling any non-HiFi hw:0,0 output route self-heals DHWPT.
    h.mixer->enums["ES705 Route"] = "Voice NB Speaker";
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "DHWPT");

    // When built-in PDM capture ("Board Mic") is active, switching hw:0,0 output MUST NOT clobber it.
    ASSERT_TRUE(h.router->enableInputRoute(InputRoute::MAIN_MIC));
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "Board Mic");
    ASSERT_TRUE(h.router->enableOutputRoute(OutputRoute::EARPIECE));
    EXPECT_EQ(h.mixer->enums["ES705 Route"], "Board Mic");
}

TEST(M86VoipEs705RoutingTest, AllVoipRouteNamesAndLifecycleWithSpeakerAecRef) {
    // 1. All 6 es705VoipRouteName() mappings.
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::EARPIECE, InputRoute::MAIN_MIC, true),
                 "VoIP Handset");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::NONE, InputRoute::BACK_MIC, true), "VoIP Handset");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::SPEAKER, InputRoute::MAIN_MIC, true),
                 "VoIP Speaker");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::SPEAKER_AND_HEADPHONE, InputRoute::MAIN_MIC, true),
                 "VoIP Speaker");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::HEADPHONE_WM8998, InputRoute::MAIN_MIC, true),
                 "VoIP Headphone");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::HEADPHONE_WM8998, InputRoute::HEADSET_MIC, true),
                 "VoIP Headset");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::BT_SCO, InputRoute::BT_SCO_MIC, true), "VoIP BT");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::BT_SCO, InputRoute::BT_SCO_MIC, false),
                 "VoIP BT NREC Off");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::BT_SCO, InputRoute::MAIN_MIC, true), "VoIP BT");
    EXPECT_STREQ(es705VoipRouteName(OutputRoute::SPEAKER, InputRoute::BT_SCO_MIC, false),
                 "VoIP BT NREC Off");

    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto* mixer = mixerOwned.get();
    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          nullptr);
    ASSERT_TRUE(router.init());

    // 2. IN_COMMUNICATION + EARPIECE + MAIN_MIC -> "VoIP Handset" (no AEC loopback).
    router.setAudioMode(M86AudioMode::IN_COMMUNICATION);
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::EARPIECE));
    ASSERT_TRUE(router.enableInputRoute(InputRoute::MAIN_MIC));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Handset");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 1);

    // 3. Switch EARPIECE -> SPEAKER -> "VoIP Speaker" + AIF1RX1->AIF1TX1 AEC loopback.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Speaker");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->ints["AIF1TX1 Input 1 Volume"], M86AudioRouter::kWm8998Mixer0dB);
    EXPECT_EQ(mixer->enums["AIF1TX2 Input 1"], "None");

    // 4. Switch SPEAKER -> EARPIECE tears down AEC loopback cleanly.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::EARPIECE));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Handset");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");

    // 5. Re-enable SPEAKER then exit IN_COMMUNICATION -> tears down AEC ref & restores Board Mic.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Speaker");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "AIF1RX1");
    router.setAudioMode(M86AudioMode::NORMAL);
    EXPECT_EQ(mixer->enums["ES705 Route"], "Board Mic");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");

    // 6. Re-enter IN_COMMUNICATION while SPEAKER+MAIN_MIC active -> VoIP Speaker, then disable input.
    router.setAudioMode(M86AudioMode::IN_COMMUNICATION);
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Speaker");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "AIF1RX1");
    router.disableInputRoute();
    EXPECT_EQ(mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");

    // 7. HEADPHONE_WM8998 + MAIN_MIC -> "VoIP Headphone", + HEADSET_MIC -> "VoIP Headset".
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::HEADPHONE_WM8998));
    ASSERT_TRUE(router.enableInputRoute(InputRoute::MAIN_MIC));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Headphone");
    ASSERT_TRUE(router.enableInputRoute(InputRoute::HEADSET_MIC));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP Headset");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "IN2L");
    router.disableInputRoute();
    EXPECT_EQ(mixer->enums["ES705 Route"], "DHWPT");

    // 8. BT_SCO + BT_SCO_MIC -> "VoIP BT" & live NREC toggle -> "VoIP BT NREC Off".
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/true, /*wideband=*/false));
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::BT_SCO));
    ASSERT_TRUE(router.enableInputRoute(InputRoute::BT_SCO_MIC));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP BT");
    ASSERT_TRUE(router.setBtScoConfig(/*enabled=*/true, /*nrecEnabled=*/false, /*wideband=*/true));
    EXPECT_EQ(mixer->enums["ES705 Route"], "VoIP BT NREC Off");
    router.disableInputRoute();
    router.disableOutputRoute(OutputRoute::BT_SCO);

    // 9. ES705 write failure during VoIP SPEAKER capture rolls back cleanly.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::SPEAKER));
    mixer->failControls.insert("ES705 Route");
    EXPECT_FALSE(router.enableInputRoute(InputRoute::MAIN_MIC));
    mixer->failControls.erase("ES705 Route");
    EXPECT_EQ(router.activeInputRoute(), InputRoute::NONE);
    EXPECT_EQ(mixer->enums["ES705 Route"], "DHWPT");
    EXPECT_EQ(mixer->enums["AIF1TX1 Input 1"], "None");
    EXPECT_EQ(mixer->ints["Main Mic Switch"], 0);
}

TEST(M86Tfa9890ProfileTest, MusicSpeechSwitchingAndNoDoubleEqWhenDspReady) {
    auto mixerOwned = std::make_unique<MockMixerBackend>();
    auto propsOwned = std::make_unique<MockPropertyStore>();
    auto pcmOwned = std::make_unique<MockPcmSessionBackend>();
    auto* mixer = mixerOwned.get();
    mixer->readableInts["TFA9890 DSP Ready"] = 1;
    M86AudioRouter router(std::move(mixerOwned), std::move(propsOwned), std::move(pcmOwned),
                          nullptr);
    router.setClockSettleDelayMs(0);
    ASSERT_TRUE(router.init());

    // Media playback on SPEAKER selects Music profile and bypasses WM8998 EQ3/DRC1.
    ASSERT_TRUE(router.enableOutputRoute(OutputRoute::SPEAKER));
    EXPECT_EQ(mixer->enums["TFA9890 Profile"], "Music");
    EXPECT_EQ(mixer->enums["AIF3TX1 Input 1"], "AIF1RX1");
    EXPECT_EQ(mixer->enums["AIF3TX1 Input 2"], "AIF1RX2");
    EXPECT_EQ(mixer->ints["AIF3TX1 Input 1 Volume"], M86AudioRouter::kWm8998MixerMinus6dB);
    EXPECT_EQ(mixer->ints["AIF3TX1 Input 2 Volume"], M86AudioRouter::kWm8998MixerMinus6dB);
    EXPECT_NE(mixer->enums["DRC1L Input"], "EQ3");
    EXPECT_EQ(mixer->ints["Speaker Switch"], 1);

    // Live switch NORMAL -> IN_COMMUNICATION -> NORMAL updates TFA9890 Profile.
    router.setAudioMode(M86AudioMode::IN_COMMUNICATION);
    EXPECT_EQ(mixer->enums["TFA9890 Profile"], "Speech");
    router.setAudioMode(M86AudioMode::NORMAL);
    EXPECT_EQ(mixer->enums["TFA9890 Profile"], "Music");

    // Cellular VoiceCallRoute::SPEAKER also requests Speech profile.
    ASSERT_TRUE(router.startVoiceCall(VoiceCallRoute::SPEAKER));
    EXPECT_EQ(mixer->enums["TFA9890 Profile"], "Speech");
    router.endVoiceCall();
}

}  // namespace
}  // namespace aidl::android::hardware::audio::core::m86
