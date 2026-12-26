/* vidaa/compat/SDL.h - POSIX equivalents for Hotaru's feeder.c only. */
#pragma once
#include "../runtime.h"
#include <pthread.h>
#include <stdlib.h>

typedef pthread_mutex_t SDL_mutex;
typedef pthread_cond_t SDL_cond;
typedef struct {
    pthread_t id;
    int (*run)(void *);
    void *user;
} SDL_Thread;

#define SDL_GetTicks vidaa_time
#define SDL_LockMutex pthread_mutex_lock
#define SDL_UnlockMutex pthread_mutex_unlock
#define SDL_CondWait pthread_cond_wait
#define SDL_CondSignal pthread_cond_signal

static inline SDL_mutex *SDL_CreateMutex(void) {
    SDL_mutex *m = malloc(sizeof *m);
    if (m && !pthread_mutex_init(m, NULL)) return m;
    free(m);
    return NULL;
}
static inline SDL_cond *SDL_CreateCond(void) {
    SDL_cond *c = malloc(sizeof *c);
    if (c && !pthread_cond_init(c, NULL)) return c;
    free(c);
    return NULL;
}
static inline void SDL_DestroyMutex(SDL_mutex *m) {
    pthread_mutex_destroy(m);
    free(m);
}
static inline void SDL_DestroyCond(SDL_cond *c) {
    pthread_cond_destroy(c);
    free(c);
}
static inline void *vidaa_worker(void *arg) {
    SDL_Thread *t = arg;
    t->run(t->user);
    return NULL;
}
static inline SDL_Thread *SDL_CreateThread(int (*run)(void *), const char *name, void *arg) {
    (void)name;
    SDL_Thread *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->run = run;
    t->user = arg;
    if (!pthread_create(&t->id, NULL, vidaa_worker, t)) return t;
    free(t);
    return NULL;
}
static inline void SDL_WaitThread(SDL_Thread *t, int *unused) {
    (void)unused;
    pthread_join(t->id, NULL);
    free(t);
}
