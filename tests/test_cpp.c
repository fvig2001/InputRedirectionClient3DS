/* Host-side test of the Circle Pad Pro protocol code. The test plays the part of the ir:USER service and of the
 * pad: it builds reports and wraps them into the shared memory ring the way the service does (the logic follows
 * the Citra / Azahar implementation), and checks that cpp_proto.c reads everything back.
 *   gcc -O2 -Wall -Wextra -I../source test_cpp.c ../source/cpp_proto.c -o test_cpp && ./test_cpp */
#include <stdio.h>
#include <string.h>
#include "cpp_proto.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t shm[CPP_SHARED_SIZE];

static void w32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t r32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

/* ---- the service side ---- */
static void service_init(void)
{
    memset(shm, 0, sizeof(shm));
    shm[0x0E] = 1;                                 /* initialized */
}

static void service_connect(void)
{
    shm[CPP_SHM_CONNECTION_STATUS] = 2;
    shm[0x0A] = 2;
    shm[CPP_SHM_CONNECTED] = 1;
}

/* BufferManager::Put */
static int service_put(const uint8_t *packet, uint32_t size)
{
    uint8_t *info = shm + CPP_SHM_RING_INFO;
    uint32_t begin = r32(info), end = r32(info + 4), count = r32(info + 8);
    const uint32_t max_data = CPP_RECV_BUFFER_SIZE - 8 * CPP_RECV_PACKETS;
    uint32_t write_offset;
    if (count == CPP_RECV_PACKETS)
        return 0;
    if (count == 0) {
        write_offset = 0;
        if (size > max_data) return 0;
    } else {
        uint32_t last_index = (end + CPP_RECV_PACKETS - 1) % CPP_RECV_PACKETS;
        uint32_t first_offset = r32(shm + CPP_SHM_RING + 8 * begin);
        uint32_t last_offset = r32(shm + CPP_SHM_RING + 8 * last_index), last_size = r32(shm + CPP_SHM_RING + 8 * last_index + 4);
        write_offset = (last_offset + last_size) % max_data;
        uint32_t free_space = (first_offset + max_data - write_offset) % max_data;
        if (size > free_space) return 0;
    }
    w32(shm + CPP_SHM_RING + 8 * end, write_offset);
    w32(shm + CPP_SHM_RING + 8 * end + 4, size);
    for (uint32_t i = 0; i < size; i++)
        shm[CPP_SHM_RING + 8 * CPP_RECV_PACKETS + (write_offset + i) % max_data] = packet[i];
    end = (end + 1) % CPP_RECV_PACKETS;
    count++;
    w32(info + 4, end);
    w32(info + 8, count);
    return 1;
}

/* BufferManager::Release (what ReleaseReceivedData does) */
static void service_release(uint32_t n)
{
    uint8_t *info = shm + CPP_SHM_RING_INFO;
    uint32_t begin = r32(info), count = r32(info + 8);
    if (count < n) return;
    w32(info, (begin + n) % CPP_RECV_PACKETS);
    w32(info + 8, count - n);
}

/* IR_USER::PutToReceive */
static int service_put_payload(const uint8_t *payload, size_t size)
{
    uint8_t pkt[80]; size_t n = 0;
    pkt[n++] = 0xA5;
    pkt[n++] = shm[0x0D];
    if (size < 0x40) pkt[n++] = (uint8_t)size;
    else { pkt[n++] = (uint8_t)((size >> 8) | 0x40); pkt[n++] = (uint8_t)size; }
    memcpy(pkt + n, payload, size); n += size;
    pkt[n] = cpp_crc8(pkt, n); n++;
    return service_put(pkt, (uint32_t)n);
}

/* ---- the pad side (ExtraHID::SendHIDStatus) ---- */
static void pad_report(uint8_t out[6], int x, int y, int zl, int zr, int r)
{
    uint32_t cs = 0x10 | ((uint32_t)(x + 0x800) << 8) | ((uint32_t)(y + 0x800) << 20);
    w32(out, cs);
    out[4] = 0x1F | (zl ? 0 : 0x20) | (zr ? 0 : 0x40) | (r ? 0 : 0x80);
    out[5] = 0;
}

int main(void)
{
    /* request */
    uint8_t req[3];
    CHECK(cpp_build_start_request(req, 10) == 3 && req[0] == 1 && req[1] == 10 && req[2] == 0, "start request");

    /* CRC-8 (poly 0x07): the standard check value for "123456789" is 0xF4 */
    CHECK(cpp_crc8((const uint8_t *)"123456789", 9) == 0xF4, "crc8 check value");

    /* report decoding, many values */
    int bad = 0;
    for (int x = -0x7FF; x <= 0x7FF; x += 97)
        for (int y = -0x7FF; y <= 0x7FF; y += 131)
            for (int b = 0; b < 8; b++) {
                uint8_t rep[6]; cpp_report_t d;
                pad_report(rep, x, y, b & 1, b & 2, b & 4);
                if (!cpp_parse_report(rep, 6, &d) || d.x != x || d.y != y || d.zl != !!(b & 1) || d.zr != !!(b & 2) || d.r != !!(b & 4) || d.battery != 0x1F) bad++;
            }
    CHECK(bad == 0, "report decoding (%d wrong)", bad);
    { uint8_t rep[6]; cpp_report_t d; pad_report(rep, 0, 0, 0, 0, 0);
      CHECK(cpp_parse_report(rep, 6, &d) && d.x == 0 && d.y == 0 && !d.zl && !d.zr && !d.r, "idle report");
      CHECK(rep[4] == 0xFF || rep[4] == 0xFF, "idle flags are all 'not held'");
      rep[0] = 0x11; CHECK(!cpp_parse_report(rep, 6, &d), "other response ids are not reports");
      pad_report(rep, 0, 0, 0, 0, 0); CHECK(!cpp_parse_report(rep, 5, &d), "short report"); }

    /* header */
    service_init();
    CHECK(!cpp_header_connected(shm), "not connected at first");
    service_connect();
    CHECK(cpp_header_connected(shm), "connected after the service says so");

    /* one report through the ring */
    service_init(); service_connect();
    cpp_report_t latest = {0}; bool got = false; cpp_stats_t st; memset(&st, 0, sizeof(st));
    CHECK(cpp_drain_ring(shm, &latest, &got, &st) == 0 && !got, "empty ring");
    uint8_t rep[6];
    pad_report(rep, 1000, -1500, 1, 0, 1);
    CHECK(service_put_payload(rep, 6), "put");
    unsigned n = cpp_drain_ring(shm, &latest, &got, &st);
    CHECK(n == 1 && got && latest.x == 1000 && latest.y == -1500 && latest.zl && !latest.zr && latest.r, "one report");
    service_release(n);
    CHECK(cpp_drain_ring(shm, &latest, &got, &st) == 0 && !got, "empty again after release");
    CHECK(st.packets == 1 && st.reports == 1 && st.bad_crc == 0 && st.bad_framing == 0, "stats");

    /* several waiting: the newest wins and all are counted */
    for (int i = 0; i < 5; i++) { pad_report(rep, i * 100, -i * 100, 0, i == 4, 0); CHECK(service_put_payload(rep, 6), "put %d", i); }
    n = cpp_drain_ring(shm, &latest, &got, &st);
    CHECK(n == 5 && got && latest.x == 400 && latest.y == -400 && latest.zr, "newest of five");
    service_release(n);

    /* the ring wraps around many times (reports every pass, released every pass) */
    int wrong = 0;
    for (int i = 0; i < 2000; i++) {
        int x = (i * 37) % 3000 - 1500, y = (i * 53) % 3000 - 1500;
        pad_report(rep, x, y, i & 1, i & 2, i & 4);
        if (!service_put_payload(rep, 6)) { wrong++; continue; }
        if (i % 3 == 2) {                                    /* sometimes two are waiting */
            pad_report(rep, x + 1, y + 1, i & 1, i & 2, i & 4);
            service_put_payload(rep, 6);
        }
        n = cpp_drain_ring(shm, &latest, &got, &st);
        int ex = (i % 3 == 2) ? x + 1 : x, ey = (i % 3 == 2) ? y + 1 : y;
        if (!got || latest.x != ex || latest.y != ey || latest.zl != !!(i & 1) || latest.zr != !!(i & 2) || latest.r != !!(i & 4)) wrong++;
        service_release(n);
    }
    CHECK(wrong == 0, "wrap-around (%d wrong of 2000)", wrong);

    /* if the app is slow the ring fills up and the service drops reports: what is there is still read correctly */
    service_init(); service_connect();
    int accepted = 0;
    for (int i = 0; i < 20; i++) { pad_report(rep, i, i, 0, 0, 0); accepted += service_put_payload(rep, 6); }
    n = cpp_drain_ring(shm, &latest, &got, &st);
    CHECK(accepted == CPP_RECV_PACKETS && n == (unsigned)accepted && got && latest.x == CPP_RECV_PACKETS - 1, "full ring: %d accepted, newest %d", accepted, latest.x);
    service_release(n);
    CHECK(service_put_payload(rep, 6), "space again after release");

    /* a CRC that differs is counted but the report is still used (the service already checked the radio data) */
    service_init(); service_connect();
    { uint8_t pkt[16]; size_t k = 0; pad_report(rep, 5, 6, 0, 0, 0);
      pkt[k++] = 0xA5; pkt[k++] = 0; pkt[k++] = 6; memcpy(pkt + k, rep, 6); k += 6; pkt[k] = cpp_crc8(pkt, k) ^ 0x55; k++;
      service_put(pkt, (uint32_t)k); }
    memset(&st, 0, sizeof(st));
    n = cpp_drain_ring(shm, &latest, &got, &st);
    CHECK(n == 1 && got && latest.x == 5 && latest.y == 6 && st.bad_crc == 1, "bad crc counted, report kept");
    service_release(n);

    /* garbage and other packets are skipped without trouble */
    { uint8_t junk[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }; service_put(junk, sizeof(junk)); }
    { uint8_t other[4] = { 0x20, 1, 2, 3 }; service_put_payload(other, sizeof(other)); }
    pad_report(rep, 77, 88, 0, 1, 0); service_put_payload(rep, 6);
    memset(&st, 0, sizeof(st));
    n = cpp_drain_ring(shm, &latest, &got, &st);
    CHECK(n == 3 && got && latest.x == 77 && latest.zr && st.bad_framing == 1 && st.unknown == 1 && st.reports == 1, "junk skipped (%u framing, %u unknown)", st.bad_framing, st.unknown);
    service_release(n);

    /* a ring that makes no sense is not read */
    w32(shm + CPP_SHM_RING_INFO + 8, 99);
    CHECK(cpp_drain_ring(shm, &latest, &got, &st) == 0 && !got, "implausible count ignored");

    /* extended size form (payload >= 0x40) */
    service_init(); service_connect();
    { uint8_t big[70]; memset(big, 0, sizeof(big)); big[0] = 0x30; const uint8_t *pl; size_t pn; bool ok;
      uint8_t pkt[80]; size_t k = 0; pkt[k++] = 0xA5; pkt[k++] = 0; pkt[k++] = (uint8_t)((70 >> 8) | 0x40); pkt[k++] = 70; memcpy(pkt + k, big, 70); k += 70; pkt[k] = cpp_crc8(pkt, k); k++;
      CHECK(cpp_unwrap_packet(pkt, k, &pl, &pn, &ok) && pn == 70 && ok && pl == pkt + 4, "extended size form"); }

    /* axis scaling to the units the rest of the program uses */
    CHECK(cpp_scale_axis(0, 145) == 0 && cpp_scale_axis(0x7FF, 145) == 145 && cpp_scale_axis(-0x7FF, 145) == -145, "axis scaling ends");
    CHECK(cpp_scale_axis(0x3FF, 145) == 72 && cpp_scale_axis(5000, 145) == 145 && cpp_scale_axis(-5000, 145) == -145, "axis scaling middle and clamp");

    printf("%s\n", fails ? "FAILED" : "ALL CPP TESTS PASSED");
    return fails != 0;
}
