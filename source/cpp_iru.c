/* cpp_iru.c - see cpp_iru.h */
#include "cpp_iru.h"

#include <3ds.h>
#include <malloc.h>
#include <string.h>

#define CONNECT_TIMEOUT_MS   2500   /* no pad answered: hang up and try again */
#define RECONNECT_PAUSE_MS   500    /* between hanging up and trying again */
#define START_RESEND_MS      1000   /* repeat the "start polling" request while no report arrives */
#define REPORT_STALE_MS      400    /* a report older than this is not the state of the pad any more */
#define REPORT_LOST_MS       1500   /* ... and after this the link is considered gone */

/* ir:USER command ids */
#define IRU_CMD_FINALIZE_IRNOP     0x0002
#define IRU_CMD_REQUIRE_CONNECTION 0x0006
#define IRU_CMD_DISCONNECT         0x0009
#define IRU_CMD_SEND_IRNOP         0x000D
#define IRU_CMD_INIT_IRNOP_SHARED  0x0018
#define IRU_CMD_RELEASE_RECEIVED   0x0019

static Handle    g_service;
static Handle    g_shared_handle;
static u8       *g_shared;
static bool      g_ready;

static cppiru_state_t g_state;
static bool      g_have_report;
static cpp_report_t g_report;
static const char *g_step = "";
static Result    g_result;
static unsigned  g_attempts;
static cpp_stats_t g_stats;

static bool      g_waiting_reconnect;
static bool      g_start_sent;
static u64       g_connect_ms, g_last_start_ms, g_last_report_ms, g_hangup_ms;

static u64 now_ms(void)
{
    return svcGetSystemTick() * 1000ULL / SYSCLOCK_ARM11;
}

/* A failure stays on record (a later success must not hide it); until there is one, the last step is shown */
static void note(const char *step, Result r)
{
    if (R_FAILED(r)) {
        g_step = step;
        g_result = r;
    } else if (R_SUCCEEDED(g_result)) {
        g_step = step;
    }
}

/* ---- the ir:USER commands (the layouts are the ones the Citra/Azahar emulators implement) ---- */

static Result iru_init_shared(void)
{
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(IRU_CMD_INIT_IRNOP_SHARED, 6, 2);
    cmd[1] = CPP_SHARED_SIZE;
    cmd[2] = CPP_RECV_BUFFER_SIZE;
    cmd[3] = CPP_RECV_PACKETS;
    cmd[4] = CPP_SEND_BUFFER_SIZE;
    cmd[5] = CPP_SEND_PACKETS;
    cmd[6] = CPP_BAUD_RATE;
    cmd[7] = IPC_Desc_SharedHandles(1);
    cmd[8] = g_shared_handle;
    Result r = svcSendSyncRequest(g_service);
    return R_FAILED(r) ? r : (Result)cmd[1];
}

static Result iru_simple(u32 command, u32 normal_params, u32 param)
{
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(command, normal_params, 0);
    if (normal_params > 0)
        cmd[1] = param;
    Result r = svcSendSyncRequest(g_service);
    return R_FAILED(r) ? r : (Result)cmd[1];
}

static Result iru_send_irnop(const u8 *data, u32 size)
{
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(IRU_CMD_SEND_IRNOP, 1, 2);
    cmd[1] = size;
    cmd[2] = IPC_Desc_StaticBuffer(size, 0);
    cmd[3] = (u32)data;
    Result r = svcSendSyncRequest(g_service);
    return R_FAILED(r) ? r : (Result)cmd[1];
}

/* ---- connection handling ---- */

static void request_connection(u64 now)
{
    g_attempts++;
    g_connect_ms = now;
    g_start_sent = false;
    g_waiting_reconnect = false;
    note("RequireConnection", iru_simple(IRU_CMD_REQUIRE_CONNECTION, 1, CPP_DEVICE_ID));
    g_state = CPPIRU_SEARCHING;
}

static void hang_up(u64 now)
{
    note("Disconnect", iru_simple(IRU_CMD_DISCONNECT, 0, 0));
    g_have_report = false;
    g_state = CPPIRU_SEARCHING;
    g_waiting_reconnect = true;
    g_hangup_ms = now;
}

static void send_start_request(u64 now)
{
    static u8 request[3];                         /* static: the service reads it during the call only, but be safe */
    cpp_build_start_request(request, CPP_POLL_INTERVAL_MS);
    note("SendIrNop", iru_send_irnop(request, sizeof(request)));
    g_start_sent = true;
    g_last_start_ms = now;
}

bool cppiru_init(void)
{
    g_state = CPPIRU_OFF;
    g_ready = false;
    g_have_report = false;
    memset(&g_stats, 0, sizeof(g_stats));

    Result r = srvGetServiceHandle(&g_service, "ir:USER");
    if (R_FAILED(r)) {
        note("ir:USER", r);
        g_state = CPPIRU_NO_SERVICE;
        return false;
    }

    g_shared = (u8 *)memalign(0x1000, CPP_SHARED_SIZE);
    if (!g_shared) {
        note("memory", 0xC8601802);
        g_state = CPPIRU_NO_SERVICE;
        return false;
    }
    memset(g_shared, 0, CPP_SHARED_SIZE);

    r = svcCreateMemoryBlock(&g_shared_handle, (u32)g_shared, CPP_SHARED_SIZE, MEMPERM_READWRITE, MEMPERM_READWRITE);
    if (R_FAILED(r)) {
        note("SharedMemory", r);
        g_state = CPPIRU_NO_SERVICE;
        return false;
    }

    r = iru_init_shared();
    if (R_FAILED(r)) {
        note("InitializeIrnopShared", r);
        g_state = CPPIRU_NO_SERVICE;
        return false;
    }

    g_ready = true;
    request_connection(now_ms());
    return true;
}

void cppiru_exit(void)
{
    if (g_ready) {
        iru_simple(IRU_CMD_DISCONNECT, 0, 0);
        iru_simple(IRU_CMD_FINALIZE_IRNOP, 0, 0);
    }
    g_ready = false;
    if (g_shared_handle) {
        svcCloseHandle(g_shared_handle);
        g_shared_handle = 0;
    }
    if (g_service) {
        svcCloseHandle(g_service);
        g_service = 0;
    }
    free(g_shared);
    g_shared = NULL;
    g_state = CPPIRU_OFF;
    g_have_report = false;
}

void cppiru_update(void)
{
    if (!g_ready)
        return;

    u64 now = now_ms();

    if (g_waiting_reconnect) {
        if (now - g_hangup_ms >= RECONNECT_PAUSE_MS)
            request_connection(now);
        return;
    }

    /* Always read what is waiting: the ring is small and the service drops reports when it is full */
    cpp_report_t report;
    bool got = false;
    unsigned waiting = cpp_drain_ring((const volatile uint8_t *)g_shared, &report, &got, &g_stats);
    if (waiting > 0)
        note("ReleaseReceivedData", iru_simple(IRU_CMD_RELEASE_RECEIVED, 1, waiting));
    if (got) {
        g_report = report;
        g_have_report = true;
        g_last_report_ms = now;
        g_state = CPPIRU_CONNECTED;
    }

    bool connected = cpp_header_connected((const volatile uint8_t *)g_shared);

    if (g_state == CPPIRU_CONNECTED) {
        if (now - g_last_report_ms > REPORT_STALE_MS)
            g_have_report = false;                    /* the pad went quiet: don't keep sticks and buttons held */
        if (now - g_last_report_ms > REPORT_LOST_MS) {
            g_state = CPPIRU_SEARCHING;
            hang_up(now);
        }
        return;
    }

    /* Searching: when the link is up, tell the pad to start sending; hang up and retry if it never comes up */
    if (connected && (!g_start_sent || now - g_last_start_ms >= START_RESEND_MS))
        send_start_request(now);
    if (now - g_connect_ms >= CONNECT_TIMEOUT_MS && (!connected || now - g_last_start_ms >= 3 * START_RESEND_MS))
        hang_up(now);
}

void cppiru_get(cppiru_status_t *out)
{
    out->state = g_state;
    out->have_report = g_have_report;
    out->report = g_report;
    out->step = g_step;
    out->result = (uint32_t)g_result;
    out->attempts = g_attempts;
    out->stats = g_stats;
}
