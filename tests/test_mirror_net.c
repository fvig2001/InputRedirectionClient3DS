/* Runs the real mirror.c on a PC against a fake cc3dsfs on the loopback interface, with packets lost on the way.
 *   gcc -O2 -Wall -Ishim -I../source test_mirror_net.c ../source/mirror.c ../source/mirror_assembler.c -o test_mirror_net && ./test_mirror_net */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "mirror.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

/* ---- the fake PC ---- */
static int pc;
static struct sockaddr_in slave;
static bool have_slave;
static uint8_t picture[BMP_FRAME_BYTES];
static uint32_t frame_id;
static int next_fragment = BMP_FRAGMENTS_PER_FRAME;   /* fragments of the current picture still to send */
static double next_picture_at, picture_period = 0.3, hold_until;
static unsigned long sent_fragments, dropped_fragments, resent_fragments;
static int bye_seen;
static double loss;
static uint8_t reply_state = BMP_STATE_SENDING;

static void make_picture(unsigned seed)
{
    for (size_t i = 0; i < sizeof(picture); i++)
        picture[i] = (uint8_t)((i * 13 + seed * 29 + (i >> 7)) & 0xFF);
    picture[0] = (uint8_t)(seed & 0xFF);       /* the picture says which one it is */
    picture[1] = (uint8_t)(seed >> 8);
}

static void send_fragment(int index, bool is_resend)
{
    uint8_t pkt[BMP_MAX_PACKET_SIZE];
    bmp_fragment_t f = { frame_id, (uint16_t)index, BMP_FRAGMENTS_PER_FRAME, BMP_WIDTH, BMP_HEIGHT,
                         BMP_FORMAT_RGB565, BMP_FRAGMENT_PAYLOAD };
    bmp_write_fragment_header(pkt, &f);
    memcpy(pkt + BMP_FRAGMENT_HEADER_SIZE, picture + (size_t)index * BMP_FRAGMENT_PAYLOAD, BMP_FRAGMENT_PAYLOAD);
    sent_fragments++;
    if (is_resend) resent_fragments++;
    if ((rand() / (double)RAND_MAX) < loss) { dropped_fragments++; return; }   /* lost on the way */
    sendto(pc, pkt, BMP_FRAGMENT_HEADER_SIZE + BMP_FRAGMENT_PAYLOAD, 0, (struct sockaddr *)&slave, sizeof(slave));
}

static void pc_step(double t, unsigned *seed)
{
    uint8_t buf[256];
    for (;;) {
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(pc, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) break;
        uint32_t nonce, id; uint8_t missing[16];
        if (bmp_parse_request(buf, (size_t)n, &nonce)) {
            slave = from; have_slave = true;
            uint8_t out[BMP_REPLY_SIZE];
            bmp_reply_t r = { nonce, reply_state, 0, 100, BMP_WIDTH, BMP_HEIGHT };
            bmp_write_reply(out, &r);
            sendto(pc, out, sizeof(out), 0, (struct sockaddr *)&from, fl);
        } else if (bmp_parse_bye(buf, (size_t)n, &nonce)) {
            bye_seen++;
            have_slave = false;
        } else if (bmp_parse_nack(buf, (size_t)n, &id, missing)) {
            if (id == frame_id) {
                int m = 0;
                for (int i = 0; i < BMP_FRAGMENTS_PER_FRAME; i++)
                    if (missing[i >> 3] & (1u << (i & 7))) { send_fragment(i, true); m++; }
                hold_until = t + (BMP_REPAIR_HOLD_NACK_MS + BMP_REPAIR_HOLD_PER_FRAGMENT_MS * m) / 1000.0;
            }
        }
    }
    if (!have_slave || reply_state != BMP_STATE_SENDING) return;
    if (next_fragment >= BMP_FRAGMENTS_PER_FRAME) {
        if (t >= next_picture_at && t >= hold_until) {   /* a new picture every picture_period, after the repair window */
            frame_id++; make_picture((*seed)++); next_fragment = 0; next_picture_at = t + picture_period;
        }
        return;
    }
    for (int k = 0; k < 2 && next_fragment < BMP_FRAGMENTS_PER_FRAME; k++)   /* paced: 2 fragments per step */
        send_fragment(next_fragment++, false);
    if (next_fragment >= BMP_FRAGMENTS_PER_FRAME)
        hold_until = t + BMP_REPAIR_HOLD_MS / 1000.0;
}

/* what mirror_take_frame should give for the picture `seed` (3DS framebuffer layout) */
static int check_frame(const uint16_t *fb, unsigned seed)
{
    make_picture(seed);
    int bad = 0;
    for (int y = 0; y < BMP_HEIGHT; y++)
        for (int x = 0; x < BMP_WIDTH; x++) {
            size_t i = ((size_t)y * BMP_WIDTH + x) * 2;
            uint16_t v = (uint16_t)(picture[i] | (picture[i + 1] << 8));
            if (fb[x * BMP_HEIGHT + (BMP_HEIGHT - 1 - y)] != v) bad++;
        }
    return bad;
}

static void run(double loss_rate, double seconds, unsigned long *pictures, unsigned long *corrupt, unsigned long *repairs)
{
    loss = loss_rate;
    sent_fragments = dropped_fragments = resent_fragments = 0;
    have_slave = false; hold_until = 0; frame_id = 100; next_fragment = BMP_FRAGMENTS_PER_FRAME; next_picture_at = 0;
    unsigned seed = 1;
    const uint8_t ip[4] = { 127, 0, 0, 1 };
    mirror_start(ip);
    static uint16_t fb[BMP_WIDTH * BMP_HEIGHT];
    unsigned long taken = 0, bad_frames = 0;
    double end = now_s() + seconds;
    while (now_s() < end) {
        pc_step(now_s(), &seed);
        mirror_poll();                          /* the 3DS main loop calls this about 240 times a second */
        mirror_status_t st; mirror_get_status(&st);
        if (st.image_ready && mirror_take_frame(fb)) {
            taken++;
            /* pixel (0,0) names the picture; then every pixel must match that picture */
            unsigned which = fb[0 * BMP_HEIGHT + (BMP_HEIGHT - 1)];
            if (check_frame(fb, which) != 0) bad_frames++;
        }
        usleep(4000);
    }
    mirror_status_t st; mirror_get_status(&st);
    *pictures = taken; *corrupt = bad_frames; *repairs = st.nacks_sent;
    CHECK(st.state == MIRROR_SENDING, "the 3DS is the slave: %d", st.state);
    mirror_stop();
}

int main(void)
{
    srand(42);
    pc = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_addr.s_addr = inet_addr("127.0.0.1"); a.sin_port = htons(BMP_CONTROL_PORT);
    if (bind(pc, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("bind 4952"); return 2; }
    fcntl(pc, F_SETFL, fcntl(pc, F_GETFL, 0) | O_NONBLOCK);
    mirror_init();

    unsigned long pictures, corrupt, repairs;

    run(0.0, 2.0, &pictures, &corrupt, &repairs);
    printf("no loss:   %lu pictures, %lu corrupt, %lu repair requests\n", pictures, corrupt, repairs);
    CHECK(pictures >= 5 && corrupt == 0 && repairs == 0, "lossless pictures arrive intact without any repair");

    run(0.05, 4.0, &pictures, &corrupt, &repairs);
    printf("5%% loss:   %lu pictures (%lu fragments dropped, %lu resent), %lu corrupt, %lu repair requests\n", pictures,
           dropped_fragments, resent_fragments, corrupt, repairs);
    CHECK(pictures >= 9 && corrupt == 0, "with 5%% loss most pictures arrive (without repairs about 1 in 1000 would)");
    CHECK(repairs <= pictures * 3, "at most a few repair requests per picture at 5%% loss (%lu requests for %lu pictures)", repairs, pictures);

    run(0.20, 4.0, &pictures, &corrupt, &repairs);
    printf("20%% loss:  %lu pictures (%lu fragments dropped, %lu resent), %lu corrupt, %lu repair requests\n", pictures,
           dropped_fragments, resent_fragments, corrupt, repairs);
    CHECK(pictures >= 7 && corrupt == 0, "with 20%% loss pictures still arrive and are never mixed up");
    CHECK(repairs <= pictures * 5, "no storm of repair requests at 20%% loss (%lu requests for %lu pictures)", repairs, pictures);

    picture_period = 0.0;                        /* back to back: there is never a pause to wait for */
    run(0.05, 4.0, &pictures, &corrupt, &repairs);
    printf("5%% loss, back to back: %lu pictures (%lu dropped, %lu resent), %lu corrupt, %lu repair requests\n", pictures,
           dropped_fragments, resent_fragments, corrupt, repairs);
    CHECK(pictures >= 8 && corrupt == 0, "back to back pictures are repaired too");
    picture_period = 0.3;

    /* state changes seen by the 3DS */
    reply_state = BMP_STATE_IP_MISMATCH; loss = 0;
    const uint8_t ip[4] = { 127, 0, 0, 1 };
    mirror_start(ip);
    have_slave = false;
    double end = now_s() + 1.5; unsigned seed = 1;
    while (now_s() < end) { pc_step(now_s(), &seed); mirror_poll(); usleep(4000); }
    mirror_status_t st; mirror_get_status(&st);
    CHECK(st.state == MIRROR_IP_MISMATCH && !st.image_ready, "not accepted: %d", st.state);
    mirror_stop();

    mirror_start(ip);                            /* nobody answers */
    have_slave = false; reply_state = BMP_STATE_SENDING;
    end = now_s() + 0.3;
    while (now_s() < end) mirror_poll();         /* PC side never stepped: no replies */
    mirror_get_status(&st);
    CHECK(st.state == MIRROR_WAITING, "waiting state: %d", st.state);
    mirror_stop();
    mirror_get_status(&st);
    CHECK(st.state == MIRROR_OFF, "off after stop");

    /* mirror_stop() says goodbye */
    mirror_start(ip);
    have_slave = false; reply_state = BMP_STATE_SENDING; bye_seen = 0;
    end = now_s() + 0.4;
    while (now_s() < end) { pc_step(now_s(), &seed); mirror_poll(); usleep(4000); }
    CHECK(have_slave, "cc3dsfs heard the 3DS");
    mirror_stop();
    end = now_s() + 0.3;
    while (now_s() < end) { pc_step(now_s(), &seed); usleep(2000); }
    CHECK(bye_seen >= 1, "goodbye received when stopping (%d)", bye_seen);

    printf("%s\n", fails ? "FAILED" : "ALL NETWORK TESTS PASSED");
    return fails != 0;
}
