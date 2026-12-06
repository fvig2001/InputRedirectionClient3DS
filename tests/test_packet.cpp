// Host-side test: compares the 3DS client's packet encoder (source/packet.c)
// against the reference functions copied from cc3dsfs (cc3dsfs_ref.inc).
//   g++ -O2 -I../source test_packet.cpp ../source/packet.c -o test_packet && ./test_packet
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
extern "C" {
#include "packet.h"
}

static const int TOUCH_SCREEN_WIDTH = 320;
static const int TOUCH_SCREEN_HEIGHT = 240;
#include "cc3dsfs_ref.inc"

static int fails = 0;
#define CHECK(cond, ...) do { if(!(cond)) { fails++; if(fails < 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while(0)

static double rnd(double lo, double hi) { return lo + (hi - lo) * (rand() / (double)RAND_MAX); }

int main() {
    srand(12345);
    long n_cpad = 0, n_cpp = 0, n_touch = 0;

    // Idle values must equal cc3dsfs' idle values.
    CHECK(ir_encode_circle_pad(0, 0) == encode_circle_pad(0, 0, false), "cpad idle");
    CHECK(ir_encode_cpp(0, 0, 0) == encode_cpp(0, 0, false, 0), "cpp idle");
    CHECK(ir_encode_touch(0, 0, false) == encode_touch(0, 0, false), "touch idle");

    // Use float inputs on both sides so rounding is identical.
    for (int i = 0; i < 2000000; i++) {
        float x = (float)rnd(-1, 1), y = (float)rnd(-1, 1);
        uint32_t a = ir_encode_circle_pad(x, y), b = encode_circle_pad(x, y, false);
        CHECK(a == b, "cpad %f %f: %08x vs %08x", x, y, a, b);
        n_cpad++;

        // C-stick: reference has a clamp quirk at the extreme corners (negative x with
        // a large (y-x) wrongly yields 0 instead of 255). Compare only where it is valid
        // (circular range, which is what a real stick produces) and check saturation sanity elsewhere.
        float r = (float)rnd(0, 0.985), t = (float)rnd(0, 6.2831853);
        float cx = r * std::cos(t), cy = r * std::sin(t);
        uint32_t ib = (uint32_t)(rand() % 8) & 6;
        uint32_t c = ir_encode_cpp(cx, cy, ib), d = encode_cpp(cx, cy, false, ib);
        CHECK(c == d, "cpp %f %f ib=%u: %08x vs %08x", cx, cy, ib, c, d);
        n_cpp++;
    }
    // Corner: must saturate, never wrap to 0.
    uint32_t corner = ir_encode_cpp(-1, 1, 0);
    CHECK(((corner >> 24) & 0xFF) == 0xFF, "corner saturates: %08x", corner);

    for (int x = -5; x <= 330; x++)
        for (int y = -5; y <= 250; y++) {
            CHECK(ir_encode_touch(x, y, true) == encode_touch(x, y, true), "touch %d %d", x, y);
            n_touch++;
        }

    // Buttons: libctru KEY bit i  ->  wire bit i, active low.
    CHECK(ir_encode_buttons(0) == 0xFFF, "no buttons");
    for (int b = 0; b < 12; b++)
        CHECK(ir_encode_buttons(1u << b) == (0xFFFu & ~(1u << b)), "button %d", b);
    CHECK(ir_encode_buttons(0xFFFFFFFF) == 0, "all buttons");
    CHECK(ir_encode_buttons(1u << 14 | 1u << 15) == 0xFFF, "ZL/ZR bits must not leak into hidPad");

    // ZR = bit1, ZL = bit2 of the cpp byte 1.
    ir_input_t in; memset(&in, 0, sizeof(in));
    uint8_t pkt[IR_MOTION_FRAME_SIZE];
    in.zr = true; ir_encode_frame(pkt, &in);
    CHECK(pkt[12] == 0x81 && pkt[13] == 0x02, "ZR: %02x %02x", pkt[12], pkt[13]);
    in.zr = false; in.zl = true; ir_encode_frame(pkt, &in);
    CHECK(pkt[13] == 0x04, "ZL: %02x", pkt[13]);

    // HOME combo flag goes to bit 0 of the interface word (+16).
    memset(&in, 0, sizeof(in));
    ir_encode_frame(pkt, &in);
    CHECK(pkt[16] == 0 && pkt[17] == 0, "home off");
    in.home = true; ir_encode_frame(pkt, &in);
    CHECK(pkt[16] == 1 && pkt[17] == 0 && pkt[18] == 0 && pkt[19] == 0, "home on");

    // Neutral frame == frame built from an idle input.
    memset(&in, 0, sizeof(in));
    uint8_t a[IR_FRAME_SIZE], b[IR_FRAME_SIZE];
    ir_encode_frame(a, &in); ir_build_neutral(b);
    CHECK(memcmp(a, b, IR_FRAME_SIZE) == 0, "idle frame == neutral frame");
    static const uint8_t expect_neutral[20] = {0xFF,0x0F,0,0, 0,0,0,0x02, 0xFF,0xF7,0x7F,0, 0x81,0x00,0x80,0x80, 0,0,0,0};
    CHECK(memcmp(b, expect_neutral, 20) == 0, "neutral bytes");

    // Motion layout (README of the Consolizer fork): accel@20, gyro@26, flags@32, little endian.
    ir_motion_t m = {{1, -2, 300}, {-32768, 5, -7}, IR_MOTION_FLAG_ACCEL | IR_MOTION_FLAG_GYRO};
    size_t len = ir_build_packet(pkt, &in, &m);
    CHECK(len == 36, "motion len %zu", len);
    int16_t acc[3], gy[3]; uint32_t fl;
    memcpy(acc, pkt + 20, 6); memcpy(gy, pkt + 26, 6); memcpy(&fl, pkt + 32, 4);
    CHECK(acc[0] == 1 && acc[1] == -2 && acc[2] == 300, "accel bytes");
    CHECK(gy[0] == -32767 && gy[1] == 5 && gy[2] == -7, "gyro bytes (-32768 avoided)");
    CHECK(fl == 3, "flags");
    // No motion / no flags -> plain 20-byte packet.
    CHECK(ir_build_packet(pkt, &in, NULL) == 20, "len 20 without motion");
    m.flags = 0;
    CHECK(ir_build_packet(pkt, &in, &m) == 20, "len 20 with empty flags");

    // Round trip through Luma's Motion_Update remap: wire (x,y,z)=(roll,pitch,yaw) -> hid order (x,z,y).
    // libctru angularRate is {x=roll, z=yaw, y=pitch}, so hid memory must come back unchanged.
    struct { int16_t x, z, y; } hid_in = {111, 222, 333};      // roll, yaw, pitch as HID reports
    m.gyro[0] = hid_in.x; m.gyro[1] = hid_in.y; m.gyro[2] = hid_in.z; m.flags = 3;
    ir_build_packet(pkt, &in, &m);
    int16_t g[3]; memcpy(g, pkt + 26, 6);
    int16_t luma_hid[3] = { g[0], g[2], g[1] };                 // as in input_redirection.c
    CHECK(luma_hid[0] == hid_in.x && luma_hid[1] == hid_in.z && luma_hid[2] == hid_in.y, "gyro remap round-trip");

    printf("%s  (cpad %ld, cpp %ld, touch %ld cases)\n", fails ? "FAILED" : "ALL TESTS PASSED", n_cpad, n_cpp, n_touch);
    return fails ? 1 : 0;
}
