/* Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * __atomic_* calls for a core without the A extension: interrupts masked around a plain access.
 * Atomic on this core only, not against Linux.
 * @impl [SPEC-E902-ARCH-01] targets/allwinner_e902/SPECIFICATION.md */
#include <stdbool.h>
#include <stdint.h>

static inline uint32_t lock(void)
{
    uint32_t f;
    __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(f) :: "memory");
    return f;
}

static inline void unlock(uint32_t f)
{
    __asm__ volatile("" ::: "memory");
    if (f & 8U)
        __asm__ volatile("csrsi mstatus, 8" ::: "memory");
}

#define RMW(name, n, T, expr)                                    \
    T __atomic_##name##_##n(volatile void *p, T v, int mo)       \
    {                                                            \
        (void)mo;                                                \
        const uint32_t f = lock();                               \
        const T old = *(volatile T *)p;                          \
        *(volatile T *)p = (T)(expr);                            \
        unlock(f);                                               \
        return old;                                              \
    }

#define SIZE(n, T)                                                                           \
    RMW(exchange, n, T, v)                                                                   \
    RMW(fetch_add, n, T, old + v)                                                            \
    RMW(fetch_sub, n, T, old - v)                                                            \
    RMW(fetch_and, n, T, old & v)                                                            \
    RMW(fetch_or, n, T, old | v)                                                             \
    RMW(fetch_xor, n, T, old ^ v)                                                            \
    bool __atomic_compare_exchange_##n(volatile void *p, void *e, T d, bool w, int s, int x) \
    {                                                                                        \
        (void)w; (void)s; (void)x;                                                           \
        const uint32_t f = lock();                                                           \
        const T cur = *(volatile T *)p;                                                      \
        const bool ok = cur == *(T *)e;                                                      \
        if (ok)                                                                              \
            *(volatile T *)p = d;                                                            \
        else                                                                                 \
            *(T *)e = cur;                                                                   \
        unlock(f);                                                                           \
        return ok;                                                                           \
    }

SIZE(1, uint8_t)
SIZE(2, uint16_t)
SIZE(4, unsigned int)   /* the type the compiler expects */

bool __atomic_test_and_set(volatile void *p, int mo)
{
    return __atomic_exchange_1(p, 1, mo) != 0;
}
