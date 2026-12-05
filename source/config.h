/* config.h - persistent settings (target IP, motion on/off) stored on the SD card. */
#ifndef IR_CONFIG_H
#define IR_CONFIG_H

#include <stdint.h>
#include <stdbool.h>

#define IR_CONFIG_DIR   "sdmc:/3ds/InputRedirectionClient"
#define IR_CONFIG_PATH  IR_CONFIG_DIR "/config.ini"

typedef struct {
    uint8_t ip[4];   /* target 3DS IPv4 address */
    bool    motion;  /* send accelerometer + gyroscope (36-byte packets) */
} ir_config_t;

void config_defaults(ir_config_t *cfg);
/* Returns true if a file was found and parsed (missing keys keep their defaults). */
bool config_load(ir_config_t *cfg);
bool config_save(const ir_config_t *cfg);

#endif
