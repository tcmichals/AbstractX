// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Bytes of the FPGA link: commands, CRC, status word. No hardware access, so a host test can use it alone.
// @impl [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md
namespace hal {
namespace fpga_wire {
inline constexpr uint8_t kStatus = 0xA0, kWrite = 0xA1, kRead = 0xA2;
inline constexpr size_t  kTlp = 64, kCrcAt = 60;
// @rule TURN-1 (the host drops it)
inline constexpr size_t  kDummy = 1;            // turnaround byte before read data

// @impl [SPEC-TLP-CRC-01] docs/tier2_contracts/TLP_BUS_SPECIFICATION.md
// IEEE 802.3 (zlib.crc32), a byte at a time: with a table of 1 KB.
inline constexpr std::array<uint32_t, 256> kCrcTable = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1U) != 0 ? (c >> 1) ^ 0xEDB88320U : c >> 1;
        t[i] = c;
    }
    return t;
}();
inline uint32_t crc32(const uint8_t* p, size_t n) noexcept {
    uint32_t c = 0xFFFFFFFFU;
    for (const uint8_t* const end = p + n; p != end; ++p) c = (c >> 8) ^ kCrcTable[(c ^ *p) & 0xFFU];
    return ~c;
}
// @impl [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md (CRC at bytes 60 to 63, little-endian)
inline void seal(uint8_t* f) noexcept {
    const uint32_t c = crc32(f, kCrcAt);
    for (size_t i = 0; i < 4; ++i) f[kCrcAt + i] = static_cast<uint8_t>(c >> (8 * i));
}
inline bool intact(const uint8_t* f) noexcept {
    const uint32_t c = crc32(f, kCrcAt);
    for (size_t i = 0; i < 4; ++i) {
        if (f[kCrcAt + i] != static_cast<uint8_t>(c >> (8 * i))) return false;
    }
    return true;
}
// Status word: 0x64, flags (high nibble: overflow, CRC error, ready, packet waiting), packets waiting, 0x08.
struct Status {
    bool valid{false}, overflow{false}, crc_error{false}, ready{false};   // ready: room for one packet
    uint8_t waiting{0};
};
inline Status status(const uint8_t* s) noexcept {
    const bool ok = s[0] == 0x64 && s[3] == 0x08;
    return {ok, ok && (s[1] & 0x80U) != 0, ok && (s[1] & 0x40U) != 0, ok && (s[1] & 0x20U) != 0, ok ? s[2] : uint8_t{0}};
}
} // namespace fpga_wire
} // namespace hal
