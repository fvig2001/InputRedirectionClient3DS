/* cpp_proto.c - see cpp_proto.h */
#include "cpp_proto.h"

#include <string.h>

uint8_t cpp_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
    }
    return crc;
}

size_t cpp_build_start_request(uint8_t out[3], uint8_t interval_ms)
{
    out[0] = CPP_REQ_CONFIGURE_POLLING;
    out[1] = interval_ms;
    out[2] = 0;
    return 3;
}

bool cpp_parse_report(const uint8_t *p, size_t len, cpp_report_t *out)
{
    if (len < 6 || p[0] != CPP_RESP_POLL)
        return false;
    int x = p[1] | ((p[2] & 0x0F) << 8);
    int y = (p[2] >> 4) | (p[3] << 4);
    out->x = x - 0x800;
    out->y = y - 0x800;
    out->battery = (uint8_t)(p[4] & 0x1F);
    out->zl = !(p[4] & 0x20);
    out->zr = !(p[4] & 0x40);
    out->r  = !(p[4] & 0x80);
    return true;
}

bool cpp_unwrap_packet(const uint8_t *pkt, size_t len, const uint8_t **payload, size_t *payload_len, bool *crc_ok)
{
    if (len < 5 || pkt[0] != 0xA5)
        return false;
    size_t header, size;
    if (pkt[2] & 0x40) {
        header = 4;
        size = ((size_t)(pkt[2] & 0x3F) << 8) | pkt[3];
    } else {
        header = 3;
        size = pkt[2] & 0x3F;
    }
    if (header + size + 1 != len)
        return false;
    *payload = pkt + header;
    *payload_len = size;
    if (crc_ok)
        *crc_ok = cpp_crc8(pkt, len - 1) == pkt[len - 1];
    return true;
}

static uint32_t rd32(const volatile uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool cpp_header_connected(const volatile uint8_t *shared)
{
    return shared[CPP_SHM_CONNECTION_STATUS] == 2 || shared[CPP_SHM_CONNECTED] == 1;
}

unsigned cpp_drain_ring(const volatile uint8_t *shared, cpp_report_t *latest, bool *got, cpp_stats_t *stats)
{
    const uint32_t begin = rd32(shared + CPP_SHM_RING_INFO);
    const uint32_t count = rd32(shared + CPP_SHM_RING_INFO + 8);
    const uint32_t data_base = CPP_SHM_RING + 8 * CPP_RECV_PACKETS;
    const uint32_t data_size = CPP_RECV_BUFFER_SIZE - 8 * CPP_RECV_PACKETS;
    cpp_stats_t local;
    if (!stats)
        stats = &local;

    *got = false;
    if (count == 0)
        return 0;
    if (count > CPP_RECV_PACKETS || begin >= CPP_RECV_PACKETS)
        return 0;                                  /* not (yet) a valid ring */

    for (uint32_t i = 0; i < count; i++) {
        const uint32_t index = (begin + i) % CPP_RECV_PACKETS;
        const uint32_t offset = rd32(shared + CPP_SHM_RING + 8 * index);
        const uint32_t size = rd32(shared + CPP_SHM_RING + 8 * index + 4);
        stats->packets++;
        if (size < 5 || size > 64 || offset >= data_size) {
            stats->bad_framing++;
            continue;
        }
        uint8_t pkt[64];
        for (uint32_t j = 0; j < size; j++)
            pkt[j] = shared[data_base + (offset + j) % data_size];

        const uint8_t *payload;
        size_t payload_len;
        bool crc_ok = false;
        if (!cpp_unwrap_packet(pkt, size, &payload, &payload_len, &crc_ok)) {
            stats->bad_framing++;
            continue;
        }
        if (!crc_ok)
            stats->bad_crc++;
        cpp_report_t report;
        if (cpp_parse_report(payload, payload_len, &report)) {
            *latest = report;
            *got = true;
            stats->reports++;
        } else {
            stats->unknown++;
        }
    }
    return count;
}

int cpp_scale_axis(int centred, int range)
{
    long v = (long)centred * range / 0x7FF;
    if (v > range) v = range;
    if (v < -range) v = -range;
    return (int)v;
}
