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
}

bool config_load(ir_config_t *cfg)
{
    config_defaults(cfg);

    FILE *f = fopen(IR_CONFIG_PATH, "r");
    if (!f)
        return false;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        unsigned a, b, c, d;
        int v;
        if (sscanf(line, "ip = %u.%u.%u.%u", &a, &b, &c, &d) == 4 ||
            sscanf(line, "ip=%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
            if (a < 256 && b < 256 && c < 256 && d < 256) {
                cfg->ip[0] = (uint8_t)a;
                cfg->ip[1] = (uint8_t)b;
                cfg->ip[2] = (uint8_t)c;
                cfg->ip[3] = (uint8_t)d;
            }
        } else if (sscanf(line, "motion = %d", &v) == 1 ||
                   sscanf(line, "motion=%d", &v) == 1) {
            cfg->motion = (v != 0);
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
    int rc = fclose(f);
    return rc == 0;
}
