/* vidaa/test_model.c - Menu, pairing, settings and loopback discovery without a console. */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "directory.h"
#include "psn.h"
#include "phone.h"
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define HOST    "10.98.76.54"
#define MOVED   "10.98.76.66"
#define LOG_IP  "10.98.76.3"
#define READY_5 "HTTP/1.1 200 Ok\r\nhost-type:PS5\r\ndevice-discovery-protocol-version:00030010\r\n"
#define REST_5  "HTTP/1.1 620 Server Standby\nDEVICE-DISCOVERY-PROTOCOL-VERSION: 00030010\nHost-Type: ps5\n"
#define HOST_ID "host-id:010203040506\n"
#define OTHER_ID "host-id:010203040507\n"
#define RECORD_SIZE 92
#define FILE_V1 "hotaru.v1"
#define STORAGE "HOTARU_DATA_DIR"

/* Bind both ends to ephemeral loopback ports. Substitute only transport addresses, keeping the
 * real nonblocking datagrams, packet lengths, source filtering and parser. No LAN traffic. */
static struct sockaddr_in peer, client;
static int server;
static const char *from_ip = HOST;
static unsigned from_port = 9302;
static bool send_failed, report_truncated;
static bool fake_lan, drop_broadcast, ports_busy;
static int discovery_fd = -1;
static unsigned duplicate_replies;
static unsigned broad, subnet, directed;
static bool visited[256];

/* Restrict every test to a synthetic LAN. Even a broadcast goes only to loopback. */
static int local_ioctl(int fd, unsigned long op, void *arg) {
    assert(fd >= 0);
    if (!fake_lan) return -1;
    struct sockaddr_in ip = { .sin_family = AF_INET };
    if (op == SIOCGIFCONF) {
        struct ifconf *list = arg;
        struct ifreq it = { .ifr_name = "testlan" };
        ip.sin_addr.s_addr = inet_addr("10.98.76.8");
        memcpy(&it.ifr_addr, &ip, sizeof ip);
        assert(list->ifc_len >= (int)sizeof it);
        memcpy(list->ifc_req, &it, sizeof it);
        list->ifc_len = sizeof it;
        return 0;
    }
    struct ifreq *it = arg;
    assert(!strcmp(it->ifr_name, "testlan"));
    if (op == SIOCGIFFLAGS) it->ifr_flags = IFF_UP | IFF_BROADCAST;
    else {
        assert(op == SIOCGIFNETMASK);
        ip.sin_addr.s_addr = inet_addr("255.255.255.0");
        memcpy(&it->ifr_netmask, &ip, sizeof ip);
    }
    return 0;
}

static void local_socket(int fd, struct sockaddr_in *addr) {
    *addr = (struct sockaddr_in){ .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    assert(bind(fd, (struct sockaddr *)addr, sizeof(*addr)) == 0);
    socklen_t len = sizeof(*addr);
    assert(getsockname(fd, (struct sockaddr *)addr, &len) == 0 && addr->sin_port);
}

static void await_datagram(int fd);

static int local_bind(int fd, const struct sockaddr *addr, socklen_t len) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
    assert(len == sizeof(*in) && in->sin_family == AF_INET);
    if (discovery_fd >= 0) {
        assert(discovery_fd != fd && fcntl(discovery_fd, F_GETFD) >= 0);
        if (ntohs(in->sin_port) == 9303) {
            /* Late discovery responses still go to the reserved port. */
            const char late[] = READY_5 HOST_ID;
            for (int i = 0; i < 2; ++i)
                assert(sendto(server, late, sizeof late, 0, (struct sockaddr *)&client, sizeof client) == sizeof late);
            await_datagram(discovery_fd);
        }
    }
    if ((ports_busy && in->sin_port) || (discovery_fd >= 0 && ntohs(in->sin_port) == 9303)) {
        assert(ntohs(in->sin_port) >= 9303 && ntohs(in->sin_port) <= 9319);
        errno = EADDRINUSE;
        return -1;
    }
    assert(ntohs(in->sin_port) == (ports_busy ? 0 : discovery_fd >= 0 ? 9304 : 9303));
    local_socket(fd, &client);
    return 0;
}

static ssize_t local_send(int fd, const void *buf, size_t size, int flags, const struct sockaddr *addr, socklen_t len) {
    const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
    assert(len == sizeof(*in) && in->sin_family == AF_INET);
    if (ntohs(in->sin_port) == 987) {
        const char ps4_expected[] = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00020020\n";
        assert(size == sizeof ps4_expected && !memcmp(buf, ps4_expected, size));
        if (fake_lan) {
            if (in->sin_addr.s_addr == INADDR_BROADCAST || in->sin_addr.s_addr == inet_addr("10.98.76.255"))
                return drop_broadcast ? -1 : (ssize_t)size;
            if ((ntohl(in->sin_addr.s_addr) & 255) == 3) { errno = EHOSTUNREACH; return -1; }
        }
        return send_failed ? -1 : (ssize_t)size;
    }
    assert(ntohs(in->sin_port) == 9302);
    const char expected[] = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n";
    assert(size == sizeof expected && !memcmp(buf, expected, size));
    if (fake_lan) {
        if (in->sin_addr.s_addr == INADDR_BROADCAST) ++broad;
        else if (in->sin_addr.s_addr == inet_addr("10.98.76.255")) ++subnet;
        else {
            uint32_t addr4 = ntohl(in->sin_addr.s_addr);
            unsigned last = addr4 & 255;
            assert((addr4 >> 8) == 0x0a624c && last && last < 255 && last != 8);
            assert((flags & MSG_DONTROUTE) && !visited[last]);
            visited[last] = true;
            ++directed;
            if (last == 3) { errno = EHOSTUNREACH; return -1; }
            if (in->sin_addr.s_addr != inet_addr(HOST)) return (ssize_t)size;
            return sendto(fd, buf, size, 0, (struct sockaddr *)&peer, sizeof(peer));
        }
        return drop_broadcast ? -1 : (ssize_t)size;
    }
    assert(in->sin_addr.s_addr == INADDR_BROADCAST || in->sin_addr.s_addr == inet_addr(HOST) ||
           in->sin_addr.s_addr == inet_addr(MOVED));
    if (send_failed) return -1;
    assert(peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    return sendto(fd, buf, size, flags, (struct sockaddr *)&peer, sizeof(peer));
}

static ssize_t local_recv(int fd, void *buf, size_t size, int flags, struct sockaddr *addr, socklen_t *len) {
    /* Replay one queued datagram deterministically across the poll bound. */
    if (duplicate_replies) {
        --duplicate_replies;
        flags |= MSG_PEEK;
    }
    ssize_t n = recvfrom(fd, buf, size, flags, addr, len);
    if (n >= 0) {
        struct sockaddr_in *in = (struct sockaddr_in *)addr;
        assert(in->sin_addr.s_addr == peer.sin_addr.s_addr && in->sin_port == peer.sin_port);
        in->sin_addr.s_addr = inet_addr(from_ip);
        in->sin_port = htons(from_port);
        /* Some WSL loopback interfaces discard oversized datagrams before delivery. */
        if (report_truncated) {
            assert(flags & MSG_TRUNC);
            return (ssize_t)size + 1;
        }
    }
    return n;
}

#define bind     local_bind
#define sendto   local_send
#define recvfrom local_recv
#define ioctl    local_ioctl
#include "search.c"
#undef ioctl
#undef recvfrom
#undef sendto
#undef bind

static void await_datagram(int fd) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    assert(poll(&p, 1, 2000) == 1 && (p.revents & POLLIN));
}

static void expect_search(void) {
    char data[256] = { 0 };
    await_datagram(server);
    ssize_t n = recv(server, data, sizeof(data) - 1, MSG_DONTWAIT);
    assert(n > 0 && !strncmp(data, "SRCH * HTTP/1.1", 15));
    assert(strstr(data, "device-discovery-protocol-version:00030010"));
}

static void reply(const char *data, size_t len) {
    assert(client.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    assert(sendto(server, data, len, 0, (struct sockaddr *)&client, sizeof(client)) == (ssize_t)len);
    await_datagram(g_socket);
}

static void subnet_test(void) {
    unsigned flags = IFF_UP | IFF_BROADCAST;
    const uint32_t tv = 0x0a624c08, mask = 0xffffff00;
    add_lan(tv, mask, IFF_UP);
    add_lan(tv, mask, flags | IFF_LOOPBACK);
    add_lan(tv, mask, flags | IFF_POINTOPOINT);
    add_lan(tv, 0x00ff0000, flags);
    add_lan(tv, 0xfffffffe, flags);
    add_lan(tv, 0xffffffff, flags);
    add_lan(tv, 0, flags);
    add_lan(0xc0000201, mask, flags);
    assert(!g_auto.count);
    add_lan(tv, 0xffff0000, flags);
    add_lan(tv, 0xffff0000, flags);
    assert(g_auto.count == 1 && g_auto.networks[0].broadcast == 0x0a62ffff);
    assert(g_auto.networks[0].next == 0x0a624c00 && g_auto.networks[0].end == 0x0a624d00);
    add_lan(0xc0a80213, 0xfffffff0, flags);
    assert(g_auto.count == 2 && g_auto.networks[1].next == 0xc0a80211 && g_auto.networks[1].end == 0xc0a8021f);
    fake_lan = true;
    Model m = { 0 };
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    assert(m.page == SCANNING && broad == 1 && subnet == 1 && !directed);
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    vidaa_tick(&m);
    assert(m.page == NICKNAME && !strcmp(m.target.ip, HOST) && !directed && g_socket == -1);

    /* No broadcast answer. Deliver the reply several batches after its request. */
    m = (Model){0};
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    assert(!directed);
    g_auto.started -= 1200;
    for (int i = 0; i < 17; ++i) {
        g_auto.last_batch -= 12;
        unsigned previous = directed;
        vidaa_tick(&m);
        assert(directed - previous <= 4 && m.page == SCANNING);
    }
    assert(visited[54] && visited[64] && !visited[8] && m.searched == directed - 1);
    expect_search();
    from_ip = "10.98.76.27";
    reply(REST_5 HOST_ID, sizeof(REST_5 HOST_ID));
    vidaa_tick(&m);
    assert(m.page == SCANNING && !strcmp(m.target.ip, from_ip));
    from_ip = HOST;
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    unsigned sent = directed;
    vidaa_tick(&m);
    assert(m.page == NICKNAME && m.notice == FOUND && !strcmp(m.target.ip, HOST));
    assert(directed == sent && g_socket == -1);

    /* A failed broadcast must not prevent direct discovery on the same socket. */
    memset(visited, 0, sizeof visited);
    directed = 0;
    drop_broadcast = ports_busy = true;
    m = (Model){0};
    vidaa_key(&m, VIDAA_OK);
    for (int i = 0; i < 72; ++i) {
        g_auto.last_batch -= 12;
        vidaa_tick(&m);
        assert(m.page == SCANNING);
    }
    expect_search();
    assert(directed == 253 && m.searched == 252 && !visited[0] && !visited[8] && !visited[255]);
    m.started = vidaa_time() - 4800;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == NO_REPLY && m.focus == 1 && g_socket == -1);

    memset(visited, 0, sizeof visited);
    drop_broadcast = ports_busy = false;
    m = (Model){0};
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    g_auto.started -= 1200;
    g_auto.last_batch -= 12;
    vidaa_tick(&m);
    assert(m.searched);
    vidaa_key(&m, VIDAA_BACK);
    sent = directed;
    vidaa_tick(&m);
    assert(m.page == HOME && directed == sent && g_socket == -1);
    fake_lan = false;
}

static void discovery_test(void) {
    char ip[16] = { 0 };
    char good[] = READY_5, rest[] = REST_5, empty[] = "\n";
    char ps4[] = READY_5 "host-type:PS4\n";
    char other[] = "HTTP/1.1 200 OK\nhost-type:PS5\ndevice-discovery-protocol-version:00020020\n";
    char error[] = "HTTP/1.1 503 Busy\ndevice-discovery-protocol-version:00030010\n";
    char duplicate[] = READY_5 HOST_ID HOST_ID, invalid[] = READY_5 "host-id:01020304050x\n";
    char upper[] = READY_5 "Host-ID:01AB23CD45EF\r\n", zero[] = READY_5 "host-id:000000000000\n";
    const uint8_t mac[6] = { 1, 0xab, 0x23, 0xcd, 0x45, 0xef };
    char ps4_reply[] = "HTTP/1.1 200 Ok\r\nhost-id:AABBCCDDEEFF\r\nhost-type:PS4\r\ndevice-discovery-protocol-version:00020020\r\n";
    for (int manual = 0; manual < 2; ++manual) {
        for (int initial_ps4 = 0; initial_ps4 < 2; ++initial_ps4) {
            search_set_ps4(initial_ps4);
            search_set_dual(true);
            assert(search_begin(manual ? HOST : NULL) && search_poll(ip) == WAIT);
            expect_search();
            from_port = 9302;
            reply(ps4_reply, sizeof ps4_reply);
            assert(search_poll(ip) == WAIT);
            from_port = 987;
            reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
            assert(search_poll(ip) == WAIT);
            reply(ps4_reply, sizeof ps4_reply);
            assert(search_poll(ip) == READY && search_last_ps4() && !strcmp(ip, HOST));
            from_port = 9302;
            reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
            assert(search_poll(ip) == READY && !search_last_ps4());
            search_end();
        }
    }
    ip[0] = 0;
    search_set_ps4(true);
    assert(classify(ps4_reply) == READY && search_last_ps4());
    search_set_ps4(false);
    assert(classify(duplicate) == WAIT && classify(invalid) == WAIT);
    assert(classify(zero) == READY && !search_matches((uint8_t[6]){ 0 }));
    assert(classify(upper) == READY && search_matches(mac));
    assert(classify(good) == READY && classify(rest) == STANDBY);
    assert(!search_matches(mac));
    assert(classify(empty) == WAIT && classify(ps4) == WAIT && classify(other) == WAIT && classify(error) == WAIT);
    assert(!search_begin("192.0.2.10") && search_poll(ip) == IO_ERROR);
    assert(search_begin(HOST) && search_poll(ip) == WAIT);
    expect_search();
    assert(g_attempts == 1);
    g_last -= 750;
    assert(search_poll(ip) == WAIT && g_attempts == 2);
    expect_search();
    g_last -= 750;
    assert(search_poll(ip) == WAIT && g_attempts == 3);
    expect_search();
    g_last -= 750;
    from_port = 9303;
    reply(READY_5, sizeof(READY_5));
    assert(search_poll(ip) == WAIT && g_attempts == 3);
    from_port = 9302;
    from_ip = "10.98.76.55";
    reply(READY_5, sizeof(READY_5));
    assert(search_poll(ip) == WAIT && !*ip);
    from_ip = HOST;
    report_truncated = true;
    reply(READY_5, sizeof(READY_5));
    assert(search_poll(ip) == WAIT && !*ip);
    report_truncated = false;
    reply(READY_5 "\0tail", sizeof(READY_5 "\0tail"));
    assert(search_poll(ip) == WAIT && !*ip);
    reply(READY_5, sizeof(READY_5));
    assert(search_poll(ip) == READY && !strcmp(ip, HOST));
    search_end();
    search_end();
    assert(search_poll(ip) == IO_ERROR);

    Model m = { 0 };
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == SCANNING);
    vidaa_tick(&m);
    expect_search();
    from_ip = "192.0.2.20";
    reply(READY_5, strlen(READY_5));
    vidaa_tick(&m);
    assert(m.page == SCANNING);
    from_ip = HOST;
    reply(REST_5, strlen(REST_5));
    vidaa_tick(&m);
    assert(m.page == SCANNING && !strcmp(m.target.ip, HOST));
    m.started = vidaa_time() - 4800;
    vidaa_tick(&m);
    assert(m.page == NICKNAME && m.notice == ASLEEP && !strcmp(m.target.ip, HOST) && g_socket == -1);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && !m.quit && !m.focus);
    vidaa_key(&m, VIDAA_OK);
    m.started = vidaa_time() - 4800;
    vidaa_tick(&m);
    expect_search();
    assert(m.page == HOME && m.notice == NO_REPLY && m.focus == 1 && g_socket == -1);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    send_failed = true;
    vidaa_tick(&m);
    send_failed = false;
    assert(m.notice == NETWORK && m.page == HOME && g_socket == -1);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && g_socket == -1);
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    expect_search();
    reply(READY_5, strlen(READY_5));
    vidaa_tick(&m);
    assert(m.page == NICKNAME && m.notice == FOUND && !strcmp(m.target.ip, HOST) && g_socket == -1);
}

/* The console backend is the only simulated part of the pairing and login paths. */
static Result next_result, connect_result, rest_start_result;
static bool allow_link, allow_wake, allow_rest, active, blocked, closing;
static unsigned rest_count, rest_start_count, live_delay;
static const char *expected_ip = HOST;
static int login_count, wake_count, connect_count;
static const Pair paired = { .ip = HOST, .account = { 2, 1 }, .registration = { 0x4a }, .key = { 0x57 },
                             .mac = { 1, 2, 3, 4, 5, 6 } };
_Static_assert(sizeof(Pair) == 62, "unexpected saved pair layout");

static bool mock_ps4;
static SavedConsoleInfo saved_profiles[4];
static size_t saved_count;
static Pair last_wan_pair;
static VideoQuality last_lan_quality, last_wan_quality;
static const Pair *link_result = &paired;
static bool remove_failed, psn_session, sign_out_failed, wan_ready;
static unsigned wan_starts, asked_seat, canceled_seat, updated_address;
void remote_set_ps4(bool ps4) { mock_ps4 = ps4; }
size_t remote_list_consoles(SavedConsoleInfo *out, size_t max) {
    assert(saved_count <= max);
    memcpy(out, saved_profiles, saved_count * sizeof *out);
    return saved_count;
}
bool remote_remove_console(const Pair *pair) {
    if (remove_failed) return false;
    for (size_t i = 0; i < saved_count; ++i)
        if (!memcmp(&saved_profiles[i].pair, pair, sizeof *pair)) {
            --saved_count;
            memmove(&saved_profiles[i], &saved_profiles[i+1], (saved_count-i)*sizeof *saved_profiles);
            break;
        }
    return true;
}
bool remote_update_console_address(const Pair *pair, bool ps4) {
    assert(!ps4 && vidaa_private(pair->ip));
    ++updated_address;
    return true;
}
bool remote_sign_out_all(void) {
    if (sign_out_failed) return false;
    psn_session = false;
    return true;
}
bool remote_has_psn_session(void) { return psn_session; }
void remote_set_route(RouteMode mode) { (void)mode; }
static unsigned second_changes;
static unsigned home_requests, extra_waits;
bool remote_go_home(void) { assert(active); ++home_requests; return true; }
void remote_wait_for_extra_input(void) { assert(active); ++extra_waits; }
bool remote_select_second(const uint8_t *account) {
    (void)account;
    ++second_changes;
    return true;
}
unsigned remote_seat_passcode_needed(bool *rejected) { if (rejected) *rejected = false; return asked_seat; }
void remote_seat_login(unsigned seat, const char *pin) { (void)seat; (void)pin; }
void remote_seat_cancel(unsigned seat) { canceled_seat = seat; asked_seat = 0; }
static unsigned name_writes;
bool remote_save_home_user(const uint8_t account[8], const char *name) {
    ++name_writes;
    for (size_t i = 0; i < saved_count; ++i)
        if (!memcmp(account, saved_profiles[i].pair.account, 8))
            snprintf(saved_profiles[i].user, sizeof saved_profiles[i].user, "%s", name);
    return true;
}
size_t remote_user_count(void) { return 0; }
bool remote_psn_qr_start(void) { return false; }
int remote_psn_qr_poll(char url[768], char user_code[16], uint8_t account[8]) { (void)url; (void)user_code; (void)account; return 0; }
void remote_psn_qr_cancel(void) {}
Result remote_connect_wan(const Pair *p, VideoQuality q) {
    assert(!active && !closing && quality_valid(q) && p && g_socket < 0);
    last_wan_pair = *p;
    last_wan_quality = q;
    ++wan_starts;
    active = true;
    return WAIT;
}
bool remote_wan_ready(const Pair *p) { (void)p; return wan_ready; }
bool remote_link(const Pair *p, uint32_t pin) {
    assert(!closing && !active && !strcmp(p->ip, HOST) && !memcmp(p->account, link_result->account, 8) && pin == 1234567);
    if (link_result != &paired)
        assert(!memcmp(p->mac, link_result->mac, sizeof p->mac));
    active = allow_link;
    return active;
}

static void check_identity(const Pair *p) {
    Pair expected = paired;
    strcpy(expected.ip, expected_ip);
    assert(!memcmp(p, &expected, sizeof expected));
}

Result remote_connect(const Pair *p, VideoQuality quality) {
    assert(quality_valid(quality));
    assert(!closing && !active);
    check_identity(p);
    last_lan_quality = quality;
    connect_count++;
    active = connect_result == WAIT;
    return connect_result;
}

static const Pair *expected_rest_pair;
Result remote_rest_console(const Pair *p) {
    assert(!closing && !active);
    if (expected_rest_pair) assert(!memcmp(p, expected_rest_pair, sizeof *p));
    else check_identity(p);
    ++rest_start_count;
    active = rest_start_result == WAIT;
    return rest_start_result;
}

bool remote_wake(const Pair *p) {
    assert(!closing && !active);
    check_identity(p);
    wake_count++;
    return allow_wake;
}

Result remote_poll(Pair *p) {
    assert(active);
    Result r = next_result;
    if (r == PAIRED) *p = *link_result;
    next_result = WAIT;
    return r;
}

void remote_login(const char *pin) {
    assert(active && !strcmp(pin, "0429"));
    login_count++;
}

bool remote_rest(void) {
    assert(active);
    ++rest_count;
    return allow_rest;
}

void remote_set_delay(unsigned ms) {
    assert(active);
    live_delay = ms;
}

void remote_stop(void) { active = false; }
bool remote_closing(void) { return closing; }
bool remote_display_blocked(void) { assert(active); return blocked; }

static uint32_t window_number;
uint32_t remote_window_number(void) { return window_number; }
VideoStatus remote_video_status(void) {
    return (VideoStatus){.attempted=true, .software=true, .hardware="MM_Open 9", .window.number=window_number};
}
static LanlogState logging;
static int reports;
LanlogState lanlog_state(void) { return logging; }
bool lanlog_begin(const char *ip, uint32_t now) {
    (void)now;
    assert(!strcmp(ip, HOST) || !strcmp(ip, LOG_IP) || !strcmp(ip, LOG_IP "4"));
    logging = LOG_CONNECTING;
    return true;
}
void lanlog_stop(void) { logging = LOG_OFF; }
void lanlog_tick(uint32_t now) { (void)now; }
void lanlog_send(const char *report, uint32_t now) {
    (void)now;
    assert(logging == LOG_ACTIVE && !strstr(report, HOST) && !strstr(report, "private"));
    ++reports;
}

static void choose(Model *m, int index) {
    for (int i = 0; i < 13 && m->focus != index; i++)
        vidaa_key(m, (vidaa_home_menu(m->page) || directory_page(m->page)) ? VIDAA_DOWN : VIDAA_RIGHT);
    assert(m->focus == index);
    vidaa_key(m, VIDAA_OK);
}

static void choose_action(Model *m, HomeAction action) {
    int idx = vidaa_home_index(m, action);
    assert(idx >= 0);
    choose(m, idx);
}

static void choose_row(Model *m, RowKind kind) {
    DirectoryRow rows[DIRECTORY_MAX];
    int count = directory_rows(m, m->page, rows);
    for (int i = 0; i < count; ++i)
        if (rows[i].kind == kind) { choose(m, i); return; }
    assert(!"missing directory action");
}

static void open_consoles(Model *m) {
    if (m->page == HOME) choose_action(m, HOME_SETTINGS);
    assert(m->page == SETTINGS);
    choose_action(m, HOME_CONSOLES);
    assert(m->page == CONSOLES);
}

static void open_device(Model *m) {
    open_consoles(m);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == CONSOLE_DETAIL && !m->focus);
}

static void remove_current(Model *m) {
    choose_row(m, ROW_REMOVE);
    if (m->page == UNLINK_PROFILE) vidaa_key(m, VIDAA_OK);
    assert(m->page == FORGET && !m->focus);
}

static void type(Model *m, const char *s) {
    for (; *s; s++) {
        if (*s == '.') choose(m, 9);
        else vidaa_key(m, (VidaaKey)(VIDAA_0 + *s - '0'));
    }
}

static void check_unicast(Model *m, const char *response) {
    assert(g_dest.sin_addr.s_addr == inet_addr(from_ip));
    vidaa_tick(m);
    expect_search();
    if (response) reply(response, strlen(response));
    else m->started = vidaa_time() - 10000;
    vidaa_tick(m);
    assert(g_socket == -1 || m->page == RELOCATING || m->page == WAKING);
}

static void verified_action(Model *m, bool wake, const char *response) {
    int calls = wake_count + connect_count;
    (void)wake;
    choose_action(m, HOME_PLAY);
    assert(m->page == VERIFYING && !active && wake_count + connect_count == calls);
    check_unicast(m, response);
}

static void miss(Model *m, Notice notice) {
    assert(m->page == RELOCATING && g_socket >= 0);
    m->started -= 4800;
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == notice && g_socket == -1 &&
           m->focus == vidaa_home_index(m, HOME_SETTINGS));
}

static void identity_test(Model *m) {
    verified_action(m, false, READY_5 OTHER_ID);
    miss(m, WRONG_HOST);
    assert(m->console_state == CONSOLE_WRONG_HOST);
    verified_action(m, false, REST_5 OTHER_ID);
    miss(m, WRONG_HOST);
    verified_action(m, false, REST_5);
    miss(m, WRONG_HOST);
    verified_action(m, false, NULL);
    miss(m, OFFLINE);
    assert(m->console_state == CONSOLE_OFFLINE);
    choose_action(m, HOME_CHECK);
    assert(m->page == VERIFYING && m->check_only);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && g_socket == -1 && !m->check_only);
    assert(!wake_count && !connect_count && !active);
    choose_action(m, HOME_CHECK);
    check_unicast(m, READY_5 HOST_ID);
    assert(m->page == HOME && m->console_state == CONSOLE_READY && !connect_count && !wake_count);
    verified_action(m, false, REST_5 HOST_ID);
    assert(m->page == HOME && m->notice == NETWORK && wake_count == 1 && m->console_state == CONSOLE_STANDBY);
    allow_wake = true;
    verified_action(m, false, REST_5 HOST_ID);
    assert(m->page == WAKING && wake_count == 2 && !connect_count && m->console_state == CONSOLE_STANDBY);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && g_socket == -1);
}

static void home_status_and_rest_test(Model *m) {
    m->console_state = CONSOLE_UNKNOWN;
    m->console_checked_at = 0;
    m->home_probing = false;
    vidaa_tick(m);
    assert(m->page == HOME && m->home_probing && m->console_state == CONSOLE_CHECKING);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(!m->home_probing && m->console_state == CONSOLE_READY && g_socket == -1);
    assert(vidaa_home_index(m, HOME_REST) == vidaa_home_index(m, HOME_SETTINGS) + 1);

    /* Focus stays on Settings when HOME_REST hides. */
    m->focus = vidaa_home_index(m, HOME_SETTINGS);
    m->console_checked_at -= 15000;
    vidaa_tick(m);
    assert(m->home_probing);
    vidaa_tick(m);
    expect_search();
    reply(REST_5 HOST_ID, strlen(REST_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_STANDBY && vidaa_home_index(m, HOME_REST) < 0);
    HomeAction actions[HOME_ACTION_COUNT];
    vidaa_home_actions(m, actions);
    assert(actions[m->focus] == HOME_SETTINGS);

    /* Foreground forces a fresh probe and brings HOME_REST back. */
    vidaa_foreground(m);
    assert(m->home_probing);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_READY && vidaa_home_index(m, HOME_REST) == vidaa_home_index(m, HOME_SETTINGS) + 1);

    /* Rest from HOME requires confirmation and waits for standby. */
    rest_start_count = 0;
    rest_start_result = WAIT;
    choose_action(m, HOME_REST);
    assert(m->page == HOME && m->rest_confirm && !m->focus && !rest_start_count);
    vidaa_key(m, VIDAA_OK);
    assert(!m->rest_confirm && !rest_start_count);
    choose_action(m, HOME_REST);
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_BACK);
    assert(!m->rest_confirm && !rest_start_count);
    choose_action(m, HOME_REST);
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == VERIFYING && m->rest_from_home);
    check_unicast(m, READY_5 HOST_ID);
    assert(m->page == RESTING && m->rest_from_home && !m->rest_sent && active && rest_start_count == 1);
    assert(!m->wait_seconds);
    next_result = STANDBY;
    vidaa_tick(m);
    assert(m->page == RESTING && m->rest_sent && !active && g_socket >= 0);
    assert(m->wait_seconds == 25);
    m->started = vidaa_time() - 3200;
    m->redraw = false;
    vidaa_tick(m);
    assert(m->redraw && m->wait_seconds == 22);
    expect_search();
    reply(REST_5 HOST_ID, strlen(REST_5 HOST_ID));
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == REST_CONFIRMED && m->console_state == CONSOLE_STANDBY && g_socket == -1);
    assert(!m->wait_seconds);

    /* Rest timeout does not report standby. */
    vidaa_foreground(m);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_READY && m->notice == HINT);
    choose_action(m, HOME_REST);
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_OK);
    check_unicast(m, READY_5 HOST_ID);
    next_result = STANDBY;
    vidaa_tick(m);
    assert(m->page == RESTING && m->rest_sent);
    m->started -= 25000;
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == REST_TIMEOUT && m->console_state == CONSOLE_OFFLINE && g_socket == -1);
    assert(vidaa_home_index(m, HOME_CHECK) == vidaa_home_index(m, HOME_SETTINGS) + 1);

    /* A background READY clears the stale timeout notice. */
    m->console_checked_at -= 15000;
    vidaa_tick(m);
    assert(m->home_probing && vidaa_home_index(m, HOME_CHECK) == vidaa_home_index(m, HOME_SETTINGS) + 1);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_READY && m->notice == HINT);

    /* Rest timeout while the console still answered awake keeps READY. */
    choose_action(m, HOME_REST);
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_OK);
    check_unicast(m, READY_5 HOST_ID);
    next_result = STANDBY;
    vidaa_tick(m);
    assert(m->page == RESTING && m->rest_sent);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(m->page == RESTING && m->rest_saw_ready);
    m->started -= 25000;
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == REST_TIMEOUT && m->console_state == CONSOLE_READY && g_socket == -1);

    /* While checking, manual refresh stays available. A probe that cannot
     * open a socket ends in OFFLINE instead of an endless "checking". */
    m->console_state = CONSOLE_UNKNOWN;
    m->console_checked_at = 0;
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_CHECKING && vidaa_home_index(m, HOME_CHECK) == vidaa_home_index(m, HOME_SETTINGS) + 1);
    char saved_ip[16];
    memcpy(saved_ip, m->settings.pair.ip, sizeof saved_ip);
    search_end();
    m->home_probing = false;
    m->console_state = CONSOLE_UNKNOWN;
    strcpy(m->settings.pair.ip, "192.0.2.10");
    vidaa_tick(m);
    assert(!m->home_probing && m->console_state == CONSOLE_OFFLINE && vidaa_home_index(m, HOME_CHECK) == vidaa_home_index(m, HOME_SETTINGS) + 1);
    m->console_state = CONSOLE_READY;
    vidaa_foreground(m);
    assert(!m->home_probing && m->console_state == CONSOLE_OFFLINE && vidaa_home_index(m, HOME_REST) < 0);
    memcpy(m->settings.pair.ip, saved_ip, sizeof saved_ip);

    /* Returning from settings/diagnostics triggers an immediate status probe even within 15s. */
    vidaa_foreground(m);
    vidaa_tick(m);
    expect_search();
    reply(REST_5 HOST_ID, strlen(REST_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_STANDBY && !m->home_probing);
    choose_action(m, HOME_QUALITY);
    assert(m->page == QUALITY);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && m->console_stale && g_socket == -1);
    vidaa_tick(m);
    assert(m->home_probing);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 HOST_ID, strlen(READY_5 HOST_ID));
    vidaa_tick(m);
    assert(m->console_state == CONSOLE_READY && !m->home_probing);

    /* Cancelling rest from HOME before GotoBed is sent does not claim REST_SENT. */
    choose_action(m, HOME_REST);
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_OK);
    check_unicast(m, READY_5 HOST_ID);
    assert(m->page == RESTING && m->rest_from_home && !m->rest_sent);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && m->notice == HINT && !active && m->console_stale);

    assert(vidaa_home_index(m, HOME_SWITCH_CONSOLE) < 0);
    assert(vidaa_home_index(m, HOME_SWITCH_PROFILE) < 0);
}

static void check_saved_pair(void) {
    Profile loaded;
    assert(vidaa_load(&loaded) && loaded.english && loaded.paired);
    check_identity(&loaded.pair);
}

static void relocation_test(Model *m) {
    int calls = wake_count + connect_count;
    verified_action(m, false, NULL);
    assert(m->page == RELOCATING);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && g_socket < 0);

    /* A foreign, ready console at the old IP cannot beat our sleeping PS5. */
    verified_action(m, false, READY_5 OTHER_ID);
    assert(m->page == RELOCATING);
    vidaa_tick(m);
    expect_search();
    reply(READY_5 OTHER_ID, sizeof(READY_5 OTHER_ID));
    vidaa_tick(m);
    assert(m->page == RELOCATING);
    from_ip = MOVED;
    reply(REST_5 HOST_ID, sizeof(REST_5 HOST_ID));
    discovery_fd = g_socket;
    struct sockaddr_in old_client = client;
    vidaa_tick(m);
    assert(fcntl(discovery_fd, F_GETFD) < 0 && errno == EBADF);
    discovery_fd = -1;
    assert(client.sin_port != old_client.sin_port && !g_attempts);
    /* A matching reply queued before a directed send cannot confirm a move.
     * Exercise both the per-tick receive bound and a late broadcast reply. */
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    duplicate_replies = 8;
    vidaa_tick(m);
    assert(!duplicate_replies && !g_attempts && m->page == VERIFYING && !strcmp(m->settings.pair.ip, HOST));
    check_unicast(m, READY_5 OTHER_ID);
    assert(m->page == HOME && m->notice == WRONG_HOST && calls == wake_count + connect_count);
    check_saved_pair();

    /* A failed confirmation send must not use a prequeued matching reply,
     * even if all preferred source ports were busy. */
    from_ip = HOST;
    verified_action(m, false, NULL);
    assert(m->page == RELOCATING);
    vidaa_tick(m);
    expect_search();
    from_ip = MOVED;
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    discovery_fd = g_socket;
    old_client = client;
    ports_busy = true;
    vidaa_tick(m);
    ports_busy = false;
    discovery_fd = -1;
    assert(client.sin_port != old_client.sin_port && m->page == VERIFYING);
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    send_failed = true;
    vidaa_tick(m);
    send_failed = false;
    assert(!g_attempts && m->page == HOME && m->notice == NETWORK && !strcmp(m->settings.pair.ip, HOST));
    assert(calls == wake_count + connect_count);
    check_saved_pair();

    from_ip = HOST;
    verified_action(m, false, NULL);
    assert(m->page == RELOCATING);
    vidaa_tick(m);
    expect_search();
    from_ip = MOVED;
    reply(REST_5 HOST_ID, sizeof(REST_5 HOST_ID));
    vidaa_tick(m);
    assert(m->page == VERIFYING);
    expected_ip = MOVED;
    m->console_count = 2;
    m->consoles[0].pair = m->consoles[1].pair = m->settings.pair;
    m->consoles[1].pair.account[0]++;
    unsigned updates = updated_address;
    check_unicast(m, REST_5 HOST_ID);
    assert(updated_address == updates + 1 && !strcmp(m->consoles[0].pair.ip, MOVED) &&
           !strcmp(m->consoles[1].pair.ip, MOVED));
    m->console_count = 0;
    assert(m->page == WAKING && wake_count + connect_count == calls+1 && !active);
    check_saved_pair();
    check_unicast(m, READY_5 HOST_ID);
    assert(m->page == CONNECTING && active);
    vidaa_key(m, VIDAA_BACK);
    assert(!active);

    /* An explicit edit only updates a verified address, with no login, wake
     * or automatic fallback even if another PS5 answers. */
    calls = wake_count + connect_count;
    from_ip = HOST;
    open_device(m);
    choose_row(m, ROW_ADDRESS);
    assert(m->page == CHANGE_IP && m->focus == 12 && !strcmp(m->digits, MOVED));
    type(m, HOST);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == VERIFYING);
    check_unicast(m, READY_5);
    assert(m->page == HOME && m->notice == WRONG_HOST);
    check_saved_pair();
    open_device(m);
    choose_row(m, ROW_ADDRESS);
    type(m, HOST);
    vidaa_key(m, VIDAA_OK);
    check_unicast(m, NULL);
    assert(m->page == HOME && m->notice == OFFLINE);
    check_saved_pair();
    open_device(m);
    choose_row(m, ROW_ADDRESS);
    type(m, HOST);
    vidaa_key(m, VIDAA_OK);
    check_unicast(m, REST_5 HOST_ID);
    assert(m->page == HOME && m->notice == ADDRESS_UPDATED && calls == wake_count + connect_count);
    expected_ip = HOST;
    check_saved_pair();
}

static void wake_test(Model *m) {
    int connects = connect_count, wakes = wake_count;
    verified_action(m, false, REST_5 HOST_ID);
    ++wakes;
    assert(m->page == WAKING && wake_count == wakes);
    check_unicast(m, REST_5 HOST_ID);
    assert(wake_count == wakes && m->page == WAKING);
    m->last_wake -= 1000;
    reply(REST_5 HOST_ID, sizeof(REST_5 HOST_ID));
    vidaa_tick(m);
    ++wakes;
    assert(m->page == WAKING && wake_count == wakes);
    m->last_wake -= 1000;
    reply(READY_5 OTHER_ID, sizeof(READY_5 OTHER_ID));
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == WRONG_HOST && wake_count == wakes);
    verified_action(m, false, REST_5 HOST_ID);
    assert(m->page == WAKING && m->wait_seconds == 25);
    assert(power_seconds_left(999) == 25 && power_seconds_left(1000) == 24);
    assert(power_seconds_left(24999) == 1 && !power_seconds_left(25000));
    assert(!power_seconds_left(UINT32_MAX));
    m->redraw = false;
    vidaa_tick(m);
    assert(!m->redraw && m->wait_seconds == 25);
    m->started = vidaa_time() - 12200;
    vidaa_tick(m);
    assert(m->redraw && m->wait_seconds == 13 && m->page == WAKING);
    m->started = vidaa_time() - 25000;
    m->console_checked_at -= 25000;
    vidaa_tick(m);
    assert(m->page == HOME && m->notice == WAKE_TIMEOUT && g_socket == -1 &&
           m->console_state == CONSOLE_OFFLINE);
    assert(!m->wait_seconds);
    verified_action(m, false, REST_5 HOST_ID);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == HOME && g_socket == -1 && connect_count == connects && !m->wait_seconds);
    verified_action(m, false, REST_5 HOST_ID);
    vidaa_suspend(m);
    assert(m->page == HOME && m->notice == SUSPENDED && g_socket == -1);
}

static bool phone_open, querying, authorizing;
static PhoneResult phone_result;
static LookupResult account_result;
bool phone_begin(const char *ip, bool english, char url[128]) {
    assert(!strcmp(ip, HOST) && !english && !phone_open);
    strcpy(url, "http://example.invalid/");
    phone_open = true;
    return true;
}
PhoneResult phone_poll(char name[17]) {
    assert(phone_open);
    if (phone_result == PHONE_READY) strcpy(name, "Demo_7");
    return phone_result;
}
void phone_close(void) { phone_open = false; }
bool lookup_valid(const char *s) { return strlen(s) >= 3; }
bool psn_valid(const char *s) { return *s != 0; }
bool lookup_begin(const char *s) {
    assert(!querying && (!strcmp(s, "Demo_7") || !strcmp(s, "ab2")));
    return querying = true;
}
bool psn_url(char out[768]) {
    strcpy(out, "https://example.invalid/");
    return true;
}
bool psn_begin(const char *s) {
    assert(!authorizing && !strcmp(s, "A3"));
    return authorizing = true;
}
LookupResult lookup_poll(uint8_t out[8]) {
    assert(querying != authorizing);
    if (account_result == LOOKUP_OK) memcpy(out, paired.account, 8);
    return account_result;
}
LookupResult psn_poll(uint8_t out[8]) { assert(authorizing); return lookup_poll(out); }
void lookup_cancel(void) { querying = false; }
void psn_cancel(void) { authorizing = false; }

static void open_number(Model *m) {
    assert(m->page == NICKNAME && !m->focus);
    vidaa_key(m, VIDAA_LEFT);
    vidaa_key(m, VIDAA_UP);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == ACCOUNT);
}

static void account_test(void) {
    Model m = {.page = NICKNAME, .target.ip = HOST};
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_2);
    vidaa_key(&m, VIDAA_UP);
    assert(!strcmp(m.nickname, "ab2") && m.focus == 40);
    vidaa_key(&m, VIDAA_OK);
    assert(querying && m.page == RESOLVING);
    account_result = LOOKUP_MISSING;
    vidaa_tick(&m);
    assert(!querying && m.page == NICKNAME && m.notice == NO_NAME);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_BACK);
    assert(!querying && m.page == NICKNAME && m.focus == 40);
    vidaa_key(&m, VIDAA_OK);
    account_result = LOOKUP_ERROR;
    vidaa_tick(&m);
    assert(!querying && !authorizing && m.page == NICKNAME && m.notice == LOOKUP_FAILED);
    assert(m.focus == 42 && !strcmp(m.nickname, "ab2"));
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    assert(phone_open && m.page == PHONE_QR);
    m.started -= 180001;
    vidaa_tick(&m);
    assert(!phone_open && !*m.qr_url && m.notice == QR_EXPIRED);
    vidaa_key(&m, VIDAA_OK);
    vidaa_suspend(&m);
    assert(!phone_open && !*m.qr_url && m.page == HOME && !*m.nickname && !*m.target.ip);
    m = (Model){.page = NICKNAME, .target.ip = HOST};
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    phone_result = PHONE_READY;
    vidaa_tick(&m);
    assert(!querying && !phone_open && m.page == NICKNAME && m.focus == 40 && !strcmp(m.nickname, "Demo_7"));
    vidaa_key(&m, VIDAA_OK);
    account_result = LOOKUP_OK;
    vidaa_tick(&m);
    assert(!querying && m.page == PIN && !memcmp(m.target.account, paired.account, 8));
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == SONY_QR && *m.qr_url);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == SONY_CODE && !*m.qr_url);
    m.started -= 299999;
    vidaa_key(&m, VIDAA_UP);
    assert(vidaa_time() - m.started < 30000);
    vidaa_tick(&m);
    assert(m.page == SONY_CODE);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    assert(m.uppercase);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_3);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    assert(authorizing && m.page == RESOLVING && !*m.code);
    vidaa_tick(&m);
    assert(m.page == PIN && !authorizing && !memcmp(m.target.account, paired.account, 8));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == NICKNAME && m.focus == 42);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_OK);
    for (int i = 0; i < 1024; ++i) vidaa_key(&m, VIDAA_3);
    assert(m.focus == 40 && strlen(m.code) == 1024);
    vidaa_key(&m, VIDAA_3);
    assert(m.notice == BAD_CODE && strlen(m.code) == 1024);
    vidaa_suspend(&m);
    assert(!*m.code && !*m.qr_url && m.page == HOME && !*m.target.ip);
}

static void manual_search_test(void) {
    Model m = { 0 };
    choose(&m, 1);
    /* A remote with digits and OK needs no dedicated dot button. */
    for (const char *s = HOST; *s; ++s) {
        if (*s == '.') {
            assert(m.focus == 9);
            vidaa_key(&m, VIDAA_OK);
        } else vidaa_key(&m, (VidaaKey)(VIDAA_0 + *s - '0'));
    }
    assert(!strcmp(m.digits, HOST) && m.focus == 12);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == NICKNAME && m.checking);
    type(&m, "25");
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == NICKNAME && !m.checking && m.notice == FOUND && !strcmp(m.nickname, "25"));
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == NICKNAME && m.checking);
    check_unicast(&m, REST_5 HOST_ID);
    assert(m.page == NICKNAME && !m.checking && m.notice == ASLEEP);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_OK);
    check_unicast(&m, NULL);
    assert(m.page == NICKNAME && !m.checking);
    open_number(&m);
    type(&m, "258");
    assert(m.focus == 12);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PIN);
}

static void input_test(void) {
    Model m = {.page = ADDRESS};
    type(&m, "172");
    vidaa_key(&m, VIDAA_OK);
    type(&m, "17");
    vidaa_key(&m, VIDAA_OK);
    type(&m, "0");
    vidaa_key(&m, VIDAA_OK);
    type(&m, "100");
    assert(m.focus == 12 && !strcmp(m.digits, "172.17.0.100"));
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    assert(!strcmp(m.digits, "172.17.0.10"));
    vidaa_key(&m, VIDAA_7);
    assert(m.focus == 12 && !strcmp(m.digits, "172.17.0.107"));

    uint8_t account[8];
    assert(vidaa_private("10.1.2.3") && vidaa_private("172.16.0.1") && vidaa_private("172.31.1.1") && vidaa_private("192.168.9.9"));
    assert(!vidaa_private("172.15.0.1") && !vidaa_private("172.32.0.1") && !vidaa_private("127.0.0.1"));
    assert(!vidaa_private("192.0.2.1") && !vidaa_private("10.1.2.256") && !vidaa_private("10.0.0.1:9302"));
    assert(!vidaa_account("", account) && !vidaa_account("0", account) && !vidaa_account("-1", account));
    assert(!vidaa_account(" 258", account) && !vidaa_account("18446744073709551616", account));
    assert(vidaa_account("18446744073709551615", account));
    for (int i = 0; i < 8; i++) assert(account[i] == 255);
    assert(vidaa_account("258", account) && !memcmp(account, paired.account, 8));
}

static void enter_pair(Model *m) {
    choose(m, 1);
    assert(m->page == ADDRESS && m->focus == 0);
    vidaa_key(m, VIDAA_UP);
    assert(m->focus == 12);
    vidaa_key(m, VIDAA_DOWN);
    assert(m->focus == 0);
    choose(m, 0);
    choose(m, 10);
    choose(m, 9);
    assert(!strcmp(m->digits, "10."));
    choose(m, 11);
    choose(m, 12);
    assert(m->page == ADDRESS && m->notice == INVALID);
    type(m, ".98.76.54");
    choose(m, 12);
    assert(m->page == NICKNAME && m->checking && !strcmp(m->target.ip, HOST));
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == ADDRESS && !strcmp(m->digits, HOST) && m->focus == 12 && !m->checking && g_socket == -1);
    vidaa_key(m, VIDAA_OK);
    open_number(m);
    type(m, "184467440737095516160");
    assert(strlen(m->digits) == 20 && m->focus == 12);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == ACCOUNT && m->notice == INVALID);
    choose(m, 9);
    assert(!*m->digits);
    type(m, "258");
    choose(m, 12);
    assert(m->page == PIN);
    vidaa_key(m, VIDAA_BACK);
    assert(m->page == ACCOUNT);
    type(m, "258");
    choose(m, 12);
    type(m, "012");
    choose(m, 12);
    assert(m->page == PIN && m->notice == INVALID);
    type(m, "345679");
    assert(!strcmp(m->digits, "01234567") && m->focus == 12);
    vidaa_key(m, VIDAA_OK);
    assert(!*m->digits);
}

static void check_persisted_pair(void) {
    /* HT07 keeps the original pair before the preferences. No PIN or runtime fields. */
    int dir = open(getenv(STORAGE), O_DIRECTORY | O_RDONLY);
    assert(dir >= 0);
    int file = openat(dir, FILE_V1, O_RDONLY | O_NOFOLLOW);
    unsigned char data[RECORD_SIZE + 1];
    assert(file >= 0 && read(file, data, sizeof(data)) == RECORD_SIZE);
    assert(!memcmp(data, "HT07\1\1", 6) && !memcmp(data + 6, &paired, sizeof(paired)));
    assert(!close(file) && !close(dir));
}

static void model_test(void) {
    Model m = { 0 };
    vidaa_key(&m, VIDAA_NONE);
    assert(!m.redraw);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == 4);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == 2);
    vidaa_key(&m, VIDAA_OK);
    assert(m.settings.english && m.notice == HINT);
    enter_pair(&m);
    assert(m.page == PIN && m.notice == FAILED && !active);
    allow_link = true;
    type(&m, "01234567");
    closing = true;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PIN && m.notice == WAIT_DECODER && !strcmp(m.digits, "01234567") && !active);
    closing = false;
    vidaa_key(&m, VIDAA_OK);
    next_result = DENIED;
    vidaa_tick(&m);
    assert(m.page == PIN && m.notice == FAILED && !active);
    type(&m, "01234567");
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == LINKING && active);
    m.started = vidaa_time() - 30000;
    vidaa_tick(&m);
    assert(m.page == PIN && !active && !m.settings.paired);
    type(&m, "01234567");
    vidaa_key(&m, VIDAA_OK);
    next_result = PAIRED;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == LINKED && m.settings.paired && !active && !*m.target.ip);
    m = (Model){ 0 };
    assert(vidaa_load(&m.settings) && m.settings.english && m.settings.paired);
    identity_test(&m);
    relocation_test(&m);
    wake_test(&m);
    home_status_and_rest_test(&m);
    open_consoles(&m);
    choose_row(&m, ROW_ADD_DEVICE);
    assert(m.page == ADD_CONSOLE && !m.focus && g_socket < 0);
    choose_action(&m, HOME_MANUAL_IP);
    assert(m.page == ADDRESS && m.settings.paired);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_CONSOLE && m.focus == vidaa_home_index(&m, HOME_MANUAL_IP));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == CONSOLES && m.focus == 1);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == SETTINGS && m.focus == vidaa_home_index(&m, HOME_CONSOLES));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.settings.paired && m.focus == vidaa_home_index(&m, HOME_SETTINGS));
    connect_result = VIDEO_FAIL;
    verified_action(&m, false, READY_5 HOST_ID);
    assert(m.page == HOME && m.notice == NO_DECODER);
    connect_result = WAIT;
    verified_action(&m, false, READY_5 HOST_ID);
    next_result = REQUEST_FAILED;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == CHECK_PAIR && !active && m.settings.paired);
    check_persisted_pair();
    verified_action(&m, false, READY_5 HOST_ID);
    assert(m.page == CONNECTING && active);
    m.started = vidaa_time() - 30000;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == TIMED_OUT && !active);
    verified_action(&m, false, READY_5 HOST_ID);
    next_result = LOGIN_PIN;
    vidaa_tick(&m);
    assert(m.page == LOGIN);
    m.started = vidaa_time() - 60000;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == TIMED_OUT && !active);
    verified_action(&m, false, READY_5 HOST_ID);
    next_result = LOGIN_PIN;
    vidaa_tick(&m);
    type(&m, "04");
    choose(&m, 12);
    assert(m.page == LOGIN && m.notice == INVALID && !login_count);
    type(&m, "29");
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == CONNECTING && !*m.digits && login_count == 1);
    next_result = BAD_LOGIN_PIN;
    vidaa_tick(&m);
    assert(m.page == LOGIN && m.notice == TRY_PIN && !*m.digits);
    type(&m, "0429");
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == CONNECTING && !*m.digits && login_count == 2);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(m.page == PLAYING);
    check_persisted_pair();
    m.started = vidaa_time() - 120000;
    vidaa_tick(&m);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PLAYING && active);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.stream_menu && active && !m.stream_focus);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == HOME && !active && !m.quit);
    verified_action(&m, false, READY_5 HOST_ID);
    next_result = VIDEO_FAIL;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == NO_VIDEO && !active);
    choose_action(&m, HOME_SETTINGS);
    choose_action(&m, HOME_DIAGNOSTICS);
    assert(m.page == DIAGNOSTICS && strstr(m.report, "MM_Open 9") && strstr(m.report, "video stopped"));
    assert(!strstr(m.qr_url, HOST));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == SETTINGS && m.focus == vidaa_home_index(&m, HOME_DIAGNOSTICS));
    open_device(&m);
    remove_current(&m);
    assert(m.page == FORGET && m.focus == 0);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == CONSOLE_DETAIL && m.settings.paired && m.focus == 4);
    remove_current(&m);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == HOME && m.notice == CLEARED && !m.settings.paired);
    assert(vidaa_load(&m.settings) && m.settings.english && !m.settings.paired);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.quit);
}

static void open_stream_menu(Model *m, int item) {
    verified_action(m, false, READY_5 HOST_ID);
    assert(active);
    next_result = LIVE;
    vidaa_tick(m);
    assert(vidaa_streaming(m) && !m->stream_menu);
    vidaa_key(m, VIDAA_BACK);
    for (int i = 0; i < MENU_COUNT && m->stream_focus != item; ++i) vidaa_key(m, VIDAA_DOWN);
    assert(m->stream_menu && m->stream_focus == item);
}

static void begin_restart(Model *m) {
    open_stream_menu(m, 2);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == QUALITY && vidaa_streaming(m));
    vidaa_key(m, VIDAA_RIGHT);
    vidaa_key(m, VIDAA_UP);
    vidaa_key(m, VIDAA_OK);
    assert(m->page == RETRYING && m->restarting && m->retries == 1 && !active && !m->stream_menu);
    Profile loaded;
    assert(vidaa_load(&loaded) && loaded.quality.resolution == m->settings.quality.resolution);
}

static void retry_tick(Model *m, unsigned attempt) {
    assert(m->page == RETRYING && m->retries == attempt && !active);
    vidaa_tick(m);
    assert(m->page == RETRYING && !active);
    m->started -= 2000;
    vidaa_tick(m);
    assert(m->page == VERIFYING);
    check_unicast(m, READY_5 HOST_ID);
    assert(m->page == CONNECTING && active);
}

static void stream_test(void) {
    Model m = {.settings = {.paired = true, .english = true, .pair = paired}};
    connect_result = WAIT;
    assert(vidaa_save(&m.settings));
    open_stream_menu(&m, 0);
    vidaa_key(&m, VIDAA_BACK);
    assert(vidaa_streaming(&m) && !m.stream_menu && active);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_OK);
    assert(!m.stream_menu && active);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_DOWN);
    for (int i = 0; i < 7; ++i) vidaa_key(&m, VIDAA_L1);
    assert(!m.settings_pending && live_delay == 60);
    vidaa_key(&m, VIDAA_L1);
    Profile loaded;
    assert(!live_delay && active && m.settings_pending && vidaa_load(&loaded) && quality_delay(loaded.quality) == 60);
    vidaa_key(&m, VIDAA_LEFT);
    assert(live_delay == AUTO_DELAY_COMMAND);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_tick(&m);
    assert(m.settings_pending && vidaa_load(&loaded) && quality_delay(loaded.quality) == 60);
    m.settings_changed -= 800;
    vidaa_tick(&m);
    assert(!m.settings_pending);
    assert(live_delay == 200 && active && vidaa_load(&loaded) && quality_delay(loaded.quality) == 200);
    vidaa_key(&m, VIDAA_LEFT);
    assert(live_delay == 150 && m.stream_menu);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == QUALITY && vidaa_streaming(&m));
    vidaa_key(&m, VIDAA_RIGHT);
    char events[sizeof m.events];
    memcpy(events, m.events, sizeof events);
    vidaa_key(&m, VIDAA_BACK);
    assert(!memcmp(events, m.events, sizeof events));
    assert(m.page == PLAYING && m.stream_menu && m.stream_focus == 2 && !m.settings.quality.resolution);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_R1);
    assert(vidaa_needs_restart(&m));
    vidaa_key(&m, VIDAA_L1);
    assert(!vidaa_needs_restart(&m));
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PLAYING && active && !m.settings_pending && !m.restarting);
    assert(vidaa_load(&loaded) && quality_delay(loaded.quality) == 150);
    vidaa_key(&m, VIDAA_OK);
    for (int i = 0; i < 3; ++i) vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_R1);
    assert(!vidaa_needs_restart(&m));
    for (int i = 0; i < 4; ++i) vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PLAYING && active && !m.restarting && live_delay == 200);
    assert(vidaa_load(&loaded) && quality_delay(loaded.quality) == 200);
    vidaa_key(&m, VIDAA_OK);
    m.started -= 120000;
    vidaa_tick(&m);
    assert(m.page == QUALITY && active);
    next_result = VIDEO_FAIL;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == NO_VIDEO && !active && !m.stream_menu);
    open_stream_menu(&m, MENU_REST);
    vidaa_key(&m, VIDAA_OK);
    assert(m.rest_confirm && !m.focus);
    vidaa_key(&m, VIDAA_OK);
    assert(!m.rest_confirm && !rest_count && active);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_BACK);
    assert(!m.rest_confirm && !rest_count && active);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_OK);
    assert(!m.rest_confirm && rest_count == 1 && active && m.notice == REST_FAILED);
    allow_rest = true;
    for (int i = 0; i < 3; ++i) {
        if (i) open_stream_menu(&m, MENU_REST);
        vidaa_key(&m, VIDAA_OK);
        vidaa_key(&m, VIDAA_RIGHT);
        vidaa_key(&m, VIDAA_OK);
        assert(m.page == RESTING && m.stream_menu && active && vidaa_streaming(&m));
        vidaa_tick(&m);
        assert(active);
        if (i == 0) {
            window_number = 77;
            next_result = DISCONNECTED;
            vidaa_tick(&m);
            assert(m.page == RESTING && m.rest_sent && !active && m.video.window.number == 77);
            window_number = 0;
            vidaa_tick(&m);
            expect_search();
            reply(REST_5 HOST_ID, strlen(REST_5 HOST_ID));
            vidaa_tick(&m);
            assert(m.page == HOME && m.notice == REST_CONFIRMED &&
                   m.console_state == CONSOLE_STANDBY && m.video.window.number == 77);
        }
        if (i == 1) {
            m.started -= 3000;
            vidaa_tick(&m);
            assert(m.page == RESTING && m.rest_sent && !active);
            m.started -= 25000;
            vidaa_tick(&m);
            assert(m.page == HOME && m.notice == REST_TIMEOUT && m.console_state == CONSOLE_OFFLINE);
        }
        if (i == 2) {
            vidaa_key(&m, VIDAA_BACK);
            assert(m.page == HOME && m.notice == REST_SENT && !active);
        }
    }

    verified_action(&m, false, READY_5 HOST_ID);
    next_result = RP_IN_USE;
    vidaa_tick(&m);
    assert(m.page == RETRYING && m.restarting && m.retries == 1);
    vidaa_key(&m, VIDAA_BACK);
    begin_restart(&m);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && !m.restarting && !active);
    begin_restart(&m);
    for (unsigned attempt = 1; attempt <= 10; ++attempt) {
        retry_tick(&m, attempt);
        next_result = RP_IN_USE;
        vidaa_tick(&m);
    }
    assert(m.page == HOME && m.notice == BUSY_CONSOLE && !m.restarting && !active);
    connect_result = OUTPUT_BUSY;
    verified_action(&m, false, READY_5 HOST_ID);
    assert(m.page == RETRYING && !active && m.restarting);
    vidaa_key(&m, VIDAA_BACK);
    connect_result = WAIT;
    const Result reasons[] = {RP_REFUSED, RP_VERSION, RP_TIMEOUT, REQUEST_FAILED, VIDEO_FAIL, OUTPUT_BUSY};
    const Notice notices[] = {REFUSED, INCOMPATIBLE, TIMED_OUT, CHECK_PAIR, NO_VIDEO, WAIT_DECODER};
    for (unsigned i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        begin_restart(&m);
        retry_tick(&m, 1);
        next_result = reasons[i];
        vidaa_tick(&m);
        assert(m.page == HOME && m.notice == notices[i] && !m.restarting && !active);
    }
    begin_restart(&m);
    retry_tick(&m, 1);
    next_result = RP_IN_USE;
    vidaa_tick(&m);
    retry_tick(&m, 2);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(vidaa_streaming(&m) && !m.restarting && !m.stream_menu);
    vidaa_stream_error(&m);
    assert(m.page == HOME && !active && m.notice == NO_VIDEO && !m.quit);
    open_stream_menu(&m, 2);
    vidaa_key(&m, VIDAA_OK);
    logging = m.logging = LOG_ACTIVE;
    vidaa_suspend(&m);
    assert(!active && m.page == HOME && m.notice == SUSPENDED && m.settings.paired);
    assert(logging == LOG_OFF && m.logging == LOG_OFF);
    check_saved_pair();
    assert(vidaa_save(&(Profile){.english = true}));
}

static void closing_test(void) {
    Model m = {.settings = {.paired=true, .english=true, .pair=paired}};
    connect_result = WAIT;
    open_stream_menu(&m, MENU_RESTART);
    closing = true;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == RETRYING && m.restarting && m.notice == WAIT_DECODER && !active);
    m.started -= 6000;
    vidaa_tick(&m);
    assert(m.page == RETRYING && m.retries == 1 && g_socket == -1);
    closing = false;
    vidaa_tick(&m);
    assert(m.page == VERIFYING);
    connect_result = OUTPUT_BUSY;
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == RETRYING && m.retries == 2 && !active);
    connect_result = WAIT;
    retry_tick(&m, 2);
    vidaa_key(&m, VIDAA_BACK);
    closing = true;
    choose(&m, 0);
    assert(m.page == RETRYING && !m.restarting && !m.retries && g_socket == -1);
    m.started -= 30000;
    vidaa_tick(&m);
    assert(m.page == HOME && m.notice == WAIT_DECODER && g_socket == -1);
    choose_action(&m, HOME_PLAY);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && !m.quit);
    m.console_state = CONSOLE_READY;
    choose_action(&m, HOME_REST);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == RETRYING && m.rest_from_home && !m.restarting && g_socket == -1);
    closing = false;
    rest_start_result = WAIT;
    vidaa_tick(&m);
    assert(m.page == VERIFYING && m.rest_from_home);
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == RESTING && m.rest_from_home && active);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && !active);
    closing = true;
    choose(&m, 0);
    closing = false;
    vidaa_tick(&m);
    check_unicast(&m, READY_5 HOST_ID);
    next_result = RP_IN_USE;
    vidaa_tick(&m);
    assert(m.page == RETRYING && m.restarting && m.retries == 1);
    vidaa_key(&m, VIDAA_BACK);
}

static void stats_corner_test(void) {
    Model m = {.settings = {.paired=true, .english=true, .pair=paired}};
    Profile loaded;
    connect_result = WAIT;
    assert(vidaa_save(&m.settings));
    open_stream_menu(&m, MENU_STATS);
    int connects = connect_count;
    vidaa_key(&m, VIDAA_OK);
    assert(m.settings.stats_corner == STATS_TOP_LEFT && m.settings_pending);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.settings.stats_corner == STATS_TOP_RIGHT);
    vidaa_key(&m, VIDAA_R1);
    assert(m.settings.stats_corner == STATS_BOTTOM_LEFT);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.settings.stats_corner == STATS_BOTTOM_RIGHT);
    vidaa_key(&m, VIDAA_OK);
    assert(m.settings.stats_corner == STATS_OFF && !m.settings_pending);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.settings.stats_corner == STATS_BOTTOM_RIGHT);
    vidaa_key(&m, VIDAA_L1);
    assert(m.settings.stats_corner == STATS_BOTTOM_LEFT && m.stream_menu && m.stream_focus == MENU_STATS);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_tick(&m);
    assert(m.page == PLAYING && !m.stream_menu && m.settings_pending && active);
    assert(vidaa_load(&loaded) && loaded.stats_corner == STATS_OFF);
    m.settings_changed -= 801;
    vidaa_tick(&m);
    assert(!m.settings_pending && vidaa_load(&loaded) && loaded.stats_corner == STATS_BOTTOM_LEFT);
    assert(m.page == PLAYING && active && !m.restarting && connects == connect_count);
    vidaa_suspend(&m);
}

static void battery_policy_test(void) {
    /* Hotaru #41 test_batt_warn, sampled at the 30 s power_supply cadence. */
    const int ds[] = {25, 15, 15, 5, 5, 5, 5, 5, 5, 5};
    const int step[] = {0, 15, 0, 10, 0, 0, 0, 10, 0, 0};
    batt_warn_t st = {0};
    for (unsigned i = 0; i < sizeof ds / sizeof *ds; ++i)
        assert(batt_warn_check(&st, ds[i], i * 30000) == step[i]);

    st = (batt_warn_t){0};
    assert(!batt_warn_check(&st, 20, 0)); /* Keep the VIDAA 15% threshold. */
    assert(batt_warn_check(&st, 10, 1000) == BATT_CRIT);
    assert(!batt_warn_check(&st, 15, 2000)); /* No low warning on the way up. */
    assert(!batt_warn_check(&st, 19, 3000));
    assert(!batt_warn_check(&st, 15, 4000));
    assert(!batt_warn_check(&st, 20, 5000));
    assert(batt_warn_check(&st, 15, 6000) == BATT_LOW);
    assert(batt_warn_check(&st, 0, UINT32_MAX-999) == BATT_CRIT);
    assert(!batt_warn_check(&st, 5, 118999));
    assert(batt_warn_check(&st, 5, 119000) == BATT_CRIT);
}

static void overlay_test(const char *tmp) {
    Model m = {.settings = {.paired = true, .english = true, .pair = paired, .log_ip = LOG_IP}};
    Profile loaded;
    connect_result = WAIT;
    assert(vidaa_save(&m.settings));
    blocked = true;
    open_stream_menu(&m, MENU_RUMBLE);
    assert(m.display_blocked && active);
    vidaa_key(&m, VIDAA_R1);
    assert(m.settings.rumble_off && !m.settings.touch_off && m.settings_pending);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.settings.touch_off && vidaa_load(&loaded) && !loaded.rumble_off && !loaded.touch_off);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.stream_focus == MENU_RESTART);
    vidaa_key(&m, VIDAA_OK);
    assert(m.restarting && m.page == RETRYING && !m.display_blocked && !m.settings_pending && !active);
    assert(vidaa_load(&loaded) && loaded.rumble_off && loaded.touch_off && !strcmp(loaded.log_ip, LOG_IP));
    retry_tick(&m, 1);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(m.page == PLAYING && m.display_blocked && active);
    m.controller = (PadStatus){.connected=true};
    m.batteries[0] = (PadBattery){.serial=1, .percent=15};
    vidaa_tick(&m);
    assert(!m.low_battery);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.stream_menu && m.display_blocked);
    vidaa_key(&m, VIDAA_BACK);
    assert(!m.stream_menu && active);
    m.redraw = blocked = false;
    m.batteries[0].percent = -1;
    vidaa_tick(&m);
    assert(!m.display_blocked && m.redraw && !m.low_battery);
    m.redraw = false;
    m.batteries[0].percent = 15;
    vidaa_tick(&m);
    assert(m.redraw && m.low_battery && active);
    m.redraw = false;
    m.battery_warn[0].warned_at -= BATT_SHOW_MS;
    vidaa_tick(&m);
    assert(m.redraw && !m.low_battery);
    m.redraw = false;
    m.batteries[0].percent = 14;
    vidaa_tick(&m);
    assert(!m.redraw && !m.low_battery);
    m.batteries[0].percent = 10;
    vidaa_tick(&m);
    assert(m.redraw && m.low_battery == 1);
    m.batteries[1] = (PadBattery){.serial=2, .percent=5, .charging=true};
    m.batteries[3] = (PadBattery){.serial=3, .percent=12};
    vidaa_tick(&m);
    assert(m.low_battery == 9); /* Simultaneous warnings, including a hole in the slot mask. */
    m.batteries[1].charging = false;
    m.batteries[3].percent = -1;
    m.battery_warn[0].warned_at -= BATT_SHOW_MS;
    vidaa_tick(&m);
    assert(m.low_battery == 2);
    m.battery_warn[1].warned_at -= BATT_WARN_REPEAT_MS;
    m.redraw = false;
    vidaa_tick(&m);
    assert(m.redraw && m.low_battery == 2);
    m.batteries[1].charging = true;
    m.batteries[3].percent = 12;
    vidaa_tick(&m);
    assert(!m.low_battery); /* Unavailable samples don't reset a previous warning. */
    m.batteries[3].serial++;
    vidaa_tick(&m);
    assert(m.low_battery == 8); /* Takeover without a disconnected tick. */
    m.batteries[1] = m.batteries[3] = (PadBattery){0};
    m.batteries[0].percent = 21;
    vidaa_tick(&m);
    m.batteries[0].percent = 0;
    vidaa_tick(&m);
    assert(m.low_battery);
    m.controller.connected = false;
    m.batteries[0] = (PadBattery){0};
    vidaa_tick(&m);
    assert(!m.low_battery);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.settings_pending && !chmod(tmp, 0755));
    m.settings_changed -= 800;
    vidaa_tick(&m);
    assert(!m.settings_pending && m.storage_error && m.dirty && active);
    assert(!chmod(tmp, 0700));
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_suspend(&m);
    assert(!m.storage_error && !m.settings_pending && !active);
    assert(vidaa_load(&loaded) && quality_delay(loaded.quality) == 120);
    assert(loaded.rumble_off && loaded.touch_off && !strcmp(loaded.log_ip, LOG_IP));
    check_identity(&loaded.pair);
}

static void recovery_test(const char *tmp) {
    Model m = {.settings = {.paired = true, .pair = paired, .log_ip = LOG_IP}};
    Profile loaded;
    assert(vidaa_save(&m.settings) && !chmod(tmp, 0755));
    choose_action(&m, HOME_SETTINGS);
    choose_action(&m, HOME_LANGUAGE);
    assert(m.settings.english && m.storage_error && m.storage_code && m.notice == NO_STORE);
    assert(!chmod(tmp, 0700));
    vidaa_key(&m, VIDAA_BACK);
    choose_action(&m, HOME_QUALITY);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_OK);
    assert(!m.storage_error && !m.storage_code && m.page == HOME);
    assert(vidaa_load(&loaded) && loaded.english && quality_height(loaded.quality) == 1080);
    choose_action(&m, HOME_SETTINGS);
    choose_action(&m, HOME_DIAGNOSTICS);
    vidaa_key(&m, VIDAA_0);
    assert(m.page == LOG_ADDRESS && m.replace_ip && m.focus == 12);
    type(&m, LOG_IP "4");
    assert(!strcmp(m.digits, LOG_IP "4") && !m.replace_ip);
    assert(!chmod(tmp, 0755));
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == DIAGNOSTICS && m.storage_error && m.dirty);
    assert(!chmod(tmp, 0700) && vidaa_load(&loaded) && !strcmp(loaded.log_ip, LOG_IP));
    vidaa_key(&m, VIDAA_0);
    vidaa_key(&m, VIDAA_0);
    /* A retry must save the same address already in memory. */
    vidaa_key(&m, VIDAA_OK);
    assert(!m.storage_error && !m.dirty && vidaa_load(&loaded));
    assert(!strcmp(loaded.log_ip, LOG_IP "4") && loaded.english && quality_height(loaded.quality) == 1080);
    check_identity(&loaded.pair);
    vidaa_suspend(&m);
    open_stream_menu(&m, 2);
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_UP);
    assert(!chmod(tmp, 0755));
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == RETRYING && m.notice == NO_STORE && m.dirty && m.storage_error);
    assert(!chmod(tmp, 0700));
    retry_tick(&m, 1);
    assert(!m.storage_error && !m.dirty && vidaa_load(&loaded));
    assert(loaded.quality.resolution == m.settings.quality.resolution && quality_height(loaded.quality) == 360);
    vidaa_suspend(&m);
    assert(vidaa_save(&(Profile){.english = true}));
}

static void storage_test(const char *tmp) {
    assert(vidaa_save(&(Profile){.english = true}));
    Profile p = { .paired = true, .pair = paired };
    Profile loaded;
    int dir = open(tmp, O_DIRECTORY | O_RDONLY);
    assert(dir >= 0);
    assert(!setenv(STORAGE, "relative", 1) && !vidaa_save(&p) && !vidaa_load(&loaded));
    assert(!setenv(STORAGE, tmp, 1));
    assert(!fchmod(dir, 0755) && !vidaa_save(&p) && !vidaa_load(&loaded));
    assert(!fchmod(dir, 0700));
    char link[128];
    snprintf(link, sizeof(link), "%s/alias", tmp);
    assert(!symlink(tmp, link) && !setenv(STORAGE, link, 1));
    assert(!vidaa_load(&loaded) && !vidaa_save(&p));
    assert(!unlink(link) && !setenv(STORAGE, tmp, 1));
    int fd = openat(dir, FILE_V1, O_RDWR);
    struct stat s;
    assert(fd >= 0 && !fstat(fd, &s) && (s.st_mode & 0777) == 0600 && s.st_size == RECORD_SIZE);
    unsigned char raw[RECORD_SIZE];
    assert(read(fd, raw, sizeof(raw)) == sizeof(raw) && !memcmp(raw, "HT07", 4) && raw[4] == 1);
    for (size_t i = 5; i < sizeof(raw); i++) assert(raw[i] == 0);
    assert(!fchmod(fd, 0644) && !vidaa_load(&loaded));
    assert(!fchmod(fd, 0600));
    assert(pwrite(fd, "BAD!", 4, 0) == 4 && !vidaa_load(&loaded));
    Model m = { 0 };
    m.storage_error = !vidaa_load(&m.settings);
    assert(m.storage_error);
    choose(&m, 2);
    assert(m.settings.english && m.notice == NO_STORE && m.storage_error);
    int previous = openat(dir, FILE_V1, O_RDONLY);
    struct stat after;
    assert(previous >= 0 && !fstat(previous, &after) && after.st_ino == s.st_ino);
    assert(read(previous, raw, sizeof(raw)) == sizeof(raw) && !memcmp(raw, "BAD!", 4));
    assert(!close(previous));
    enter_pair(&m);
    next_result = PAIRED;
    vidaa_tick(&m);
    assert(!m.storage_error && m.notice == LINKED && vidaa_load(&loaded) && loaded.paired);
    choose_action(&m, HOME_SETTINGS);
    choose_action(&m, HOME_LANGUAGE);
    assert(!m.settings.english && m.notice == HINT && vidaa_load(&loaded) && !loaded.english && loaded.paired);
    assert(!close(fd));
    fd = openat(dir, FILE_V1, O_RDWR);
    assert(fd >= 0);
    assert(!ftruncate(fd, 4) && !vidaa_load(&loaded));
    assert(!close(fd) && !unlinkat(dir, FILE_V1, 0));
    assert(!symlinkat("missing", dir, FILE_V1) && !vidaa_load(&loaded));
    assert(vidaa_save(&p) && vidaa_load(&loaded) && loaded.paired && !memcmp(&loaded.pair, &paired, sizeof(paired)));
    assert(fstatat(dir, "missing", &s, 0) < 0 && errno == ENOENT);
    fd = openat(dir, FILE_V1, O_RDWR);
    Pair zero = { 0 };
    assert(fd >= 0 && pwrite(fd, "\0", 1, 5) == 1 && vidaa_load(&loaded) && !loaded.paired);
    assert(!memcmp(&loaded.pair, &zero, sizeof(zero)));
    assert(pwrite(fd, "\1", 1, 5) == 1);
    const off_t mac_offset = 6 + offsetof(Pair, mac);
    assert(pwrite(fd, zero.mac, 6, mac_offset) == 6 && !vidaa_load(&loaded));
    assert(pwrite(fd, paired.mac, 6, mac_offset) == 6 && vidaa_load(&loaded) && loaded.paired);
    assert(pwrite(fd, "192.0.2.1", 10, 6) == 10 && !vidaa_load(&loaded) && !loaded.paired);
    assert(!close(fd) && !unlinkat(dir, FILE_V1, 0) && !close(dir));
}

static void add_console_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired}};
    assert(vidaa_home_index(&m, HOME_ADD_PROFILE) >= 0);
    assert(vidaa_home_index(&m, HOME_SWITCH_PROFILE) < 0 && vidaa_home_index(&m, HOME_SWITCH_CONSOLE) < 0);
    assert(vidaa_home_index(&m, HOME_LANGUAGE) < 0 && vidaa_home_index(&m, HOME_DIAGNOSTICS) < 0);
    vidaa_tick(&m);
    assert(m.home_probing);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == vidaa_home_index(&m, HOME_CHECK));
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == vidaa_home_index(&m, HOME_SETTINGS));
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == SETTINGS && !m.focus && !m.home_probing && g_socket < 0);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PROFILES);
    choose_row(&m, ROW_ADD_PLAYER);
    assert(m.page == VERIFYING && m.adding_profile);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == PROFILES && m.focus == 1 && g_socket < 0);
    vidaa_key(&m, VIDAA_BACK);
    open_device(&m);
    choose_row(&m, ROW_ADDRESS);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == VERIFYING && m.changing_ip);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == CHANGE_IP && !strcmp(m.digits, HOST) && g_socket < 0);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == CONSOLE_DETAIL && m.focus == 3);
    m.console_count = 3;
    m.consoles[0].pair = m.consoles[1].pair = m.consoles[2].pair = paired;
    ++m.consoles[1].pair.account[0];
    ++m.consoles[2].pair.mac[5];
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == CONSOLES && !m.active_console);
    choose_row(&m, ROW_ADD_DEVICE);
    vidaa_tick(&m);
    assert(m.page == ADD_CONSOLE && !m.focus && g_socket < 0);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == SCANNING && g_search_dual && g_socket >= 0);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_CONSOLE && !m.focus && !g_search_dual && g_socket < 0);

    /* Skip both a moved active host and a saved host on another profile. */
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    expect_search();
    from_ip = MOVED;
    reply(READY_5 HOST_ID, sizeof(READY_5 HOST_ID));
    vidaa_tick(&m);
    assert(m.page == SCANNING && !*m.target.ip);
    reply(REST_5 OTHER_ID, sizeof(REST_5 OTHER_ID));
    vidaa_tick(&m);
    assert(m.page == SCANNING && !*m.target.ip);
    m.started -= 4800;
    vidaa_tick(&m);
    assert(m.page == ADD_CONSOLE && m.notice == NO_REPLY && m.focus == vidaa_home_index(&m, HOME_MANUAL_IP));
    assert(!g_search_dual && g_socket < 0);

    /* A new PS4 at the old IP is valid. Late replies from a known PS5
     * must not change its generation or replace the standby address. */
    choose_action(&m, HOME_FIND);
    vidaa_tick(&m);
    expect_search();
    from_ip = HOST;
    from_port = 987;
    const char rest[] = "HTTP/1.1 620 Server Standby\nhost-type:PS4\n"
                        "device-discovery-protocol-version:00020020\nhost-id:010203040508\n";
    reply(rest, sizeof rest);
    vidaa_tick(&m);
    assert(m.page == SCANNING && m.target_ps4 && !strcmp(m.target.ip, HOST));
    from_port = 9302;
    from_ip = MOVED;
    reply(READY_5 OTHER_ID, sizeof(READY_5 OTHER_ID));
    vidaa_tick(&m);
    assert(m.page == SCANNING && m.target_ps4 && !strcmp(m.target.ip, HOST));
    m.started -= 4800;
    vidaa_tick(&m);
    assert(m.page == REUSE_PROFILE && m.notice == ASLEEP && m.target_ps4 && !strcmp(m.target.ip, HOST));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_CONSOLE && !m.focus && !g_search_dual && !mock_ps4 && !m.target_ps4);
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    expect_search();
    reply(READY_5 "host-id:010203040509\n", sizeof(READY_5 "host-id:010203040509\n"));
    vidaa_tick(&m);
    assert(m.page == REUSE_PROFILE && m.notice == FOUND && !m.target_ps4 && !strcmp(m.target.ip, MOVED));
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_CONSOLE && !m.focus && !memcmp(&m.settings.pair, &paired, sizeof paired));
    from_ip = HOST;
}

static void profile_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired}};
    assert(vidaa_save(&m.settings));
    /* A PS4 DDP reply while adding another console must not change the
     * currently selected PS5 if the user goes back without pairing. */
    open_consoles(&m);
    choose_row(&m, ROW_ADD_DEVICE);
    choose_action(&m, HOME_MANUAL_IP);
    type(&m, HOST);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == REUSE_PROFILE && m.checking);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PIN && m.reuse && m.checking);
    vidaa_tick(&m);
    expect_search();
    from_port = 987;
    const char ps4[] = "HTTP/1.1 200 Ok\nhost-type:PS4\ndevice-discovery-protocol-version:00020020\n" OTHER_ID;
    reply(ps4, sizeof ps4);
    vidaa_tick(&m);
    from_port = 9302;
    assert(m.target_ps4 && !m.pair_ps4 && !mock_ps4);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == REUSE_PROFILE);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_CONSOLE && !m.pair_ps4 && !mock_ps4 && !g_search_ps4 && !g_search_dual);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == CONSOLES);
    choose(&m, 0);

    remove_failed = true;
    remove_current(&m);
    choose(&m, 1);
    Profile loaded;
    assert(m.page == HOME && m.notice == CANNOT_SAVE && m.settings.paired);
    assert(vidaa_load(&loaded) && loaded.paired && !memcmp(&loaded.pair, &paired, sizeof paired));
    remove_failed = false;

    /* A QR sign-in may have completed just before cancellation, even
     * without a pairing. It must still be possible to sign out. */
    for (int paired_profile = 0; paired_profile <= 1; ++paired_profile) {
        m = (Model){.settings = {.paired = paired_profile, .pair = paired}, .page = SONY_QR, .core_qr = true};
        psn_session = true;
        vidaa_key(&m, VIDAA_BACK);
        vidaa_key(&m, VIDAA_BACK);
        vidaa_key(&m, VIDAA_BACK);
        if (paired_profile) {
            assert(m.page == ADD_CONSOLE);
            vidaa_key(&m, VIDAA_BACK);
        }
        if (paired_profile) vidaa_key(&m, VIDAA_BACK);
        Page parent = paired_profile ? SETTINGS : HOME;
        assert(m.page == parent && m.has_psn && vidaa_home_index(&m, HOME_SIGN_OUT) >= 0);
        choose_action(&m, HOME_SIGN_OUT);
        assert(m.page == SIGN_OUT && m.focus == 0);
        vidaa_key(&m, VIDAA_OK);
        assert(psn_session && m.page == parent && m.focus == vidaa_home_index(&m, HOME_SIGN_OUT));
        sign_out_failed = true;
        choose_action(&m, HOME_SIGN_OUT);
        choose(&m, 1);
        assert(m.page == HOME && m.notice == CANNOT_SAVE && m.has_psn && psn_session);
        sign_out_failed = false;
        if (paired_profile) choose_action(&m, HOME_SETTINGS);
        choose_action(&m, HOME_SIGN_OUT);
        choose(&m, 1);
        assert(m.page == HOME && m.notice == SIGNED_OUT && !m.has_psn && !psn_session);
        if (paired_profile) choose_action(&m, HOME_SETTINGS);
        assert(vidaa_home_index(&m, HOME_SIGN_OUT) < 0 && m.settings.paired == paired_profile);
    }
}

static void wan_and_seat_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired}, .route = ROUTE_INTERNET};
    closing = true;
    choose_action(&m, HOME_PLAY);
    assert(m.page == RETRYING && !active);
    closing = false;
    vidaa_tick(&m);
    assert(m.page == CONNECTING && active && wan_starts == 1 && g_socket < 0);
    next_result = LIVE;
    vidaa_tick(&m);
    m.batteries[0] = (PadBattery){.serial=1, .percent=15};
    vidaa_tick(&m);
    assert(m.low_battery == 1);
    for (int timeout = 0; timeout < 2; ++timeout) {
        asked_seat = timeout + 1;
        vidaa_tick(&m);
        assert(m.page == LOGIN && m.login_seat == asked_seat && vidaa_streaming(&m));
        if (timeout) {
            m.started -= 60000;
            vidaa_tick(&m);
        } else vidaa_key(&m, VIDAA_BACK);
        assert(m.page == PLAYING && active && !m.login_seat && !asked_seat && canceled_seat == (unsigned)timeout + 1);
        vidaa_tick(&m);
        assert(!m.low_battery); /* No duplicate warning after another player's PIN. */
    }
    vidaa_key(&m, VIDAA_BACK);
    m.stream_focus = MENU_RESTART;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == RETRYING && !active);
    m.started -= 2000;
    vidaa_tick(&m);
    assert(m.page == CONNECTING && active && wan_starts == 2 && g_socket < 0);
    vidaa_key(&m, VIDAA_BACK);
    m.route = ROUTE_AUTO;
    wan_ready = true;
    verified_action(&m, false, NULL);
    assert(m.page == RELOCATING);
    m.started -= 4800;
    vidaa_tick(&m);
    assert(m.page == CONNECTING && active && wan_starts == 3 && g_socket < 0);
    vidaa_key(&m, VIDAA_BACK);
    m.console_state = CONSOLE_OFFLINE;
    choose_action(&m, HOME_CHECK);
    check_unicast(&m, NULL);
    miss(&m, OFFLINE);
    assert(wan_starts == 3 && !active);
    wan_ready = false;
}

static void player_switch_test(Model m) {
    /* Profile 1 was playing. Switch to profile 0 on the same console. */
    assert(m.active_console == 1 && !active && !closing);
    connect_result = rest_start_result = WAIT;
    allow_wake = true;
    m.page = CONNECTING;
    active = true;
    next_result = LIVE;
    vidaa_tick(&m);
    assert(m.page == PLAYING && !home_requests && !extra_waits);
    vidaa_key(&m, VIDAA_BACK);
    m.stream_focus = MENU_SWITCH;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PICK_PROFILE && !active && m.play_after_pick);
    choose(&m, 0);
    assert(m.page == VERIFYING && !m.active_console);
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == SWITCH_PLAYER && !m.focus && !active);
    unsigned rests = rest_start_count;
    int wakes = wake_count, connects = connect_count;
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && !active && rest_start_count == rests && connect_count == connects);
    verified_action(&m, false, READY_5 HOST_ID);
    assert(m.page == SWITCH_PLAYER);
    Model pending = m;
    choose(&m, 0);
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == CONNECTING && active && !home_requests);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(m.page == PLAYING && home_requests == 1 && extra_waits == 1);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(home_requests == 1 && extra_waits == 1);
    vidaa_key(&m, VIDAA_BACK);
    m.stream_focus = MENU_DISCONNECT;
    vidaa_key(&m, VIDAA_OK);
    verified_action(&m, false, READY_5 HOST_ID);
    assert(m.page == CONNECTING && active); /* same player */
    vidaa_key(&m, VIDAA_BACK);
    assert(!active);

    m = pending;
    choose(&m, 1);
    check_unicast(&m, READY_5 OTHER_ID);
    miss(&m, WRONG_HOST);
    assert(rest_start_count == rests && wake_count == wakes);
    m = pending;
    choose(&m, 1);
    check_unicast(&m, REST_5 HOST_ID);
    ++wakes;
    assert(m.page == WAKING && wake_count == wakes && rest_start_count == rests);
    vidaa_key(&m, VIDAA_BACK);

    expected_rest_pair = &saved_profiles[1].pair;
    for (int path = 0; path < 3; ++path) {
        m = pending;
        choose(&m, 1);
        check_unicast(&m, READY_5 HOST_ID);
        assert(m.page == RESTING && m.rest_from_home && active && rest_start_count == rests+path+1);
        next_result = STANDBY;
        vidaa_tick(&m);
        assert(m.page == RESTING && m.rest_sent && !active && m.wait_seconds == 25);
        vidaa_tick(&m);
        expect_search();
        if (path == 0) {
            vidaa_key(&m, VIDAA_BACK);
            assert(m.page == HOME && wake_count == wakes && m.player_switch == SWITCH_NONE);
        } else if (path == 1) {
            m.started -= POWER_WAIT_MS;
            vidaa_tick(&m);
            assert(m.page == HOME && m.notice == REST_TIMEOUT && wake_count == wakes);
        } else {
            reply(REST_5 OTHER_ID, strlen(REST_5 OTHER_ID));
            vidaa_tick(&m);
            assert(m.page == RESTING && wake_count == wakes);
            reply(REST_5 HOST_ID, strlen(REST_5 HOST_ID));
            vidaa_tick(&m);
            assert(m.page == RETRYING && m.player_switch == SWITCH_WAKE && !m.rest_from_home);
        }
    }
    expected_rest_pair = NULL;
    m.started -= 3000;
    closing = true;
    vidaa_tick(&m);
    assert(m.page == RETRYING && wake_count == wakes);
    closing = false;
    vidaa_tick(&m);
    assert(m.page == VERIFYING);
    check_unicast(&m, REST_5 HOST_ID);
    assert(m.page == WAKING && wake_count == wakes+1);
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == CONNECTING && active);
    next_result = LIVE;
    vidaa_tick(&m);
    assert(m.page == PLAYING && home_requests == 1 && extra_waits == 2);
    assert(m.player_switch == SWITCH_NONE && !m.active_console);
    vidaa_key(&m, VIDAA_BACK);
    m.stream_focus = MENU_DISCONNECT;
    vidaa_key(&m, VIDAA_OK);
    assert(!active);
}

static void selector_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired}};
    saved_profiles[0] = (SavedConsoleInfo){.pair = paired, .name = "Home", .user = "One"};
    saved_count = 1;
    vidaa_load_profiles(&m);
    assert(m.page == HOME && vidaa_home_index(&m, HOME_SWITCH_CONSOLE) < 0 &&
           vidaa_home_index(&m, HOME_SWITCH_PROFILE) < 0);
    m = (Model){0};
    vidaa_load_profiles(&m);
    assert(m.page == HOME && m.settings.paired && !memcmp(&m.settings.pair, &paired, sizeof paired));
    choose_action(&m, HOME_ADD_PROFILE);
    assert(m.page == VERIFYING && m.adding_profile);
    check_unicast(&m, READY_5 HOST_ID);
    Pair target = {.ip = HOST};
    assert(m.page == NICKNAME && !memcmp(&m.target, &target, sizeof target) && !m.target_ps4);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.focus == vidaa_home_index(&m, HOME_ADD_PROFILE) && !m.adding_profile);
    choose_action(&m, HOME_ADD_PROFILE);
    check_unicast(&m, READY_5 OTHER_ID);
    miss(&m, WRONG_HOST);
    assert(!m.adding_profile && !active && !memcmp(&m.settings.pair, &paired, sizeof paired));

    saved_profiles[1] = (SavedConsoleInfo){.pair = paired, .name = "Home", .user = "Two"};
    ++saved_profiles[1].pair.account[0];
    ++saved_profiles[1].pair.key[0];
    choose_action(&m, HOME_ADD_PROFILE);
    check_unicast(&m, READY_5 HOST_ID);
    open_number(&m);
    type(&m, "259");
    choose(&m, 12);
    assert(m.page == PIN && m.adding_profile);
    link_result = &saved_profiles[1].pair;
    allow_link = true;
    type(&m, "01234567");
    /* A different console can answer the PIN after successful discovery.
     * Both error paths leave the original profile active and reusable. */
    const Result errors[] = {PAIR_WRONG_HOST, PAIR_NOT_SAVED};
    for (unsigned i = 0; i < 2; ++i) {
        Model failed = m;
        choose(&failed, 12);
        assert(active && failed.page == LINKING);
        next_result = errors[i];
        vidaa_tick(&failed);
        assert(!active && failed.page == HOME && !failed.adding_profile);
        assert(failed.notice == (i ? CANNOT_SAVE : WRONG_HOST));
        assert(saved_count == 1 && !memcmp(&failed.settings.pair, &paired, sizeof paired));
    }
    choose(&m, 12);
    assert(m.page == LINKING && active);
    saved_count = 2;
    next_result = PAIRED;
    vidaa_tick(&m);
    link_result = &paired;
    assert(m.page == HOME && m.notice == LINKED && m.active_console == 1 && !m.adding_profile);
    assert(!memcmp(&m.consoles[0].pair, &paired, sizeof paired));
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.page == HOME && !m.focus && !m.active_console);
    assert(!memcmp(m.settings.pair.account, paired.account, 8));
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.page == HOME && !m.focus && m.active_console == 1);
    choose_action(&m, HOME_SWITCH_PROFILE);
    choose(&m, 0);
    assert(m.page == HOME && vidaa_home_index(&m, HOME_SWITCH_CONSOLE) < 0 &&
           vidaa_home_index(&m, HOME_SWITCH_PROFILE) >= 0);
    choose_action(&m, HOME_SWITCH_PROFILE);
    assert(m.page == PICK_PROFILE && m.focus == 0);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 2); /* Add another profile, without asking for the address. */
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 1);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.focus == vidaa_home_index(&m, HOME_SWITCH_PROFILE) && !m.active_console);
    vidaa_key(&m, VIDAA_OK);
    choose(&m, 1);
    Profile loaded;
    assert(m.page == HOME && !m.focus && m.active_console == 1 && !m.pair_ps4 &&
           vidaa_load(&loaded) && !memcmp(&loaded.pair, &saved_profiles[1].pair, sizeof paired));
    m = (Model){.settings = loaded};
    vidaa_load_profiles(&m);
    assert(m.page == HOME && m.active_console == 1);
    Model live = m;
    live.page = PLAYING;
    live.stream_menu = true;
    live.stream_focus = MENU_TOUCH;
    vidaa_key(&live, VIDAA_DOWN);
    assert(live.stream_focus == MENU_SECOND);
    vidaa_key(&live, VIDAA_LEFT);
    assert(live.second_preview == 1 && !second_changes);
    vidaa_key(&live, VIDAA_BACK);
    assert(!live.second_preview && !second_changes);
    live.stream_focus = MENU_SECOND;
    live.stream_menu = true;
    vidaa_key(&live, VIDAA_RIGHT);
    vidaa_key(&live, VIDAA_OK);
    assert(second_changes == 1 && live.second_choice == 1 && live.active_console == 1);
    player_switch_test(m);
    assert(vidaa_save(&m.settings));
    choose_action(&m, HOME_SWITCH_PROFILE);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.page == PROFILE_DETAIL && m.person == 1);
    choose_row(&m, ROW_RENAME);
    assert(m.page == EDIT_NAME && !*m.alias);
    m.name_russian = true;
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_7);
    assert(!strcmp(m.alias, "А7"));
    m.focus = NAME_ERASE;
    vidaa_key(&m, VIDAA_OK);
    vidaa_key(&m, VIDAA_OK);
    assert(!*m.alias);
    strcpy(m.alias, "Костя");
    m.focus = NAME_SAVE;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PROFILE_DETAIL && !strcmp(display_name(&m.consoles[1], false), "Костя"));
    assert(!*m.consoles[0].user_alias && m.active_console == 1);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == PICK_PROFILE && m.focus == 1);
    vidaa_key(&m, VIDAA_BACK);
    open_device(&m);
    choose_row(&m, ROW_RENAME);
    strcpy(m.alias, "Гостиная");
    m.focus = NAME_SAVE;
    vidaa_key(&m, VIDAA_OK);
    vidaa_load_profiles(&m);
    assert(!strcmp(display_name(&m.consoles[0], true), "Гостиная"));
    assert(!strcmp(display_name(&m.consoles[1], true), "Гостиная"));
    assert(!strcmp(display_name(&m.consoles[1], false), "Костя"));
    assert(!memcmp(&m.settings.pair, &loaded.pair, sizeof paired));
    SavedConsoleInfo other = {.pair = loaded.pair};
    ++other.pair.mac[0];
    vidaa_load_names(&other, 1);
    assert(!strcmp(other.user_alias, "Костя") && !*other.console_alias);
    diagnostic_report(&m);
    assert(!strstr(m.report, "Костя") && !strstr(m.report, "Гостиная"));
    assert(!vidaa_save_name(&loaded.pair, false, "fake\nname"));
    assert(!vidaa_save_name(&loaded.pair, false, "0123456789012345678901234"));
    choose(&m, 2);
    choose_row(&m, ROW_RENAME);
    assert(m.replace_alias && name_length(m.alias) == 5);
    vidaa_key(&m, VIDAA_7);
    assert(!strcmp(m.alias, "7") && !m.replace_alias);
    vidaa_key(&m, VIDAA_BACK);
    assert(!strcmp(m.consoles[1].user_alias, "Костя"));
    choose_row(&m, ROW_RENAME);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == NAME_LANG);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == NAME_SAVE);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == NAME_CLEAR);
    vidaa_key(&m, VIDAA_OK);
    assert(!*m.alias && !m.replace_alias);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.focus == NAME_SAVE);
    vidaa_key(&m, VIDAA_OK);
    assert(!*m.consoles[1].user_alias);
    assert(vidaa_save_name(&loaded.pair, true, ""));
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
    m.focus = 0;

    /* A second device can have the same IP and user. Profiles may be interleaved. */
    saved_profiles[2] = saved_profiles[1];
    saved_profiles[1] = (SavedConsoleInfo){.pair = paired, .name = "Away", .ps4 = true};
    ++saved_profiles[1].pair.mac[0];
    ++saved_profiles[2].pair.registration[1];
    saved_count = 3;
    unsigned starts = wan_starts;
    m = (Model){.settings = loaded, .route = ROUTE_INTERNET};
    vidaa_load_profiles(&m);
    assert(m.page == PICK_CONSOLE && m.initial_picker && !m.focus && m.active_console == 2);
    vidaa_foreground(&m);
    vidaa_tick(&m);
    assert(g_socket < 0 && !active && wan_starts == starts);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PICK_PROFILE && m.focus == 1);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == HOME && !m.initial_picker && !memcmp(&m.settings.pair, &saved_profiles[2].pair, sizeof paired));
    choose_action(&m, HOME_SWITCH_PROFILE);
    assert(m.focus == 1);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 2);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 0);
    vidaa_key(&m, VIDAA_BACK);
    choose_action(&m, HOME_SWITCH_CONSOLE);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.focus == vidaa_home_index(&m, HOME_SWITCH_CONSOLE) && m.active_console == 2);
    vidaa_key(&m, VIDAA_OK);
    choose(&m, 1);
    assert(m.page == HOME && !m.focus && m.active_console == 1 && m.pair_ps4 && mock_ps4 && g_search_ps4 &&
           m.console_state == CONSOLE_UNKNOWN && m.console_stale && vidaa_home_index(&m, HOME_SWITCH_PROFILE) < 0);
    assert(vidaa_load(&loaded) && !memcmp(&loaded.pair, &saved_profiles[1].pair, sizeof paired));
    m = (Model){.settings = loaded, .route = ROUTE_INTERNET};
    vidaa_load_profiles(&m);
    assert(m.page == PICK_CONSOLE && m.focus == 1);
    vidaa_suspend(&m);
    vidaa_foreground(&m);
    assert(m.page == PICK_CONSOLE && m.focus == 1 && m.initial_picker && g_socket < 0);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == HOME && !active && wan_starts == starts);
    choose_action(&m, HOME_PLAY);
    assert(active && wan_starts == starts+1 && !memcmp(&last_wan_pair, &loaded.pair, sizeof paired));
    vidaa_key(&m, VIDAA_BACK);
    choose_action(&m, HOME_SWITCH_CONSOLE);
    choose(&m, 0);
    assert(m.page == PICK_PROFILE);
    vidaa_key(&m, VIDAA_OK);
    assert(!mock_ps4 && !g_search_ps4 && !m.active_console);
    open_device(&m);
    remove_current(&m);
    choose(&m, 1);
    assert(m.page == HOME && saved_count == 2 && !m.pair_ps4 && m.active_console == 1 &&
           !memcmp(&m.settings.pair, &saved_profiles[1].pair, sizeof paired));
    saved_profiles[2] = saved_profiles[0];
    ++saved_profiles[2].pair.mac[0];
    saved_count = 3;
    vidaa_load_profiles(&m);
    vidaa_key(&m, VIDAA_OK);
    open_device(&m);
    remove_current(&m);
    choose(&m, 1);
    assert(m.page == PICK_CONSOLE && m.initial_picker && saved_count == 2 && g_socket < 0);
    m = (Model){0};
    vidaa_load_profiles(&m);
    assert(m.page == PICK_CONSOLE && !m.settings.paired);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.quit && !active && g_socket < 0);
    saved_count = 0;
}

static void directory_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired}};
    DirectoryRow rows[DIRECTORY_MAX];
    saved_profiles[0] = (SavedConsoleInfo){.pair = paired, .name = "Living room"};
    saved_profiles[1] = (SavedConsoleInfo){.pair = paired, .name = "Study", .user = "Guest"};
    ++saved_profiles[1].pair.mac[5];
    ++saved_profiles[1].pair.account[0];
    saved_count = 2;
    assert(vidaa_save(&m.settings));
    vidaa_load_profiles(&m);
    assert(m.page == PICK_CONSOLE);
    choose(&m, 0);
    choose_action(&m, HOME_SETTINGS);
    choose_action(&m, HOME_PROFILES);
    assert(m.page == PROFILES && directory_rows(&m, PROFILES, rows) == 3);
    /* Unmasking is local to the current field. The next profile is masked. */
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.panel == PANEL_ID && !m.reveal_id);
    vidaa_key(&m, VIDAA_OK);
    assert(m.reveal_id && account_number(&m.consoles[0].pair) == 258);
    vidaa_key(&m, VIDAA_DOWN);
    assert(!m.reveal_id && m.panel == PANEL_LOOKUP);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == NICKNAME && m.identify);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == 7);
    strcpy(m.nickname, "Demo_7");
    m.focus = 40;
    account_result = LOOKUP_OK;
    unsigned writes = name_writes;
    ++m.consoles[0].pair.account[0];
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    assert(m.page == NICKNAME && m.notice == UNKNOWN_ACCOUNT && m.focus == 40 && name_writes == writes);
    --m.consoles[0].pair.account[0];
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    assert(m.page == CONFIRM_ID && !m.person && name_writes == writes);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == PROFILES && !m.identify && !*m.nickname && !*m.consoles[0].user);
    /* A user can start from either anonymous profile. Select the match,
     * leaving the highlighted but unrelated account untouched. */
    m.consoles[1].user[0] = 0;
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 1);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    strcpy(m.nickname, "Demo_7");
    m.focus = 40;
    vidaa_key(&m, VIDAA_OK);
    vidaa_tick(&m);
    choose_row(&m, ROW_ACCEPT);
    assert(m.page == PROFILES && !m.focus && m.notice == ID_SAVED && name_writes == writes+1);
    assert(!strcmp(m.consoles[0].user, "Demo_7") && !*m.consoles[1].user);
    diagnostic_report(&m);
    assert(!strstr(m.report, "Demo_7") && !strstr(m.qr_url, "Demo_7"));
    choose_row(&m, ROW_ADD_PLAYER);
    assert(m.page == ADD_TARGET);
    choose(&m, 1);
    assert(m.page == VERIFYING && !m.active_console);
    check_unicast(&m, READY_5 OTHER_ID);
    assert(m.page == REUSE_PROFILE && directory_rows(&m, REUSE_PROFILE, rows) == 2);
    assert(!rows[0].index && rows[1].kind == ROW_NEW_PLAYER);
    choose_row(&m, ROW_NEW_PLAYER);
    assert(m.page == NICKNAME && !*m.nickname);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == REUSE_PROFILE && m.focus == 1);
    choose(&m, 0);
    assert(m.page == PIN && m.reuse);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == REUSE_PROFILE && !m.focus);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == ADD_TARGET && m.focus == 1);
    vidaa_key(&m, VIDAA_BACK);
    choose(&m, 0);
    assert(m.page == PROFILE_DETAIL && !m.person && directory_rows(&m, PROFILE_DETAIL, rows) == 2);
    assert(rows[1].kind == ROW_LINK && rows[1].index == 1);
    /* With more than one candidate the picker excludes the original console. */
    m.consoles[2] = m.consoles[1];
    ++m.consoles[2].pair.mac[5];
    ++m.console_count;
    choose_row(&m, ROW_LINK);
    assert(m.page == LINK_TARGET && directory_rows(&m, LINK_TARGET, rows) == 2);
    assert(rows[0].index == 1 && rows[1].index == 2);
    vidaa_key(&m, VIDAA_BACK);
    --m.console_count;
    choose_row(&m, ROW_LINK);
    assert(m.page == VERIFYING && m.device == 1);
    check_unicast(&m, READY_5 HOST_ID);
    assert(m.page == RELOCATING);
    m.started -= 4900;
    vidaa_tick(&m);
    assert(m.page == PROFILE_DETAIL && m.notice == WRONG_HOST && !m.adding_profile && !m.reuse);
    choose_row(&m, ROW_LINK);
    check_unicast(&m, READY_5 OTHER_ID);
    Pair request = {.ip = HOST};
    memcpy(request.account, paired.account, 8);
    assert(m.page == PIN && !memcmp(&request, &m.target, sizeof request));
    type(&m, "01234567");
    saved_profiles[2] = saved_profiles[0];
    ++saved_profiles[2].pair.mac[5];
    ++saved_profiles[2].pair.registration[1];
    ++saved_profiles[2].pair.key[1];
    link_result = &saved_profiles[2].pair;
    allow_link = true;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == LINKING && active);
    next_result = PAIRED;
    saved_count = 3;
    vidaa_tick(&m);
    link_result = &paired;
    assert(m.page == PROFILE_DETAIL && m.notice == LINKED && name_writes == writes+1);
    assert(directory_rows(&m, PROFILE_DETAIL, rows) == 1 && rows[0].kind == ROW_RENAME);
    assert(directory_rows(&m, PROFILES, rows) == 3 && directory_rows(&m, CONSOLES, rows) == 3);
    assert(!memcmp(&m.settings.pair, &paired, sizeof paired));
    assert(!strcmp(m.consoles[0].user, "Demo_7") && !strcmp(m.consoles[2].user, "Demo_7"));
    choose_row(&m, ROW_RENAME);
    strcpy(m.alias, "Alex");
    m.focus = NAME_SAVE;
    vidaa_key(&m, VIDAA_OK);
    assert(!strcmp(m.consoles[2].user_alias, "Alex"));
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
    open_consoles(&m);
    choose(&m, 1);
    assert(m.page == CONSOLE_DETAIL && m.device == 1 && !m.active_console);
    choose_row(&m, ROW_REMOVE);
    assert(m.page == UNLINK_PROFILE);
    choose(&m, 1);
    assert(m.page == FORGET && m.person == 2 && !m.focus);
    choose(&m, 1);
    assert(m.page == HOME && m.notice == CLEARED && saved_count == 2 && !m.active_console);
    assert(!strcmp(m.consoles[0].user_alias, "Alex") && !memcmp(&m.settings.pair, &paired, sizeof paired));
    Profile persisted;
    assert(vidaa_load(&persisted) && !memcmp(&persisted.pair, &paired, sizeof paired));
    assert(vidaa_save_name(&paired, false, ""));
    saved_count = 0;
}

static void volatile_test(void) {
    Model m = { 0 };
    assert(!setenv(STORAGE, "invalid", 1));
    choose(&m, 2);
    assert(m.notice == NO_STORE);
    enter_pair(&m);
    next_result = PAIRED;
    vidaa_tick(&m);
    assert(m.notice == LINK_TEMP && m.settings.paired && m.storage_code == EINVAL);
    open_device(&m);
    remove_current(&m);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_OK);
    assert(m.notice == CANNOT_SAVE && m.settings.paired);
    verified_action(&m, false, READY_5 HOST_ID);
    assert(active);
    vidaa_key(&m, VIDAA_HOME);
    assert(m.quit && !active && !*m.digits);
}

static void diagnostics_test(void) {
    Model m = {.boot=vidaa_time(), .nickname="private", .code="private123", .digits="987654321"};
    choose(&m, 4);
    assert(m.page == DIAGNOSTICS && !m.focus && !strcmp(m.report, m.qr_url));
    assert(!strstr(m.report, "private") && !strstr(m.report, "987654321"));
    vidaa_key(&m, VIDAA_OK);
    assert(strstr(m.qr_url, "https://github.com/kostazol/hotaru-vidaa/issues/new?") == m.qr_url);
    assert(strstr(m.qr_url, "&body=PS+Remote+Play%2F") && !strstr(m.qr_url, "private"));
    vidaa_key(&m, VIDAA_0);
    assert(m.page == LOG_ADDRESS && !*m.qr_url);
    type(&m, "8.8.8.8");
    vidaa_key(&m, VIDAA_OK);
    assert(m.notice == INVALID && logging == LOG_OFF);
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_0);
    type(&m, HOST);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == DIAGNOSTICS && logging == LOG_CONNECTING && !*m.digits && !reports);
    Profile before_connection;
    assert(vidaa_load(&before_connection) && !strcmp(before_connection.log_ip, HOST));
    logging = LOG_ACTIVE;
    diagnostic_tick(&m);
    assert(m.logging == LOG_ACTIVE && reports == 1 && strstr(m.report, "enabled"));
    m.page = PLAYING;
    m.last_report -= 1300;
    diagnostic_tick(&m);
    assert(reports == 1);
    ++window_number;
    diagnostic_tick(&m);
    diagnostic_tick(&m);
    assert(reports == 2 && m.last_window == 1);
    ++window_number;
    diagnostic_tick(&m);
    assert(reports == 3 && m.last_window == 2);
    window_number = 0;
    m.page = DIAGNOSTICS;
    vidaa_key(&m, VIDAA_0);
    assert(logging == LOG_OFF && m.logging == LOG_OFF);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.focus == 4);
    Profile remembered;
    assert(vidaa_load(&remembered) && !strcmp(remembered.log_ip, HOST));
    choose(&m, 4);
    vidaa_key(&m, VIDAA_0);
    assert(m.page == LOG_ADDRESS && m.focus == 12 && !strcmp(m.digits, HOST));
    vidaa_key(&m, VIDAA_BACK);
    vidaa_key(&m, VIDAA_BACK);
}

static void console_quality_test(void) {
    Model m = {.settings = {.paired = true, .pair = paired, .quality = quality_default()}};
    saved_profiles[0] = (SavedConsoleInfo){.pair = paired, .ps4 = true};
    saved_profiles[1] = (SavedConsoleInfo){.pair = paired};
    ++saved_profiles[1].pair.mac[5];
    saved_count = 2;
    vidaa_load_profiles(&m);
    assert(m.page == PICK_CONSOLE);
    choose(&m, 0);
    assert(m.page == HOME && m.pair_ps4 && mock_ps4);
    choose_action(&m, HOME_QUALITY);
    assert(m.page == QUALITY && m.draft_quality.codec == STREAM_AVC);
    for (int i = 0; i < 3; ++i) vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 3);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 5);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 3);
    m.focus = 4;
    vidaa_key(&m, VIDAA_OK);
    assert(m.draft_quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.draft_quality.codec == STREAM_AVC);
    m.focus = 2;
    vidaa_key(&m, VIDAA_RIGHT);
    m.focus = 7;
    vidaa_key(&m, VIDAA_OK);
    Profile loaded;
    assert(m.page == HOME && vidaa_load(&loaded) && loaded.quality.codec == STREAM_HEVC &&
           quality_mbps(loaded.quality) == 12);

    connect_result = WAIT;
    choose_action(&m, HOME_PLAY);
    assert(m.page == VERIFYING);
    vidaa_tick(&m);
    from_port = 987;
    const char ready[] = "HTTP/1.1 200 Ok\nhost-type:PS4\ndevice-discovery-protocol-version:00020020\n" HOST_ID;
    reply(ready, sizeof ready);
    vidaa_tick(&m);
    from_port = 9302;
    assert(m.page == CONNECTING && active && last_lan_quality.codec == STREAM_AVC &&
           quality_mbps(last_lan_quality) == 12);
    vidaa_key(&m, VIDAA_BACK);

    m.route = ROUTE_INTERNET;
    choose_action(&m, HOME_SWITCH_CONSOLE);
    choose(&m, 1);
    assert(!m.pair_ps4 && !mock_ps4);
    choose_action(&m, HOME_QUALITY);
    assert(m.draft_quality.codec == STREAM_HEVC);
    for (int i = 0; i < 4; ++i) vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 4);
    vidaa_key(&m, VIDAA_RIGHT);
    m.focus = 7;
    vidaa_key(&m, VIDAA_OK);
    choose_action(&m, HOME_PLAY);
    assert(active && last_wan_quality.codec == STREAM_HDR);
    vidaa_key(&m, VIDAA_BACK);

    choose_action(&m, HOME_SWITCH_CONSOLE);
    choose(&m, 0);
    choose_action(&m, HOME_PLAY);
    assert(active && last_wan_quality.codec == STREAM_AVC);
    next_result = LIVE;
    vidaa_tick(&m);
    vidaa_key(&m, VIDAA_BACK);
    m.stream_focus = MENU_QUALITY;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == QUALITY && !vidaa_needs_restart(&m));
    m.focus = 3;
    vidaa_key(&m, VIDAA_RIGHT);
    assert(!vidaa_needs_restart(&m));
    m.focus = 7;
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == PLAYING && active && !m.restarting && live_delay == 0);
    assert(vidaa_load(&loaded) && loaded.quality.codec == STREAM_HDR && !quality_delay(loaded.quality));
    m.stream_focus = MENU_DISCONNECT;
    vidaa_key(&m, VIDAA_OK);
    choose_action(&m, HOME_SWITCH_CONSOLE);
    choose(&m, 1);
    choose_action(&m, HOME_QUALITY);
    assert(m.draft_quality.codec == STREAM_HDR);
    vidaa_key(&m, VIDAA_BACK);
    saved_count = 0;
}

static void quality_test(void) {
    Model m = {0};
    Profile remembered;
    assert(vidaa_load(&m.settings) && !strcmp(m.settings.log_ip, HOST));
    choose(&m, 3);
    assert(m.page == QUALITY && !m.focus && m.draft_quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 7);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.focus == 7 && m.draft_quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 6 && !m.preset);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.preset == 3 && quality_height(m.draft_quality) == 1080 && quality_mbps(m.draft_quality) == 30);
    vidaa_key(&m, VIDAA_OK);
    assert(m.preset == 1 && quality_height(m.draft_quality) == 720 && quality_mbps(m.draft_quality) == 8);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.preset == 2 && quality_height(m.draft_quality) == 1080 && quality_mbps(m.draft_quality) == 15);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_UP);
    assert(m.focus == 4);
    vidaa_key(&m, VIDAA_LEFT);
    assert(m.draft_quality.codec == STREAM_HDR && m.settings.quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_BACK);
    assert(m.page == HOME && m.focus == 3 && m.settings.quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == QUALITY && m.draft_quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_UP);
    vidaa_key(&m, VIDAA_DOWN);
    assert(!m.focus);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_RIGHT);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 2 && quality_mbps(m.draft_quality) == 10);
    const unsigned rates[] = {12, 15, 20, 25, 30, 40, 50, 2, 4, 6, 8, 10};
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; ++i) {
        vidaa_key(&m, VIDAA_RIGHT);
        assert(quality_valid(m.draft_quality) && quality_mbps(m.draft_quality) == rates[i]);
    }
    for (int i = 0; i < 5; ++i) vidaa_key(&m, VIDAA_LEFT);
    assert(quality_mbps(m.draft_quality) == 50);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(quality_delay(m.draft_quality) == 100);
    vidaa_key(&m, VIDAA_OK);
    assert(quality_delay(m.draft_quality) == 120);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == QUALITY && m.focus == 4 && m.draft_quality.codec == STREAM_HEVC);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.draft_quality.codec == STREAM_HDR);
    vidaa_key(&m, VIDAA_RIGHT);
    assert(m.draft_quality.codec == STREAM_AVC);
    vidaa_key(&m, VIDAA_LEFT);
    vidaa_key(&m, VIDAA_DOWN);
    assert(m.focus == 5);
    vidaa_key(&m, VIDAA_OK);
    assert(!m.preset);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_DOWN);
    vidaa_key(&m, VIDAA_OK);
    assert(m.page == HOME && m.focus == 3 && m.notice == HINT);
    assert(vidaa_load(&remembered) && quality_height(remembered.quality) == 1080 &&
           quality_fps(remembered.quality) == 30 && quality_mbps(remembered.quality) == 50 &&
           quality_delay(remembered.quality) == 120 && remembered.quality.codec == STREAM_HDR &&
           !remembered.legacy_buffer && !strcmp(remembered.log_ip, HOST));
    assert(vidaa_save(&(Profile){0}));
}

int main(void) {
    char tmp[] = "/tmp/hotaru-model-XXXXXX";
    assert(mkdtemp(tmp) && !setenv(STORAGE, tmp, 1));
    Profile p;
    assert(vidaa_load(&p) && !p.paired && !p.english);
    server = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    assert(server >= 0);
    local_socket(server, &peer);
    input_test();
    account_test();
    subnet_test();
    discovery_test();
    manual_search_test();
    add_console_test();
    diagnostics_test();
    quality_test();
    model_test();
    stream_test();
    closing_test();
    stats_corner_test();
    battery_policy_test();
    overlay_test(tmp);
    recovery_test(tmp);
    profile_test();
    wan_and_seat_test();
    selector_test();
    directory_test();
    console_quality_test();
    storage_test(tmp);
    char route_path[128];
    snprintf(route_path, sizeof route_path, "%s/hotaru.route", tmp);
    (void)unlink(route_path);
    assert(!rmdir(tmp) && !unsetenv(STORAGE));
    volatile_test();
    assert(!close(server));
    puts("PASS: loopback discovery, DHCP, remote keys, wake, pairing, stream menu, restart, sleep and storage");
    return 0;
}
