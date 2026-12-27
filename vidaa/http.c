/* vidaa/http.c - one verified HTTPS transfer per handle, without redirects or cookies. */
#include "http.h"
#include <openssl/crypto.h>
#include <string.h>

static size_t write_body(char *bytes, size_t size, size_t count, void *opaque) {
    Http *q = opaque;
    if (!size || count > (sizeof q->body - q->size - 1) / size) return 0;
    size_t n = size * count;
    memcpy(q->body + q->size, bytes, n);
    q->size += n;
    q->body[q->size] = '\0';
    return n;
}

static void release_handles(Http *q) {
    if (q->multi && q->easy) curl_multi_remove_handle(q->multi, q->easy);
    if (q->easy) curl_easy_cleanup(q->easy);
    if (q->multi) curl_multi_cleanup(q->multi);
    q->easy = NULL;
    q->multi = NULL;
}

void http_cancel(Http *q) {
    release_handles(q);
    OPENSSL_cleanse(q, sizeof *q);
}

/* Only the PSN token endpoint may receive a form or client authentication. */
static bool allowed(const char *url, const char *post, const char *basic) {
    const char token[] = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token";
    const char lookup[] = "https://psn.flipscreen.games/search.php?username=";
    if (!url) return false;
    if (!basic) return !post && !strncmp(url, lookup, sizeof lookup - 1);
    if (post) return !strcmp(url, token);
    if (strncmp(url, token, sizeof token - 1)) return false;
    const char *path = url + sizeof token - 1;
    return path[0] == '/' && path[1] && !strpbrk(path + 1, "/?#\\\r\n") &&
           strcmp(path, "/.") && strcmp(path, "/..");
}

bool http_begin(Http *q, const char *url, const char *post, const char *basic) {
    static bool initialized;
    http_cancel(q);
    if (!allowed(url, post, basic)) return false;
    if (!initialized) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return false;
        initialized = true;
    }
    /* A synchronous resolver could block the TV input loop. */
    if (!(curl_version_info(CURLVERSION_FIRST)->features & CURL_VERSION_ASYNCHDNS)) return false;
    q->multi = curl_multi_init();
    q->easy = curl_easy_init();
    if (!q->multi || !q->easy ||
        curl_easy_setopt(q->easy, CURLOPT_URL, url) ||
        curl_easy_setopt(q->easy, CURLOPT_PROTOCOLS_STR, "https") ||
        curl_easy_setopt(q->easy, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(q->easy, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L) ||
        (basic && (curl_easy_setopt(q->easy, CURLOPT_USERPWD, basic) ||
                   curl_easy_setopt(q->easy, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC))) ||
        (post && curl_easy_setopt(q->easy, CURLOPT_COPYPOSTFIELDS, post)) ||
        curl_easy_setopt(q->easy, CURLOPT_PROXY, "") ||
        curl_easy_setopt(q->easy, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2) ||
        curl_easy_setopt(q->easy, CURLOPT_SSL_VERIFYPEER, 1L) ||
        curl_easy_setopt(q->easy, CURLOPT_SSL_VERIFYHOST, 2L) ||
#ifdef VIDAA_CA_FILE
        curl_easy_setopt(q->easy, CURLOPT_CAINFO, VIDAA_CA_FILE) ||
#endif
        curl_easy_setopt(q->easy, CURLOPT_CONNECTTIMEOUT_MS, 5000L) ||
        curl_easy_setopt(q->easy, CURLOPT_TIMEOUT_MS, 12000L) ||
        curl_easy_setopt(q->easy, CURLOPT_NOSIGNAL, 1L) ||
        curl_easy_setopt(q->easy, CURLOPT_QUICK_EXIT, 1L) ||
        curl_easy_setopt(q->easy, CURLOPT_USERAGENT, "Hotaru-VIDAA/1") ||
        curl_easy_setopt(q->easy, CURLOPT_WRITEFUNCTION, write_body) ||
        curl_easy_setopt(q->easy, CURLOPT_WRITEDATA, q) ||
        curl_multi_add_handle(q->multi, q->easy)) {
        http_cancel(q);
        return false;
    }
    return true;
}

HttpResult http_poll(Http *q) {
    int running, queued;
    if (q->multi && curl_multi_perform(q->multi, &running) == CURLM_OK) {
        if (running) return HTTP_WAIT;
        CURLMsg *msg = curl_multi_info_read(q->multi, &queued);
        if (msg && msg->easy_handle == q->easy && msg->msg == CURLMSG_DONE && msg->data.result == CURLE_OK &&
            curl_easy_getinfo(q->easy, CURLINFO_RESPONSE_CODE, &q->status) == CURLE_OK) {
            release_handles(q);
            return HTTP_DONE;
        }
    }
    http_cancel(q);
    return HTTP_ERROR;
}
