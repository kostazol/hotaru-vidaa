/* Explicit LAN diagnostics. No discovery, files, raw logs or console input. */
#include "lanlog.h"
#include "freeze.h"
#include "rx_metrics.h"
#include <pthread.h>
#include <stdatomic.h>
#include "runtime.h"
#include "version.h"
#include <arpa/inet.h>
#include <curl/curl.h>
#include <inttypes.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <string.h>

enum {
    SESSION_MS = 120 * 60 * 1000, TRANSFER_MS = 2000, ATTEMPTS = 3,
    QUEUE_SIZE = 8, BODY_SIZE = 28672, TOKEN_SIZE = 32
};
_Static_assert(LAN_REPORT_SIZE + 64 + (TRACE_CAP + 1) * 31 <= BODY_SIZE, "T11 body");

/* A separate lock protects only bounded memory operations, never formatting,
 * the HTTP queue, disk I/O, or any Core/decoder calls. */
static pthread_mutex_t trace_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool capturing;
static FreezeTrace history;

void lanlog_capture(bool enable) {
    pthread_mutex_lock(&trace_lock);
    memset(&history, 0, sizeof history);
    atomic_store(&capturing, enable);
    pthread_mutex_unlock(&trace_lock);
}

void lanlog_capture_end(uint32_t now) {
    pthread_mutex_lock(&trace_lock);
    if (atomic_exchange(&capturing, false)) {
        trace_watch(&history, now);
        if (history.recording) trace_commit(&history, (TraceEvent){now, 0, TRACE_END, 0}, true);
    }
    pthread_mutex_unlock(&trace_lock);
}

void lanlog_video(uint32_t ms, unsigned kind, uint16_t frame, uint32_t detail) {
    if (!atomic_load(&capturing) || !kind || kind > TRACE_LOCAL_IDR) return;
    pthread_mutex_lock(&trace_lock);
    if (atomic_load(&capturing))
        trace_record(&history, (TraceEvent){ms, detail, (uint16_t)kind, frame});
    pthread_mutex_unlock(&trace_lock);
}

static void append_trace(char *body) {
    static TraceEvent batch[TRACE_CAP + 1]; /* UI thread only */
    pthread_mutex_lock(&trace_lock);
    unsigned count = trace_take(&history, batch);
    pthread_mutex_unlock(&trace_lock);
    if (!count) return;
    size_t used = strlen(body);
    used += snprintf(body + used, BODY_SIZE - used, "\nTRACE %u", count);
    for (unsigned i = 0; i < count; ++i) {
        TraceEvent e = batch[i];
        used += snprintf(body + used, BODY_SIZE - used, " %u %u %u %u",
                         e.ms, (unsigned)e.kind, (unsigned)e.frame, e.detail);
    }
    OPENSSL_cleanse(batch, count * sizeof *batch);
}

static struct {
    LanlogState state;
    char ip[INET_ADDRSTRLEN], token[TOKEN_SIZE + 1];
    uint32_t started, launched, last_try, acknowledged, reconnect_at;
    bool had_active, reconnecting;
    unsigned head, queued, attempts;
    char events[QUEUE_SIZE][BODY_SIZE];
    CURLM *multi;
    CURL *easy;
    struct curl_slist *headers;
    size_t received;
} sender;

LanlogState lanlog_state(void) { return sender.state; }

static void release_request(void) {
    if (sender.multi && sender.easy) curl_multi_remove_handle(sender.multi, sender.easy);
    if (sender.easy) curl_easy_cleanup(sender.easy);
    if (sender.multi) curl_multi_cleanup(sender.multi);
    for (struct curl_slist *item = sender.headers; item; item = item->next)
        OPENSSL_cleanse(item->data, strlen(item->data));
    curl_slist_free_all(sender.headers);
    sender.headers = NULL;
    sender.easy = NULL;
    sender.multi = NULL;
}

void lanlog_stop(void) {
    lanlog_capture(false);
    release_request();
    OPENSSL_cleanse(&sender, sizeof sender);
}

static bool fail(void) {
    lanlog_stop();
    sender.state = LOG_FAILED;
    return false;
}

static bool enabled(uint32_t now) {
    if (sender.state != LOG_CONNECTING && sender.state != LOG_ACTIVE) return false;
    if (now - sender.started < SESSION_MS) return true;
    lanlog_stop();
    return false;
}

static size_t read_token(char *bytes, size_t size, size_t count, void *unused) {
    (void)unused;
    if (!size || sender.state != LOG_CONNECTING || count > (TOKEN_SIZE - sender.received) / size)
        return 0;
    size_t n = count * size;
    for (size_t i = 0; i < n; ++i) {
        char c = bytes[i];
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return 0;
    }
    memcpy(sender.token + sender.received, bytes, n);
    sender.received += n;
    return n;
}

static bool add_header(const char *header) {
    struct curl_slist *list = curl_slist_append(sender.headers, header);
    if (!list) return false;
    sender.headers = list;
    return true;
}

static bool launch(uint32_t now) {
    bool identify = sender.state == LOG_CONNECTING;
    char url[64];
    snprintf(url, sizeof url, "http://%s:18746/hotaru/%s", sender.ip, identify ? "identify" : "event");
    if (identify) {
        OPENSSL_cleanse(sender.token, sizeof sender.token);
        sender.received = 0;
    } else {
        char header[64];
        snprintf(header, sizeof header, "X-Hotaru-Session: %s", sender.token);
        bool ok = add_header(header) && add_header("Content-Type: text/plain");
        OPENSSL_cleanse(header, sizeof header);
        if (!ok) return fail();
    }
    sender.multi = curl_multi_init();
    sender.easy = curl_easy_init();
    CURL *request = sender.easy;
    if (!sender.multi || !request ||
        curl_easy_setopt(request, CURLOPT_URL, url) ||
        curl_easy_setopt(request, CURLOPT_PROTOCOLS_STR, "http") ||
        curl_easy_setopt(request, CURLOPT_PROXY, "") ||
        curl_easy_setopt(request, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(request, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L) ||
        curl_easy_setopt(request, CURLOPT_CONNECTTIMEOUT_MS, 750L) ||
        curl_easy_setopt(request, CURLOPT_TIMEOUT_MS, (long)TRANSFER_MS) ||
        curl_easy_setopt(request, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(request, CURLOPT_USERAGENT, "Hotaru-VIDAA/" VIDAA_RELEASE) ||
        curl_easy_setopt(request, CURLOPT_WRITEFUNCTION, read_token) ||
        (!identify && (curl_easy_setopt(request, CURLOPT_HTTPHEADER, sender.headers) ||
                       curl_easy_setopt(request, CURLOPT_POSTFIELDS, sender.events[sender.head]))) ||
        curl_multi_add_handle(sender.multi, request)) return fail();
    sender.launched = now;
    ++sender.attempts;
    return true;
}

bool lanlog_begin(const char *ip, uint32_t now) {
    static bool initialized;
    lanlog_stop();
    struct in_addr address;
    if (!ip || inet_pton(AF_INET, ip, &address) != 1 || !vidaa_private(ip) ||
        !inet_ntop(AF_INET, &address, sender.ip, sizeof sender.ip)) return fail();
    if (!initialized) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return fail();
        initialized = true;
    }
    sender.started = now;
    sender.state = LOG_CONNECTING;
    return launch(now);
}

/* Restrict the wire format independently of the QR renderer. In particular,
 * reject URLs, key/value input, control characters and extra lines. */
static bool metrics(const char *line) {
    static const struct { const char *tag; unsigned fields; } rows[] = {
        {"T11", 6}, {"W", 18}, {"AV", 7}, {"MI2", 9}, {"SPS", 9}, {"PAD", 6},
        {"RX4", 4}, {"OUT3", 8}, {"DS3", 8}, {"CORE", 24},
        {"UDP", 13}, {"EDGE", 12}, {"BATCH", 4}, {"PIPE", 14}, {"REC", 8},
        {"CLOCK", 2}, {"GAPS", 1}, {"PLAY", 10},
        {"HDRCAP", 2}
    };
    for (unsigned i = 0; i < sizeof rows / sizeof *rows; ++i) {
        if (i && *line++ != '\n') return false;
        size_t n = strlen(rows[i].tag);
        if (strncmp(line, rows[i].tag, n)) return false;
        bool play = !strcmp(rows[i].tag, "PLAY");
        bool panel = !strcmp(rows[i].tag, "HDRCAP");
        line += n;
        bool gaps = !strcmp(rows[i].tag, "GAPS");
        unsigned fields = rows[i].fields;
        for (unsigned j = 0; j < fields; ++j) {
            if (*line++ != ' ' || *line < '0' || *line > '9') return false;
            if (*line == '0' && line[1] >= '0' && line[1] <= '9') return false;
            uint32_t v = 0;
            while (*line >= '0' && *line <= '9') {
                unsigned digit = (unsigned)(*line++ - '0');
                if (v > (UINT32_MAX - digit) / 10u) return false;
                v = v * 10u + digit;
            }
            if (play && j < 4 && v > 15) return false;
            if (gaps && !j) {
                if (v > RX_CLOCK_CAP) return false;
                fields += 7 * v;
            }
            if (gaps && j % 7 == 3 && v > 7) return false;
            if (!j && !strcmp(rows[i].tag, "UDP") && v > 31) return false;
            if (j == 2 && !strcmp(rows[i].tag, "EDGE") && v > 1) return false;
            if (panel && v > (j == 0 ? 2u : 255u)) return false;
        }
    }
    return !*line;
}

static bool is_report(const char *report) {
    const char prefix[] = VIDAA_VERSION "  VIDAA\nStore ";
    if (!report || strncmp(report, prefix, sizeof prefix - 1) || strlen(report) >= LAN_REPORT_SIZE) return false;
    unsigned line = 1;
    const char *mi = NULL, *video = NULL, *codec = NULL;
    for (size_t i = 0; i < 512; ++i) {
        char c = report[i];
        if (!c) return false;
        if (c == '\n') {
            if (++line == 3) mi = report + i + 1;
            if (line == 4) video = report + i + 1;
            if (line == 7) codec = report + i + 1;
            if (line == 13) return !strncmp(mi, "MI ", 3) && !strncmp(video, "V ", 2) &&
                                   !strncmp(codec, "C ", 2) && metrics(report + i + 1);
        } else if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') &&
                   !(c >= 'A' && c <= 'Z') && !strchr(" .-_/", c)) return false;
    }
    return false;
}

void lanlog_send(const char *report, uint32_t now) {
    if (!enabled(now) || !is_report(report)) return;
    /* Preserve the in-flight body across retries. Under load coalesce only
     * the newest pending snapshot, which also includes recent history. */
    if (sender.queued < QUEUE_SIZE) ++sender.queued;
    else if (strstr(sender.events[(sender.head + QUEUE_SIZE - 1) % QUEUE_SIZE], "\nTRACE ")) return;
    unsigned slot = (sender.head + sender.queued - 1) % QUEUE_SIZE;
    snprintf(sender.events[slot], BODY_SIZE, "%" PRIu32 " %" PRIu32 "\n%s",
             sender.acknowledged + sender.queued, now - sender.started, report);
    append_trace(sender.events[slot]);
}

static void complete(CURLcode result, long status, uint32_t now) {
    release_request();
    if (result == CURLE_OK && sender.state == LOG_CONNECTING && status == 200 && sender.received == TOKEN_SIZE) {
        sender.state = LOG_ACTIVE;
        sender.had_active = true;
        sender.reconnecting = false;
    } else if (result == CURLE_OK && sender.state == LOG_ACTIVE && status == 204) {
        OPENSSL_cleanse(sender.events[sender.head], BODY_SIZE);
        sender.head = (sender.head + 1) % QUEUE_SIZE;
        --sender.queued;
        ++sender.acknowledged;
    } else {
        bool temporary = result == CURLE_OPERATION_TIMEDOUT || result == CURLE_COULDNT_CONNECT ||
                         result == CURLE_RECV_ERROR || result == CURLE_SEND_ERROR || result == CURLE_GOT_NOTHING ||
                         /* read_token rejects a server's optional error page. */
                         ((result == CURLE_OK || result == CURLE_WRITE_ERROR) && status >= 500 && status < 600);
        if (temporary && sender.attempts < ATTEMPTS) sender.last_try = now;
        else if (sender.had_active && (temporary || (sender.state == LOG_ACTIVE && (status == 403 || status == 409)))) {
            /* The opted-in receiver may have restarted or temporarily dropped
             * off the network. Start a fresh authenticated local sequence;
             * old reports/credentials never cross that boundary. */
            sender.state = LOG_CONNECTING;
            sender.reconnecting = true;
            sender.reconnect_at = now + 5000;
            lanlog_capture(atomic_load(&capturing));
            sender.attempts = sender.head = sender.queued = sender.acknowledged = 0;
            OPENSSL_cleanse(sender.token, sizeof sender.token);
            OPENSSL_cleanse(sender.events, sizeof sender.events);
        } else fail();
        return;
    }
    sender.attempts = 0;
}

void lanlog_tick(uint32_t now) {
    if (!enabled(now)) return;
    if (atomic_load(&capturing)) {
        pthread_mutex_lock(&trace_lock);
        trace_watch(&history, now);
        pthread_mutex_unlock(&trace_lock);
    }
    if (!sender.easy) {
        if (sender.state == LOG_ACTIVE && !sender.queued) return;
        if (sender.reconnecting && (int32_t)(now - sender.reconnect_at) < 0) return;
        if (sender.attempts && now - sender.last_try < 500u * sender.attempts) return;
        if (!launch(now)) return;
    }
    if (now - sender.launched >= TRANSFER_MS) {
        complete(CURLE_OPERATION_TIMEDOUT, 0, now);
        return;
    }
    int running, pending;
    if (curl_multi_perform(sender.multi, &running) != CURLM_OK) {
        fail();
        return;
    }
    if (running) return;
    CURLMsg *message = curl_multi_info_read(sender.multi, &pending);
    long status = 0;
    if (!message || message->msg != CURLMSG_DONE || message->easy_handle != sender.easy ||
        curl_easy_getinfo(sender.easy, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK) {
        fail();
        return;
    }
    complete(message->data.result, status, now);
}
