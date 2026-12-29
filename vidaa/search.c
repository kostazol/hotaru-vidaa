/* Nonblocking local PS4/PS5 discovery. Only send DDP SRCH, never pair or wake. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "remote.h"
#include "runtime.h"
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>

static int g_socket = -1;
static struct sockaddr_in g_dest;
static uint32_t g_last;
static unsigned g_attempts;
static char g_id[13];
static bool g_search_ps4, g_search_dual, g_last_ps4;

void search_set_ps4(bool ps4) { g_search_ps4 = ps4; g_search_dual = false; }
void search_set_dual(bool dual) { g_search_dual = dual; }
bool search_last_ps4(void) { return g_last_ps4; }

/* One active search, owned by the UI thread. Keep g_dest fixed so a late reply from
 * an earlier address is still accepted. Interface math below uses host byte order. */
enum { LAN_LIMIT = 2, DIRECT_DELAY_MS = 1100, BATCH = 4, BATCH_MS = 12 };
typedef struct {
    uint32_t broadcast, next, end;
} Lan;

static struct {
    Lan networks[LAN_LIMIT];
    uint32_t self[16], started, last_batch;
    unsigned count, local_count, sent, index;
    bool broadcast, broadcast_sent;
} g_auto;

unsigned search_direct_count(void) { return g_auto.sent; }

static bool private_address(uint32_t address) {
    struct in_addr ip = { .s_addr = htonl(address) };
    char text[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET, &ip, text, sizeof text) && vidaa_private(text);
}

static void add_lan(uint32_t ip, uint32_t mask, unsigned flags) {
    const unsigned required = IFF_UP | IFF_BROADCAST;
    if (g_auto.count == LAN_LIMIT || (flags & required) != required ||
        (flags & (IFF_LOOPBACK | IFF_POINTOPOINT))) return;
    uint32_t hosts = ~mask, network = ip & mask, broadcast = ip | hosts;
    if (hosts < 3 || (hosts & (hosts + 1)) || ip == network || ip == broadcast ||
        !private_address(network) || !private_address(broadcast)) return;
    /* A large home network still gets its own broadcast. Limit individual requests
     * to the /24 containing the TV, or the real subnet when it is smaller. */
    uint32_t span = hosts & 255u;
    for (unsigned i = 0; i < g_auto.count; ++i)
        if (g_auto.networks[i].broadcast == broadcast) return;
    uint32_t first = ip & ~span, last = ip | span;
    /* .0 and .255 may be valid hosts on a wider subnet. */
    g_auto.networks[g_auto.count++] = (Lan){broadcast, first + (first == network), last + (last != broadcast)};
}

static void local_networks(void) {
    struct ifreq interfaces[sizeof g_auto.self / sizeof *g_auto.self];
    struct ifconf list = { .ifc_len = sizeof interfaces, .ifc_req = interfaces };
    if (ioctl(g_socket, SIOCGIFCONF, &list) < 0 || list.ifc_len <= 0 ||
        (size_t)list.ifc_len > sizeof interfaces || list.ifc_len % sizeof *interfaces) return;
    for (size_t i = 0; i < list.ifc_len / sizeof *interfaces; ++i) {
        struct ifreq it = interfaces[i];
        if (it.ifr_addr.sa_family != AF_INET) continue;
        struct sockaddr_in addr;
        memcpy(&addr, &it.ifr_addr, sizeof addr);
        uint32_t ip = ntohl(addr.sin_addr.s_addr);
        g_auto.self[g_auto.local_count++] = ip;
        if (ioctl(g_socket, SIOCGIFFLAGS, &it) < 0) continue;
        unsigned flags = it.ifr_flags;
        if (ioctl(g_socket, SIOCGIFNETMASK, &it) < 0 || it.ifr_netmask.sa_family != AF_INET) continue;
        memcpy(&addr, &it.ifr_netmask, sizeof addr);
        add_lan(ip, ntohl(addr.sin_addr.s_addr), flags);
    }
}

bool search_matches(const uint8_t mac[6]) {
    char expected[13];
    for (int i = 0; i < 6; ++i) snprintf(expected + 2*i, 3, "%02x", (unsigned)mac[i]);
    return strcmp(expected, "000000000000") && !strcasecmp(g_id, expected);
}

void search_end(void) {
    if (g_socket >= 0) close(g_socket);
    g_socket = -1;
}

static bool open_search(const char *ip) {
    g_id[0] = 0;
    memset(&g_auto, 0, sizeof g_auto);
    g_dest = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(g_search_ps4 ? 987 : 9302), .sin_addr.s_addr = INADDR_BROADCAST};
    if (ip && (!vidaa_private(ip) || inet_pton(AF_INET, ip, &g_dest.sin_addr) != 1)) return false;
    g_socket = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (g_socket < 0) return false;
    if (!ip) {
        int yes = 1;
        local_networks();
        g_auto.broadcast = !setsockopt(g_socket, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
        if (!g_auto.broadcast && !g_auto.count) {
            search_end();
            return false;
        }
    }
    /* Match libchiaki: prefer 9303..9319, then ask the kernel for an available port. */
    for (int port = 9303; ; ++port) {
        struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(port <= 9319 ? port : 0)};
        if (!bind(g_socket, (struct sockaddr *)&local, sizeof local)) {
            g_attempts = 0;
            g_auto.started = vidaa_time();
            return true;
        }
        if (port > 9319 || errno != EADDRINUSE) break;
    }
    search_end();
    return false;
}

bool search_begin(const char *ip) {
    /* DDP carries no request ID. Keep the candidate search port occupied until
     * the directed verification has bound a different one, even on fallback
     * to a kernel-assigned port. Delayed discovery replies stay on the old fd. */
    int previous = g_socket;
    g_socket = -1;
    bool opened = open_search(ip);
    if (previous >= 0) close(previous);
    return opened;
}

static Result classify(char *data) {
    g_id[0] = 0;
    char *save = NULL, *line = strtok_r(data, "\r\n", &save);
    if (!line) return WAIT;
    Result status = !strncmp(line, "HTTP/1.1 200 ", 13) ? READY :
                    !strncmp(line, "HTTP/1.1 620 ", 13) ? STANDBY : WAIT;
    bool ver_ps5 = false, ver_ps4 = false, saw_ps4 = false, saw_ps5 = false;
    while ((line = strtok_r(NULL, "\r\n", &save))) {
        char *value = strchr(line, ':');
        if (!value) continue;
        *value++ = 0;
        value += strspn(value, " \t");
        if (!strcasecmp(line, "device-discovery-protocol-version")) {
            ver_ps5 = !strcmp(value, "00030010");
            ver_ps4 = !strcmp(value, "00020020");
        }
        if (!strcasecmp(line, "host-id")) {
            if (*g_id || strlen(value) != 12 || strspn(value, "0123456789abcdefABCDEF") != 12) return WAIT;
            memcpy(g_id, value, sizeof g_id);
        }
        if (!strcasecmp(line, "host-type")) {
            if (!strcasecmp(value, "PS4")) saw_ps4 = true;
            else if (!strcasecmp(value, "PS5")) saw_ps5 = true;
            else return WAIT;
        }
    }
    if (status == WAIT) return WAIT;
    if (g_search_dual) {
        if (!ver_ps5 && !ver_ps4) return WAIT;
        if (ver_ps4 && saw_ps5) return WAIT;
        if (ver_ps5 && saw_ps4) return WAIT;
        g_last_ps4 = ver_ps4 || saw_ps4;
    } else if (g_search_ps4) {
        if (!ver_ps4 || saw_ps5) return WAIT;
        g_last_ps4 = true;
    } else {
        if (!ver_ps5 || saw_ps4) return WAIT;
        g_last_ps4 = false;
    }
    return status;
}

static bool request(uint32_t address, int flags) {
    static const char ps5_packet[] = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n";
    static const char ps4_packet[] = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00020020\n";
    if (g_search_dual) {
        struct sockaddr_in d5 = {.sin_family = AF_INET, .sin_port = htons(9302), .sin_addr.s_addr = htonl(address)};
        struct sockaddr_in d4 = {.sin_family = AF_INET, .sin_port = htons(987), .sin_addr.s_addr = htonl(address)};
        bool ok5 = sendto(g_socket, ps5_packet, sizeof ps5_packet, flags, (struct sockaddr *)&d5, sizeof d5) == (ssize_t)sizeof ps5_packet;
        bool ok4 = sendto(g_socket, ps4_packet, sizeof ps4_packet, flags, (struct sockaddr *)&d4, sizeof d4) == (ssize_t)sizeof ps4_packet;
        return ok5 || ok4;
    }
    const char *packet = g_search_ps4 ? ps4_packet : ps5_packet;
    size_t size = g_search_ps4 ? sizeof ps4_packet : sizeof ps5_packet;
    struct sockaddr_in dest = g_dest;
    dest.sin_addr.s_addr = htonl(address);
    return sendto(g_socket, packet, size, flags, (struct sockaddr *)&dest, sizeof dest) == (ssize_t)size;
}

static bool is_tv(uint32_t address) {
    for (unsigned i = 0; i < g_auto.local_count; ++i)
        if (g_auto.self[i] == address) return true;
    return false;
}

static bool send_searches(uint32_t now) {
    bool automatic = g_dest.sin_addr.s_addr == INADDR_BROADCAST;
    if (g_attempts < 3 && (!g_attempts || now - g_last >= 750)) {
        if (!automatic && !request(ntohl(g_dest.sin_addr.s_addr), 0)) return false;
        ++g_attempts;
        g_last = now;
        if (!automatic) return true;
        if (g_auto.broadcast) {
            g_auto.broadcast_sent |= request(INADDR_BROADCAST, 0);
            for (unsigned i = 0; i < g_auto.count; ++i)
                g_auto.broadcast_sent |= request(g_auto.networks[i].broadcast, MSG_DONTROUTE);
        }
        if (!g_auto.broadcast_sent && !g_auto.count) return false;
    }
    if (!automatic || g_auto.index >= g_auto.count ||
        (g_auto.broadcast_sent && now - g_auto.started < DIRECT_DELAY_MS) ||
        now - g_auto.last_batch < BATCH_MS) return true;
    g_auto.last_batch = now;
    for (unsigned n = 0; n < BATCH && g_auto.index < g_auto.count; ++n) {
        Lan *lan = &g_auto.networks[g_auto.index];
        uint32_t ip = lan->next++;
        if (lan->next == lan->end) ++g_auto.index;
        if (!is_tv(ip) && request(ip, MSG_DONTROUTE)) ++g_auto.sent;
    }
    return g_auto.broadcast_sent || g_auto.sent || g_auto.index < g_auto.count;
}

Result search_poll(char out[16]) {
    if (g_socket < 0) return IO_ERROR;
    bool pending = !g_attempts && g_dest.sin_addr.s_addr != INADDR_BROADCAST;
    bool drained = false;
    for (int i = 0; i < 8; ++i) {
        char data[2048], addr[16];
        struct sockaddr_in from;
        socklen_t len = sizeof from;
        ssize_t n = recvfrom(g_socket, data, sizeof data - 1, MSG_TRUNC, (struct sockaddr *)&from, &len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                drained = true;
                break;
            }
            if (g_dest.sin_addr.s_addr == INADDR_BROADCAST && errno == ECONNREFUSED) continue;
            return IO_ERROR;
        }
        /* Discard anything queued before the first successful unicast.
         * Bound work per tick and drain the remainder on the next poll. */
        if (pending) continue;
        bool ps4_port = from.sin_port == htons(987);
        bool allowed_port = g_search_dual ? ps4_port || from.sin_port == htons(9302)
                                          : from.sin_port == g_dest.sin_port;
        if (!n || (size_t)n >= sizeof data || !allowed_port ||
            (g_dest.sin_addr.s_addr != INADDR_BROADCAST && from.sin_addr.s_addr != g_dest.sin_addr.s_addr) ||
            !inet_ntop(AF_INET, &from.sin_addr, addr, sizeof addr) || !vidaa_private(addr)) continue;
        if (!data[n-1]) --n;
        if (memchr(data, 0, n)) continue;
        data[n] = 0;
        bool previous_ps4 = g_last_ps4;
        Result r = classify(data);
        if (r != WAIT && g_last_ps4 == ps4_port) {
            strcpy(out, addr);
            return r;
        }
        /* A rejected reply must not change the generation of a retained standby host. */
        g_last_ps4 = previous_ps4;
    }
    if (pending && !drained) return WAIT;
    return send_searches(vidaa_time()) ? WAIT : IO_ERROR;
}
