/* cpp_iru.c - Circle Pad Pro input using the real ir:USER exchange from Red Viper. */
#include "cpp_iru.h"
#include "cpp.h"
#include <3ds.h>
#include <string.h>

static bool g_started;

bool cppiru_init(void)
{
    if (g_started)
        return true;
    Result r = cppInit();
    g_started = R_SUCCEEDED(r);
    return g_started;
}

void cppiru_exit(void)
{
    if (!g_started)
        return;
    cppExit();
    g_started = false;
}

void cppiru_update(void)
{
    if (g_started)
        cppScanInput();
}

void cppiru_get(cppiru_status_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    if (!g_started) {
        out->state = CPPIRU_OFF;
        return;
    }

    cppScanInput();
    out->state = cppGetConnected() ? CPPIRU_CONNECTED : CPPIRU_SEARCHING;
    out->have_report = cppGetConnected();
    out->step = "Red Viper ir:USER worker";
    circlePosition pos = {0, 0};
    cppCircleRead(&pos);
    out->report.x = pos.dx;
    out->report.y = pos.dy;
    u32 keys = cppKeysHeld();
    out->report.zl = (keys & KEY_ZL) != 0;
    out->report.zr = (keys & KEY_ZR) != 0;
    out->report.r  = (keys & KEY_R) != 0;
}
