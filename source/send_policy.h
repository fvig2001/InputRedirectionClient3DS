/*
 * send_policy.h - decides when a packet has to go out. Header-only and free of libctru so it can
 * be unit tested on a PC (tests/test_policy.c). Time is given in ticks of any clock; ticks_per_sec
 * says how many make a second.
 *
 * Nothing is sent while nothing changes. Luma applies every packet to the target as it arrives, and
 * the target's receive loop and Wi-Fi are shared with the game, so a constant stream of identical
 * packets only adds load and latency.
 *
 * Exceptions, all rare:
 *  - Continuous values (sticks, motion) are limited to stream_max_hz packets per second.
 *    Buttons, touch, ZL/ZR and HOME are discrete events and are never held back.
 *  - With motion on, the current state is repeated after motion_keepalive_ms of silence, because
 *    Luma hands the sensors back to the real hardware after 500 ms without a motion packet.
 *  - keepalive_ms (off by default) repeats the state when idle.
 */
#ifndef SEND_POLICY_H
#define SEND_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "packet.h"

typedef struct {
    uint8_t  last[IR_MOTION_FRAME_SIZE];
    size_t   last_len;
    bool     have_last;
    uint64_t last_send_tick;
} sender_state_t;

typedef struct {
    uint64_t ticks_per_sec;
    uint32_t stream_max_hz;
    uint32_t motion_keepalive_ms;
    uint32_t keepalive_ms;      /* 0 = off */
    bool     motion_on;
} send_policy_t;

static inline uint64_t policy_ms_to_ticks(const send_policy_t *p, uint32_t ms)
{
    return (uint64_t)ms * p->ticks_per_sec / 1000ULL;
}

static inline bool policy_discrete_changed(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 8) != 0 ||          /* hidPad + touch */
           a[13] != b[13] ||                /* ZR / ZL bits of the C-Stick word */
           memcmp(a + 16, b + 16, 4) != 0;  /* HOME */
}

static inline bool policy_should_send(const send_policy_t *p, const sender_state_t *s,
                                      const uint8_t *pkt, size_t len, uint64_t now)
{
    if (!s->have_last || len != s->last_len)
        return true;

    uint64_t since = now - s->last_send_tick;

    if (memcmp(pkt, s->last, len) != 0) {
        if (policy_discrete_changed(pkt, s->last))
            return true;
        return since >= p->ticks_per_sec / p->stream_max_hz;
    }

    if (p->motion_on && since >= policy_ms_to_ticks(p, p->motion_keepalive_ms))
        return true;
    if (p->keepalive_ms != 0 && since >= policy_ms_to_ticks(p, p->keepalive_ms))
        return true;
    return false;
}

static inline void policy_record_sent(sender_state_t *s, const uint8_t *pkt, size_t len, uint64_t now)
{
    memcpy(s->last, pkt, len);
    s->last_len = len;
    s->have_last = true;
    s->last_send_tick = now;
}

#endif
