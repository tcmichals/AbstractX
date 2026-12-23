// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// @verifies [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
// The E902's memcpy and memset against the host's: every alignment and length around the word loops.
#include <cstdio>
#include <cstring>
#include <initializer_list>

extern "C" {
void* e902_memcpy(void* to, const void* from, size_t n);
void* e902_memset(void* to, int value, size_t n);
}

int main() {
    alignas(16) unsigned char from[128], got[128], want[128];
    for (size_t i = 0; i < sizeof(from); ++i) from[i] = static_cast<unsigned char>(i * 37U + 11U);
    for (size_t d = 0; d < 8; ++d) {
        for (size_t n = 0; n <= 100; ++n) {
            for (size_t s = 0; s < 8; ++s) {
                std::memset(got, 0xA5, sizeof(got));
                std::memset(want, 0xA5, sizeof(want));
                std::memcpy(want + d, from + s, n);
                if (e902_memcpy(got + d, from + s, n) != got + d || std::memcmp(got, want, sizeof(got)) != 0) {
                    std::printf("memcpy to +%zu from +%zu, %zu bytes\n", d, s, n);
                    return 1;
                }
            }
            for (const int v : {0, 0x5A, -1, 0x1FF}) {
                std::memset(got, 0xA5, sizeof(got));
                std::memset(want, 0xA5, sizeof(want));
                std::memset(want + d, v, n);
                if (e902_memset(got + d, v, n) != got + d || std::memcmp(got, want, sizeof(got)) != 0) {
                    std::printf("memset %x to +%zu, %zu bytes\n", static_cast<unsigned>(v), d, n);
                    return 1;
                }
            }
        }
    }
    std::printf("E902 memcpy and memset: PASS\n");
    return 0;
}
