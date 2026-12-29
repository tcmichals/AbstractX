// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Frame bytes of the FPGA link against zlib and the FPGA's register map.
// @verifies [SPEC-E902-FPGA-01] targets/allwinner_e902/SPECIFICATION.md (crc32 seal intact status)
#undef NDEBUG
#include "asp_tlp64.hpp"
#include "hal/fpga_wire.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    using namespace hal::fpga_wire;
    const uint8_t check[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    assert(crc32(check, 9) == 0xCBF43926U);

    // Bytes made by abstractx-fpga: Tlp(MEM_WR, addr=0x4000000C, tag=7, payload=<I 0x2A), zlib.crc32 little-endian
    const auto t = abstractx::Tlp64::make_mem_write(0x4000000CU, 0x2AU, 7);
    uint8_t f[kTlp];
    std::memcpy(f, &t.wire, kTlp);
    seal(f);
    const uint8_t head[] = {0x02, 0x00, 0x07, 0x01, 0x0C, 0x00, 0x00, 0x40, 0x01, 0x00};
    assert(std::memcmp(f, head, sizeof(head)) == 0);
    assert(f[20] == 0x2A && f[21] == 0 && f[22] == 0 && f[23] == 0);
    assert(intact(f));
    for (size_t bit = 0; bit < kTlp * 8; ++bit) {
        f[bit / 8] ^= static_cast<uint8_t>(1U << (bit % 8));
        assert(!intact(f));
        f[bit / 8] ^= static_cast<uint8_t>(1U << (bit % 8));
    }
    const uint8_t zeros[kTlp] = {};
    assert(!intact(zeros));   // an empty read is not a packet

    const uint8_t idle[] = {0x64, 0x20, 0x00, 0x08}, wait[] = {0x64, 0xF0, 0x01, 0x08}, none[] = {0xFF, 0xFF, 0xFF, 0xFF};
    assert(status(idle).valid && status(idle).waiting == 0 && !status(idle).crc_error && status(idle).ready);
    assert(status(wait).waiting == 1 && status(wait).crc_error && status(wait).overflow);
    assert(!status(none).valid && status(none).waiting == 0);
    std::puts("fpga link wire: ok");
}
