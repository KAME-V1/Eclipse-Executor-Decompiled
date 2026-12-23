#include "actors_runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace r744::actors_runtime {
namespace {

constexpr uint64_t kUserdataMagic = 0x65636c6970736531ULL;

enum class UserdataKind {
    ActorProxy,
    ThreadHandle,
    StateHandle,
    ScriptProxy,
    CommChannel,
    Connection,
};

struct Userdata {
    uint64_t magic = kUserdataMagic;
    UserdataKind kind = UserdataKind::ActorProxy;
    uint64_t id = 0;
    uint64_t actor_id = 0;
    std::string name;
    std::shared_ptr<void> data;
};

void userdata_destructor(State*, void* ptr) {
    static_cast<Userdata*>(ptr)->~Userdata();
}

struct Job {
    uint64_t ticket = 0;
    uint64_t actor_id = 0;
    std::string source;
    std::string chunkname = "=Eclipse";
    std::vector<MarshalValue> args;
    bool sync = false;
    bool cancelled = false;
    JobStage stage = JobStage::Queued;
    Cause cause = Cause::None;
    std::string error;
    std::vector<MarshalValue> results;
    State* caller_heap = nullptr;
    State* caller_thread = nullptr;
    int caller_ref = -1;
    bool caller_yielded = false;
    State* child = nullptr;
    State* child_heap = nullptr;
    int child_ref = -1;
    uint64_t generation = 0;
    std::chrono::steady_clock::time_point wake{};
    std::chrono::steady_clock::time_point submitted{};
};

struct Actor {
    ActorInfo info;
    std::deque<std::shared_ptr<Job>> queue;
    std::vector<std::shared_ptr<Job>> yielded;
    std::vector<ScriptInfo> scripts;
    std::vector<ScriptInfo> modules;
    MarshalValue env_snapshot;
    bool has_env_snapshot = false;
    std::unordered_map<State*, int> env_refs;
    bool own_state = false;
    bool worker_started = false;
    bool worker_running = false;
    bool state_destroyed = false;
    bool stopping = false;
};

struct Handler {
    uint64_t id = 0;
    uint32_t channel_id = 0;
    State* heap = nullptr;
    int ref = -1;
    bool once = false;
    bool enabled = true;
};

struct Waiter {
    uint32_t channel_id = 0;
    State* heap = nullptr;
    State* thread = nullptr;
    int ref = -1;
};

struct Channel {
    uint32_t id = 0;
    std::string name;
    std::vector<std::shared_ptr<Handler>> handlers;
    std::vector<Waiter> waiters;
};

struct Delivery {
    enum class Kind { Reply, ChannelEvent, ChannelWait, HandlerCleanup };
    Kind kind = Kind::Reply;
    State* heap = nullptr;
    State* thread = nullptr;
    int thread_ref = -1;
    std::shared_ptr<Job> job;
    uint32_t channel_id = 0;
    std::vector<MarshalValue> args;
    std::vector<std::shared_ptr<Handler>> handlers;
};

}

struct detail::RuntimeImpl {
    luau::BoundApi* api = nullptr;
    luau::Runtime* luau_runtime = nullptr;
    HostHooks hooks;
    Config config;
    State* main_state = nullptr;

    mutable std::mutex mutex;
    std::condition_variable changed;
    std::unordered_map<uint64_t, std::shared_ptr<Actor>> actors;
    std::vector<uint64_t> actor_order;
    std::unordered_map<State*, uint64_t> thread_actor;
    std::unordered_map<State*, uint64_t> heap_actor;
    std::unordered_map<uint32_t, std::shared_ptr<Channel>> channels;
    std::unordered_map<std::string, uint32_t> channel_names;
    std::deque<Delivery> deliveries;
    std::deque<JobInfo> history;
    std::unordered_map<uint64_t, std::shared_ptr<Job>> live_jobs;
    std::atomic<uint64_t> next_ticket{1};
    std::atomic<uint64_t> next_actor_id{1};
    std::atomic<uint64_t> next_handler_id{1};
    uint32_t next_channel_id = 1;
    bool stopping = false;
    uint64_t generation = 1;
    int last_host_result = 0;

    luau::BoundApi& bound() const { return *api; }
    bool ready() const { return api != nullptr && api->stack_ready(); }

    void log(const std::string& message) const {
        if (hooks.log) hooks.log(message);
    }
};

namespace {

using Impl = detail::RuntimeImpl;

struct ActiveImpl {
    std::mutex mutex;
    std::shared_ptr<Impl> impl;
};

ActiveImpl& active_impl_holder() {
    static ActiveImpl holder;
    return holder;
}

std::shared_ptr<Impl> active_impl() {
    ActiveImpl& holder = active_impl_holder();
    std::lock_guard lock(holder.mutex);
    return holder.impl;
}

void set_active_impl(std::shared_ptr<Impl> impl) {
    ActiveImpl& holder = active_impl_holder();
    std::lock_guard lock(holder.mutex);
    holder.impl = std::move(impl);
}

std::string capped_name(const Impl& impl, std::string name) {
    if (name.size() > impl.config.max_name_bytes)
        name.resize(impl.config.max_name_bytes);
    return name;
}

int fail(Impl& impl, State* L, const std::string& message) {
    impl.bound().pushlstring(L, message.data(), message.size());
    return impl.bound().raise(L);
}

std::string type_name(Impl& impl, State* L, int index) {
    int type = impl.bound().type(L, index);
    if (impl.bound().type_name) {
        const char* name = impl.bound().type_name(L, type);
        if (name) return name;
    }
    switch (type) {
        case luau::kTypeNil: return "nil";
        case luau::kTypeBoolean: return "boolean";
        case luau::kTypeNumber: return "number";
        case luau::kTypeString: return "string";
        case luau::kTypeTable: return "table";
        case luau::kTypeFunction: return "function";
        case luau::kTypeUserdata: return "userdata";
        case luau::kTypeThread: return "thread";
        case luau::kTypeVector: return "vector";
        default: return "none";
    }
}

void push_string(Impl& impl, State* L, std::string_view text) {
    impl.bound().pushlstring(L, text.data(), text.size());
}

void set_field(Impl& impl, State* L, int index, const char* name) {
    impl.bound().setfield(L, index, name);
}

int absolute_index(Impl& impl, State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return impl.bound().gettop(L) + index + 1;
}

std::string check_string(Impl& impl, State* L, int index) {
    if (impl.bound().type(L, index) != luau::kTypeString)
        fail(impl, L, "expected string, got " + type_name(impl, L, index));
    std::size_t len = 0;
    const char* text = impl.bound().tolstring(L, index, &len);
    return std::string(text ? text : "", text ? len : 0);
}

std::string opt_string(Impl& impl, State* L, int index,
                       const std::string& fallback) {
    int type = impl.bound().type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return fallback;
    return check_string(impl, L, index);
}

double check_number(Impl& impl, State* L, int index) {
    int is_number = 0;
    double value =
        impl.bound().tonumberx ? impl.bound().tonumberx(L, index, &is_number) : 0;
    if (!is_number)
        fail(impl, L, "expected number, got " + type_name(impl, L, index));
    return value;
}

const char* kind_name(UserdataKind kind);

bool has_actor_metatable(Impl& impl, State* L, int index) {
    auto& api = impl.bound();
    if (!api.getmetatable || !api.rawequal || !api.getfield) return false;
    int absolute = absolute_index(impl, L, index);
    if (!api.getmetatable(L, absolute)) return false;
    static constexpr UserdataKind kinds[] = {
        UserdataKind::ActorProxy, UserdataKind::ThreadHandle,
        UserdataKind::StateHandle, UserdataKind::ScriptProxy,
        UserdataKind::CommChannel, UserdataKind::Connection};
    for (UserdataKind kind : kinds) {
        std::string key = std::string("eclipse.actors.") + kind_name(kind);
        api.getfield(L, luau::kRegistryIndex, key.c_str());
        bool equal = api.type(L, -1) == luau::kTypeTable &&
                     api.rawequal(L, -1, -2);
        api.settop(L, -2);
        if (equal) {
            api.settop(L, -2);
            return true;
        }
    }
    api.settop(L, -2);
    return false;
}

Userdata* as_userdata(Impl& impl, State* L, int index) {
    if (!L || impl.bound().type(L, index) != luau::kTypeUserdata ||
        !impl.bound().touserdata)
        return nullptr;
    if (!has_actor_metatable(impl, L, index)) return nullptr;
    auto* data = static_cast<Userdata*>(impl.bound().touserdata(L, index));
    if (!data || data->magic != kUserdataMagic) return nullptr;
    int kind = static_cast<int>(data->kind);
    if (kind < 0 || kind > static_cast<int>(UserdataKind::Connection))
        return nullptr;
    return data;
}

int userdata_index(State* L);
int userdata_newindex(State* L);
int userdata_tostring(State* L);

void ensure_metatable(Impl& impl, State* L, UserdataKind kind,
                      const char* name) {
    std::string key = std::string("eclipse.actors.") + name;
    impl.bound().getfield(L, luau::kRegistryIndex, key.c_str());
    if (impl.bound().type(L, -1) == luau::kTypeTable) {
        impl.bound().settop(L, -2);
        return;
    }
    impl.bound().settop(L, -2);
    impl.bound().createtable(L, 0, 4);
    impl.bound().pushnumber(L, static_cast<double>(static_cast<int>(kind)));
    impl.bound().pushcclosurek(L, userdata_index, "__index", 1, nullptr);
    set_field(impl, L, -2, "__index");
    impl.bound().pushcclosurek(L, userdata_newindex, "__newindex", 0, nullptr);
    set_field(impl, L, -2, "__newindex");
    impl.bound().pushcclosurek(L, userdata_tostring, "__tostring", 0, nullptr);
    set_field(impl, L, -2, "__tostring");
    push_string(impl, L, "The metatable is locked");
    set_field(impl, L, -2, "__metatable");
    impl.bound().pushvalue(L, -1);
    set_field(impl, L, luau::kRegistryIndex, key.c_str());
    impl.bound().settop(L, -2);
}

const char* kind_name(UserdataKind kind) {
    switch (kind) {
        case UserdataKind::ActorProxy: return "ActorProxy";
        case UserdataKind::ThreadHandle: return "ActorThread";
        case UserdataKind::StateHandle: return "LuaStateProxy";
        case UserdataKind::ScriptProxy: return "Script";
        case UserdataKind::CommChannel: return "CommChannel";
        case UserdataKind::Connection: return "Connection";
    }
    return "userdata";
}

Userdata* push_userdata(Impl& impl, State* L, UserdataKind kind, uint64_t id,
                        uint64_t actor_id, const std::string& name) {
    void* memory = nullptr;
    if (impl.bound().newuserdatadtor)
        memory = impl.bound().newuserdatadtor(L, sizeof(Userdata),
                                              userdata_destructor);
    else if (impl.bound().newuserdata)
        memory = impl.bound().newuserdata(L, sizeof(Userdata), 0);
    if (!memory) fail(impl, L, "userdata allocation is not bound");
    auto* data = new (memory) Userdata();
    data->kind = kind;
    data->id = id;
    data->actor_id = actor_id;
    data->name = name;
    ensure_metatable(impl, L, kind, kind_name(kind));
    impl.bound().getfield(L, luau::kRegistryIndex,
                          (std::string("eclipse.actors.") + kind_name(kind))
                              .c_str());
    impl.bound().setmetatable(L, -2);
    return data;
}

bool capture_value(Impl& impl, State* L, int index, MarshalValue& out,
                   std::string& error, int depth, std::size_t& nodes,
                   std::size_t& bytes, bool plain_only);

bool capture_table(Impl& impl, State* L, int index, MarshalValue& out,
                   std::string& error, int depth, std::size_t& nodes,
                   std::size_t& bytes, bool plain_only) {
    if (!impl.bound().next) {
        error = "actor argument table is unavailable";
        return false;
    }
    int table = absolute_index(impl, L, index);
    out.kind = MarshalValue::Kind::Table;
    impl.bound().pushnil(L);
    while (impl.bound().next(L, table)) {
        if (out.table.size() >= impl.config.max_table_entries) {
            impl.bound().settop(L, -3);
            error = "actor argument table is too large";
            return false;
        }
        MarshalValue key;
        MarshalValue value;
        bool ok = capture_value(impl, L, -2, key, error, depth + 1, nodes,
                                bytes, plain_only);
        if (ok && key.kind != MarshalValue::Kind::String &&
            key.kind != MarshalValue::Kind::Number &&
            key.kind != MarshalValue::Kind::Boolean) {
            ok = false;
            error = "unsupported actor argument type";
        }
        if (ok)
            ok = capture_value(impl, L, -1, value, error, depth + 1, nodes,
                               bytes, plain_only);
        impl.bound().settop(L, -2);
        if (!ok) {
            if (plain_only) {
                error.clear();
                continue;
            }
            impl.bound().settop(L, -2);
            return false;
        }
        out.table.emplace_back(std::move(key), std::move(value));
    }
    return true;
}

bool capture_value(Impl& impl, State* L, int index, MarshalValue& out,
                   std::string& error, int depth, std::size_t& nodes,
                   std::size_t& bytes, bool plain_only) {
    if (depth > impl.config.max_marshal_depth) {
        error = "actor argument nesting is too deep";
        return false;
    }
    if (++nodes > impl.config.max_marshal_nodes) {
        error = "actor argument is too large";
        return false;
    }
    bytes += 64;
    if (bytes > impl.config.max_marshal_bytes) {
        error = "actor argument is too large";
        return false;
    }
    int type = impl.bound().type(L, index);
    switch (type) {
        case luau::kTypeNone:
        case luau::kTypeNil:
            out = MarshalValue::nil();
            return true;
        case luau::kTypeBoolean:
            out = MarshalValue::from_bool(
                impl.bound().toboolean && impl.bound().toboolean(L, index));
            return true;
        case luau::kTypeNumber: {
            int is_number = 0;
            double value = impl.bound().tonumberx
                               ? impl.bound().tonumberx(L, index, &is_number)
                               : 0;
            if (!is_number) {
                error = "actor argument reference is unavailable";
                return false;
            }
            out = MarshalValue::from_number(value);
            return true;
        }
        case luau::kTypeString: {
            std::size_t len = 0;
            const char* text = impl.bound().tolstring
                                   ? impl.bound().tolstring(L, index, &len)
                                   : nullptr;
            if (!text) {
                error = "actor string argument is unavailable";
                return false;
            }
            if (len > impl.config.max_string_bytes ||
                len > impl.config.max_marshal_bytes ||
                bytes > impl.config.max_marshal_bytes - len) {
                error = "actor string argument is too large";
                return false;
            }
            bytes += len;
            out = MarshalValue::from_string(std::string(text, len));
            return true;
        }
        case luau::kTypeTable:
            return capture_table(impl, L, index, out, error, depth, nodes,
                                 bytes, plain_only);
        case luau::kTypeUserdata: {
            if (Userdata* data = as_userdata(impl, L, index)) {
                if (data->kind == UserdataKind::ActorProxy ||
                    data->kind == UserdataKind::ThreadHandle ||
                    data->kind == UserdataKind::StateHandle) {
                    out.kind = MarshalValue::Kind::Actor;
                    out.id = data->actor_id ? data->actor_id : data->id;
                    return true;
                }
                if (data->kind == UserdataKind::ScriptProxy) {
                    out.kind = MarshalValue::Kind::Instance;
                    out.id = data->id;
                    return true;
                }
                error = "unsupported actor argument type";
                return false;
            }
            uint64_t id = 0;
            void* instance = nullptr;
            if (impl.hooks.instance_id &&
                impl.hooks.instance_id(L, index, id, instance)) {
                out.kind = MarshalValue::Kind::Instance;
                out.id = id;
                out.instance = instance;
                return true;
            }
            error = "actor argument userdata is not an Instance";
            return false;
        }
        default:
            error = "unsupported actor argument type";
            return false;
    }
}

bool capture_args(Impl& impl, State* L, int first, int count,
                  std::vector<MarshalValue>& out, std::string& error) {
    out.clear();
    if (count < 0 || count > 4096) {
        error = "actor argument count is too large";
        return false;
    }
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    for (int i = 0; i < count; ++i) {
        MarshalValue value;
        if (!capture_value(impl, L, first + i, value, error, 0, nodes, bytes,
                           false))
            return false;
        out.push_back(std::move(value));
    }
    return true;
}

bool validate_marshal(Impl& impl, const MarshalValue& value, int depth,
                      std::size_t& nodes, std::size_t& bytes,
                      std::string& error) {
    if (depth > impl.config.max_marshal_depth ||
        ++nodes > impl.config.max_marshal_nodes) {
        error = "actor argument is too large";
        return false;
    }
    bytes += 64;
    if (bytes > impl.config.max_marshal_bytes) {
        error = "actor argument is too large";
        return false;
    }
    if (value.kind == MarshalValue::Kind::String) {
        if (value.string.size() > impl.config.max_string_bytes ||
            value.string.size() > impl.config.max_marshal_bytes ||
            bytes > impl.config.max_marshal_bytes - value.string.size()) {
            error = "actor string argument is too large";
            return false;
        }
        bytes += value.string.size();
    }
    if (value.kind == MarshalValue::Kind::Table) {
        if (value.table.size() > impl.config.max_table_entries) {
            error = "actor argument table is too large";
            return false;
        }
        for (const auto& [key, entry] : value.table) {
            if (key.kind != MarshalValue::Kind::String &&
                key.kind != MarshalValue::Kind::Number &&
                key.kind != MarshalValue::Kind::Boolean) {
                error = "unsupported actor argument type";
                return false;
            }
            if (!validate_marshal(impl, key, depth + 1, nodes, bytes, error) ||
                !validate_marshal(impl, entry, depth + 1, nodes, bytes, error))
                return false;
        }
    }
    return true;
}

bool push_value(Impl& impl, State* L, const MarshalValue& value,
                std::string& error, int depth);

bool push_table(Impl& impl, State* L, const MarshalValue& value,
                std::string& error, int depth) {
    impl.bound().createtable(
        L, 0,
        static_cast<int>(std::min<std::size_t>(value.table.size(), 4096)));
    int table = impl.bound().gettop(L);
    for (const auto& [key, entry] : value.table) {
        if (!push_value(impl, L, key, error, depth + 1) ||
            !push_value(impl, L, entry, error, depth + 1)) {
            impl.bound().settop(L, table - 1);
            return false;
        }
        impl.bound().rawset(L, table);
    }
    return true;
}

bool push_value(Impl& impl, State* L, const MarshalValue& value,
                std::string& error, int depth) {
    if (!L || depth > impl.config.max_marshal_depth) {
        error = "actor argument nesting is too deep";
        return false;
    }
    if (value.kind == MarshalValue::Kind::String &&
        value.string.size() > impl.config.max_string_bytes) {
        error = "actor string argument is too large";
        return false;
    }
    if (value.kind == MarshalValue::Kind::Table &&
        value.table.size() > impl.config.max_table_entries) {
        error = "actor argument table is too large";
        return false;
    }
    switch (value.kind) {
        case MarshalValue::Kind::Nil:
            impl.bound().pushnil(L);
            return true;
        case MarshalValue::Kind::Boolean:
            impl.bound().pushboolean(L, value.boolean ? 1 : 0);
            return true;
        case MarshalValue::Kind::Number:
            impl.bound().pushnumber(L, value.number);
            return true;
        case MarshalValue::Kind::String:
            push_string(impl, L, value.string);
            return true;
        case MarshalValue::Kind::Table:
            return push_table(impl, L, value, error, depth);
        case MarshalValue::Kind::Actor:
            push_userdata(impl, L, UserdataKind::ActorProxy, value.id,
                          value.id, "");
            return true;
        case MarshalValue::Kind::Instance:
            if (impl.hooks.push_instance &&
                impl.hooks.push_instance(L, value.id, value.instance))
                return true;
            if (value.instance && impl.bound().pushinstance) {
                impl.bound().pushinstance(L, value.instance);
                return true;
            }
            error = "actor argument Instance is unavailable";
            return false;
    }
    error = "unhandled actor argument type";
    return false;
}

int push_values(Impl& impl, State* L,
                const std::vector<MarshalValue>& values, std::string& error) {
    if (!L || values.size() > 4096) {
        error = "actor argument count is too large";
        return -1;
    }
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    for (const MarshalValue& value : values)
        if (!validate_marshal(impl, value, 0, nodes, bytes, error)) return -1;
    int base = impl.bound().gettop(L);
    for (const MarshalValue& value : values) {
        if (!push_value(impl, L, value, error, 0)) {
            impl.bound().settop(L, base);
            return -1;
        }
    }
    return static_cast<int>(values.size());
}

std::shared_ptr<Actor> find_actor(Impl& impl, uint64_t id) {
    std::lock_guard lock(impl.mutex);
    auto it = impl.actors.find(id);
    return it == impl.actors.end() ? nullptr : it->second;
}

void refresh_actors(Impl& impl) {
    if (!impl.hooks.list_actors) return;
    thread_local bool refreshing = false;
    if (refreshing) return;
    refreshing = true;
    struct Guard {
        bool& flag;
        ~Guard() { flag = false; }
    } guard{refreshing};
    std::vector<ActorInfo> listed;
    impl.hooks.list_actors(listed);
    if (listed.size() > impl.config.max_actors)
        listed.resize(impl.config.max_actors);
    for (ActorInfo info : listed) {
        if (!info.id) continue;
        info.name = capped_name(impl, std::move(info.name));
        std::lock_guard lock(impl.mutex);
        auto it = impl.actors.find(info.id);
        if (it == impl.actors.end()) {
            if (impl.actors.size() >= impl.config.max_actors) continue;
            auto actor = std::make_shared<Actor>();
            actor->info = info;
            if (impl.actors.emplace(info.id, actor).second)
                impl.actor_order.push_back(info.id);
        } else if (!it->second->info.deleted) {
            ActorInfo& current = it->second->info;
            if (info.instance) current.instance = info.instance;
            if (info.state) current.state = info.state;
            if (info.thread) current.thread = info.thread;
            if (!info.name.empty()) current.name = info.name;
            current.parallel = info.parallel;
        }
    }
}

ActorInfo snapshot(Impl& impl, const std::shared_ptr<Actor>& actor) {
    std::lock_guard lock(impl.mutex);
    ActorInfo info = actor->info;
    info.queued_jobs = actor->queue.size();
    info.running_jobs = actor->yielded.size();
    return info;
}

void record_history(Impl& impl, const std::shared_ptr<Job>& job) {
    JobInfo info;
    info.ticket = job->ticket;
    info.actor_id = job->actor_id;
    info.stage = job->stage;
    info.cause = job->cause;
    info.sync = job->sync;
    info.error = job->error;
    {
        std::lock_guard lock(impl.mutex);
        impl.history.push_back(info);
        while (impl.history.size() > impl.config.max_history)
            impl.history.pop_front();
        impl.live_jobs.erase(job->ticket);
    }
    if (impl.hooks.on_job_finished) impl.hooks.on_job_finished(info);
    impl.changed.notify_all();
}

int anchor_current_thread(Impl& impl, State* L) {
    if (!L || !impl.bound().pushthread || !impl.bound().ref ||
        !impl.bound().settop || !impl.bound().gettop)
        return -1;
    int saved_top = impl.bound().gettop(L);
    impl.bound().pushthread(L);
    if (impl.bound().gettop(L) != saved_top + 1) {
        impl.bound().settop(L, saved_top);
        return -1;
    }
    int ref = impl.bound().ref(L, -1);
    impl.bound().settop(L, saved_top);
    return ref;
}

void release_thread_ref(Impl& impl, State* heap, int ref) {
    if (ref >= 0 && heap && impl.bound().unref)
        impl.bound().unref(heap, ref);
}

void release_child(Impl& impl, const std::shared_ptr<Job>& job) {
    if (job->child) {
        std::lock_guard lock(impl.mutex);
        auto it = impl.thread_actor.find(job->child);
        if (it != impl.thread_actor.end() && it->second == job->actor_id)
            impl.thread_actor.erase(it);
    }
    if (job->child_ref >= 0 && impl.bound().unref) {
        State* heap = job->child_heap ? job->child_heap : job->child;
        if (heap) impl.bound().unref(heap, job->child_ref);
    }
    job->child_ref = -1;
    job->child = nullptr;
    job->child_heap = nullptr;
}

void finish_job(Impl& impl, const std::shared_ptr<Job>& job, JobStage stage,
                Cause cause, std::string error) {
    job->stage = stage;
    job->cause = cause;
    job->error = std::move(error);
    job->child = nullptr;
    bool stale_generation = false;
    {
        std::lock_guard lock(impl.mutex);
        stale_generation = job->generation != 0 &&
                           job->generation != impl.generation;
    }
    if (stale_generation) {
        impl.changed.notify_all();
        return;
    }
    if (job->sync && job->caller_yielded && job->caller_heap &&
        job->caller_thread) {
        Delivery delivery;
        delivery.kind = Delivery::Kind::Reply;
        delivery.heap = job->caller_heap;
        delivery.thread = job->caller_thread;
        delivery.thread_ref = job->caller_ref;
        job->caller_ref = -1;
        delivery.job = job;
        std::lock_guard lock(impl.mutex);
        while (impl.deliveries.size() >= impl.config.max_deliveries &&
               !impl.deliveries.empty())
            impl.deliveries.pop_front();
        impl.deliveries.push_back(std::move(delivery));
    }
    record_history(impl, job);
}

bool submit_job(Impl& impl, const std::shared_ptr<Actor>& actor,
                const std::shared_ptr<Job>& job, std::string& error) {
    if (!actor || !job || job->source.size() > impl.config.max_source_bytes ||
        job->chunkname.size() > 1024) {
        error = "actor job source is too large";
        return false;
    }
    {
        std::lock_guard lock(impl.mutex);
        if (impl.stopping) {
            error = "actor job submission failed";
            return false;
        }
        if (actor->info.deleted) {
            error = "actor job cancelled: the actor is gone";
            return false;
        }
        if (actor->queue.size() >= impl.config.max_queue_per_actor) {
            error = "actor job queue is full";
            return false;
        }
        job->generation = impl.generation;
        job->submitted = std::chrono::steady_clock::now();
        actor->queue.push_back(job);
        impl.live_jobs[job->ticket] = job;
    }
    impl.changed.notify_all();
    return true;
}

int actorenv_get_current_actor(State* L);
int actorenv_isparallel(State* L);
int actorenv_getgenv(State* L);
int actorenv_loadstring(State* L);
int dispatch(State* L);
int dispatch_continuation(State* L, int status);

void push_function(Impl& impl, State* L, luau::CFunction fn, const char* name,
                   const char* key, luau::Continuation continuation = nullptr) {
    push_string(impl, L, key);
    impl.bound().pushcclosurek(L, fn, name, 1, continuation);
}

bool yieldable(Impl& impl, State* L) {
    return impl.bound().yield &&
           (!impl.bound().isyieldable || impl.bound().isyieldable(L));
}

bool install_job_environment(Impl& impl, State* L, int env_index,
                             uint64_t actor_id, std::string& error) {
    int env = absolute_index(impl, L, env_index);
    impl.bound().createtable(L, 0, 5);
    int actorenv = impl.bound().gettop(L);
    push_function(impl, L, actorenv_get_current_actor, "get_current_actor",
                  "actorenv_get_current_actor");
    set_field(impl, L, actorenv, "get_current_actor");
    push_function(impl, L, actorenv_isparallel, "isparallel",
                  "actorenv_isparallel");
    set_field(impl, L, actorenv, "isparallel");
    push_function(impl, L, actorenv_getgenv, "getgenv", "actorenv_getgenv");
    set_field(impl, L, actorenv, "getgenv");
    push_function(impl, L, actorenv_getgenv, "getrenv", "actorenv_getgenv");
    set_field(impl, L, actorenv, "getrenv");
    push_function(impl, L, actorenv_loadstring, "loadstring",
                  "actorenv_loadstring");
    set_field(impl, L, actorenv, "loadstring");
    impl.bound().pushvalue(L, actorenv);
    set_field(impl, L, env, "actorenv");
    impl.bound().settop(L, actorenv - 1);
    if (impl.hooks.install_job_environment &&
        !impl.hooks.install_job_environment(L, actor_id, error)) {
        if (error.empty()) error = "actor environment installation failed";
        return false;
    }
    error.clear();
    return true;
}

bool push_job_environment(Impl& impl, State* L,
                          const std::shared_ptr<Actor>& actor,
                          std::string& error) {
    int ref = -1;
    {
        std::lock_guard lock(impl.mutex);
        auto it = actor->env_refs.find(L);
        if (it != actor->env_refs.end()) ref = it->second;
    }
    if (ref >= 0 && impl.bound().rawgeti) {
        impl.bound().rawgeti(L, luau::kRegistryIndex, ref);
        if (impl.bound().type(L, -1) == luau::kTypeTable) return true;
        impl.bound().settop(L, -2);
    }
    impl.bound().createtable(L, 0, 16);
    int env = impl.bound().gettop(L);
    impl.bound().createtable(L, 0, 1);
    impl.bound().pushvalue(L, luau::kGlobalsIndex);
    set_field(impl, L, -2, "__index");
    impl.bound().setmetatable(L, env);
    if (!install_job_environment(impl, L, env, actor->info.id, error)) {
        impl.bound().settop(L, env - 1);
        return false;
    }
    if (impl.bound().ref) {
        impl.bound().pushvalue(L, env);
        int new_ref = impl.bound().ref(L, -1);
        std::lock_guard lock(impl.mutex);
        actor->env_refs[L] = new_ref;
    }
    return true;
}

void capture_env_snapshot(Impl& impl, State* L,
                          const std::shared_ptr<Actor>& actor) {
    std::string error;
    if (!push_job_environment(impl, L, actor, error)) return;
    MarshalValue snapshot_value;
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    bool ok = capture_value(impl, L, -1, snapshot_value, error, 0, nodes,
                            bytes, true);
    impl.bound().settop(L, -2);
    if (!ok) return;
    std::lock_guard lock(impl.mutex);
    actor->env_snapshot = std::move(snapshot_value);
    actor->info.env_captured = true;
    actor->has_env_snapshot = true;
}

std::string stack_error(Impl& impl, State* L) {
    if (!impl.bound().tolstring || impl.bound().gettop(L) == 0) return "";
    std::size_t len = 0;
    const char* text = impl.bound().tolstring(L, -1, &len);
    if (!text) return type_name(impl, L, -1);
    return std::string(text, len);
}

int resume_child(Impl& impl, State* child, State* from, int nargs) {
    if (impl.hooks.resume_job) {
        int status = luau::kErrRun;
        if (impl.hooks.resume_job(child, nargs, status)) return status;
        return luau::kErrRun;
    }
    if (impl.bound().resume) return impl.bound().resume(child, from, nargs);
    if (impl.bound().pcallyieldable)
        return impl.bound().pcallyieldable(child, nargs, -1, 0);
    if (impl.bound().pcall) return impl.bound().pcall(child, nargs, -1, 0);
    return luau::kErrRun;
}

void settle_job(Impl& impl, const std::shared_ptr<Actor>& actor,
                const std::shared_ptr<Job>& job, State* child, int status) {
    if (status == luau::kYield) {
        job->stage = JobStage::Yielded;
        job->child = child;
        job->wake = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(16);
        impl.bound().settop(child, 0);
        std::lock_guard lock(impl.mutex);
        actor->yielded.push_back(job);
        impl.changed.notify_all();
        return;
    }
    if (status == luau::kOk) {
        int count = impl.bound().gettop(child);
        std::string error;
        std::vector<MarshalValue> results;
        if (!capture_args(impl, child, 1, count, results, error)) {
            impl.bound().settop(child, 0);
            release_child(impl, job);
            finish_job(impl, job, JobStage::Failed, Cause::None,
                       "actor job reply is malformed: " + error);
            return;
        }
        job->results = std::move(results);
        impl.bound().settop(child, 0);
        release_child(impl, job);
        finish_job(impl, job, JobStage::Finished, Cause::None, "");
        return;
    }
    std::string error = stack_error(impl, child);
    impl.bound().settop(child, 0);
    release_child(impl, job);
    finish_job(impl, job, JobStage::Failed, Cause::None,
               error.empty() ? "actor job failed" : error);
}

bool run_claimed_job(Impl& impl, State* L,
                     const std::shared_ptr<Actor>& actor,
                     const std::shared_ptr<Job>& job) {
    if (job->cancelled) {
        finish_job(impl, job, JobStage::Stopped, Cause::Cancelled,
                   "actor job cancelled");
        return true;
    }
    job->stage = JobStage::Starting;
    State* child = nullptr;
    int child_ref = -1;
    if (impl.bound().newthread && impl.bound().ref) {
        int saved_top = impl.bound().gettop(L);
        child = impl.bound().newthread(L);
        if (child) {
            child_ref = impl.bound().ref(L, -1);
        }
        impl.bound().settop(L, saved_top);
        if (child && child_ref < 0) child = nullptr;
    }
    if (!child) {
        finish_job(impl, job, JobStage::Failed, Cause::FailedToStart,
                   "actor job failed to start");
        return true;
    }
    job->child = child;
    job->child_heap = L;
    job->child_ref = child_ref;
    {
        std::lock_guard lock(impl.mutex);
        impl.thread_actor[child] = actor->info.id;
        if (!actor->info.created) impl.heap_actor[L] = actor->info.id;
    }
    if (impl.luau_runtime) impl.luau_runtime->elevate_thread(child);
    std::string error;
    if (!push_job_environment(impl, child, actor, error)) {
        release_child(impl, job);
        finish_job(impl, job, JobStage::Failed, Cause::FailedToStart, error);
        return true;
    }
    int env_index = impl.bound().gettop(child);
    bool loaded = false;
    if (impl.hooks.load_source) {
        loaded = impl.hooks.load_source(child, job->source, job->chunkname,
                                        env_index, error);
    } else if (impl.luau_runtime) {
        loaded = impl.luau_runtime->load_source(child, job->source,
                                                job->chunkname, env_index,
                                                error);
    } else {
        error = "actor job failed to load: compiler is not bound";
    }
    if (loaded) impl.bound().remove(child, env_index);
    else impl.bound().settop(child, env_index - 1);
    if (!loaded) {
        release_child(impl, job);
        finish_job(impl, job, JobStage::Failed, Cause::FailedToStart,
                   error.empty() ? "actor job failed to load" : error);
        return true;
    }
    int nargs = push_values(impl, child, job->args, error);
    if (nargs < 0) {
        impl.bound().settop(child, 0);
        release_child(impl, job);
        finish_job(impl, job, JobStage::Failed, Cause::TargetUnavailable,
                   error);
        return true;
    }
    job->stage = JobStage::Running;
    if (actor->info.parallel && impl.hooks.set_parallel)
        impl.hooks.set_parallel(child, true);
    int status = resume_child(impl, child, L, nargs);
    settle_job(impl, actor, job, child, status);
    return true;
}

bool resume_yielded_job(Impl& impl, State* L,
                        const std::shared_ptr<Actor>& actor,
                        const std::shared_ptr<Job>& job) {
    if (!job->child) {
        finish_job(impl, job, JobStage::Failed, Cause::ThreadGone,
                   "actor job thread is gone");
        return true;
    }
    if (job->cancelled || actor->info.deleted) {
        release_child(impl, job);
        finish_job(impl, job, JobStage::Stopped,
                   actor->info.deleted ? Cause::Destroyed : Cause::Cancelled,
                   actor->info.deleted ? "actor job cancelled: the actor is gone"
                                       : "actor job cancelled");
        return true;
    }
    if (impl.bound().status &&
        impl.bound().status(job->child) != luau::kYield) {
        settle_job(impl, actor, job, job->child,
                   impl.bound().status(job->child));
        return true;
    }
    job->stage = JobStage::Running;
    int status = resume_child(impl, job->child, L, 0);
    settle_job(impl, actor, job, job->child, status);
    return true;
}

int run_actor_work(Impl& impl, State* L,
                   const std::shared_ptr<Actor>& actor,
                   std::chrono::steady_clock::time_point deadline) {
    int ran = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        std::shared_ptr<Job> job;
        bool yielded = false;
        {
            std::lock_guard lock(impl.mutex);
            auto now = std::chrono::steady_clock::now();
            for (auto it = actor->yielded.begin(); it != actor->yielded.end();
                 ++it) {
                if ((*it)->wake <= now || (*it)->cancelled ||
                    actor->info.deleted) {
                    job = *it;
                    actor->yielded.erase(it);
                    yielded = true;
                    break;
                }
            }
            if (!job && !actor->queue.empty()) {
                job = actor->queue.front();
                actor->queue.pop_front();
            }
        }
        if (!job) break;
        if (yielded)
            resume_yielded_job(impl, L, actor, job);
        else
            run_claimed_job(impl, L, actor, job);
        ++ran;
    }
    return ran;
}

bool deliver_reply(Impl& impl, const Delivery& delivery) {
    State* thread = delivery.thread;
    if (!thread || !delivery.job) {
        release_thread_ref(impl, delivery.heap, delivery.thread_ref);
        return true;
    }
    const std::shared_ptr<Job>& job = delivery.job;
    int nargs = 0;
    if (job->stage == JobStage::Finished) {
        std::string error;
        nargs = push_values(impl, thread, job->results, error);
        if (nargs < 0) {
            push_string(impl, thread, error);
            nargs = 1;
        }
    } else {
        push_string(impl, thread,
                    job->error.empty() ? "actor job failed" : job->error);
        nargs = 1;
    }
    if (impl.bound().resume)
        impl.bound().resume(thread, delivery.heap, nargs);
    release_thread_ref(impl, delivery.heap, delivery.thread_ref);
    return true;
}

bool deliver_channel_event(Impl& impl, const Delivery& delivery) {
    State* L = delivery.heap;
    if (!L) return true;
    for (const std::shared_ptr<Handler>& handler : delivery.handlers) {
        if (!handler->enabled || handler->ref < 0 || !impl.bound().rawgeti)
            continue;
        impl.bound().rawgeti(L, luau::kRegistryIndex, handler->ref);
        if (impl.bound().type(L, -1) != luau::kTypeFunction) {
            impl.bound().settop(L, -2);
            continue;
        }
        std::string error;
        int nargs = push_values(impl, L, delivery.args, error);
        if (nargs < 0) {
            impl.bound().settop(L, -2);
            continue;
        }
        int status = impl.bound().pcall
                         ? impl.bound().pcall(L, nargs, 0, 0)
                         : luau::kErrRun;
        if (status != luau::kOk) {
            impl.log("comm channel handler failed: " + stack_error(impl, L));
            impl.bound().settop(L, -2);
        }
        if (handler->once && handler->ref >= 0 && impl.bound().unref) {
            impl.bound().unref(L, handler->ref);
            handler->ref = -1;
        }
    }
    return true;
}

bool deliver_handler_cleanup(Impl& impl, const Delivery& delivery) {
    State* L = delivery.heap;
    if (!L || !impl.bound().unref) return true;
    for (const std::shared_ptr<Handler>& handler : delivery.handlers) {
        if (handler->heap == L && handler->ref >= 0) {
            impl.bound().unref(L, handler->ref);
            handler->ref = -1;
        }
    }
    return true;
}

void queue_handler_cleanup(Impl& impl, State* current_heap,
                           std::vector<std::shared_ptr<Handler>> handlers) {
    std::map<State*, std::vector<std::shared_ptr<Handler>>> by_heap;
    for (auto& handler : handlers) {
        if (!handler || handler->ref < 0) continue;
        if (handler->heap == current_heap && impl.bound().unref) {
            impl.bound().unref(current_heap, handler->ref);
            handler->ref = -1;
        } else if (handler->heap) {
            by_heap[handler->heap].push_back(handler);
        }
    }
    std::lock_guard lock(impl.mutex);
    for (auto& [heap, heap_handlers] : by_heap) {
        if (impl.deliveries.size() >= impl.config.max_deliveries) break;
        Delivery delivery;
        delivery.kind = Delivery::Kind::HandlerCleanup;
        delivery.heap = heap;
        delivery.handlers = std::move(heap_handlers);
        impl.deliveries.push_back(std::move(delivery));
    }
}

bool deliver_channel_wait(Impl& impl, const Delivery& delivery) {
    State* thread = delivery.thread;
    if (!thread) {
        release_thread_ref(impl, delivery.heap, delivery.thread_ref);
        return true;
    }
    {
        std::lock_guard lock(impl.mutex);
        for (const auto& [ticket, job] : impl.live_jobs) {
            if (job->child == thread)
                job->wake = std::chrono::steady_clock::now();
        }
    }
    impl.changed.notify_all();
    std::string error;
    int nargs = push_values(impl, thread, delivery.args, error);
    if (nargs < 0) {
        push_string(impl, thread, error);
        nargs = 1;
    }
    if (impl.bound().resume)
        impl.bound().resume(thread, delivery.heap, nargs);
    release_thread_ref(impl, delivery.heap, delivery.thread_ref);
    return true;
}

int deliver_pending(Impl& impl, State* L,
                    std::chrono::steady_clock::time_point deadline) {
    int delivered = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        Delivery delivery;
        bool found = false;
        {
            std::lock_guard lock(impl.mutex);
            for (auto it = impl.deliveries.begin();
                 it != impl.deliveries.end(); ++it) {
                if (it->heap == L) {
                    delivery = std::move(*it);
                    impl.deliveries.erase(it);
                    found = true;
                    break;
                }
            }
        }
        if (!found) break;
        switch (delivery.kind) {
            case Delivery::Kind::Reply: deliver_reply(impl, delivery); break;
            case Delivery::Kind::ChannelEvent:
                deliver_channel_event(impl, delivery);
                break;
            case Delivery::Kind::ChannelWait:
                deliver_channel_wait(impl, delivery);
                break;
            case Delivery::Kind::HandlerCleanup:
                deliver_handler_cleanup(impl, delivery);
                break;
        }
        ++delivered;
    }
    return delivered;
}

bool fire_channel(Impl& impl, uint32_t id, std::vector<MarshalValue> args,
                  State* from_heap, std::string& error) {
    std::shared_ptr<Channel> channel;
    {
        std::lock_guard lock(impl.mutex);
        auto it = impl.channels.find(id);
        if (it == impl.channels.end()) {
            error = "channel event unavailable";
            return false;
        }
        channel = it->second;
    }
    std::map<State*, std::vector<std::shared_ptr<Handler>>> by_heap;
    std::vector<Waiter> waiters;
    {
        std::lock_guard lock(impl.mutex);
        std::vector<std::shared_ptr<Handler>> kept;
        for (const std::shared_ptr<Handler>& handler : channel->handlers) {
            if (!handler->enabled) continue;
            by_heap[handler->heap].push_back(handler);
            if (!handler->once) kept.push_back(handler);
            else handler->enabled = false;
        }
        channel->handlers = std::move(kept);
        waiters = channel->waiters;
        channel->waiters.clear();
    }
    for (auto& [heap, handlers] : by_heap) {
        Delivery delivery;
        delivery.kind = Delivery::Kind::ChannelEvent;
        delivery.heap = heap;
        delivery.channel_id = id;
        delivery.args = args;
        delivery.handlers = std::move(handlers);
        if (heap == from_heap) {
            deliver_channel_event(impl, delivery);
        } else {
            std::lock_guard lock(impl.mutex);
            if (impl.deliveries.size() < impl.config.max_deliveries)
                impl.deliveries.push_back(std::move(delivery));
        }
    }
    for (const Waiter& waiter : waiters) {
        Delivery delivery;
        delivery.kind = Delivery::Kind::ChannelWait;
        delivery.heap = waiter.heap;
        delivery.thread = waiter.thread;
        delivery.thread_ref = waiter.ref;
        delivery.channel_id = id;
        delivery.args = args;
        if (waiter.heap == from_heap) {
            deliver_channel_wait(impl, delivery);
        } else {
            std::lock_guard lock(impl.mutex);
            if (impl.deliveries.size() < impl.config.max_deliveries)
                impl.deliveries.push_back(std::move(delivery));
        }
    }
    error.clear();
    return true;
}

void worker_loop(std::shared_ptr<Impl> impl, std::shared_ptr<Actor> actor,
                 uint64_t generation) {
    State* L = actor->info.state;
    {
        std::lock_guard lock(impl->mutex);
        actor->worker_running = true;
    }
    while (true) {
        {
            std::unique_lock lock(impl->mutex);
            impl->changed.wait_for(lock, std::chrono::milliseconds(16), [&] {
                return impl->stopping || actor->stopping ||
                       actor->info.deleted || !actor->queue.empty() ||
                       !actor->yielded.empty() ||
                       impl->generation != generation;
            });
            if (impl->stopping || actor->stopping || actor->info.deleted ||
                impl->generation != generation)
                break;
        }
        auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(50);
        try {
            run_actor_work(*impl, L, actor, deadline);
            deliver_pending(*impl, L, deadline);
        } catch (...) {
            break;
        }
    }
    {
        std::lock_guard lock(impl->mutex);
        actor->worker_running = false;
    }
    std::deque<std::shared_ptr<Job>> queued;
    std::vector<std::shared_ptr<Job>> yielded;
    {
        std::lock_guard lock(impl->mutex);
        queued = std::move(actor->queue);
        yielded = std::move(actor->yielded);
        actor->queue.clear();
        actor->yielded.clear();
    }
    for (const std::shared_ptr<Job>& job : queued)
        finish_job(*impl, job, JobStage::Stopped, Cause::Destroyed,
                   "actor job cancelled: the actor is gone");
    for (const std::shared_ptr<Job>& job : yielded) {
        release_child(*impl, job);
        finish_job(*impl, job, JobStage::Stopped, Cause::Destroyed,
                   "actor job cancelled: the actor is gone");
    }
    if (impl->hooks.destroy_state && L) {
        {
            std::lock_guard lock(impl->mutex);
            actor->state_destroyed = true;
            actor->info.state = nullptr;
            actor->info.thread = nullptr;
            actor->env_refs.erase(L);
            impl->heap_actor.erase(L);
        }
        try {
            impl->hooks.destroy_state(L, actor->info.id);
        } catch (...) {
        }
    }
}

void start_worker(Impl& impl, const std::shared_ptr<Actor>& actor) {
    std::shared_ptr<Impl> owned = active_impl();
    if (!owned || owned.get() != &impl) return;
    uint64_t generation = 0;
    {
        std::lock_guard lock(impl.mutex);
        if (actor->worker_started || !actor->own_state || !actor->info.state ||
            actor->state_destroyed)
            return;
        actor->worker_started = true;
        generation = impl.generation;
    }
    try {
        std::thread(worker_loop, owned, actor, generation).detach();
    } catch (...) {
        std::lock_guard lock(impl.mutex);
        actor->worker_started = false;
    }
}

uint64_t current_actor_id(Impl& impl, State* L) {
    std::lock_guard lock(impl.mutex);
    auto it = impl.thread_actor.find(L);
    if (it != impl.thread_actor.end()) return it->second;
    auto heap = impl.heap_actor.find(L);
    return heap == impl.heap_actor.end() ? 0 : heap->second;
}

bool is_parallel(Impl& impl, State* L) {
    uint64_t id = current_actor_id(impl, L);
    if (id) {
        std::shared_ptr<Actor> actor = find_actor(impl, id);
        if (actor) {
            std::lock_guard lock(impl.mutex);
            if (actor->info.parallel) return true;
        }
    }
    return impl.hooks.is_parallel && impl.hooks.is_parallel(L);
}

int push_actor(Impl& impl, State* L, const ActorInfo& info) {
    if (impl.hooks.push_instance &&
        impl.hooks.push_instance(L, info.id, info.instance))
        return 1;
    if (info.instance && impl.bound().pushinstance) {
        impl.bound().pushinstance(L, info.instance);
        return 1;
    }
    push_userdata(impl, L, UserdataKind::ActorProxy, info.id, info.id,
                  info.name);
    return 1;
}

int push_script(Impl& impl, State* L, const ScriptInfo& info) {
    if (impl.hooks.push_instance &&
        impl.hooks.push_instance(L, info.id, info.instance))
        return 1;
    if (info.instance && impl.bound().pushinstance) {
        impl.bound().pushinstance(L, info.instance);
        return 1;
    }
    push_userdata(impl, L, UserdataKind::ScriptProxy, info.id, info.actor_id,
                  info.name);
    return 1;
}

std::shared_ptr<Actor> resolve_actor(Impl& impl, State* L, int index,
                                     bool create_observed) {
    refresh_actors(impl);
    int type = impl.bound().type(L, index);
    uint64_t id = 0;
    void* instance = nullptr;
    std::string name;
    if (type == luau::kTypeNumber) {
        double value = check_number(impl, L, index);
        if (!std::isfinite(value) || value < 0 ||
            value > 9007199254740992.0 || std::floor(value) != value)
            fail(impl, L, "Actor expected");
        id = static_cast<uint64_t>(value);
    } else if (type == luau::kTypeString) {
        name = capped_name(impl, check_string(impl, L, index));
    } else if (type == luau::kTypeThread) {
        State* thread = nullptr;
        if (impl.bound().touserdata)
            thread = static_cast<State*>(impl.bound().touserdata(L, index));
        if (thread) id = current_actor_id(impl, thread);
        if (!id) fail(impl, L, "thread is not an active actor thread");
    } else if (type == luau::kTypeUserdata) {
        if (Userdata* data = as_userdata(impl, L, index)) {
            if (data->kind == UserdataKind::ScriptProxy)
                id = data->actor_id;
            else
                id = data->actor_id ? data->actor_id : data->id;
            name = data->name;
        } else if (impl.hooks.inspect_actor) {
            ActorInfo info;
            if (impl.hooks.inspect_actor(L, index, info) && info.id) {
                id = info.id;
                instance = info.instance;
                name = info.name;
                if (create_observed && !find_actor(impl, id)) {
                    auto actor = std::make_shared<Actor>();
                    actor->info = info;
                    actor->info.name =
                        capped_name(impl, std::move(actor->info.name));
                    std::lock_guard lock(impl.mutex);
                    if (impl.actors.size() < impl.config.max_actors &&
                        impl.actors.emplace(id, actor).second) {
                        impl.actor_order.push_back(id);
                        if (info.state) impl.heap_actor[info.state] = id;
                        if (info.thread) impl.thread_actor[info.thread] = id;
                    }
                }
            }
        }
        if (!id && impl.hooks.instance_id &&
            impl.hooks.instance_id(L, index, id, instance)) {
        }
        if (!id && impl.bound().touserdata) {
            instance = impl.bound().touserdata(L, index);
            std::lock_guard lock(impl.mutex);
            for (const auto& [actor_id, actor] : impl.actors) {
                if (actor->info.instance == instance) {
                    id = actor_id;
                    break;
                }
            }
            if (!id && create_observed && instance)
                id = static_cast<uint64_t>(
                    reinterpret_cast<uintptr_t>(instance));
        }
    }
    if (!id && !name.empty()) {
        std::lock_guard lock(impl.mutex);
        for (const auto& [actor_id, actor] : impl.actors) {
            if (actor->info.name == name && !actor->info.deleted) {
                id = actor_id;
                break;
            }
        }
    }
    if (!id) fail(impl, L, "Actor expected");
    std::shared_ptr<Actor> actor = find_actor(impl, id);
    if (!actor && create_observed) {
        actor = std::make_shared<Actor>();
        actor->info.id = id;
        actor->info.instance = instance;
        actor->info.name = name;
        std::lock_guard lock(impl.mutex);
        auto existing = impl.actors.find(id);
        if (existing != impl.actors.end()) {
            actor = existing->second;
        } else if (impl.actors.size() >= impl.config.max_actors) {
            actor.reset();
        } else if (impl.actors.emplace(id, actor).second) {
            impl.actor_order.push_back(id);
        }
    }
    if (!actor) fail(impl, L, "actor is unavailable");
    return actor;
}

std::vector<ActorInfo> list_actor_infos(Impl& impl, bool deleted_only,
                                        bool include_deleted) {
    refresh_actors(impl);
    std::vector<ActorInfo> out;
    std::lock_guard lock(impl.mutex);
    for (uint64_t id : impl.actor_order) {
        auto it = impl.actors.find(id);
        if (it == impl.actors.end()) continue;
        ActorInfo info = it->second->info;
        if (deleted_only && !info.deleted) continue;
        if (!include_deleted && !deleted_only && info.deleted) continue;
        info.queued_jobs = it->second->queue.size();
        info.running_jobs = it->second->yielded.size();
        out.push_back(info);
    }
    return out;
}

int push_actor_table(Impl& impl, State* L, bool deleted_only) {
    std::vector<ActorInfo> infos = list_actor_infos(impl, deleted_only, false);
    impl.bound().createtable(
        L, static_cast<int>(std::min<std::size_t>(infos.size(), 10000)), 0);
    int table = impl.bound().gettop(L);
    int index = 1;
    for (const ActorInfo& info : infos) {
        push_actor(impl, L, info);
        impl.bound().rawseti(L, table, index++);
    }
    return 1;
}

int push_script_table(Impl& impl, State* L,
                      const std::vector<ScriptInfo>& scripts) {
    impl.bound().createtable(
        L, static_cast<int>(std::min<std::size_t>(scripts.size(), 10000)), 0);
    int table = impl.bound().gettop(L);
    int index = 1;
    for (const ScriptInfo& info : scripts) {
        push_script(impl, L, info);
        impl.bound().rawseti(L, table, index++);
    }
    return 1;
}

std::vector<ScriptInfo> scripts_for(Impl& impl,
                                    const std::shared_ptr<Actor>& actor,
                                    bool running_only, bool modules) {
    std::vector<ScriptInfo> out;
    if (modules && impl.hooks.list_modules &&
        impl.hooks.list_modules(actor->info.id, out)) {
        if (out.size() > impl.config.max_scripts_per_actor)
            out.resize(impl.config.max_scripts_per_actor);
        return out;
    }
    if (!modules && impl.hooks.list_scripts &&
        impl.hooks.list_scripts(actor->info.id, running_only, out)) {
        if (out.size() > impl.config.max_scripts_per_actor)
            out.resize(impl.config.max_scripts_per_actor);
        return out;
    }
    {
        std::lock_guard lock(impl.mutex);
        out = modules ? actor->modules : actor->scripts;
    }
    if (running_only && !modules) {
        std::vector<ScriptInfo> running;
        for (const ScriptInfo& info : out)
            if (info.running) running.push_back(info);
        std::lock_guard lock(impl.mutex);
        for (const std::shared_ptr<Job>& job : actor->yielded) {
            ScriptInfo info;
            info.id = job->ticket;
            info.actor_id = actor->info.id;
            info.name = job->chunkname;
            info.running = true;
            running.push_back(info);
        }
        return running;
    }
    return out;
}

std::shared_ptr<Job> make_job(Impl& impl, State* L,
                              const std::shared_ptr<Actor>& actor,
                              int source_index, int first_arg, bool sync) {
    if (impl.bound().type(L, source_index) != luau::kTypeString)
        fail(impl, L, sync ? "run_on_actor_sync requires actor and source"
                           : "actor and source expected");
    std::size_t source_len = 0;
    if (impl.bound().tolstring)
        impl.bound().tolstring(L, source_index, &source_len);
    if (source_len > impl.config.max_source_bytes)
        fail(impl, L, "actor job source is too large");
    auto job = std::make_shared<Job>();
    job->ticket = impl.next_ticket.fetch_add(1);
    if (!job->ticket) job->ticket = impl.next_ticket.fetch_add(1);
    if (!job->ticket) fail(impl, L, "actor job tickets are exhausted");
    job->actor_id = actor->info.id;
    job->source = check_string(impl, L, source_index);
    job->sync = sync;
    job->caller_heap = L;
    job->caller_thread = L;
    int count = std::max(0, impl.bound().gettop(L) - first_arg + 1);
    std::string error;
    if (!capture_args(impl, L, first_arg, count, job->args, error))
        fail(impl, L, error);
    return job;
}

int push_job_results(Impl& impl, State* L,
                     const std::shared_ptr<Job>& job) {
    if (job->stage != JobStage::Finished)
        return fail(impl, L, "actor job failed: " +
                                 (job->error.empty() ? std::string("actor job failed")
                                                     : job->error));
    std::string error;
    int count = push_values(impl, L, job->results, error);
    if (count < 0) return fail(impl, L, error);
    return count;
}

int submit_from_script(Impl& impl, State* L,
                       const std::shared_ptr<Actor>& actor, int source_index,
                       int first_arg, bool sync) {
    std::shared_ptr<Job> job =
        make_job(impl, L, actor, source_index, first_arg, sync);
    std::string error;
    if (!submit_job(impl, actor, job, error)) return fail(impl, L, error);
    if (!sync) {
        impl.bound().pushnumber(L, static_cast<double>(job->ticket));
        return 1;
    }
    bool own_worker = false;
    bool same_heap = false;
    {
        std::lock_guard lock(impl.mutex);
        own_worker = actor->own_state && actor->worker_started;
        same_heap = actor->info.state == L ||
                    (!actor->info.state && actor->info.created &&
                     impl.main_state == L);
    }
    if (own_worker) {
        std::unique_lock lock(impl.mutex);
        auto done = [&] {
            return job->stage == JobStage::Finished ||
                   job->stage == JobStage::Failed ||
                   job->stage == JobStage::Stopped;
        };
        if (impl.config.sync_timeout_ms) {
            if (!impl.changed.wait_for(
                    lock,
                    std::chrono::milliseconds(impl.config.sync_timeout_ms),
                    done)) {
                job->cancelled = true;
                lock.unlock();
                return fail(impl, L, "actor job cancelled");
            }
        } else {
            impl.changed.wait(lock, done);
        }
        lock.unlock();
        {
            std::lock_guard deliveries_lock(impl.mutex);
            impl.deliveries.erase(
                std::remove_if(impl.deliveries.begin(), impl.deliveries.end(),
                               [&](const Delivery& delivery) {
                                   return delivery.job == job;
                               }),
                impl.deliveries.end());
        }
        return push_job_results(impl, L, job);
    }
    if (same_heap) {
        auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(5);
        while (job->stage != JobStage::Finished &&
               job->stage != JobStage::Failed &&
               job->stage != JobStage::Stopped &&
               std::chrono::steady_clock::now() < deadline) {
            run_actor_work(impl, L, actor,
                           std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(50));
            if (job->stage == JobStage::Yielded)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        {
            std::lock_guard lock(impl.mutex);
            impl.deliveries.erase(
                std::remove_if(impl.deliveries.begin(), impl.deliveries.end(),
                               [&](const Delivery& delivery) {
                                   return delivery.job == job;
                               }),
                impl.deliveries.end());
        }
        if (job->stage == JobStage::Queued ||
            job->stage == JobStage::Yielded ||
            job->stage == JobStage::Running)
            return fail(impl, L, "actor reply cannot suspend the caller");
        return push_job_results(impl, L, job);
    }
    if (!yieldable(impl, L)) {
        job->cancelled = true;
        return fail(impl, L, "actor reply cannot suspend the caller");
    }
    job->caller_ref = anchor_current_thread(impl, L);
    if (job->caller_ref < 0) {
        job->cancelled = true;
        return fail(impl, L, "actor reply cannot suspend the caller");
    }
    job->caller_yielded = true;
    return impl.bound().yield(L, 0);
}

std::shared_ptr<Channel> channel_by_id(Impl& impl, uint32_t id,
                                       bool create) {
    if (!id) return nullptr;
    std::lock_guard lock(impl.mutex);
    auto it = impl.channels.find(id);
    if (it != impl.channels.end()) return it->second;
    if (!create) return nullptr;
    if (impl.channels.size() >= impl.config.max_channels) return nullptr;
    auto channel = std::make_shared<Channel>();
    channel->id = id;
    impl.channels.emplace(id, channel);
    if (id >= impl.next_channel_id)
        impl.next_channel_id = id == UINT32_MAX ? 1 : id + 1;
    return channel;
}

uint32_t allocate_channel(Impl& impl, const std::string& name,
                          std::string& error) {
    if (name.size() > impl.config.max_name_bytes) {
        error = "comm channel name is too long";
        return 0;
    }
    std::lock_guard lock(impl.mutex);
    if (!name.empty()) {
        auto it = impl.channel_names.find(name);
        if (it != impl.channel_names.end()) return it->second;
    }
    if (impl.channels.size() >= impl.config.max_channels) {
        error = "comm channel limit reached";
        return 0;
    }
    uint32_t id = impl.next_channel_id ? impl.next_channel_id : 1;
    while (impl.channels.count(id)) {
        id = id == UINT32_MAX ? 1 : id + 1;
    }
    impl.next_channel_id = id == UINT32_MAX ? 1 : id + 1;
    auto channel = std::make_shared<Channel>();
    channel->id = id;
    channel->name = name;
    impl.channels.emplace(id, channel);
    if (!name.empty()) impl.channel_names[name] = id;
    return id;
}

int push_channel(Impl& impl, State* L, uint32_t id) {
    std::string name;
    {
        std::lock_guard lock(impl.mutex);
        auto it = impl.channels.find(id);
        if (it != impl.channels.end()) name = it->second->name;
    }
    push_userdata(impl, L, UserdataKind::CommChannel, id, 0, name);
    return 1;
}

uint32_t channel_id_arg(Impl& impl, State* L, int index, bool& named,
                        std::string& name) {
    named = false;
    int type = impl.bound().type(L, index);
    if (type == luau::kTypeString) {
        named = true;
        name = check_string(impl, L, index);
        std::string error;
        uint32_t id = allocate_channel(impl, name, error);
        if (!id) fail(impl, L, error);
        return id;
    }
    if (type == luau::kTypeNumber) {
        double value = check_number(impl, L, index);
        if (!std::isfinite(value) || value < 1 || value > 4294967295.0 ||
            std::floor(value) != value)
            fail(impl, L, "channel id must be an integer");
        return static_cast<uint32_t>(value);
    }
    if (Userdata* data = as_userdata(impl, L, index)) {
        if (data->kind == UserdataKind::CommChannel)
            return static_cast<uint32_t>(data->id);
    }
    return fail(impl, L, "channel id must be an integer"), 0;
}

Userdata* check_userdata(Impl& impl, State* L, int index,
                         UserdataKind kind) {
    Userdata* data = as_userdata(impl, L, index);
    if (!data || data->kind != kind)
        fail(impl, L, std::string(kind_name(kind)) + " expected");
    return data;
}

int connect_channel(Impl& impl, State* L, bool once) {
    Userdata* data = check_userdata(impl, L, 1, UserdataKind::CommChannel);
    if (impl.bound().type(L, 2) != luau::kTypeFunction)
        return fail(impl, L,
                    "expected function, got " + type_name(impl, L, 2));
    if (!impl.bound().ref) return fail(impl, L, "registry is not bound");
    auto channel = channel_by_id(impl, static_cast<uint32_t>(data->id), true);
    if (!channel) return fail(impl, L, "comm channel limit reached");
    {
        std::lock_guard lock(impl.mutex);
        std::size_t live = 0;
        for (const auto& existing : channel->handlers)
            if (existing->enabled) ++live;
        if (live >= impl.config.max_handlers_per_channel)
            return fail(impl, L, "comm channel handler limit reached");
    }
    auto handler = std::make_shared<Handler>();
    handler->id = impl.next_handler_id.fetch_add(1);
    if (!handler->id) handler->id = impl.next_handler_id.fetch_add(1);
    handler->channel_id = channel->id;
    handler->heap = L;
    handler->once = once;
    impl.bound().pushvalue(L, 2);
    handler->ref = impl.bound().ref(L, -1);
    {
        std::lock_guard lock(impl.mutex);
        channel->handlers.push_back(handler);
    }
    Userdata* connection = push_userdata(impl, L, UserdataKind::Connection,
                                         handler->id, channel->id, "");
    connection->data = handler;
    return 1;
}

std::string fnv_hash(std::string_view data) {
    uint64_t hash = 1469598103934665603ULL;
    for (char c : data) {
        hash ^= static_cast<uint8_t>(c);
        hash *= 1099511628211ULL;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(hash));
    return buffer;
}

int dispatch_impl(Impl& impl, State* L, const std::string& key) {
    auto& api = impl.bound();
    if (key == "get_actors") return push_actor_table(impl, L, false);
    if (key == "get_deleted_actors") return push_actor_table(impl, L, true);
    if (key == "get_actor_states" || key == "get_actor_threads") {
        bool threads = key == "get_actor_threads";
        std::vector<ActorInfo> infos = list_actor_infos(impl, false, false);
        api.createtable(
            L, static_cast<int>(std::min<std::size_t>(infos.size(), 10000)), 0);
        int table = api.gettop(L);
        int index = 1;
        for (const ActorInfo& info : infos) {
            push_userdata(impl, L,
                          threads ? UserdataKind::ThreadHandle
                                  : UserdataKind::StateHandle,
                          info.id, info.id, info.name);
            api.rawseti(L, table, index++);
        }
        return 1;
    }
    if (key == "get_game_state") {
        push_userdata(impl, L, UserdataKind::StateHandle, 0, 0, "game");
        return 1;
    }
    if (key == "get_lua_state") {
        uint64_t id = 0;
        std::string name;
        if (api.type(L, 1) != luau::kTypeNone &&
            api.type(L, 1) != luau::kTypeNil) {
            std::shared_ptr<Actor> actor = resolve_actor(impl, L, 1, true);
            id = actor->info.id;
            name = actor->info.name;
        }
        push_userdata(impl, L, UserdataKind::StateHandle, id, id, name);
        return 1;
    }
    if (key == "get_current_actor" || key == "actorenv_get_current_actor") {
        uint64_t id = current_actor_id(impl, L);
        if (!id) {
            api.pushnil(L);
            return 1;
        }
        std::shared_ptr<Actor> actor = find_actor(impl, id);
        if (!actor) {
            api.pushnil(L);
            return 1;
        }
        return push_actor(impl, L, snapshot(impl, actor));
    }
    if (key == "is_parallel" || key == "actorenv_isparallel") {
        api.pushboolean(L, is_parallel(impl, L) ? 1 : 0);
        return 1;
    }
    if (key == "run_on_actor" || key == "run_on_actor_sync" ||
        key == "run_on_thread") {
        std::shared_ptr<Actor> actor = resolve_actor(impl, L, 1, true);
        return submit_from_script(impl, L, actor, 2, 3,
                                  key == "run_on_actor_sync");
    }
    if (key == "actor_new") {
        std::string name = capped_name(impl, opt_string(impl, L, 1, ""));
        std::string error;
        uint64_t id = 0;
        {
            std::lock_guard lock(impl.mutex);
            if (impl.actors.size() >= impl.config.max_actors)
                return fail(impl, L, "actor limit reached");
            id = impl.next_actor_id.fetch_add(1);
            while (!id || impl.actors.count(id))
                id = impl.next_actor_id.fetch_add(1);
        }
        auto actor = std::make_shared<Actor>();
        actor->info.id = id;
        actor->info.name = name;
        actor->info.created = true;
        actor->info.state = impl.main_state ? impl.main_state : L;
        if (impl.hooks.create_state) {
            State* state = impl.hooks.create_state(id, error);
            if (state) {
                actor->info.state = state;
                actor->info.parallel = true;
                actor->own_state = true;
            }
        }
        bool inserted = false;
        {
            std::lock_guard lock(impl.mutex);
            if (impl.actors.size() < impl.config.max_actors &&
                impl.actors.emplace(id, actor).second) {
                impl.actor_order.push_back(id);
                inserted = true;
            }
        }
        if (!inserted) {
            if (actor->own_state && impl.hooks.destroy_state)
                impl.hooks.destroy_state(actor->info.state, id);
            return fail(impl, L, "actor limit reached");
        }
        if (actor->own_state) start_worker(impl, actor);
        if (impl.hooks.on_actor_created)
            impl.hooks.on_actor_created(snapshot(impl, actor));
        push_userdata(impl, L, UserdataKind::ActorProxy, id, id, name);
        return 1;
    }
    if (key == "actorproxy_execute") {
        Userdata* data = check_userdata(impl, L, 1, UserdataKind::ActorProxy);
        std::shared_ptr<Actor> actor = find_actor(impl, data->id);
        if (!actor) return fail(impl, L, "actor is unavailable");
        return submit_from_script(impl, L, actor, 2, 3, false);
    }
    if (key == "actorproxy_getactors") return push_actor_table(impl, L, false);
    if (key == "get_actor_env") {
        std::shared_ptr<Actor> actor = resolve_actor(impl, L, 1, true);
        State* heap = nullptr;
        {
            std::lock_guard lock(impl.mutex);
            heap = actor->info.state;
        }
        if (heap == L || (!heap && actor->info.created)) {
            std::string error;
            if (!push_job_environment(impl, L, actor, error))
                return fail(impl, L, error);
            return 1;
        }
        MarshalValue snapshot_value;
        bool has_snapshot = false;
        {
            std::lock_guard lock(impl.mutex);
            has_snapshot = actor->has_env_snapshot;
            snapshot_value = actor->env_snapshot;
        }
        if (!has_snapshot) {
            api.createtable(L, 0, 0);
            return 1;
        }
        std::string error;
        if (!push_value(impl, L, snapshot_value, error, 0))
            return fail(impl, L, error);
        return 1;
    }
    if (key == "get_actor_scripts" || key == "get_actor_running_scripts" ||
        key == "getactorloadedmodules") {
        std::shared_ptr<Actor> actor = resolve_actor(impl, L, 1, true);
        bool modules = key == "getactorloadedmodules";
        bool running = key == "get_actor_running_scripts";
        return push_script_table(impl, L,
                                 scripts_for(impl, actor, running, modules));
    }
    if (key == "getscripthash") {
        if (impl.hooks.script_hash) {
            std::string hash;
            if (impl.hooks.script_hash(L, 1, hash)) {
                push_string(impl, L, hash);
                return 1;
            }
        }
        if (api.type(L, 1) == luau::kTypeString) {
            push_string(impl, L, fnv_hash(check_string(impl, L, 1)));
            return 1;
        }
        if (Userdata* data = as_userdata(impl, L, 1)) {
            push_string(impl, L,
                        fnv_hash(std::to_string(data->id) + ":" + data->name));
            return 1;
        }
        return fail(impl, L, "Actor or script expected");
    }
    if (key == "create_comm_channel") {
        bool named = false;
        std::string name;
        uint32_t id = 0;
        int type = api.type(L, 1);
        if (type == luau::kTypeNone || type == luau::kTypeNil) {
            std::string error;
            id = allocate_channel(impl, "", error);
            if (!id) return fail(impl, L, error);
        } else {
            id = channel_id_arg(impl, L, 1, named, name);
            if (!channel_by_id(impl, id, true))
                return fail(impl, L, "comm channel limit reached");
        }
        api.pushnumber(L, static_cast<double>(id));
        push_channel(impl, L, id);
        return 2;
    }
    if (key == "get_comm_channel" || key == "register_comm_channel") {
        bool named = false;
        std::string name;
        uint32_t id = channel_id_arg(impl, L, 1, named, name);
        if (!channel_by_id(impl, id, true))
            return fail(impl, L, key == "register_comm_channel"
                                     ? "comm channel registration failed"
                                     : "comm channel limit reached");
        return push_channel(impl, L, id);
    }
    if (key == "commchannel_connect") return connect_channel(impl, L, false);
    if (key == "commchannel_once") return connect_channel(impl, L, true);
    if (key == "commchannel_wait") {
        Userdata* data =
            check_userdata(impl, L, 1, UserdataKind::CommChannel);
        if (!yieldable(impl, L))
            return fail(impl, L, "CommChannel:Wait cannot yield in this thread");
        auto channel =
            channel_by_id(impl, static_cast<uint32_t>(data->id), true);
        if (!channel) return fail(impl, L, "comm channel limit reached");
        int waiter_ref = anchor_current_thread(impl, L);
        if (waiter_ref < 0)
            return fail(impl, L, "CommChannel:Wait cannot yield in this thread");
        bool waiter_full = false;
        {
            std::lock_guard lock(impl.mutex);
            if (channel->waiters.size() >=
                impl.config.max_waiters_per_channel) {
                waiter_full = true;
            } else {
                channel->waiters.push_back(
                    Waiter{channel->id, L, L, waiter_ref});
            }
        }
        if (waiter_full) {
            release_thread_ref(impl, L, waiter_ref);
            return fail(impl, L, "comm channel waiter limit reached");
        }
        return api.yield(L, 0);
    }
    if (key == "commchannel_disconnect") {
        Userdata* data =
            check_userdata(impl, L, 1, UserdataKind::CommChannel);
        auto channel =
            channel_by_id(impl, static_cast<uint32_t>(data->id), false);
        if (channel) {
            std::vector<std::shared_ptr<Handler>> removed;
            {
                std::lock_guard lock(impl.mutex);
                removed = channel->handlers;
                for (const std::shared_ptr<Handler>& handler : removed)
                    handler->enabled = false;
                channel->handlers.clear();
            }
            queue_handler_cleanup(impl, L, std::move(removed));
        }
        return 0;
    }
    if (key == "commchannel_fire") {
        Userdata* data =
            check_userdata(impl, L, 1, UserdataKind::CommChannel);
        std::vector<MarshalValue> args;
        std::string error;
        int count = std::max(0, api.gettop(L) - 1);
        if (!capture_args(impl, L, 2, count, args, error))
            return fail(impl, L, error);
        if (!fire_channel(impl, static_cast<uint32_t>(data->id),
                          std::move(args), L, error))
            return fail(impl, L, error);
        return 0;
    }
    if (key == "connection_disconnect") {
        Userdata* data = check_userdata(impl, L, 1, UserdataKind::Connection);
        auto handler = std::static_pointer_cast<Handler>(data->data);
        if (handler) {
            handler->enabled = false;
            auto channel = channel_by_id(impl, handler->channel_id, false);
            if (channel) {
                std::lock_guard lock(impl.mutex);
                channel->handlers.erase(
                    std::remove(channel->handlers.begin(),
                                channel->handlers.end(), handler),
                    channel->handlers.end());
            }
            queue_handler_cleanup(impl, L, {handler});
        }
        return 0;
    }
    return fail(impl, L, key + " is not available in this build");
}

std::shared_ptr<Impl> require_impl(State* L) {
    std::shared_ptr<Impl> impl = active_impl();
    if (!L || !impl || !impl->ready()) return nullptr;
    return impl;
}

std::string upvalue_key(Impl& impl, State* L) {
    std::size_t len = 0;
    const char* text = impl.bound().tolstring
                           ? impl.bound().tolstring(
                                 L, luau::upvalue_index(1), &len)
                           : nullptr;
    return std::string(text ? text : "", text ? len : 0);
}

int dispatch(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    return dispatch_impl(*impl, L, upvalue_key(*impl, L));
}

int dispatch_continuation(State* L, int status) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    if (status != luau::kOk) return impl->bound().raise(L);
    return impl->bound().gettop(L);
}

int actorenv_get_current_actor(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    return dispatch_impl(*impl, L, "actorenv_get_current_actor");
}

int actorenv_isparallel(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    return dispatch_impl(*impl, L, "actorenv_isparallel");
}

int actorenv_getgenv(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    uint64_t id = current_actor_id(*impl, L);
    std::shared_ptr<Actor> actor = id ? find_actor(*impl, id) : nullptr;
    if (!actor) {
        impl->bound().pushvalue(L, luau::kGlobalsIndex);
        return 1;
    }
    std::string error;
    if (!push_job_environment(*impl, L, actor, error))
        return fail(*impl, L, error);
    return 1;
}

int actorenv_loadstring(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    std::string source = check_string(*impl, L, 1);
    if (source.size() > impl->config.max_source_bytes)
        return fail(*impl, L, "source is too large");
    std::string chunkname = opt_string(*impl, L, 2, "=Eclipse");
    if (chunkname.size() > 1024) chunkname.resize(1024);
    uint64_t id = current_actor_id(*impl, L);
    std::shared_ptr<Actor> actor = id ? find_actor(*impl, id) : nullptr;
    std::string error;
    int env_index = 0;
    if (actor) {
        if (!push_job_environment(*impl, L, actor, error))
            return fail(*impl, L, error);
        env_index = impl->bound().gettop(L);
    }
    bool loaded = false;
    if (impl->hooks.load_source) {
        loaded = impl->hooks.load_source(L, source, chunkname, env_index,
                                         error);
    } else if (impl->luau_runtime) {
        loaded = impl->luau_runtime->load_source(L, source, chunkname,
                                                 env_index, error);
    } else {
        error = "compiler is not bound";
    }
    if (env_index) impl->bound().remove(L, env_index);
    if (!loaded) {
        impl->bound().pushnil(L);
        push_string(*impl, L, error);
        return 2;
    }
    return 1;
}

int userdata_index(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    Userdata* data = as_userdata(*impl, L, 1);
    if (!data) return fail(*impl, L, "userdata expected");
    std::string key = check_string(*impl, L, 2);
    auto method = [&](const char* name, const char* dispatch_key) {
        push_function(*impl, L, dispatch, name, dispatch_key,
                      dispatch_continuation);
        return 1;
    };
    switch (data->kind) {
        case UserdataKind::CommChannel:
            if (key == "Connect") return method("Connect", "commchannel_connect");
            if (key == "Once") return method("Once", "commchannel_once");
            if (key == "Wait") return method("Wait", "commchannel_wait");
            if (key == "Disconnect")
                return method("Disconnect", "commchannel_disconnect");
            if (key == "Fire") return method("Fire", "commchannel_fire");
            if (key == "Id") {
                impl->bound().pushnumber(L, static_cast<double>(data->id));
                return 1;
            }
            if (key == "Name") {
                push_string(*impl, L, data->name);
                return 1;
            }
            break;
        case UserdataKind::Connection:
            if (key == "Disconnect")
                return method("Disconnect", "connection_disconnect");
            if (key == "Connected") {
                auto handler =
                    std::static_pointer_cast<Handler>(data->data);
                impl->bound().pushboolean(
                    L, handler && handler->enabled ? 1 : 0);
                return 1;
            }
            break;
        case UserdataKind::ActorProxy:
            if (key == "Execute") return method("Execute", "actorproxy_execute");
            if (key == "GetActors")
                return method("GetActors", "actorproxy_getactors");
            if (key == "Id") {
                impl->bound().pushnumber(L, static_cast<double>(data->id));
                return 1;
            }
            if (key == "Name") {
                push_string(*impl, L, data->name);
                return 1;
            }
            if (key == "Deleted") {
                std::shared_ptr<Actor> actor = find_actor(*impl, data->id);
                bool deleted = true;
                if (actor) {
                    std::lock_guard lock(impl->mutex);
                    deleted = actor->info.deleted;
                }
                impl->bound().pushboolean(L, deleted ? 1 : 0);
                return 1;
            }
            break;
        case UserdataKind::ThreadHandle:
        case UserdataKind::StateHandle:
            if (key == "Id" || key == "ActorId") {
                impl->bound().pushnumber(L, static_cast<double>(data->id));
                return 1;
            }
            if (key == "Name") {
                push_string(*impl, L, data->name);
                return 1;
            }
            break;
        case UserdataKind::ScriptProxy:
            if (key == "Name") {
                push_string(*impl, L, data->name);
                return 1;
            }
            if (key == "Id") {
                impl->bound().pushnumber(L, static_cast<double>(data->id));
                return 1;
            }
            break;
    }
    impl->bound().pushnil(L);
    return 1;
}

int userdata_newindex(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    return fail(*impl, L, "attempt to modify a locked userdata");
}

int userdata_tostring(State* L) {
    auto impl = require_impl(L);
    if (!impl) return 0;
    Userdata* data = as_userdata(*impl, L, 1);
    if (!data) {
        push_string(*impl, L, "userdata");
        return 1;
    }
    std::string text = kind_name(data->kind);
    if (!data->name.empty()) text += ": " + data->name;
    else if (data->id) text += ": " + std::to_string(data->id);
    push_string(*impl, L, text);
    return 1;
}

const std::map<std::string, std::string>& aliases() {
    static const std::map<std::string, std::string> table = {
        {"get_actors", "get_actors"},
        {"getactors", "get_actors"},
        {"get_deleted_actors", "get_deleted_actors"},
        {"getdeletedactors", "get_deleted_actors"},
        {"get_actor_states", "get_actor_states"},
        {"getactorstates", "get_actor_states"},
        {"get_actor_threads", "get_actor_threads"},
        {"getactorthreads", "get_actor_threads"},
        {"get_game_state", "get_game_state"},
        {"getgamestate", "get_game_state"},
        {"get_lua_state", "get_lua_state"},
        {"getluastate", "get_lua_state"},
        {"get_actor_env", "get_actor_env"},
        {"getactorenv", "get_actor_env"},
        {"get_actor_scripts", "get_actor_scripts"},
        {"getactorscripts", "get_actor_scripts"},
        {"get_actor_running_scripts", "get_actor_running_scripts"},
        {"getactorrunningscripts", "get_actor_running_scripts"},
        {"getactorloadedmodules", "getactorloadedmodules"},
        {"get_actor_loaded_modules", "getactorloadedmodules"},
        {"run_on_actor", "run_on_actor"},
        {"runonactor", "run_on_actor"},
        {"run_on_actor_sync", "run_on_actor_sync"},
        {"runonactorsync", "run_on_actor_sync"},
        {"run_on_thread", "run_on_thread"},
        {"runonthread", "run_on_thread"},
        {"is_parallel", "is_parallel"},
        {"isparallel", "is_parallel"},
        {"get_current_actor", "get_current_actor"},
        {"actorenv_get_current_actor", "actorenv_get_current_actor"},
        {"actorenv_isparallel", "actorenv_isparallel"},
        {"actor_new", "actor_new"},
        {"actorproxy_execute", "actorproxy_execute"},
        {"actorproxy_getactors", "actorproxy_getactors"},
        {"create_comm_channel", "create_comm_channel"},
        {"createcommchannel", "create_comm_channel"},
        {"get_comm_channel", "get_comm_channel"},
        {"getcommchannel", "get_comm_channel"},
        {"register_comm_channel", "register_comm_channel"},
        {"commchannel_connect", "commchannel_connect"},
        {"commchannel_once", "commchannel_once"},
        {"commchannel_wait", "commchannel_wait"},
        {"commchannel_disconnect", "commchannel_disconnect"},
        {"commchannel_fire", "commchannel_fire"},
        {"getscripthash", "getscripthash"},
    };
    return table;
}

bool install_into(Impl& impl, State* L, int table_index,
                  std::string& error) {
    if (!impl.ready()) {
        error = "actor installation failed: Luau stack API is not bound";
        return false;
    }
    int table = absolute_index(impl, L, table_index);
    struct Entry {
        const char* name;
        const char* key;
    };
    static const Entry entries[] = {
        {"run_on_actor", "run_on_actor"},
        {"runonactor", "run_on_actor"},
        {"run_on_actor_sync", "run_on_actor_sync"},
        {"runonactorsync", "run_on_actor_sync"},
        {"run_on_thread", "run_on_thread"},
        {"runonthread", "run_on_thread"},
        {"get_actors", "get_actors"},
        {"getactors", "get_actors"},
        {"get_deleted_actors", "get_deleted_actors"},
        {"getdeletedactors", "get_deleted_actors"},
        {"get_actor_states", "get_actor_states"},
        {"getactorstates", "get_actor_states"},
        {"get_actor_threads", "get_actor_threads"},
        {"getactorthreads", "get_actor_threads"},
        {"get_game_state", "get_game_state"},
        {"getgamestate", "get_game_state"},
        {"get_lua_state", "get_lua_state"},
        {"getluastate", "get_lua_state"},
        {"get_actor_env", "get_actor_env"},
        {"getactorenv", "get_actor_env"},
        {"get_actor_scripts", "get_actor_scripts"},
        {"getactorscripts", "get_actor_scripts"},
        {"get_actor_running_scripts", "get_actor_running_scripts"},
        {"getactorrunningscripts", "get_actor_running_scripts"},
        {"getactorloadedmodules", "getactorloadedmodules"},
        {"get_actor_loaded_modules", "getactorloadedmodules"},
        {"get_current_actor", "get_current_actor"},
        {"is_parallel", "is_parallel"},
        {"isparallel", "is_parallel"},
        {"create_comm_channel", "create_comm_channel"},
        {"createcommchannel", "create_comm_channel"},
        {"get_comm_channel", "get_comm_channel"},
        {"getcommchannel", "get_comm_channel"},
        {"register_comm_channel", "register_comm_channel"},
        {"getscripthash", "getscripthash"},
    };
    for (const Entry& entry : entries) {
        bool sync = std::string(entry.key) == "run_on_actor_sync";
        push_function(impl, L, dispatch, entry.name, entry.key,
                      sync ? dispatch_continuation : nullptr);
        set_field(impl, L, table, entry.name);
    }
    impl.bound().createtable(L, 0, 1);
    int actor_table = impl.bound().gettop(L);
    push_function(impl, L, dispatch, "new", "actor_new");
    set_field(impl, L, actor_table, "new");
    impl.bound().pushvalue(L, actor_table);
    set_field(impl, L, table, "Actor");
    impl.bound().settop(L, actor_table - 1);
    impl.bound().createtable(L, 0, 5);
    int actorenv = impl.bound().gettop(L);
    push_function(impl, L, actorenv_get_current_actor, "get_current_actor",
                  "actorenv_get_current_actor");
    set_field(impl, L, actorenv, "get_current_actor");
    push_function(impl, L, actorenv_isparallel, "isparallel",
                  "actorenv_isparallel");
    set_field(impl, L, actorenv, "isparallel");
    push_function(impl, L, actorenv_getgenv, "getgenv", "actorenv_getgenv");
    set_field(impl, L, actorenv, "getgenv");
    push_function(impl, L, actorenv_getgenv, "getrenv", "actorenv_getgenv");
    set_field(impl, L, actorenv, "getrenv");
    push_function(impl, L, actorenv_loadstring, "loadstring",
                  "actorenv_loadstring");
    set_field(impl, L, actorenv, "loadstring");
    impl.bound().pushvalue(L, actorenv);
    set_field(impl, L, table, "actorenv");
    impl.bound().pushvalue(L, actorenv);
    set_field(impl, L, luau::kRegistryIndex, "eclipse.actorenv");
    impl.bound().settop(L, actorenv - 1);
    error.clear();
    return true;
}

std::string json_escape(const std::string& text) {
    std::string out;
    for (char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

}

const char* stage_name(JobStage stage) {
    switch (stage) {
        case JobStage::Queued: return "queued";
        case JobStage::Starting: return "starting";
        case JobStage::Running: return "running";
        case JobStage::Yielded: return "yielded";
        case JobStage::Finished: return "finished";
        case JobStage::Failed: return "failed";
        case JobStage::Stopped: return "stopped";
    }
    return "unknown";
}

const char* cause_name(Cause cause) {
    switch (cause) {
        case Cause::None: return "";
        case Cause::Cancelled: return "actor job cancelled";
        case Cause::Destroyed: return "actor destroyed";
        case Cause::HeapClosed: return "actor heap closed";
        case Cause::ThreadGone: return "actor thread is gone";
        case Cause::TickDead: return "actor tick is dead";
        case Cause::FailedToStart: return "actor job failed to start";
        case Cause::Abandoned: return "actor job abandoned";
        case Cause::QueueFull: return "actor job queue is full";
        case Cause::TargetUnavailable: return "actor job target is unavailable";
    }
    return "";
}

Runtime::Runtime() : impl_(std::make_shared<detail::RuntimeImpl>()) {}
Runtime::~Runtime() = default;

void Runtime::configure(luau::BoundApi* api, luau::Runtime* luau_runtime,
                        HostHooks hooks, Config config) {
    config.max_queue_per_actor =
        std::clamp<std::size_t>(config.max_queue_per_actor, 1, 4096);
    config.max_channels =
        std::clamp<std::size_t>(config.max_channels, 1, 8192);
    config.max_history = std::clamp<std::size_t>(config.max_history, 0, 8192);
    config.max_string_bytes =
        std::clamp<std::size_t>(config.max_string_bytes, 1024, 16u << 20);
    config.max_table_entries =
        std::clamp<std::size_t>(config.max_table_entries, 1, 65536);
    config.max_marshal_nodes =
        std::clamp<std::size_t>(config.max_marshal_nodes, 1, 262144);
    config.max_marshal_depth = std::clamp(config.max_marshal_depth, 1, 64);
    config.max_actors = std::clamp<std::size_t>(config.max_actors, 1, 4096);
    config.max_marshal_bytes =
        std::clamp<std::size_t>(config.max_marshal_bytes, 4096, 64u << 20);
    config.max_source_bytes =
        std::clamp<std::size_t>(config.max_source_bytes, 4096, 64u << 20);
    config.max_name_bytes =
        std::clamp<std::size_t>(config.max_name_bytes, 16, 4096);
    config.max_handlers_per_channel = std::clamp<std::size_t>(
        config.max_handlers_per_channel, 1, 8192);
    config.max_waiters_per_channel =
        std::clamp<std::size_t>(config.max_waiters_per_channel, 1, 8192);
    config.max_deliveries =
        std::clamp<std::size_t>(config.max_deliveries, 16, 65536);
    config.max_scripts_per_actor =
        std::clamp<std::size_t>(config.max_scripts_per_actor, 1, 100000);
    config.default_tick_budget_ms =
        std::clamp(config.default_tick_budget_ms, 1u, 1000u);
    bool same_api = false;
    {
        std::lock_guard lock(impl_->mutex);
        same_api = impl_->api != nullptr && impl_->api == api &&
                   impl_->luau_runtime == luau_runtime;
        if (same_api) {
            impl_->config = config;
        }
    }
    if (same_api) {
        set_active_impl(impl_);
        return;
    }
    if (impl_->api) shutdown();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->api = api;
        impl_->luau_runtime = luau_runtime;
        impl_->hooks = std::move(hooks);
        impl_->config = config;
        impl_->stopping = false;
    }
    set_active_impl(impl_);
}

bool Runtime::configured() const { return impl_->ready(); }

void Runtime::set_main_state(State* L) {
    impl_->main_state = L;
    if (L) {
        std::lock_guard lock(impl_->mutex);
        if (!impl_->heap_actor.count(L)) impl_->heap_actor[L] = 0;
    }
}

State* Runtime::main_state() const { return impl_->main_state; }

bool Runtime::install(State* L, std::string& error) {
    if (!L || !impl_->ready()) {
        error = "actor installation failed: Luau stack API is not bound";
        return false;
    }
    if (!impl_->main_state) set_main_state(L);
    impl_->bound().pushvalue(L, luau::kGlobalsIndex);
    int globals = impl_->bound().gettop(L);
    bool ok = install_into(*impl_, L, globals, error);
    impl_->bound().settop(L, globals - 1);
    return ok;
}

bool Runtime::install_job_environment(State* L, int env_index,
                                      uint64_t actor_id, std::string& error) {
    if (!L || !impl_->ready() ||
        impl_->bound().type(L, env_index) != luau::kTypeTable) {
        error = "actor environment installation failed";
        return false;
    }
    return actors_runtime::install_job_environment(*impl_, L, env_index,
                                                   actor_id, error);
}

bool Runtime::handles(std::string_view name) const {
    return aliases().count(std::string(name)) != 0;
}

bool Runtime::host_call(State* L, const std::string& name,
                        std::string& error) {
    auto it = aliases().find(name);
    if (it == aliases().end()) {
        error.clear();
        return false;
    }
    if (!L || !impl_->ready()) {
        error = name + " is not available in this build: actor runtime is not configured";
        return false;
    }
    if (!impl_->main_state) set_main_state(L);
    impl_->last_host_result = dispatch_impl(*impl_, L, it->second);
    error.clear();
    return true;
}

int Runtime::last_host_result() const { return impl_->last_host_result; }

uint64_t Runtime::observe_actor(ActorInfo info) {
    info.name = capped_name(*impl_, std::move(info.name));
    if (!info.id) {
        info.id = info.instance
                      ? static_cast<uint64_t>(
                            reinterpret_cast<uintptr_t>(info.instance))
                      : impl_->next_actor_id.fetch_add(1);
        if (!info.id) info.id = impl_->next_actor_id.fetch_add(1);
    }
    bool fresh = false;
    std::shared_ptr<Actor> actor;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->actors.find(info.id);
        if (it == impl_->actors.end()) {
            if (impl_->actors.size() >= impl_->config.max_actors) return 0;
            actor = std::make_shared<Actor>();
            actor->info = info;
            if (!impl_->actors.emplace(info.id, actor).second) return 0;
            impl_->actor_order.push_back(info.id);
            fresh = true;
        } else {
            actor = it->second;
            ActorInfo& current = actor->info;
            bool resurrectable =
                !current.deleted || !actor->own_state ||
                actor->worker_running;
            if (info.instance) current.instance = info.instance;
            if (info.state && !actor->state_destroyed)
                current.state = info.state;
            if (info.thread) current.thread = info.thread;
            if (!info.name.empty()) current.name = info.name;
            current.parallel = info.parallel;
            if (resurrectable) {
                current.deleted = false;
                actor->stopping = false;
            }
        }
        if (info.state) impl_->heap_actor[info.state] = info.id;
        if (info.thread) impl_->thread_actor[info.thread] = info.id;
    }
    if (fresh && impl_->hooks.on_actor_created)
        impl_->hooks.on_actor_created(snapshot(*impl_, actor));
    impl_->changed.notify_all();
    return info.id;
}

uint64_t Runtime::create_actor(const std::string& name, std::string& error) {
    uint64_t id = 0;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->actors.size() >= impl_->config.max_actors) {
            error = "actor limit reached";
            return 0;
        }
        id = impl_->next_actor_id.fetch_add(1);
        while (!id || impl_->actors.count(id))
            id = impl_->next_actor_id.fetch_add(1);
    }
    auto actor = std::make_shared<Actor>();
    actor->info.id = id;
    actor->info.name = capped_name(*impl_, name);
    actor->info.created = true;
    actor->info.state = impl_->main_state;
    if (impl_->hooks.create_state) {
        State* state = impl_->hooks.create_state(id, error);
        if (state) {
            actor->info.state = state;
            actor->info.parallel = true;
            actor->own_state = true;
        }
    }
    bool inserted = false;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->actors.size() < impl_->config.max_actors &&
            impl_->actors.emplace(id, actor).second) {
            impl_->actor_order.push_back(id);
            inserted = true;
        }
    }
    if (!inserted) {
        if (actor->own_state && impl_->hooks.destroy_state)
            impl_->hooks.destroy_state(actor->info.state, id);
        error = "actor limit reached";
        return 0;
    }
    if (actor->own_state) start_worker(*impl_, actor);
    if (impl_->hooks.on_actor_created)
        impl_->hooks.on_actor_created(snapshot(*impl_, actor));
    error.clear();
    return id;
}

void Runtime::observe_thread(State* thread, uint64_t actor_id, bool parallel) {
    if (!thread || !actor_id) return;
    std::shared_ptr<Actor> actor = find_actor(*impl_, actor_id);
    if (!actor) {
        ActorInfo info;
        info.id = actor_id;
        info.thread = thread;
        info.state = thread;
        info.parallel = parallel;
        observe_actor(info);
        return;
    }
    std::lock_guard lock(impl_->mutex);
    impl_->thread_actor[thread] = actor_id;
    actor->info.thread = thread;
    if (!actor->info.state && !actor->state_destroyed)
        actor->info.state = thread;
    actor->info.parallel = parallel;
    if (!actor->own_state || actor->worker_running)
        actor->info.deleted = false;
}

void Runtime::actor_destroyed(uint64_t actor_id) {
    std::shared_ptr<Actor> actor = find_actor(*impl_, actor_id);
    if (!actor) return;
    std::deque<std::shared_ptr<Job>> queued;
    std::vector<std::shared_ptr<Job>> yielded;
    {
        std::lock_guard lock(impl_->mutex);
        actor->info.deleted = true;
        actor->stopping = true;
        queued = std::move(actor->queue);
        yielded = std::move(actor->yielded);
        actor->queue.clear();
        actor->yielded.clear();
        if (actor->info.thread) impl_->thread_actor.erase(actor->info.thread);
    }
    impl_->changed.notify_all();
    for (const std::shared_ptr<Job>& job : queued)
        finish_job(*impl_, job, JobStage::Stopped, Cause::Destroyed,
                   "actor job cancelled: the actor is gone");
    for (const std::shared_ptr<Job>& job : yielded)
        finish_job(*impl_, job, JobStage::Stopped, Cause::Destroyed,
                   "actor job cancelled: the actor is gone");
    if (impl_->hooks.on_actor_destroyed)
        impl_->hooks.on_actor_destroyed(snapshot(*impl_, actor));
}

void Runtime::heap_closed(State* L) {
    if (!L) return;
    std::vector<uint64_t> doomed;
    {
        std::lock_guard lock(impl_->mutex);
        for (const auto& [id, actor] : impl_->actors) {
            if (actor->info.state == L && !actor->own_state)
                doomed.push_back(id);
        }
        impl_->heap_actor.erase(L);
        for (auto it = impl_->thread_actor.begin();
             it != impl_->thread_actor.end();) {
            if (it->first == L) it = impl_->thread_actor.erase(it);
            else ++it;
        }
        for (const auto& [id, actor] : impl_->actors) {
            (void)id;
            actor->env_refs.erase(L);
            if (actor->info.thread == L) actor->info.thread = nullptr;
            if (actor->info.state == L && actor->own_state) {
                actor->info.deleted = true;
                actor->stopping = true;
            }
        }
        impl_->deliveries.erase(
            std::remove_if(impl_->deliveries.begin(), impl_->deliveries.end(),
                           [&](const Delivery& delivery) {
                               return delivery.heap == L ||
                                      delivery.thread == L;
                           }),
            impl_->deliveries.end());
        for (const auto& [id, channel] : impl_->channels) {
            channel->handlers.erase(
                std::remove_if(channel->handlers.begin(),
                               channel->handlers.end(),
                               [&](const std::shared_ptr<Handler>& handler) {
                                   return handler->heap == L;
                               }),
                channel->handlers.end());
            channel->waiters.erase(
                std::remove_if(channel->waiters.begin(),
                               channel->waiters.end(),
                               [&](const Waiter& waiter) {
                                   return waiter.heap == L;
                               }),
                channel->waiters.end());
        }
    }
    impl_->changed.notify_all();
    for (uint64_t id : doomed) actor_destroyed(id);
    if (impl_->main_state == L) impl_->main_state = nullptr;
}

void Runtime::note_script(ScriptInfo script) {
    std::shared_ptr<Actor> actor = find_actor(*impl_, script.actor_id);
    if (!actor) return;
    script.name = capped_name(*impl_, std::move(script.name));
    std::lock_guard lock(impl_->mutex);
    if (actor->scripts.size() < impl_->config.max_scripts_per_actor)
        actor->scripts.push_back(std::move(script));
}

void Runtime::note_module(ScriptInfo module) {
    std::shared_ptr<Actor> actor = find_actor(*impl_, module.actor_id);
    if (!actor) return;
    module.name = capped_name(*impl_, std::move(module.name));
    std::lock_guard lock(impl_->mutex);
    if (actor->modules.size() < impl_->config.max_scripts_per_actor)
        actor->modules.push_back(std::move(module));
}

bool Runtime::submit(uint64_t actor_id, std::string source,
                     std::vector<MarshalValue> args, uint64_t& ticket,
                     std::string& error) {
    std::shared_ptr<Actor> actor = find_actor(*impl_, actor_id);
    if (!actor) {
        error = "actor is unavailable";
        return false;
    }
    if (source.size() > impl_->config.max_source_bytes ||
        args.size() > 4096) {
        error = "actor job source is too large";
        return false;
    }
    {
        std::size_t nodes = 0;
        std::size_t bytes = 0;
        for (const MarshalValue& value : args)
            if (!validate_marshal(*impl_, value, 0, nodes, bytes, error))
                return false;
    }
    auto job = std::make_shared<Job>();
    job->ticket = impl_->next_ticket.fetch_add(1);
    if (!job->ticket) job->ticket = impl_->next_ticket.fetch_add(1);
    if (!job->ticket) {
        error = "actor job tickets are exhausted";
        return false;
    }
    job->actor_id = actor_id;
    job->source = std::move(source);
    job->args = std::move(args);
    ticket = job->ticket;
    return submit_job(*impl_, actor, job, error);
}

bool Runtime::cancel(uint64_t ticket) {
    std::shared_ptr<Job> job;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->live_jobs.find(ticket);
        if (it == impl_->live_jobs.end()) return false;
        job = it->second;
        job->cancelled = true;
    }
    impl_->changed.notify_all();
    return true;
}

int Runtime::tick(State* L, unsigned budget_ms) {
    if (!L || !impl_->ready()) return 0;
    if (!budget_ms) budget_ms = impl_->config.default_tick_budget_ms;
    budget_ms = std::min(budget_ms, 1000u);
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(budget_ms);
    int total = deliver_pending(*impl_, L, deadline);
    std::vector<std::shared_ptr<Actor>> mine;
    {
        std::lock_guard lock(impl_->mutex);
        for (uint64_t id : impl_->actor_order) {
            auto it = impl_->actors.find(id);
            if (it == impl_->actors.end()) continue;
            const std::shared_ptr<Actor>& actor = it->second;
            if (actor->info.deleted || actor->own_state) continue;
            bool on_heap = actor->info.state == L ||
                           actor->info.thread == L ||
                           (!actor->info.state && actor->info.created &&
                            impl_->main_state == L);
            if (on_heap) mine.push_back(actor);
        }
    }
    for (const std::shared_ptr<Actor>& actor : mine) {
        if (std::chrono::steady_clock::now() >= deadline) break;
        {
            std::lock_guard lock(impl_->mutex);
            if (!actor->info.created) impl_->heap_actor[L] = actor->info.id;
            if (!actor->info.state) actor->info.state = L;
        }
        total += run_actor_work(*impl_, L, actor, deadline);
        capture_env_snapshot(*impl_, L, actor);
    }
    total += deliver_pending(*impl_, L, deadline);
    return total;
}

void Runtime::shutdown() {
    std::vector<uint64_t> ids;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->stopping = true;
        ids = impl_->actor_order;
    }
    impl_->changed.notify_all();
    for (uint64_t id : ids) actor_destroyed(id);
    std::lock_guard lock(impl_->mutex);
    impl_->channels.clear();
    impl_->channel_names.clear();
    impl_->deliveries.clear();
}

void Runtime::reset_session() {
    shutdown();
    std::lock_guard lock(impl_->mutex);
    ++impl_->generation;
    if (!impl_->generation) ++impl_->generation;
    impl_->stopping = false;
    impl_->actors.clear();
    impl_->actor_order.clear();
    impl_->thread_actor.clear();
    impl_->heap_actor.clear();
    impl_->live_jobs.clear();
    impl_->history.clear();
    impl_->deliveries.clear();
    impl_->channels.clear();
    impl_->channel_names.clear();
    impl_->main_state = nullptr;
}

std::vector<ActorInfo> Runtime::actors(bool include_deleted) {
    return list_actor_infos(*impl_, false, include_deleted);
}

std::vector<JobInfo> Runtime::jobs() const {
    std::vector<JobInfo> out;
    std::lock_guard lock(impl_->mutex);
    for (const auto& [ticket, job] : impl_->live_jobs) {
        JobInfo info;
        info.ticket = ticket;
        info.actor_id = job->actor_id;
        info.stage = job->stage;
        info.cause = job->cause;
        info.sync = job->sync;
        info.error = job->error;
        out.push_back(info);
    }
    std::sort(out.begin(), out.end(),
              [](const JobInfo& a, const JobInfo& b) {
                  return a.ticket < b.ticket;
              });
    return out;
}

std::string Runtime::status_json() const {
    std::lock_guard lock(impl_->mutex);
    std::size_t live = 0;
    std::size_t deleted = 0;
    std::size_t queued = 0;
    std::size_t yielded = 0;
    std::string out = "{\"actors\":[";
    bool first = true;
    for (uint64_t id : impl_->actor_order) {
        auto it = impl_->actors.find(id);
        if (it == impl_->actors.end()) continue;
        const Actor& actor = *it->second;
        if (actor.info.deleted) ++deleted;
        else ++live;
        queued += actor.queue.size();
        yielded += actor.yielded.size();
        if (!first) out += ",";
        first = false;
        out += "{\"id\":" + std::to_string(actor.info.id);
        out += ",\"name\":\"" + json_escape(actor.info.name) + "\"";
        out += ",\"parallel\":";
        out += actor.info.parallel ? "true" : "false";
        out += ",\"deleted\":";
        out += actor.info.deleted ? "true" : "false";
        out += ",\"created\":";
        out += actor.info.created ? "true" : "false";
        out += ",\"queued\":" + std::to_string(actor.queue.size());
        out += ",\"yielded\":" + std::to_string(actor.yielded.size());
        out += "}";
    }
    out += "],\"live\":" + std::to_string(live);
    out += ",\"deleted\":" + std::to_string(deleted);
    out += ",\"queued\":" + std::to_string(queued);
    out += ",\"yielded\":" + std::to_string(yielded);
    out += ",\"channels\":" + std::to_string(impl_->channels.size());
    out += ",\"deliveries\":" + std::to_string(impl_->deliveries.size());
    out += "}";
    return out;
}

uint64_t Runtime::current_actor(State* L) const {
    return current_actor_id(*impl_, L);
}

bool Runtime::is_parallel(State* L) const {
    return actors_runtime::is_parallel(*impl_, L);
}

bool Runtime::capture_value(State* L, int index, MarshalValue& out,
                            std::string& error) const {
    if (!L || !impl_->ready()) {
        error = "actor runtime is not configured";
        return false;
    }
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    return actors_runtime::capture_value(*impl_, L, index, out, error, 0,
                                         nodes, bytes, false);
}

bool Runtime::push_value(State* L, const MarshalValue& value,
                         std::string& error) const {
    if (!L || !impl_->ready()) {
        error = "actor runtime is not configured";
        return false;
    }
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    if (!validate_marshal(*impl_, value, 0, nodes, bytes, error)) return false;
    return actors_runtime::push_value(*impl_, L, value, error, 0);
}

uint32_t Runtime::create_channel(const std::string& name,
                                 std::string& error) {
    if (name.size() > impl_->config.max_name_bytes) {
        error = "comm channel name is too long";
        return 0;
    }
    return allocate_channel(*impl_, name, error);
}

bool Runtime::fire_channel(uint32_t id, std::vector<MarshalValue> args,
                           State* from_heap, std::string& error) {
    if (!id || args.size() > 4096) {
        error = "channel event unavailable";
        return false;
    }
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    for (const MarshalValue& value : args)
        if (!validate_marshal(*impl_, value, 0, nodes, bytes, error))
            return false;
    return actors_runtime::fire_channel(*impl_, id, std::move(args),
                                        from_heap, error);
}

Runtime& runtime() {
    static Runtime instance;
    return instance;
}

bool install_actor_api(State* L, std::string& error) {
    if (!L) {
        error = "actor installation failed: no Luau state";
        return false;
    }
    return runtime().install(L, error);
}

bool actor_host_call(State* L, const std::string& name, std::string& error) {
    return runtime().host_call(L, name, error);
}

std::string actor_status_json() { return runtime().status_json(); }

}
