/*
 * mirror.h - talks to cc3dsfs ("Consolizer"): receives the bottom screen picture and learns whether the
 * inputs have to be sent through it (see mirror_proto.h).
 *
 * Everything runs on the caller's thread: mirror_poll() is called from the main loop. There is no
 * extra thread, so only one thread ever uses the socket service, and the socket is read at a
 * relaxed pace while nothing is arriving.
 */
#ifndef MIRROR_H
#define MIRROR_H

#include <stdbool.h>
#include <stdint.h>

#include "mirror_proto.h"

typedef enum {
    MIRROR_OFF = 0,        /* feature not running */
    MIRROR_WAITING,        /* asked, no answer yet */
    MIRROR_NO_RESPONSE,    /* no answer from cc3dsfs for a while */
    MIRROR_SOCKET_ERROR,   /* could not open/bind the UDP socket */
    MIRROR_DISABLED,       /* cc3dsfs answered: sending is disabled there */
    MIRROR_IP_MISMATCH,    /* cc3dsfs answered: this 3DS is not its configured slave */
    MIRROR_NO_VIDEO,       /* cc3dsfs answered: it has no 3DS video to send */
    MIRROR_SENDING         /* cc3dsfs is sending us the bottom screen */
} mirror_state_t;

typedef struct {
    mirror_state_t state;
    bool           relay;         /* cc3dsfs answered recently and wants our inputs sent to it */
    bool           image_ready;   /* a picture was received in the SENDING state */
    uint16_t       interval_ms;   /* interval configured in cc3dsfs (from its reply) */
    uint32_t       fps;           /* complete pictures received in the last second */
    /* for the diagnostics line */
    uint32_t       packets_rx;    /* datagrams from cc3dsfs */
    uint32_t       frames_done;
    uint32_t       frames_abandoned; /* pictures given up on: the next one started before this one was whole */
    uint32_t       nacks_sent;
    uint32_t       send_errors;   /* failed pings / nacks */
} mirror_status_t;

void mirror_init(void);
void mirror_exit(void);

/* Start/stop talking to cc3dsfs at the given IPv4 address (bytes in network order). */
void mirror_start(const uint8_t ip[4]);
void mirror_stop(void);

/* Call every iteration of the main loop while started. Cheap when nothing is happening. */
void mirror_poll(void);

void mirror_get_status(mirror_status_t *out);

/* Copies the newest picture, if it wasn't taken yet, into dst (BMP_FRAME_BYTES, the layout of a
 * GSP_RGB565_OES bottom screen framebuffer). Returns true if dst was written. */
bool mirror_take_frame(uint16_t *dst);

#endif
