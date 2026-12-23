#include "host_services.h"

#include "actors_runtime.h"
#include "drawing_runtime.h"
#include "executor_http.h"
#include "http_client.h"
#include "overlay_state.h"
#include "reflection_runtime.h"
#include "roblox_binding.h"
#include "signals_runtime.h"
#include "socket_loop_curl.h"
#include "stubs.h"
#include "websocket_runtime.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <unordered_map>
#include <utility>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace r744::host {
namespace {

std::mutex g_mutex;
Config g_config;
bool g_configured = false;
State* g_main_state = nullptr;
std::atomic<int> g_desired_fps_cap{0};
std::string g_clipboard_cache;
bool g_clipboard_cached = false;
std::deque<std::pair<std::string, std::string>> g_console_log;
std::deque<std::pair<std::string, bool>> g_websocket_messages;
std::unique_ptr<signals::Runtime> g_signals;
luau::BoundApi* g_signals_api = nullptr;
luau::BoundApi* g_actors_api = nullptr;
std::map<void*, uint64_t> g_drawing_ids;

luau::BoundApi& api() { return bound_api(); }

bool api_ready() {
    luau::BoundApi& a = api();
    return a.gettop && a.settop && a.pushvalue && a.remove && a.type &&
           a.tolstring && a.pushnil && a.pushnumber && a.pushlstring &&
           a.pushboolean && a.createtable && a.getfield && a.setfield &&
           a.rawgeti && a.rawseti && a.pcall;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string(text.substr(begin, end - begin));
}

bool ui_request(int op, std::string_view content, std::string_view heading,
                int flags, std::string& reply, std::string& error) {
    storage::UiSend send;
    {
        std::lock_guard lock(g_mutex);
        send = g_config.ui_send;
    }
    if (!send) {
        error = "UI bridge is unavailable";
        return false;
    }
    storage::UiReply immediate;
    if (!send(op, content, heading, flags, 0, immediate, error)) return false;
    if (immediate.status == 0) {
        reply = immediate.payload;
        error.clear();
        return true;
    }
    error = immediate.payload.empty() ? "UI request failed" : immediate.payload;
    return false;
}

void ensure_storage() {
    std::string root = workspace_root_resolved();
    if (root.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    std::string error;
    if (!storage::workspace().configured() ||
        storage::workspace().root() != root)
        storage::configure_workspace(root, error);
    Config config = current_config();
    if (config.ui_send)
        storage::dialog_service().set_transport(config.ui_send,
                                                config.ui_cancel);
}

void ensure_signals() {
    luau::BoundApi* current = &api();
    std::lock_guard lock(g_mutex);
    if (!g_signals || g_signals_api != current) {
        g_signals = std::make_unique<signals::Runtime>(*current);
        g_signals_api = current;
        signals::EngineHooks hooks;
        hooks.identify = [](State* L, int index, signals::NativeSignal& native,
                            std::string& error) {
            luau::BoundApi& a = api();
            void* wrapper = a.touserdata ? a.touserdata(L, index) : nullptr;
            if (!wrapper) {
                error = "expected RBXScriptSignal";
                return false;
            }
            native.wrapper = reinterpret_cast<uintptr_t>(wrapper);
            if (a.instancecachekey) {
                void* key = a.instancecachekey(L, index);
                if (key) native.container = reinterpret_cast<uintptr_t>(key);
            }
            error.clear();
            return true;
        };
        hooks.raise = [](State*, const signals::NativeSignal&, int, int,
                         std::string& error) {
            error = "firesignal is not available in this build: engine "
                    "signal raise entry is not bound";
            return false;
        };
        hooks.replicate = [](State*, const signals::NativeSignal&, int, int,
                             std::string& error) {
            error = "replicatesignal is not available in this build: engine "
                    "replication entry is not bound";
            return false;
        };
        hooks.can_replicate = [](State*, const signals::NativeSignal&,
                                 bool& allowed, std::string& error) {
            allowed = false;
            error.clear();
            return true;
        };
        hooks.connections = [](State*, const signals::NativeSignal&,
                               std::vector<signals::NativeConnection>&,
                               std::string& error) {
            error = "getconnections is not available in this build: engine "
                    "connection list entry is not bound";
            return false;
        };
        g_signals->set_engine_hooks(std::move(hooks));
    }
}

int abs_index(State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return api().gettop(L) + index + 1;
}

std::string type_name(State* L, int index) {
    switch (api().type(L, index)) {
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

bool string_at(State* L, int index, std::string& out) {
    if (api().type(L, index) != luau::kTypeString) return false;
    std::size_t length = 0;
    const char* text = api().tolstring(L, index, &length);
    out.assign(text ? text : "", text ? length : 0);
    return true;
}

bool number_at(State* L, int index, double& out) {
    if (!api().tonumberx) return false;
    int is_number = 0;
    out = api().tonumberx(L, index, &is_number);
    return is_number != 0;
}

int index_helper(State* L) {
    std::size_t length = 0;
    const char* key = api().tolstring(L, 2, &length);
    if (!key) {
        api().pushnil(L);
        return 1;
    }
    std::string name(key, length);
    api().getfield(L, 1, name.c_str());
    return 1;
}

int set_helper(State* L) {
    std::size_t length = 0;
    const char* key = api().tolstring(L, 2, &length);
    if (!key || !api().pushcclosurek) return 0;
    std::string name(key, length);
    api().pushvalue(L, 3);
    api().setfield(L, 1, name.c_str());
    return 0;
}

bool try_getfield(State* L, int index, const char* name) {
    if (!api().pushcclosurek) return false;
    int target = abs_index(L, index);
    api().pushcclosurek(L, index_helper, "__index", 0, nullptr);
    api().pushvalue(L, target);
    push_string(L, name);
    if (api().pcall(L, 2, 1, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

bool try_setfield(State* L, int index, const char* name, int value_index) {
    if (!api().pushcclosurek) return false;
    int target = abs_index(L, index);
    int value = abs_index(L, value_index);
    api().pushcclosurek(L, set_helper, "__newindex", 0, nullptr);
    api().pushvalue(L, target);
    push_string(L, name);
    api().pushvalue(L, value);
    if (api().pcall(L, 3, 0, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

bool field_string(State* L, int index, const char* name, std::string& out) {
    if (!try_getfield(L, index, name)) return false;
    bool ok = string_at(L, -1, out);
    api().settop(L, -2);
    return ok;
}

bool call_method(State* L, int index, const char* name,
                 const std::vector<int>& args, int nresults) {
    int target = abs_index(L, index);
    std::vector<int> absolute;
    for (int arg : args) absolute.push_back(abs_index(L, arg));
    if (!try_getfield(L, target, name)) return false;
    if (api().type(L, -1) != luau::kTypeFunction) {
        api().settop(L, -2);
        return false;
    }
    int method = api().gettop(L);
    api().pushvalue(L, target);
    for (int arg : absolute) api().pushvalue(L, arg);
    if (api().pcall(L, static_cast<int>(absolute.size()) + 1, nresults, 0) !=
        luau::kOk) {
        api().settop(L, method - 1);
        return false;
    }
    api().remove(L, method);
    return true;
}

bool push_game(State* L) {
    api().getfield(L, luau::kGlobalsIndex, "game");
    if (api().type(L, -1) == luau::kTypeUserdata) return true;
    api().settop(L, -2);
    return false;
}

bool push_descendants(State* L, int root_index) {
    if (!call_method(L, root_index, "GetDescendants", {}, 1)) return false;
    if (api().type(L, -1) != luau::kTypeTable) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

int table_length(State* L, int index) {
    int target = abs_index(L, index);
    int length = 0;
    while (true) {
        api().rawgeti(L, target, length + 1);
        bool nil = api().type(L, -1) == luau::kTypeNil;
        api().settop(L, -2);
        if (nil) break;
        ++length;
        if (length > 1000000) break;
    }
    return length;
}

void finish_results(State* L, int base, int nresults) {
    int excess = api().gettop(L) - nresults - base;
    for (int i = 0; i < excess; ++i) api().remove(L, base + 1);
}

void* instance_key(State* L, int index) {
    if (api().instancecachekey) {
        void* key = api().instancecachekey(L, index);
        if (key) return key;
    }
    return api().touserdata ? api().touserdata(L, index) : nullptr;
}

bool class_is(State* L, int index, const std::set<std::string>& classes,
              std::string* class_name = nullptr) {
    std::string name;
    if (!field_string(L, index, "ClassName", name)) return false;
    if (class_name) *class_name = name;
    return classes.count(name) != 0;
}

void refresh_actors(State* L) {
    if (!push_game(L)) return;
    int game = api().gettop(L);
    if (!push_descendants(L, game)) {
        api().settop(L, game - 1);
        return;
    }
    int descendants = api().gettop(L);
    int count = table_length(L, descendants);
    for (int i = 1; i <= count; ++i) {
        api().rawgeti(L, descendants, i);
        int item = api().gettop(L);
        std::string class_name;
        if (class_is(L, item, {"Actor"}, &class_name)) {
            actors_runtime::ActorInfo info;
            info.instance = instance_key(L, item);
            info.state = L;
            field_string(L, item, "Name", info.name);
            actors_runtime::runtime().observe_actor(info);
        }
        api().settop(L, item - 1);
    }
    api().settop(L, game - 1);
}

void ensure_actors() {
    luau::BoundApi* current = &api();
    {
        std::lock_guard lock(g_mutex);
        if (g_actors_api == current &&
            actors_runtime::runtime().configured())
            return;
        g_actors_api = current;
    }
    actors_runtime::HostHooks hooks;
    hooks.instance_id = [](State* L, int index, uint64_t& id, void*& instance) {
        instance = instance_key(L, index);
        id = reinterpret_cast<uintptr_t>(instance);
        return instance != nullptr;
    };
    hooks.push_instance = [](State* L, uint64_t, void* instance) {
        if (!instance || !api().pushinstance) return false;
        api().pushinstance(L, instance);
        return true;
    };
    hooks.list_actors = [](std::vector<actors_runtime::ActorInfo>& actors) {
        State* L = nullptr;
        {
            std::lock_guard lock(g_mutex);
            L = g_main_state;
        }
        if (L && api_ready()) refresh_actors(L);
        actors = actors_runtime::runtime().actors(false);
    };
    hooks.list_scripts = [](uint64_t actor_id, bool running_only,
                            std::vector<actors_runtime::ScriptInfo>& scripts) {
        State* L = nullptr;
        {
            std::lock_guard lock(g_mutex);
            L = g_main_state;
        }
        if (!L || !api_ready() || !push_game(L)) return false;
        int game = api().gettop(L);
        if (!push_descendants(L, game)) {
            api().settop(L, game - 1);
            return false;
        }
        int descendants = api().gettop(L);
        int count = table_length(L, descendants);
        for (int i = 1; i <= count; ++i) {
            api().rawgeti(L, descendants, i);
            int item = api().gettop(L);
            std::string class_name;
            bool script = class_is(
                L, item, {"Script", "LocalScript", "ModuleScript"},
                &class_name);
            if (script) {
                bool under_actor = actor_id == 0;
                if (!under_actor && try_getfield(L, item, "Parent")) {
                    under_actor =
                        reinterpret_cast<uintptr_t>(instance_key(L, -1)) ==
                        actor_id;
                    api().settop(L, -2);
                }
                if (under_actor) {
                    actors_runtime::ScriptInfo info;
                    info.instance = instance_key(L, item);
                    info.id = reinterpret_cast<uintptr_t>(info.instance);
                    info.actor_id = actor_id;
                    info.module = class_name == "ModuleScript";
                    info.running = !info.module;
                    field_string(L, item, "Name", info.name);
                    if (!running_only || info.running)
                        scripts.push_back(std::move(info));
                }
            }
            api().settop(L, item - 1);
        }
        api().settop(L, game - 1);
        return true;
    };
    hooks.list_modules = [hooks](uint64_t actor_id,
                                 std::vector<actors_runtime::ScriptInfo>& modules) {
        std::vector<actors_runtime::ScriptInfo> scripts;
        if (!hooks.list_scripts(actor_id, false, scripts)) return false;
        for (auto& script : scripts)
            if (script.module) modules.push_back(std::move(script));
        return true;
    };
    hooks.load_source = [](State* L, std::string_view source,
                           std::string_view chunkname, int env_index,
                           std::string& error) {
        return runtime().load_source(L, source, chunkname, env_index, error);
    };
    hooks.is_parallel = [](State* L) {
        return runtime().thread_identity(L) != luau::kExecutorIdentity;
    };
    hooks.script_hash = [](State* L, int index, std::string& hash) {
        std::string source;
        if (!field_string(L, index, "Source", source) || source.empty())
            return false;
        bool ok = false;
        std::string digest =
            executor::detail::digest("sha256", source, ok);
        if (!ok) return false;
        hash = executor::detail::hex_encode(
            std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(digest.data()),
                digest.size()));
        return true;
    };
    hooks.log = [](const std::string& message) { console("info", message); };
    actors_runtime::runtime().configure(current, &runtime(),
                                        std::move(hooks));
}

void ensure_configured(State* L) {
    if (L) note_main_state(L);
    ensure_storage();
    reflection::bind(api());
    ensure_signals();
    ensure_actors();
    executor_http::Context context;
    context.api = &api();
    context.hwid = [] { return hwid(); };
    executor_http::install(std::move(context));
}

}

void configure(Config config) {
    {
        std::lock_guard lock(g_mutex);
        g_config = std::move(config);
        g_configured = true;
    }
    ensure_storage();
}

Config current_config() {
    std::lock_guard lock(g_mutex);
    return g_config;
}

std::string workspace_root_resolved() {
    std::string root = r744::workspace_root();
    if (!root.empty()) return root;
    {
        std::lock_guard lock(g_mutex);
        if (!g_config.workspace_root.empty()) return g_config.workspace_root;
    }
    std::string internals = overlay_state::path_of("");
    if (!internals.empty())
        return (std::filesystem::path(internals).parent_path() / "Workspace")
            .string();
    return "";
}

std::string hidden_gui_name() {
    {
        std::lock_guard lock(g_mutex);
        if (!g_config.hidden_gui_name.empty())
            return g_config.hidden_gui_name;
    }
    static const std::string generated = [] {
        std::string bytes = executor::detail::random_bytes(8);
        return "eclipse_" +
               executor::detail::hex_encode(std::span<const uint8_t>(
                   reinterpret_cast<const uint8_t*>(bytes.data()),
                   bytes.size()));
    }();
    return generated;
}

std::string hwid() { return device_identifier().hwid; }

executor::HttpResult http(
    const std::string& method, const std::string& url,
    const std::string& body,
    const std::vector<std::pair<std::string, std::string>>& headers) {
    Config config = current_config();
    executor_http::Request request;
    request.method = method;
    request.url = url;
    request.body = body;
    request.headers = headers;
    request.timeout_ms =
        config.http_timeout_ms > 0 ? config.http_timeout_ms : 30000;
    request.ca_info = platform::system_ca_bundle();
    bool fingerprint = false;
    for (const auto& [name, value] : headers) {
        (void)value;
        if (executor_http::request_fingerprint::is_fingerprint_header(name))
            fingerprint = true;
    }
    if (!fingerprint)
        executor_http::add_script_headers(request, hwid());
    std::atomic<bool> cancel{false};
    executor_http::Response response = executor_http::perform(request, cancel);
    executor::HttpResult out;
    out.status = response.status;
    out.body = std::move(response.body);
    out.headers = std::move(response.headers);
    out.error = !response.error.empty()
                    ? response.error
                    : (!response.status_message.empty() &&
                               (out.status < 200 || out.status >= 300)
                           ? response.status_message
                           : executor_http::http_body_error(response));
    return out;
}

bool set_clipboard(const std::string& text) {
    Config config = current_config();
    if (config.set_clipboard && config.set_clipboard(text)) {
        std::lock_guard lock(g_mutex);
        g_clipboard_cache = text;
        g_clipboard_cached = true;
        return true;
    }
    std::string reply, error;
    if (ui_request(kOpClipboardSet, text, "", 0, reply, error)) {
        std::lock_guard lock(g_mutex);
        g_clipboard_cache = text;
        g_clipboard_cached = true;
        return true;
    }
    std::lock_guard lock(g_mutex);
    g_clipboard_cache = text;
    g_clipboard_cached = true;
    return config.set_clipboard != nullptr || config.ui_send != nullptr
               ? false
               : true;
}

bool get_clipboard(std::string& text) {
    Config config = current_config();
    if (config.get_clipboard && config.get_clipboard(text)) return true;
    std::string reply, error;
    if (ui_request(kOpClipboardGet, "", "", 0, reply, error)) {
        text = reply;
        return true;
    }
    std::lock_guard lock(g_mutex);
    if (!g_clipboard_cached) return false;
    text = g_clipboard_cache;
    return true;
}

int messagebox(const std::string& text, const std::string& caption,
               int flags) {
    ensure_storage();
    Config config = current_config();
    if (!storage::dialog_service().transport_ready()) return 0;
    storage::MessageBoxResult result = storage::dialog_service().messagebox(
        text, caption, flags,
        std::chrono::milliseconds(config.dialog_timeout_ms));
    return result.ok ? result.choice : 0;
}

bool file_dialog(const std::string& kind, std::vector<std::string>& paths) {
    paths.clear();
    ensure_storage();
    if (!storage::dialog_service().transport_ready()) return false;
    storage::DialogKind dialog_kind;
    if (kind == "openfiledialog")
        dialog_kind = storage::DialogKind::OpenFile;
    else if (kind == "openfilesdialog")
        dialog_kind = storage::DialogKind::OpenFiles;
    else if (kind == "openfolderdialog")
        dialog_kind = storage::DialogKind::OpenFolder;
    else if (kind == "savefiledialog")
        dialog_kind = storage::DialogKind::SaveFile;
    else
        return false;
    Config config = current_config();
    storage::DialogResult result = storage::dialog_service().dialog(
        dialog_kind, {},
        std::chrono::milliseconds(config.dialog_timeout_ms));
    if (!result.ok || result.cancelled) return false;
    for (const auto& item : result.items)
        paths.push_back(item.uri.empty() ? item.name : item.uri);
    return !paths.empty();
}

bool input(const std::string& action, double a, double b) {
    Config config = current_config();
    if (config.input) return config.input(action, a, b);
    std::string payload = action + "\n" + std::to_string(a) + "\n" +
                          std::to_string(b);
    std::string reply, error;
    return ui_request(kOpInput, payload, "", 0, reply, error);
}

bool window_active() {
    Config config = current_config();
    if (config.window_active) return config.window_active();
    std::string reply, error;
    if (ui_request(kOpWindowActive, "", "", 0, reply, error))
        return reply != "0" && lower(trim(reply)) != "false";
    return true;
}

bool set_fps_cap(int cap) {
    if (cap < 0) return false;
    Config config = current_config();
    if (config.set_fps_cap && config.set_fps_cap(cap)) {
        g_desired_fps_cap.store(cap);
        return true;
    }
    g_desired_fps_cap.store(cap);
    return false;
}

int get_fps_cap() {
    if (api().fpstarget) return static_cast<int>(api().fpstarget());
    void* fn = binding::bound_function("fpstarget");
    if (fn) return static_cast<int>(
        reinterpret_cast<int64_t (*)()>(fn)());
    return g_desired_fps_cap.load();
}

int desired_fps_cap() { return g_desired_fps_cap.load(); }

void console(const std::string& kind, const std::string& text) {
    {
        std::lock_guard lock(g_mutex);
        g_console_log.emplace_back(kind, text);
        while (g_console_log.size() > 512) g_console_log.pop_front();
    }
    Config config = current_config();
    if (config.console) {
        config.console(kind, text);
        return;
    }
#ifdef __ANDROID__
    int priority = kind == "err"    ? ANDROID_LOG_ERROR
                   : kind == "warn" ? ANDROID_LOG_WARN
                                    : ANDROID_LOG_INFO;
    __android_log_print(priority, "Eclipse", "%s", text.c_str());
#else
    std::fprintf(stderr, "[%s] %s\n", kind.c_str(), text.c_str());
#endif
}

bool console_input(std::string& text) {
    Config config = current_config();
    if (config.console_input) return config.console_input(text);
    std::string reply, error;
    if (!ui_request(kOpConsoleInput, "", "", 0, reply, error)) return false;
    text = reply;
    return true;
}

std::vector<std::pair<std::string, std::string>> console_log() {
    std::lock_guard lock(g_mutex);
    return {g_console_log.begin(), g_console_log.end()};
}

bool websocket_connect(const std::string& url, std::string& error) {
    Config config = current_config();
    auto on_message = [config](std::string message, bool binary) {
        {
            std::lock_guard lock(g_mutex);
            g_websocket_messages.emplace_back(message, binary);
            while (g_websocket_messages.size() > 1024)
                g_websocket_messages.pop_front();
        }
        if (config.on_websocket_message)
            config.on_websocket_message(std::move(message), binary);
    };
    auto on_close = [config](uint16_t code, std::string reason) {
        if (config.on_websocket_close)
            config.on_websocket_close(code, std::move(reason));
    };
    auto on_error = [config](std::string message) {
        if (config.on_websocket_error)
            config.on_websocket_error(std::move(message));
    };
    if (socket_loop_curl::available()) {
        socket_loop_curl::Callbacks callbacks;
        callbacks.on_message = on_message;
        callbacks.on_close = on_close;
        callbacks.on_error = on_error;
        return socket_loop_curl::connect(url, std::move(callbacks), error);
    }
    websocket_runtime::Callbacks callbacks;
    callbacks.on_message = on_message;
    callbacks.on_close = on_close;
    callbacks.on_error = on_error;
    websocket_runtime::set_host_callbacks(std::move(callbacks));
    return websocket_runtime::host_connect(url, error);
}

bool websocket_send(const std::string& data) {
    if (socket_loop_curl::available())
        return socket_loop_curl::send_text(data);
    return websocket_runtime::host_send(data);
}

void websocket_close() {
    if (socket_loop_curl::available())
        socket_loop_curl::close();
    else
        websocket_runtime::host_close();
}

std::string websocket_status_json() {
    if (socket_loop_curl::available())
        return socket_loop_curl::status_json();
    return std::string("{\"connected\":") +
           (websocket_runtime::host_client().connected() ? "true" : "false") +
           ",\"queued\":" + std::to_string(websocket_queued_messages()) + "}";
}

std::size_t websocket_queued_messages() {
    std::lock_guard lock(g_mutex);
    return g_websocket_messages.size();
}

std::vector<std::pair<std::string, bool>> drain_websocket_messages() {
    std::lock_guard lock(g_mutex);
    std::vector<std::pair<std::string, bool>> out(
        g_websocket_messages.begin(), g_websocket_messages.end());
    g_websocket_messages.clear();
    return out;
}

bool deliver_ui_reply(uint64_t token, std::string_view payload) {
    return storage::dialog_service().deliver_reply(token, payload);
}

void cancel_ui_request(uint64_t token) {
    storage::dialog_service().cancel(token);
}

namespace {

int enumerate_by_class(State* L, const std::set<std::string>& classes,
                       std::string& error) {
    int base = api().gettop(L);
    if (!push_game(L)) {
        error = "game is not available";
        return -1;
    }
    int game = api().gettop(L);
    if (!push_descendants(L, game)) {
        api().settop(L, base);
        error = "game:GetDescendants() failed";
        return -1;
    }
    int descendants = api().gettop(L);
    int count = table_length(L, descendants);
    api().createtable(L, 0, 0);
    int result = api().gettop(L);
    int index = 1;
    for (int i = 1; i <= count; ++i) {
        api().rawgeti(L, descendants, i);
        int item = api().gettop(L);
        if (class_is(L, item, classes)) {
            api().pushvalue(L, item);
            api().rawseti(L, result, index++);
        }
        api().settop(L, item - 1);
    }
    finish_results(L, base, 1);
    error.clear();
    return 1;
}

bool push_instance_new(State* L, const char* class_name) {
    api().getfield(L, luau::kGlobalsIndex, "Instance");
    if (api().type(L, -1) != luau::kTypeUserdata &&
        api().type(L, -1) != luau::kTypeTable) {
        api().settop(L, -2);
        return false;
    }
    int instance_table = api().gettop(L);
    if (!try_getfield(L, instance_table, "new")) {
        api().settop(L, instance_table - 1);
        return false;
    }
    if (api().type(L, -1) != luau::kTypeFunction) {
        api().settop(L, instance_table - 1);
        return false;
    }
    push_string(L, class_name);
    if (api().pcall(L, 1, 1, 0) != luau::kOk) {
        api().settop(L, instance_table - 1);
        return false;
    }
    api().remove(L, instance_table);
    return true;
}

int get_hui(State* L, std::string& error) {
    int base = api().gettop(L);
    api().getfield(L, luau::kRegistryIndex, "eclipse.host.hui");
    if (api().type(L, -1) == luau::kTypeUserdata) {
        bool alive = try_getfield(L, -1, "Parent") &&
                     api().type(L, -1) != luau::kTypeNil;
        if (alive) api().settop(L, -2);
        if (alive) {
            finish_results(L, base, 1);
            error.clear();
            return 1;
        }
    }
    api().settop(L, base);
    if (!push_game(L)) {
        error = "gethui is not available: game is not available";
        return -1;
    }
    int game = api().gettop(L);
    int parent = 0;
    for (const char* service : {"CoreGui", "PlayerGui"}) {
        push_string(L, service);
        int name_index = api().gettop(L);
        if (call_method(L, game, "GetService", {name_index}, 1)) {
            api().remove(L, name_index);
            if (api().type(L, -1) == luau::kTypeUserdata) {
                parent = api().gettop(L);
                break;
            }
            api().settop(L, -2);
        } else {
            api().settop(L, name_index - 1);
        }
    }
    if (!parent) {
        if (try_getfield(L, game, "CoreGui") &&
            api().type(L, -1) == luau::kTypeUserdata) {
            parent = api().gettop(L);
        } else {
            api().settop(L, base);
            error = "gethui is not available: CoreGui is not accessible";
            return -1;
        }
    }
    std::string name = hidden_gui_name();
    push_string(L, name);
    int name_index = api().gettop(L);
    bool found = call_method(L, parent, "FindFirstChild", {name_index}, 1);
    api().remove(L, name_index);
    if (found && api().type(L, -1) == luau::kTypeUserdata) {
        api().pushvalue(L, -1);
        api().setfield(L, luau::kRegistryIndex, "eclipse.host.hui");
        finish_results(L, base, 1);
        error.clear();
        return 1;
    }
    if (found) api().settop(L, -2);
    if (!push_instance_new(L, "ScreenGui")) {
        api().settop(L, base);
        error = "gethui is not available: Instance.new is not accessible";
        return -1;
    }
    int gui = api().gettop(L);
    push_string(L, name);
    try_setfield(L, gui, "Name", api().gettop(L));
    api().settop(L, -2);
    api().pushboolean(L, 0);
    try_setfield(L, gui, "ResetOnSpawn", api().gettop(L));
    api().settop(L, -2);
    api().pushboolean(L, 0);
    try_setfield(L, gui, "Archivable", api().gettop(L));
    api().settop(L, -2);
    api().pushnumber(L, 999);
    try_setfield(L, gui, "DisplayOrder", api().gettop(L));
    api().settop(L, -2);
    if (!try_setfield(L, gui, "Parent", parent)) {
        api().settop(L, base);
        error = "gethui is not available: could not parent hidden gui";
        return -1;
    }
    api().pushvalue(L, gui);
    api().setfield(L, luau::kRegistryIndex, "eclipse.host.hui");
    finish_results(L, base, 1);
    error.clear();
    return 1;
}

std::string xml_escape(std::string_view text, bool attribute = false) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += attribute ? "&quot;" : "\""; break;
            case '\'': out += attribute ? "&apos;" : "'"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20 || c == '\n' ||
                    c == '\t' || c == '\r')
                    out += c;
                break;
        }
    }
    return out;
}

std::string number_text(double value) {
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value > 0 ? "INF" : "-INF";
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return buffer;
}

bool userdata_fields(State* L, int index,
                     const std::vector<const char*>& names,
                     std::vector<double>& values) {
    values.clear();
    for (const char* name : names) {
        if (!try_getfield(L, index, name)) return false;
        double value = 0;
        bool ok = number_at(L, -1, value);
        api().settop(L, -2);
        if (!ok) return false;
        values.push_back(value);
    }
    return true;
}

bool tostring_value(State* L, int index, std::string& out) {
    int target = abs_index(L, index);
    api().getfield(L, luau::kGlobalsIndex, "tostring");
    if (api().type(L, -1) != luau::kTypeFunction) {
        api().settop(L, -2);
        return false;
    }
    api().pushvalue(L, target);
    if (api().pcall(L, 1, 1, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    bool ok = string_at(L, -1, out);
    api().settop(L, -2);
    return ok;
}

const char* const kSaveProperties[] = {
    "Name", "Archivable", "Locked", "Anchored", "CanCollide", "CanQuery",
    "CanTouch", "CastShadow", "Massless", "Transparency", "Reflectance",
    "Size", "Position", "CFrame", "Orientation", "Rotation", "Velocity",
    "AssemblyLinearVelocity", "AssemblyAngularVelocity", "Color",
    "BrickColor", "Material", "Shape", "Text", "TextColor3", "TextSize",
    "Font", "Visible", "Active", "BackgroundColor3",
    "BackgroundTransparency", "BorderColor3", "BorderSizePixel", "Position",
    "Size", "AnchorPoint", "Rotation", "ZIndex", "LayoutOrder",
    "ClipsDescendants", "Image", "ImageColor3", "ImageTransparency",
    "ScaleType", "PlaceholderText", "ClearTextOnFocus", "MultiLine",
    "Value", "Disabled", "Source", "LinkedSource", "Health", "MaxHealth",
    "WalkSpeed", "JumpPower", "JumpHeight", "HipHeight", "RigType",
    "DisplayName", "Neutral", "TeamColor", "AutoAssignable", "Brightness",
    "Ambient", "OutdoorAmbient", "ClockTime", "GeographicLatitude",
    "FogColor", "FogStart", "FogEnd", "ExposureCompensation", "Gravity",
    "FieldOfView", "CameraType", "CameraSubject", "HeadColor",
    "TorsoColor", "LeftArmColor", "RightArmColor", "LeftLegColor",
    "RightLegColor", "Texture", "StudsPerTileU", "StudsPerTileV",
    "Face", "Offset", "Range", "Angle", "Shadows", "Enabled", "Rate",
    "Lifetime", "Speed", "SpreadAngle", "Acceleration", "Drag",
    "EmissionDirection", "LockedToPart", "TimeScale", "ZOffset",
    "AlwaysOnTop", "MaxDistance", "LightInfluence", "SizingMode",
    "PixelsPerStud", "CanvasSize", "ScrollBarThickness", "AutomaticSize",
    "FillDirection", "HorizontalAlignment", "VerticalAlignment", "Padding",
    "CellSize", "CellPadding", "SortOrder", "ApplyStrokeMode", "Thickness",
    "LineJoinMode", "CornerRadius", "AspectRatio", "AspectType",
    "DominantAxis", "Scale", "MinSize", "MaxSize", "MinTextSize",
    "MaxTextSize", "SoundId", "Volume", "PlaybackSpeed", "Looped",
    "Playing", "TimePosition", "RollOffMode", "EmitterSize", "MeshId",
    "TextureId", "VertexColor", "DoubleSided", "CollisionFidelity",
    "RenderFidelity", "FluidFidelity", "CustomPhysicalProperties",
    "Density", "Friction", "Elasticity", "FrictionWeight",
    "ElasticityWeight", "PlaceId", "CreatorId", "CreatorType", "GameId",
    "JobId", "PrivateServerId", "PrivateServerOwnerId", "TeleportData",
    "Character", "Team", "RespawnLocation", "MembershipType",
    "AccountAge", "UserId", "FollowUserId", "HealthDisplayType",
    "NameDisplayDistance", "HealthDisplayDistance", "DisplayDistanceType",
    "MaxZoomDistance", "MinZoomDistance", "CameraMode", "DevCameraMode",
    "DevComputerCameraMode", "DevTouchCameraMode", "DevComputerMovementMode",
    "DevTouchMovementMode", "AutoJumpEnabled", "LoadCharacterAppearance",
    "CharacterUseJumpPower", "AllowCustomAnimations", "BubbleChatEnabled",
    "ClassicChatEnabled", "ChatWindowSize", "ChatWindowPosition",
    "ChatBarDisabled", "ShowJoinLeaveMessage",
};

bool serialize_property(State* L, int instance, const char* name,
                        const std::unordered_map<void*, int>& referents,
                        std::string& out) {
    if (!try_getfield(L, instance, name)) return false;
    int value = api().gettop(L);
    int type = api().type(L, value);
    std::string property = name;
    bool wrote = false;
    auto emit = [&](const char* tag, const std::string& body) {
        out += "<" + std::string(tag) + " name=\"" +
               xml_escape(property, true) + "\">" + body + "</" + tag +
               ">\n";
        wrote = true;
    };
    if (type == luau::kTypeString) {
        std::string text;
        string_at(L, value, text);
        if (property == "Source" || property == "LinkedSource") {
            std::string safe = text;
            std::size_t pos = 0;
            while ((pos = safe.find("]]>", pos)) != std::string::npos) {
                safe.replace(pos, 3, "]]&gt;");
                pos += 6;
            }
            emit("ProtectedString", "<![CDATA[" + safe + "]]>");
        } else if (property == "Texture" || property == "Image" ||
                   property == "SoundId" || property == "MeshId" ||
                   property == "TextureId") {
            emit("Content", "<url>" + xml_escape(text) + "</url>");
        } else {
            emit("string", xml_escape(text));
        }
    } else if (type == luau::kTypeBoolean) {
        emit("bool", api().toboolean && api().toboolean(L, value)
                         ? "true"
                         : "false");
    } else if (type == luau::kTypeNumber) {
        double number = 0;
        number_at(L, value, number);
        if (property == "PlaceId" || property == "CreatorId" ||
            property == "GameId" || property == "UserId" ||
            property == "AccountAge")
            emit("int64", std::to_string(static_cast<int64_t>(number)));
        else if (property == "ZIndex" || property == "LayoutOrder" ||
                 property == "DisplayOrder" || property == "BorderSizePixel")
            emit("int", std::to_string(static_cast<int64_t>(number)));
        else
            emit("float", number_text(number));
    } else if (type == luau::kTypeUserdata) {
        std::vector<double> fields;
        std::string text;
        if (userdata_fields(L, value, {"X", "Y", "Z"}, fields) &&
            (property == "Size" || property == "Position" ||
             property == "Velocity" || property == "Orientation" ||
             property == "Rotation" || property == "Offset" ||
             property == "AssemblyLinearVelocity" ||
             property == "AssemblyAngularVelocity" ||
             property == "Acceleration" || property == "SpreadAngle")) {
            emit("Vector3", "<X>" + number_text(fields[0]) + "</X><Y>" +
                                number_text(fields[1]) + "</Y><Z>" +
                                number_text(fields[2]) + "</Z>");
        } else if (property == "CFrame" &&
                   call_method(L, value, "GetComponents", {}, -1)) {
            int count = api().gettop(L) - value;
            if (count >= 12) {
                std::vector<double> components;
                for (int i = 1; i <= 12; ++i) {
                    double component = 0;
                    number_at(L, value + i, component);
                    components.push_back(component);
                }
                std::string body;
                const char* tags[] = {"X", "Y", "Z", "R00", "R01", "R02",
                                      "R10", "R11", "R12", "R20", "R21",
                                      "R22"};
                for (int i = 0; i < 12; ++i)
                    body += "<" + std::string(tags[i]) + ">" +
                            number_text(components[i]) + "</" + tags[i] +
                            ">";
                emit("CoordinateFrame", body);
            }
            api().settop(L, value);
        } else if (userdata_fields(L, value, {"R", "G", "B"}, fields)) {
            emit("Color3", "<R>" + number_text(fields[0]) + "</R><G>" +
                               number_text(fields[1]) + "</G><B>" +
                               number_text(fields[2]) + "</B>");
        } else if (userdata_fields(L, value, {"X", "Y"}, fields) &&
                   (property == "AnchorPoint" || property == "CellSize" ||
                    property == "CellPadding")) {
            emit("Vector2", "<X>" + number_text(fields[0]) + "</X><Y>" +
                                number_text(fields[1]) + "</Y>");
        } else if (try_getfield(L, value, "Value") &&
                   api().type(L, -1) == luau::kTypeNumber) {
            double enum_value = 0;
            number_at(L, -1, enum_value);
            api().settop(L, -2);
            emit("token",
                 std::to_string(static_cast<int64_t>(enum_value)));
        } else if (referents.count(instance_key(L, value))) {
            emit("Ref", "RBX" +
                            std::to_string(referents.at(
                                instance_key(L, value))));
        } else if (tostring_value(L, value, text) && !text.empty() &&
                   property == "BrickColor") {
            emit("BrickColor", xml_escape(text));
        }
    }
    api().settop(L, value - 1);
    return wrote;
}

struct SaveContext {
    State* L;
    int instances_table;
    std::unordered_map<void*, int> referents;
    std::unordered_map<void*, std::vector<int>> children;
    std::string out;
    std::size_t written = 0;
    std::size_t limit = 100000;
    bool truncated = false;
};

bool serialize_instance(SaveContext& context, int table_index, int depth) {
    State* L = context.L;
    if (depth > 512 || context.written >= context.limit) {
        context.truncated = true;
        return false;
    }
    api().rawgeti(L, context.instances_table, table_index);
    int instance = api().gettop(L);
    std::string class_name;
    if (!field_string(L, instance, "ClassName", class_name))
        class_name = "Instance";
    void* key = instance_key(L, instance);
    int referent = context.referents.count(key)
                       ? context.referents[key]
                       : table_index;
    context.out += "<Item class=\"" + xml_escape(class_name, true) +
                   "\" referent=\"RBX" + std::to_string(referent) +
                   "\">\n<Properties>\n";
    std::set<std::string> done;
    for (const char* name : kSaveProperties) {
        if (!done.insert(name).second) continue;
        serialize_property(L, instance, name, context.referents,
                           context.out);
    }
    context.out += "</Properties>\n";
    ++context.written;
    api().settop(L, instance - 1);
    auto it = context.children.find(key);
    if (it != context.children.end()) {
        for (int child : it->second) {
            if (!serialize_instance(context, child, depth + 1)) break;
        }
    }
    context.out += "</Item>\n";
    return true;
}

int save_instance(State* L, std::string& error) {
    int base = api().gettop(L);
    std::string file_path;
    std::size_t limit = 100000;
    int root_index = 0;
    if (base >= 1 && api().type(L, 1) == luau::kTypeUserdata)
        root_index = 1;
    if (base >= 2 && api().type(L, 2) == luau::kTypeString)
        string_at(L, 2, file_path);
    for (int i = 1; i <= base; ++i) {
        if (api().type(L, i) != luau::kTypeTable) continue;
        for (const char* name : {"FilePath", "filepath", "Path", "path",
                                 "FileName", "filename"}) {
            if (field_string(L, i, name, file_path) && !file_path.empty())
                break;
        }
        for (const char* name : {"Instance", "instance", "Object",
                                 "object", "Root", "root"}) {
            if (try_getfield(L, i, name)) {
                if (api().type(L, -1) == luau::kTypeUserdata) {
                    root_index = api().gettop(L);
                    break;
                }
                api().settop(L, -2);
            }
        }
        if (try_getfield(L, i, "MaxInstances")) {
            double value = 0;
            if (number_at(L, -1, value) && value > 0)
                limit = static_cast<std::size_t>(value);
            api().settop(L, -2);
        }
    }
    if (!root_index) {
        if (!push_game(L)) {
            api().settop(L, base);
            error = "saveinstance is not available: game is not available";
            return -1;
        }
        root_index = api().gettop(L);
    }
    if (file_path.empty()) {
        std::string game_name;
        field_string(L, root_index, "Name", game_name);
        if (game_name.empty()) game_name = "place";
        for (char& c : game_name)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' &&
                c != '_')
                c = '_';
        file_path = game_name + ".rbxlx";
    }
    std::string root = workspace_root_resolved();
    std::string resolved;
    std::string path_error;
    std::filesystem::path candidate(file_path);
    if (candidate.is_absolute()) {
        std::error_code relative_error;
        std::string relative =
            std::filesystem::relative(candidate, root, relative_error)
                .string();
        if (!executor::detail::normalize_workspace_path(
                root, relative, resolved, path_error)) {
            api().settop(L, base);
            error = "saveinstance path is outside the workspace";
            return -1;
        }
    } else if (!executor::detail::normalize_workspace_path(
                   root, file_path, resolved, path_error)) {
        api().settop(L, base);
        error = "saveinstance: " + path_error;
        return -1;
    }
    if (!push_descendants(L, root_index)) {
        api().settop(L, base);
        error = "saveinstance: GetDescendants() failed";
        return -1;
    }
    int descendants = api().gettop(L);
    int count = table_length(L, descendants);
    api().createtable(L, count + 1, 0);
    int instances = api().gettop(L);
    api().pushvalue(L, root_index);
    api().rawseti(L, instances, 1);
    for (int i = 1; i <= count; ++i) {
        api().rawgeti(L, descendants, i);
        api().rawseti(L, instances, i + 1);
    }
    SaveContext context;
    context.L = L;
    context.instances_table = instances;
    context.limit = limit;
    for (int i = 1; i <= count + 1; ++i) {
        api().rawgeti(L, instances, i);
        int item = api().gettop(L);
        void* key = instance_key(L, item);
        if (key) context.referents[key] = i;
        if (i > 1 && try_getfield(L, item, "Parent")) {
            void* parent = instance_key(L, -1);
            if (parent) context.children[parent].push_back(i);
            api().settop(L, -2);
        }
        api().settop(L, item - 1);
    }
    context.out =
        "<roblox xmlns:xmime=\"http://www.w3.org/2005/05/xmlmime\" "
        "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" "
        "xsi:noNamespaceSchemaLocation=\"http://www.roblox.com/roblox.xsd\" "
        "version=\"4\">\n<External>null</External>\n<External>nil</External>\n";
    serialize_instance(context, 1, 0);
    context.out += "</roblox>\n";
    std::error_code ec;
    std::filesystem::path parent =
        std::filesystem::path(resolved).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream out(resolved, std::ios::binary | std::ios::trunc);
    if (!out) {
        api().settop(L, base);
        error = "saveinstance: could not open " + file_path;
        return -1;
    }
    out.write(context.out.data(),
              static_cast<std::streamsize>(context.out.size()));
    if (!out) {
        api().settop(L, base);
        error = "saveinstance: could not write " + file_path;
        return -1;
    }
    api().settop(L, base);
    api().pushboolean(L, 1);
    error.clear();
    return 1;
}

bool script_source(State* L, int index, std::string& source) {
    return field_string(L, index, "Source", source) && !source.empty();
}

int script_closure(State* L, int index, std::string& error) {
    int base = api().gettop(L);
    std::string source;
    if (!script_source(L, index, source)) {
        error = "script source is not readable in this build";
        return -1;
    }
    std::string name;
    field_string(L, index, "Name", name);
    int env_index = 0;
    if (executor::library().genv_ref >= 0 && api().rawgeti) {
        api().rawgeti(L, luau::kRegistryIndex,
                      executor::library().genv_ref);
        if (api().type(L, -1) == luau::kTypeTable)
            env_index = api().gettop(L);
        else
            api().settop(L, -2);
    }
    std::string load_error;
    bool ok = runtime().load_source(
        L, source, name.empty() ? "=script" : "@" + name, env_index,
        load_error);
    if (!ok) {
        api().settop(L, base);
        error = load_error.empty() ? "could not load script source"
                                   : load_error;
        return -1;
    }
    if (env_index) api().remove(L, env_index);
    error.clear();
    return 1;
}

int calling_script(State* L, std::string& error) {
    int base = api().gettop(L);
    if (api().getinfo) {
        for (int level = 2; level <= 8; ++level) {
            luau::DebugInfo info;
            if (!api().getinfo(L, level, "f", &info)) continue;
            int fn = api().gettop(L);
            if (api().getfenv) {
                api().getfenv(L, fn);
                int env = api().gettop(L);
                if (try_getfield(L, env, "script") &&
                    api().type(L, -1) == luau::kTypeUserdata) {
                    finish_results(L, base, 1);
                    error.clear();
                    return 1;
                }
                if (api().gettop(L) > env) api().settop(L, env);
                api().settop(L, fn - 1);
            } else {
                api().settop(L, fn - 1);
            }
        }
    }
    api().settop(L, base);
    api().pushnil(L);
    error.clear();
    return 1;
}

int script_env(State* L, std::string& error) {
    int base = api().gettop(L);
    int script = 0;
    if (base >= 1 && api().type(L, 1) == luau::kTypeUserdata) {
        script = 1;
    } else {
        if (calling_script(L, error) < 0) return -1;
        if (api().type(L, -1) != luau::kTypeUserdata) {
            api().settop(L, base);
            error = "getsenv: calling script is not available";
            return -1;
        }
        script = api().gettop(L);
    }
    if (script_closure(L, script, error) < 0) {
        api().settop(L, base);
        return -1;
    }
    int closure = api().gettop(L);
    if (!api().getfenv) {
        api().settop(L, base);
        error = "getsenv is not available: getfenv is not bound";
        return -1;
    }
    api().getfenv(L, closure);
    finish_results(L, base, 1);
    error.clear();
    return 1;
}

int threads_table(State* L, std::string& error) {
    int base = api().gettop(L);
    api().createtable(L, 1, 0);
    int result = api().gettop(L);
    if (api().pushthread) {
        api().pushthread(L);
        api().rawseti(L, result, 1);
    }
    finish_results(L, base, 1);
    error.clear();
    return 1;
}

struct RenderStep {
    std::string name;
    double priority = 0;
    int function_ref = -1;
};

std::map<std::string, RenderStep>& render_steps() {
    static std::map<std::string, RenderStep> steps;
    return steps;
}

int render_step_list(State* L, std::string& error) {
    int base = api().gettop(L);
    api().createtable(L, 0, 0);
    int result = api().gettop(L);
    int index = 1;
    for (const auto& [name, step] : render_steps()) {
        api().createtable(L, 0, 3);
        int entry = api().gettop(L);
        push_string(L, name);
        api().setfield(L, entry, "Name");
        api().pushnumber(L, step.priority);
        api().setfield(L, entry, "Priority");
        if (step.function_ref >= 0 && api().rawgeti) {
            api().rawgeti(L, luau::kRegistryIndex, step.function_ref);
            api().setfield(L, entry, "Function");
        }
        api().rawseti(L, result, index++);
    }
    finish_results(L, base, 1);
    error.clear();
    return 1;
}

bool drawing_setproperty(State* L, std::string& error) {
    if (api().gettop(L) < 1 || !api().touserdata) {
        error = "drawing.setproperty: object is not available";
        return false;
    }
    void* object = api().touserdata(L, 1);
    if (!object) {
        error = "drawing.setproperty: object is not available";
        return false;
    }
    std::string class_name;
    if (!field_string(L, 1, "ClassName", class_name) ||
        !drawing::kind_from_name(class_name)) {
        error.clear();
        return true;
    }
    uint64_t id = 0;
    {
        std::lock_guard lock(g_mutex);
        auto it = g_drawing_ids.find(object);
        if (it != g_drawing_ids.end()) id = it->second;
    }
    std::shared_ptr<drawing::Object> drawn;
    if (id) drawn = drawing::registry().find(id);
    if (!drawn) {
        drawn = drawing::registry().create(class_name);
        if (!drawn) {
            error.clear();
            return true;
        }
        std::lock_guard lock(g_mutex);
        if (g_drawing_ids.size() >= 65536) g_drawing_ids.clear();
        g_drawing_ids[object] = drawn->id;
    }
    for (std::string_view property :
         drawing::property_names(*drawing::kind_from_name(class_name))) {
        std::string name(property);
        if (!try_getfield(L, 1, name.c_str())) continue;
        int value = api().gettop(L);
        drawing::PropertyValue converted;
        bool have = true;
        switch (api().type(L, value)) {
            case luau::kTypeBoolean:
                converted = api().toboolean &&
                            api().toboolean(L, value) != 0;
                break;
            case luau::kTypeNumber: {
                double number = 0;
                have = number_at(L, value, number);
                converted = number;
                break;
            }
            case luau::kTypeString: {
                std::string text;
                have = string_at(L, value, text);
                converted = text;
                break;
            }
            case luau::kTypeUserdata: {
                std::vector<double> fields;
                if (userdata_fields(L, value, {"R", "G", "B"}, fields)) {
                    converted = drawing::Color{
                        static_cast<float>(fields[0]),
                        static_cast<float>(fields[1]),
                        static_cast<float>(fields[2]), 1.0f};
                } else if (userdata_fields(L, value, {"X", "Y"}, fields)) {
                    converted = ImVec2{static_cast<float>(fields[0]),
                                       static_cast<float>(fields[1])};
                } else {
                    have = false;
                }
                break;
            }
            default:
                have = false;
                break;
        }
        if (have)
            drawing::registry().set_property(drawn->id, name, converted);
        api().settop(L, value - 1);
    }
    error.clear();
    return true;
}

}

executor::HostServices make_host_services() {
    ensure_storage();
    executor::HostServices host;
    host.workspace_root = workspace_root_resolved();
    host.hwid = [] { return hwid(); };
    host.hidden_gui_name = [] { return hidden_gui_name(); };
    host.http = [](const std::string& method, const std::string& url,
                   const std::string& body,
                   const std::vector<std::pair<std::string, std::string>>&
                       headers) {
        return http(method, url, body, headers);
    };
    host.set_clipboard = [](const std::string& text) {
        return set_clipboard(text);
    };
    host.get_clipboard = [](std::string& text) {
        return get_clipboard(text);
    };
    host.messagebox = [](const std::string& text,
                         const std::string& caption, int flags) {
        return messagebox(text, caption, flags);
    };
    host.console = [](const std::string& kind, const std::string& text) {
        console(kind, text);
    };
    host.console_input = [](std::string& text) {
        return console_input(text);
    };
    host.input = [](const std::string& action, double a, double b) {
        return input(action, a, b);
    };
    host.window_active = [] { return window_active(); };
    host.set_fps_cap = [](int cap) { return set_fps_cap(cap); };
    host.get_fps_cap = [] { return get_fps_cap(); };
    host.file_dialog = [](const std::string& kind,
                          std::vector<std::string>& paths) {
        return file_dialog(kind, paths);
    };
    host.websocket_connect = [](const std::string& url,
                                std::string& error) {
        return websocket_connect(url, error);
    };
    host.websocket_send = [](const std::string& data) {
        return websocket_send(data);
    };
    host.websocket_close = [] { websocket_close(); };
    host.host_call = [](State* L, const std::string& name,
                        std::string& error) {
        return host_call(L, name, error);
    };
    return host;
}

namespace {

const char* const kHostCallNames[] = {
    "get_actors", "get_deleted_actors", "get_actor_states",
    "get_actor_threads", "get_game_state", "get_lua_state",
    "get_actor_env", "get_actor_scripts", "get_actor_running_scripts",
    "getactorloadedmodules", "run_on_actor", "run_on_actor_sync",
    "run_on_thread", "is_parallel", "get_current_actor",
    "actorenv_get_current_actor", "actorenv_isparallel", "actor_new",
    "actorproxy_execute", "actorproxy_getactors", "getscripthash",
    "cloneref", "getinstancesbyclass", "get_instances",
    "get_nil_instances", "get_scripts", "get_modules", "getloadedmodules",
    "getrunningscripts", "getcallingscript", "getscriptclosure",
    "getscriptfromthread", "getscriptthread", "dumpstring",
    "get_callback_member", "set_callback_member", "get_hidden_prop",
    "get_hidden_properties", "set_hidden_prop", "get_properties",
    "is_scriptable", "set_scriptable", "fire_signal",
    "fireclickdetector", "fireproximityprompt", "firetouchinterest",
    "get_connection", "get_signal_cons", "get_signal_arguments",
    "get_signal_arguments_info", "get_signal_whitelist",
    "replicate_signal", "can_signal_replicate", "saveinstance",
    "getthreads", "getallthreads", "getrender_step_list",
    "__getrendersteppedlist", "gethui", "getsenv", "require",
    "getcustomasset", "drawing.setproperty",
};

bool is_actor_name(std::string_view name) {
    static const std::set<std::string> names = {
        "get_actors", "get_deleted_actors", "get_actor_states",
        "get_actor_threads", "get_game_state", "get_lua_state",
        "get_actor_env", "get_actor_scripts",
        "get_actor_running_scripts", "getactorloadedmodules",
        "run_on_actor", "run_on_actor_sync", "run_on_thread",
        "is_parallel", "get_current_actor",
        "actorenv_get_current_actor", "actorenv_isparallel", "actor_new",
        "actorproxy_execute", "actorproxy_getactors", "getscripthash",
    };
    return names.count(std::string(name)) != 0;
}

bool is_reflection_name(std::string_view name) {
    static const std::set<std::string> names = {
        "cloneref", "getinstancesbyclass", "get_instances",
        "get_nil_instances", "get_callback_member", "set_callback_member",
        "get_hidden_prop", "get_hidden_properties", "set_hidden_prop",
        "get_properties", "is_scriptable", "set_scriptable",
        "fireclickdetector", "fireproximityprompt", "firetouchinterest",
    };
    return names.count(std::string(name)) != 0;
}

bool is_signal_name(std::string_view name) {
    static const std::set<std::string> names = {
        "fire_signal", "get_connection", "get_signal_cons",
        "get_signal_arguments", "get_signal_arguments_info",
        "get_signal_whitelist", "replicate_signal",
        "can_signal_replicate",
    };
    return names.count(std::string(name)) != 0;
}

int own_host_call(State* L, const std::string& name, std::string& error) {
    int base = api().gettop(L);
    if (name == "get_scripts")
        return enumerate_by_class(
            L, {"Script", "LocalScript", "ModuleScript"}, error);
    if (name == "get_modules" || name == "getloadedmodules")
        return enumerate_by_class(L, {"ModuleScript"}, error);
    if (name == "getrunningscripts")
        return enumerate_by_class(L, {"Script", "LocalScript"}, error);
    if (name == "gethui") return get_hui(L, error);
    if (name == "saveinstance") return save_instance(L, error);
    if (name == "getsenv") return script_env(L, error);
    if (name == "getcallingscript") return calling_script(L, error);
    if (name == "getthreads" || name == "getallthreads")
        return threads_table(L, error);
    if (name == "getrender_step_list" ||
        name == "__getrendersteppedlist")
        return render_step_list(L, error);
    if (name == "getscriptclosure") {
        if (base < 1 || api().type(L, 1) != luau::kTypeUserdata) {
            error = "getscriptclosure: expected script, got " +
                    (base >= 1 ? type_name(L, 1) : std::string("none"));
            return -1;
        }
        return script_closure(L, 1, error);
    }
    if (name == "dumpstring") {
        if (base < 1) {
            error = "dumpstring: expected script or function";
            return -1;
        }
        if (api().type(L, 1) == luau::kTypeString) {
            std::string source;
            string_at(L, 1, source);
            auto compiled = runtime().dump_bytecode(source);
            if (!compiled.ok()) {
                error = compiled.error.empty()
                            ? "dumpstring: compiler is not available"
                            : compiled.error;
                return -1;
            }
            push_string(L, compiled.bytecode);
            error.clear();
            return 1;
        }
        std::string source;
        if (!script_source(L, 1, source)) {
            error = "dumpstring is not available in this build: proto "
                    "bytecode access is not bound";
            return -1;
        }
        auto compiled = runtime().dump_bytecode(source);
        if (!compiled.ok()) {
            error = compiled.error.empty()
                        ? "dumpstring: compiler is not available"
                        : compiled.error;
            return -1;
        }
        push_string(L, compiled.bytecode);
        error.clear();
        return 1;
    }
    if (name == "getscriptfromthread") {
        if (base < 1 || api().type(L, 1) != luau::kTypeThread ||
            !api().getfenv) {
            api().pushnil(L);
            error.clear();
            return 1;
        }
        api().getfenv(L, 1);
        int env = api().gettop(L);
        if (try_getfield(L, env, "script") &&
            api().type(L, -1) == luau::kTypeUserdata) {
            finish_results(L, base, 1);
            error.clear();
            return 1;
        }
        api().settop(L, base);
        api().pushnil(L);
        error.clear();
        return 1;
    }
    if (name == "getscriptthread") {
        if (base >= 1 && api().type(L, 1) == luau::kTypeUserdata) {
            int saved = api().gettop(L);
            if (calling_script(L, error) >= 0 &&
                api().type(L, -1) == luau::kTypeUserdata &&
                api().rawequal && api().rawequal(L, 1, -1)) {
                api().settop(L, saved);
                if (api().pushthread) api().pushthread(L);
                else api().pushnil(L);
                error.clear();
                return 1;
            }
            api().settop(L, base);
            error = "getscriptthread is not available in this build: "
                    "script thread registry is not bound";
            return -1;
        }
        if (api().pushthread) api().pushthread(L);
        else api().pushnil(L);
        error.clear();
        return 1;
    }
    error.clear();
    return -2;
}

}

bool handles(std::string_view name) {
    for (const char* candidate : kHostCallNames)
        if (name == candidate) return true;
    return false;
}

std::span<const char* const> host_call_names() {
    return kHostCallNames;
}

bool host_call(State* L, const std::string& name, std::string& error) {
    error.clear();
    if (!L || !api_ready()) {
        error = name + " is not available in this build: bound Luau "
                       "stack API is incomplete";
        return false;
    }
    if (!handles(name)) {
        error = name + " is not available in this build: unknown host call";
        return false;
    }
    ensure_configured(L);
    int base = api().gettop(L);
    try {
        if (name == "drawing.setproperty")
            return drawing_setproperty(L, error);
        if (name == "getcustomasset") {
            std::string path;
            if (base < 1 || !string_at(L, 1, path)) {
                error = "getcustomasset: expected string, got " +
                        (base >= 1 ? type_name(L, 1) : std::string("none"));
                return false;
            }
            ensure_storage();
            std::string url;
            std::string asset_error;
            if (storage::workspace().custom_asset(path, url, asset_error)) {
                push_string(L, url);
                error.clear();
                return true;
            }
            std::string resolved;
            if (!executor::detail::normalize_workspace_path(
                    workspace_root_resolved(), path, resolved, asset_error)) {
                error = asset_error;
                return false;
            }
            push_string(L, "file://" + resolved);
            error.clear();
            return true;
        }
        if (name == "require") {
            void* fn = binding::bound_function("require");
            if (!fn && api().engine_library_fn[5])
                fn = api().engine_library_fn[5];
            if (!fn) {
                error = "require is not available in this build: engine "
                        "require entry is not bound";
                return false;
            }
            int results = reinterpret_cast<luau::CFunction>(fn)(L);
            if (results < 0) results = 0;
            finish_results(L, base, results);
            error.clear();
            return true;
        }
        if (is_actor_name(name)) {
            if (name == "get_actors" || name == "actorproxy_getactors" ||
                name == "get_deleted_actors")
                refresh_actors(L);
            if (!actors_runtime::actor_host_call(L, name, error)) {
                api().settop(L, base);
                if (error.empty())
                    error = name + " is not available in this build";
                return false;
            }
            finish_results(L, base, api().gettop(L) - base);
            error.clear();
            return true;
        }
        if (is_reflection_name(name)) {
            if (!reflection::handle_host_call(L, name, error)) {
                api().settop(L, base);
                if (error.empty())
                    error = name + " is not available in this build";
                return false;
            }
            error.clear();
            return true;
        }
        if (is_signal_name(name)) {
            ensure_signals();
            signals::Runtime* signals = nullptr;
            {
                std::lock_guard lock(g_mutex);
                signals = g_signals.get();
            }
            int results = 0;
            if (name == "fire_signal")
                results = signals->lua_firesignal(L);
            else if (name == "get_signal_cons")
                results = signals->lua_getconnections(L);
            else if (name == "get_connection")
                results = signals->lua_getconnection(L);
            else if (name == "replicate_signal")
                results = signals->lua_replicatesignal(L);
            else if (name == "can_signal_replicate")
                results = signals->lua_cansignalreplicate(L);
            else if (name == "get_signal_arguments")
                results = signals->lua_getsignalarguments(L);
            else if (name == "get_signal_arguments_info")
                results = signals->lua_getsignalargumentsinfo(L);
            else if (name == "get_signal_whitelist")
                results = signals->lua_getsignalwhitelist(L);
            finish_results(L, base, results);
            error.clear();
            return true;
        }
        int results = own_host_call(L, name, error);
        if (results < 0) {
            api().settop(L, base);
            if (error.empty())
                error = name + " is not available in this build";
            return false;
        }
        finish_results(L, base, results);
        error.clear();
        return true;
    } catch (const std::exception& exception) {
        api().settop(L, base);
        error = exception.what();
        return false;
    }
}

bool install_signal_globals(State* L, std::string& error) {
    if (!L || !api_ready()) {
        error = "bound Luau stack API is incomplete";
        return false;
    }
    ensure_configured(L);
    signals::Runtime* signals = nullptr;
    {
        std::lock_guard lock(g_mutex);
        signals = g_signals.get();
    }
    return signals->install(L, error);
}

void note_main_state(State* L) {
    std::lock_guard lock(g_mutex);
    g_main_state = L;
}

void reset_session(State* L) {
    {
        std::lock_guard lock(g_mutex);
        g_main_state = nullptr;
        g_drawing_ids.clear();
        g_websocket_messages.clear();
    }
    render_steps().clear();
    drawing::registry().clear_all();
    websocket_close();
    actors_runtime::runtime().reset_session();
    reflection::reset(L);
    if (L && api_ready()) {
        api().pushnil(L);
        api().setfield(L, luau::kRegistryIndex, "eclipse.host.hui");
    }
}

std::string status_json() {
    Config config = current_config();
    auto escape = [](const std::string& text) {
        std::string out;
        for (char c : text) {
            if (c == '"' || c == '\\') out += '\\';
            if (static_cast<unsigned char>(c) >= 0x20) out += c;
        }
        return out;
    };
    return "{\"workspace\":\"" + escape(workspace_root_resolved()) +
           "\",\"hwid_present\":" + (hwid().empty() ? "false" : "true") +
           ",\"ui_transport\":" + (config.ui_send ? "true" : "false") +
           ",\"dialog_transport\":" +
           (storage::dialog_service().transport_ready() ? "true" : "false") +
           ",\"fps_cap\":" + std::to_string(get_fps_cap()) +
           ",\"desired_fps_cap\":" + std::to_string(desired_fps_cap()) +
           ",\"websocket_queued\":" +
           std::to_string(websocket_queued_messages()) +
           ",\"host_calls\":" +
           std::to_string(std::size(kHostCallNames)) + "}";
}

}
