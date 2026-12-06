/* config.c - see config.h */
#include "config.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

void config_defaults(ir_config_t *cfg)
{
    cfg->ip[0] = 192;
    cfg->ip[1] = 168;
    cfg->ip[2] = 1;
    cfg->ip[3] = 100;
    cfg->motion = true;
    cfg->consolizer = false;
    cfg->consolizer_ip[0] = 192;
    cfg->consolizer_ip[1] = 168;
    cfg->consolizer_ip[2] = 1;
    cfg->consolizer_ip[3] = 50;
    cfg->keepalive_ms = 0;
}

/* Parses "a.b.c.d" into 4 bytes. Returns true on success. */
static bool parse_ip(const char *text, uint8_t out[4])
{
    unsigned a, b, c, d;
    if (sscanf(text, " %u.%u.%u.%u", &a, &b, &c, &d) != 4)
        return false;
    if (a > 255 || b > 255 || c > 255 || d > 255)
        return false;
    out[0] = (uint8_t)a;
    out[1] = (uint8_t)b;
    out[2] = (uint8_t)c;
    out[3] = (uint8_t)d;
    return true;
}

bool config_load(ir_config_t *cfg)
{
    config_defaults(cfg);

    FILE *f = fopen(IR_CONFIG_PATH, "r");
    if (!f)
        return false;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[32], value[64];
        if (line[0] == '#')
            continue;
        if (sscanf(line, " %31[^= \t] = %63[^\r\n]", key, value) != 2)
            continue;

        int v;
        if (strcmp(key, "ip") == 0) {
            parse_ip(value, cfg->ip);
        } else if (strcmp(key, "consolizer_ip") == 0) {
            parse_ip(value, cfg->consolizer_ip);
        } else if (strcmp(key, "motion") == 0 && sscanf(value, "%d", &v) == 1) {
            cfg->motion = (v != 0);
        } else if (strcmp(key, "consolizer") == 0 && sscanf(value, "%d", &v) == 1) {
            cfg->consolizer = (v != 0);
        } else if (strcmp(key, "keepalive_ms") == 0 && sscanf(value, "%d", &v) == 1) {
            cfg->keepalive_ms = (v < 0) ? 0 : (v > 60000 ? 60000 : (uint32_t)v);
        }
    }
    fclose(f);
    return true;
}

bool config_save(const ir_config_t *cfg)
{
    mkdir("sdmc:/3ds", 0777);          /* ignore errors: usually exists already */
    mkdir(IR_CONFIG_DIR, 0777);

    FILE *f = fopen(IR_CONFIG_PATH, "w");
    if (!f)
        return false;
    fprintf(f, "# Input Redirection Client 3DS\n");
    fprintf(f, "ip=%u.%u.%u.%u\n", cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3]);
    fprintf(f, "# 1 = also send accelerometer + gyroscope (needs the Luma3DS Consolizer fork on the target)\n");
    fprintf(f, "motion=%d\n", cfg->motion ? 1 : 0);
    fprintf(f, "# 1 = show the bottom screen image sent by cc3dsfs (\"Consolizer\") on the bottom screen\n");
    fprintf(f, "consolizer=%d\n", cfg->consolizer ? 1 : 0);
    fprintf(f, "consolizer_ip=%u.%u.%u.%u\n", cfg->consolizer_ip[0], cfg->consolizer_ip[1],
            cfg->consolizer_ip[2], cfg->consolizer_ip[3]);
    fprintf(f, "# 0 = send only when something changes. >0 = also repeat the current state after this many ms of silence\n");
    fprintf(f, "keepalive_ms=%lu\n", (unsigned long)cfg->keepalive_ms);
    int rc = fclose(f);
    return rc == 0;
}
