#include "signals_runtime.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace r744::signals {
namespace {

struct ConnectionCore;

struct Waiter {
    State* thread = nullptr;
    int thread_ref = -1;
    std::optional<std::chrono::steady_clock::time_point> deadline;
};

struct SignalCore {
    NativeSignal native;
    bool destroyed = false;
    std::vector<std::shared_ptr<ConnectionCore>> handlers;
    std::vector<std::shared_ptr<ConnectionCore>> native_connections;
    std::vector<Waiter> waiters;
    std::mutex mutex;
};

struct ConnectionCore {
    std::weak_ptr<SignalCore> signal;
    NativeConnection native;
    int function_ref = -1;
    int thread_ref = -1;
    bool once = false;
    bool connected = true;
    bool enabled = true;
    bool foreign = false;
    bool lua = true;
    bool engine_connected = false;
    bool native_only = false;
};

struct DeferredCall {
    std::shared_ptr<ConnectionCore> connection;
    std::vector<int> argument_refs;
};

}

struct Runtime::Impl {
    explicit Impl(luau::BoundApi& bound) : api(bound) {}

    luau::BoundApi& api;
    EngineHooks hooks;
    std::mutex mutex;
    std::vector<std::weak_ptr<SignalCore>> cores;
    std::map<std::string, std::weak_ptr<SignalCore>> native_cores;
    std::deque<DeferredCall> deferred;
};

namespace {

constexpr uint64_t kSignalMagic = 0x5242585369676e61ULL;
constexpr uint64_t kConnectionMagic = 0x524258436f6e6e65ULL;

struct SignalBox {
    uint64_t magic = kSignalMagic;
    std::weak_ptr<Runtime::Impl> impl;
    std::shared_ptr<SignalCore> core;
};

struct ConnectionBox {
    uint64_t magic = kConnectionMagic;
    std::weak_ptr<Runtime::Impl> impl;
    std::shared_ptr<ConnectionCore> core;
};

std::mutex& registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<void*, std::weak_ptr<Runtime::Impl>>& registry() {
    static std::map<void*, std::weak_ptr<Runtime::Impl>> entries;
    return entries;
}

void register_impl(const std::shared_ptr<Runtime::Impl>& impl) {
    std::lock_guard lock(registry_mutex());
    registry()[impl.get()] = impl;
}

void unregister_impl(Runtime::Impl* impl) {
    std::lock_guard lock(registry_mutex());
    registry().erase(impl);
}

using ToUserdataFn = void* (*)(State*, int);
using ToLStringFn = const char* (*)(State*, int, std::size_t*);

std::atomic<ToUserdataFn>& thunk_touserdata() {
    static std::atomic<ToUserdataFn> fn{nullptr};
    return fn;
}

std::atomic<ToLStringFn>& thunk_tolstring() {
    static std::atomic<ToLStringFn> fn{nullptr};
    return fn;
}

void note_thunk_api(luau::BoundApi& api) {
    if (api.touserdata) thunk_touserdata().store(api.touserdata);
    if (api.tolstring) thunk_tolstring().store(api.tolstring);
}

std::shared_ptr<Runtime::Impl> resolve_impl(void* token) {
    std::lock_guard lock(registry_mutex());
    auto it = registry().find(token);
    if (it == registry().end()) return nullptr;
    return it->second.lock();
}

luau::BoundApi& api_of(const std::shared_ptr<Runtime::Impl>& impl) {
    return impl->api;
}

int fail(luau::BoundApi& api, State* L, const std::string& message) {
    if (api.pushlstring) api.pushlstring(L, message.data(), message.size());
    if (api.raise) return api.raise(L);
    return 0;
}

int fail(const std::shared_ptr<Runtime::Impl>& impl, State* L,
         const std::string& message) {
    return fail(api_of(impl), L, message);
}

int absolute_index(luau::BoundApi& api, State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return api.gettop(L) + index + 1;
}

void push_string(luau::BoundApi& api, State* L, std::string_view text) {
    api.pushlstring(L, text.data(), text.size());
}

std::string check_string(luau::BoundApi& api, State* L, int index) {
    std::size_t size = 0;
    const char* text = api.tolstring ? api.tolstring(L, index, &size) : nullptr;
    return text ? std::string(text, size) : std::string();
}

int registry_ref(luau::BoundApi& api, State* L, int index) {
    if (!api.ref || !api.pushvalue) return -1;
    api.pushvalue(L, absolute_index(api, L, index));
    return api.ref(L, -1);
}

void push_ref(luau::BoundApi& api, State* L, int ref) {
    if (ref < 0 || !api.rawgeti) {
        api.pushnil(L);
        return;
    }
    api.rawgeti(L, luau::kRegistryIndex, ref);
}

void release_ref(luau::BoundApi& api, State* L, int& ref) {
    if (ref >= 0 && api.unref && L) api.unref(L, ref);
    ref = -1;
}

std::string metatable_key(const char* type_name) {
    return std::string("eclipse.signals.metatable.") + type_name;
}

bool has_metatable(luau::BoundApi& api, State* L, int index,
                   const char* type_name) {
    if (!api.getmetatable || !api.getfield || !api.rawequal || !api.settop)
        return false;
    int absolute = absolute_index(api, L, index);
    if (!api.getmetatable(L, absolute)) return false;
    api.getfield(L, luau::kRegistryIndex, metatable_key(type_name).c_str());
    bool same = api.rawequal(L, -1, -2) != 0;
    api.settop(L, -3);
    return same;
}

void signal_box_destructor(State*, void* ptr) {
    static_cast<SignalBox*>(ptr)->~SignalBox();
}

void connection_box_destructor(State*, void* ptr) {
    static_cast<ConnectionBox*>(ptr)->~ConnectionBox();
}

int signal_index(State* L);
int signal_newindex(State* L);
int signal_tostring(State* L);
int signal_eq(State* L);
int connection_index(State* L);
int connection_newindex(State* L);
int connection_tostring(State* L);
int connection_eq(State* L);
int global_thunk(State* L);
int signal_method_thunk(State* L);
int connection_method_thunk(State* L);

void push_closure(luau::BoundApi& api, State* L, luau::CFunction function,
                  const char* name, Runtime::Impl* impl,
                  const char* dispatch_name = nullptr) {
    api.pushlightuserdata(L, impl);
    int upvalues = 1;
    if (dispatch_name) {
        push_string(api, L, dispatch_name);
        upvalues = 2;
    }
    api.pushcclosurek(L, function, name, upvalues, nullptr);
}

bool ensure_metatable(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                      const char* type_name) {
    luau::BoundApi& api = api_of(impl);
    std::string key = metatable_key(type_name);
    api.getfield(L, luau::kRegistryIndex, key.c_str());
    if (api.type(L, -1) == luau::kTypeTable) return true;
    api.settop(L, -2);

    bool signal = std::string_view(type_name) == kSignalTypeName;
    api.createtable(L, 0, 6);
    push_string(api, L, type_name);
    api.setfield(L, -2, "__type");
    push_closure(api, L, signal ? signal_index : connection_index, "__index",
                 impl.get());
    api.setfield(L, -2, "__index");
    push_closure(api, L, signal ? signal_newindex : connection_newindex,
                 "__newindex", impl.get());
    api.setfield(L, -2, "__newindex");
    push_closure(api, L, signal ? signal_tostring : connection_tostring,
                 "__tostring", impl.get());
    api.setfield(L, -2, "__tostring");
    push_closure(api, L, signal ? signal_eq : connection_eq, "__eq",
                 impl.get());
    api.setfield(L, -2, "__eq");
    push_string(api, L, "The metatable is locked");
    api.setfield(L, -2, "__metatable");
    api.pushvalue(L, -1);
    api.setfield(L, luau::kRegistryIndex, key.c_str());
    return true;
}

bool push_signal_box(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                     const std::shared_ptr<SignalCore>& core,
                     std::string& error) {
    luau::BoundApi& api = api_of(impl);
    void* memory = nullptr;
    if (api.newuserdatadtor)
        memory = api.newuserdatadtor(L, sizeof(SignalBox),
                                     signal_box_destructor);
    else if (api.newuserdata)
        memory = api.newuserdata(L, sizeof(SignalBox), 0);
    if (!memory) {
        error = "Signal allocation failed";
        return false;
    }
    auto* box = new (memory) SignalBox();
    box->impl = impl;
    box->core = core;
    ensure_metatable(impl, L, kSignalTypeName);
    api.setmetatable(L, -2);
    return true;
}

bool push_connection_box(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                         const std::shared_ptr<ConnectionCore>& core,
                         std::string& error) {
    luau::BoundApi& api = api_of(impl);
    void* memory = nullptr;
    if (api.newuserdatadtor)
        memory = api.newuserdatadtor(L, sizeof(ConnectionBox),
                                     connection_box_destructor);
    else if (api.newuserdata)
        memory = api.newuserdata(L, sizeof(ConnectionBox), 0);
    if (!memory) {
        error = "connection record allocation failed";
        return false;
    }
    auto* box = new (memory) ConnectionBox();
    box->impl = impl;
    box->core = core;
    ensure_metatable(impl, L, kConnectionTypeName);
    api.setmetatable(L, -2);
    return true;
}

SignalBox* signal_box(luau::BoundApi& api, State* L, int index) {
    if (api.type(L, index) != luau::kTypeUserdata || !api.touserdata)
        return nullptr;
    if (!has_metatable(api, L, index, kSignalTypeName)) return nullptr;
    auto* box = static_cast<SignalBox*>(api.touserdata(L, index));
    return box && box->magic == kSignalMagic && box->core ? box : nullptr;
}

ConnectionBox* connection_box(luau::BoundApi& api, State* L, int index) {
    if (api.type(L, index) != luau::kTypeUserdata || !api.touserdata)
        return nullptr;
    if (!has_metatable(api, L, index, kConnectionTypeName)) return nullptr;
    auto* box = static_cast<ConnectionBox*>(api.touserdata(L, index));
    return box && box->magic == kConnectionMagic && box->core ? box : nullptr;
}

std::shared_ptr<Runtime::Impl> impl_from_upvalue(State* L) {
    ToUserdataFn fn = thunk_touserdata().load();
    if (!fn) return nullptr;
    return resolve_impl(fn(L, luau::upvalue_index(1)));
}

std::string name_from_upvalue(State* L) {
    ToLStringFn fn = thunk_tolstring().load();
    if (!fn) return {};
    std::size_t size = 0;
    const char* text = fn(L, luau::upvalue_index(2), &size);
    return text ? std::string(text, size) : std::string();
}

std::string native_key(const NativeSignal& native) {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "%llx:%llx:%llx:%s",
                  static_cast<unsigned long long>(native.container),
                  static_cast<unsigned long long>(native.interface_address),
                  static_cast<unsigned long long>(native.owner),
                  native.name.c_str());
    return buffer;
}

void track_core(const std::shared_ptr<Runtime::Impl>& impl,
                const std::shared_ptr<SignalCore>& core) {
    std::lock_guard lock(impl->mutex);
    std::erase_if(impl->cores,
                  [](const std::weak_ptr<SignalCore>& weak) {
                      return weak.expired();
                  });
    impl->cores.push_back(core);
}

std::shared_ptr<SignalCore> find_or_create_native(
    const std::shared_ptr<Runtime::Impl>& impl, const NativeSignal& native) {
    std::string key = native_key(native);
    {
        std::lock_guard lock(impl->mutex);
        auto it = impl->native_cores.find(key);
        if (it != impl->native_cores.end()) {
            if (auto core = it->second.lock()) {
                if (native.parameter_types_known) {
                    core->native.parameter_types = native.parameter_types;
                    core->native.parameter_types_known = true;
                }
                if (native.replicable_known) {
                    core->native.replicable = native.replicable;
                    core->native.replicable_known = true;
                }
                if (!native.owner_class.empty())
                    core->native.owner_class = native.owner_class;
                if (native.wrapper) core->native.wrapper = native.wrapper;
                return core;
            }
        }
    }
    auto core = std::make_shared<SignalCore>();
    core->native = native;
    {
        std::lock_guard lock(impl->mutex);
        impl->native_cores[key] = core;
    }
    track_core(impl, core);
    return core;
}

std::shared_ptr<SignalCore> create_local(
    const std::shared_ptr<Runtime::Impl>& impl, std::string name) {
    auto core = std::make_shared<SignalCore>();
    core->native.name = std::move(name);
    track_core(impl, core);
    return core;
}

bool resolve_signal(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                    int index, std::shared_ptr<SignalCore>& core,
                    std::string& error) {
    luau::BoundApi& api = api_of(impl);
    int absolute = absolute_index(api, L, index);
    if (SignalBox* box = signal_box(api, L, absolute)) {
        core = box->core;
        return true;
    }
    if (impl->hooks.identify) {
        NativeSignal native;
        if (impl->hooks.identify(L, absolute, native, error)) {
            if (!native.present() && native.name.empty()) {
                error = "the signal userdata carries no wrapper";
                return false;
            }
            core = find_or_create_native(impl, native);
            return true;
        }
        if (error.empty()) error = "RBXScriptSignal expected";
        return false;
    }
    error = "RBXScriptSignal expected";
    return false;
}

bool check_arity(const std::shared_ptr<SignalCore>& core, int nargs,
                 std::string& error) {
    if (core->native.parameter_types.size() > kMaxSignalArguments) {
        error = "the signal declares more parameters than this supports";
        return false;
    }
    if (!core->native.parameter_types_known) return true;
    if (nargs == static_cast<int>(core->native.parameter_types.size()))
        return true;
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer),
                  "this signal takes %zu argument(s), %d given",
                  core->native.parameter_types.size(), nargs);
    error = buffer;
    return false;
}

bool disconnect_connection(const std::shared_ptr<Runtime::Impl>& impl,
                           State* L,
                           const std::shared_ptr<ConnectionCore>& connection,
                           std::string& error, bool call_engine = true) {
    if (!connection->connected) return true;
    auto core = connection->signal.lock();
    if (call_engine && core && core->native.present() &&
        (connection->engine_connected || connection->native_only)) {
        if (!impl->hooks.disconnect) {
            error = "native connection disconnect is unavailable";
            return false;
        }
        NativeConnection native = connection->native;
        if (!impl->hooks.disconnect(L, core->native, native, error)) {
            if (error.empty())
                error = "native connection disconnect fingerprint mismatch";
            return false;
        }
        connection->native = native;
    }
    connection->connected = false;
    connection->enabled = false;
    connection->native.connected = false;
    connection->native.enabled = false;
    if (core) {
        std::lock_guard lock(core->mutex);
        std::erase(core->handlers, connection);
    }
    return true;
}

bool set_connection_enabled(const std::shared_ptr<Runtime::Impl>& impl,
                            State* L,
                            const std::shared_ptr<ConnectionCore>& connection,
                            bool enabled, std::string& error) {
    if (!connection->connected) {
        error = "the connection is disconnected";
        return false;
    }
    auto core = connection->signal.lock();
    if (core && core->native.present() &&
        (connection->engine_connected || connection->native_only)) {
        if (!impl->hooks.set_enabled) {
            error = "the connection invocation is not writable";
            return false;
        }
        NativeConnection native = connection->native;
        if (!impl->hooks.set_enabled(L, core->native, native, enabled, error))
            return false;
        connection->native = native;
    }
    connection->enabled = enabled;
    connection->native.enabled = enabled;
    return true;
}

void report_handler_error(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                          const std::string& message) {
    if (impl->hooks.on_handler_error)
        impl->hooks.on_handler_error(L, message);
}

bool call_local_function(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                         int function_ref, int first_arg, int nargs) {
    luau::BoundApi& api = api_of(impl);
    int base = api.gettop(L);
    push_ref(api, L, function_ref);
    if (api.type(L, -1) != luau::kTypeFunction) {
        api.settop(L, base);
        report_handler_error(impl, L, "the connection has no Luau function");
        return false;
    }
    for (int i = 0; i < nargs; ++i) api.pushvalue(L, first_arg + i);
    int status = api.pcall(L, nargs, 0, 0);
    if (status != luau::kOk) {
        std::string message = check_string(api, L, -1);
        api.settop(L, base);
        report_handler_error(impl, L, message);
        return false;
    }
    api.settop(L, base);
    return true;
}

void resume_waiter(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                   Waiter waiter, int first_arg, int nargs) {
    luau::BoundApi& api = api_of(impl);
    if (!waiter.thread || waiter.thread == L) {
        release_ref(api, L, waiter.thread_ref);
        return;
    }
    if (api.xmove) {
        for (int i = 0; i < nargs; ++i) api.pushvalue(L, first_arg + i);
        api.xmove(L, waiter.thread, nargs);
    }
    if (impl->hooks.resume_waiter)
        impl->hooks.resume_waiter(L, waiter.thread, nargs);
    else if (api.resume)
        api.resume(waiter.thread, L, nargs);
    release_ref(api, L, waiter.thread_ref);
}

int dispatch_local(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                   const std::shared_ptr<SignalCore>& core, int first_arg,
                   int nargs, bool include_engine_connected) {
    std::vector<std::shared_ptr<ConnectionCore>> handlers;
    std::vector<Waiter> waiters;
    {
        std::lock_guard lock(core->mutex);
        handlers = core->handlers;
        waiters = std::move(core->waiters);
        core->waiters.clear();
    }
    int called = 0;
    for (const auto& connection : handlers) {
        if (!connection->connected || !connection->enabled) continue;
        if (connection->engine_connected && !include_engine_connected)
            continue;
        if (connection->once) {
            std::string ignored;
            disconnect_connection(impl, L, connection, ignored);
        }
        if (connection->function_ref >= 0 &&
            call_local_function(impl, L, connection->function_ref, first_arg,
                                nargs))
            ++called;
    }
    for (Waiter waiter : waiters)
        resume_waiter(impl, L, waiter, first_arg, nargs);
    return called;
}

bool enumerate_connections(const std::shared_ptr<Runtime::Impl>& impl,
                           State* L,
                           const std::shared_ptr<SignalCore>& core,
                           std::vector<std::shared_ptr<ConnectionCore>>& out,
                           std::string& error) {
    {
        std::lock_guard lock(core->mutex);
        for (const auto& connection : core->handlers) {
            if (connection->connected) out.push_back(connection);
        }
    }
    if (!core->native.present()) return true;
    if (!impl->hooks.connections) {
        if (!out.empty()) return true;
        error = "the signal connection list is not readable";
        return false;
    }
    std::vector<NativeConnection> native;
    if (!impl->hooks.connections(L, core->native, native, error)) {
        if (error.empty()) error = "the signal connection list is not readable";
        return false;
    }
    if (native.size() > kMaxEnumeratedConnections) {
        error = "signal connection enumeration limit exceeded";
        return false;
    }
    for (const NativeConnection& entry : native) {
        bool local = false;
        for (const auto& connection : out) {
            if (connection->engine_connected && entry.node != 0 &&
                connection->native.node == entry.node) {
                local = true;
                break;
            }
        }
        if (local) continue;
        std::shared_ptr<ConnectionCore> connection;
        {
            std::lock_guard lock(core->mutex);
            for (const auto& cached : core->native_connections) {
                if (entry.node != 0 && cached->native.node == entry.node) {
                    connection = cached;
                    break;
                }
            }
            if (!connection) {
                connection = std::make_shared<ConnectionCore>();
                connection->signal = core;
                connection->native_only = true;
                core->native_connections.push_back(connection);
            }
        }
        if (connection->connected) {
            connection->native = entry;
            connection->connected = entry.connected;
            connection->enabled = entry.enabled;
            connection->foreign = entry.foreign;
            connection->lua = entry.lua;
            connection->once = entry.once;
        }
        if (connection->connected) out.push_back(connection);
        if (out.size() > kMaxEnumeratedConnections) {
            error = "signal connection enumeration limit exceeded";
            return false;
        }
    }
    return true;
}

bool can_replicate(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                   const std::shared_ptr<SignalCore>& core, bool& allowed,
                   std::string& error) {
    allowed = false;
    if (!core->native.present()) return true;
    if (impl->hooks.can_replicate)
        return impl->hooks.can_replicate(L, core->native, allowed, error);
    if (core->native.replicable_known) allowed = core->native.replicable;
    return true;
}

int connect_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                 const std::shared_ptr<SignalCore>& core, bool once) {
    luau::BoundApi& api = api_of(impl);
    if (core->destroyed) return fail(impl, L, "the signal is destroyed");
    if (api.type(L, 2) != luau::kTypeFunction)
        return fail(impl, L, "signal callback must be a function");
    {
        std::lock_guard lock(core->mutex);
        if (core->handlers.size() >= kMaxHandlersPerSignal)
            return fail(impl, L, "Signal listener limit");
    }
    auto connection = std::make_shared<ConnectionCore>();
    connection->signal = core;
    connection->once = once;
    connection->function_ref = registry_ref(api, L, 2);
    if (connection->function_ref < 0)
        return fail(impl, L, "signal callback could not be kept");
    if (api.pushthread) {
        api.pushthread(L);
        connection->thread_ref = api.ref ? api.ref(L, -1) : -1;
    }
    if (core->native.present() && impl->hooks.connect) {
        NativeConnection native;
        std::string error;
        if (!impl->hooks.connect(L, core->native, 2, once, native, error)) {
            release_ref(api, L, connection->function_ref);
            release_ref(api, L, connection->thread_ref);
            return fail(impl, L,
                        error.empty() ? "signal callback could not be kept"
                                      : error);
        }
        connection->native = native;
        connection->engine_connected = true;
        connection->foreign = native.foreign;
        connection->lua = true;
    }
    {
        std::lock_guard lock(core->mutex);
        core->handlers.push_back(connection);
    }
    std::string error;
    if (!push_connection_box(impl, L, connection, error))
        return fail(impl, L, error);
    return 1;
}

int wait_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L,
              const std::shared_ptr<SignalCore>& core) {
    luau::BoundApi& api = api_of(impl);
    if (core->destroyed) return fail(impl, L, "the signal is destroyed");
    if (!api.yield || (api.isyieldable && !api.isyieldable(L)))
        return fail(impl, L, "Signal:Wait cannot yield here");
    Waiter waiter;
    waiter.thread = L;
    if (api.type(L, 2) == luau::kTypeNumber && api.tonumberx) {
        int is_number = 0;
        double timeout = api.tonumberx(L, 2, &is_number);
        if (is_number && timeout > 0) {
            waiter.deadline =
                std::chrono::steady_clock::now() +
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(timeout));
        }
    }
    if (api.pushthread) {
        api.pushthread(L);
        waiter.thread_ref = api.ref ? api.ref(L, -1) : -1;
    }
    if (waiter.thread_ref < 0)
        return fail(impl, L, "signal waiter could not be kept");
    {
        std::lock_guard lock(core->mutex);
        if (core->waiters.size() >= kMaxWaitersPerSignal) {
            release_ref(api, L, waiter.thread_ref);
            return fail(impl, L, "Signal waiter limit");
        }
        core->waiters.push_back(waiter);
    }
    return api.yield(L, 0);
}

int fire_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L,
              const std::shared_ptr<SignalCore>& core, int first_arg,
              int nargs) {
    std::string error;
    if (!check_arity(core, nargs, error)) return fail(impl, L, error);
    if (core->native.present() && impl->hooks.raise) {
        if (!impl->hooks.raise(L, core->native, first_arg, nargs, error))
            return fail(impl, L,
                        error.empty() ? "the engine refused to raise the signal"
                                      : error);
        dispatch_local(impl, L, core, first_arg, nargs, false);
        return 0;
    }
    bool has_local = false;
    {
        std::lock_guard lock(core->mutex);
        has_local = !core->handlers.empty() || !core->waiters.empty();
    }
    if (core->native.present() && !has_local)
        return fail(impl, L, "the signal raise entry is not executable");
    dispatch_local(impl, L, core, first_arg, nargs, true);
    return 0;
}

int disconnect_all_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                        const std::shared_ptr<SignalCore>& core,
                        bool destroy) {
    std::vector<std::shared_ptr<ConnectionCore>> handlers;
    std::vector<Waiter> waiters;
    {
        std::lock_guard lock(core->mutex);
        handlers = core->handlers;
        if (destroy) {
            waiters = std::move(core->waiters);
            core->waiters.clear();
            core->destroyed = true;
        }
    }
    std::string first_error;
    for (const auto& connection : handlers) {
        std::string error;
        if (!disconnect_connection(impl, L, connection, error) &&
            first_error.empty())
            first_error = error;
    }
    for (Waiter waiter : waiters) resume_waiter(impl, L, waiter, 0, 0);
    if (!first_error.empty()) return fail(impl, L, first_error);
    return 0;
}

int signal_method(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                  const std::string& name) {
    luau::BoundApi& api = api_of(impl);
    SignalBox* box = signal_box(api, L, 1);
    if (!box) return fail(impl, L, "RBXScriptSignal expected");
    auto core = box->core;
    if (name == "Connect" || name == "connect")
        return connect_impl(impl, L, core, false);
    if (name == "Once" || name == "once")
        return connect_impl(impl, L, core, true);
    if (name == "Wait" || name == "wait") return wait_impl(impl, L, core);
    if (name == "Fire" || name == "fire")
        return fire_impl(impl, L, core, 2, api.gettop(L) - 1);
    if (name == "DisconnectAll" || name == "disconnectAll")
        return disconnect_all_impl(impl, L, core, false);
    if (name == "Destroy" || name == "destroy")
        return disconnect_all_impl(impl, L, core, true);
    return fail(impl, L, name + " is not a valid member of RBXScriptSignal");
}

int connection_fire(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                    const std::shared_ptr<ConnectionCore>& connection,
                    bool defer) {
    luau::BoundApi& api = api_of(impl);
    if (!connection->connected)
        return fail(impl, L, "the connection is disconnected");
    int nargs = api.gettop(L) - 1;
    if (defer) {
        DeferredCall call;
        call.connection = connection;
        for (int i = 0; i < nargs; ++i)
            call.argument_refs.push_back(registry_ref(api, L, 2 + i));
        std::lock_guard lock(impl->mutex);
        impl->deferred.push_back(std::move(call));
        return 0;
    }
    if (connection->function_ref >= 0) {
        if (connection->once) {
            std::string ignored;
            disconnect_connection(impl, L, connection, ignored);
        }
        call_local_function(impl, L, connection->function_ref, 2, nargs);
        return 0;
    }
    auto core = connection->signal.lock();
    if (core && impl->hooks.call_connection) {
        std::string error;
        if (!impl->hooks.call_connection(L, core->native, connection->native,
                                         2, nargs, false, error))
            return fail(impl, L,
                        error.empty() ? "the connection has no Luau function"
                                      : error);
        return 0;
    }
    return fail(impl, L, "the connection has no Luau function");
}

int connection_method(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                      const std::string& name) {
    luau::BoundApi& api = api_of(impl);
    ConnectionBox* box = connection_box(api, L, 1);
    if (!box) return fail(impl, L, "not a connection object");
    auto connection = box->core;
    std::string error;
    if (name == "Disconnect" || name == "disconnect") {
        if (!disconnect_connection(impl, L, connection, error))
            return fail(impl, L, error);
        return 0;
    }
    if (name == "Enable" || name == "enable") {
        if (!set_connection_enabled(impl, L, connection, true, error))
            return fail(impl, L, error);
        return 0;
    }
    if (name == "Disable" || name == "disable") {
        if (!set_connection_enabled(impl, L, connection, false, error))
            return fail(impl, L, error);
        return 0;
    }
    if (name == "Fire" || name == "fire")
        return connection_fire(impl, L, connection, false);
    if (name == "Defer" || name == "defer")
        return connection_fire(impl, L, connection, true);
    return fail(impl, L,
                name + " is not a valid member of RBXScriptConnection");
}

bool is_signal_method(const std::string& name) {
    return name == "Connect" || name == "connect" || name == "Once" ||
           name == "once" || name == "Wait" || name == "wait" ||
           name == "Fire" || name == "fire" || name == "DisconnectAll" ||
           name == "disconnectAll" || name == "Destroy" || name == "destroy";
}

bool is_connection_method(const std::string& name) {
    return name == "Disconnect" || name == "disconnect" || name == "Enable" ||
           name == "enable" || name == "Disable" || name == "disable" ||
           name == "Fire" || name == "fire" || name == "Defer" ||
           name == "defer";
}

int signal_index(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    SignalBox* box = signal_box(api, L, 1);
    if (!box) return fail(impl, L, "RBXScriptSignal expected");
    std::string key = check_string(api, L, 2);
    if (is_signal_method(key)) {
        push_closure(api, L, signal_method_thunk, key.c_str(), impl.get(),
                     key.c_str());
        return 1;
    }
    return fail(impl, L, key + " is not a valid member of RBXScriptSignal");
}

int signal_newindex(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    std::string key = check_string(api, L, 2);
    return fail(impl, L, key + " is not a valid member of RBXScriptSignal");
}

int signal_tostring(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    SignalBox* box = signal_box(api, L, 1);
    std::string text = "Signal";
    if (box && !box->core->native.name.empty()) {
        text += " ";
        text += box->core->native.name;
    }
    push_string(api, L, text);
    return 1;
}

int signal_eq(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    SignalBox* left = signal_box(api, L, 1);
    SignalBox* right = signal_box(api, L, 2);
    api.pushboolean(L, left && right && left->core == right->core ? 1 : 0);
    return 1;
}

int connection_index(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    ConnectionBox* box = connection_box(api, L, 1);
    if (!box) return fail(impl, L, "not a connection object");
    auto connection = box->core;
    std::string key = check_string(api, L, 2);
    if (key == "Connected") {
        api.pushboolean(L, connection->connected ? 1 : 0);
        return 1;
    }
    if (key == "Enabled") {
        api.pushboolean(L, connection->enabled ? 1 : 0);
        return 1;
    }
    if (key == "ForeignState") {
        api.pushboolean(L, connection->foreign ? 1 : 0);
        return 1;
    }
    if (key == "LuaConnection") {
        api.pushboolean(L, connection->lua ? 1 : 0);
        return 1;
    }
    if (key == "Function") {
        if (connection->function_ref >= 0) {
            push_ref(api, L, connection->function_ref);
            return 1;
        }
        if (impl->hooks.push_function) {
            std::string error;
            if (impl->hooks.push_function(L, connection->native, error))
                return 1;
            if (!error.empty()) return fail(impl, L, error);
        }
        api.pushnil(L);
        return 1;
    }
    if (key == "Thread") {
        if (connection->thread_ref >= 0) {
            push_ref(api, L, connection->thread_ref);
            return 1;
        }
        if (impl->hooks.push_thread) {
            std::string error;
            if (impl->hooks.push_thread(L, connection->native, error))
                return 1;
            if (!error.empty()) return fail(impl, L, error);
        }
        api.pushnil(L);
        return 1;
    }
    if (is_connection_method(key)) {
        push_closure(api, L, connection_method_thunk, key.c_str(), impl.get(),
                     key.c_str());
        return 1;
    }
    return fail(impl, L,
                key + " is not a valid member of RBXScriptConnection");
}

int connection_newindex(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    ConnectionBox* box = connection_box(api, L, 1);
    if (!box) return fail(impl, L, "not a connection object");
    std::string key = check_string(api, L, 2);
    std::string error;
    if (key == "Enabled") {
        bool enabled = api.toboolean && api.toboolean(L, 3) != 0;
        if (!set_connection_enabled(impl, L, box->core, enabled, error))
            return fail(impl, L, error);
        return 0;
    }
    if (key == "Connected") {
        bool connected = api.toboolean && api.toboolean(L, 3) != 0;
        if (connected)
            return fail(impl, L, "Connected is read-only");
        if (!disconnect_connection(impl, L, box->core, error))
            return fail(impl, L, error);
        return 0;
    }
    return fail(impl, L,
                key + " is not a valid member of RBXScriptConnection");
}

int connection_tostring(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    push_string(api_of(impl), L, "Connection");
    return 1;
}

int connection_eq(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    luau::BoundApi& api = api_of(impl);
    ConnectionBox* left = connection_box(api, L, 1);
    ConnectionBox* right = connection_box(api, L, 2);
    bool same = left && right && left->core == right->core;
    if (!same && left && right && left->core->native.node != 0)
        same = left->core->native.node == right->core->native.node;
    api.pushboolean(L, same ? 1 : 0);
    return 1;
}

int signal_method_thunk(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    return signal_method(impl, L, name_from_upvalue(L));
}

int connection_method_thunk(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    return connection_method(impl, L, name_from_upvalue(L));
}

int lua_signal_new_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L) {
    luau::BoundApi& api = api_of(impl);
    std::string name;
    if (api.type(L, 1) == luau::kTypeString) name = check_string(api, L, 1);
    auto core = create_local(impl, std::move(name));
    std::string error;
    if (!push_signal_box(impl, L, core, error)) return fail(impl, L, error);
    return 1;
}

int lua_firesignal_impl(const std::shared_ptr<Runtime::Impl>& impl, State* L) {
    luau::BoundApi& api = api_of(impl);
    if (api.checkstack && !api.checkstack(L, 8))
        return fail(impl, L, "firesignal stack unavailable");
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    return fire_impl(impl, L, core, 2, api.gettop(L) - 1);
}

int lua_getconnections_impl(const std::shared_ptr<Runtime::Impl>& impl,
                            State* L) {
    luau::BoundApi& api = api_of(impl);
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    std::vector<std::shared_ptr<ConnectionCore>> connections;
    if (!enumerate_connections(impl, L, core, connections, error))
        return fail(impl, L, error);
    if (api.checkstack &&
        !api.checkstack(L, static_cast<int>(connections.size()) + 4))
        return fail(impl, L, "getconnections stack space unavailable");
    api.createtable(L, static_cast<int>(connections.size()), 0);
    int table = api.gettop(L);
    for (std::size_t i = 0; i < connections.size(); ++i) {
        if (!push_connection_box(impl, L, connections[i], error)) {
            api.settop(L, table - 1);
            return fail(impl, L, error);
        }
        api.rawseti(L, table, static_cast<int>(i + 1));
    }
    return 1;
}

int lua_getconnection_impl(const std::shared_ptr<Runtime::Impl>& impl,
                           State* L) {
    luau::BoundApi& api = api_of(impl);
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    int wanted = 1;
    if (api.type(L, 2) == luau::kTypeNumber && api.tointegerx) {
        int is_number = 0;
        wanted = api.tointegerx(L, 2, &is_number);
        if (!is_number || wanted < 1)
            return fail(impl, L, "connection index out of range");
    }
    std::vector<std::shared_ptr<ConnectionCore>> connections;
    if (!enumerate_connections(impl, L, core, connections, error))
        return fail(impl, L, error);
    if (wanted > static_cast<int>(connections.size())) {
        api.pushnil(L);
        return 1;
    }
    if (!push_connection_box(impl, L, connections[wanted - 1], error))
        return fail(impl, L, error);
    return 1;
}

int lua_replicatesignal_impl(const std::shared_ptr<Runtime::Impl>& impl,
                             State* L) {
    luau::BoundApi& api = api_of(impl);
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    if (!check_arity(core, api.gettop(L) - 1, error))
        return fail(impl, L, error);
    bool allowed = false;
    if (!can_replicate(impl, L, core, allowed, error))
        return fail(impl, L, error);
    if (!allowed)
        return fail(impl, L, "the engine does not replicate this signal");
    if (!impl->hooks.replicate)
        return fail(impl, L,
                    "replicatesignal is not available in this build: engine "
                    "replication entry is not bound");
    if (!impl->hooks.replicate(L, core->native, 2, api.gettop(L) - 1, error))
        return fail(impl, L,
                    error.empty() ? "the engine does not replicate this signal"
                                  : error);
    return 0;
}

int lua_cansignalreplicate_impl(const std::shared_ptr<Runtime::Impl>& impl,
                                State* L) {
    luau::BoundApi& api = api_of(impl);
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    bool allowed = false;
    if (!can_replicate(impl, L, core, allowed, error))
        return fail(impl, L, error);
    api.pushboolean(L, allowed ? 1 : 0);
    return 1;
}

void push_parameter_table(const std::shared_ptr<Runtime::Impl>& impl, State* L,
                          const std::shared_ptr<SignalCore>& core) {
    luau::BoundApi& api = api_of(impl);
    api.createtable(L, static_cast<int>(core->native.parameter_types.size()),
                    0);
    int table = api.gettop(L);
    for (std::size_t i = 0; i < core->native.parameter_types.size(); ++i) {
        push_string(api, L, core->native.parameter_types[i]);
        api.rawseti(L, table, static_cast<int>(i + 1));
    }
}

int lua_getsignalarguments_impl(const std::shared_ptr<Runtime::Impl>& impl,
                                State* L) {
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    push_parameter_table(impl, L, core);
    return 1;
}

int lua_getsignalargumentsinfo_impl(const std::shared_ptr<Runtime::Impl>& impl,
                                    State* L) {
    luau::BoundApi& api = api_of(impl);
    std::shared_ptr<SignalCore> core;
    std::string error;
    if (!resolve_signal(impl, L, 1, core, error)) return fail(impl, L, error);
    bool allowed = false;
    can_replicate(impl, L, core, allowed, error);
    api.createtable(L, 0, 5);
    int table = api.gettop(L);
    push_string(api, L, core->native.name);
    api.setfield(L, table, "Name");
    push_string(api, L, core->native.owner_class);
    api.setfield(L, table, "OwnerClass");
    api.pushboolean(L, allowed ? 1 : 0);
    api.setfield(L, table, "CanReplicate");
    push_parameter_table(impl, L, core);
    api.setfield(L, table, "Arguments");
    push_parameter_table(impl, L, core);
    api.setfield(L, table, "ParameterTypes");
    return 1;
}

int lua_getsignalwhitelist_impl(const std::shared_ptr<Runtime::Impl>& impl,
                                State* L) {
    luau::BoundApi& api = api_of(impl);
    std::vector<std::string> names;
    if (impl->hooks.signal_whitelist) {
        std::string error;
        if (!impl->hooks.signal_whitelist(L, names, error))
            return fail(impl, L, error);
    }
    api.createtable(L, static_cast<int>(names.size()), 0);
    int table = api.gettop(L);
    for (std::size_t i = 0; i < names.size(); ++i) {
        push_string(api, L, names[i]);
        api.rawseti(L, table, static_cast<int>(i + 1));
    }
    return 1;
}

int global_thunk(State* L) {
    auto impl = impl_from_upvalue(L);
    if (!impl) return 0;
    std::string name = name_from_upvalue(L);
    if (name == "firesignal" || name == "fire_signal")
        return lua_firesignal_impl(impl, L);
    if (name == "getconnections" || name == "get_signal_cons")
        return lua_getconnections_impl(impl, L);
    if (name == "getconnection" || name == "get_connection")
        return lua_getconnection_impl(impl, L);
    if (name == "replicatesignal" || name == "replicate_signal")
        return lua_replicatesignal_impl(impl, L);
    if (name == "cansignalreplicate" || name == "can_signal_replicate")
        return lua_cansignalreplicate_impl(impl, L);
    if (name == "getsignalarguments" || name == "get_signal_arguments")
        return lua_getsignalarguments_impl(impl, L);
    if (name == "getsignalargumentsinfo" ||
        name == "get_signal_arguments_info")
        return lua_getsignalargumentsinfo_impl(impl, L);
    if (name == "getsignalwhitelist" || name == "get_signal_whitelist")
        return lua_getsignalwhitelist_impl(impl, L);
    if (name == "Signal.new") return lua_signal_new_impl(impl, L);
    return fail(impl, L, name + " is not available in this build");
}

bool api_ready(luau::BoundApi& api, std::string& error) {
    bool ready = api.gettop && api.settop && api.pushvalue && api.type &&
                 api.tolstring && api.toboolean && api.pushnil &&
                 api.pushboolean && api.pushlstring &&
                 api.pushlightuserdata && api.pushcclosurek &&
                 api.newuserdatadtor && api.touserdata && api.getfield &&
                 api.createtable && api.setfield && api.rawseti &&
                 api.rawgeti && api.setmetatable && api.getmetatable &&
                 api.rawequal && api.pcall && api.raise && api.ref &&
                 api.unref && api.pushthread && api.yield && api.resume &&
                 api.xmove;
    if (!ready) error = "signals runtime: Luau stack API is not bound";
    return ready;
}

}

Runtime::Runtime(luau::BoundApi& api)
    : api_(api), impl_(std::make_shared<Impl>(api)) {
    note_thunk_api(api);
    register_impl(impl_);
}

Runtime::~Runtime() { unregister_impl(impl_.get()); }

void Runtime::set_engine_hooks(EngineHooks hooks) {
    impl_->hooks = std::move(hooks);
}

const EngineHooks& Runtime::engine_hooks() const { return impl_->hooks; }

bool Runtime::install(State* L, std::string& error) {
    if (!api_ready(api_, error)) return false;
    note_thunk_api(api_);
    ensure_metatable(impl_, L, kSignalTypeName);
    api_.settop(L, -2);
    ensure_metatable(impl_, L, kConnectionTypeName);
    api_.settop(L, -2);
    return register_globals(L, true, error);
}

bool Runtime::register_globals(State* L, bool aliases, std::string& error) {
    if (!api_ready(api_, error)) return false;
    note_thunk_api(api_);
    static const char* names[] = {
        "firesignal",          "getconnections",     "getconnection",
        "replicatesignal",     "cansignalreplicate", "getsignalarguments",
        "getsignalargumentsinfo", "getsignalwhitelist",
    };
    for (const char* name : names) {
        push_closure(api_, L, global_thunk, name, impl_.get(), name);
        api_.setfield(L, luau::kGlobalsIndex, name);
    }
    if (aliases) {
        static const char* alias_names[] = {
            "fire_signal",        "get_signal_cons",   "get_connection",
            "replicate_signal",   "can_signal_replicate",
            "get_signal_arguments", "get_signal_arguments_info",
            "get_signal_whitelist",
        };
        for (const char* name : alias_names) {
            push_closure(api_, L, global_thunk, name, impl_.get(), name);
            api_.setfield(L, luau::kGlobalsIndex, name);
        }
    }
    api_.createtable(L, 0, 1);
    push_closure(api_, L, global_thunk, "new", impl_.get(), "Signal.new");
    api_.setfield(L, -2, "new");
    api_.setfield(L, luau::kGlobalsIndex, "Signal");
    error.clear();
    return true;
}

void Runtime::shutdown(State* L) {
    std::vector<std::shared_ptr<SignalCore>> cores;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& weak : impl_->cores) {
            if (auto core = weak.lock()) cores.push_back(core);
        }
        impl_->cores.clear();
        impl_->native_cores.clear();
    }
    std::deque<DeferredCall> deferred;
    {
        std::lock_guard lock(impl_->mutex);
        deferred = std::move(impl_->deferred);
        impl_->deferred.clear();
    }
    for (auto& call : deferred) {
        for (int& ref : call.argument_refs) release_ref(api_, L, ref);
    }
    for (const auto& core : cores) {
        std::vector<std::shared_ptr<ConnectionCore>> connections;
        std::vector<Waiter> waiters;
        {
            std::lock_guard lock(core->mutex);
            connections = core->handlers;
            connections.insert(connections.end(),
                               core->native_connections.begin(),
                               core->native_connections.end());
            core->handlers.clear();
            core->native_connections.clear();
            waiters = std::move(core->waiters);
            core->waiters.clear();
            core->destroyed = true;
        }
        for (const auto& connection : connections) {
            connection->connected = false;
            connection->enabled = false;
            release_ref(api_, L, connection->function_ref);
            release_ref(api_, L, connection->thread_ref);
        }
        for (Waiter waiter : waiters) release_ref(api_, L, waiter.thread_ref);
    }
    impl_->hooks = EngineHooks{};
}

bool Runtime::push_local_signal(State* L, std::string name,
                                std::string& error) {
    if (!api_ready(api_, error)) return false;
    auto core = create_local(impl_, std::move(name));
    return push_signal_box(impl_, L, core, error);
}

bool Runtime::push_native_signal(State* L, NativeSignal native,
                                 std::string& error) {
    if (!api_ready(api_, error)) return false;
    if (!native.present() && native.name.empty()) {
        error = "the signal userdata carries no wrapper";
        return false;
    }
    auto core = find_or_create_native(impl_, native);
    return push_signal_box(impl_, L, core, error);
}

bool Runtime::wrap_signal(State* L, int index, std::string& error) {
    if (!api_ready(api_, error)) return false;
    std::shared_ptr<SignalCore> core;
    if (!resolve_signal(impl_, L, index, core, error)) return false;
    return push_signal_box(impl_, L, core, error);
}

bool Runtime::is_signal(State* L, int index) {
    return api_.type && signal_box(api_, L, index) != nullptr;
}

bool Runtime::is_connection(State* L, int index) {
    return api_.type && connection_box(api_, L, index) != nullptr;
}

int Runtime::dispatch_native(State* L, const NativeSignal& native,
                             int first_arg, int nargs, std::string& error) {
    if (!api_ready(api_, error)) return -1;
    auto core = find_or_create_native(impl_, native);
    if (!check_arity(core, nargs, error)) return -1;
    return dispatch_local(impl_, L, core, first_arg, nargs, false);
}

int Runtime::drain_deferred(State* L, std::size_t budget) {
    int drained = 0;
    while (static_cast<std::size_t>(drained) < budget) {
        DeferredCall call;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->deferred.empty()) break;
            call = std::move(impl_->deferred.front());
            impl_->deferred.pop_front();
        }
        const auto& connection = call.connection;
        if (connection && connection->connected && connection->enabled) {
            int base = api_.gettop(L);
            for (int ref : call.argument_refs) push_ref(api_, L, ref);
            int nargs = static_cast<int>(call.argument_refs.size());
            if (connection->function_ref >= 0) {
                if (connection->once) {
                    std::string ignored;
                    disconnect_connection(impl_, L, connection, ignored);
                }
                call_local_function(impl_, L, connection->function_ref,
                                    base + 1, nargs);
            } else if (auto core = connection->signal.lock();
                       core && impl_->hooks.call_connection) {
                std::string error;
                if (!impl_->hooks.call_connection(
                        L, core->native, connection->native, base + 1, nargs,
                        true, error))
                    report_handler_error(impl_, L, error);
            } else {
                report_handler_error(impl_, L,
                                     "the connection has no Luau function");
            }
            api_.settop(L, base);
            ++drained;
        }
        for (int& ref : call.argument_refs) release_ref(api_, L, ref);
    }
    return drained;
}

int Runtime::poll_waiters(State* L) {
    std::vector<std::shared_ptr<SignalCore>> cores;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& weak : impl_->cores) {
            if (auto core = weak.lock()) cores.push_back(core);
        }
    }
    auto now = std::chrono::steady_clock::now();
    int resumed = 0;
    for (const auto& core : cores) {
        std::vector<Waiter> expired;
        {
            std::lock_guard lock(core->mutex);
            std::erase_if(core->waiters, [&](const Waiter& waiter) {
                if (waiter.deadline && *waiter.deadline <= now) {
                    expired.push_back(waiter);
                    return true;
                }
                return false;
            });
        }
        for (Waiter waiter : expired) {
            int base = api_.gettop(L);
            api_.pushnil(L);
            resume_waiter(impl_, L, waiter, base + 1, 1);
            api_.settop(L, base);
            ++resumed;
        }
    }
    return resumed;
}

std::size_t Runtime::deferred_count() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->deferred.size();
}

std::size_t Runtime::waiter_count() const {
    std::size_t total = 0;
    std::vector<std::shared_ptr<SignalCore>> cores;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& weak : impl_->cores) {
            if (auto core = weak.lock()) cores.push_back(core);
        }
    }
    for (const auto& core : cores) {
        std::lock_guard lock(core->mutex);
        total += core->waiters.size();
    }
    return total;
}

int Runtime::lua_signal_new(State* L) { return lua_signal_new_impl(impl_, L); }
int Runtime::lua_firesignal(State* L) { return lua_firesignal_impl(impl_, L); }
int Runtime::lua_getconnections(State* L) {
    return lua_getconnections_impl(impl_, L);
}
int Runtime::lua_getconnection(State* L) {
    return lua_getconnection_impl(impl_, L);
}
int Runtime::lua_replicatesignal(State* L) {
    return lua_replicatesignal_impl(impl_, L);
}
int Runtime::lua_cansignalreplicate(State* L) {
    return lua_cansignalreplicate_impl(impl_, L);
}
int Runtime::lua_getsignalarguments(State* L) {
    return lua_getsignalarguments_impl(impl_, L);
}
int Runtime::lua_getsignalargumentsinfo(State* L) {
    return lua_getsignalargumentsinfo_impl(impl_, L);
}
int Runtime::lua_getsignalwhitelist(State* L) {
    return lua_getsignalwhitelist_impl(impl_, L);
}

}
