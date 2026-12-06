/*
 * mirror_proto.h - "Bottom screen mirror" protocol between cc3dsfs ("Consolizer")
 * and the 3DS Input Redirection Client.
 *
 * Header-only, plain C99. The very same file is used by both programs
 * (cc3dsfs: include/BottomMirrorProtocol.h, 3DS client: source/mirror_proto.h).
 *
 * Roles
 *   cc3dsfs  (PC)   : listens on UDP BMP_CONTROL_PORT (4952) for requests and sends the bottom
 *                     screen of the capture as image fragments.
 *   3DS client      : binds UDP BMP_IMAGE_PORT (4951). Every BMP_PING_PERIOD_MS it sends a REQUEST
 *                     to <Consolizer IP>:4952 ("are you sending me the bottom screen?"). The REPLY
 *                     tells it whether sending is enabled in cc3dsfs. Fragments arrive on the same
 *                     socket.
 *
 * A 3DS counts as "connected" for cc3dsfs while it keeps sending requests (the last one was less
 * than BMP_CONNECTED_TIMEOUT_MS ago) from the IP configured as "3DS slave console" in cc3dsfs.
 * Only then does cc3dsfs send images, to the address the request came from.
 *
 * All integers are little endian.
 *
 * Common header (8 bytes)
 *   +0  u8[4] magic "IRBS"
 *   +4  u8    version (BMP_VERSION)
 *   +5  u8    type    (BMP_TYPE_*)
 *   +6  u16   reserved (0)
 *
 * REQUEST   3DS -> PC   (12 bytes)   common header + u32 nonce
 * REPLY     PC -> 3DS   (20 bytes)   common header +
 *   +8  u32 nonce (copied from the request)
 *   +12 u8  state  (BMP_STATE_*)
 *   +13 u8  reserved
 *   +14 u16 interval_ms  (send interval configured in cc3dsfs, 1..5000)
 *   +16 u16 width  (320)
 *   +18 u16 height (240)
 * FRAGMENT  PC -> 3DS   (24 + payload_len bytes)   common header +
 *   +8  u32 frame_id      (increments by 1 per frame; wraps)
 *   +12 u16 frag_index    (0 .. frag_count-1)
 *   +14 u16 frag_count    (BMP_FRAGMENTS_PER_FRAME)
 *   +16 u16 width         (320)
 *   +18 u16 height        (240)
 *   +20 u8  format        (BMP_FORMAT_RGB565)
 *   +21 u8  reserved
 *   +22 u16 payload_len   (BMP_FRAGMENT_PAYLOAD for every fragment of a 320x240 RGB565 frame)
 *   +24 ... payload       (bytes [frag_index * 1200, ...) of the raw frame)
 *
 * Raw frame (format 0): 320x240 pixels, row-major, top-left origin (the 3DS bottom screen as the
 * user sees it, upright), 16 bit RGB565 little endian (R in the top 5 bits). 153600 bytes.
 * A frame with a missing fragment is dropped by the receiver (no retransmission).
 */
#ifndef BMP_MIRROR_PROTOCOL_H
#define BMP_MIRROR_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BMP_IMAGE_PORT            4951   /* 3DS receives images here */
#define BMP_CONTROL_PORT          4952   /* cc3dsfs receives requests here */
#define BMP_VERSION               1

#define BMP_TYPE_REQUEST          1
#define BMP_TYPE_REPLY            2
#define BMP_TYPE_FRAGMENT         3

#define BMP_STATE_DISABLED        0      /* sending is turned off in cc3dsfs */
#define BMP_STATE_SENDING         1      /* enabled, and this 3DS is the configured slave */
#define BMP_STATE_IP_MISMATCH     2      /* enabled, but this 3DS is not the configured slave IP */
#define BMP_STATE_NO_VIDEO        3      /* enabled and matching, but cc3dsfs has no 3DS video */

#define BMP_COMMON_HEADER_SIZE    8
#define BMP_REQUEST_SIZE          12
#define BMP_REPLY_SIZE            20
#define BMP_FRAGMENT_HEADER_SIZE  24
#define BMP_FRAGMENT_PAYLOAD      1200
#define BMP_MAX_PACKET_SIZE       (BMP_FRAGMENT_HEADER_SIZE + BMP_FRAGMENT_PAYLOAD)

#define BMP_WIDTH                 320
#define BMP_HEIGHT                240
#define BMP_FORMAT_RGB565         0
#define BMP_BYTES_PER_PIXEL       2
#define BMP_FRAME_BYTES           (BMP_WIDTH * BMP_HEIGHT * BMP_BYTES_PER_PIXEL)        /* 153600 */
#define BMP_FRAGMENTS_PER_FRAME   ((BMP_FRAME_BYTES + BMP_FRAGMENT_PAYLOAD - 1) / BMP_FRAGMENT_PAYLOAD) /* 128 */

#define BMP_MIN_INTERVAL_MS       1
#define BMP_MAX_INTERVAL_MS       5000
#define BMP_PING_PERIOD_MS        1000   /* 3DS: how often it asks */
#define BMP_CONNECTED_TIMEOUT_MS  3500   /* PC: a 3DS is connected if it asked this recently */

typedef struct {
    uint32_t nonce;
    uint8_t  state;
    uint16_t interval_ms;
    uint16_t width;
    uint16_t height;
} bmp_reply_t;

typedef struct {
    uint32_t frame_id;
    uint16_t index;
    uint16_t count;
    uint16_t width;
    uint16_t height;
    uint8_t  format;
    uint16_t payload_len;
} bmp_fragment_t;

static inline void bmp_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static inline void bmp_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static inline uint16_t bmp_get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static inline uint32_t bmp_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void bmp_write_common(uint8_t *out, uint8_t type)
{
    out[0] = 'I'; out[1] = 'R'; out[2] = 'B'; out[3] = 'S';
    out[4] = BMP_VERSION;
    out[5] = type;
    out[6] = 0; out[7] = 0;
}

/* Returns the packet type, or 0 if the buffer is not a valid packet of this protocol. */
static inline int bmp_packet_type(const uint8_t *buf, size_t len)
{
    if (len < BMP_COMMON_HEADER_SIZE)
        return 0;
    if (buf[0] != 'I' || buf[1] != 'R' || buf[2] != 'B' || buf[3] != 'S')
        return 0;
    if (buf[4] != BMP_VERSION)
        return 0;
    if (buf[5] < BMP_TYPE_REQUEST || buf[5] > BMP_TYPE_FRAGMENT)
        return 0;
    return buf[5];
}

/* REQUEST */
static inline size_t bmp_write_request(uint8_t out[BMP_REQUEST_SIZE], uint32_t nonce)
{
    bmp_write_common(out, BMP_TYPE_REQUEST);
    bmp_put32(out + 8, nonce);
    return BMP_REQUEST_SIZE;
}

static inline int bmp_parse_request(const uint8_t *buf, size_t len, uint32_t *nonce)
{
    if (bmp_packet_type(buf, len) != BMP_TYPE_REQUEST || len < BMP_REQUEST_SIZE)
        return 0;
    *nonce = bmp_get32(buf + 8);
    return 1;
}

/* REPLY */
static inline size_t bmp_write_reply(uint8_t out[BMP_REPLY_SIZE], const bmp_reply_t *r)
{
    bmp_write_common(out, BMP_TYPE_REPLY);
    bmp_put32(out + 8, r->nonce);
    out[12] = r->state;
    out[13] = 0;
    bmp_put16(out + 14, r->interval_ms);
    bmp_put16(out + 16, r->width);
    bmp_put16(out + 18, r->height);
    return BMP_REPLY_SIZE;
}

static inline int bmp_parse_reply(const uint8_t *buf, size_t len, bmp_reply_t *r)
{
    if (bmp_packet_type(buf, len) != BMP_TYPE_REPLY || len < BMP_REPLY_SIZE)
        return 0;
    r->nonce = bmp_get32(buf + 8);
    r->state = buf[12];
    r->interval_ms = bmp_get16(buf + 14);
    r->width = bmp_get16(buf + 16);
    r->height = bmp_get16(buf + 18);
    return 1;
}

/* FRAGMENT. The caller copies the payload to out + BMP_FRAGMENT_HEADER_SIZE. */
static inline void bmp_write_fragment_header(uint8_t out[BMP_FRAGMENT_HEADER_SIZE], const bmp_fragment_t *f)
{
    bmp_write_common(out, BMP_TYPE_FRAGMENT);
    bmp_put32(out + 8, f->frame_id);
    bmp_put16(out + 12, f->index);
    bmp_put16(out + 14, f->count);
    bmp_put16(out + 16, f->width);
    bmp_put16(out + 18, f->height);
    out[20] = f->format;
    out[21] = 0;
    bmp_put16(out + 22, f->payload_len);
}

/* Validates everything a receiver needs: sizes, bounds, and that this is a 320x240 RGB565 frame
 * whose fragment has exactly the expected length. On success *payload points inside buf. */
static inline int bmp_parse_fragment(const uint8_t *buf, size_t len, bmp_fragment_t *f, const uint8_t **payload)
{
    if (bmp_packet_type(buf, len) != BMP_TYPE_FRAGMENT || len < BMP_FRAGMENT_HEADER_SIZE)
        return 0;
    f->frame_id = bmp_get32(buf + 8);
    f->index = bmp_get16(buf + 12);
    f->count = bmp_get16(buf + 14);
    f->width = bmp_get16(buf + 16);
    f->height = bmp_get16(buf + 18);
    f->format = buf[20];
    f->payload_len = bmp_get16(buf + 22);

    if (f->width != BMP_WIDTH || f->height != BMP_HEIGHT || f->format != BMP_FORMAT_RGB565)
        return 0;
    if (f->count != BMP_FRAGMENTS_PER_FRAME || f->index >= f->count)
        return 0;
    {
        size_t offset = (size_t)f->index * BMP_FRAGMENT_PAYLOAD;
        size_t expected = BMP_FRAME_BYTES - offset;
        if (expected > BMP_FRAGMENT_PAYLOAD)
            expected = BMP_FRAGMENT_PAYLOAD;
        if (f->payload_len != expected)
            return 0;
    }
    if (len != (size_t)BMP_FRAGMENT_HEADER_SIZE + f->payload_len)
        return 0;
    *payload = buf + BMP_FRAGMENT_HEADER_SIZE;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif
