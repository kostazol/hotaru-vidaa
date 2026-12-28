/* vidaa/test_lifecycle.cpp - exercise the APM binding with an in-process fake TV SDK.
 * c++ -std=c++14 -Wall -Wextra -Werror vidaa/test_lifecycle.cpp -ldl -o test_lifecycle */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <dlfcn.h>

static void *fake_open(const char *, int);
static void *fake_export(void *, const char *);
#define HOTARU_LIFECYCLE_TEST
#define dlopen fake_open
#define dlsym  fake_export
#include "lifecycle.cpp"
#undef dlopen
#undef dlsym

namespace {
enum class Fault { none, runtime, missing, transport, server, client, rejected, destroyed, start, stop, exception };
struct Fake {
    Fault fault = Fault::none;
    Events callbacks;
    int step = 0;
    int starts = 0;
    int stops = 0;
    int exits = 0;
    void expect(int next) { assert(++step == next); }
} g_fake;

void reset(Fault fault) {
    g_manager = Manager{};
    g_fake = Fake{};
    g_fake.fault = fault;
}

void initialize_once() { g_fake.expect(1); }
void initialize_thread() { g_fake.expect(2); }
void initialize_logging() { g_fake.expect(3); }

void create_transport(void *storage, const Text &host, const Text &port, bool flag) {
    g_fake.expect(4);
    assert(storage == &g_manager.transport && host == "127.0.0.1" && port == "12321" && !flag);
}

int initialize_transport(void *transport) {
    g_fake.expect(5);
    assert(transport == &g_manager.transport);
    return g_fake.fault == Fault::transport ? 8 : 0;
}

void *server(void *transport) {
    g_fake.expect(6);
    assert(transport == &g_manager.transport);
    return g_fake.fault == Fault::server ? nullptr : &g_fake;
}

void process(void *storage) {
    g_fake.expect(7);
    assert(storage == &g_manager.process);
}

void set_server(void *object, void *connection) {
    g_fake.expect(8);
    assert(object == &g_manager.process && connection == &g_fake);
}

void spawn(void *object) {
    g_fake.expect(9);
    assert(object == &g_manager.process);
}

void create_proxy() { g_fake.expect(10); }

void *get_client() {
    g_fake.expect(11);
    return g_fake.fault == Fault::client ? nullptr : &g_fake;
}

int attach(void *client, const Text &name, Events &events) {
    g_fake.expect(12);
    assert(client == &g_fake && events && events->application_name() == name && name == "HotaruTest");
    if (g_fake.fault == Fault::exception) throw 7;
    if (g_fake.fault == Fault::rejected) return 701;
    g_fake.callbacks = events;
    if (g_fake.fault == Fault::destroyed) events->destroy(name, {});
    return 0;
}

int notify(void *client, const Text &name, int status) {
    assert(client == &g_fake && name == "HotaruTest");
    if (status == 1) {
        ++g_fake.starts;
        return g_fake.fault == Fault::start ? 9 : 0;
    }
    assert(status == 4);
    ++g_fake.stops;
    if (g_fake.fault == Fault::stop) g_fake.callbacks->destroy_extended(name, {});
    return 0;
}

int stop(void *client, const Text &name, const Text &reason) {
    assert(client == &g_fake && name == "HotaruTest" && reason == "exitByUser");
    ++g_fake.exits;
    g_fake.callbacks->destroy(name, {});
    return 0;
}
} // namespace

static void *fake_open(const char *name, int flags) {
    assert(name && (flags & RTLD_NOW));
    return g_fake.fault == Fault::runtime ? nullptr : &g_fake;
}

static void *fake_export(void *library, const char *name) {
    assert(library == &g_fake);
    if (g_fake.fault == Fault::missing && std::strstr(name, "registerAppWithProxy")) return nullptr;
#define EXPORT(fragment, function) if (std::strstr(name, fragment)) return reinterpret_cast<void *>(function)
    EXPORT("cspOsalInitOnce", initialize_once);
    EXPORT("cspOsalInitThread", initialize_thread);
    EXPORT("cspDebugInit", initialize_logging);
    EXPORT("5ProxyC1", create_transport);
    EXPORT("5Proxy10initialize", initialize_transport);
    EXPORT("5Proxy9getServer", server);
    EXPORT("7Process11getInstance", process);
    EXPORT("7Process12setKmqServer", set_server);
    EXPORT("7Process5spawn", spawn);
    EXPORT("21CreateAppManagerProxy", create_proxy);
    EXPORT("16AppManagerClient11getInstance", get_client);
    EXPORT("20registerAppWithProxy", attach);
    EXPORT("19notifyAppStatusInfo", notify);
    EXPORT("7stopApp", stop);
#undef EXPORT
    assert(false);
    return nullptr;
}

int main() {
    assert(lifecycle_focused());
    assert(!lifecycle_register(nullptr) && !lifecycle_register("") && !lifecycle_started());
    for (auto fault : { Fault::runtime, Fault::missing, Fault::transport, Fault::server, Fault::client,
                        Fault::rejected, Fault::destroyed, Fault::exception }) {
        reset(fault);
        assert(!lifecycle_register("HotaruTest"));
        assert(!lifecycle_started());
        lifecycle_stop();
        assert(!g_fake.starts && !g_fake.stops && !g_fake.exits);
    }
    reset(Fault::none);
    assert(lifecycle_register("HotaruTest") && !lifecycle_register("HotaruTest"));
    assert(!g_fake.starts && !lifecycle_destroyed());
    assert(g_fake.callbacks->running({}, {}) == 1 && g_fake.callbacks->resources_ready() == 1);
    assert(lifecycle_started() && !lifecycle_started() && g_fake.starts == 1);
    assert(lifecycle_focused());
    g_fake.callbacks->lost_focus();
    assert(!lifecycle_focused() && !lifecycle_destroyed() && !lifecycle_suspended());
    assert(lifecycle_suspend_generation() == 0);
    g_fake.callbacks->gained_focus();
    assert(lifecycle_focused());
    g_fake.callbacks->suspend({}, {});
    assert(lifecycle_suspended() && !lifecycle_focused() && lifecycle_suspend_generation() == 1);
    g_fake.callbacks->suspend_extended({}, {});
    assert(lifecycle_suspend_generation() == 1);
    g_fake.callbacks->resume_extended({}, {});
    assert(!lifecycle_suspended() && lifecycle_focused() && lifecycle_suspend_generation() == 1);
    g_fake.callbacks->suspending_to_ram({}, 0);
    g_fake.callbacks->resume_from_ram({}, 0);
    assert(lifecycle_suspend_generation() == 2 && lifecycle_focused());
    lifecycle_stop();
    lifecycle_stop();
    g_fake.callbacks->gained_focus();
    assert(!lifecycle_focused());
    assert(lifecycle_destroyed() && g_fake.stops == 1 && g_fake.exits == 1);

    reset(Fault::none);
    assert(lifecycle_register("HotaruTest"));
    g_fake.callbacks->destroy_extended({}, {});
    assert(lifecycle_destroyed() && !lifecycle_started());
    lifecycle_stop();
    assert(!g_fake.stops && !g_fake.exits);

    reset(Fault::start);
    assert(lifecycle_register("HotaruTest") && !lifecycle_started());
    lifecycle_stop();
    assert(g_fake.stops == 1 && g_fake.exits == 1);

    reset(Fault::stop);
    assert(lifecycle_register("HotaruTest"));
    lifecycle_stop();
    assert(g_fake.stops == 1 && !g_fake.exits);
    std::puts("VIDAA fake AppManager lifecycle checks passed");
    return 0;
}
