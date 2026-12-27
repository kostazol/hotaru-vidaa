/* vidaa/test_phone.c - Exercise the mobile form via real loopback sockets only. */
#define _GNU_SOURCE
#include <assert.h>
#include <poll.h>
#include <stdlib.h>
#include "phone.c"

static uint32_t now;
uint32_t vidaa_time(void) { return now; }
bool vidaa_private(const char *ip) { return !strcmp(ip, "127.0.0.1"); }
bool lookup_valid(const char *s) {
    return strlen(s) >= 3 && strlen(s) <= 16 && strspn(s,
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == strlen(s);
}

static char host[32], path[48], name[17];

static int connect_phone(void) {
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    to.sin_port = htons((unsigned short)atoi(strchr(host, ':') + 1));
    assert(to.sin_port);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0 && connect(fd, (struct sockaddr *)&to, sizeof to) == 0);
    return fd;
}

static void write_phone(int fd, const char *s) {
    size_t n = strlen(s);
    assert(send(fd, s, n, MSG_NOSIGNAL) == (ssize_t)n);
}

static void response(int fd, PhoneResult result, const char *expected) {
    PhoneResult r = PHONE_WAIT;
    for (unsigned i = 0; i < 100; ++i) {
        r = phone_poll(name);
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (r != PHONE_WAIT || poll(&p, 1, 2) > 0) break;
    }
    assert(r == result);
    struct pollfd ready = { .fd = fd, .events = POLLIN };
    char data[8192] = {0};
    size_t used = 0;
    while (used < sizeof data - 1) {
        assert(poll(&ready, 1, 1000) > 0);
        ssize_t n = recv(fd, data + used, sizeof data - 1 - used, MSG_DONTWAIT);
        assert(n >= 0);
        if (!n) break;
        used += (size_t)n;
    }
    assert(strstr(data, expected));
    assert(strstr(data, "Cache-Control: no-store") && strstr(data, "Content-Security-Policy:"));
    assert(!strstr(data, "<script") && !strstr(data, "Test_42"));
    close(fd);
}

static void request(const char *method, const char *uri, const char *authority, const char *rest,
                    const char *expected) {
    char data[1024];
    int fd = connect_phone();
    snprintf(data, sizeof data, "%s %s HTTP/1.1\r\nHost: %s\r\n%s", method, uri, authority, rest);
    write_phone(fd, data);
    response(fd, PHONE_WAIT, expected);
    assert(!*name);
}

#define POST_TYPE "Content-Type: application/x-www-form-urlencoded\r\n"
#define POST_LENGTH "Content-Length: 11\r\n"
#define POST_DATA POST_TYPE POST_LENGTH "\r\npsn=Test_42"

int main(void) {
    char url[128], old[48], start[512];
    assert(phone_poll(name) == PHONE_ERROR);
    assert(!phone_begin("192.0.2.1", true, url));
    for (int en = 0; en < 2; ++en) {
        assert(phone_begin("127.0.0.1", en, url));
        assert(sscanf(url, "http://%31[^/]%47s", host, path) == 2);
        assert(!strncmp(host, "127.0.0.1:", 10) && strlen(path) == 33);
        if (en) {
            assert(strcmp(old, path));
            request("POST", old, host, POST_DATA, "HTTP/1.1 4");
        }
        strcpy(old, path);
        int stalled = connect_phone();
        write_phone(stalled, "GET /");
        request("GET", path, host, "\r\n", en ? "Send to TV" : "Отправить на ТВ");
        now += 6000;
        assert(phone_poll(name) == PHONE_WAIT);
        struct pollfd idle = { .fd = stalled, .events = POLLIN };
        assert(poll(&idle, 1, 1000) > 0);
        close(stalled);
        request("GET", "/favicon.ico", host, "\r\n", "HTTP/1.1 4");
        request("POST", path, "example.org", POST_DATA, "HTTP/1.1 4");
        request("POST", path, host, "Origin: http://example.org\r\n" POST_DATA, "HTTP/1.1 4");
        request("POST", path, host, "Host: example.org\r\n" POST_DATA, "HTTP/1.1 4");
        request("POST", path, host, POST_LENGTH POST_DATA, "HTTP/1.1 4");
        request("POST", path, host, "Transfer-Encoding: chunked\r\n" POST_DATA, "HTTP/1.1 4");
        request("POST", path, host, POST_LENGTH "\r\npsn=Test_42", "HTTP/1.1 4");
        request("POST", path, host, POST_TYPE POST_LENGTH "\r\npsn=a@b.org", "HTTP/1.1 4");
        request("POST", path, host, POST_TYPE "Content-Length: 9999999\r\n\r\n", "HTTP/1.1 4");
        int fd = connect_phone();
        snprintf(start, sizeof start, "POST %s HTTP/1.1\r\nhost: %s\r\nOrigin: http://%s\r\n"
                 POST_TYPE POST_LENGTH "\r\npsn=T", path, host, host);
        write_phone(fd, start);
        for (int i = 0; i < 5; ++i) assert(phone_poll(name) == PHONE_WAIT && !*name);
        write_phone(fd, "est_42");
        response(fd, PHONE_READY, "HTTP/1.1 200");
        assert(!strcmp(name, "Test_42") && phone_poll(name) == PHONE_ERROR);
        memset(name, 0, sizeof name);
    }
    assert(phone_begin("127.0.0.1", true, url));
    phone_close();
    phone_close();
    assert(phone_poll(name) == PHONE_ERROR);
    puts("PASS: phone entry via loopback, RU/EN form, LAN limits, partial POST, timeout, replay and cancellation");
    return 0;
}
