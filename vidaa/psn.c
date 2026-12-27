/* vidaa/psn.c - Hotaru's phone sign-in, scoped to the ID for LAN pairing.
 * Only the Sony page handles the password. Never persist or log the reply. */
#include "psn.h"
#include "http.h"
#include "hotaru.h"
#include "hotaru_oauth.h"
#include <json-c/json.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

static Http request;
static bool reading_id;

bool psn_url(char out[768]) {
    unsigned char nonce[16];
    char device[49] = "0000000700410080";
    out[0] = 0;
    if (RAND_bytes(nonce, sizeof nonce) != 1) return false;
    for (int i = 0; i < 16; ++i) snprintf(device + 16 + 2*i, 3, "%02x", (unsigned)nonce[i]);
    /* Use a fresh device string for this sign-in, independent of IP and hardware. */
    int n = snprintf(out, 768, "%sduid=%s&", PSN_AUTH_URL, device);
    return n > 0 && n < 768;
}

bool psn_valid(const char *code) {
    const char symbols[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
    size_t n = code ? strlen(code) : 0;
    return n > 0 && n <= VIDAA_PSN_CODE_MAX && strspn(code, symbols) == n;
}

void psn_cancel(void) {
    http_cancel(&request);
    reading_id = false;
}

bool psn_begin(const char *code) {
    psn_cancel();
    if (!psn_valid(code)) return false;
    char form[VIDAA_PSN_CODE_MAX + sizeof PSN_SCOPE + sizeof PSN_REDIRECT + 64];
    int n = snprintf(form, sizeof form, "grant_type=authorization_code&code=%s&scope=%s&redirect_uri=%s&",
                     code, PSN_SCOPE, PSN_REDIRECT);
    bool ok = n > 0 && (size_t)n < sizeof form &&
              http_begin(&request, PSN_TOKEN_URL, form, PSN_CLIENT_ID ":" PSN_CLIENT_SECRET);
    OPENSSL_cleanse(form, sizeof form);
    return ok;
}

/* Extract one scalar. In particular, never retain a refresh token or a profile. */
static bool field(const char *key, char *value, size_t size, bool numeric) {
    struct json_tokener *p = json_tokener_new_ex(12);
    if (!p) return false;
    json_tokener_set_flags(p, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    struct json_object *o = json_tokener_parse_ex(p, request.body, (int)request.size), *v = NULL;
    bool valid = false;
    if (o && json_tokener_get_error(p) == json_tokener_success &&
        json_tokener_get_parse_end(p) == request.size && json_object_is_type(o, json_type_object) &&
        json_object_object_get_ex(o, key, &v)) {
        bool string = json_object_is_type(v, json_type_string);
        if (string || (numeric && json_object_is_type(v, json_type_int))) {
            const char *s = json_object_get_string(v);
            size_t len = s ? strlen(s) : 0;
            if (len && len < size && (!string || len == (size_t)json_object_get_string_len(v))) {
                memcpy(value, s, len+1);
                valid = true;
            }
        }
    }
    json_object_put(o);
    json_tokener_free(p);
    return valid;
}

static bool fetch_id(void) {
    char token[1024] = {0}, url[sizeof PSN_TOKEN_URL + 3*sizeof token + 1];
    bool ok = false;
    if (field("access_token", token, sizeof token, false)) {
        char *escaped = curl_easy_escape(NULL, token, 0);
        if (escaped) {
            int n = snprintf(url, sizeof url, "%s/%s", PSN_TOKEN_URL, escaped);
            OPENSSL_cleanse(escaped, strlen(escaped));
            curl_free(escaped);
            ok = n > 0 && (size_t)n < sizeof url &&
                 http_begin(&request, url, NULL, PSN_CLIENT_ID ":" PSN_CLIENT_SECRET);
        }
    }
    OPENSSL_cleanse(token, sizeof token);
    OPENSSL_cleanse(url, sizeof url);
    return ok;
}

LookupResult psn_poll(uint8_t account[8]) {
    HttpResult r = http_poll(&request);
    if (r == HTTP_WAIT) return LOOKUP_WAIT;
    bool success = false;
    if (r == HTTP_DONE && request.status == 200) {
        if (reading_id) {
            char decimal[21];
            success = field("user_id", decimal, sizeof decimal, true) && vidaa_account(decimal, account);
            OPENSSL_cleanse(decimal, sizeof decimal);
        } else if (fetch_id()) {
            reading_id = true;
            return LOOKUP_WAIT;
        }
    }
    psn_cancel();
    return success ? LOOKUP_OK : LOOKUP_ERROR;
}
