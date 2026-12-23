#pragma once

#include "executor_library.h"
#include "luau_runtime.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace r744::env {

struct EnvAudit {
    int index_rows = 268;
    int decompiled = 72;
    int missing = 184;
    int failed = 12;
    int unique_short_names = 188;
    int executor_registrations = 383;
    int executor_dispatch_keys = 259;
    int executor_impl_functions = 183;
};

inline constexpr EnvAudit kEnvAudit{};
std::span<const char* const> missing_env_names();
std::span<const char* const> covered_env_names();

struct PlatformHooks {
    std::function<bool(const std::string&)> set_clipboard;
    std::function<bool(std::string&)> get_clipboard;
    std::function<bool(std::string_view text, std::string& out)> decode_emoji;
    std::function<bool(std::string_view bytes, std::string& out)> decode_image;
    std::function<bool(const std::string& command, std::string_view payload,
                       std::string& reply)>
        user_interface;
    std::function<bool()> enable_editor;
};

struct EnvHooks {
    PlatformHooks platform;
    std::function<int(State*)> tick;
    std::function<bool(State*, std::string&)> install_surface;
    std::function<bool(State*, std::string&)> suspend_ui;
    std::function<void(const std::string&)> diagnostic_sink;
};

struct CallRecord {
    std::string name;
    int depth = 0;
    int stack_before = 0;
    int stack_after = 0;
    int results = 0;
    bool continuation = false;
    bool completed = false;
};

struct RootedValue {
    int ref = -1;
    int type = luau::kTypeNil;
    bool valid() const { return ref >= 0; }
};

class Compat {
public:
    void configure(luau::BoundApi* api, EnvHooks hooks = {});
    luau::BoundApi* api() const { return api_; }
    bool ready() const;
    std::string missing_slots() const;

    int lua_gettop(State* L) const;
    void lua_settop(State* L, int index) const;
    void lua_pop(State* L, int count) const;
    void lua_pushvalue(State* L, int index) const;
    void lua_remove(State* L, int index) const;
    void lua_insert(State* L, int index) const;
    void lua_replace(State* L, int index) const;
    int lua_absindex(State* L, int index) const;
    int lua_type(State* L, int index) const;
    const char* lua_typename(State* L, int type) const;
    const char* lua_tolstring(State* L, int index, std::size_t* length) const;
    void lua_pushnil(State* L) const;
    void lua_pushboolean(State* L, bool value) const;
    void lua_pushnumber(State* L, double value) const;
    void lua_pushlstring(State* L, const char* text, std::size_t length) const;
    void lua_pushstring(State* L, const char* text) const;
    int lua_getfield(State* L, int index, const char* name) const;
    void lua_setfield(State* L, int index, const char* name) const;
    void lua_newtable(State* L) const;
    void lua_setreadonly(State* L, int index, bool readonly) const;
    bool lua_getreadonly(State* L, int index) const;

    [[noreturn]] void luaL_error(State* L, const char* format, ...) const;
    void luaL_checktype(State* L, int index, int type) const;
    double luaL_checknumber(State* L, int index) const;
    const char* luaL_checklstring(State* L, int index, std::size_t* length) const;
    std::string check_string(State* L, int index) const;
    double tonumber_engine(State* L, int index, bool* ok) const;

    void diagnostic(State* L, const char* message) const;
    std::string last_diagnostic() const;
    int raise_pushed(State* L, int index) const;
    RootedValue make_rooted(State* L, int index) const;
    bool push_rooted_value(State* L, const RootedValue& value) const;
    void release_rooted(State* L, RootedValue& value) const;
    bool register_function(State* L, int table_index, const char* name,
                           luau::CFunction fn) const;

    int invoke(State* L, luau::CFunction fn, const char* name,
               bool record = true) const;
    int invoke_continuation(State* L, int status, luau::Continuation fn,
                            const char* name, bool record = true) const;
    std::vector<CallRecord> call_records() const;
    void clear_call_records() const;

private:
    luau::BoundApi* api_ = nullptr;
    EnvHooks hooks_;
    mutable std::mutex mutex_;
    mutable std::vector<CallRecord> records_;
    mutable std::string last_diagnostic_;
};

Compat& compat();

class HoldChange {
public:
    HoldChange(State* L, const Compat& compat);
    ~HoldChange();
    HoldChange(const HoldChange&) = delete;
    HoldChange& operator=(const HoldChange&) = delete;
    void restore();
    void release();
    int saved_top() const { return saved_top_; }

private:
    State* L_ = nullptr;
    const Compat* compat_ = nullptr;
    int saved_top_ = 0;
    bool active_ = false;
};

class OuterFailure {
public:
    OuterFailure(State* L, const Compat& compat);
    ~OuterFailure();
    OuterFailure(const OuterFailure&) = delete;
    OuterFailure& operator=(const OuterFailure&) = delete;
    void restore();
    void dismiss();
    int saved_top() const { return saved_top_; }

private:
    State* L_ = nullptr;
    const Compat* compat_ = nullptr;
    int saved_top_ = 0;
    bool active_ = false;
};

template <int (*Fn)(State*)>
int callback(State* L) {
    return compat().invoke(L, Fn, "callback", true);
}

template <int (*Fn)(State*, int)>
int callback_resume(State* L, int status) {
    return compat().invoke_continuation(L, status, Fn, "callback_resume", true);
}

struct EnvRuntime {
    luau::BoundApi* api = nullptr;
    luau::Runtime* runtime = nullptr;
    EnvHooks hooks;
    bool installed = false;
    bool environment_unsafe = false;
    bool require_wrapped = false;
    int original_require_ref = -1;
    int surface_callback_ref = -1;
};

EnvRuntime& env_runtime();
bool configure_env(luau::BoundApi* api, luau::Runtime* runtime, EnvHooks hooks,
                   std::string& error);
bool install_env_runtime(State* L, luau::Runtime& runtime, EnvHooks hooks,
                         std::string& error);
bool install_surface_callback(State* L, std::string& error);

bool getfenv_native(State* L, int index);
bool push_thread_environment(State* L);
bool push_thread_environment(State* L, int index);
bool source_environment(State* L, std::string_view source, std::string& error);
bool give_private_environment(State* L, int function_index, std::string& error);
bool push_environment_unchecked(State* L, bool executor_environment);
bool push_env_witness_cache(State* L, bool create);
bool remember_env_witness(State* L, std::string_view key, int index);
std::string env_witness_cache_key(std::string_view source);
std::size_t env_witness_count(State* L);
bool mark_environment_unsafe(State* L);
bool environment_unsafe(State* L);

struct FindRequest {
    int index = 0;
    bool found = false;
    int result_ref = -1;
    std::string error;
};

bool find_environment(State* L, FindRequest& request);
int run_find_environment(State* L, void* context);

int proxy_index(State* L);
int proxy_newindex(State* L);
int proxy_call(State* L);
int proxy_string(State* L);
bool push_proxy(State* L, int target_index, std::string_view kind,
                std::string& error);
bool is_proxy(State* L, int index);
std::string proxy_kind(State* L, int index);

bool install_require_wrapper(State* L, std::string& error);
int require_call(State* L);
int require_continuation(State* L, int status);
std::size_t require_cache_size(State* L);
void clear_require_cache(State* L);

int metamethod_guard_call(State* L);
int metamethod_guard_resume(State* L, int status);
bool push_metamethod_guard(State* L, int function_index, std::string_view name,
                           std::string& error);

int readiness(State* L);
int fetched(State* L);

struct ConnectionRecord {
    uint64_t id = 0;
    int function_ref = -1;
    std::string signal;
    bool connected = true;
    bool once = false;
};

bool push_connection(State* L, int function_index, std::string_view signal,
                     bool once, uint64_t& id, std::string& error);
int connection_index(State* L);
int connection_newindex(State* L);
int connection_tostring(State* L);
int connection_disconnect(State* L);
int connection_enable(State* L);
int connection_disable(State* L);
int connection_call(State* L);
int api_getconnection(State* L);
std::size_t connection_count();
bool enqueue_delivery(State* L, int function_index, int first_arg, int nargs,
                      std::string& error);
int deliver_entry(State* L);
std::size_t delivery_queue_size();

template <bool Enable>
int connection_set(State* L) {
    return Enable ? connection_enable(L) : connection_disable(L);
}

template <bool Once>
int connection_fire(State* L) {
    (void)Once;
    return connection_call(L);
}

struct Job {
    uint64_t id = 0;
    int function_ref = -1;
    std::vector<int> argument_refs;
    std::chrono::steady_clock::time_point wake{};
    bool cancelled = false;
    bool started = false;
};

bool queue_job(State* L, int function_index, int first_arg, int nargs,
               double delay_seconds, uint64_t& id, std::string& error);
bool cancel_job(uint64_t id);
std::size_t job_count();
int job_entry(State* L);
int job_continue(State* L, int status);
int async_continue(State* L, int status);
int wait_resumed(State* L, int status);
int resume_wait_deferred(State* L);
int suspend_ui(State* L);
int tick_entry(State* L);
int tick_resume(State* L, int status);
std::size_t waiter_count();

enum class FileOp : int {
    Read = 1,
    Write = 2,
    Append = 3,
    IsFile = 4,
    IsFolder = 5,
    MakeFolder = 6,
    DeleteFile = 7,
    DeleteFolder = 8,
};

int file_operation_op(State* L, FileOp op);

template <FileOp Op>
int file_operation(State* L) {
    return file_operation_op(L, Op);
}

enum class Press : int { Down = 0, Up = 1, Click = 2 };

int mouse_button_op(State* L, int button, Press press);
int key_op(State* L, Press press);
int set_readonly_op(State* L, bool readonly);
int query_access_op(State* L, bool writable);

template <int Button, Press Kind>
int mouse_button(State* L) {
    return mouse_button_op(L, Button, Kind);
}

template <Press Kind>
int key(State* L) {
    return key_op(L, Kind);
}

template <bool Readonly>
int set_readonly(State* L) {
    return set_readonly_op(L, Readonly);
}

template <bool Writable>
int query_access(State* L) {
    return query_access_op(L, Writable);
}

template <bool (*Predicate)(State*, int)>
int test_function(State* L) {
    bool result = Predicate(L, 1);
    compat().lua_pushboolean(L, result);
    return 1;
}

template <double (*Transform)(double)>
int unary(State* L) {
    double value = compat().luaL_checknumber(L, 1);
    compat().lua_pushnumber(L, Transform(value));
    return 1;
}

bool is_native_function(State* L, int index);
bool is_executor_function(State* L, int index);
double invert_number(double value);
double negate_number(double value);
double identity_number(double value);

class ScriptAnswers {
public:
    struct Entry {
        std::string data;
        std::chrono::steady_clock::time_point stored{};
    };

    bool find(std::string_view key, std::string& out) const;
    void store(std::string key, std::string data);
    bool erase(std::string_view key);
    void clear();
    std::size_t size() const;
    std::size_t total_size() const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_;
    std::size_t total_size_ = 0;
};

ScriptAnswers& script_answers();
bool exported_script(std::string_view name, std::string& out, std::string& error);
bool load_script_source(State* L, std::string_view source,
                        std::string_view chunkname, std::string& error);
int load_script(State* L, void* context);

struct LibraryBinding {
    std::string table;
    std::string name;
    luau::CFunction function = nullptr;
};

bool bind_library(State* L, std::span<const LibraryBinding> bindings,
                  std::string& error);
bool bind_library(State* L, std::span<const executor::Registration> registrations,
                  std::string& error);

bool configure_android_clipboard(PlatformHooks hooks);
bool configure_android_emoji(PlatformHooks hooks);
bool configure_android_image_decoder(PlatformHooks hooks);
bool configure_android_user_interface(PlatformHooks hooks);
bool enable_editor();
bool read_string_bytes(const char* data, std::size_t length, std::string& out);
bool read_byte_array(const uint8_t* data, std::size_t length,
                     std::size_t maximum, std::string& out);
PlatformHooks platform_hooks();

#if defined(__has_include)
#if __has_include(<jni.h>)
bool read_string_jni(void* env, void* value, std::string& out);
bool read_byte_array_jni(void* env, void* value, std::size_t maximum,
                         std::string& out);
#endif
#endif

}
