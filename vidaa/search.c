/* vidaa/search.c - nonblocking PS5 discovery. No login, wake-up or address sweeps. */
#define _POSIX_C_SOURCE 200809L
#include "remote.h"
#include "runtime.h"
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

static int g_socket = -1;
static struct sockaddr_in g_dest;
static uint32_t g_last;
static unsigned g_attempts;
static char g_id[13];

bool search_matches(const uint8_t mac[6]) {
    char expected[13];
    for (int i = 0; i < 6; ++i) snprintf(expected + 2*i, 3, "%02x", (unsigned)mac[i]);
    return strcmp(expected, "000000000000") && !strcasecmp(g_id, expected);
}

void search_end(void) {
    if (g_socket >= 0) close(g_socket);
    g_socket = -1;
}

bool search_begin(const char *ip) {
    search_end();
    g_id[0] = 0;
    g_dest = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(9302), .sin_addr.s_addr = INADDR_BROADCAST};
    if (ip && (!vidaa_private(ip) || inet_pton(AF_INET, ip, &g_dest.sin_addr) != 1)) return false;
    g_socket = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g_socket < 0) return false;
    int yes = 1;
    if (ip || !setsockopt(g_socket, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes)) {
        for (int port = 9303; port <= 9319; ++port) {
            struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(port)};
            if (!bind(g_socket, (struct sockaddr *)&local, sizeof local)) {
                g_attempts = 0;
                return true;
            }
        }
    }
    search_end();
    return false;
}

static Result classify(char *data) {
    g_id[0] = 0;
    char *save = NULL, *line = strtok_r(data, "\r\n", &save);
    if (!line) return WAIT;
    Result status = !strncmp(line, "HTTP/1.1 200 ", 13) ? READY :
                    !strncmp(line, "HTTP/1.1 620 ", 13) ? STANDBY : WAIT;
    bool ps5 = false;
    while ((line = strtok_r(NULL, "\r\n", &save))) {
        char *value = strchr(line, ':');
        if (!value) continue;
        *value++ = 0;
        value += strspn(value, " \t");
        if (!strcasecmp(line, "device-discovery-protocol-version")) ps5 = !strcmp(value, "00030010");
        if (!strcasecmp(line, "host-id")) {
            if (*g_id || strlen(value) != 12 || strspn(value, "0123456789abcdefABCDEF") != 12) return WAIT;
            memcpy(g_id, value, sizeof g_id);
        }
        if (!strcasecmp(line, "host-type") && strcasecmp(value, "PS5")) return WAIT;
    }
    return ps5 ? status : WAIT;
}

Result search_poll(char out[16]) {
    const char packet[] = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n";
    if (g_socket < 0) return IO_ERROR;
    if (g_attempts < 3 && (!g_attempts || vidaa_time() - g_last >= 750)) {
        if (sendto(g_socket, packet, sizeof packet, 0, (struct sockaddr *)&g_dest, sizeof g_dest) < 0)
            return IO_ERROR;
        ++g_attempts;
        g_last = vidaa_time();
    }
    for (int i = 0; i < 8; ++i) {
        char data[2048], addr[16];
        struct sockaddr_in from;
        socklen_t len = sizeof from;
        ssize_t n = recvfrom(g_socket, data, sizeof data - 1, MSG_TRUNC, (struct sockaddr *)&from, &len);
        if (n < 0) return errno == EAGAIN || errno == EINTR ? WAIT : IO_ERROR;
        if (!n || (size_t)n >= sizeof data || from.sin_port != g_dest.sin_port ||
            (g_dest.sin_addr.s_addr != INADDR_BROADCAST && from.sin_addr.s_addr != g_dest.sin_addr.s_addr) ||
            !inet_ntop(AF_INET, &from.sin_addr, addr, sizeof addr) || !vidaa_private(addr)) continue;
        if (!data[n-1]) --n;
        if (memchr(data, 0, n)) continue;
        data[n] = 0;
        Result r = classify(data);
        if (r != WAIT) {
            strcpy(out, addr);
            return r;
        }
    }
    return WAIT;
}
