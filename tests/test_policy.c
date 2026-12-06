/* Host test of the send policy. gcc -O2 -Wall -I../source test_policy.c ../source/packet.c -o test_policy -lm */
#include <stdio.h>
#include "send_policy.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MS(n) ((uint64_t)(n) * 1000)           /* 1 tick = 1 microsecond */

static send_policy_t pol = { 1000000, 120, 200, 0, false };

/* Simulates polling every 4 ms for `ms` milliseconds; returns packets sent. input() gives the state at time t. */
typedef void (*input_fn)(ir_input_t *in, ir_motion_t *m, int t_ms);

static int run(input_fn fn, int ms, bool motion, uint32_t keepalive)
{
    sender_state_t s; memset(&s, 0, sizeof(s));
    pol.motion_on = motion; pol.keepalive_ms = keepalive;
    int sent = 0;
    for (int t = 0; t < ms; t += 4) {
        ir_input_t in; memset(&in, 0, sizeof(in));
        ir_motion_t m = { {0,0,0}, {0,0,0}, IR_MOTION_FLAG_ACCEL | IR_MOTION_FLAG_GYRO };
        fn(&in, &m, t);
        uint8_t pkt[IR_MOTION_FRAME_SIZE];
        size_t len = ir_build_packet(pkt, &in, motion ? &m : NULL);
        if (policy_should_send(&pol, &s, pkt, len, MS(t))) { policy_record_sent(&s, pkt, len, MS(t)); sent++; }
    }
    return sent;
}

static void idle(ir_input_t *in, ir_motion_t *m, int t) { (void)in; (void)m; (void)t; }
static void hold_a(ir_input_t *in, ir_motion_t *m, int t) { (void)m; if (t >= 100) in->keys = 1; }
static void tap_b(ir_input_t *in, ir_motion_t *m, int t) { (void)m; if (t >= 100 && t < 300) in->keys = 2; }
static void stick_hold(ir_input_t *in, ir_motion_t *m, int t) { (void)m; if (t >= 100) { in->cpad_x = 100; in->cpad_y = 40; } }
static void stick_sweep(ir_input_t *in, ir_motion_t *m, int t) { (void)m; in->cpad_x = (t / 4) % 150; }
static void gyro_noise(ir_input_t *in, ir_motion_t *m, int t) { (void)in; m->gyro[0] = (int16_t)(t / 4); }

int main(void)
{
    CHECK(run(idle, 5000, false, 0) == 1, "idle without motion: only the first packet");
    CHECK(run(hold_a, 5000, false, 0) == 2, "holding A sends press only (got %d)", run(hold_a, 5000, false, 0));
    CHECK(run(tap_b, 5000, false, 0) == 3, "tap = first + press + release (got %d)", run(tap_b, 5000, false, 0));
    CHECK(run(stick_hold, 5000, false, 0) == 2, "steady stick sends once");
    int sweep = run(stick_sweep, 2000, false, 0);
    CHECK(sweep <= 2000 * 120 / 1000 + 2 && sweep > 100, "moving stick limited to ~120/s (got %d in 2s)", sweep);
    int idle_m = run(idle, 5000, true, 0);
    CHECK(idle_m >= 24 && idle_m <= 26, "motion keepalive every 200 ms while idle (got %d in 5s)", idle_m);
    CHECK(run(idle, 5000, false, 1000) == 5, "optional keepalive 1000 ms (got %d)", run(idle, 5000, false, 1000));
    int gyro = run(gyro_noise, 2000, true, 0);
    CHECK(gyro <= 2000 * 120 / 1000 + 2, "changing gyro limited (got %d)", gyro);

    /* a button must never wait for the stream limiter */
    sender_state_t s; memset(&s, 0, sizeof(s)); pol.motion_on = false; pol.keepalive_ms = 0;
    ir_input_t in; memset(&in, 0, sizeof(in)); uint8_t a[36], b[36];
    size_t la = ir_build_packet(a, &in, NULL);
    policy_record_sent(&s, a, la, MS(1000));
    in.cpad_x = 50; size_t lb = ir_build_packet(b, &in, NULL);
    CHECK(!policy_should_send(&pol, &s, b, lb, MS(1002)), "stick change 2 ms after a send is held back");
    in.keys = 1; lb = ir_build_packet(b, &in, NULL);
    CHECK(policy_should_send(&pol, &s, b, lb, MS(1002)), "button change 2 ms after a send goes out at once");
    in.keys = 0; in.zl = true; lb = ir_build_packet(b, &in, NULL);
    CHECK(policy_should_send(&pol, &s, b, lb, MS(1002)), "ZL change goes out at once");
    in.zl = false; in.home = true; lb = ir_build_packet(b, &in, NULL);
    CHECK(policy_should_send(&pol, &s, b, lb, MS(1002)), "HOME change goes out at once");
    in.home = false; in.touch = true; in.touch_x = 5; in.touch_y = 5; lb = ir_build_packet(b, &in, NULL);
    CHECK(policy_should_send(&pol, &s, b, lb, MS(1002)), "touch change goes out at once");

    printf("%s\n", fails ? "FAILED" : "ALL POLICY TESTS PASSED");
    return fails != 0;
}
