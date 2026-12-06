/*
 * packet.h - Input Redirection packet encoding (cc3dsfs / Luma3DS format)
 *
 * Pure C, no libctru dependency, so it can be unit-tested on a PC.
 * Encoding functions are ported from cc3dsfs (MIT, (c) 2024 Lorenzooone):
 *   source/InputRedirection.cpp  (encode_frame, encode_motion, ...)
 *
 * Wire format (little endian, UDP port 4950):
 *   +0  u32  hidPad      active-low buttons (pressed = 0), bits 0..11 =
 *                        A B Select Start Right Left Up Down R L X Y
 *                        (0xFFF = nothing pressed)
 *   +4  u32  touch       0x2000000 = no touch, else bit24 | (y12 << 12) | x12
 *   +8  u32  circlePad   (y12 << 12) | x12, centre 0x7FF7FF
 *   +12 u32  cpp         (cy8 << 24) | (cx8 << 16) | (irButtons << 8) | 0x81
 *                        irButtons: bit1 = ZR, bit2 = ZL.  Neutral = 0x80800081
 *   +16 u32  interface   bit0 HOME, bit1 POWER, bit2 POWER long (bit0 used for the HOME combo)
 * Extended 36-byte frame (Luma3DS "Consolizer" fork) appends:
 *   +20 s16[3] accelerometer x, y, z                 (raw HID units)
 *   +26 s16[3] gyroscope x(roll), y(pitch), z(yaw)   (raw HID units)
 *   +32 u32    flags: bit0 accel valid, bit1 gyro valid
 */
#ifndef IR_PACKET_H
#define IR_PACKET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define IR_PORT                4950
#define IR_FRAME_SIZE          20
#define IR_MOTION_EXT_SIZE     16
#define IR_MOTION_FRAME_SIZE   (IR_FRAME_SIZE + IR_MOTION_EXT_SIZE)

#define IR_TOUCH_WIDTH         320
#define IR_TOUCH_HEIGHT        240

#define IR_MOTION_FLAG_ACCEL   0x1u
#define IR_MOTION_FLAG_GYRO    0x2u

/* Neutral (idle) values of each 32-bit field. */
#define IR_HID_NEUTRAL         0x00000FFFu
#define IR_TOUCH_NEUTRAL       0x02000000u
#define IR_CPAD_NEUTRAL        0x007FF7FFu
#define IR_CPP_NEUTRAL         0x80800081u

/* Physical stick ranges, used to normalise 3DS raw values to [-1, 1].
 * Circle Pad: about +-156. C-Stick / Circle Pad Pro: about +-145.
 * Anything above the range simply saturates. Tweak if a stick feels off. */
#define IR_CPAD_RANGE          156.0
#define IR_CSTICK_RANGE        145.0

/* Everything the client reads from the local console in one tick. */
typedef struct {
    uint32_t keys;      /* libctru KEY_* mask: bits 0..11 are A..Y, same order as the wire */
    bool     touch;     /* stylus down */
    int      touch_x;   /* 0..319 */
    int      touch_y;   /* 0..239 */
    int      cpad_x;    /* raw circle pad, +x right (about -156..156) */
    int      cpad_y;    /* raw circle pad, +y up */
    int      cstick_x;  /* raw C-Stick / Circle Pad Pro right stick */
    int      cstick_y;
    bool     zl;
    bool     zr;
    bool     home;      /* HOME press, sent in the interface word (bit 0) */
} ir_input_t;

/* Raw motion, exactly as the HID service reports it ("sent as is"). */
typedef struct {
    int16_t  accel[3];  /* x, y, z */
    int16_t  gyro[3];   /* x (roll), y (pitch), z (yaw) */
    uint32_t flags;     /* IR_MOTION_FLAG_* */
} ir_motion_t;

uint32_t ir_encode_buttons(uint32_t keys);
uint32_t ir_encode_circle_pad(double x, double y);
uint32_t ir_encode_cpp(double x, double y, uint32_t ir_buttons);
uint32_t ir_encode_touch(int x, int y, bool pressed);

/* 20-byte frame. */
void   ir_encode_frame(uint8_t out[IR_FRAME_SIZE], const ir_input_t *in);
/* 16-byte motion extension. Returns false (writes nothing) when no flag is set. */
bool   ir_encode_motion(uint8_t out[IR_MOTION_EXT_SIZE], const ir_motion_t *m);
/* Full packet: 20 bytes, or 36 when motion != NULL and carries valid data.
 * Returns the number of bytes to send. */
size_t ir_build_packet(uint8_t out[IR_MOTION_FRAME_SIZE], const ir_input_t *in,
                       const ir_motion_t *motion);
/* Idle frame (all released, sticks centred, no touch). Always 20 bytes. */
void   ir_build_neutral(uint8_t out[IR_FRAME_SIZE]);

#endif
