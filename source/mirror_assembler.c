/* mirror_assembler.c - see mirror_assembler.h */
#include "mirror_assembler.h"

#include <string.h>

void bmp_assembler_init(bmp_assembler_t *a)
{
    memset(a->seen, 0, sizeof(a->seen));
    a->frame_id = 0;
    a->got = 0;
    a->highest = -1;
    a->have_id = false;
    a->complete = false;
}

/* frame ids wrap, so compare with a signed difference */
static int32_t id_diff(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b);
}

bmp_asm_result_t bmp_assembler_feed(bmp_assembler_t *a, const bmp_fragment_t *f, const uint8_t *payload)
{
    if (!a->have_id || id_diff(f->frame_id, a->frame_id) > 0) {
        /* first frame, or a newer one: forget whatever was unfinished */
        memset(a->seen, 0, sizeof(a->seen));
        a->frame_id = f->frame_id;
        a->got = 0;
        a->highest = -1;
        a->have_id = true;
        a->complete = false;
    } else if (id_diff(f->frame_id, a->frame_id) < 0) {
        return BMP_ASM_IGNORED;
    }

    if (a->complete || f->index >= BMP_FRAGMENTS_PER_FRAME || a->seen[f->index])
        return BMP_ASM_IGNORED;

    memcpy(a->raw + (size_t)f->index * BMP_FRAGMENT_PAYLOAD, payload, f->payload_len);
    a->seen[f->index] = 1;
    a->got++;
    if ((int)f->index > a->highest)
        a->highest = (int)f->index;

    if (a->got == BMP_FRAGMENTS_PER_FRAME) {
        a->complete = true;
        return BMP_ASM_COMPLETE;
    }
    return BMP_ASM_PARTIAL;
}

bool bmp_assembler_tail_seen(const bmp_assembler_t *a)
{
    return a->highest == BMP_FRAGMENTS_PER_FRAME - 1;
}

bool bmp_assembler_incomplete(const bmp_assembler_t *a)
{
    return a->have_id && !a->complete && a->got > 0;
}

unsigned bmp_assembler_missing(const bmp_assembler_t *a, uint8_t missing[16])
{
    unsigned count = 0;
    memset(missing, 0, 16);
    for (int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++) {
        if (!a->seen[i]) {
            missing[i >> 3] |= (uint8_t)(1u << (i & 7));
            count++;
        }
    }
    return count;
}

void bmp_rotate_to_3ds_fb(const uint8_t *raw, uint16_t *dst)
{
    for (int y = 0; y < BMP_HEIGHT; y++) {
        const uint8_t *row = raw + (size_t)y * BMP_WIDTH * 2;
        for (int x = 0; x < BMP_WIDTH; x++) {
            dst[x * BMP_HEIGHT + (BMP_HEIGHT - 1 - y)] = (uint16_t)(row[2 * x] | (row[2 * x + 1] << 8));
        }
    }
}
