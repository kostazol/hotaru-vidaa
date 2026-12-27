/* Internal to remote.c. Producer callbacks publish values, never borrowed
 * pointers. Only the UI thread starts an attempt and consumes its events. */
#pragma once
#include <pthread.h>
#include <stdatomic.h>

enum { EVENT_CAPACITY = 8 };
static struct {
    pthread_mutex_t lock;
    atomic_uint attempt;
    Result items[EVENT_CAPACITY], terminal;
    unsigned head, count;
} g_events = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void *attempt_token(void) {
    return (void *)(uintptr_t)atomic_load(&g_events.attempt);
}

static void *begin_attempt(void) {
    pthread_mutex_lock(&g_events.lock);
    g_events.head = g_events.count = 0;
    g_events.terminal = WAIT;
    if (++g_events.attempt == 0) ++g_events.attempt;
    pthread_mutex_unlock(&g_events.lock);
    return attempt_token();
}

static void publish(void *token, Result result) {
    pthread_mutex_lock(&g_events.lock);
    if (token == attempt_token()) {
        if (result != LIVE && result != LOGIN_PIN && result != BAD_LOGIN_PIN) {
            /* A protocol quit must survive a decoder error and a full PIN
             * queue. The original quit code is retained by the adapter. */
            if (g_events.terminal == WAIT || g_events.terminal == VIDEO_FAIL)
                g_events.terminal = result;
            g_events.count = 0;
        } else if (g_events.terminal == WAIT) {
            if (g_events.count == EVENT_CAPACITY) {
                g_events.head = (g_events.head + 1) % EVENT_CAPACITY;
                --g_events.count;
            }
            g_events.items[(g_events.head + g_events.count++) % EVENT_CAPACITY] = result;
        }
    }
    pthread_mutex_unlock(&g_events.lock);
}

static Result next_result(void) {
    pthread_mutex_lock(&g_events.lock);
    Result result = g_events.terminal;
    if (result == WAIT && g_events.count) {
        result = g_events.items[g_events.head];
        g_events.head = (g_events.head + 1) % EVENT_CAPACITY;
        --g_events.count;
    }
    pthread_mutex_unlock(&g_events.lock);
    return result;
}
