/* mirror.c - see mirror.h */
#include "mirror.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "mirror_assembler.h"

#define THREAD_STACK_SIZE  (32 * 1024)

static Thread        g_thread;
static volatile bool g_quit;
static volatile bool g_active;
static volatile u32  g_generation;          /* bumped by mirror_start: the thread restarts its state */

static LightLock     g_lock;
static u32           g_ip_be;               /* Consolizer address, network byte order (guarded) */
static u64           g_start_ms;
static u64           g_last_reply_ms;
static uint8_t       g_reply_state;
static uint16_t      g_reply_interval;
static bool          g_socket_error;
static bool          g_have_frame;
static u32           g_fps;

static uint16_t      g_staged[BMP_WIDTH * BMP_HEIGHT];   /* newest complete frame, 3DS fb layout */
static u32           g_staged_seq;
static u32           g_taken_seq;

static bmp_assembler_t g_asm;                /* only touched by the worker thread */
static uint8_t         g_rx[BMP_MAX_PACKET_SIZE + 64];

static u64 now_ms(void)
{
    return svcGetSystemTick() * 1000ULL / SYSCLOCK_ARM11;
}

static int open_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0)
        return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);

    int rcvbuf = 64 * 1024;                  /* best effort: a frame arrives as a burst */
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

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

static void handle_packet(const uint8_t *buf, size_t len, u64 now, u32 frames_counter[1])
{
    switch (bmp_packet_type(buf, len)) {
    case BMP_TYPE_REPLY: {
        bmp_reply_t r;
        if (!bmp_parse_reply(buf, len, &r))
            return;
        LightLock_Lock(&g_lock);
        g_last_reply_ms = now;
        g_reply_state = r.state;
        g_reply_interval = r.interval_ms;
        if (r.state != BMP_STATE_SENDING)
            g_have_frame = false;            /* don't keep showing an old picture */
        LightLock_Unlock(&g_lock);
        break;
    }
    case BMP_TYPE_FRAGMENT: {
        bmp_fragment_t f;
        const uint8_t *payload;
        if (!bmp_parse_fragment(buf, len, &f, &payload))
            return;
        if (bmp_assembler_feed(&g_asm, &f, payload) == BMP_ASM_COMPLETE) {
            LightLock_Lock(&g_lock);
            bmp_rotate_to_3ds_fb(g_asm.raw, g_staged);
            g_staged_seq++;
            g_have_frame = true;
            LightLock_Unlock(&g_lock);
            frames_counter[0]++;
        }
        break;
    }
    default:
        break;
    }
}

static void worker(void *arg)
{
    (void)arg;
    int sock = -1;
    u32 my_generation = 0;
    u64 last_ping = 0, last_open_try = 0, fps_start = 0;
    u32 frames_this_sec = 0, nonce = 0;
    u32 peer_ip_be = 0;

    while (!g_quit) {
        if (!g_active) {
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            svcSleepThread(20 * 1000 * 1000LL);
            continue;
        }

        u64 now = now_ms();

        if (my_generation != g_generation) {   /* (re)started */
            my_generation = g_generation;
            if (sock >= 0) {
                close(sock);
                sock = -1;
            }
            bmp_assembler_init(&g_asm);
            last_ping = 0;
            last_open_try = 0;
            fps_start = now;
            frames_this_sec = 0;
            LightLock_Lock(&g_lock);
            peer_ip_be = g_ip_be;
            LightLock_Unlock(&g_lock);
        }

        if (sock < 0) {
            if (last_open_try == 0 || now - last_open_try >= 1000) {
                last_open_try = now ? now : 1;
                sock = open_socket();
                LightLock_Lock(&g_lock);
                g_socket_error = (sock < 0);
                LightLock_Unlock(&g_lock);
            }
            if (sock < 0) {
                svcSleepThread(50 * 1000 * 1000LL);
                continue;
            }
        }

        /* Ask cc3dsfs once a second: it only sends while it keeps hearing from us */
        if (last_ping == 0 || now - last_ping >= BMP_PING_PERIOD_MS) {
            uint8_t req[BMP_REQUEST_SIZE];
            struct sockaddr_in to;
            memset(&to, 0, sizeof(to));
            to.sin_family = AF_INET;
            to.sin_port = htons(BMP_CONTROL_PORT);
            to.sin_addr.s_addr = peer_ip_be;
            bmp_write_request(req, ++nonce);
            sendto(sock, req, sizeof(req), 0, (struct sockaddr *)&to, sizeof(to));
            last_ping = now ? now : 1;
        }

        /* Drain everything that is waiting (a frame arrives as a burst of fragments) */
        bool got_any = false;
        for (int i = 0; i < 256; i++) {
            struct sockaddr_in from;
            socklen_t from_len = sizeof(from);
            ssize_t n = recvfrom(sock, g_rx, sizeof(g_rx), 0, (struct sockaddr *)&from, &from_len);
            if (n <= 0)
                break;
            got_any = true;
            if (from.sin_addr.s_addr != peer_ip_be)
                continue;                      /* only the configured Consolizer */
            handle_packet(g_rx, (size_t)n, now, &frames_this_sec);
        }

        now = now_ms();
        if (now - fps_start >= 1000) {
            LightLock_Lock(&g_lock);
            g_fps = frames_this_sec;
            LightLock_Unlock(&g_lock);
            frames_this_sec = 0;
            fps_start = now;
        }

        if (!got_any)
            svcSleepThread(1 * 1000 * 1000LL);
    }

    if (sock >= 0)
        close(sock);
}

bool mirror_init(bool is_new3ds)
{
    LightLock_Init(&g_lock);
    g_quit = false;
    g_active = false;

    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    prio -= 1;
    if (prio < 0x18)
        prio = 0x18;

    /* Keep the receiver away from the core that sends the inputs when the console allows it */
    int affinity = -2;
    if (is_new3ds)
        affinity = 2;
    else if (R_SUCCEEDED(APT_SetAppCpuTimeLimit(30)))
        affinity = 1;

    g_thread = threadCreate(worker, NULL, THREAD_STACK_SIZE, prio, affinity, false);
    if (!g_thread)
        g_thread = threadCreate(worker, NULL, THREAD_STACK_SIZE, prio, -2, false);
    return g_thread != NULL;
}

void mirror_exit(void)
{
    g_quit = true;
    g_active = false;
    if (g_thread) {
        threadJoin(g_thread, U64_MAX);
        threadFree(g_thread);
        g_thread = NULL;
    }
}

void mirror_start(const uint8_t ip[4])
{
    LightLock_Lock(&g_lock);
    memcpy(&g_ip_be, ip, 4);                   /* bytes are already in network order */
    g_start_ms = now_ms();
    g_last_reply_ms = 0;
    g_reply_state = BMP_STATE_DISABLED;
    g_reply_interval = 0;
    g_socket_error = false;
    g_have_frame = false;
    g_fps = 0;
    g_taken_seq = g_staged_seq;
    LightLock_Unlock(&g_lock);

    g_generation++;
    g_active = true;
}

void mirror_stop(void)
{
    g_active = false;
}

void mirror_get_status(mirror_status_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!g_active) {
        out->state = MIRROR_OFF;
        return;
    }

    u64 now = now_ms();
    LightLock_Lock(&g_lock);
    u64 since_start = now - g_start_ms;
    bool replied = g_last_reply_ms != 0 && (now - g_last_reply_ms) <= BMP_CONNECTED_TIMEOUT_MS;

    if (g_socket_error)
        out->state = MIRROR_SOCKET_ERROR;
    else if (!replied)
        out->state = (g_last_reply_ms == 0 && since_start <= BMP_CONNECTED_TIMEOUT_MS) ? MIRROR_WAITING
                                                                                         : MIRROR_NO_RESPONSE;
    else if (g_reply_state == BMP_STATE_SENDING)
        out->state = MIRROR_SENDING;
    else if (g_reply_state == BMP_STATE_IP_MISMATCH)
        out->state = MIRROR_IP_MISMATCH;
    else if (g_reply_state == BMP_STATE_NO_VIDEO)
        out->state = MIRROR_NO_VIDEO;
    else
        out->state = MIRROR_DISABLED;

    out->fps = g_fps;
    out->interval_ms = g_reply_interval;
    out->image_ready = g_have_frame && out->state == MIRROR_SENDING;
    LightLock_Unlock(&g_lock);
}

bool mirror_take_frame(uint16_t *dst)
{
    bool fresh = false;
    LightLock_Lock(&g_lock);
    if (g_have_frame && g_staged_seq != g_taken_seq) {
        memcpy(dst, g_staged, sizeof(g_staged));
        g_taken_seq = g_staged_seq;
        fresh = true;
    }
    LightLock_Unlock(&g_lock);
    return fresh;
}
