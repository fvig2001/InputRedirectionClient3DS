/*
 * cpp_proto.h - Circle Pad Pro protocol, as spoken through the ir:USER service (Old 3DS / 2DS).
 *
 * Pure C, no libctru dependency, unit tested on a PC (tests/test_cpp.c).
 *
 * How it works (the same exchange games use): the app asks ir:USER for a connection to device 1 (the Circle
 * Pad Pro). Over it the app sends one small request that starts polling, and from then on the pad sends a
 * report every few milliseconds. The service wraps every report as a packet and puts it in a ring buffer in a
 * shared memory block, from which the app reads it and then releases it.
 *
 * Request (3DS -> pad), 3 bytes:   01  <polling interval in ms>  00
 * Report  (pad -> 3DS), 6 bytes:   10  x7..0  y3..0|x11..8  y11..4  flags  00
 *     x, y   12 bit each, centre 0x800
 *     flags  bits 0-4 battery level, bit 5 ZL not held, bit 6 ZR not held, bit 7 R not held (the pad's own R)
 * Packet around a report in the ring buffer:  A5  <network id>  <size, 1 byte if < 0x40>  payload  <CRC-8>
 *     (CRC-8: polynomial 0x07, start value 0, over all the bytes before it)
 *
 * Shared memory (size CPP_SHARED_SIZE), little endian:
 *     0x00  u32 latest receive error     0x04 u32 latest send error
 *     0x08  u8 connection status (2 = connected)   0x09 trying to connect   0x0A role   0x0B machine id
 *     0x0C  u8 connected (1 = yes)       0x0D network id   0x0E initialized
 *     0x10  receive ring info: u32 begin index, u32 end index, u32 packet count, u32 unknown
 *     0x20  receive ring: CPP_RECV_PACKETS entries of { u32 offset, u32 size }, followed by the data area
 *           (CPP_RECV_BUFFER_SIZE - 8 * CPP_RECV_PACKETS bytes) that the offsets point into, wrapping around
 *
 * Source of the above: the ir:USER and Circle Pad Pro implementation of the Citra / Azahar emulators, which was
 * written from traces of real consoles. It has not been tried against a real Circle Pad Pro by the author.
 */
#ifndef CPP_PROTO_H
#define CPP_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Sizes given to ir:USER when the shared memory is set up */
#define CPP_SHARED_SIZE        0x1000
#define CPP_RECV_BUFFER_SIZE   0x100
#define CPP_RECV_PACKETS       8
#define CPP_SEND_BUFFER_SIZE   0x100
#define CPP_SEND_PACKETS       4
#define CPP_BAUD_RATE          4
#define CPP_DEVICE_ID          1

#define CPP_REQ_CONFIGURE_POLLING  1
#define CPP_RESP_POLL              0x10
#define CPP_POLL_INTERVAL_MS       10

#define CPP_SHM_CONNECTION_STATUS  0x08
#define CPP_SHM_CONNECTED          0x0C
#define CPP_SHM_RING_INFO          0x10
#define CPP_SHM_RING               0x20

typedef struct {
    int     x;            /* -0x7FF..0x7FF, positive = right */
    int     y;            /* -0x7FF..0x7FF, positive = up */
    bool    zl, zr, r;    /* pressed */
    uint8_t battery;      /* 0..31 */
} cpp_report_t;

typedef struct {
    unsigned packets;        /* packets read from the ring */
    unsigned reports;        /* of which valid reports */
    unsigned bad_framing;    /* not a packet (wrong start byte or size) */
    unsigned bad_crc;        /* framing fine, CRC differs (still used: the service already checked the radio data) */
    unsigned unknown;        /* valid packet carrying something else than a report */
} cpp_stats_t;

uint8_t cpp_crc8(const uint8_t *data, size_t len);

/* The 3-byte request that starts polling */
size_t cpp_build_start_request(uint8_t out[3], uint8_t interval_ms);

/* Decodes a 6-byte report. Returns false if it isn't one. */
bool cpp_parse_report(const uint8_t *payload, size_t len, cpp_report_t *out);

/* Strips the packet framing. On success *payload points inside pkt. */
bool cpp_unwrap_packet(const uint8_t *pkt, size_t len, const uint8_t **payload, size_t *payload_len, bool *crc_ok);

/* Reads every packet that is waiting in the receive ring of the shared memory (shared = its base). The newest
 * valid report is stored in *latest and *got is set. Returns how many packets were in the ring: that many must be
 * released with ReleaseReceivedData. stats may be NULL. */
unsigned cpp_drain_ring(const volatile uint8_t *shared, cpp_report_t *latest, bool *got, cpp_stats_t *stats);

/* True when the header says the pad is connected */
bool cpp_header_connected(const volatile uint8_t *shared);

/* Scales a centred 12 bit axis value to +-range (clamped) */
int cpp_scale_axis(int centred, int range);

#endif
