/* vidaa/lifecycle.h - C interface to the native TV application manager. */
#ifndef HOTARU_LIFECYCLE_H
#define HOTARU_LIFECYCLE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Main thread, once per process. Use the package RegisterName before opening the window.
 * The SDK call returning success is not a guarantee of focus or a visible window. */
bool lifecycle_register(const char *register_name);

/* Report readiness after the first frame and a successful window show. */
bool lifecycle_started(void);

/* Poll from the UI loop. A manager callback can arrive from any thread. */
bool lifecycle_destroyed(void);

/* Initially active. Drain and ignore input while a system overlay holds focus. */
bool lifecycle_focused(void);
/* Loss of focus alone can be the TV's own picture-settings overlay. */
bool lifecycle_suspended(void);
unsigned lifecycle_suspend_generation(void);

/* Call after releasing the session and window, including on partial startup.
 * Then flush diagnostics and use _exit to avoid unloading code beneath SDK threads. */
void lifecycle_stop(void);

#ifdef __cplusplus
}
#endif
#endif
