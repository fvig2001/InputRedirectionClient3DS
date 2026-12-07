/* Minimal stand-in for <3ds.h> so mirror.c can be built and run on a PC (tests only). */
#ifndef SHIM_3DS_H
#define SHIM_3DS_H
#include <stdint.h>
#include <time.h>
#define SYSCLOCK_ARM11 268111856ULL
static inline uint64_t svcGetSystemTick(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * SYSCLOCK_ARM11 + (uint64_t)ts.tv_nsec * SYSCLOCK_ARM11 / 1000000000ULL;
}
#endif
