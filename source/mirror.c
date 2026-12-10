/* mirror.c - see mirror.h */
#include "mirror.h"

#include <3ds.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "mirror_assembler.h"

#define IDLE_POLL_MS      8      /* socket read period while nothing has arrived for a while */
#define BUSY_WINDOW_MS    100    /* "a while" */
#define MAX_DRAIN         32     /* datagrams handled per call */

static int       g_sock = -1;
static bool      g_active;
static uint32_t  g_ip_be;
static uint32_t  g_nonce;

static uint64_t  g_start_ms, g_last_reply_ms, g_last_ping_ms, g_last_open_try_ms;
static uint64_t  g_last_poll_ms, g_last_rx_ms, g_last_fragment_ms, g_last_nack_ms, g_fps_start_ms;

static uint8_t   g_reply_state;
static uint16_t  g_reply_interval;
static bool      g_socket_error;
static bool      g_have_frame, g_frame_new;
static uint32_t  g_fps, g_frames_this_sec;
static uint32_t  g_packets_rx, g_frames_done, g_frames_abandoned, g_nacks_sent, g_send_errors;
static unsigned  g_last_nack_missing;     /* fragments asked for by the last request */

static uint32_t  g_nack_frame_id;
static unsigned  g_nack_rounds;

static bmp_assembler_t g_asm;
static uint16_t  g_staged[BMP_WIDTH * BMP_HEIGHT];   /* newest complete picture, 3DS framebuffer layout */
static uint8_t   g_rx[BMP_MAX_PACKET_SIZE + 64];

static uint64_t now_ms(void)
{
    return svcGetSystemTick() * 1000ULL / SYSCLOCK_ARM11;
}

static void close_socket(void)
{
    if (g_sock >= 0) {
        close(g_sock);
        g_sock = -1;
    }
}

static int open_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0)
        return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BMP_IMAGE_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(s);
        return -1;
    }
    return s;
}

static void send_to_cc3dsfs(const uint8_t *data, size_t len)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(BMP_CONTROL_PORT);
    to.sin_addr.s_addr = g_ip_be;
    ssize_t r = sendto(g_sock, data, len, 0, (struct sockaddr *)&to, sizeof(to));
    if (r != (ssize_t)len && !(r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
        g_send_errors++;
}

static void handle_packet(const uint8_t *buf, size_t len, uint64_t now)
{
    switch (bmp_packet_type(buf, len)) {
    case BMP_TYPE_REPLY: {
        bmp_reply_t r;
        if (!bmp_parse_reply(buf, len, &r))
            return;
        g_last_reply_ms = now;
        g_reply_state = r.state;
        g_reply_interval = r.interval_ms;
        if (r.state != BMP_STATE_SENDING)
            g_have_frame = false;            /* don't keep showing an old picture */
        break;
    }
    case BMP_TYPE_FRAGMENT: {
        bmp_fragment_t f;
        const uint8_t *payload;
        if (!bmp_parse_fragment(buf, len, &f, &payload))
            return;
        bool was_incomplete = bmp_assembler_incomplete(&g_asm);
        uint32_t previous_id = g_asm.frame_id;
        bmp_asm_result_t res = bmp_assembler_feed(&g_asm, &f, payload);
        if (was_incomplete && g_asm.frame_id != previous_id)
            g_frames_abandoned++;                /* the next picture started before this one was whole */
        if (res != BMP_ASM_IGNORED)
            g_last_fragment_ms = now;
        if (res == BMP_ASM_COMPLETE) {
            bmp_rotate_to_3ds_fb(g_asm.raw, g_staged);   /* now: the next picture overwrites raw[] */
            g_have_frame = true;
            g_frame_new = true;
            g_frames_this_sec++;
            g_frames_done++;
        }
        break;
    }
    default:
        break;
    }
}

/* A picture that is missing fragments is repaired by asking for them. The first request goes out when the
 * last fragment arrived (the fragments come in order, so what is missing was lost) or the picture stopped
 * growing. Further requests wait until the repair had time to arrive and nothing is coming in any more:
 * asking again while the first repair is still on its way gets every fragment sent twice. */
static void ask_for_missing(uint64_t now)
{
    if (!bmp_assembler_incomplete(&g_asm))
        return;
    if (g_asm.frame_id != g_nack_frame_id) {
        g_nack_frame_id = g_asm.frame_id;
        g_nack_rounds = 0;
    }
    if (g_nack_rounds >= BMP_NACK_MAX_ROUNDS)
        return;

    bool stalled = now - g_last_fragment_ms >= BMP_NACK_IDLE_MS;
    if (g_nack_rounds == 0) {
        if (!(stalled || bmp_assembler_tail_seen(&g_asm)))
            return;
    } else {
        uint64_t wait = BMP_NACK_REPEAT_BASE_MS + (uint64_t)BMP_NACK_REPEAT_PER_FRAGMENT_MS * g_last_nack_missing;
        if (!stalled || now - g_last_nack_ms < wait)
            return;
    }

    uint8_t missing[16], pkt[BMP_NACK_SIZE];
    g_last_nack_missing = bmp_assembler_missing(&g_asm, missing);
    bmp_write_nack(pkt, g_asm.frame_id, missing);
    send_to_cc3dsfs(pkt, sizeof(pkt));
    g_nack_rounds++;
    g_nacks_sent++;
    g_last_nack_ms = now;
}

void mirror_init(void)
{
    g_active = false;
    g_sock = -1;
}

void mirror_exit(void)
{
    mirror_stop();
}

void mirror_start(const uint8_t ip[4])
{
    close_socket();
    memcpy(&g_ip_be, ip, 4);                   /* bytes are already in network order */
    uint64_t now = now_ms();
    g_start_ms = now;
    g_last_reply_ms = 0;
    g_last_ping_ms = 0;
    g_last_open_try_ms = 0;
    g_last_poll_ms = 0;
    g_last_rx_ms = 0;
    g_last_fragment_ms = now;
    g_last_nack_ms = 0;
    g_fps_start_ms = now;
    g_reply_state = BMP_STATE_UNUSED;
    g_reply_interval = 0;
    g_socket_error = false;
    g_have_frame = false;
    g_frame_new = false;
    g_fps = g_frames_this_sec = 0;
    g_packets_rx = g_frames_done = g_frames_abandoned = g_nacks_sent = g_send_errors = 0;
    g_last_nack_missing = 0;
    g_nack_rounds = 0;
    g_nack_frame_id = 0;
    bmp_assembler_init(&g_asm);
    g_active = true;
}

void mirror_stop(void)
{
    /* Say goodbye (a few times: it is one datagram) so cc3dsfs takes its own inputs back at once instead of
     * after the timeout. */
    if (g_active && g_sock >= 0) {
        uint8_t bye[BMP_BYE_SIZE];
        for (int i = 0; i < 3; i++) {
            bmp_write_bye(bye, ++g_nonce);
            send_to_cc3dsfs(bye, sizeof(bye));
        }
    }
    g_active = false;
    close_socket();
}

void mirror_poll(void)
{
    if (!g_active)
        return;

    uint64_t now = now_ms();

    if (g_sock < 0) {
        if (g_last_open_try_ms == 0 || now - g_last_open_try_ms >= 1000) {
            g_last_open_try_ms = now ? now : 1;
            g_sock = open_socket();
            g_socket_error = (g_sock < 0);
        }
        if (g_sock < 0)
            return;
    }

    /* Ask cc3dsfs once a second: it only sends while it keeps hearing from us */
    if (g_last_ping_ms == 0 || now - g_last_ping_ms >= BMP_PING_PERIOD_MS) {
        uint8_t req[BMP_REQUEST_SIZE];
        bmp_write_request(req, ++g_nonce);
        send_to_cc3dsfs(req, sizeof(req));
        g_last_ping_ms = now ? now : 1;
    }

    /* Every read is a call to the socket service, so while nothing is coming in it is done only
     * every few milliseconds; while a picture is arriving, on every call */
    bool busy = g_last_rx_ms != 0 && now - g_last_rx_ms < BUSY_WINDOW_MS;
    if (busy || now - g_last_poll_ms >= IDLE_POLL_MS) {
        g_last_poll_ms = now;
        for (int i = 0; i < MAX_DRAIN; i++) {
            struct sockaddr_in from;
            socklen_t from_len = sizeof(from);
            ssize_t n = recvfrom(g_sock, g_rx, sizeof(g_rx), 0, (struct sockaddr *)&from, &from_len);
            if (n <= 0)
                break;
            if (from.sin_addr.s_addr != g_ip_be)
                continue;                      /* only the configured Consolizer */
            g_packets_rx++;
            g_last_rx_ms = now ? now : 1;
            handle_packet(g_rx, (size_t)n, now);
        }
    }

    ask_for_missing(now);

    if (now - g_fps_start_ms >= 1000) {
        g_fps = g_frames_this_sec;
        g_frames_this_sec = 0;
        g_fps_start_ms = now;
    }
}

void mirror_get_status(mirror_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!g_active) {
        out->state = MIRROR_OFF;
        return;
    }

    uint64_t now = now_ms();
    bool replied = g_last_reply_ms != 0 && (now - g_last_reply_ms) <= BMP_CONNECTED_TIMEOUT_MS;

    if (g_socket_error)
        out->state = MIRROR_SOCKET_ERROR;
    else if (!replied)
        out->state = (g_last_reply_ms == 0 && now - g_start_ms <= BMP_CONNECTED_TIMEOUT_MS) ? MIRROR_WAITING
                                                                                           : MIRROR_NO_RESPONSE;
    else if (g_reply_state == BMP_STATE_SENDING)
        out->state = MIRROR_SENDING;
    else if (g_reply_state == BMP_STATE_IP_MISMATCH)
        out->state = MIRROR_IP_MISMATCH;
    else if (g_reply_state == BMP_STATE_NO_VIDEO)
        out->state = MIRROR_NO_VIDEO;
    else
        out->state = MIRROR_WAITING;
    out->fps = g_fps;
    out->interval_ms = g_reply_interval;
    out->image_ready = g_have_frame && out->state == MIRROR_SENDING;
    out->packets_rx = g_packets_rx;
    out->frames_done = g_frames_done;
    out->frames_abandoned = g_frames_abandoned;
    out->nacks_sent = g_nacks_sent;
    out->send_errors = g_send_errors;
}

bool mirror_take_frame(uint16_t *dst)
{
    if (!g_have_frame || !g_frame_new)
        return false;
    memcpy(dst, g_staged, sizeof(g_staged));
    g_frame_new = false;
    return true;
}
