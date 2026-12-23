#include "env_runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <system_error>
#include <unordered_map>

#if defined(__has_include)
#if __has_include(<jni.h>)
#include <jni.h>
#define R744_ENV_HAS_JNI 1
#endif
#endif

namespace r744::env {
namespace {

constexpr const char* kWitnessKey = "eclipse.env.witness";
constexpr const char* kRequireCacheKey = "eclipse.env.require_cache";
constexpr const char* kProxyMetatableKey = "eclipse.env.proxy";
constexpr const char* kConnectionMetatableKey = "eclipse.env.connection";
constexpr std::size_t kMaxAnswerBytes = 8u << 20;
constexpr std::size_t kMaxAnswerTotalBytes = 32u << 20;
constexpr std::size_t kMaxCallRecords = 256;

luau::BoundApi& api() {
    static luau::BoundApi empty;
    luau::BoundApi* bound = compat().api();
    if (!bound && executor::library().api) bound = executor::library().api;
    return bound ? *bound : empty;
}

bool has_api() { return compat().api() || executor::library().api; }

int fail(State* L, const std::string& message) {
    compat().diagnostic(L, message.c_str());
    if (api().pushlstring) api().pushlstring(L, message.data(), message.size());
    if (api().raise) return api().raise(L);
    return -1;
}

std::string type_name(State* L, int index) {
    int type = api().type ? api().type(L, index) : luau::kTypeNone;
    if (api().type_name && type >= 0 && type <= luau::kTypeBuffer) {
        const char* name = api().type_name(L, type);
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

void push_string(State* L, std::string_view text) {
    api().pushlstring(L, text.data(), text.size());
}

int abs_index(State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return api().gettop(L) + index + 1;
}

int registry_ref(State* L, int index) {
    if (!api().ref) return -1;
    api().pushvalue(L, index);
    int ref = api().ref(L, -1);
    api().settop(L, -2);
    return ref;
}

bool push_ref(State* L, int ref) {
    if (ref < 0 || !api().rawgeti) return false;
    api().rawgeti(L, luau::kRegistryIndex, ref);
    return true;
}

bool push_registry_table(State* L, const char* key, bool create) {
    if (!api().getfield || !api().createtable || !api().setfield) return false;
    api().getfield(L, luau::kRegistryIndex, key);
    if (api().type(L, -1) == luau::kTypeTable) return true;
    api().settop(L, -2);
    if (!create) return false;
    api().createtable(L, 0, 8);
    api().pushvalue(L, -1);
    api().setfield(L, luau::kRegistryIndex, key);
    return true;
}

bool push_genv(State* L) {
    return push_ref(L, executor::library().genv_ref);
}

bool push_env_table(State* L) {
    return push_ref(L, executor::library().env_ref);
}

std::mutex& state_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<uint64_t, std::shared_ptr<ConnectionRecord>>& connections() {
    static std::unordered_map<uint64_t, std::shared_ptr<ConnectionRecord>> value;
    return value;
}

uint64_t& next_connection_id() {
    static uint64_t value = 1;
    return value;
}

struct Delivery {
    int function_ref = -1;
    std::vector<int> argument_refs;
};

std::vector<Delivery>& deliveries() {
    static std::vector<Delivery> value;
    return value;
}

std::vector<Job>& jobs() {
    static std::vector<Job> value;
    return value;
}

uint64_t& next_job_id() {
    static uint64_t value = 1;
    return value;
}

struct Waiter {
    State* thread = nullptr;
    int thread_ref = -1;
    std::chrono::steady_clock::time_point wake{};
};

std::chrono::steady_clock::time_point wake_after(double delay_seconds) {
    double delay = std::isfinite(delay_seconds)
                       ? std::clamp(delay_seconds, 0.0, 3600.0)
                       : 0.0;
    return std::chrono::steady_clock::now() +
           std::chrono::duration_cast<std::chrono::steady_clock::duration>(
               std::chrono::duration<double>(delay));
}

std::vector<Waiter>& waiters() {
    static std::vector<Waiter> value;
    return value;
}

PlatformHooks& platform_storage() {
    static PlatformHooks value;
    return value;
}

std::string& pending_require_key() {
    static std::string value;
    return value;
}

struct ProxyData {
    luau::BoundApi* bound = nullptr;
    int target_ref = -1;
    std::string kind;
};

void proxy_destructor(State* L, void* ptr) {
    auto* data = static_cast<ProxyData*>(ptr);
    if (data->bound && data->bound->unref && data->target_ref >= 0)
        data->bound->unref(L, data->target_ref);
    data->~ProxyData();
}

struct ConnectionData {
    std::shared_ptr<ConnectionRecord> record;
};

void connection_destructor(State*, void* ptr) {
    static_cast<ConnectionData*>(ptr)->~ConnectionData();
}

bool has_registry_metatable(State* L, int index, const char* key) {
    int target = abs_index(L, index);
    if (!api().getmetatable || !api().rawequal) return false;
    if (!push_registry_table(L, key, false)) return false;
    bool same = false;
    if (api().getmetatable(L, target)) {
        same = api().rawequal(L, -1, -2) != 0;
        api().settop(L, -2);
    }
    api().settop(L, -2);
    return same;
}

ProxyData* check_proxy(State* L, int index) {
    if (!api().touserdata || api().type(L, index) != luau::kTypeUserdata ||
        !has_registry_metatable(L, index, kProxyMetatableKey))
        fail(L, "expected proxy, got " + type_name(L, index));
    auto* data = static_cast<ProxyData*>(api().touserdata(L, index));
    if (!data || data->target_ref < 0) fail(L, "invalid proxy");
    return data;
}

ConnectionRecord* check_connection(State* L, int index) {
    if (!api().touserdata || api().type(L, index) != luau::kTypeUserdata ||
        !has_registry_metatable(L, index, kConnectionMetatableKey))
        fail(L, "expected connection, got " + type_name(L, index));
    auto* data = static_cast<ConnectionData*>(api().touserdata(L, index));
    if (!data || !data->record) fail(L, "invalid connection");
    return data->record.get();
}

int call_ref(State* L, int function_ref, const std::vector<int>& argument_refs) {
    if (!api().pcall) return fail(L, "pcall is not bound");
    if (!push_ref(L, function_ref)) return fail(L, "function reference is gone");
    int pushed = 0;
    for (int ref : argument_refs) {
        if (!push_ref(L, ref)) {
            api().settop(L, -pushed - 2);
            return fail(L, "argument reference is gone");
        }
        ++pushed;
    }
    int nargs = pushed;
    int status = api().pcall(L, nargs, -1, 0);
    if (status != luau::kOk) return api().raise ? api().raise(L) : -1;
    return api().gettop(L);
}

void release_refs(State* L, std::vector<int>& refs) {
    if (!api().unref) return;
    for (int ref : refs)
        if (ref >= 0) api().unref(L, ref);
    refs.clear();
}

}

std::span<const char* const> missing_env_names() {
    static const char* const names[] = {
        "api_getconnection", "async_continue", "bind_library",
        "configure_android_clipboard", "configure_android_emoji",
        "configure_android_image_decoder", "configure_android_user_interface",
        "connection_call", "connection_index", "connection_set",
        "connection_tostring", "deliver_entry", "diagnostic", "enable_editor",
        "exported", "fetched", "file_operation", "getfenv_native",
        "give_private_environment", "install_surface_callback", "invoke",
        "invoke_continuation", "invoke_continuation_recorded", "invoke_recorded",
        "job_continue", "job_entry", "load_script", "luaL_checklstring",
        "luaL_checknumber", "luaL_checktype", "luaL_error", "lua_absindex",
        "lua_getfield", "lua_gettop", "lua_insert", "lua_newtable", "lua_pop",
        "lua_pushboolean", "lua_pushlstring", "lua_pushnil", "lua_pushstring",
        "lua_pushvalue", "lua_remove", "lua_setfield", "lua_setreadonly",
        "lua_settop", "lua_tolstring", "lua_type", "mark_environment_unsafe",
        "metamethod_guard_call", "metamethod_guard_resume", "mouse_button",
        "proxy_call", "proxy_index", "proxy_string", "push_env_witness_cache",
        "push_environment_unchecked", "push_rooted_value",
        "push_thread_environment", "query_access", "query_loaded_modules",
        "raise_pushed", "read_byte_array", "read_entry", "read_string",
        "readiness", "require_call", "require_continuation",
        "resume_wait_deferred", "run_find", "set_readonly", "source_environment",
        "suspend", "test_function", "tick_entry", "tick_resume",
        "tonumber_engine", "unary", "wait_resumed",
    };
    return names;
}

std::span<const char* const> covered_env_names() {
    static const char* const names[] = {
        "getgenv", "getrenv", "identify", "install_library", "loadstring",
        "readfile", "loadfile", "dofile", "getcustomasset", "gethui",
        "getthreadidentity", "setthreadidentity", "queue_on_teleport",
        "clear_teleport_queue", "getconnections", "replicatesignal",
        "cansignalreplicate", "fireclickdetector", "firetouchinterest",
        "fireproximityprompt", "getfpscap", "setfpscap", "getclipboard",
        "setclipboard", "messagebox", "isrbxactive", "mousemoveabs",
        "mousemoverel", "mousescroll", "dumpbytecode", "runbytecode",
        "disassemble", "getfunctionbytecode", "filtergc", "checkcaller",
        "clonefunction", "comparefunction", "getcallingscript", "getsenv",
        "getscriptclosure", "getscriptbytecode", "getscripthash",
        "getrunningscripts", "getscriptthread", "getscriptfromthread",
        "getrendersteppedlist", "query_loaded_modules", "register_bit_library",
        "register_crypt_library", "register_debug_library",
        "register_filesystem_library", "register_identity_library",
        "register_input_library", "register_console_library",
        "register_script_library", "register_signal_library",
        "register_service_library", "register_instance_library",
        "register_metatable_library", "register_closure_library",
        "register_reflection_library", "register_introspection_library",
        "register_websocket_library", "register_regex_library",
        "register_base64_library", "install_compat_library",
        "install_engine_helpers", "install_require_wrapper",
        "install_native_dialogs", "push_task_library", "register_function",
    };
    return names;
}

Compat& compat() {
    static Compat value;
    return value;
}

void Compat::configure(luau::BoundApi* bound, EnvHooks hooks) {
    std::lock_guard<std::mutex> lock(mutex_);
    api_ = bound;
    hooks_ = std::move(hooks);
}

bool Compat::ready() const {
    return api_ && api_->stack_ready();
}

std::string Compat::missing_slots() const {
    if (!api_) return "api";
    std::string out;
    auto add = [&](const char* name, bool present) {
        if (present) return;
        if (!out.empty()) out += ",";
        out += name;
    };
    add("gettop", api_->gettop != nullptr);
    add("settop", api_->settop != nullptr);
    add("pushvalue", api_->pushvalue != nullptr);
    add("pushcclosurek", api_->pushcclosurek != nullptr);
    add("setfield", api_->setfield != nullptr);
    add("rawgeti", api_->rawgeti != nullptr);
    add("rawseti", api_->rawseti != nullptr);
    add("ref", api_->ref != nullptr);
    add("pcall", api_->pcall != nullptr);
    add("raise", api_->raise != nullptr);
    add("type", api_->type != nullptr);
    add("tolstring", api_->tolstring != nullptr);
    add("pushlstring", api_->pushlstring != nullptr);
    add("createtable", api_->createtable != nullptr);
    add("getfield", api_->getfield != nullptr);
    return out;
}

int Compat::lua_gettop(State* L) const {
    return api_ && api_->gettop ? api_->gettop(L) : 0;
}

void Compat::lua_settop(State* L, int index) const {
    if (api_ && api_->settop) api_->settop(L, index);
}

void Compat::lua_pop(State* L, int count) const {
    if (count > 0) lua_settop(L, -count - 1);
}

void Compat::lua_pushvalue(State* L, int index) const {
    if (api_ && api_->pushvalue) api_->pushvalue(L, index);
}

void Compat::lua_remove(State* L, int index) const {
    if (api_ && api_->remove) api_->remove(L, index);
}

void Compat::lua_insert(State* L, int index) const {
    if (api_ && api_->insert) api_->insert(L, index);
}

void Compat::lua_replace(State* L, int index) const {
    if (api_ && api_->replace) api_->replace(L, index);
}

int Compat::lua_absindex(State* L, int index) const {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return lua_gettop(L) + index + 1;
}

int Compat::lua_type(State* L, int index) const {
    return api_ && api_->type ? api_->type(L, index) : luau::kTypeNone;
}

const char* Compat::lua_typename(State* L, int type) const {
    (void)L;
    if (api_ && api_->type_name) {
        const char* name = api_->type_name(L, type);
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

const char* Compat::lua_tolstring(State* L, int index, std::size_t* length) const {
    if (length) *length = 0;
    if (!api_ || !api_->tolstring) return nullptr;
    return api_->tolstring(L, index, length);
}

void Compat::lua_pushnil(State* L) const {
    if (api_ && api_->pushnil) api_->pushnil(L);
}

void Compat::lua_pushboolean(State* L, bool value) const {
    if (api_ && api_->pushboolean) api_->pushboolean(L, value ? 1 : 0);
}

void Compat::lua_pushnumber(State* L, double value) const {
    if (api_ && api_->pushnumber) api_->pushnumber(L, value);
}

void Compat::lua_pushlstring(State* L, const char* text, std::size_t length) const {
    if (api_ && api_->pushlstring) api_->pushlstring(L, text ? text : "", length);
}

void Compat::lua_pushstring(State* L, const char* text) const {
    if (!api_) return;
    if (api_->pushstring) api_->pushstring(L, text ? text : "");
    else lua_pushlstring(L, text, text ? std::strlen(text) : 0);
}

int Compat::lua_getfield(State* L, int index, const char* name) const {
    if (!api_ || !api_->getfield) return luau::kTypeNone;
    return api_->getfield(L, index, name);
}

void Compat::lua_setfield(State* L, int index, const char* name) const {
    if (api_ && api_->setfield) api_->setfield(L, index, name);
}

void Compat::lua_newtable(State* L) const {
    if (api_ && api_->createtable) api_->createtable(L, 0, 0);
}

void Compat::lua_setreadonly(State* L, int index, bool readonly) const {
    if (api_ && api_->setreadonly) api_->setreadonly(L, index, readonly ? 1 : 0);
}

bool Compat::lua_getreadonly(State* L, int index) const {
    return api_ && api_->getreadonly && api_->getreadonly(L, index) != 0;
}

void Compat::luaL_error(State* L, const char* format, ...) const {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format ? format : "error", args);
    va_end(args);
    diagnostic(L, buffer);
    lua_pushstring(L, buffer);
    if (api_ && api_->raise) api_->raise(L);
    std::abort();
}

void Compat::luaL_checktype(State* L, int index, int type) const {
    if (lua_type(L, index) != type)
        luaL_error(L, "expected %s, got %s", lua_typename(L, type),
                   lua_typename(L, lua_type(L, index)));
}

double Compat::luaL_checknumber(State* L, int index) const {
    bool ok = false;
    double value = tonumber_engine(L, index, &ok);
    if (!ok)
        luaL_error(L, "expected number, got %s", lua_typename(L, lua_type(L, index)));
    return value;
}

const char* Compat::luaL_checklstring(State* L, int index, std::size_t* length) const {
    luaL_checktype(L, index, luau::kTypeString);
    return lua_tolstring(L, index, length);
}

std::string Compat::check_string(State* L, int index) const {
    std::size_t length = 0;
    const char* text = luaL_checklstring(L, index, &length);
    return std::string(text ? text : "", text ? length : 0);
}

double Compat::tonumber_engine(State* L, int index, bool* ok) const {
    if (ok) *ok = false;
    if (!api_) return 0;
    if (api_->tonumberx) {
        int is_number = 0;
        double value = api_->tonumberx(L, index, &is_number);
        if (is_number) {
            if (ok) *ok = true;
            return value;
        }
    }
    if (lua_type(L, index) == luau::kTypeString) {
        std::size_t length = 0;
        const char* text = lua_tolstring(L, index, &length);
        if (text && length) {
            std::string copy(text, length);
            char* end = nullptr;
            double value = std::strtod(copy.c_str(), &end);
            if (end && *end == '\0') {
                if (ok) *ok = true;
                return value;
            }
        }
    }
    return 0;
}

void Compat::diagnostic(State* L, const char* message) const {
    (void)L;
    std::function<void(const std::string&)> sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_diagnostic_ = message ? message : "";
        sink = hooks_.diagnostic_sink;
    }
    if (sink) sink(last_diagnostic_);
}

std::string Compat::last_diagnostic() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_diagnostic_;
}

int Compat::raise_pushed(State* L, int index) const {
    lua_pushvalue(L, index);
    if (api_ && api_->raise) return api_->raise(L);
    return -1;
}

RootedValue Compat::make_rooted(State* L, int index) const {
    RootedValue value;
    value.type = lua_type(L, index);
    if (!api_ || !api_->ref) return value;
    lua_pushvalue(L, index);
    value.ref = api_->ref(L, -1);
    lua_settop(L, -2);
    return value;
}

bool Compat::push_rooted_value(State* L, const RootedValue& value) const {
    if (!value.valid() || !api_ || !api_->rawgeti) return false;
    api_->rawgeti(L, luau::kRegistryIndex, value.ref);
    return true;
}

void Compat::release_rooted(State* L, RootedValue& value) const {
    if (value.valid() && api_ && api_->unref) api_->unref(L, value.ref);
    value.ref = -1;
    value.type = luau::kTypeNil;
}

const char* intern_debug_name(std::string_view name) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::string> names;
    std::lock_guard<std::mutex> lock(mutex);
    auto it = names.find(std::string(name));
    if (it == names.end())
        it = names.emplace(std::string(name), std::string(name)).first;
    return it->second.c_str();
}

bool Compat::register_function(State* L, int table_index, const char* name,
                               luau::CFunction fn) const {
    if (!api_ || !api_->pushcclosurek || !api_->setfield || !name || !fn)
        return false;
    int target = lua_absindex(L, table_index);
    api_->pushcclosurek(L, fn, intern_debug_name(name), 0, nullptr);
    api_->setfield(L, target, name);
    return true;
}

int Compat::invoke(State* L, luau::CFunction fn, const char* name, bool record) const {
    if (!fn) return -1;
    CallRecord entry;
    entry.name = name ? name : "callback";
    entry.stack_before = lua_gettop(L);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entry.depth = static_cast<int>(records_.size());
    }
    int results = fn(L);
    entry.stack_after = lua_gettop(L);
    entry.results = results;
    entry.completed = true;
    if (record) {
        std::lock_guard<std::mutex> lock(mutex_);
        records_.push_back(std::move(entry));
        if (records_.size() > kMaxCallRecords)
            records_.erase(records_.begin(),
                           records_.begin() + (records_.size() - kMaxCallRecords));
    }
    return results;
}

int Compat::invoke_continuation(State* L, int status, luau::Continuation fn,
                                const char* name, bool record) const {
    if (!fn) return -1;
    CallRecord entry;
    entry.name = name ? name : "continuation";
    entry.continuation = true;
    entry.stack_before = lua_gettop(L);
    int results = fn(L, status);
    entry.stack_after = lua_gettop(L);
    entry.results = results;
    entry.completed = true;
    if (record) {
        std::lock_guard<std::mutex> lock(mutex_);
        records_.push_back(std::move(entry));
        if (records_.size() > kMaxCallRecords)
            records_.erase(records_.begin(),
                           records_.begin() + (records_.size() - kMaxCallRecords));
    }
    return results;
}

std::vector<CallRecord> Compat::call_records() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_;
}

void Compat::clear_call_records() const {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();
}

HoldChange::HoldChange(State* L, const Compat& value)
    : L_(L), compat_(&value), saved_top_(value.lua_gettop(L)), active_(true) {}

HoldChange::~HoldChange() { restore(); }

void HoldChange::restore() {
    if (active_ && compat_) compat_->lua_settop(L_, saved_top_);
    active_ = false;
}

void HoldChange::release() { active_ = false; }

OuterFailure::OuterFailure(State* L, const Compat& value)
    : L_(L), compat_(&value), saved_top_(value.lua_gettop(L)), active_(true) {}

OuterFailure::~OuterFailure() { restore(); }

void OuterFailure::restore() {
    if (active_ && compat_) compat_->lua_settop(L_, saved_top_);
    active_ = false;
}

void OuterFailure::dismiss() { active_ = false; }

EnvRuntime& env_runtime() {
    static EnvRuntime value;
    return value;
}

bool configure_env(luau::BoundApi* bound, luau::Runtime* runtime, EnvHooks hooks,
                   std::string& error) {
    if (!bound) {
        error = "bound Luau API is null";
        return false;
    }
    EnvRuntime& state = env_runtime();
    state.api = bound;
    state.runtime = runtime;
    state.hooks = hooks;
    compat().configure(bound, hooks);
    if (hooks.platform.set_clipboard || hooks.platform.get_clipboard)
        configure_android_clipboard(hooks.platform);
    if (hooks.platform.decode_emoji) configure_android_emoji(hooks.platform);
    if (hooks.platform.decode_image)
        configure_android_image_decoder(hooks.platform);
    if (hooks.platform.user_interface)
        configure_android_user_interface(hooks.platform);
    error.clear();
    return true;
}

bool install_surface_callback(State* L, std::string& error) {
    EnvRuntime& state = env_runtime();
    if (state.hooks.install_surface) {
        if (!state.hooks.install_surface(L, error)) return false;
    }
    if (!api().pushcclosurek || !api().setfield) {
        error = "surface callback registration is not bound";
        return false;
    }
    api().pushcclosurek(L, tick_entry, "eclipse_surface_callback", 0, nullptr);
    state.surface_callback_ref = registry_ref(L, -1);
    api().setfield(L, luau::kRegistryIndex, "eclipse.env.surface_callback");
    error.clear();
    return true;
}

bool install_env_runtime(State* L, luau::Runtime& runtime, EnvHooks hooks,
                         std::string& error) {
    if (!configure_env(&runtime.api(), &runtime, hooks, error)) return false;
    if (!compat().ready()) {
        error = "bound Luau stack API is incomplete: " + compat().missing_slots();
        return false;
    }
    if (!push_env_witness_cache(L, true)) {
        error = "could not create environment witness cache";
        return false;
    }
    api().settop(L, -2);
    if (!install_surface_callback(L, error)) return false;
    std::string require_error;
    install_require_wrapper(L, require_error);
    env_runtime().installed = true;
    error.clear();
    return true;
}

bool getfenv_native(State* L, int index) {
    if (!has_api() || !api().getfenv) return false;
    int type = api().type(L, index);
    if (type != luau::kTypeFunction && type != luau::kTypeThread) return false;
    int before = api().gettop(L);
    api().getfenv(L, index);
    if (api().gettop(L) == before) return false;
    return true;
}

bool push_thread_environment(State* L, int index) {
    if (getfenv_native(L, index)) return true;
    if (api().type && api().type(L, index) == luau::kTypeThread && api().getfenv) {
        api().getfenv(L, index);
        return true;
    }
    return push_environment_unchecked(L, true);
}

bool push_thread_environment(State* L) {
    if (api().pushthread && api().getfenv) {
        api().pushthread(L);
        bool ok = getfenv_native(L, -1);
        if (ok) {
            api().remove(L, -2);
            return true;
        }
        api().settop(L, -2);
    }
    return push_environment_unchecked(L, true);
}

std::string env_witness_cache_key(std::string_view source) {
    uint64_t hash = 1469598103934665603ull;
    for (char c : source) {
        hash ^= static_cast<uint8_t>(c);
        hash *= 1099511628211ull;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "env:%016llx",
                  static_cast<unsigned long long>(hash));
    return buffer;
}

bool push_env_witness_cache(State* L, bool create) {
    return push_registry_table(L, kWitnessKey, create);
}

bool remember_env_witness(State* L, std::string_view key, int index) {
    int target = abs_index(L, index);
    if (!push_env_witness_cache(L, true)) return false;
    api().pushvalue(L, target);
    api().setfield(L, -2, std::string(key).c_str());
    api().settop(L, -2);
    return true;
}

std::size_t env_witness_count(State* L) {
    if (!push_env_witness_cache(L, false)) return 0;
    std::size_t count = 0;
    if (api().next) {
        api().pushnil(L);
        while (api().next(L, -2)) {
            ++count;
            api().settop(L, -2);
        }
    }
    api().settop(L, -2);
    return count;
}

bool push_environment_unchecked(State* L, bool executor_environment) {
    auto pushed_table = [L](bool pushed) {
        if (!pushed) return false;
        if (!api().type || api().type(L, -1) == luau::kTypeTable) return true;
        if (api().settop) api().settop(L, -2);
        return false;
    };
    if (executor_environment && pushed_table(push_env_table(L))) return true;
    if (pushed_table(push_genv(L))) return true;
    if (!api().pushvalue) return false;
    api().pushvalue(L, luau::kGlobalsIndex);
    return true;
}

namespace {

bool push_chained_environment(State* L, std::string& error) {
    if (!api().createtable || !api().setmetatable || !api().setfield) {
        error = "environment table creation is not bound";
        return false;
    }
    api().createtable(L, 0, 8);
    int env = api().gettop(L);
    api().createtable(L, 0, 1);
    if (!push_environment_unchecked(L, true)) {
        api().settop(L, env - 1);
        error = "executor environment is not installed";
        return false;
    }
    api().setfield(L, -2, "__index");
    api().setmetatable(L, env);
    error.clear();
    return true;
}

}

bool source_environment(State* L, std::string_view source, std::string& error) {
    std::string key = env_witness_cache_key(source);
    if (push_env_witness_cache(L, true)) {
        api().getfield(L, -1, key.c_str());
        if (api().type(L, -1) == luau::kTypeTable) {
            api().remove(L, -2);
            error.clear();
            return true;
        }
        api().settop(L, -3);
    }
    if (!push_chained_environment(L, error)) return false;
    remember_env_witness(L, key, -1);
    return true;
}

bool give_private_environment(State* L, int function_index, std::string& error) {
    if (!api().setfenv) {
        error = "setfenv is not bound";
        return false;
    }
    if (api().type(L, function_index) != luau::kTypeFunction) {
        error = "expected function, got " + type_name(L, function_index);
        return false;
    }
    int target = abs_index(L, function_index);
    if (!push_chained_environment(L, error)) return false;
    remember_env_witness(L, env_witness_cache_key("private"), -1);
    api().setfenv(L, target);
    error.clear();
    return true;
}

bool mark_environment_unsafe(State* L) {
    bool marked = false;
    for (bool executor_env : {true, false}) {
        if (!push_environment_unchecked(L, executor_env)) continue;
        if (api().setreadonly) api().setreadonly(L, -1, 0);
        if (api().pushboolean && api().setfield) {
            api().pushboolean(L, 1);
            api().setfield(L, -2, "__eclipse_unsafe");
            marked = true;
        }
        api().settop(L, -2);
    }
    env_runtime().environment_unsafe = marked;
    return marked;
}

bool environment_unsafe(State* L) {
    if (env_runtime().environment_unsafe) return true;
    if (!push_environment_unchecked(L, true)) return false;
    bool unsafe = false;
    if (api().getfield) {
        api().getfield(L, -1, "__eclipse_unsafe");
        unsafe = api().toboolean && api().toboolean(L, -1) != 0;
        api().settop(L, -2);
    }
    api().settop(L, -2);
    return unsafe;
}

bool find_environment(State* L, FindRequest& request) {
    request.found = false;
    request.result_ref = -1;
    if (request.index == 0) {
        if (!push_thread_environment(L)) {
            request.error = "thread environment is not available";
            return false;
        }
    } else if (!push_thread_environment(L, request.index)) {
        request.error = "environment was not found for the supplied value";
        return false;
    }
    request.result_ref = registry_ref(L, -1);
    request.found = request.result_ref >= 0;
    request.error.clear();
    return request.found;
}

int run_find_environment(State* L, void* context) {
    auto* request = static_cast<FindRequest*>(context);
    if (!request) return fail(L, "find_environment request is missing");
    if (!find_environment(L, *request)) return fail(L, request->error);
    return 1;
}

int proxy_index(State* L) {
    ProxyData* data = check_proxy(L, 1);
    if (!push_ref(L, data->target_ref)) return fail(L, "proxy target is gone");
    if (api().type(L, -1) != luau::kTypeTable) {
        api().settop(L, -2);
        api().pushnil(L);
        return 1;
    }
    api().pushvalue(L, 2);
    api().rawget(L, -2);
    if (api().type(L, -1) != luau::kTypeNil) {
        api().remove(L, -2);
        return 1;
    }
    api().settop(L, -2);
    if (api().getmetatable && api().getmetatable(L, -1)) {
        api().getfield(L, -1, "__index");
        api().remove(L, -2);
        if (api().type(L, -1) == luau::kTypeFunction) {
            api().pushvalue(L, -2);
            api().pushvalue(L, 2);
            int status = api().pcall(L, 2, 1, 0);
            if (status != luau::kOk) return api().raise(L);
            api().remove(L, -2);
            return 1;
        }
        if (api().type(L, -1) == luau::kTypeTable) {
            api().pushvalue(L, 2);
            api().rawget(L, -2);
            api().remove(L, -2);
            api().remove(L, -2);
            return 1;
        }
        api().settop(L, -2);
    }
    api().settop(L, -2);
    api().pushnil(L);
    return 1;
}

int proxy_newindex(State* L) {
    ProxyData* data = check_proxy(L, 1);
    if (!push_ref(L, data->target_ref)) return fail(L, "proxy target is gone");
    if (api().type(L, -1) != luau::kTypeTable) {
        api().settop(L, -2);
        return fail(L, "proxy target is not a table");
    }
    api().pushvalue(L, 2);
    api().pushvalue(L, 3);
    api().rawset(L, -3);
    api().settop(L, -2);
    return 0;
}

int proxy_call(State* L) {
    ProxyData* data = check_proxy(L, 1);
    if (!push_ref(L, data->target_ref)) return fail(L, "proxy target is gone");
    int nargs = api().gettop(L) - 2;
    for (int i = 2; i < 2 + nargs; ++i) api().pushvalue(L, i);
    int status = api().pcall(L, nargs, -1, 0);
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - nargs - 1;
}

int proxy_string(State* L) {
    ProxyData* data = check_proxy(L, 1);
    push_string(L, data->kind.empty() ? "proxy" : data->kind);
    return 1;
}

bool push_proxy(State* L, int target_index, std::string_view kind,
                std::string& error) {
    if (!api().newuserdatadtor) {
        error = "userdata allocation is not bound";
        return false;
    }
    int target_ref = registry_ref(L, target_index);
    if (target_ref < 0) {
        error = "proxy target could not be rooted";
        return false;
    }
    void* memory =
        api().newuserdatadtor(L, sizeof(ProxyData), proxy_destructor);
    if (!memory) {
        if (api().unref) api().unref(L, target_ref);
        error = "userdata allocation failed";
        return false;
    }
    auto* data = new (memory) ProxyData();
    data->bound = &api();
    data->target_ref = target_ref;
    data->kind = std::string(kind);
    if (push_registry_table(L, kProxyMetatableKey, false)) {
        api().setmetatable(L, -2);
    } else {
        api().createtable(L, 0, 4);
        api().pushcclosurek(L, proxy_index, "__index", 0, nullptr);
        api().setfield(L, -2, "__index");
        api().pushcclosurek(L, proxy_newindex, "__newindex", 0, nullptr);
        api().setfield(L, -2, "__newindex");
        api().pushcclosurek(L, proxy_call, "__call", 0, nullptr);
        api().setfield(L, -2, "__call");
        api().pushcclosurek(L, proxy_string, "__tostring", 0, nullptr);
        api().setfield(L, -2, "__tostring");
        api().pushvalue(L, -1);
        api().setfield(L, luau::kRegistryIndex, kProxyMetatableKey);
        api().setmetatable(L, -2);
    }
    error.clear();
    return true;
}

bool is_proxy(State* L, int index) {
    if (!api().touserdata || api().type(L, index) != luau::kTypeUserdata)
        return false;
    if (!push_registry_table(L, kProxyMetatableKey, false)) return false;
    bool same = false;
    if (api().getmetatable && api().getmetatable(L, index)) {
        same = api().rawequal && api().rawequal(L, -1, -2) != 0;
        api().settop(L, -2);
    }
    api().settop(L, -2);
    return same;
}

std::string proxy_kind(State* L, int index) {
    if (!is_proxy(L, index)) return "";
    auto* data = static_cast<ProxyData*>(api().touserdata(L, index));
    return data ? data->kind : "";
}

namespace {

std::string require_key(State* L, int index) {
    int type = api().type(L, index);
    if (type == luau::kTypeString) return "s:" + compat().check_string(L, index);
    if (type == luau::kTypeNumber) {
        bool ok = false;
        double value = compat().tonumber_engine(L, index, &ok);
        return "n:" + std::to_string(value);
    }
    const void* ptr = api().touserdata ? api().touserdata(L, index) : nullptr;
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "p:%d:%p", type, ptr);
    return buffer;
}

int finish_require(State* L, const std::string& key) {
    int result_ref = registry_ref(L, -1);
    if (result_ref >= 0 && push_registry_table(L, kRequireCacheKey, true)) {
        if (push_ref(L, result_ref)) {
            api().setfield(L, -2, key.c_str());
        }
        api().settop(L, -2);
        if (api().unref) api().unref(L, result_ref);
    }
    pending_require_key().clear();
    return 1;
}

}

int require_call(State* L) {
    std::string key = require_key(L, 1);
    if (push_registry_table(L, kRequireCacheKey, true)) {
        api().getfield(L, -1, key.c_str());
        if (api().type(L, -1) != luau::kTypeNil) {
            api().remove(L, -2);
            return 1;
        }
        api().settop(L, -3);
    }
    int original_ref = env_runtime().original_require_ref;
    if (original_ref < 0) {
        api().pushvalue(L, luau::upvalue_index(1));
    } else if (!push_ref(L, original_ref)) {
        return fail(L, "original require is gone");
    }
    int nargs = api().gettop(L) - 1;
    for (int i = 1; i <= nargs; ++i) api().pushvalue(L, i);
    pending_require_key() = key;
    if (api().pcallyieldable && api().isyieldable && api().isyieldable(L)) {
        int status = api().pcallyieldable(L, nargs, 1, 0);
        if (status == luau::kYield) return api().yield ? api().yield(L, 0) : status;
        if (status != luau::kOk) return api().raise(L);
        return finish_require(L, key);
    }
    int status = api().pcall(L, nargs, 1, 0);
    if (status != luau::kOk) return api().raise(L);
    return finish_require(L, key);
}

int require_continuation(State* L, int status) {
    if (status != luau::kOk) {
        pending_require_key().clear();
        return api().raise ? api().raise(L) : -1;
    }
    if (api().gettop(L) < 1) api().pushnil(L);
    return finish_require(L, pending_require_key());
}

bool install_require_wrapper(State* L, std::string& error) {
    EnvRuntime& state = env_runtime();
    if (state.require_wrapped) {
        error.clear();
        return true;
    }
    if (!api().getfield || !api().pushcclosurek || !api().setfield) {
        error = "require wrapper registration is not bound";
        return false;
    }
    api().getfield(L, luau::kGlobalsIndex, "require");
    if (api().type(L, -1) != luau::kTypeFunction) {
        api().settop(L, -2);
        error = "global require is not a function";
        return false;
    }
    state.original_require_ref = registry_ref(L, -1);
    api().pushcclosurek(L, require_call, "require", 1, require_continuation);
    api().setfield(L, luau::kGlobalsIndex, "require");
    if (push_genv(L)) {
        if (push_ref(L, state.original_require_ref)) {
            api().pushcclosurek(L, require_call, "require", 1,
                                require_continuation);
            api().setfield(L, -2, "require");
        }
        api().settop(L, -2);
    }
    state.require_wrapped = true;
    error.clear();
    return true;
}

std::size_t require_cache_size(State* L) {
    if (!push_registry_table(L, kRequireCacheKey, false)) return 0;
    std::size_t count = 0;
    if (api().next) {
        api().pushnil(L);
        while (api().next(L, -2)) {
            ++count;
            api().settop(L, -2);
        }
    }
    api().settop(L, -2);
    return count;
}

void clear_require_cache(State* L) {
    if (!api().createtable || !api().setfield) return;
    api().createtable(L, 0, 0);
    api().setfield(L, luau::kRegistryIndex, kRequireCacheKey);
    pending_require_key().clear();
}

int metamethod_guard_call(State* L) {
    api().pushvalue(L, luau::upvalue_index(1));
    int nargs = api().gettop(L) - 1;
    for (int i = 1; i <= nargs; ++i) api().pushvalue(L, i);
    int status = api().pcall(L, nargs, -1, 0);
    if (status != luau::kOk) {
        std::string message = "metamethod error";
        if (api().tolstring) {
            std::size_t length = 0;
            const char* text = api().tolstring(L, -1, &length);
            if (text) message.assign(text, length);
        }
        api().settop(L, -2);
        compat().diagnostic(L, message.c_str());
        api().pushnil(L);
        push_string(L, message);
        return 2;
    }
    return api().gettop(L) - nargs;
}

int metamethod_guard_resume(State* L, int status) {
    if (status == luau::kOk) return api().gettop(L);
    return metamethod_guard_call(L);
}

bool push_metamethod_guard(State* L, int function_index, std::string_view name,
                           std::string& error) {
    if (api().type(L, function_index) != luau::kTypeFunction) {
        error = "expected function, got " + type_name(L, function_index);
        return false;
    }
    api().pushvalue(L, function_index);
    push_string(L, name);
    api().pushcclosurek(L, metamethod_guard_call,
                        intern_debug_name(name), 2, metamethod_guard_resume);
    error.clear();
    return true;
}

int readiness(State* L) {
    bool ready = env_runtime().installed && compat().ready() &&
                 executor::library().installed;
    compat().lua_pushboolean(L, ready);
    return 1;
}

int fetched(State* L) {
    std::string url = compat().check_string(L, 1);
    auto& host = executor::library().host;
    if (!host.http) return fail(L, "fetched is not available: host http not wired");
    executor::HttpResult result = host.http("GET", url, "", {});
    if (!result.error.empty()) return fail(L, result.error);
    push_string(L, result.body);
    api().pushnumber(L, static_cast<double>(result.status));
    return 2;
}

bool push_connection(State* L, int function_index, std::string_view signal,
                     bool once, uint64_t& id, std::string& error) {
    if (api().type(L, function_index) != luau::kTypeFunction) {
        error = "expected function, got " + type_name(L, function_index);
        return false;
    }
    if (!api().newuserdatadtor) {
        error = "userdata allocation is not bound";
        return false;
    }
    auto record = std::make_shared<ConnectionRecord>();
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        record->id = next_connection_id()++;
        connections()[record->id] = record;
    }
    record->function_ref = registry_ref(L, function_index);
    record->signal = std::string(signal);
    record->once = once;
    id = record->id;
    void* memory = api().newuserdatadtor(L, sizeof(ConnectionData),
                                         connection_destructor);
    if (!memory) {
        std::lock_guard<std::mutex> lock(state_mutex());
        connections().erase(record->id);
        if (api().unref && record->function_ref >= 0)
            api().unref(L, record->function_ref);
        error = "userdata allocation failed";
        return false;
    }
    auto* data = new (memory) ConnectionData();
    data->record = record;
    if (push_registry_table(L, kConnectionMetatableKey, false)) {
        api().setmetatable(L, -2);
    } else {
        api().createtable(L, 0, 4);
        api().pushcclosurek(L, connection_index, "__index", 0, nullptr);
        api().setfield(L, -2, "__index");
        api().pushcclosurek(L, connection_newindex, "__newindex", 0, nullptr);
        api().setfield(L, -2, "__newindex");
        api().pushcclosurek(L, connection_tostring, "__tostring", 0, nullptr);
        api().setfield(L, -2, "__tostring");
        push_string(L, "The metatable is locked");
        api().setfield(L, -2, "__metatable");
        api().pushvalue(L, -1);
        api().setfield(L, luau::kRegistryIndex, kConnectionMetatableKey);
        api().setmetatable(L, -2);
    }
    error.clear();
    return true;
}

int connection_index(State* L) {
    ConnectionRecord* record = check_connection(L, 1);
    std::string key = compat().check_string(L, 2);
    if (key == "Connected") {
        compat().lua_pushboolean(L, record->connected);
        return 1;
    }
    if (key == "Signal") {
        push_string(L, record->signal);
        return 1;
    }
    if (key == "Function") {
        if (!push_ref(L, record->function_ref)) api().pushnil(L);
        return 1;
    }
    if (key == "Id") {
        api().pushnumber(L, static_cast<double>(record->id));
        return 1;
    }
    luau::CFunction method = nullptr;
    if (key == "Disconnect" || key == "disconnect") method = connection_disconnect;
    else if (key == "Enable" || key == "enable") method = connection_enable;
    else if (key == "Disable" || key == "disable") method = connection_disable;
    else if (key == "Fire" || key == "fire" || key == "Call") method = connection_call;
    if (method) {
        api().pushcclosurek(L, method, intern_debug_name(key), 0, nullptr);
        return 1;
    }
    api().pushnil(L);
    return 1;
}

int connection_newindex(State* L) {
    ConnectionRecord* record = check_connection(L, 1);
    std::string key = compat().check_string(L, 2);
    if (key == "Connected" || key == "Enabled") {
        bool enabled = api().toboolean && api().toboolean(L, 3) != 0;
        record->connected = enabled;
        return 0;
    }
    if (key == "Function") {
        if (api().type(L, 3) != luau::kTypeFunction)
            return fail(L, "expected function, got " + type_name(L, 3));
        if (api().unref && record->function_ref >= 0)
            api().unref(L, record->function_ref);
        record->function_ref = registry_ref(L, 3);
        return 0;
    }
    return fail(L, key + " is not a valid member of Connection");
}

int connection_tostring(State* L) {
    ConnectionRecord* record = check_connection(L, 1);
    push_string(L, "Connection(" + record->signal + ")");
    return 1;
}

int connection_disconnect(State* L) {
    ConnectionRecord* record = check_connection(L, 1);
    record->connected = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        connections().erase(record->id);
    }
    return 0;
}

int connection_enable(State* L) {
    check_connection(L, 1)->connected = true;
    return 0;
}

int connection_disable(State* L) {
    check_connection(L, 1)->connected = false;
    return 0;
}

int connection_call(State* L) {
    ConnectionRecord* record = check_connection(L, 1);
    if (!record->connected) return 0;
    if (!push_ref(L, record->function_ref)) return fail(L, "connection function is gone");
    int nargs = api().gettop(L) - 2;
    for (int i = 2; i < 2 + nargs; ++i) api().pushvalue(L, i);
    int status = api().pcall(L, nargs, -1, 0);
    if (record->once) record->connected = false;
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - nargs - 1;
}

int api_getconnection(State* L) {
    uint64_t id = static_cast<uint64_t>(compat().luaL_checknumber(L, 1));
    std::shared_ptr<ConnectionRecord> record;
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        auto it = connections().find(id);
        if (it != connections().end()) record = it->second;
    }
    if (!record) {
        api().pushnil(L);
        return 1;
    }
    uint64_t pushed_id = 0;
    std::string error;
    if (!push_ref(L, record->function_ref)) {
        api().pushnil(L);
        return 1;
    }
    bool ok = push_connection(L, -1, record->signal, record->once, pushed_id, error);
    api().remove(L, -2);
    if (!ok) return fail(L, error);
    return 1;
}

std::size_t connection_count() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return connections().size();
}

bool enqueue_delivery(State* L, int function_index, int first_arg, int nargs,
                      std::string& error) {
    if (api().type(L, function_index) != luau::kTypeFunction) {
        error = "expected function, got " + type_name(L, function_index);
        return false;
    }
    Delivery delivery;
    delivery.function_ref = registry_ref(L, function_index);
    for (int i = 0; i < nargs; ++i)
        delivery.argument_refs.push_back(registry_ref(L, first_arg + i));
    std::lock_guard<std::mutex> lock(state_mutex());
    deliveries().push_back(std::move(delivery));
    error.clear();
    return true;
}

int deliver_entry(State* L) {
    Delivery delivery;
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        if (deliveries().empty()) {
            compat().lua_pushboolean(L, false);
            return 1;
        }
        delivery = std::move(deliveries().front());
        deliveries().erase(deliveries().begin());
    }
    int before = api().gettop(L);
    call_ref(L, delivery.function_ref, delivery.argument_refs);
    int results = api().gettop(L) - before;
    if (api().unref && delivery.function_ref >= 0)
        api().unref(L, delivery.function_ref);
    release_refs(L, delivery.argument_refs);
    return results;
}

std::size_t delivery_queue_size() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return deliveries().size();
}

bool queue_job(State* L, int function_index, int first_arg, int nargs,
               double delay_seconds, uint64_t& id, std::string& error) {
    if (api().type(L, function_index) != luau::kTypeFunction) {
        error = "expected function, got " + type_name(L, function_index);
        return false;
    }
    Job job;
    job.function_ref = registry_ref(L, function_index);
    for (int i = 0; i < nargs; ++i)
        job.argument_refs.push_back(registry_ref(L, first_arg + i));
    job.wake = wake_after(delay_seconds);
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        job.id = next_job_id()++;
        id = job.id;
        jobs().push_back(std::move(job));
    }
    error.clear();
    return true;
}

bool cancel_job(uint64_t id) {
    std::lock_guard<std::mutex> lock(state_mutex());
    for (Job& job : jobs()) {
        if (job.id == id && !job.started) {
            job.cancelled = true;
            return true;
        }
    }
    return false;
}

std::size_t job_count() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return jobs().size();
}

namespace {

bool take_due_job(State* L, Job& out) {
    std::vector<Job> cancelled;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        auto now = std::chrono::steady_clock::now();
        for (auto it = jobs().begin(); it != jobs().end();) {
            if (it->cancelled) {
                cancelled.push_back(std::move(*it));
                it = jobs().erase(it);
                continue;
            }
            if (it->wake <= now) {
                out = std::move(*it);
                out.started = true;
                jobs().erase(it);
                found = true;
                break;
            }
            ++it;
        }
    }
    for (Job& job : cancelled) {
        if (api().unref && job.function_ref >= 0)
            api().unref(L, job.function_ref);
        release_refs(L, job.argument_refs);
    }
    return found;
}

int run_job(State* L, Job& job) {
    int before = api().gettop(L);
    call_ref(L, job.function_ref, job.argument_refs);
    int results = api().gettop(L) - before;
    if (api().unref && job.function_ref >= 0) api().unref(L, job.function_ref);
    release_refs(L, job.argument_refs);
    return results;
}

}

int job_entry(State* L) {
    Job job;
    if (!take_due_job(L, job)) {
        compat().lua_pushboolean(L, false);
        return 1;
    }
    return run_job(L, job);
}

int job_continue(State* L, int status) {
    if (status != luau::kOk) return api().raise ? api().raise(L) : -1;
    return job_entry(L);
}

int async_continue(State* L, int status) {
    if (status == luau::kYield) return tick_entry(L);
    if (status != luau::kOk) return api().raise ? api().raise(L) : -1;
    return api().gettop(L);
}

int wait_resumed(State* L, int status) {
    if (status != luau::kOk) return api().raise ? api().raise(L) : -1;
    return api().gettop(L);
}

int resume_wait_deferred(State* L) {
    double delay = api().gettop(L) >= 1 && api().type(L, 1) == luau::kTypeNumber
                       ? compat().luaL_checknumber(L, 1)
                       : 0;
    if (!api().yield || (api().isyieldable && !api().isyieldable(L)))
        return fail(L, "wait cannot yield in this thread");
    int thread_ref = -1;
    if (api().pushthread) {
        api().pushthread(L);
        thread_ref = registry_ref(L, -1);
        api().settop(L, -2);
    }
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        if (waiters().size() < 1024)
            waiters().push_back({L, thread_ref, wake_after(delay)});
        else if (thread_ref >= 0 && api().unref)
            api().unref(L, thread_ref);
    }
    return api().yield(L, 0);
}

int suspend_ui(State* L) {
    std::string error;
    if (env_runtime().hooks.suspend_ui &&
        env_runtime().hooks.suspend_ui(L, error))
        return api().gettop(L);
    if (!error.empty()) return fail(L, error);
    return resume_wait_deferred(L);
}

std::size_t waiter_count() {
    std::lock_guard<std::mutex> lock(state_mutex());
    return waiters().size();
}

int tick_entry(State* L) {
    int handled = 0;
    if (env_runtime().hooks.tick) handled += env_runtime().hooks.tick(L);
    if (env_runtime().runtime) handled += env_runtime().runtime->drain(L, 8);
    std::vector<Waiter> due;
    {
        std::lock_guard<std::mutex> lock(state_mutex());
        auto now = std::chrono::steady_clock::now();
        for (auto it = waiters().begin(); it != waiters().end();) {
            if (it->wake <= now) {
                due.push_back(*it);
                it = waiters().erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const Waiter& waiter : due) {
        if (!api().resume || waiter.thread == L) {
            Waiter again = waiter;
            again.wake = wake_after(0.016);
            std::lock_guard<std::mutex> lock(state_mutex());
            waiters().push_back(again);
            continue;
        }
        if (api().checkstack) api().checkstack(waiter.thread, 1);
        api().pushnumber(waiter.thread, 0);
        int status = api().resume(waiter.thread, L, 1);
        if (status == luau::kOk || status == luau::kYield) ++handled;
        if (waiter.thread_ref >= 0 && api().unref)
            api().unref(waiter.thread, waiter.thread_ref);
    }
    Job job;
    while (handled < 128 && take_due_job(L, job)) {
        int before = api().gettop(L);
        run_job(L, job);
        api().settop(L, before);
        ++handled;
    }
    while (handled < 256 && delivery_queue_size() > 0) {
        int before = api().gettop(L);
        deliver_entry(L);
        api().settop(L, before);
        ++handled;
    }
    compat().lua_pushnumber(L, handled);
    return 1;
}

int tick_resume(State* L, int status) {
    if (status != luau::kOk && status != luau::kYield)
        return api().raise ? api().raise(L) : -1;
    return tick_entry(L);
}

int file_operation_op(State* L, FileOp op) {
    std::string path = compat().check_string(L, 1);
    std::string resolved, error;
    const std::string& root = executor::library().host.workspace_root;
    if (!executor::detail::normalize_workspace_path(root, path, resolved, error))
        return fail(L, error);
    std::error_code ec;
    switch (op) {
        case FileOp::Read: {
            std::ifstream in(resolved, std::ios::binary);
            if (!in) return fail(L, "path does not exist: " + path);
            std::string data((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            push_string(L, data);
            return 1;
        }
        case FileOp::Write:
        case FileOp::Append: {
            std::string data = compat().check_string(L, 2);
            std::filesystem::path parent =
                std::filesystem::path(resolved).parent_path();
            if (!parent.empty()) std::filesystem::create_directories(parent, ec);
            std::ofstream out(resolved, std::ios::binary |
                                            (op == FileOp::Append
                                                 ? std::ios::app
                                                 : std::ios::trunc));
            if (!out) return fail(L, "could not open file for writing: " + path);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
            if (!out) return fail(L, "could not write file: " + path);
            return 0;
        }
        case FileOp::IsFile:
            compat().lua_pushboolean(
                L, std::filesystem::is_regular_file(resolved, ec));
            return 1;
        case FileOp::IsFolder:
            compat().lua_pushboolean(L, std::filesystem::is_directory(resolved, ec));
            return 1;
        case FileOp::MakeFolder:
            std::filesystem::create_directories(resolved, ec);
            if (ec) return fail(L, "could not create folder: " + ec.message());
            return 0;
        case FileOp::DeleteFile:
            if (!std::filesystem::remove(resolved, ec))
                return fail(L, "path does not exist");
            return 0;
        case FileOp::DeleteFolder:
            std::filesystem::remove_all(resolved, ec);
            if (ec) return fail(L, "could not delete folder: " + ec.message());
            return 0;
    }
    return fail(L, "unknown file operation");
}

int mouse_button_op(State* L, int button, Press press) {
    auto& host = executor::library().host;
    if (!host.input) return fail(L, "mouse input is not available in this build");
    const char* action = press == Press::Down   ? "mouse1down"
                         : press == Press::Up   ? "mouse1up"
                                                : "mouse1click";
    if (button == 1)
        action = press == Press::Down ? "mouse2down"
                 : press == Press::Up ? "mouse2up"
                                      : "mouse2click";
    if (!host.input(action, button, static_cast<int>(press)))
        return fail(L, std::string(action) + " failed");
    return 0;
}

int key_op(State* L, Press press) {
    auto& host = executor::library().host;
    if (!host.input) return fail(L, "key input is not available in this build");
    double code = compat().luaL_checknumber(L, 1);
    const char* action = press == Press::Down   ? "keypress"
                         : press == Press::Up   ? "keyrelease"
                                                : "keyclick";
    if (!host.input(action, code, 0)) return fail(L, std::string(action) + " failed");
    return 0;
}

int set_readonly_op(State* L, bool readonly) {
    if (!api().setreadonly) return fail(L, "setreadonly is not bound");
    api().setreadonly(L, 1, readonly ? 1 : 0);
    return 0;
}

int query_access_op(State* L, bool writable) {
    if (!api().getreadonly) return fail(L, "isreadonly is not bound");
    bool readonly = api().getreadonly(L, 1) != 0;
    compat().lua_pushboolean(L, writable ? !readonly : readonly);
    return 1;
}

bool is_native_function(State* L, int index) {
    if (!api().getinfo || api().type(L, index) != luau::kTypeFunction) return false;
    api().pushvalue(L, index);
    luau::DebugInfo info;
    int ok = api().getinfo(L, -1, ">S", &info);
    return ok && info.what && std::string(info.what) == "C";
}

bool is_executor_function(State* L, int index) {
    if (!is_native_function(L, index)) return false;
    int target = abs_index(L, index);
    if (!push_genv(L)) return true;
    bool found = false;
    if (api().next) {
        api().pushnil(L);
        while (api().next(L, -2)) {
            if (api().rawequal && api().rawequal(L, -1, target) != 0)
                found = true;
            api().settop(L, -2);
            if (found) {
                api().settop(L, -2);
                break;
            }
        }
    }
    api().settop(L, -2);
    return found;
}

double invert_number(double value) { return value == 0 ? 0 : 1.0 / value; }
double negate_number(double value) { return -value; }
double identity_number(double value) { return value; }

template int file_operation<FileOp::Read>(State*);
template int file_operation<FileOp::Write>(State*);
template int file_operation<FileOp::Append>(State*);
template int file_operation<FileOp::IsFile>(State*);
template int file_operation<FileOp::IsFolder>(State*);
template int file_operation<FileOp::MakeFolder>(State*);
template int file_operation<FileOp::DeleteFile>(State*);
template int file_operation<FileOp::DeleteFolder>(State*);
template int mouse_button<0, Press::Down>(State*);
template int mouse_button<0, Press::Up>(State*);
template int mouse_button<0, Press::Click>(State*);
template int mouse_button<1, Press::Down>(State*);
template int mouse_button<1, Press::Up>(State*);
template int mouse_button<1, Press::Click>(State*);
template int key<Press::Down>(State*);
template int key<Press::Up>(State*);
template int key<Press::Click>(State*);
template int set_readonly<false>(State*);
template int set_readonly<true>(State*);
template int query_access<false>(State*);
template int query_access<true>(State*);
template int connection_set<false>(State*);
template int connection_set<true>(State*);
template int connection_fire<false>(State*);
template int connection_fire<true>(State*);

bool ScriptAnswers::find(std::string_view key, std::string& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    out = it->second.data;
    return true;
}

void ScriptAnswers::store(std::string key, std::string data) {
    if (data.size() > kMaxAnswerBytes) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(key);
    if (it != entries_.end()) total_size_ -= it->second.data.size();
    while (total_size_ + data.size() > kMaxAnswerTotalBytes && !entries_.empty()) {
        auto oldest = std::min_element(
            entries_.begin(), entries_.end(),
            [](const auto& a, const auto& b) { return a.second.stored < b.second.stored; });
        total_size_ -= oldest->second.data.size();
        entries_.erase(oldest);
    }
    total_size_ += data.size();
    entries_[std::move(key)] = {std::move(data), std::chrono::steady_clock::now()};
}

bool ScriptAnswers::erase(std::string_view key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    total_size_ -= it->second.data.size();
    entries_.erase(it);
    return true;
}

void ScriptAnswers::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    total_size_ = 0;
}

std::size_t ScriptAnswers::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::size_t ScriptAnswers::total_size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_size_;
}

ScriptAnswers& script_answers() {
    static ScriptAnswers value;
    return value;
}

bool exported_script(std::string_view name, std::string& out, std::string& error) {
    if (script_answers().find(name, out)) {
        error.clear();
        return true;
    }
    std::string resolved;
    const std::string& root = executor::library().host.workspace_root;
    if (!root.empty() &&
        executor::detail::normalize_workspace_path(root, name, resolved, error)) {
        std::ifstream in(resolved, std::ios::binary);
        if (in) {
            out.assign(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
            script_answers().store(std::string(name), out);
            error.clear();
            return true;
        }
    }
    error = "script is not available: " + std::string(name);
    return false;
}

bool load_script_source(State* L, std::string_view source,
                        std::string_view chunkname, std::string& error) {
    luau::Runtime* runtime = env_runtime().runtime;
    if (!runtime) runtime = executor::library().runtime;
    if (!runtime) {
        error = "Luau runtime is not installed";
        return false;
    }
    std::string cached;
    std::string key = env_witness_cache_key(source);
    if (!script_answers().find(key, cached))
        script_answers().store(key, std::string(source));
    if (!push_environment_unchecked(L, true)) {
        error = "executor environment is not installed";
        return false;
    }
    int env_index = api().gettop(L);
    bool ok = runtime->load_source(L, source, chunkname, env_index, error);
    if (!ok) {
        api().settop(L, env_index - 1);
        return false;
    }
    api().remove(L, env_index);
    error.clear();
    return true;
}

int load_script(State* L, void* context) {
    const char* chunkname = static_cast<const char*>(context);
    std::string source = compat().check_string(L, 1);
    std::string error;
    if (!load_script_source(L, source, chunkname ? chunkname : "=Eclipse", error))
        return fail(L, error);
    return 1;
}

bool bind_library(State* L, std::span<const LibraryBinding> bindings,
                  std::string& error) {
    if (!compat().ready()) {
        error = "bound Luau stack API is incomplete: " + compat().missing_slots();
        return false;
    }
    if (!push_genv(L)) {
        error = "executor environment is not installed";
        return false;
    }
    int genv = api().gettop(L);
    for (const LibraryBinding& binding : bindings) {
        if (binding.name.empty() || !binding.function) {
            api().settop(L, genv - 1);
            error = "library binding is incomplete: " + binding.name;
            return false;
        }
        int target = genv;
        if (!binding.table.empty()) {
            api().getfield(L, genv, binding.table.c_str());
            if (api().type(L, -1) != luau::kTypeTable) {
                api().settop(L, -2);
                api().createtable(L, 0, 8);
                api().pushvalue(L, -1);
                api().setfield(L, genv, binding.table.c_str());
            }
            target = api().gettop(L);
        }
        if (!compat().register_function(L, target, binding.name.c_str(),
                                        binding.function)) {
            api().settop(L, genv - 1);
            error = "could not register library function: " + binding.name;
            return false;
        }
        if (target != genv) api().settop(L, -2);
    }
    api().settop(L, genv - 1);
    error.clear();
    return true;
}

bool bind_library(State* L, std::span<const executor::Registration> registrations,
                  std::string& error) {
    std::vector<LibraryBinding> bindings;
    bindings.reserve(registrations.size());
    for (const executor::Registration& reg : registrations) {
        std::string qualified = reg.qualified_name ? reg.qualified_name : "";
        auto dot = qualified.find('.');
        LibraryBinding binding;
        if (dot != std::string::npos) {
            binding.table = qualified.substr(0, dot);
            binding.name = qualified.substr(dot + 1);
        } else {
            binding.name = qualified;
        }
        binding.function = nullptr;
        bindings.push_back(std::move(binding));
    }
    std::string missing;
    for (const LibraryBinding& binding : bindings) {
        if (!missing.empty()) missing += ",";
        missing += binding.name;
    }
    (void)L;
    error = "registration entries carry no function pointers; bind through "
            "executor::install_executor_library or LibraryBinding entries: " +
            missing;
    return false;
}

bool configure_android_clipboard(PlatformHooks hooks) {
    PlatformHooks& stored = platform_storage();
    if (hooks.set_clipboard) stored.set_clipboard = hooks.set_clipboard;
    if (hooks.get_clipboard) stored.get_clipboard = hooks.get_clipboard;
    auto& host = executor::library().host;
    if (stored.set_clipboard) host.set_clipboard = stored.set_clipboard;
    if (stored.get_clipboard) host.get_clipboard = stored.get_clipboard;
    return stored.set_clipboard || stored.get_clipboard;
}

bool configure_android_emoji(PlatformHooks hooks) {
    if (hooks.decode_emoji) platform_storage().decode_emoji = hooks.decode_emoji;
    return static_cast<bool>(platform_storage().decode_emoji);
}

bool configure_android_image_decoder(PlatformHooks hooks) {
    if (hooks.decode_image) platform_storage().decode_image = hooks.decode_image;
    return static_cast<bool>(platform_storage().decode_image);
}

bool configure_android_user_interface(PlatformHooks hooks) {
    if (hooks.user_interface)
        platform_storage().user_interface = hooks.user_interface;
    if (hooks.enable_editor) platform_storage().enable_editor = hooks.enable_editor;
    return static_cast<bool>(platform_storage().user_interface);
}

bool enable_editor() {
    if (platform_storage().enable_editor) return platform_storage().enable_editor();
    if (env_runtime().hooks.platform.enable_editor)
        return env_runtime().hooks.platform.enable_editor();
    return false;
}

bool read_string_bytes(const char* data, std::size_t length, std::string& out) {
    if (!data && length) return false;
    out.assign(data ? data : "", length);
    return true;
}

bool read_byte_array(const uint8_t* data, std::size_t length,
                     std::size_t maximum, std::string& out) {
    if ((!data && length) || length > maximum) return false;
    out.assign(reinterpret_cast<const char*>(data ? data : reinterpret_cast<const uint8_t*>("")),
               length);
    return true;
}

PlatformHooks platform_hooks() { return platform_storage(); }

#if defined(R744_ENV_HAS_JNI)
bool read_string_jni(void* env_ptr, void* value, std::string& out) {
    auto* env = static_cast<JNIEnv*>(env_ptr);
    auto* text = static_cast<jstring>(value);
    if (!env || !text) return false;
    const char* chars = env->GetStringUTFChars(text, nullptr);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    if (!chars) return false;
    out = chars;
    env->ReleaseStringUTFChars(text, chars);
    return true;
}

bool read_byte_array_jni(void* env_ptr, void* value, std::size_t maximum,
                         std::string& out) {
    auto* env = static_cast<JNIEnv*>(env_ptr);
    auto* array = static_cast<jbyteArray>(value);
    if (!env || !array) return false;
    jsize length = env->GetArrayLength(array);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    if (length < 0 || static_cast<std::size_t>(length) > maximum) return false;
    out.resize(static_cast<std::size_t>(length));
    if (length > 0)
        env->GetByteArrayRegion(array, 0, length,
                                reinterpret_cast<jbyte*>(out.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        out.clear();
        return false;
    }
    return true;
}
#endif

}
// kame_v1
