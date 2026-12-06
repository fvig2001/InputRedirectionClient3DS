/* config.h - persistent settings (target IP, motion on/off) stored on the SD card. */
#ifndef IR_CONFIG_H
#define IR_CONFIG_H

#include <stdint.h>
#include <stdbool.h>

#define IR_CONFIG_DIR   "sdmc:/3ds/InputRedirectionClient"
#define IR_CONFIG_PATH  IR_CONFIG_DIR "/config.ini"

typedef struct {
    uint8_t  ip[4];              /* target 3DS IPv4 address (the one running Luma Input Redirection) */
    bool     motion;             /* send accelerometer + gyroscope (36-byte packets) */
    bool     consolizer;         /* talk to cc3dsfs and show its bottom screen image */
    uint8_t  consolizer_ip[4];   /* IPv4 address of the PC running cc3dsfs ("Consolizer") */
    uint32_t keepalive_ms;       /* 0 = only send on changes. >0 = also repeat the last state when idle */
} ir_config_t;

void config_defaults(ir_config_t *cfg);
/* Returns true if a file was found and parsed (missing keys keep their defaults). */
bool config_load(ir_config_t *cfg);
bool config_save(const ir_config_t *cfg);

#endif
