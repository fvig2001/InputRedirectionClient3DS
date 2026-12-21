/*
 * Input Redirection Client 3DS
 *
 * Runs on a 3DS and sends its own inputs (buttons, circle pad, touch screen,
 * ZL/ZR/C-Stick or Circle Pad Pro, accelerometer, gyroscope) over Wi-Fi to
 * another 3DS that is running Luma3DS Input Redirection (UDP port 4950).
 *
 * Packets are only sent when something changed (see send_decision()).
 * Optionally the bottom screen shows the picture of the target's bottom screen that
 * cc3dsfs ("Consolizer") sends over the network (see mirror.c / mirror_proto.h).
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
#include "discovery.h"
#include "cpp_iru.h"
#include "mirror.h"
#include "packet.h"
#include "send_policy.h"

#define SOC_BUFFERSIZE        0x100000
#define POLL_RATE_HZ          240     /* how often the inputs are read and compared */
#define STREAM_MAX_HZ         120     /* cap for changes of sticks / motion (buttons and touch are never delayed) */
#define MOTION_KEEPALIVE_MS   200     /* Luma gives the sensors back to the real hardware after 500 ms of silence */
#define UI_REFRESH_MS         100
#define DIAG_REFRESH_MS       500     /* the counters on screen change this often (each change is text to draw) */

#define STOP_COMBO            (KEY_DUP | KEY_L | KEY_START)
#define HOME_COMBO            (KEY_L | KEY_R | KEY_START)   /* forwarded as the HOME button */

#define CONSOLE_COLS          50      /* top screen text columns */
#define UI_ROWS               29      /* row 30 is left alone: writing there could scroll the console */

#define C_RESET   "\x1b[0m"
#define C_TITLE   "\x1b[36;1m"
#define C_GOOD    "\x1b[32;1m"
#define C_WARN    "\x1b[33;1m"
#define C_BAD     "\x1b[31;1m"
#define C_WHITE   "\x1b[37;1m"
#define C_DIM     "\x1b[37;0m"
#define C_SEL     "\x1b[47;30m"

typedef enum { ST_SETUP, ST_CONNECTED } app_state_t;

enum { ITEM_TARGET_IP = 0, ITEM_CONSOLIZER, ITEM_CONSOLIZER_IP, ITEM_COUNT };

static bool g_is_new3ds  = false;
static int  g_dbg_cs_x, g_dbg_cs_y; /* last C-Stick / Circle Pad Pro values read, shown on screen */
static bool g_dbg_zl, g_dbg_zr, g_dbg_r;
static volatile bool g_cpp_resume_requested = false;

/* Counters shown on the connected screen: they say whether packets leave this console */
static u32  g_tx_total, g_tx_eagain, g_tx_errors;
static int  g_tx_last_errno;

static volatile bool g_need_refresh = false;  /* set when the console woke up or came back from the HOME menu */
static bool g_ui_poll_mirror = false;         /* read the network between two rows of text (see ui_flush) */

static inline u64 ms_to_ticks(u32 ms)
{
    return (u64)ms * SYSCLOCK_ARM11 / 1000ULL;
}

/* ------------------------------------------------------------------------- */
/* Flicker-free text screen                                                  */
/*                                                                           */
/* libctru's console draws straight into the buffer that is on screen, so    */
/* clearing and redrawing everything made it flash. Instead every row is     */
/* built off screen and only the rows whose text changed are rewritten.      */
/* ------------------------------------------------------------------------- */

static char g_ui_next[UI_ROWS + 1][192];
static char g_ui_shown[UI_ROWS + 1][192];
static int  g_ui_next_len[UI_ROWS + 1];
static bool g_ui_force = true;

static void ui_begin(void)
{
    for (int r = 1; r <= UI_ROWS; r++) {
        g_ui_next[r][0] = 0;
        g_ui_next_len[r] = 0;
    }
}

/* text is already formatted (may contain escape codes); vislen = visible characters */
static void ui_set(int row, const char *text, int vislen)
{
    if (row < 1 || row > UI_ROWS)
        return;
    snprintf(g_ui_next[row], sizeof(g_ui_next[row]), "%s", text);
    g_ui_next_len[row] = vislen;
}

static void ui_center(int row, const char *style, const char *fmt, ...)
{
    char text[100];
    char out[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);

    int len = (int)strlen(text);
    int pad = (CONSOLE_COLS - len) / 2;
    if (pad < 0) pad = 0;
    snprintf(out, sizeof(out), "%*s%s%s" C_RESET, pad, "", style, text);
    ui_set(row, out, pad + len);
}

static void ui_flush(void)
{
    bool changed = false;
    for (int r = 1; r <= UI_ROWS; r++) {
        if (!g_ui_force && strcmp(g_ui_next[r], g_ui_shown[r]) == 0)
            continue;
        int pad = CONSOLE_COLS - g_ui_next_len[r];
        if (pad < 0) pad = 0;
        printf("\x1b[%d;1H%s" C_RESET "%*s", r, g_ui_next[r], pad, "");
        memcpy(g_ui_shown[r], g_ui_next[r], sizeof(g_ui_shown[r]));
        changed = true;
        /* Drawing text on the 3DS is slow. The socket only holds a few datagrams, so while a picture is
         * arriving the network is read between rows instead of after the whole screen. */
        if (g_ui_poll_mirror)
            mirror_poll();
    }
    if (changed)
        gfxFlushBuffers();
    g_ui_force = false;
}

/* ------------------------------------------------------------------------- */
/* Bottom screen                                                             */
/* ------------------------------------------------------------------------- */

/* The bottom screen is double buffered (RGB565) so a new picture never tears. */
static void bottom_white(void)
{
    u16 w, h;
    u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
    if (fb)
        memset(fb, 0xFF, (size_t)w * h * 2);
    gfxFlushBuffers();
    gfxSwapBuffers();
}

/*
 * After the console was closed and opened again (or the HOME menu was used) the screens can show leftovers:
 * the framebuffers are not what the program last drew. Set the display up again, clear it, and make the
 * next draw write every row (not only the changed ones).
 */
static void apt_hook_cb(APT_HookType hook, void *param)
{
    (void)param;
    if (hook == APTHOOK_ONSUSPEND) {
        /* ir:USER must be torn down before APT suspends the application. The
         * reference implementation owns a worker thread and joins it here. */
        if (!g_is_new3ds)
            cppiru_exit();
    } else if (hook == APTHOOK_ONWAKEUP || hook == APTHOOK_ONRESTORE) {
        g_need_refresh = true;
        /* Reopen ir:USER from the main loop, not from the APT callback. */
        if (!g_is_new3ds)
            g_cpp_resume_requested = true;
    }
}

static void refresh_screens(bool *bottom_has_image)
{
    gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_TOP, false);
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    gfxSwapBuffersGpu();
    gspWaitForVBlank();

    u16 w, h;
    u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &w, &h);
    if (fb)
        memset(fb, 0, (size_t)w * h * 2);
    consoleClear();
    g_ui_force = true;

    bottom_white();                             /* once for each of the two buffers */
    bottom_white();
    *bottom_has_image = false;                  /* the picture comes back with the next one */
    gfxFlushBuffers();
}

/* ------------------------------------------------------------------------- */
/* Screens                                                                   */
/* ------------------------------------------------------------------------- */

/* "NNN . NNN . NNN . NNN" (21 visible characters). sel < 0: no octet highlighted. */
static int format_ip(char *out, size_t cap, const uint8_t ip[4], int sel, const char *style)
{
    out[0] = 0;
    size_t used = 0;
    for (int i = 0; i < 4; i++) {
        int n = snprintf(out + used, cap - used, "%s%3u" C_RESET "%s", (i == sel) ? C_SEL : style, ip[i],
                         (i < 3) ? " . " : "");
        if (n < 0 || (size_t)n >= cap - used)
            break;
        used += (size_t)n;
    }
    return 21;
}

static void ui_ip_row(int row, bool selected, const char *label, const uint8_t ip[4], int sel_octet, bool dim)
{
    char ipbuf[128], line[192];
    format_ip(ipbuf, sizeof(ipbuf), ip, selected ? sel_octet : -1, dim ? C_DIM : C_WHITE);
    snprintf(line, sizeof(line), "  %s%-18s" C_RESET "%s", selected ? C_TITLE ">" C_RESET " " : "  ", label, ipbuf);
    ui_set(row, line, 2 + 2 + 18 + 21);
    if (selected) {
        char caret[96];
        int pad = 22 + sel_octet * 6;
        snprintf(caret, sizeof(caret), "%*s" C_TITLE "^^^" C_RESET, pad, "");
        ui_set(row + 1, caret, pad + 3);
    }
}

static void build_setup_screen(const ir_config_t *cfg, int item, const int oct[2], const char *msg)
{
    ui_begin();
    ui_center(2, C_TITLE, "3DS Input Redirection Client");

    ui_ip_row(5, item == ITEM_TARGET_IP, "Target 3DS IP", cfg->ip, oct[0], false);

    {
        char line[192];
        bool sel = (item == ITEM_CONSOLIZER);
        snprintf(line, sizeof(line), "  %s%-18s" C_RESET "%s%s" C_RESET,
                 sel ? C_TITLE ">" C_RESET " " : "  ", "Consolizer (cc3dsfs)",
                 sel ? C_SEL : (cfg->consolizer ? C_GOOD : C_DIM), cfg->consolizer ? "[ ON  ]" : "[ OFF ]");
        ui_set(9, line, 2 + 2 + 18 + 7);
    }

    ui_ip_row(12, item == ITEM_CONSOLIZER_IP, "Consolizer IP", cfg->consolizer_ip, oct[1], !cfg->consolizer);

    ui_center(16, C_DIM, "Up / Down : +1 / -1        R / L : +10 / -10");
    ui_center(17, C_DIM, "Left / Right : select number (or toggle)");
    ui_center(18, C_DIM, "X / Y : next / previous setting");
    ui_center(20, C_GOOD, "A : confirm, save and connect");
    ui_center(21, C_DIM, "START : exit");

    if (msg && msg[0])
        ui_center(23, C_WARN, "%s", msg);

    ui_center(26, C_DIM, "Target: Rosalina (L+Down+Select) > Miscellaneous");
    ui_center(27, C_DIM, "options > Input Redirection > Start");
    ui_center(29, C_DIM, g_is_new3ds ? "New 3DS detected" : "Old 3DS/2DS detected");
}

static void build_connected_screen(const ir_config_t *cfg, u32 pps, bool wifi_ok, int send_errors,
                                   int last_errno, const mirror_status_t *ms, const mirror_status_t *diag)
{
    ui_begin();

    if (send_errors >= 10)
        ui_center(4, C_BAD, "Connection error (%s)", strerror(last_errno));
    else if (!wifi_ok)
        ui_center(4, C_WARN, "Wi-Fi not connected");
    else
        ui_center(4, C_GOOD, "Connected");

    ui_center(6, C_WHITE, "Target: %u.%u.%u.%u:%u", cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3], IR_PORT);
    if (cfg->consolizer && ms->state == MIRROR_SENDING)
        ui_center(7, C_DIM, "(cc3dsfs has paused its own inputs)");

    ui_center(9, C_WHITE, "Packets sent: %lu /s", (unsigned long)pps);
    ui_center(10, C_DIM, "(only sent when an input changes)");
    ui_center(11, g_tx_errors ? C_WARN : C_DIM, "total %lu   failed %lu   busy %lu", (unsigned long)g_tx_total,
              (unsigned long)g_tx_errors, (unsigned long)g_tx_eagain);

    if (g_is_new3ds) {
        ui_center(13, C_DIM, "New 3DS: ZL / ZR / C-Stick built in");
    } else {
        cppiru_status_t cpp;
        cppiru_get(&cpp);
        switch (cpp.state) {
        case CPPIRU_CONNECTED:
            ui_center(13, C_GOOD, "Circle Pad Pro: connected");
            break;
        case CPPIRU_NO_SERVICE:
            ui_center(13, C_BAD, "Circle Pad Pro: ir:USER not available");
            break;
        default:
            ui_center(13, C_DIM, "Circle Pad Pro: searching (try 'on' on the pad)");
            break;
        }
        ui_center(16, cpp.result ? C_WARN : C_DIM, "ir:USER %s %08lX  try %u  reports %u", cpp.step, (unsigned long)cpp.result,
                  cpp.attempts, cpp.stats.reports);
    }
    ui_center(14, C_DIM, "C-Stick %d,%d   ZL %s   ZR %s   R %s", g_dbg_cs_x, g_dbg_cs_y, g_dbg_zl ? "on" : "-",
              g_dbg_zr ? "on" : "-", g_dbg_r ? "on" : "-");
    ui_center(15, C_DIM, "Motion (accel + gyro): %s", cfg->motion ? "sending raw" : "off");

    if (cfg->consolizer) {
        const char *style = C_DIM;
        char text[80];
        switch (ms->state) {
        case MIRROR_SENDING:
            style = C_GOOD;
            if (ms->image_ready)
                snprintf(text, sizeof(text), "Consolizer: bottom screen %lu fps", (unsigned long)diag->fps);
            else
                snprintf(text, sizeof(text), "Consolizer: connected, waiting for image");
            break;
        case MIRROR_WAITING:
            snprintf(text, sizeof(text), "Consolizer: contacting %u.%u.%u.%u...", cfg->consolizer_ip[0],
                     cfg->consolizer_ip[1], cfg->consolizer_ip[2], cfg->consolizer_ip[3]);
            break;
        case MIRROR_NO_RESPONSE:
            style = C_WARN;
            snprintf(text, sizeof(text), "Consolizer: no response from cc3dsfs");
            break;
        case MIRROR_SOCKET_ERROR:
            style = C_BAD;
            snprintf(text, sizeof(text), "Consolizer: could not open port %u", BMP_IMAGE_PORT);
            break;
        case MIRROR_IP_MISMATCH:
            style = C_WARN;
            snprintf(text, sizeof(text), "Consolizer: another 3DS is the slave");
            break;
        case MIRROR_NO_VIDEO:
            style = C_WARN;
            snprintf(text, sizeof(text), "Consolizer: cc3dsfs has no 3DS video");
            break;
        default:
            snprintf(text, sizeof(text), "Consolizer: off");
            break;
        }
        ui_center(17, style, "%s", text);
        ui_center(18, C_DIM, "pictures %lu   dropped %lu   repairs %lu", (unsigned long)diag->frames_done,
                  (unsigned long)diag->frames_abandoned, (unsigned long)diag->nacks_sent);
        ui_center(19, C_DIM, "datagrams received %lu", (unsigned long)diag->packets_rx);
    }

    ui_center(25, C_DIM, "L + R + Start  =  HOME on the target");
    ui_center(26, C_DIM, "Hold  Up + L + Start  to stop input redirection");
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
static void net_send_neutral(int sock, const struct sockaddr_in *target)
{
    uint8_t frame[IR_FRAME_SIZE];
    ir_build_neutral(frame);
    for (int i = 0; i < 3; i++) {
        sendto(sock, frame, sizeof(frame), 0, (const struct sockaddr *)target, sizeof(*target));
        svcSleepThread(5 * 1000 * 1000LL);
    }
}

/* ------------------------------------------------------------------------- */
/* Input gathering                                                           */
/* ------------------------------------------------------------------------- */

static size_t build_packet(uint8_t out[IR_MOTION_FRAME_SIZE], u32 held, u32 *suppress,
                           bool with_motion)
{
    /* Keys that were already down when we connected (e.g. the A used to confirm)
     * stay masked until released, so they are not forwarded to the target. */
    u32 keys = held & ~(*suppress);
    *suppress &= held;

    /* Right stick, ZL and ZR. New 3DS: built in (ir:rst; libctru merges ZL/ZR into the key mask).
     * Old 3DS/2DS: a Circle Pad Pro, read over infrared by cpp_iru.c. Its own R button counts as the R button
     * of the console. A pad that stopped answering reads as released, never as stuck. */
    circlePosition cs = { 0, 0 };
    bool zl = false, zr = false;
    if (g_is_new3ds) {
        irrstCstickRead(&cs);
        zl = (keys & KEY_ZL) != 0;
        zr = (keys & KEY_ZR) != 0;
    } else {
        cppiru_status_t pad;
        cppiru_get(&pad);
        if (pad.state == CPPIRU_CONNECTED && pad.have_report) {
            /* cpp_ref.c applies the pad's calibration, matching Red Viper's cppCircleRead(). */
            cs.dx = (s16)pad.report.x;
            cs.dy = (s16)pad.report.y;
            zl = pad.report.zl;
            zr = pad.report.zr;
            if (pad.report.r)
                keys |= KEY_R;
        }
    }
    g_dbg_cs_x = cs.dx;
    g_dbg_cs_y = cs.dy;
    g_dbg_zl = zl;
    g_dbg_zr = zr;
    g_dbg_r = (keys & KEY_R) != 0 && !g_is_new3ds;

    /* L + R + Start = HOME on the target (the real HOME button belongs to this console).
     * Once the combo is pressed, L/R/Start stay hidden from the target until all three are
     * released, so a half-released combo doesn't leak a stray L+Start. HOME itself is
     * released as soon as the first of the three is let go. */
    static bool home_latched;
    bool home = (keys & HOME_COMBO) == HOME_COMBO;
    if (home)
        home_latched = true;
    else if ((keys & HOME_COMBO) == 0)
        home_latched = false;
    if (home_latched)
        keys &= ~HOME_COMBO;

    ir_input_t in;
    memset(&in, 0, sizeof(in));
    in.keys = keys;
    in.home = home;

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

    in.cstick_x = cs.dx;
    in.cstick_y = cs.dy;
    in.zl = zl;
    in.zr = zr;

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
/* Deciding when to send                                                     */
/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* Setup screen input                                                        */
/* ------------------------------------------------------------------------- */

static void ip_adjust(uint8_t ip[4], int octet, int delta)
{
    ip[octet] = (uint8_t)(ip[octet] + delta);   /* wraps inside 0-255 */
}

/* Returns true if something changed */
static bool setup_input(ir_config_t *cfg, int *item, int oct[2], u32 down, u32 rep)
{
    bool changed = false;

    if (down & KEY_X) { *item = (*item + 1) % ITEM_COUNT; changed = true; }
    if (down & KEY_Y) { *item = (*item + ITEM_COUNT - 1) % ITEM_COUNT; changed = true; }

    if (*item == ITEM_CONSOLIZER) {
        if (down & (KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT | KEY_L | KEY_R)) {
            cfg->consolizer = !cfg->consolizer;
            changed = true;
        }
        return changed;
    }

    int which = (*item == ITEM_TARGET_IP) ? 0 : 1;
    uint8_t *ip = (*item == ITEM_TARGET_IP) ? cfg->ip : cfg->consolizer_ip;

    if (rep & KEY_DRIGHT) { oct[which] = (oct[which] + 1) & 3; changed = true; }
    if (rep & KEY_DLEFT)  { oct[which] = (oct[which] + 3) & 3; changed = true; }
    if (rep & KEY_DUP)    { ip_adjust(ip, oct[which], 1);   changed = true; }
    if (rep & KEY_DDOWN)  { ip_adjust(ip, oct[which], -1);  changed = true; }
    if (rep & KEY_R)      { ip_adjust(ip, oct[which], 10);  changed = true; }
    if (rep & KEY_L)      { ip_adjust(ip, oct[which], -10); changed = true; }
    return changed;
}

/* ------------------------------------------------------------------------- */
/* main                                                                      */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);                 /* top: text, RGB565, single buffer (drawn row by row) */

    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, true);
    gfxSwapBuffersGpu();
    gspWaitForVBlank();
    bottom_white();                             /* once for each of the two buffers */
    bottom_white();

    APT_CheckNew3DS(&g_is_new3ds);
    acInit();

    u32 *soc_buf = (u32 *)memalign(0x1000, SOC_BUFFERSIZE);
    bool soc_ok = soc_buf && R_SUCCEEDED(socInit(soc_buf, SOC_BUFFERSIZE));
    bool discovery_ok = soc_ok && discovery_init();
    mirror_init();

    aptHookCookie apt_cookie;
    aptHook(&apt_cookie, apt_hook_cb, NULL);

    /* Old 3DS/2DS: talk to a Circle Pad Pro through ir:USER (New 3DS has its C-Stick built in) */
    if (!g_is_new3ds)
        cppiru_init();

    ir_config_t cfg;
    config_load(&cfg);

    bool motion_on = cfg.motion;
    if (motion_on) {
        HIDUSER_EnableAccelerometer();
        HIDUSER_EnableGyroscope();
    }

    hidSetRepeatParameters(POLL_RATE_HZ / 4, POLL_RATE_HZ / 20);   /* 250 ms, then every 50 ms */

    app_state_t state = ST_SETUP;
    int  item = ITEM_TARGET_IP;
    int  oct[2] = { 3, 3 };
    char msg[64] = "";
    if (!soc_ok)
        snprintf(msg, sizeof(msg), "Network init failed");

    int  sock = -1;
    struct sockaddr_in target;                  /* the 3DS that is controlled */
    memset(&target, 0, sizeof(target));

    sender_state_t snd;
    memset(&snd, 0, sizeof(snd));
    send_policy_t policy = { SYSCLOCK_ARM11, STREAM_MAX_HZ, MOTION_KEEPALIVE_MS, 0, false };

    bool wait_release = false;        /* after stopping: ignore keys until combo released */
    u32  suppress     = 0;
    bool dirty        = true;

    u32  pps = 0, sent_this_sec = 0;
    int  send_errors = 0, last_errno = 0;
    bool wifi_ok = true;

    mirror_status_t ms, ms_diag;
    memset(&ms, 0, sizeof(ms));
    memset(&ms_diag, 0, sizeof(ms_diag));
    u64 last_diag = 0;
    bool bottom_has_image = false;

    const u64 ticks_per_poll = SYSCLOCK_ARM11 / POLL_RATE_HZ;
    const u64 ticks_per_draw = ms_to_ticks(UI_REFRESH_MS);
    u64 next_poll   = svcGetSystemTick();
    u64 last_draw   = 0;
    u64 sec_start   = next_poll;

    while (aptMainLoop()) {
        hidScanInput();
        if (!g_is_new3ds && g_cpp_resume_requested) {
            g_cpp_resume_requested = false;
            cppiru_init();
        }
        const u32 held = hidKeysHeld();
        const u32 down = hidKeysDown();
        const u32 rep  = hidKeysDownRepeat();
        u64 now = svcGetSystemTick();

        if (!g_is_new3ds)
            cppiru_update();                      /* cheap while nothing happens */

        /* Presence endpoint is active in both setup and connected screens. */
        if (discovery_ok)
            discovery_update();

        if (g_need_refresh) {
            g_need_refresh = false;
            refresh_screens(&bottom_has_image);
            dirty = true;
        }

        if (state == ST_SETUP) {
            if (wait_release) {
                if ((held & STOP_COMBO) == 0) {
                    wait_release = false;
                    dirty = true;
                }
            } else {
                if (setup_input(&cfg, &item, oct, down, rep)) {
                    msg[0] = 0;
                    dirty = true;
                }

                if (down & KEY_START)
                    break;

                if (down & KEY_A) {
                    dirty = true;
                    if (!soc_ok) {
                        snprintf(msg, sizeof(msg), "Network init failed");
                    } else if ((cfg.ip[0] | cfg.ip[1] | cfg.ip[2] | cfg.ip[3]) == 0) {
                        snprintf(msg, sizeof(msg), "0.0.0.0 is not a valid target");
                    } else if (cfg.consolizer &&
                               (cfg.consolizer_ip[0] | cfg.consolizer_ip[1] | cfg.consolizer_ip[2] | cfg.consolizer_ip[3]) == 0) {
                        snprintf(msg, sizeof(msg), "Consolizer IP 0.0.0.0 is not valid");
                    } else {
                        bool saved = config_save(&cfg);
                        sock = net_open(cfg.ip, &target);
                        if (sock < 0) {
                            snprintf(msg, sizeof(msg), "Could not open socket (%s)", strerror(errno));
                        } else {
                            state = ST_CONNECTED;
                            suppress = held;           /* don't forward the confirming A */
                            g_tx_total = g_tx_eagain = g_tx_errors = 0;
                            pps = sent_this_sec = 0;
                            send_errors = 0;
                            sec_start = now;
                            snd.have_last = false;     /* first packet goes out right away */
                            msg[0] = 0;
                            memset(&ms, 0, sizeof(ms));
                            if (cfg.consolizer)
                                mirror_start(cfg.consolizer_ip);
                            if (!saved)
                                snprintf(msg, sizeof(msg), "Could not save settings to SD card");
                        }
                    }
                }
            }
        } else { /* ST_CONNECTED */
            if ((held & STOP_COMBO) == STOP_COMBO) {
                net_send_neutral(sock, &target);
                close(sock);
                sock = -1;
                mirror_stop();
                state = ST_SETUP;
                wait_release = true;
                snprintf(msg, sizeof(msg), "Input redirection stopped");
                g_ui_poll_mirror = false;
                dirty = true;
            } else {
                /* cc3dsfs: pictures, repairs, and whether it wants our inputs sent through it */
                g_ui_poll_mirror = cfg.consolizer;
                if (cfg.consolizer) {
                    mirror_poll();
                    mirror_get_status(&ms);
                    if (now - last_diag >= ms_to_ticks(DIAG_REFRESH_MS)) {
                        last_diag = now;
                        ms_diag = ms;
                    }
                }

                policy.motion_on = motion_on;
                policy.keepalive_ms = cfg.keepalive_ms;

                uint8_t pkt[IR_MOTION_FRAME_SIZE];
                size_t len = build_packet(pkt, held, &suppress, motion_on);

                if (policy_should_send(&policy, &snd, pkt, len, now)) {
                    ssize_t r = sendto(sock, pkt, len, 0, (struct sockaddr *)&target, sizeof(target));
                    ssize_t expected = (ssize_t)len;
                    if (r == expected) {
                        policy_record_sent(&snd, pkt, len, now);
                        sent_this_sec++;
                        g_tx_total++;
                        send_errors = 0;
                    } else if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        g_tx_eagain++;                 /* not sent: tried again on the next pass */
                    } else {
                        send_errors++;
                        g_tx_errors++;
                        last_errno = g_tx_last_errno = errno;
                    }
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

                /* Bottom screen: the picture from cc3dsfs while it is sending, white otherwise */
                if (cfg.consolizer) {
                    if (ms.image_ready) {
                        u16 w, h;
                        u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
                        if (fb && mirror_take_frame((uint16_t *)fb)) {
                            gfxFlushBuffers();
                            gfxSwapBuffers();
                            bottom_has_image = true;
                        }
                    } else if (bottom_has_image) {
                        bottom_white();
                        bottom_has_image = false;
                    }
                }
            }
        }

        if (state == ST_SETUP && bottom_has_image) {
            bottom_white();
            bottom_has_image = false;
        }

        if (dirty || now - last_draw >= ticks_per_draw) {
            if (state == ST_SETUP)
                build_setup_screen(&cfg, item, oct, msg);
            else
                build_connected_screen(&cfg, pps, wifi_ok, send_errors, last_errno, &ms, &ms_diag);
            ui_flush();
            last_draw = now;
            dirty = false;
        }

        /* Fixed-rate pacing of the polling loop. */
        next_poll += ticks_per_poll;
        u64 t = svcGetSystemTick();
        if (next_poll > t)
            svcSleepThread((s64)((next_poll - t) * 1000000000ULL / SYSCLOCK_ARM11));
        else
            next_poll = t;                            /* fell behind (or woke from sleep) */
    }

    /* Leave the target in a clean state. */
    if (sock >= 0) {
        net_send_neutral(sock, &target);
        close(sock);
    }

    mirror_exit();
    if (discovery_ok)
        discovery_exit();
    aptUnhook(&apt_cookie);

    if (motion_on) {
        HIDUSER_DisableGyroscope();
        HIDUSER_DisableAccelerometer();
    }
    if (!g_is_new3ds)
        cppiru_exit();
    if (soc_ok)
        socExit();
    free(soc_buf);
    acExit();
    gfxExit();
    return 0;
}
