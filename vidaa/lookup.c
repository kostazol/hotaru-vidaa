/* vidaa/lookup.c - FlipScreen public lookup, as used by chiaki-ng's PSNLoginDialog.qml. */
#include "lookup.h"
#include "http.h"
#include <inttypes.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static Http g_lookup;
static char g_name[17];

static bool letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool lookup_valid(const char *name) {
    if (!name || !letter(*name)) return false;
    size_t i = 1;
    for (; name[i]; ++i) {
        char c = name[i];
        if (i >= 16 || (!letter(c) && !(c >= '0' && c <= '9') && c != '-' && c != '_'))
            return false;
    }
    return i >= 3;
}

static const char *string_value(struct json_object *field) {
    if (!json_object_is_type(field, json_type_string)) return NULL;
    const char *text = json_object_get_string(field);
    return text && strlen(text) == (size_t)json_object_get_string_len(field) ? text : NULL;
}

static LookupResult profile(struct json_object *root, const char *name, uint8_t account[8]) {
    struct json_object *field = NULL;
    if (!json_object_is_type(root, json_type_object)) return LOOKUP_ERROR;
    if (json_object_object_get_ex(root, "error", &field) && json_object_get_boolean(field))
        return LOOKUP_MISSING;
    if (json_object_object_get_ex(root, "online_id", &field)) {
        const char *found = string_value(field);
        if (!lookup_valid(found)) return LOOKUP_ERROR;
        if (strcasecmp(name, found)) return LOOKUP_MISSING;
    }
    /* Use the eight wire bytes directly. Never parse an account via a floating-point value. */
    if (!json_object_object_get_ex(root, "encoded_id", &field)) return LOOKUP_ERROR;
    const char *encoded = string_value(field);
    if (!encoded || strlen(encoded) != 12 || encoded[11] != '=') return LOOKUP_ERROR;
    unsigned char raw[9], canonical[13];
    if (EVP_DecodeBlock(raw, (const unsigned char *)encoded, 12) != 9 ||
        EVP_EncodeBlock(canonical, raw, 8) != 12 || memcmp(canonical, encoded, 12)) return LOOKUP_ERROR;
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= (uint64_t)raw[i] << (i * 8);
    if (!value) return LOOKUP_ERROR;
    if (json_object_object_get_ex(root, "user_id", &field)) {
        const char *id = json_object_is_type(field, json_type_int) ?
                         json_object_get_string(field) : string_value(field);
        char decimal[21];
        snprintf(decimal, sizeof decimal, "%" PRIu64, value);
        if (!id || strcmp(decimal, id)) return LOOKUP_ERROR;
    }
    memcpy(account, raw, 8);
    return LOOKUP_OK;
}

static LookupResult parse(const Http *q, uint8_t account[8]) {
    if (q->status == 404) return LOOKUP_MISSING;
    if (q->status != 200 || !q->size) return LOOKUP_ERROR;
    struct json_tokener *parser = json_tokener_new_ex(8);
    if (!parser) return LOOKUP_ERROR;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    struct json_object *root = json_tokener_parse_ex(parser, q->body, (int)q->size);
    LookupResult result = LOOKUP_ERROR;
    if (root && json_tokener_get_error(parser) == json_tokener_success &&
        json_tokener_get_parse_end(parser) == q->size)
        result = profile(root, g_name, account);
    json_object_put(root);
    json_tokener_free(parser);
    return result;
}

void lookup_cancel(void) {
    http_cancel(&g_lookup);
    memset(g_name, 0, sizeof g_name);
}

bool lookup_begin(const char *name) {
    lookup_cancel();
    if (!lookup_valid(name)) return false;
    char url[96];
    snprintf(url, sizeof url, "https://psn.flipscreen.games/search.php?username=%.16s", name);
    if (!http_begin(&g_lookup, url, NULL, NULL)) return false;
    strcpy(g_name, name);
    return true;
}

LookupResult lookup_poll(uint8_t account[8]) {
    HttpResult state = http_poll(&g_lookup);
    if (state == HTTP_WAIT) return LOOKUP_WAIT;
    LookupResult result = account && state == HTTP_DONE ? parse(&g_lookup, account) : LOOKUP_ERROR;
    lookup_cancel();
    return result;
}
