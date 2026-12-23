#pragma once

#include "luau_runtime.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace r744::signals {

inline constexpr std::size_t kMaxHandlersPerSignal = 4096;
inline constexpr std::size_t kMaxWaitersPerSignal = 1024;
inline constexpr std::size_t kMaxEnumeratedConnections = 8192;
inline constexpr std::size_t kMaxSignalArguments = 64;
inline constexpr char kSignalTypeName[] = "RBXScriptSignal";
inline constexpr char kConnectionTypeName[] = "RBXScriptConnection";

struct NativeSignal {
    uintptr_t wrapper = 0;
    uintptr_t owner = 0;
    uintptr_t interface_address = 0;
    uintptr_t container = 0;
    std::string name;
    std::string owner_class;
    std::vector<std::string> parameter_types;
    bool parameter_types_known = false;
    bool replicable_known = false;
    bool replicable = false;

    bool present() const {
        return wrapper != 0 || owner != 0 || interface_address != 0 ||
               container != 0;
    }
};

struct NativeConnection {
    uintptr_t node = 0;
    uintptr_t invocation = 0;
    bool connected = true;
    bool enabled = true;
    bool foreign = false;
    bool lua = false;
    bool once = false;
};

struct EngineHooks {
    std::function<bool(State*, int, NativeSignal&, std::string&)> identify;
    std::function<bool(State*, const NativeSignal&, int, int, std::string&)>
        raise;
    std::function<bool(State*, const NativeSignal&, int, int, std::string&)>
        replicate;
    std::function<bool(State*, const NativeSignal&, bool&, std::string&)>
        can_replicate;
    std::function<bool(State*, const NativeSignal&,
                       std::vector<NativeConnection>&, std::string&)>
        connections;
    std::function<bool(State*, const NativeSignal&, int, bool,
                       NativeConnection&, std::string&)>
        connect;
    std::function<bool(State*, const NativeSignal&, NativeConnection&,
                       std::string&)>
        disconnect;
    std::function<bool(State*, const NativeSignal&, NativeConnection&, bool,
                       std::string&)>
        set_enabled;
    std::function<bool(State*, const NativeSignal&, const NativeConnection&,
                       int, int, bool, std::string&)>
        call_connection;
    std::function<bool(State*, const NativeConnection&, std::string&)>
        push_function;
    std::function<bool(State*, const NativeConnection&, std::string&)>
        push_thread;
    std::function<bool(State*, std::vector<std::string>&, std::string&)>
        signal_whitelist;
    std::function<void(State*, State*, int)> resume_waiter;
    std::function<void(State*, const std::string&)> on_handler_error;
};

class Runtime {
public:
    struct Impl;

    explicit Runtime(luau::BoundApi& api);
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    luau::BoundApi& api() { return api_; }
    void set_engine_hooks(EngineHooks hooks);
    const EngineHooks& engine_hooks() const;

    bool install(State* L, std::string& error);
    bool register_globals(State* L, bool aliases, std::string& error);
    void shutdown(State* L);

    bool push_local_signal(State* L, std::string name, std::string& error);
    bool push_native_signal(State* L, NativeSignal native, std::string& error);
    bool wrap_signal(State* L, int index, std::string& error);
    bool is_signal(State* L, int index);
    bool is_connection(State* L, int index);

    int dispatch_native(State* L, const NativeSignal& native, int first_arg,
                        int nargs, std::string& error);
    int drain_deferred(State* L, std::size_t budget = 256);
    int poll_waiters(State* L);
    std::size_t deferred_count() const;
    std::size_t waiter_count() const;

    int lua_signal_new(State* L);
    int lua_firesignal(State* L);
    int lua_getconnections(State* L);
    int lua_getconnection(State* L);
    int lua_replicatesignal(State* L);
    int lua_cansignalreplicate(State* L);
    int lua_getsignalarguments(State* L);
    int lua_getsignalargumentsinfo(State* L);
    int lua_getsignalwhitelist(State* L);

private:
    luau::BoundApi& api_;
    std::shared_ptr<Impl> impl_;
};

}
