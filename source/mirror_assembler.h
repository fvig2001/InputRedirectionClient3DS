/*
 * mirror_assembler.h - rebuilds a 320x240 frame from UDP fragments (see mirror_proto.h).
 * Pure C, no libctru dependency, unit tested on a PC (tests/test_mirror.c).
 */
#ifndef MIRROR_ASSEMBLER_H
#define MIRROR_ASSEMBLER_H

#include <stdbool.h>
#include <stdint.h>

#include "mirror_proto.h"

typedef struct {
    uint8_t  raw[BMP_FRAME_BYTES];                 /* frame being assembled (row-major RGB565 LE) */
    uint8_t  seen[BMP_FRAGMENTS_PER_FRAME];
    uint32_t frame_id;
    uint32_t got;
    int      highest;                               /* highest fragment index received, -1 = none */
    bool     have_id;
    bool     complete;                              /* this frame_id was already delivered */
} bmp_assembler_t;

typedef enum {
    BMP_ASM_PARTIAL = 0,   /* stored, frame not complete yet */
    BMP_ASM_COMPLETE,      /* this fragment completed the frame: raw[] is ready */
    BMP_ASM_IGNORED        /* duplicate, stale, or already-delivered frame */
} bmp_asm_result_t;

void bmp_assembler_init(bmp_assembler_t *a);

/* Feeds one validated fragment (see bmp_parse_fragment). A fragment of a newer frame drops the
 * unfinished older one; a fragment of an older frame is ignored. */
bmp_asm_result_t bmp_assembler_feed(bmp_assembler_t *a, const bmp_fragment_t *f, const uint8_t *payload);

/* True once the last fragment of the picture has arrived. Fragments of one picture are sent in order,
 * so anything still missing then was lost and can be asked for at once. */
bool bmp_assembler_tail_seen(const bmp_assembler_t *a);

/* True while a picture is partly there (some fragments arrived, not all). */
bool bmp_assembler_incomplete(const bmp_assembler_t *a);

/* Fills missing[16] with one bit per fragment (bit index & 7 of byte index >> 3, 1 = not received yet)
 * and returns how many are missing. */
unsigned bmp_assembler_missing(const bmp_assembler_t *a, uint8_t missing[16]);

/* Converts the row-major, top-left origin frame into the 3DS framebuffer layout used for
 * GSP_RGB565_OES screens: column-major, rotated 90 degrees, i.e. pixel (x, y) is stored at
 * dst[x * 240 + (239 - y)]. dst holds 320*240 u16 (= BMP_FRAME_BYTES). */
void bmp_rotate_to_3ds_fb(const uint8_t *raw_rgb565_le, uint16_t *dst);

#endif
