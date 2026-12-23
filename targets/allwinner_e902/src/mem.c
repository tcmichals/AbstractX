// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
// memcpy and memset by words: newlib-nano's work byte by byte, and every TLP is copied.
#include <stddef.h>
#include <stdint.h>

typedef uint32_t __attribute__((may_alias)) word;

// @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
void* memcpy(void* restrict to, const void* restrict from, size_t n) {
    uint8_t* d = to;
    const uint8_t* s = from;
    if ((((uintptr_t)d ^ (uintptr_t)s) & 3U) == 0U) {   // the core traps on a misaligned word
        while (((uintptr_t)d & 3U) != 0U && n != 0U) { *d++ = *s++; --n; }
        for (; n >= 16U; n -= 16U, d += 16, s += 16) {
            const uint32_t a = ((const word*)s)[0], b = ((const word*)s)[1], c = ((const word*)s)[2], e = ((const word*)s)[3];
            ((word*)d)[0] = a;
            ((word*)d)[1] = b;
            ((word*)d)[2] = c;
            ((word*)d)[3] = e;
        }
        for (; n >= 4U; n -= 4U, d += 4, s += 4) *(word*)d = *(const word*)s;
    }
    while (n != 0U) { *d++ = *s++; --n; }
    return to;
}

// @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md
void* memset(void* to, int value, size_t n) {
    uint8_t* d = to;
    const uint32_t v = (uint8_t)value * 0x01010101U;
    while (((uintptr_t)d & 3U) != 0U && n != 0U) { *d++ = (uint8_t)v; --n; }
    for (; n >= 16U; n -= 16U, d += 16) {
        ((word*)d)[0] = v;
        ((word*)d)[1] = v;
        ((word*)d)[2] = v;
        ((word*)d)[3] = v;
    }
    for (; n >= 4U; n -= 4U, d += 4) *(word*)d = v;
    while (n != 0U) { *d++ = (uint8_t)v; --n; }
    return to;
}
