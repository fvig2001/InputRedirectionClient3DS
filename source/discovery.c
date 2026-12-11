/* discovery.c - tiny UDP request/reply service for detecting this app. */
#include "discovery.h"

#include <3ds.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_discovery_socket = -1;

bool discovery_init(void)
{
    struct sockaddr_in addr;
    int flags;

    g_discovery_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_discovery_socket < 0)
        return false;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(IR_DISCOVERY_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(g_discovery_socket, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(g_discovery_socket);
        g_discovery_socket = -1;
        return false;
    }

    flags = fcntl(g_discovery_socket, F_GETFL, 0);
    if (flags < 0 || fcntl(g_discovery_socket, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(g_discovery_socket);
        g_discovery_socket = -1;
        return false;
    }
    return true;
}

void discovery_update(void)
{
    char request[64];
    static const char response[] = IR_DISCOVERY_RESPONSE;
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);

    if (g_discovery_socket < 0)
        return;

    /* Drain all queued queries without ever blocking the input/UI loop. */
    for (;;) {
        ssize_t n = recvfrom(g_discovery_socket, request, sizeof(request), 0,
                             (struct sockaddr *)&peer, &peer_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            break;
        }
        if (n == (ssize_t)(sizeof(IR_DISCOVERY_REQUEST) - 1) &&
            memcmp(request, IR_DISCOVERY_REQUEST, sizeof(IR_DISCOVERY_REQUEST) - 1) == 0) {
            sendto(g_discovery_socket, response, sizeof(response) - 1, 0,
                   (struct sockaddr *)&peer, peer_len);
        }
        peer_len = sizeof(peer);
    }
}

void discovery_exit(void)
{
    if (g_discovery_socket >= 0) {
        close(g_discovery_socket);
        g_discovery_socket = -1;
    }
}
