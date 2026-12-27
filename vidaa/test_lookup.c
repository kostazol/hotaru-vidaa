/* vidaa/test_lookup.c - real curl handles, no DNS, sockets or user accounts. */
#include <assert.h>
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

static CURLMcode pump(CURLM *, int *);
static CURLMsg *message(CURLM *, int *);
static CURLcode status_code(CURL *, CURLINFO, long *);
#undef curl_easy_getinfo
#define curl_easy_getinfo status_code
#define curl_multi_perform pump
#define curl_multi_info_read message
#include "http.c"
#include "lookup.c"
#undef curl_multi_perform
#undef curl_multi_info_read
#undef curl_easy_getinfo

static const char ok[] =
    "{\"online_id\":\"Test_Name-1\",\"user_id\":\"258\",\"encoded_id\":\"AgEAAAAAAAA=\"}";
static long status;
static CURLcode transport;
static bool waiting;

static CURLMcode pump(CURLM *multi, int *running) {
    assert(multi && multi == g_lookup.multi);
    *running = waiting ? 1 : 0;
    return CURLM_OK;
}

static CURLMsg *message(CURLM *multi, int *remaining) {
    static CURLMsg msg;
    assert(multi == g_lookup.multi);
    *remaining = 0;
    if (waiting) return NULL;
    msg = (CURLMsg){.msg = CURLMSG_DONE, .easy_handle = g_lookup.easy, .data.result = transport};
    return &msg;
}

static CURLcode status_code(CURL *easy, CURLINFO field, long *value) {
    assert(easy == g_lookup.easy && field == CURLINFO_RESPONSE_CODE);
    *value = status;
    return CURLE_OK;
}

static void response(const char *body, long code, LookupResult expected, const uint8_t *id) {
    uint8_t out[8], unchanged[8];
    memset(out, 42, sizeof out);
    memcpy(unchanged, out, sizeof out);
    assert(lookup_begin("test_name-1"));
    char *url = NULL;
    assert(curl_easy_getinfo(g_lookup.easy, CURLINFO_EFFECTIVE_URL, &url) == CURLE_OK);
    assert(url && !strcmp(url, "https://psn.flipscreen.games/search.php?username=test_name-1"));
    status = code;
    waiting = true;
    assert(lookup_poll(out) == LOOKUP_WAIT && !memcmp(out, unchanged, 8));
    size_t n = strlen(body), half = n / 2;
    assert(write_body((char *)body, 1, half, &g_lookup) == half);
    assert(write_body((char *)body + half, 1, n-half, &g_lookup) == n-half);
    waiting = false;
    assert(lookup_poll(out) == expected);
    assert(!memcmp(out, id ? id : unchanged, 8));
    assert(!g_lookup.multi && !g_lookup.easy && !g_name[0] && !g_lookup.size);
    assert(lookup_poll(out) == LOOKUP_ERROR);
}

int main(void) {
    assert(lookup_valid("aB0") && lookup_valid("ABCDEFGHIJKLMNOP"));
    assert(lookup_valid("a0123456789_-abc"));
    assert(!lookup_valid(NULL) && !lookup_valid("") && !lookup_valid("ab"));
    assert(!lookup_valid("123abc") && !lookup_valid("abcdefghijklmnopq"));
    assert(!lookup_begin("abc&other") && !lookup_begin("a/b") && !lookup_begin("ab c"));
    assert(!lookup_begin("a@b.test") && !lookup_begin("a\r\n") && !lookup_begin("aбв"));
    assert(lookup_begin("CancelMe"));
    assert(write_body("x", 1, 1, &g_lookup) == 1);
    char oversized[sizeof g_lookup.body] = {0};
    assert(write_body(oversized, 1, sizeof oversized, &g_lookup) == 0);
    assert(write_body("x", SIZE_MAX, 2, &g_lookup) == 0);
    lookup_cancel();
    lookup_cancel();
    assert(!g_lookup.easy && !g_lookup.multi && !g_name[0] && !g_lookup.size);

    response(ok, 200, LOOKUP_OK, (uint8_t[8]){2,1});
    response("{\"encoded_id\":\"//////////8=\",\"user_id\":18446744073709551615}", 200,
             LOOKUP_OK, (uint8_t[8]){255,255,255,255,255,255,255,255});
    response("{\"encoded_id\":\"AgEAAAAAAAA=\"}\r\n", 200, LOOKUP_OK, (uint8_t[8]){2,1});
    response("{\"encoded_id\":\"AgEAAAAAAAA=\",\"error\":false}", 200, LOOKUP_OK, (uint8_t[8]){2,1});
    response("{\"error\":\"No matches\"}", 200, LOOKUP_MISSING, NULL);
    response("{\"online_id\":\"other\",\"encoded_id\":\"AgEAAAAAAAA=\"}", 200, LOOKUP_MISSING, NULL);
    response("{\"online_id\":\"test_name-1\\u0000X\",\"encoded_id\":\"AgEAAAAAAAA=\"}", 200, LOOKUP_ERROR, NULL);
    response("{\"user_id\":259,\"encoded_id\":\"AgEAAAAAAAA=\"}", 200, LOOKUP_ERROR, NULL);
    response("{\"encoded_id\":\"AAAAAAAAAAA=\"}", 200, LOOKUP_ERROR, NULL);
    response("{\"encoded_id\":\"AgEAAAAAAA==\"}", 200, LOOKUP_ERROR, NULL);
    response("{\"encoded_id\":\"AgEAAAAAAAB=\"}", 200, LOOKUP_ERROR, NULL);
    response("{\"encoded_id\":\"AgEAAAAAAAA=\"} junk", 200, LOOKUP_ERROR, NULL);
    response("{\"encoded_id\":23}", 200, LOOKUP_ERROR, NULL);
    response("<html>", 200, LOOKUP_ERROR, NULL);
    response("{}", 200, LOOKUP_ERROR, NULL);
    response("{\"error\":\"No matches\"}", 404, LOOKUP_MISSING, NULL);
    response(ok, 302, LOOKUP_ERROR, NULL);
    response(ok, 429, LOOKUP_ERROR, NULL);
    response("", 500, LOOKUP_ERROR, NULL);
    transport = CURLE_PEER_FAILED_VERIFICATION;
    response(ok, 200, LOOKUP_ERROR, NULL);
    transport = CURLE_OPERATION_TIMEDOUT;
    response(ok, 200, LOOKUP_ERROR, NULL);
    transport = CURLE_OK;
    response(ok, 200, LOOKUP_OK, (uint8_t[8]){2,1});

    /* The two permitted PSN operations can use Basic auth. Public lookup cannot. */
    const char token[] = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token";
    const char search[] = "https://psn.flipscreen.games/search.php?username=Sample";
    assert(!http_begin(&g_lookup, "http://example.org/", NULL, NULL));
    assert(!http_begin(&g_lookup, "https://example.org/", NULL, NULL));
    assert(!http_begin(&g_lookup, search, "example", NULL));
    assert(!http_begin(&g_lookup, search, NULL, "test:only"));
    assert(!http_begin(&g_lookup, token, "example", NULL));
    assert(!http_begin(&g_lookup, token, NULL, "test:only"));
    assert(!http_begin(&g_lookup, "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token/..",
                       NULL, "test:only"));
    assert(http_begin(&g_lookup, token, "example", "test:only"));
    assert(write_body("abc", 1, 3, &g_lookup) == 3);
    status = 401;
    assert(http_poll(&g_lookup) == HTTP_DONE && g_lookup.status == 401 && g_lookup.size == 3);
    assert(!strcmp(g_lookup.body, "abc") && !g_lookup.easy && !g_lookup.multi);
    assert(http_begin(&g_lookup, "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token/sample",
                      NULL, "test:only"));
    assert(!g_lookup.size && !g_lookup.body[0] && !g_lookup.status);
    http_cancel(&g_lookup);
    puts("PASS: PSN lookup, exact names, 64-bit IDs, cancellation, errors and retry");
    return 0;
}
