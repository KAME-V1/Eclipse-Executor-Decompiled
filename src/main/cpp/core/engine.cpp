#include "stubs.h"

#include "actors_runtime.h"
#include "autoexec_runtime.h"
#include "control_native.h"
#include "editor_render.h"
#include "config_runtime.h"
#include "executor_library.h"
#include "executor_proto.h"
#include "host_services.h"
#include "luau_bound_extra_a.h"
#include "luau_bound_extra_b.h"
#include "luau_bound_slots.h"
#include "luau_pushlstring.h"
#include "luau_unref.h"
#include "process_status.h"
#include "preflight.h"
#include "http_client.h"
#include "overlay_state.h"
#include "luau_compiler.h"
#include "roblox_binding.h"

#include <dlfcn.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <array>
#include <map>
#include <optional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace r744 {
namespace {

struct EngineState {
    std::mutex mutex;
    bool installed = false;
    bool bound = false;
    bool paused = false;
    void* roblox_handle = nullptr;
    Image image;
    EngineApi api{};
    std::string workspace;
    std::map<uint64_t, luau::JobResult> results;
    std::map<uint64_t, std::size_t> pending;
    uint64_t submitted_total = 0;
    uint64_t completed_total = 0;
    uint64_t failed_total = 0;
    uint64_t session_generation = 0;
    uint32_t boot_attempts = 0;
    std::string boot_error;
};

EngineState& state() {
    static EngineState s;
    return s;
}

luau::BoundApi& bound_api_storage() {
    static luau::BoundApi api;
    return api;
}

std::string json_escape(std::string_view text) {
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
                    const char* hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(c >> 4) & 0xf];
                    out += hex[c & 0xf];
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string derive_workspace_root() {
    std::string internals = overlay_state::path_of("");
    if (!internals.empty()) {
        std::filesystem::path root =
            std::filesystem::path(internals).parent_path() / "Workspace";
        std::error_code ec;
        std::filesystem::create_directories(root, ec);
        return root.string();
    }
    return "";
}

bool install_environment(State* L) {
    std::string error;
    if (executor::library().installed) return true;
    host::Config config;
    config.workspace_root = workspace_root();
    config.ui_send = [](int op, std::string_view content,
                        std::string_view heading, int flags, uint64_t token,
                        storage::UiReply& immediate, std::string& send_error) {
        return platform::ui_send(op, content, heading, flags, token,
                                 immediate.status, immediate.payload,
                                 send_error);
    };
    config.ui_cancel = [](uint64_t token) { platform::ui_cancel_extended(token); };
    config.console = [](const std::string& kind, const std::string& text) {
        ::ui::PushLog(kind.c_str(), text,
                      kind == "err"    ? ::ui::LogLevel::Error
                      : kind == "warn" ? ::ui::LogLevel::Warn
                                       : ::ui::LogLevel::Output);
    };
    host::configure(std::move(config));
    host::note_main_state(L);
    static executor_proto::Runtime proto_runtime(bound_api());
    executor_proto::set_shared_runtime(&proto_runtime);
    return executor::install_executor_library(L, runtime(),
                                              host::make_host_services(),
                                              error);
}

void publish_result(const luau::JobResult& result) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().pending.erase(result.ticket);
    if (result.ok) ++state().completed_total;
    else ++state().failed_total;
    state().results[result.ticket] = result;
    while (state().results.size() > 128)
        state().results.erase(state().results.begin());
}

}

luau::BoundApi& bound_api() { return bound_api_storage(); }

luau::Compiler& compiler() {
    static luau::Compiler compiler;
    static std::once_flag once;
    std::call_once(once, [] {
#ifdef ECLIPSE_STATIC_LUAU
        compiler.set_compile_fn(eclipse_luau_compile);
#endif
    });
    return compiler;
}

luau::Runtime& runtime_storage() {
    static luau::Runtime runtime(bound_api_storage(), compiler());
    return runtime;
}

luau::Runtime& runtime() {
    static std::once_flag once;
    std::call_once(once, [] {
        luau::RuntimeHooks hooks;
        hooks.install_environment = install_environment;
        hooks.push_environment = [](State* L, std::string& error) {
            return executor::push_executor_environment(L, error);
        };
        hooks.publish = publish_result;
        hooks.is_foreign_thread = [](State* L) {
            return !runtime().session_prepared() &&
                   runtime().thread_identity(L) != luau::kExecutorIdentity &&
                   runtime().queued() == 0;
        };
        runtime_storage().set_hooks(std::move(hooks));
    });
    return runtime_storage();
}

bool runtime_bound() {
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().bound;
}

bool engine_installed() {
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().installed;
}

std::size_t engine_queued() { return runtime().queued(); }

void set_workspace_root(std::string root) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().workspace = std::move(root);
}

std::string workspace_root() {
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        if (!state().workspace.empty()) return state().workspace;
    }
    std::string derived = derive_workspace_root();
    if (!derived.empty()) set_workspace_root(derived);
    return derived;
}

bool install_engine(bool emulator_confirmed, std::string& err) {
    static std::mutex install_mutex;
    std::lock_guard<std::mutex> install_lock(install_mutex);
    struct BootErrorGuard {
        std::string& err;
        ~BootErrorGuard() {
            std::lock_guard<std::mutex> lock(state().mutex);
            if (!state().installed) state().boot_error = err;
        }
    } boot_error_guard{err};
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        ++state().boot_attempts;
        if (state().installed)
            return fail(err, "already installed; use status; paused sessions "
                             "require process restart");
    }
    if (!emulator_confirmed)
        return fail(err, "hook installation requires explicit emulator confirmation");

    Image image;
    if (!find_loaded_roblox(image, err)) return false;

    void* handle = dlopen(image.path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!handle)
        return fail(err, "libroblox cannot be retained in this linker namespace");

    EngineApi api{};
    if (!bind_engine(image, api, err)) {
        dlclose(handle);
        return false;
    }

    luau::BoundApi bound;
    auto verify = [&image](uintptr_t address, const luau::BoundEntry& entry) {
        if (address < image.base || address - image.base != entry.offset)
            return false;
        Entry probe{entry.offset, {}};
        std::memcpy(probe.prologue, entry.prologue, sizeof(probe.prologue));
        uint64_t out = 0;
        return locate_function(image, probe, out) == 0 && out == address;
    };
    if (!luau::bind_bound_api(static_cast<uintptr_t>(image.base), verify, bound,
                              err)) {
        dlclose(handle);
        return false;
    }
    if (!luau::bind_pushlstring(static_cast<uintptr_t>(image.base), verify,
                                bound, err)) {
        dlclose(handle);
        return false;
    }
    if (!luau::bind_bound_extra_a(static_cast<uintptr_t>(image.base), verify,
                                  bound, err)) {
        dlclose(handle);
        return false;
    }
    if (!luau::bind_bound_extra_b(static_cast<uintptr_t>(image.base), verify,
                                  bound, err)) {
        dlclose(handle);
        return false;
    }
    if (!luau::bind_extended_bound_slots(static_cast<uintptr_t>(image.base),
                                         verify, bound, err)) {
        dlclose(handle);
        return false;
    }
    if (!luau::bind_unref(static_cast<uintptr_t>(image.base), verify, bound,
                          err)) {
        dlclose(handle);
        return false;
    }
    if (!bound.load_ready()) {
        dlclose(handle);
        return fail(err, "bound Luau load entries are incomplete");
    }

    {
        std::lock_guard<std::mutex> lock(state().mutex);
        bound_api_storage() = bound;
        state().image = image;
        state().api = api;
        state().bound = true;
    }

    binding::HookReplacements replacements;
    replacements.resume_shadowhook = engine_core::resume_hook_shadowhook;
    replacements.resume_direct =
        reinterpret_cast<void*>(&engine_core::resume_hook);
    replacements.destroy = engine_core::destroy_hook;
    replacements.game_loaded = engine_core::game_loaded_hook;
    replacements.leave_begin = engine_core::leave_begin_hook;
    replacements.do_teleport = engine_core::teleport_hook;
    replacements.submit_teleport = engine_core::teleport_submit_hook;

    EngineApi hooked = api;
    if (!binding::install_runtime_hooks(image, hooked, replacements, err)) {
        std::lock_guard<std::mutex> lock(state().mutex);
        state().bound = false;
        dlclose(handle);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(state().mutex);
        state().api = hooked;
        state().roblox_handle = handle;
        if (orig_resume) bound_api_storage().resume = orig_resume;
        state().installed = true;
        ++state().session_generation;
        state().boot_error.clear();
    }
    err = "hooks installed; waiting for native resume with Roblox "
          "environment; inherited permissions";
    return true;
}

bool engine_paused() {
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().paused;
}

void set_engine_paused(bool paused) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().paused = paused;
}

bool submit_engine(std::string_view source, uint64_t& ticket, std::string& err) {
    ticket = 0;
    if (!engine_installed() || engine_paused())
        return fail(err, "executor is not accepting work");
    if (!runtime().submit(source, ticket, err)) return false;
    std::lock_guard<std::mutex> lock(state().mutex);
    state().pending[ticket] = source.size();
    ++state().submitted_total;
    return true;
}

std::string job_status_json(uint64_t ticket) {
    if (ticket == 0 || !engine_installed())
        return "{\"ticket\":0,\"state\":\"not_installed\",\"error\":"
               "\"engine is not installed\"}";
    std::lock_guard<std::mutex> lock(state().mutex);
    auto done = state().results.find(ticket);
    if (done != state().results.end()) {
        const luau::JobResult& result = done->second;
        return "{\"ticket\":" + std::to_string(ticket) + ",\"state\":\"" +
               (result.ok ? "completed" : "failed") + "\",\"error\":\"" +
               json_escape(result.error) + "\"}";
    }
    if (state().pending.count(ticket))
        return "{\"ticket\":" + std::to_string(ticket) +
               ",\"state\":\"queued\",\"error\":\"\"}";
    return "{\"ticket\":" + std::to_string(ticket) +
           ",\"state\":\"unknown\",\"error\":\"unknown ticket\"}";
}

std::string engine_status_json() {
    process_status::Providers providers;
    providers.reflection_cache = [] { return std::array<uint64_t, 6>{}; };
    providers.proto_set_len = [] { return uint64_t{0}; };
    providers.proto_set_retired = [] { return uint64_t{0}; };
    providers.scheduler_view = [] { return process_status::SchedulerView{}; };
    providers.threads_stats = [] { return process_status::ThreadsStats{}; };
    providers.engine_faults = [] { return process_status::Faults{}; };
    providers.observed_place = [] { return uint64_t{0}; };
    providers.selected_global = [] { return uint64_t{0}; };
    providers.counted = [](uint32_t) { return uint64_t{0}; };
    providers.device_info = [] {
        std::string reply, error;
        if (!control::device_info(reply, error) || reply.empty())
            return std::optional<std::string>{};
        return std::optional<std::string>{reply};
    };
    providers.place_state_json = [] { return std::string("{}"); };
    providers.place_observations_json = [] { return std::string("[]"); };
    providers.boot_attempts = [] {
        std::lock_guard<std::mutex> lock(state().mutex);
        return state().boot_attempts;
    };
    providers.boot_ready = [] { return engine_installed() ? 1u : 0u; };
    providers.boot_error = [] {
        std::lock_guard<std::mutex> lock(state().mutex);
        return state().boot_error;
    };
    providers.async_waiting = [] {
        return static_cast<uint64_t>(runtime().waiter_count());
    };
    providers.timeline_status_json = [] { return std::string("{}"); };
    providers.actor_status_json = [] {
        return actors_runtime::actor_status_json();
    };
    providers.teleport_status_json = [] { return std::string("{}"); };
    providers.teleport_blocked = [] { return uint64_t{0}; };
    providers.teleport_client_allowed = [] { return uint64_t{0}; };
    providers.teleport_client_pending = [] {
        return static_cast<uint32_t>(autoexec::status().teleport_queued);
    };
    providers.autoexec_status_json = [] {
        autoexec::Status status = autoexec::status();
        return std::string("{\"phase\":\"") + autoexec::to_string(status.phase) +
               "\",\"generation\":" + std::to_string(status.generation) +
               ",\"teleport_queued\":" +
               std::to_string(status.teleport_queued) +
               ",\"teleport_bytes\":" +
               std::to_string(status.teleport_bytes) +
               ",\"pending\":" + std::to_string(status.pending) +
               ",\"dispatching\":" +
               (status.dispatching ? "true" : "false") + "}";
    };
    providers.session_output = [] { return std::string(); };
    providers.gc_snapshot_status = [] { return std::string("{}"); };
    providers.job_source_bytes = [](const process_status::JobEntry& job) {
        std::lock_guard<std::mutex> lock(state().mutex);
        auto it = state().pending.find(job.ticket);
        return it == state().pending.end()
                   ? uint64_t{0}
                   : static_cast<uint64_t>(it->second);
    };
    providers.admission = [] {
        if (!engine_installed()) return 0;
        return engine_paused() ? 2 : 1;
    };
    providers.engine_snapshot = [](uint32_t cap) {
        process_status::EngineSnapshot snapshot;
        std::lock_guard<std::mutex> lock(state().mutex);
        snapshot.submitted = state().submitted_total;
        snapshot.completed = state().completed_total;
        snapshot.failed = state().failed_total;
        for (auto it = state().results.rbegin();
             it != state().results.rend() && snapshot.recent.size() < cap;
             ++it) {
            const luau::JobResult& result = it->second;
            process_status::RecentEntry entry;
            entry.ticket = it->first;
            entry.outcome = result.ok ? 1 : 2;
            entry.reason = result.error.substr(0, 128);
            snapshot.recent.push_back(std::move(entry));
        }
        return snapshot;
    };
    providers.engine_jobs = [](uint32_t cap) {
        std::vector<process_status::JobEntry> jobs;
        std::lock_guard<std::mutex> lock(state().mutex);
        for (const auto& [ticket, source_bytes] : state().pending) {
            if (jobs.size() >= cap) break;
            (void)source_bytes;
            process_status::JobEntry entry;
            entry.ticket = ticket;
            entry.status = 1;
            jobs.push_back(entry);
        }
        return jobs;
    };
    providers.session_view = [] {
        process_status::SessionView view;
        std::lock_guard<std::mutex> lock(state().mutex);
        view.generation = state().session_generation;
        view.phase = state().installed ? 3 : 0;
        return view;
    };
    providers.websocket_status_json = [] {
        return host::websocket_status_json();
    };
    return process_status::build(providers);
}

}

namespace {

int copy_out(char* out, std::size_t cap, std::string_view message, int code) {
    if (out && cap) {
        std::size_t n = message.size() < cap - 1 ? message.size() : cap - 1;
        std::memcpy(out, message.data(), n);
        out[n] = '\0';
        if (message.size() > cap - 1) return -92;
    }
    return code;
}

}

extern "C" {

__attribute__((weak)) int r747_engine_set_admission(int admission);

__attribute__((visibility("default"))) int r744_check_loaded(char* out,
                                                              std::size_t cap) {
    r744::Image image;
    std::string error;
    if (!r744::find_loaded_roblox(image, error))
        return copy_out(out, cap, error, -1);
    void* handle = dlopen(image.path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!handle)
        return copy_out(
            out, cap,
            "libroblox cannot be retained in this linker namespace", -2);
    r744::EngineApi api{};
    bool bound = r744::bind_engine(image, api, error);
    dlclose(handle);
    if (!bound)
        return copy_out(out, cap, error + " hierarchy out of range", -1);
    return copy_out(out, cap,
                    "native entries match " + image.build_id +
                        "; full security/runtime review still required",
                    0);
}

__attribute__((visibility("default"))) int r744_install_engine(
    int emulator, char* out, std::size_t cap) {
    std::string error;
    bool ok = r744::install_engine(emulator == 1, error);
    return copy_out(out, cap, error, ok ? 0 : -1);
}

__attribute__((visibility("default"))) int r744_submit(const char* source,
                                                        std::size_t len,
                                                        uint64_t* ticket,
                                                        char* out,
                                                        std::size_t cap) {
    if (ticket) *ticket = 0;
    if (!source || !ticket)
        return copy_out(out, cap, "invalid source or ticket", -1);
    std::string error;
    bool ok = r744::submit_engine(std::string_view(source, len), *ticket,
                                  error);
    return copy_out(out, cap, error, ok ? 0 : -1);
}

__attribute__((visibility("default"))) int r744_pause(char* out,
                                                       std::size_t cap) {
    r744::set_engine_paused(true);
    if (r747_engine_set_admission) r747_engine_set_admission(2);
    return copy_out(
        out, cap,
        "admission paused; hooks and yielded threads remain resident", 0);
}

__attribute__((visibility("default"))) const char* r744_logging_profile() {
    return "R744_LOGGING:0:0";
}

}
