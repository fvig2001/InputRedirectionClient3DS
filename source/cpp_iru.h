/*
 * cpp_iru.h - reads a Circle Pad Pro on an Old 3DS / 2DS through the ir:USER service (see cpp_proto.h).
 *
 * New 3DS has its own C-Stick, ZL and ZR (read through ir:rst, in main.c); this is for the console that has none.
 * The ir:USER transport runs in a dedicated worker thread, following the implementation
 * used by Red Viper. Call cppiru_init() once, cppiru_update() from the main loop and
 * cppiru_get() to read the latest calibrated stick and button state. Call cppiru_exit()
 * before APT suspends the application; initialize it again after wakeup.
 */
#ifndef CPP_IRU_H
#define CPP_IRU_H

#include <stdbool.h>
#include <stdint.h>

#include "cpp_proto.h"

typedef enum {
    CPPIRU_OFF = 0,       /* not started */
    CPPIRU_NO_SERVICE,    /* ir:USER could not be set up: see step / result */
    CPPIRU_SEARCHING,     /* waiting for a Circle Pad Pro to answer (tries again by itself) */
    CPPIRU_CONNECTED      /* reports are arriving */
} cppiru_state_t;

typedef struct {
    cppiru_state_t state;
    bool           have_report;    /* a report arrived (and is recent) */
    cpp_report_t   report;         /* calibrated stick coordinates and ZL/ZR/R pressed */
    const char    *step;           /* the last IPC step that failed (or, while none did, the last one that ran) */
    uint32_t       result;         /* its result code (0 = no failure so far) */
    unsigned       attempts;       /* connection attempts so far */
    cpp_stats_t    stats;
} cppiru_status_t;

bool cppiru_init(void);
void cppiru_exit(void);
void cppiru_update(void);
void cppiru_get(cppiru_status_t *out);

#endif
