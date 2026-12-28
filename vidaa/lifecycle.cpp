/* vidaa/lifecycle.cpp - ARMv7 VIDAA KMQ, Frame and AppManager client binding.
 *
 * This is a candidate ABI for testing. The store packaging kit supplies no C++ headers.
 * Public interface references: carteakey/alvidaa, backends/directfb-launcher/
 * native_app_interface.hpp and native_model_abi.hpp at e7da0d098f9789177bde8f95681639ee9e98e1ab.
 * Use only exported operations. The C++ runtime owns strings and shared references. */
#include "lifecycle.h"

#include <atomic>
#include <boost/shared_ptr.hpp>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <type_traits>
#include <unistd.h>

namespace {
using Text = std::string;
enum class Phase { fresh, initializing, registered, visible, finished };

struct AppEvents {
    explicit AppEvents(const char *id) : name(id) {}
    const Text name;
    std::atomic<bool> destroyed{ false };
    std::atomic<bool> focused{ true };
    std::atomic<bool> suspended{ false };
    std::atomic<unsigned> suspend_generation{ 0 };

    int suspend_requested() {
        if (!suspended.exchange(true)) ++suspend_generation;
        /* Preserve the SDK's existing synchronous response. Cleanup
         * runs on the UI thread after this notification. */
        return -1;
    }
    int resume_requested() {
        suspended.store(false);
        return 0;
    }

    /* Method order follows the native callback interface. No UI work on RPC threads. */
    virtual ~AppEvents() = default;
    virtual int running(Text, Text) { return !destroyed.load(); }
    virtual int destroy(Text, Text) {
        destroyed.store(true);
        return 0;
    }
    virtual int destroy_extended(Text, Text) { return destroy({}, {}); }
    virtual int suspend(Text, Text) { return suspend_requested(); }
    virtual int suspend_extended(Text, Text) { return suspend_requested(); }
    virtual int resume(Text, Text) { return resume_requested(); }
    virtual int resume_extended(Text, Text) { return resume_requested(); }
    virtual int suspending_to_ram(Text, int) { return suspend_requested(); }
    virtual int suspend_to_ram(Text, int) { return suspend_requested(); }
    virtual int resume_from_ram(Text, int) { return resume_requested(); }
    virtual int resuming_from_ram(Text, int) { return resume_requested(); }
    virtual int gained_focus() {
        resume_requested();
        focused.store(true);
        return 0;
    }
    virtual int lost_focus() {
        focused.store(false);
        return 0;
    }
    virtual int resources_ready() { return !destroyed.load(); }
    virtual int release_resources() { return suspend_requested(); }
    virtual int status(Text, Text) { return 0; }
    virtual int message(Text, Text, Text) { return 0; }
    virtual int key(void *) { return 0; }
    virtual Text application_name() { return name; }
    virtual int query(Text, Text, Text) { return -1; }
    virtual int client_suspend(Text) { return suspend_requested(); }
    virtual int client_ready(Text) { return 0; }
};

using Events = boost::shared_ptr<AppEvents>;
#if defined(__arm__)
static_assert(sizeof(void *) == 4 && sizeof(Text) == 24 && sizeof(Events) == 8, "wrong TV C++ ABI");
#endif

/* Both objects are opaque to the client. Frame writes its process reference to caller
 * storage. KMQ exports a placement constructor, not a factory. The storage budget
 * must be checked against the target runtime when qualifying a new firmware. */
struct Manager {
    std::aligned_storage_t<8192, 8> transport;
    std::aligned_storage_t<16, 8> process;
    void *client = nullptr;
    Events events;
    Phase phase = Phase::fresh;
    void (*osal_once)();
    void (*osal_thread)();
    void (*debug)();
    void (*construct)(void *, const Text &, const Text &, bool);
    int (*initialize)(void *);
    void *(*server)(void *);
    void (*get_process)(void *);
    void (*set_server)(void *, void *);
    void (*spawn)(void *);
    void (*create_proxy)();
    void *(*get_client)();
    int (*attach)(void *, const Text &, Events &);
    int (*notify)(void *, const Text &, int);
    int (*stop)(void *, const Text &, const Text &);
};

/* The TV SDK retains callbacks and starts process-lifetime RPC threads. */
Manager g_manager{};

template <typename Func> bool resolve(void *lib, Func &out, const char *name) {
    out = reinterpret_cast<Func>(dlsym(lib, name));
    if (!out) std::fprintf(stderr, "APM missing export %s\n", name);
    return out != nullptr;
}

bool load(Manager &sdk) {
#if !defined(HOTARU_LIFECYCLE_TEST) && (!defined(__arm__) || !defined(__ARM_PCS_VFP))
    return false;
#endif
    const int flags = RTLD_NOW | RTLD_GLOBAL;
    void *kmq = dlopen("/usr/local/lib/libcsp-kmq-r2tcp.so", flags);
    void *frame = kmq ? dlopen("/usr/local/lib/libframe.so", flags) : nullptr;
    void *api = frame ? dlopen("/usr/local/lib/libapp-manager-client.so", flags) : nullptr;
    if (!api) {
        std::fprintf(stderr, "APM runtime unavailable\n");
        return false;
    }
    return resolve(kmq, sdk.osal_once, "cspOsalInitOnce") && resolve(kmq, sdk.osal_thread, "cspOsalInitThread") &&
           resolve(kmq, sdk.debug, "cspDebugInit") &&
           resolve(kmq, sdk.construct,
                   "_ZN3kmq2r23tcp5ProxyC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESA_b") &&
           resolve(kmq, sdk.initialize, "_ZN3kmq2r23tcp5Proxy10initializeEv") &&
           resolve(kmq, sdk.server, "_ZN3kmq2r23tcp5Proxy9getServerEv") &&
           resolve(frame, sdk.get_process, "_ZN5frame7Process11getInstanceEv") &&
           resolve(frame, sdk.set_server, "_ZN5frame7Process12setKmqServerEP17_kmqServer_struct") &&
           resolve(frame, sdk.spawn, "_ZN5frame7Process5spawnEv") &&
           resolve(api, sdk.create_proxy, "_ZN2hs9apmclient14ApmClientProxy21CreateAppManagerProxyEv") &&
           resolve(api, sdk.get_client, "_ZN2hs9apmclient16AppManagerClient11getInstanceEv") &&
           resolve(api, sdk.attach,
                   "_ZN2hs9apmclient16AppManagerClient20registerAppWithProxyERKNSt7__cxx1112basic_string"
                   "IcSt11char_traitsIcESaIcEEERN5boost10shared_ptrINS_10appmanager12AppInterfaceEEE") &&
           resolve(api, sdk.notify,
                   "_ZN2hs9apmclient16AppManagerClient19notifyAppStatusInfoERKNSt7__cxx1112basic_string"
                   "IcSt11char_traitsIcESaIcEEENS_10appmanager15APPStatusInfo_tE") &&
           resolve(api, sdk.stop,
                   "_ZN2hs9apmclient16AppManagerClient7stopAppERKNSt7__cxx1112basic_string"
                   "IcSt11char_traitsIcESaIcEEES9_");
}

bool connect(Manager &sdk, const char *name) {
    if (!load(sdk)) return false;
    sdk.events.reset(new AppEvents(name));
    sdk.osal_once();
    sdk.osal_thread();
    sdk.debug();
    sdk.construct(&sdk.transport, "127.0.0.1", "12321", false);
    if (sdk.initialize(&sdk.transport) != 0) return false;
    void *server = sdk.server(&sdk.transport);
    if (!server) return false;
    sdk.get_process(&sdk.process);
    sdk.set_server(&sdk.process, server);
    sdk.spawn(&sdk.process);
    sdk.create_proxy();
    sdk.client = sdk.get_client();
    if (!sdk.client) return false;
    Events registration = sdk.events;
    const int result = sdk.attach(sdk.client, sdk.events->name, registration);
    if (result != 0) std::fprintf(stderr, "APM registration failed (%d)\n", result);
    return result == 0 && !sdk.events->destroyed.load();
}
} // namespace

bool lifecycle_register(const char *register_name) {
    if (!register_name || !*register_name || g_manager.phase != Phase::fresh) return false;
    g_manager.phase = Phase::initializing;
    try {
        if (connect(g_manager, register_name)) {
            g_manager.phase = Phase::registered;
            return true;
        }
    } catch (...) {
        std::fprintf(stderr, "APM exception during registration\n");
    }
    g_manager.phase = Phase::finished;
    return false;
}

bool lifecycle_destroyed(void) { return g_manager.events && g_manager.events->destroyed.load(); }

bool lifecycle_focused(void) {
    return !g_manager.events || (g_manager.events->focused.load() && !lifecycle_destroyed() && !lifecycle_suspended());
}

bool lifecycle_suspended(void) { return g_manager.events && g_manager.events->suspended.load(); }
unsigned lifecycle_suspend_generation(void) { return g_manager.events ? g_manager.events->suspend_generation.load() : 0; }

bool lifecycle_started(void) {
    if (g_manager.phase != Phase::registered || lifecycle_destroyed()) return false;
    try {
        if (g_manager.notify(g_manager.client, g_manager.events->name, 1) != 0 || lifecycle_destroyed()) return false;
        g_manager.phase = Phase::visible;
        return true;
    } catch (...) {
        std::fprintf(stderr, "APM exception during startup\n");
        return false;
    }
}

void lifecycle_stop(void) {
    if (g_manager.phase != Phase::registered && g_manager.phase != Phase::visible) return;
    g_manager.phase = Phase::finished;
    if (lifecycle_destroyed()) return;
    const Text &name = g_manager.events->name;
    try {
        g_manager.notify(g_manager.client, name, 4);
    } catch (...) {
        std::fprintf(stderr, "APM exception reporting stop\n");
    }
    if (lifecycle_destroyed()) return;
    try {
        if (g_manager.stop(g_manager.client, name, "exitByUser") != 0) return;
        /* Destroy can also be delivered after stop returns. Bound the exit delay. */
        for (int i = 0; i < 30 && !lifecycle_destroyed(); ++i) usleep(10000);
    } catch (...) {
        std::fprintf(stderr, "APM exception requesting stop\n");
    }
}
