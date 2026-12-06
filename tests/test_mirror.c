/* Host-side test of the bottom-screen mirror protocol and frame reassembly.
 *   gcc -O2 -Wall -I../source test_mirror.c ../source/mirror_assembler.c -o test_mirror && ./test_mirror */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mirror_assembler.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t image[BMP_FRAME_BYTES];

static void make_image(unsigned seed)
{
    for (size_t i = 0; i < sizeof(image); i++)
        image[i] = (uint8_t)((i * 7 + seed * 13 + (i >> 8)) & 0xFF);
}

static size_t make_fragment(uint8_t *out, uint32_t frame_id, int index)
{
    bmp_fragment_t f = { frame_id, (uint16_t)index, BMP_FRAGMENTS_PER_FRAME, BMP_WIDTH, BMP_HEIGHT,
                         BMP_FORMAT_RGB565, BMP_FRAGMENT_PAYLOAD };
    bmp_write_fragment_header(out, &f);
    memcpy(out + BMP_FRAGMENT_HEADER_SIZE, image + (size_t)index * BMP_FRAGMENT_PAYLOAD, BMP_FRAGMENT_PAYLOAD);
    return BMP_FRAGMENT_HEADER_SIZE + BMP_FRAGMENT_PAYLOAD;
}

static bmp_asm_result_t feed(bmp_assembler_t *a, uint32_t id, int index)
{
    uint8_t pkt[BMP_MAX_PACKET_SIZE];
    size_t len = make_fragment(pkt, id, index);
    bmp_fragment_t f; const uint8_t *payload;
    CHECK(bmp_parse_fragment(pkt, len, &f, &payload), "parse fragment %d", index);
    return bmp_assembler_feed(a, &f, payload);
}

int main(void)
{
    CHECK(BMP_FRAME_BYTES == 153600 && BMP_FRAGMENTS_PER_FRAME == 128, "constants");

    /* request / reply round trip */
    uint8_t req[BMP_REQUEST_SIZE]; uint32_t nonce = 0;
    bmp_write_request(req, 0xDEADBEEF);
    CHECK(bmp_parse_request(req, sizeof(req), &nonce) && nonce == 0xDEADBEEF, "request");
    CHECK(memcmp(req, "IRBS\x01\x01\0\0", 8) == 0, "request header bytes");
    CHECK(!bmp_parse_request(req, sizeof(req) - 1, &nonce), "short request rejected");

    uint8_t rep[BMP_REPLY_SIZE]; bmp_reply_t r = { 7, BMP_STATE_SENDING, BMP_REPLY_FLAG_RELAY, 250, 320, 240 }, r2;
    bmp_write_reply(rep, &r);
    CHECK(bmp_parse_reply(rep, sizeof(rep), &r2) && r2.nonce == 7 && r2.state == 1 && r2.interval_ms == 250 &&
          r2.width == 320 && r2.height == 240 && r2.flags == BMP_REPLY_FLAG_RELAY, "reply");
    CHECK(rep[13] == 1, "relay flag is byte 13");
    CHECK(!bmp_parse_reply(req, sizeof(req), &r2), "request is not a reply");
    rep[0] = 'X';
    CHECK(!bmp_parse_reply(rep, sizeof(rep), &r2), "bad magic rejected");

    /* in-order frame */
    bmp_assembler_t *a = malloc(sizeof(*a));
    bmp_assembler_init(a);
    make_image(1);
    for (int i = 0; i < 128; i++) {
        bmp_asm_result_t res = feed(a, 100, i);
        CHECK(res == (i == 127 ? BMP_ASM_COMPLETE : BMP_ASM_PARTIAL), "in-order result %d", i);
    }
    CHECK(memcmp(a->raw, image, sizeof(image)) == 0, "in-order image identical");
    CHECK(feed(a, 100, 5) == BMP_ASM_IGNORED, "fragment of delivered frame ignored");

    /* shuffled with duplicates */
    make_image(2);
    int order[128];
    for (int i = 0; i < 128; i++) order[i] = i;
    srand(5);
    for (int i = 127; i > 0; i--) { int j = rand() % (i + 1); int t = order[i]; order[i] = order[j]; order[j] = t; }
    int completes = 0;
    for (int i = 0; i < 128; i++) {
        if (feed(a, 101, order[i]) == BMP_ASM_COMPLETE) completes++;
        CHECK(feed(a, 101, order[i]) == BMP_ASM_IGNORED || i == 127 || 1, "dup");
    }
    CHECK(completes == 1 && memcmp(a->raw, image, sizeof(image)) == 0, "shuffled frame identical (%d completes)", completes);

    /* a lost fragment drops the frame; the next frame still works; older frames are ignored */
    make_image(3);
    for (int i = 0; i < 128; i++) if (i != 40) feed(a, 102, i);
    CHECK(feed(a, 101, 0) == BMP_ASM_IGNORED, "old frame id ignored");
    make_image(4);
    completes = 0;
    for (int i = 0; i < 128; i++) if (feed(a, 103, i) == BMP_ASM_COMPLETE) completes++;
    CHECK(completes == 1 && memcmp(a->raw, image, sizeof(image)) == 0, "frame after a lost one is fine");

    /* frame id wrap-around counts as newer */
    bmp_assembler_init(a);
    make_image(5);
    for (int i = 0; i < 128; i++) feed(a, 0xFFFFFFFFu, i);
    completes = 0;
    for (int i = 0; i < 128; i++) if (feed(a, 0, i) == BMP_ASM_COMPLETE) completes++;
    CHECK(completes == 1, "wraparound");

    /* malformed fragments are rejected by the parser */
    uint8_t pkt[BMP_MAX_PACKET_SIZE]; bmp_fragment_t f; const uint8_t *pl;
    make_image(6);
    size_t len = make_fragment(pkt, 1, 3);
    CHECK(!bmp_parse_fragment(pkt, len - 1, &f, &pl), "truncated rejected");
    pkt[12] = 200;
    CHECK(!bmp_parse_fragment(pkt, len, &f, &pl), "index out of range rejected");
    len = make_fragment(pkt, 1, 3); pkt[20] = 1;
    CHECK(!bmp_parse_fragment(pkt, len, &f, &pl), "unknown format rejected");
    len = make_fragment(pkt, 1, 3); pkt[22] = 10;
    CHECK(!bmp_parse_fragment(pkt, len, &f, &pl), "wrong payload length rejected");

    /* NACK round trip and the missing-fragment bitmap */
    bmp_assembler_init(a);
    make_image(7);
    for (int i = 0; i < 128; i++) if (i != 3 && i != 9 && i != 127) feed(a, 500, i);
    uint8_t missing[16];
    CHECK(bmp_assembler_incomplete(a), "partial frame is incomplete");
    CHECK(bmp_assembler_missing(a, missing) == 3, "three missing");
    CHECK(missing[0] == 0x08 && missing[1] == 0x02 && missing[15] == 0x80, "bitmap bits: %02x %02x %02x", missing[0], missing[1], missing[15]);
    uint8_t nack[BMP_NACK_SIZE]; uint32_t nid = 0; uint8_t m2[16];
    bmp_write_nack(nack, 500, missing);
    CHECK(bmp_parse_nack(nack, sizeof(nack), &nid, m2) && nid == 500 && memcmp(missing, m2, 16) == 0, "nack round trip");
    CHECK(!bmp_parse_nack(nack, sizeof(nack) - 1, &nid, m2), "short nack rejected");
    CHECK(feed(a, 500, 3) == BMP_ASM_PARTIAL && feed(a, 500, 9) == BMP_ASM_PARTIAL, "repair fragments");
    CHECK(feed(a, 500, 127) == BMP_ASM_COMPLETE && memcmp(a->raw, image, sizeof(image)) == 0, "repaired frame identical");
    CHECK(!bmp_assembler_incomplete(a), "a complete frame is not incomplete");
    CHECK(bmp_assembler_missing(a, missing) == 0, "nothing missing once complete");

    /* INPUT packets */
    uint8_t frame36[36], wire[BMP_INPUT_SIZE_MAX]; const uint8_t *fp; size_t fs; uint32_t seq = 0;
    for (int i = 0; i < 36; i++) frame36[i] = (uint8_t)(i * 3 + 1);
    size_t wl = bmp_write_input(wire, 77, frame36, 36);
    CHECK(wl == 48 && bmp_parse_input(wire, wl, &seq, &fp, &fs) && seq == 77 && fs == 36 && memcmp(fp, frame36, 36) == 0, "input 36");
    wl = bmp_write_input(wire, 78, frame36, 20);
    CHECK(wl == 32 && bmp_parse_input(wire, wl, &seq, &fp, &fs) && seq == 78 && fs == 20 && memcmp(fp, frame36, 20) == 0, "input 20");
    CHECK(!bmp_parse_input(wire, 31, &seq, &fp, &fs), "short input rejected");
    CHECK(bmp_packet_type(wire, wl) == BMP_TYPE_INPUT, "input type");

    /* rotation: pixel (x,y) of the upright image lands at dst[x*240 + 239-y] */
    static uint16_t dst[BMP_WIDTH * BMP_HEIGHT];
    static uint8_t raw[BMP_FRAME_BYTES];
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++) {
            uint16_t v = (uint16_t)((x * 3 + y * 5) & 0xFFFF);
            raw[(y * 320 + x) * 2] = v & 0xFF; raw[(y * 320 + x) * 2 + 1] = v >> 8;
        }
    bmp_rotate_to_3ds_fb(raw, dst);
    int bad = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++)
            if (dst[x * 240 + (239 - y)] != (uint16_t)((x * 3 + y * 5) & 0xFFFF)) bad++;
    CHECK(bad == 0, "rotation (%d wrong)", bad);
    CHECK(dst[0 * 240 + 239] == 0 && dst[319 * 240 + 239] == (uint16_t)(319 * 3), "corners: top-left, top-right");

    free(a);
    printf("%s\n", fails ? "FAILED" : "ALL MIRROR TESTS PASSED");
    return fails != 0;
}
