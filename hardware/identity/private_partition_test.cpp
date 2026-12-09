/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "private_partition.h"

#include <gtest/gtest.h>

#include <cstring>
#include <vector>

namespace m86::identity {
namespace {

std::vector<uint8_t> MakeMockPrivate(const std::string& serial,
                                     const MacAddress* wifi_mac,
                                     const MacAddress* bt_mac,
                                     bool corrupt_wifi_mirror = false,
                                     bool corrupt_bt_mirror = false) {
    std::vector<uint8_t> buf(kMinPrivateReadSize, 0);

    // Slot 0: serial
    if (!serial.empty()) {
        uint16_t len = static_cast<uint16_t>(serial.size());
        buf[kSlot0Offset + kSerialLenOffset] = static_cast<uint8_t>(len & 0xFF);
        buf[kSlot0Offset + kSerialLenOffset + 1] = static_cast<uint8_t>((len >> 8) & 0xFF);
        std::memcpy(buf.data() + kSlot0Offset + kSerialDataOffset, serial.data(), serial.size());
    }

    auto write_mac_slot = [&](size_t off, const MacAddress& mac, bool corrupt_mirror) {
        std::memcpy(buf.data() + off, mac.data(), 6);
        char ascii[7] = {};
        std::snprintf(ascii, sizeof(ascii), "%02X%02X%02X", mac[3], mac[4], mac[5]);
        if (corrupt_mirror) ascii[0] = (ascii[0] == 'A') ? 'B' : 'A';
        std::memcpy(buf.data() + off + 6, ascii, 6);
    };

    if (wifi_mac) write_mac_slot(kSlot1Offset, *wifi_mac, corrupt_wifi_mirror);
    if (bt_mac) write_mac_slot(kSlot2Offset, *bt_mac, corrupt_bt_mirror);

    return buf;
}

TEST(PrivatePartitionTest, ParsesValidFactorySlots) {
    MacAddress wifi = {0x68, 0x3E, 0x34, 0xAB, 0xCD, 0x62};
    MacAddress bt = {0x68, 0x3E, 0x34, 0xAB, 0xCD, 0x63};
    auto priv = MakeMockPrivate("TESTUNIT1234", &wifi, &bt);

    auto sn = ResolveSerial(priv.data(), priv.size());
    EXPECT_EQ(sn.serial, "TESTUNIT1234");
    EXPECT_EQ(sn.source, "private-slot0");

    auto w = ResolveWifiMac(priv.data(), priv.size());
    EXPECT_EQ(w.mac, wifi);
    EXPECT_EQ(w.source, "private-slot1");
    EXPECT_EQ(FormatMac(w.mac), "68:3E:34:AB:CD:62");

    auto b = ResolveBluetoothMac(priv.data(), priv.size());
    EXPECT_EQ(b.mac, bt);
    EXPECT_EQ(b.source, "private-slot2");
    EXPECT_EQ(FormatMac(b.mac), "68:3E:34:AB:CD:63");

    std::array<uint8_t, 6> expected_le = {0x63, 0xCD, 0xAB, 0x34, 0x3E, 0x68};
    EXPECT_EQ(ToMgmtBdaddrLe(b.mac), expected_le);
}

TEST(PrivatePartitionTest, RejectsInvalidMacAndCorruptAsciiMirror) {
    MacAddress multicast = {0x69, 0x3E, 0x34, 0x11, 0x22, 0x33};
    MacAddress zero = {0, 0, 0, 0, 0, 0};
    MacAddress bcast = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    EXPECT_FALSE(IsUsableStationMac(multicast));
    EXPECT_FALSE(IsUsableStationMac(zero));
    EXPECT_FALSE(IsUsableStationMac(bcast));
    EXPECT_FALSE(IsUsableStationMac(kBcm4345c0PlaceholderMac));

    MacAddress wifi = {0x68, 0x3E, 0x34, 0x12, 0x34, 0x62};
    MacAddress bt = {0x68, 0x3E, 0x34, 0x12, 0x34, 0x63};
    auto priv = MakeMockPrivate("TESTSERIAL123", &wifi, &bt, true, true);

    auto w = ResolveWifiMac(priv.data(), priv.size());
    EXPECT_EQ(w.source, "fallback-derived");
    EXPECT_TRUE(IsUsableStationMac(w.mac));
    EXPECT_EQ(w.mac[0] & 0x03, 0x02);  // locally-administered unicast

    auto b = ResolveBluetoothMac(priv.data(), priv.size());
    EXPECT_EQ(b.source, "fallback-derived");
    EXPECT_TRUE(IsUsableStationMac(b.mac));
    // Must match Ubuntu identity.py SHA256("m86-bluetooth-address v1\nprivate-slot0\nTESTSERIAL123\n")
    EXPECT_EQ(FormatMac(b.mac), "2A:A0:13:9A:D3:3B");
}

TEST(PrivatePartitionTest, FallbackWhenPrivateMissing) {
    auto sn = ResolveSerial(nullptr, 0);
    EXPECT_EQ(sn.serial, "m86-android");
    EXPECT_EQ(sn.source, "fallback-default");

    auto w = ResolveWifiMac(nullptr, 0);
    EXPECT_EQ(w.source, "fallback-derived");
    EXPECT_TRUE(IsUsableStationMac(w.mac));

    auto b = ResolveBluetoothMac(nullptr, 0);
    EXPECT_EQ(b.source, "fallback-derived");
    EXPECT_TRUE(IsUsableStationMac(b.mac));
    EXPECT_NE(w.mac, b.mac);
}

}  // namespace
}  // namespace m86::identity
