/* vidaa/phone.c - One local form for a public PSN nickname. Never accepts sign-in data. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "phone.h"
#include "lookup.h"
#include "runtime.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* Small fixed limits keep preconnects, slow clients and malformed requests off the UI path. */
enum { CLIENTS = 4, CLIENT_MS = 5000, CAPACITY = 4096 };
typedef struct {
    int fd;
    uint32_t since;
    size_t used, sent, reply;
    char data[CAPACITY + 1];
    char name[17];
} Client;

static int listener = -1;
static Client clients[CLIENTS];
static char origin[32], resource[34];
static bool en;
static uint32_t address, mask;

static void drop(Client *c) {
    if (c->fd >= 0) close(c->fd);
    *c = (Client){.fd = -1};
}

void phone_close(void) {
    if (listener >= 0) {
        for (size_t i = 0; i < CLIENTS; ++i) drop(&clients[i]);
        close(listener);
        listener = -1;
    }
    memset(resource, 0, sizeof resource);
    memset(origin, 0, sizeof origin);
}

static bool local_mask(int fd) {
    struct ifreq items[16];
    struct ifconf list = {.ifc_len = sizeof items, .ifc_req = items};
    if (ioctl(fd, SIOCGIFCONF, &list) || list.ifc_len <= 0 || (size_t)list.ifc_len > sizeof items) return false;
    for (size_t i = 0; i < (size_t)list.ifc_len / sizeof items[0]; ++i) {
        struct ifreq it = items[i];
        struct sockaddr_in a;
        memcpy(&a, &it.ifr_addr, sizeof a);
        if (a.sin_family != AF_INET || a.sin_addr.s_addr != address || ioctl(fd, SIOCGIFNETMASK, &it)) continue;
        memcpy(&a, &it.ifr_netmask, sizeof a);
        mask = a.sin_addr.s_addr;
        uint32_t hosts = ~ntohl(mask);
        return a.sin_family == AF_INET && mask && !(hosts & (hosts + 1));
    }
    return false;
}

static bool local_peer(struct in_addr peer) {
    char ip[INET_ADDRSTRLEN];
    return !((address ^ peer.s_addr) & mask) && inet_ntop(AF_INET, &peer, ip, sizeof ip) && vidaa_private(ip);
}

bool phone_begin(const char *console_ip, bool english, char url[128]) {
    phone_close();
    url[0] = 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(9302)};
    if (!vidaa_private(console_ip) || !inet_pton(AF_INET, console_ip, &a.sin_addr)) return false;

    /* Select the outbound address without sending a datagram. Never bind INADDR_ANY. */
    int route = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (route < 0) return false;
    socklen_t len = sizeof a;
    bool ok = !connect(route, (struct sockaddr *)&a, sizeof a) && !getsockname(route, (struct sockaddr *)&a, &len);
    address = a.sin_addr.s_addr;
    ok = ok && local_mask(route) && local_peer(a.sin_addr);
    close(route);
    if (!ok) return false;

    unsigned char nonce[16];
    int rng = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (rng < 0) return false;
    ok = read(rng, nonce, sizeof nonce) == (ssize_t)sizeof nonce;
    close(rng);
    if (!ok) return false;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    a.sin_port = 0;
    char ip[INET_ADDRSTRLEN];
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, CLIENTS) ||
        getsockname(fd, (struct sockaddr *)&a, &len) || !inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip)) {
        close(fd);
        return false;
    }
    snprintf(origin, sizeof origin, "http://%s:%u", ip, (unsigned)ntohs(a.sin_port));
    resource[0] = '/';
    for (size_t i = 0; i < sizeof nonce; ++i) snprintf(resource + 1 + 2*i, 3, "%02x", (unsigned)nonce[i]);
    snprintf(url, 128, "%s%s", origin, resource);
    for (size_t i = 0; i < CLIENTS; ++i) clients[i].fd = -1;
    listener = fd;
    en = english;
    return true;
}

static void reply(Client *c, const char *status, const char *body) {
    int n = snprintf(c->data, sizeof c->data,
        "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n"
        "Connection: close\r\nCache-Control: no-store\r\nReferrer-Policy: same-origin\r\n"
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; "
        "frame-ancestors 'none'; base-uri 'none'\r\nX-Content-Type-Options: nosniff\r\n\r\n%s",
        status, strlen(body), body);
    if (n < 0 || (size_t)n >= sizeof c->data) drop(c);
    else c->reply = (size_t)n;
}

static void page(Client *c, bool done) {
    char body[3000];
    const char *heading = en ? (done ? "Check your TV" : "PSN username") :
                               (done ? "Посмотрите на ТВ" : "Ник PSN");
    const char *hint = done ?
        (en ? "Confirm the username on your TV to search with FlipScreen. You can close this page." :
              "Подтвердите ник на телевизоре для поиска через FlipScreen. Эту страницу можно закрыть.") :
        (en ? "Use the online ID shown on your PS5 profile. Never enter a password or PIN." :
              "Введите сетевой идентификатор из профиля PS5. Не вводите пароль или PIN.");
    const char *note = en ? "Your username goes to the TV over your home network. Confirm on TV to search via FlipScreen." :
                            "Телевизор получит ник по домашней сети. Подтвердите его на ТВ для поиска через FlipScreen.";
    int n = snprintf(body, sizeof body,
        "<!doctype html><html lang=%s><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'><title>PS Remote Play</title>"
        "<style>*{box-sizing:border-box}body{margin:0;background:#0a1423;color:#f1f6fa;"
        "font:17px/1.45 system-ui,sans-serif}main{max-width:28rem;margin:auto;padding:10vh 24px 32px}"
        "b{color:#81f5ce}h1{margin:1.5em 0 .3em;line-height:1.15}p{color:#c0d1e5}"
        "input,button{display:block;width:100%%;font:inherit;font-weight:600;border:0;"
        "border-radius:12px;padding:16px;margin:16px 0}input{background:#21334c;color:white;"
        "font-size:20px}input:focus{outline:3px solid #81f5ce}button{background:#81f5ce;color:#0a1423}"
        "small{color:#b6c8df}</style><main><b>+ &nbsp; PS Remote Play</b><h1 id=title>%s</h1><p>%s</p>"
        "%s%s%s%s%s</main></html>", en ? "en" : "ru", heading, hint,
        done ? "" : "<form method=post autocomplete=off><input name=psn aria-labelledby=title required "
                    "pattern='[A-Za-z][A-Za-z0-9_\\-]{2,15}' minlength=3 maxlength=16 "
                    "autocapitalize=none autocorrect=off spellcheck=false placeholder='Online ID'><button>",
        done ? "" : (en ? "Send to TV" : "Отправить на ТВ"),
        done ? "" : "</button></form><small>", done ? "" : note, done ? "" : "</small>");
    if (n < 0 || (size_t)n >= sizeof body) drop(c);
    else reply(c, "200 OK", body);
}

/* Exactly one request per socket. Nicknames use only characters that HTML forms
 * send literally, so there is no need for URL decoding or a general form parser. */
static void parse(Client *c) {
    char *p = c->data;
    if (memchr(p, '\0', c->used)) goto bad;
    char *body = strstr(p, "\r\n\r\n");
    if (!body) {
        if (c->used == CAPACITY) goto bad;
        return;
    }
    body += 4;
    bool post = !strncmp(p, "POST ", 5);
    if (!post && strncmp(p, "GET ", 4)) goto bad;
    p += post ? 5 : 4;
    size_t path = strlen(resource);
    static const char version[] = " HTTP/1.1\r\n";
    if (strncmp(p, resource, path) || strncmp(p + path, version, sizeof version - 1)) goto bad;
    p += path + sizeof version - 1;
    bool host = false, type = false, source = false, length = false;
    unsigned expected = 0;
    while (p < body - 2) {
        char *end = strstr(p, "\r\n");
        if (!end || end >= body - 2) goto bad;
        char *colon = memchr(p, ':', (size_t)(end - p));
        if (!colon || colon == p) goto bad;
        for (char *q = p; q < end; ++q)
            if ((*q <= ' ' && q < colon) || ((unsigned char)*q < 32 && *q != '\t')) goto bad;
        char *value = colon + 1;
        while (value < end && (*value == ' ' || *value == '\t')) ++value;
        size_t field = (size_t)(colon - p);
#define FIELD(key) (field == sizeof(key)-1 && !strncasecmp(p, key, field))
#define VALUE(text) ((size_t)(end-value) == strlen(text) && !strncasecmp(value, text, strlen(text)))
        if (FIELD("Host")) {
            if (host || !VALUE(origin + 7)) goto bad;
            host = true;
        } else if (FIELD("Origin")) {
            if (source || !VALUE(origin)) goto bad;
            source = true;
        } else if (FIELD("Content-Type")) {
            if (type || !VALUE("application/x-www-form-urlencoded")) goto bad;
            type = true;
        } else if (FIELD("Content-Length")) {
            if (length || value == end || end - value > 2) goto bad;
            length = true;
            for (; value < end; ++value) {
                if (*value < '0' || *value > '9') goto bad;
                expected = expected * 10 + (unsigned)(*value - '0');
            }
        } else if (FIELD("Transfer-Encoding")) goto bad;
#undef FIELD
#undef VALUE
        p = end + 2;
    }
    size_t received = c->used - (size_t)(body - c->data);
    if (!host || received > expected || (!post && expected)) goto bad;
    if (post) {
        if (!type || expected < 7 || expected > 20) goto bad;
        if (received < expected) return;
        if (strncmp(body, "psn=", 4) || !lookup_valid(body + 4)) goto bad;
        memcpy(c->name, body + 4, received - 4);
    }
    page(c, post);
    return;
bad:
    reply(c, "400 Bad Request", "Invalid request.");
}

static bool retry(void) { return errno == EAGAIN || errno == EINTR || errno == EWOULDBLOCK; }

static bool finished(Client *c, uint32_t now) {
    if (now - c->since >= CLIENT_MS) return true;
    if (!c->reply) {
        ssize_t n = recv(c->fd, c->data + c->used, CAPACITY - c->used, 0);
        if (n <= 0) return !n || !retry();
        c->used += (size_t)n;
        c->data[c->used] = 0;
        parse(c);
    }
    if (!c->reply) return false;
    ssize_t n = send(c->fd, c->data + c->sent, c->reply - c->sent, MSG_NOSIGNAL);
    if (n > 0) c->sent += (size_t)n;
    return c->sent == c->reply || !n || (n < 0 && !retry());
}

PhoneResult phone_poll(char name[17]) {
    if (listener < 0) return PHONE_ERROR;
    uint32_t now = vidaa_time();
    struct sockaddr_in peer;
    socklen_t size = sizeof peer;
    int fd = accept4(listener, (struct sockaddr *)&peer, &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd >= 0) {
        if (local_peer(peer.sin_addr)) {
            for (size_t i = 0; i < CLIENTS; ++i) {
                if (clients[i].fd >= 0) continue;
                clients[i] = (Client){.fd = fd, .since = now};
                fd = -1;
                break;
            }
        }
        if (fd >= 0) close(fd);
    } else if (!retry() && errno != ECONNABORTED) {
        phone_close();
        return PHONE_ERROR;
    }
    for (size_t i = 0; i < CLIENTS; ++i) {
        Client *c = &clients[i];
        if (c->fd < 0 || !finished(c, now)) continue;
        if (*c->name) {
            memcpy(name, c->name, sizeof c->name);
            phone_close();
            return PHONE_READY;
        }
        drop(c);
    }
    return PHONE_WAIT;
}
