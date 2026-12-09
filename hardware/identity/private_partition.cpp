/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "private_partition.h"

#include <openssl/sha.h>

#include <cctype>
#include <cstdio>
#include <cstring>

namespace m86::identity {

namespace {

constexpr char kFallbackSerial[] = "m86-android";
constexpr char kWifiPurpose[] = "m86-wifi-address";
constexpr char kBluetoothPurpose[] = "m86-bluetooth-address";

}  // namespace

std::optional<std::string> ParseSerialSlot0(const uint8_t* slot0, size_t len) {
    if (slot0 == nullptr || len < kSerialDataOffset + kSerialMinLen) {
        return std::nullopt;
    }

    uint16_t serial_len =
            static_cast<uint16_t>(slot0[kSerialLenOffset]) |
            (static_cast<uint16_t>(slot0[kSerialLenOffset + 1]) << 8);
    if (serial_len < kSerialMinLen || serial_len > kSerialMaxLen) {
        return std::nullopt;
    }
    if (kSerialDataOffset + serial_len > len) {
        return std::nullopt;
    }

    std::string serial;
    serial.reserve(serial_len);
    for (size_t i = 0; i < serial_len; ++i) {
        unsigned char ch = slot0[kSerialDataOffset + i];
        if (!std::isalnum(ch)) {
            return std::nullopt;
        }
        serial.push_back(static_cast<char>(ch));
    }
    return serial;
}

bool IsUsableStationMac(const MacAddress& mac) {
    // Reject multicast / broadcast bit (LSB of first octet).
    if ((mac[0] & 0x01) != 0) {
        return false;
    }
    // Reject all-zero and all-FF.
    bool all_zero = true;
    bool all_ff = true;
    for (uint8_t b : mac) {
        if (b != 0x00) all_zero = false;
        if (b != 0xFF) all_ff = false;
    }
    if (all_zero || all_ff) {
        return false;
    }
    // Reject Broadcom BCM4345C0 default placeholder address.
    if (mac == kBcm4345c0PlaceholderMac) {
        return false;
    }
    return true;
}

std::optional<MacAddress> ParseFactoryMacSlot(const uint8_t* slot, size_t len) {
    if (slot == nullptr || len < 12) {
        return std::nullopt;
    }

    MacAddress mac{};
    std::memcpy(mac.data(), slot, mac.size());
    if (!IsUsableStationMac(mac)) {
        return std::nullopt;
    }

    // Dual check: bytes [6..11] must exactly equal uppercase ASCII hex of mac[3..5].
    char expected[7] = {};
    std::snprintf(expected, sizeof(expected), "%02X%02X%02X", mac[3], mac[4], mac[5]);
    if (std::memcmp(slot + 6, expected, 6) != 0) {
        return std::nullopt;
    }

    return mac;
}

MacAddress DeriveFallbackMac(const std::string& purpose,
                             const std::string& source,
                             const std::string& material) {
    std::string seed = purpose + " v1\n" + source + "\n" + material + "\n";
    uint8_t digest[SHA256_DIGEST_LENGTH] = {};
    SHA256(reinterpret_cast<const unsigned char*>(seed.data()), seed.size(), digest);

    MacAddress mac{};
    mac[0] = static_cast<uint8_t>((digest[0] | 0x02) & 0xFE);
    for (size_t i = 1; i < mac.size(); ++i) {
        mac[i] = digest[i];
    }
    return mac;
}

std::array<uint8_t, 6> ToMgmtBdaddrLe(const MacAddress& mac) {
    return {mac[5], mac[4], mac[3], mac[2], mac[1], mac[0]};
}

std::string FormatMac(const MacAddress& mac) {
    char buf[18] = {};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                  mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return std::string(buf);
}

std::string RedactMac(const MacAddress& mac) {
    char buf[18] = {};
    std::snprintf(buf, sizeof(buf), "%02X:%02X:**:**:**:%02X",
                  mac[0], mac[1], mac[5]);
    return std::string(buf);
}

ResolvedSerial ResolveSerial(const uint8_t* priv_buf, size_t priv_len) {
    if (priv_buf != nullptr && priv_len >= kSlot0Offset + kSlotSize) {
        auto parsed = ParseSerialSlot0(priv_buf + kSlot0Offset, kSlotSize);
        if (parsed.has_value()) {
            return {*parsed, "private-slot0"};
        }
    }
    return {kFallbackSerial, "fallback-default"};
}

ResolvedMac ResolveWifiMac(const uint8_t* priv_buf, size_t priv_len) {
    if (priv_buf != nullptr && priv_len >= kSlot1Offset + kSlotSize) {
        auto parsed = ParseFactoryMacSlot(priv_buf + kSlot1Offset, kSlotSize);
        if (parsed.has_value()) {
            return {*parsed, "private-slot1"};
        }
    }
    auto sn = ResolveSerial(priv_buf, priv_len);
    return {DeriveFallbackMac(kWifiPurpose, sn.source, sn.serial), "fallback-derived"};
}

ResolvedMac ResolveBluetoothMac(const uint8_t* priv_buf, size_t priv_len) {
    if (priv_buf != nullptr && priv_len >= kSlot2Offset + kSlotSize) {
        auto parsed = ParseFactoryMacSlot(priv_buf + kSlot2Offset, kSlotSize);
        if (parsed.has_value()) {
            return {*parsed, "private-slot2"};
        }
    }
    auto sn = ResolveSerial(priv_buf, priv_len);
    return {DeriveFallbackMac(kBluetoothPurpose, sn.source, sn.serial), "fallback-derived"};
}

}  // namespace m86::identity
