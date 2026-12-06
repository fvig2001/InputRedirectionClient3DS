/*
 * mirror.h - receives the bottom screen image from cc3dsfs ("Consolizer").
 * A background thread owns the UDP socket: it pings cc3dsfs once a second, reads the replies and
 * reassembles the image fragments (see mirror_proto.h). The main thread only polls the status and
 * takes finished frames.
 */
#ifndef MIRROR_H
#define MIRROR_H

#include <3ds.h>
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
    uint32_t       fps;          /* complete frames received in the last second */
    uint16_t       interval_ms;  /* interval configured in cc3dsfs (from its reply) */
    bool           image_ready;  /* at least one frame was received in the SENDING state */
} mirror_status_t;

/* Call once after socInit(). Creates the worker thread (idle until mirror_start). */
bool mirror_init(bool is_new3ds);
void mirror_exit(void);

/* Start/stop talking to cc3dsfs at the given IPv4 address. */
void mirror_start(const uint8_t ip[4]);
void mirror_stop(void);

void mirror_get_status(mirror_status_t *out);

/* Copies the newest frame, if there is one that was not taken yet, into dst (BMP_FRAME_BYTES,
 * layout of a GSP_RGB565_OES bottom screen framebuffer). Returns true if dst was written. */
bool mirror_take_frame(uint16_t *dst);

#endif
