/* packet.c - see packet.h. Encoding logic ported from cc3dsfs (MIT). */
#include "packet.h"
#include <math.h>
#include <string.h>

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFF);
    dst[1] = (uint8_t)((v >> 8) & 0xFF);
    dst[2] = (uint8_t)((v >> 16) & 0xFF);
    dst[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void put_le16(uint8_t *dst, int16_t v)
{
    uint16_t u = (uint16_t)v;
    dst[0] = (uint8_t)(u & 0xFF);
    dst[1] = (uint8_t)(u >> 8);
}

/* Saturating double -> [0, limit]. */
static uint32_t clamp_to(double v, uint32_t limit)
{
    if (v != v || v < 0.0)
        return 0;
    if (v >= (double)limit)
        return limit;
    return (uint32_t)v;
}

static double norm(int raw, double range)
{
    double v = (double)raw / range;
    if (v > 1.0)  v = 1.0;
    if (v < -1.0) v = -1.0;
    return v;
}

/* Active low. libctru's KEY_A..KEY_Y occupy bits 0..11 in the same order as the wire. */
uint32_t ir_encode_buttons(uint32_t keys)
{
    return (~keys) & 0xFFFu;
}

/* X in bits 0-11, Y in bits 12-23, centre 0x800 (0x7FF7FF when exactly idle). */
uint32_t ir_encode_circle_pad(double x, double y)
{
    const double CPAD_BOUND = 0x5D0;
    if (x == 0.0 && y == 0.0)
        return IR_CPAD_NEUTRAL;
    uint32_t ux = clamp_to(x * CPAD_BOUND + 0x800, 0xFFF);
    uint32_t uy = clamp_to(y * CPAD_BOUND + 0x800, 0xFFF);
    return (uy << 12) | ux;
}

/* C-Stick / Circle Pad Pro: 45 degree rotated, IR button bits and the 0x81 header byte. */
uint32_t ir_encode_cpp(double x, double y, uint32_t ir_buttons)
{
    const double CPP_BOUND = 0x7F;
    const double SQRT1_2   = 0.70710678118654752440;
    if (x == 0.0 && y == 0.0 && ir_buttons == 0)
        return IR_CPP_NEUTRAL;
    uint32_t ux = clamp_to(SQRT1_2 * (x + y) * CPP_BOUND + 0x80, 0xFF);
    uint32_t uy = clamp_to(SQRT1_2 * (y - x) * CPP_BOUND + 0x80, 0xFF);
    return (uy << 24) | (ux << 16) | (ir_buttons << 8) | 0x81u;
}

/* Bit 24 = pressed, bits 12-23 = Y (12-bit), bits 0-11 = X (12-bit). */
uint32_t ir_encode_touch(int x, int y, bool pressed)
{
    if (!pressed)
        return IR_TOUCH_NEUTRAL;
    uint32_t cx = (uint32_t)(x < 0 ? 0 : (x > IR_TOUCH_WIDTH  ? IR_TOUCH_WIDTH  : x));
    uint32_t cy = (uint32_t)(y < 0 ? 0 : (y > IR_TOUCH_HEIGHT ? IR_TOUCH_HEIGHT : y));
    uint32_t tx = (0xFFFu * cx) / IR_TOUCH_WIDTH;
    uint32_t ty = (0xFFFu * cy) / IR_TOUCH_HEIGHT;
    return (1u << 24) | (ty << 12) | tx;
}

void ir_encode_frame(uint8_t out[IR_FRAME_SIZE], const ir_input_t *in)
{
    uint32_t ir_buttons = 0;
    if (in->zr) ir_buttons |= 1u << 1;
    if (in->zl) ir_buttons |= 1u << 2;

    put_le32(out + 0,  ir_encode_buttons(in->keys));
    put_le32(out + 4,  ir_encode_touch(in->touch_x, in->touch_y, in->touch));
    put_le32(out + 8,  ir_encode_circle_pad(norm(in->cpad_x, IR_CPAD_RANGE),
                                            norm(in->cpad_y, IR_CPAD_RANGE)));
    put_le32(out + 12, ir_encode_cpp(norm(in->cstick_x, IR_CSTICK_RANGE),
                                     norm(in->cstick_y, IR_CSTICK_RANGE), ir_buttons));
    /* Homebrew can't read the real HOME/POWER buttons; HOME is sent via a combo (see main.c). */
    put_le32(out + 16, in->home ? 1u : 0u);
}

bool ir_encode_motion(uint8_t out[IR_MOTION_EXT_SIZE], const ir_motion_t *m)
{
    uint32_t flags = m->flags & (IR_MOTION_FLAG_ACCEL | IR_MOTION_FLAG_GYRO);
    if (flags == 0)
        return false;
    for (int i = 0; i < 3; i++) {
        int16_t a = m->accel[i];
        int16_t g = m->gyro[i];
        if (g == -32768) g = -32767; /* the 3DS hid code treats -32768 as special */
        put_le16(out + 2 * i, a);
        put_le16(out + 6 + 2 * i, g);
    }
    put_le32(out + 12, flags);
    return true;
}

size_t ir_build_packet(uint8_t out[IR_MOTION_FRAME_SIZE], const ir_input_t *in,
                       const ir_motion_t *motion)
{
    ir_encode_frame(out, in);
    if (motion && ir_encode_motion(out + IR_FRAME_SIZE, motion))
        return IR_MOTION_FRAME_SIZE;
    return IR_FRAME_SIZE;
}

void ir_build_neutral(uint8_t out[IR_FRAME_SIZE])
{
    put_le32(out + 0,  IR_HID_NEUTRAL);
    put_le32(out + 4,  IR_TOUCH_NEUTRAL);
    put_le32(out + 8,  IR_CPAD_NEUTRAL);
    put_le32(out + 12, IR_CPP_NEUTRAL);
    put_le32(out + 16, 0);
}
