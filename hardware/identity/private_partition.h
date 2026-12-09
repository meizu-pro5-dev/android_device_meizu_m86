/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace m86::identity {

constexpr size_t kSlotSize = 0x400;
constexpr size_t kSlot0Offset = 0x0000;  // Handset serial number
constexpr size_t kSlot1Offset = 0x0400;  // Factory Wi-Fi MAC
constexpr size_t kSlot2Offset = 0x0800;  // Factory Bluetooth BDADDR
constexpr size_t kMinPrivateReadSize = 0x0C00;

constexpr size_t kSerialLenOffset = 0x100;
constexpr size_t kSerialDataOffset = 0x102;
constexpr size_t kSerialMinLen = 4;
constexpr size_t kSerialMaxLen = 64;

using MacAddress = std::array<uint8_t, 6>;

constexpr MacAddress kBcm4345c0PlaceholderMac = {0x43, 0x45, 0xC0, 0x00, 0x1F, 0xAC};
constexpr std::array<uint8_t, 6> kBcm4345c0PlaceholderLe = {0xAC, 0x1F, 0x00, 0xC0, 0x45, 0x43};

struct ResolvedSerial {
    std::string serial;
    std::string source;  // "private-slot0" or "fallback-default"
};

struct ResolvedMac {
    MacAddress mac;
    std::string source;  // "private-slot1", "private-slot2", or "fallback-derived"
};

// Parse handset serial from private slot 0 (offset 0x0000, size >= 0x400).
std::optional<std::string> ParseSerialSlot0(const uint8_t* slot0, size_t len);

// Validate unicast, non-zero, non-broadcast, non-placeholder station MAC.
bool IsUsableStationMac(const MacAddress& mac);

// Parse factory IEEE OUI MAC from private slot 1 or slot 2:
//   [0..5]  = 6-byte binary MAC
//   [6..11] = uppercase ASCII "%02X%02X%02X" mirror of bytes [3..5]
std::optional<MacAddress> ParseFactoryMacSlot(const uint8_t* slot, size_t len);

// Derive deterministic locally-administered unicast MAC matching mainline
// Ubuntu identity.py: SHA256("<purpose> v1\n<source>\n<material>\n")[:6].
MacAddress DeriveFallbackMac(const std::string& purpose,
                             const std::string& source,
                             const std::string& material);

// Convert network-order MAC [0..5] to Linux Bluetooth MGMT little-endian BDADDR [5..0].
std::array<uint8_t, 6> ToMgmtBdaddrLe(const MacAddress& mac);

// Format MAC as "XX:XX:XX:XX:XX:XX" (uppercase) or redacted "XX:XX:**:**:**:XX".
std::string FormatMac(const MacAddress& mac);
std::string RedactMac(const MacAddress& mac);

// High-level resolvers against a raw private partition buffer (may be null/short).
ResolvedSerial ResolveSerial(const uint8_t* priv_buf, size_t priv_len);
ResolvedMac ResolveWifiMac(const uint8_t* priv_buf, size_t priv_len);
ResolvedMac ResolveBluetoothMac(const uint8_t* priv_buf, size_t priv_len);

}  // namespace m86::identity
