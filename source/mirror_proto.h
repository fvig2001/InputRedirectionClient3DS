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
 *                     to <Consolizer IP>:4952 ("may I be the slave? are you sending me the bottom
 *                     screen?"). The REPLY tells it whether it was accepted. Fragments arrive on the
 *                     same socket.
 *
 * A 3DS counts as "connected" for cc3dsfs while it keeps sending requests (the last one was less
 * than BMP_CONNECTED_TIMEOUT_MS ago). The first 3DS that asks while no slave is connected becomes the
 * "3DS slave console" (its address is stored in cc3dsfs' settings), unless that automatic choice is switched
 * off there, in which case only the address set by hand is accepted. Images go to the address the request
 * came from.
 *
 * There is no switch for this in cc3dsfs: the 3DS decides. While it keeps asking, it is the slave: cc3dsfs sends it
 * the picture and pauses its own input redirection, because Luma applies every input packet it gets, from whoever
 * sends it, and every packet holds the complete state, so two senders aimed at the same 3DS overwrite each other.
 * When the 3DS stops (it says BYE, or just stops asking), cc3dsfs resumes by itself.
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
 *   +13 u8  reserved (0)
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
 * NACK     3DS -> PC   (28 bytes)   common header +   (asks for the fragments of a picture that are missing)
 *   +8  u32 frame_id
 *   +12 u8[16] missing: bit (index & 7) of byte (index >> 3) is 1 if that fragment hasn't arrived
 * BYE       3DS -> PC   (12 bytes)   common header + u32 nonce. "I am done": cc3dsfs stops sending and resumes
 *                                  its own input redirection at once (without it, after BMP_CONNECTED_TIMEOUT_MS).
 *
 * Raw frame (format 0): 320x240 pixels, row-major, top-left origin (the 3DS bottom screen as the
 * user sees it, upright), 16 bit RGB565 little endian (R in the top 5 bits). 153600 bytes.
 * Lost fragments: the receiver (3DS) asks for what is missing with a NACK as soon as the last fragment of a
 * picture has arrived, or when the picture stopped growing (BMP_NACK_IDLE_MS). It asks again only when the
 * repair had time to arrive (BMP_NACK_REPEAT_BASE_MS plus BMP_NACK_REPEAT_PER_FRAGMENT_MS for each fragment it
 * asked for) AND nothing is arriving any more: asking while the repair is still on its way makes the sender
 * send everything twice, which adds load and causes more loss. At most BMP_NACK_MAX_ROUNDS requests per
 * picture. The sender resends the fragments, and holds off the next picture for BMP_REPAIR_HOLD_MS after a
 * picture (BMP_REPAIR_HOLD_NACK_MS plus BMP_REPAIR_HOLD_PER_FRAGMENT_MS per fragment after each NACK) so the
 * repair isn't cut short: the receiver drops an unfinished picture when the next one starts.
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
#define BMP_TYPE_NACK             4
#define BMP_TYPE_BYE              5

#define BMP_STATE_UNUSED          0      /* (was: sending turned off in cc3dsfs; there is no such switch any more) */
#define BMP_STATE_SENDING         1      /* this 3DS is the slave: its picture is being sent */
#define BMP_STATE_IP_MISMATCH     2      /* not accepted: another 3DS is the slave, or automatic slave address is off */
#define BMP_STATE_NO_VIDEO        3      /* this 3DS is the slave, but cc3dsfs has no 3DS video */

#define BMP_COMMON_HEADER_SIZE    8
#define BMP_REQUEST_SIZE          12
#define BMP_REPLY_SIZE            20
#define BMP_NACK_SIZE             28
#define BMP_BYE_SIZE              12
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
#define BMP_NACK_IDLE_MS          25     /* 3DS: ask for missing fragments after this long without news */
#define BMP_NACK_REPEAT_BASE_MS   30     /* 3DS: ask again no sooner than this + ... */
#define BMP_NACK_REPEAT_PER_FRAGMENT_MS 2 /* ... this per fragment asked for last time (the time the repair takes to arrive) */
#define BMP_NACK_MAX_ROUNDS       5      /* 3DS: at most this many requests per picture */
#define BMP_REPAIR_HOLD_MS        30     /* PC: after a picture, wait this long before the next one (repair window) */
#define BMP_REPAIR_HOLD_NACK_MS   60     /* PC: after a repair request, wait this + ... */
#define BMP_REPAIR_HOLD_PER_FRAGMENT_MS 2 /* ... this per fragment asked for, before the next picture */

typedef struct {
    uint32_t nonce;
    uint8_t  state;
    uint8_t  flags;          /* reserved, 0 */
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
    if (buf[5] < BMP_TYPE_REQUEST || buf[5] > BMP_TYPE_BYE)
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
    out[13] = r->flags;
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
    r->flags = buf[13];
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

/* NACK */
static inline size_t bmp_write_nack(uint8_t out[BMP_NACK_SIZE], uint32_t frame_id, const uint8_t missing[16])
{
    int i;
    bmp_write_common(out, BMP_TYPE_NACK);
    bmp_put32(out + 8, frame_id);
    for (i = 0; i < 16; i++)
        out[12 + i] = missing[i];
    return BMP_NACK_SIZE;
}

static inline int bmp_parse_nack(const uint8_t *buf, size_t len, uint32_t *frame_id, uint8_t missing[16])
{
    int i;
    if (bmp_packet_type(buf, len) != BMP_TYPE_NACK || len < BMP_NACK_SIZE)
        return 0;
    *frame_id = bmp_get32(buf + 8);
    for (i = 0; i < 16; i++)
        missing[i] = buf[12 + i];
    return 1;
}

/* BYE */
static inline size_t bmp_write_bye(uint8_t out[BMP_BYE_SIZE], uint32_t nonce)
{
    bmp_write_common(out, BMP_TYPE_BYE);
    bmp_put32(out + 8, nonce);
    return BMP_BYE_SIZE;
}

static inline int bmp_parse_bye(const uint8_t *buf, size_t len, uint32_t *nonce)
{
    if (bmp_packet_type(buf, len) != BMP_TYPE_BYE || len < BMP_BYE_SIZE)
        return 0;
    *nonce = bmp_get32(buf + 8);
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif
