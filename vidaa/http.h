/* vidaa/http.h - bounded HTTPS requests for account setup on the UI thread. */
#pragma once
#include <curl/curl.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum { HTTP_WAIT, HTTP_DONE, HTTP_ERROR } HttpResult;
typedef struct {
    CURLM *multi;
    CURL *easy;
    long status;
    size_t size;
    char body[8192];
} Http;

/* Start with a zero-initialized Http. Strings are copied before return.
 * HTTP_DONE exposes the status and body until http_cancel or the next request. */
bool http_begin(Http *q, const char *url, const char *post, const char *basic);
HttpResult http_poll(Http *q);
void http_cancel(Http *q);
