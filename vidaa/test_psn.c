/* vidaa/test_psn.c - synthetic responses only. Never contact a PSN service. */
#include "settings.c"
#include "psn.c"
#include <assert.h>

static int stage;
static HttpResult result;
static const char *expected_code = "A1_b-X";

void http_cancel(Http *q) {
    memset(q, 0, sizeof *q);
}

bool http_begin(Http *q, const char *url, const char *post, const char *basic) {
    http_cancel(q);
    assert(basic && *basic);
    if (post) {
        assert(!strcmp(url, PSN_TOKEN_URL));
        const char prefix[] = "grant_type=authorization_code&code=";
        assert(!strncmp(post, prefix, sizeof prefix - 1));
        post += sizeof prefix - 1;
        assert(!strncmp(post, expected_code, strlen(expected_code)));
        assert(!strcmp(post + strlen(expected_code), "&scope=" PSN_SCOPE "&redirect_uri=" PSN_REDIRECT "&"));
        stage = 1;
    } else {
        assert(stage == 1 && !strcmp(url, PSN_TOKEN_URL "/example%2B%2F%3D"));
        stage = 2;
    }
    return true;
}

HttpResult http_poll(Http *q) {
    assert(q == &request);
    return result;
}

static LookupResult respond(uint8_t id[8], int status, const char *body) {
    request.status = status;
    request.size = strlen(body);
    strcpy(request.body, body);
    result = HTTP_DONE;
    return psn_poll(id);
}

int main(void) {
    char first[768], second[768];
    assert(psn_url(first) && psn_url(second) && strcmp(first, second));
    assert(!strncmp(first, PSN_AUTH_URL "duid=", strlen(PSN_AUTH_URL "duid=")));
    assert(strstr(first, "https://auth.api.sonyentertainmentnetwork.com/") == first);
    assert(strlen(first) < 700 && strstr(first, "response_type=code") && strstr(first, PSN_REDIRECT));
    assert(!psn_begin("") && !psn_begin("code=x") && !psn_begin("https://example.invalid/"));
    assert(!psn_begin("x&y") && !psn_begin("abc xyz") && !psn_begin(NULL));
    uint8_t id[8] = {0};
    const char *code = expected_code;
    char long_code[VIDAA_PSN_CODE_MAX + 2] = {0};
    expected_code = long_code;
    for (size_t n = 1; n <= VIDAA_PSN_CODE_MAX + 1; ++n) {
        long_code[n-1] = 'A';
        if (n == 128 || n == 129 || n == 1024) assert(psn_begin(long_code));
    }
    assert(!psn_begin(long_code));
    long_code[1024] = 0;
    long_code[1000] = '&';
    assert(!psn_begin(long_code));
    expected_code = code;
    assert(psn_begin(code) && stage == 1);
    result = HTTP_WAIT;
    assert(psn_poll(id) == LOOKUP_WAIT);
    assert(respond(id, 400, "{}") == LOOKUP_ERROR);
    assert(psn_begin(code) && respond(id, 200, "{}") == LOOKUP_ERROR);
    assert(psn_begin(code) && respond(id, 200, "{\"access_token\":\"aaa\\u0000bbb\"}") == LOOKUP_ERROR);
    const char *answer = "{\"access_token\":\"example+/=\",\"refresh_token\":\"unused\"}";
    assert(psn_begin(code) && respond(id, 200, answer) == LOOKUP_WAIT && stage == 2);
    assert(!request.size && !*request.body);
    assert(respond(id, 200, "{\"user_id\":\"0\"}") == LOOKUP_ERROR);
    assert(psn_begin(code) && respond(id, 200, answer) == LOOKUP_WAIT);
    psn_cancel();
    assert(!reading_id && !request.size);
    assert(psn_begin(code) && respond(id, 200, answer) == LOOKUP_WAIT);
    assert(respond(id, 200, "{\"user_id\":\"18446744073709551615\"}") == LOOKUP_OK);
    for (int i = 0; i < 8; ++i) assert(id[i] == 255);
    assert(psn_begin(code) && respond(id, 200, answer) == LOOKUP_WAIT);
    assert(respond(id, 200, "{\"user_id\":258}") == LOOKUP_OK);
    assert(id[0] == 2 && id[1] == 1 && id[2] == 0 && !request.size && !reading_id);
    puts("PASS: Sony QR, single-use code, cancellation and mocked account response");
    return 0;
}
