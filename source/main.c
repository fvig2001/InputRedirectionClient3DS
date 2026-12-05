/*
 * Input Redirection Client 3DS
 *
 * Runs on a 3DS and sends its own inputs (buttons, circle pad, touch screen,
 * ZL/ZR/C-Stick or Circle Pad Pro, accelerometer, gyroscope) over Wi-Fi to
 * another 3DS that is running Luma3DS Input Redirection (UDP port 4950).
 *
 * Packet format: cc3dsfs / Luma3DS "Consolizer" (see packet.h).
 */
#include <3ds.h>

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "config.h"
#include "packet.h"

#define SOC_BUFFERSIZE   0x100000
#define SEND_RATE_HZ     120                      /* same default as cc3dsfs */
#define DRAW_RATE_HZ     15
#define STOP_COMBO       (KEY_DUP | KEY_L | KEY_START)
#define CONSOLE_COLS     50                       /* top screen text columns */

#define C_RESET   "\x1b[0m"
#define C_TITLE   "\x1b[36;1m"
#define C_GOOD    "\x1b[32;1m"
#define C_WARN    "\x1b[33;1m"
#define C_BAD     "\x1b[31;1m"
#define C_WHITE   "\x1b[37;1m"
#define C_DIM     "\x1b[37;0m"

typedef enum { ST_IP_ENTRY, ST_CONNECTED } app_state_t;

static bool g_is_new3ds  = false;
static bool g_irrst_ok   = false;   /* we started ir:rst ourselves (Old 3DS/2DS) */
static bool g_cpp_seen   = false;   /* Circle Pad Pro looks alive (latched) */

/* ------------------------------------------------------------------------- */
/* Text helpers                                                              */
/* ------------------------------------------------------------------------- */

static void put_center(int row, const char *style, const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    int len = (int)strlen(buf);
    int col = (CONSOLE_COLS - len) / 2 + 1;
    if (col < 1) col = 1;
    printf("\x1b[%d;%dH%s%s" C_RESET, row, col, style, buf);
}

static void fill_bottom_white(void)
{
    u16 w, h;
    u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
    if (fb)
        memset(fb, 0xFF, (size_t)w * h * 3);   /* BGR8: 0xFF everywhere = white */
}

static void present(void)
{
    fill_bottom_white();
    gfxFlushBuffers();
    gfxSwapBuffers();
}

/* ------------------------------------------------------------------------- */
/* Screens                                                                   */
/* ------------------------------------------------------------------------- */

static void draw_ip_screen(const ir_config_t *cfg, int sel, const char *msg)
{
    consoleClear();

    put_center(3, C_TITLE, "3DS Input Redirection Client");
    put_center(5, C_WHITE, "Target 3DS IP address");

    const int width = 21;                              /* "NNN . NNN . NNN . NNN" */
    const int start = (CONSOLE_COLS - width) / 2 + 1;
    for (int i = 0; i < 4; i++) {
        printf("\x1b[8;%dH", start + i * 6);
        if (i == sel)
            printf("\x1b[47;30m%3u" C_RESET, cfg->ip[i]);
        else
            printf(C_WHITE "%3u" C_RESET, cfg->ip[i]);
        if (i < 3)
            printf(C_DIM " . " C_RESET);
    }
    printf("\x1b[9;%dH" C_TITLE "^^^" C_RESET, start + sel * 6);

    put_center(12, C_DIM, "Up / Down      : +1 / -1");
    put_center(13, C_DIM, "R / L          : +10 / -10");
    put_center(14, C_DIM, "Left / Right   : select number");
    put_center(16, C_GOOD, "A : confirm, save and connect");
    put_center(17, C_DIM, "START : exit");

    if (msg && msg[0])
        put_center(20, C_WARN, "%s", msg);

    put_center(25, C_DIM, "On the target 3DS: Rosalina (L+Down+Select)");
    put_center(26, C_DIM, "> Miscellaneous options > Input Redirection > Start");
    put_center(29, C_DIM, g_is_new3ds ? "New 3DS detected" : "Old 3DS/2DS detected");
}

static void draw_connected_screen(const ir_config_t *cfg, u32 pps, bool wifi_ok,
                                  int send_errors, int last_errno)
{
    consoleClear();

    if (send_errors >= 10)
        put_center(8, C_BAD, "Connection error (%s)", strerror(last_errno));
    else if (!wifi_ok)
        put_center(8, C_WARN, "Wi-Fi not connected");
    else
        put_center(8, C_GOOD, "Connected");

    put_center(10, C_WHITE, "Target: %u.%u.%u.%u:%u",
               cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3], IR_PORT);
    put_center(12, C_WHITE, "Packets sent: %lu /s", (unsigned long)pps);

    if (g_is_new3ds) {
        put_center(15, C_DIM, "New 3DS: ZL / ZR / C-Stick built in");
    } else if (!g_irrst_ok) {
        put_center(15, C_WARN, "Circle Pad Pro unavailable (ir:rst failed)");
    } else {
        put_center(15, g_cpp_seen ? C_GOOD : C_DIM, "Circle Pad Pro support: %s",
                   g_cpp_seen ? "connected" : "enabled, not detected");
    }
    put_center(16, C_DIM, "Motion (accel + gyro): %s", cfg->motion ? "sending raw" : "off");

    put_center(27, C_DIM, "Hold  Up + L + Start  to stop input redirection");
}

/* ------------------------------------------------------------------------- */
/* Networking                                                                */
/* ------------------------------------------------------------------------- */

static int net_open(const uint8_t ip[4], struct sockaddr_in *addr)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0)
        return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);

    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port   = htons(IR_PORT);
    memcpy(&addr->sin_addr.s_addr, ip, 4);        /* bytes already in network order */
    return s;
}

/* Send the idle frame a few times so the target releases everything we held. */
static void net_send_neutral(int sock, const struct sockaddr_in *addr)
{
    uint8_t frame[IR_FRAME_SIZE];
    ir_build_neutral(frame);
    for (int i = 0; i < 3; i++) {
        sendto(sock, frame, sizeof(frame), 0, (const struct sockaddr *)addr, sizeof(*addr));
        svcSleepThread(5 * 1000 * 1000LL);
    }
}

/* ------------------------------------------------------------------------- */
/* Input gathering                                                           */
/* ------------------------------------------------------------------------- */

/*
 * Old 3DS/2DS: libctru does not start ir:rst on its own, so main() does. That is
 * what makes the console talk to a Circle Pad Pro over infrared and report its
 * ZL/ZR/right stick. We cannot read a "connected" flag, so watch ir:rst's update
 * timestamp (and any CPP-only input) and latch the result for the status line.
 */
static void poll_cpp_link(bool cpp_input_seen)
{
    static u32 last_lo, last_hi;
    static bool primed;

    if (g_irrst_ok && irrstSharedMem) {
        u32 lo = irrstSharedMem[0];
        u32 hi = irrstSharedMem[1];
        if (primed && (lo | hi) != 0 && (lo != last_lo || hi != last_hi))
            g_cpp_seen = true;
        last_lo = lo;
        last_hi = hi;
        primed = true;
    }
    if (cpp_input_seen)
        g_cpp_seen = true;
}

static size_t build_packet(uint8_t out[IR_MOTION_FRAME_SIZE], u32 held, u32 *suppress,
                           bool with_motion)
{
    /* Keys that were already down when we connected (e.g. the A used to confirm)
     * stay masked until released, so they are not forwarded to the target. */
    u32 keys = held & ~(*suppress);
    *suppress &= held;

    ir_input_t in;
    memset(&in, 0, sizeof(in));
    in.keys = keys;

    in.touch = (held & KEY_TOUCH) != 0;
    if (in.touch) {
        touchPosition tp;
        hidTouchRead(&tp);
        in.touch_x = tp.px;
        in.touch_y = tp.py;
    }

    circlePosition cp;
    hidCircleRead(&cp);
    in.cpad_x = cp.dx;
    in.cpad_y = cp.dy;

    /* ZL/ZR/C-Stick: built in on New 3DS, Circle Pad Pro on Old 3DS/2DS.
     * Both reach us through ir:rst (libctru merges ZL/ZR into the key mask). */
    circlePosition cs = { 0, 0 };
    if (g_is_new3ds || g_irrst_ok)
        irrstCstickRead(&cs);
    in.cstick_x = cs.dx;
    in.cstick_y = cs.dy;
    in.zl = (keys & KEY_ZL) != 0;
    in.zr = (keys & KEY_ZR) != 0;

    if (!g_is_new3ds)
        poll_cpp_link(in.zl || in.zr || cs.dx != 0 || cs.dy != 0);

    if (!with_motion)
        return ir_build_packet(out, &in, NULL);

    /* Raw HID units, forwarded untouched. angularRate fields are x=roll, y=pitch, z=yaw. */
    accelVector av;
    angularRate gr;
    hidAccelRead(&av);
    hidGyroRead(&gr);

    ir_motion_t m;
    m.accel[0] = av.x;  m.accel[1] = av.y;  m.accel[2] = av.z;
    m.gyro[0]  = gr.x;  m.gyro[1]  = gr.y;  m.gyro[2]  = gr.z;
    m.flags    = IR_MOTION_FLAG_ACCEL | IR_MOTION_FLAG_GYRO;
    return ir_build_packet(out, &in, &m);
}

/* ------------------------------------------------------------------------- */
/* main                                                                      */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    gfxInitDefault();
    gfxSetDoubleBuffering(GFX_BOTTOM, false);   /* bottom screen: one static white buffer */
    consoleInit(GFX_TOP, NULL);

    APT_CheckNew3DS(&g_is_new3ds);
    acInit();

    u32 *soc_buf = (u32 *)memalign(0x1000, SOC_BUFFERSIZE);
    bool soc_ok = soc_buf && R_SUCCEEDED(socInit(soc_buf, SOC_BUFFERSIZE));

    /* Old 3DS/2DS: start the IR service so a Circle Pad Pro is polled (see poll_cpp_link). */
    if (!g_is_new3ds)
        g_irrst_ok = R_SUCCEEDED(irrstInit());

    ir_config_t cfg;
    config_load(&cfg);

    bool motion_on = cfg.motion;
    if (motion_on) {
        HIDUSER_EnableAccelerometer();
        HIDUSER_EnableGyroscope();
    }

    hidSetRepeatParameters(30, 6);              /* in loop iterations (~120 Hz) */

    app_state_t state = ST_IP_ENTRY;
    int  sel = 0;
    char msg[64] = "";
    if (!soc_ok)
        snprintf(msg, sizeof(msg), "Network init failed");

    int  sock = -1;
    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));

    bool wait_release = false;        /* after stopping: ignore keys until combo released */
    u32  suppress     = 0;
    bool dirty        = true;

    u32  pps = 0, sent_this_sec = 0;
    int  send_errors = 0, last_errno = 0;
    bool wifi_ok = true;

    const u64 ticks_per_send = SYSCLOCK_ARM11 / SEND_RATE_HZ;
    const u64 ticks_per_draw = SYSCLOCK_ARM11 / DRAW_RATE_HZ;
    u64 next_send  = svcGetSystemTick();
    u64 last_draw  = 0;
    u64 sec_start  = next_send;

    while (aptMainLoop()) {
        hidScanInput();
        const u32 held = hidKeysHeld();
        const u32 down = hidKeysDown();
        const u32 rep  = hidKeysDownRepeat();
        u64 now = svcGetSystemTick();

        if (state == ST_IP_ENTRY) {
            if (wait_release) {
                if ((held & STOP_COMBO) == 0) {
                    wait_release = false;
                    dirty = true;
                }
            } else {
                if (rep & KEY_DRIGHT) { sel = (sel + 1) & 3; dirty = true; }
                if (rep & KEY_DLEFT)  { sel = (sel + 3) & 3; dirty = true; }
                if (rep & KEY_DUP)    { cfg.ip[sel] = (uint8_t)(cfg.ip[sel] + 1);  msg[0] = 0; dirty = true; }
                if (rep & KEY_DDOWN)  { cfg.ip[sel] = (uint8_t)(cfg.ip[sel] - 1);  msg[0] = 0; dirty = true; }
                if (rep & KEY_R)      { cfg.ip[sel] = (uint8_t)(cfg.ip[sel] + 10); msg[0] = 0; dirty = true; }
                if (rep & KEY_L)      { cfg.ip[sel] = (uint8_t)(cfg.ip[sel] - 10); msg[0] = 0; dirty = true; }

                if (down & KEY_START)
                    break;

                if (down & KEY_A) {
                    dirty = true;
                    if (!soc_ok) {
                        snprintf(msg, sizeof(msg), "Network init failed");
                    } else if ((cfg.ip[0] | cfg.ip[1] | cfg.ip[2] | cfg.ip[3]) == 0) {
                        snprintf(msg, sizeof(msg), "0.0.0.0 is not a valid target");
                    } else {
                        bool saved = config_save(&cfg);
                        sock = net_open(cfg.ip, &target);
                        if (sock < 0) {
                            snprintf(msg, sizeof(msg), "Could not open socket (%s)", strerror(errno));
                        } else {
                            state = ST_CONNECTED;
                            suppress = held;           /* don't forward the confirming A */
                            g_cpp_seen = false;
                            pps = sent_this_sec = 0;
                            send_errors = 0;
                            sec_start = now;
                            msg[0] = 0;
                            if (!saved)
                                snprintf(msg, sizeof(msg), "Could not save IP to SD card");
                        }
                    }
                }
            }
        } else { /* ST_CONNECTED */
            if ((held & STOP_COMBO) == STOP_COMBO) {
                net_send_neutral(sock, &target);
                close(sock);
                sock = -1;
                state = ST_IP_ENTRY;
                wait_release = true;
                snprintf(msg, sizeof(msg), "Input redirection stopped");
                dirty = true;
            } else {
                uint8_t pkt[IR_MOTION_FRAME_SIZE];
                size_t len = build_packet(pkt, held, &suppress, motion_on);
                ssize_t r = sendto(sock, pkt, len, 0, (struct sockaddr *)&target, sizeof(target));
                if (r == (ssize_t)len) {
                    sent_this_sec++;
                    send_errors = 0;
                } else if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    send_errors++;
                    last_errno = errno;
                }

                if (now - sec_start >= SYSCLOCK_ARM11) {
                    pps = sent_this_sec;
                    sent_this_sec = 0;
                    sec_start += SYSCLOCK_ARM11;
                    if (now - sec_start >= SYSCLOCK_ARM11)
                        sec_start = now;                 /* we were suspended: resync */

                    u32 wifi = 1;
                    if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi)))
                        wifi_ok = (wifi != 0);
                    dirty = true;
                }
            }
        }

        if (dirty || now - last_draw >= ticks_per_draw) {
            if (state == ST_IP_ENTRY)
                draw_ip_screen(&cfg, sel, msg);
            else
                draw_connected_screen(&cfg, pps, wifi_ok, send_errors, last_errno);
            present();
            last_draw = now;
            dirty = false;
        }

        /* Fixed-rate pacing. */
        next_send += ticks_per_send;
        u64 t = svcGetSystemTick();
        if (next_send > t)
            svcSleepThread((s64)((next_send - t) * 1000000000ULL / SYSCLOCK_ARM11));
        else
            next_send = t;                            /* fell behind (or woke from sleep) */
    }

    /* Leave the target in a clean state. */
    if (sock >= 0) {
        net_send_neutral(sock, &target);
        close(sock);
    }

    if (motion_on) {
        HIDUSER_DisableGyroscope();
        HIDUSER_DisableAccelerometer();
    }
    if (g_irrst_ok)
        irrstExit();
    if (soc_ok)
        socExit();
    free(soc_buf);
    acExit();
    gfxExit();
    return 0;
}
