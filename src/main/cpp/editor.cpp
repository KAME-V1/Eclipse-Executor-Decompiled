#include "stubs.h"

#include "editor_glass.h"
#include "editor_render.h"
#include "license.h"
#include "overlay_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window.h>
#endif

namespace r744::editor_bridge {
namespace {

void log_native(const char* message) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "EclipseBootstrap", "editor: %s", message);
#else
    (void)message;
#endif
}

long long elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start)
        .count();
}

struct Bridge {
    std::mutex lifecycle_mutex;
    std::timed_mutex mutex;
    std::unique_ptr<ui::render::EditorRender> render;
    ANativeWindow* window = nullptr;
    int64_t handle = 0;
    int64_t next_handle = 1;
    bool tabs_restored = false;
    int surface_generation = 0;
    bool restore_open = false;
    std::chrono::steady_clock::time_point restore_open_at{};
    std::thread frame_thread;
    std::atomic<bool> framing{false};
    std::atomic<int> frame_generation{0};
    std::atomic<bool> enabled{false};
    std::atomic<bool> blur{false};
    int width = 0;
    int height = 0;
    int inset = 0;
    float density = 1.0f;
    int safe[4] = {0, 0, 0, 0};
    float cutout_left = 0.0f;
    float cutout_top = 0.0f;
    std::mutex pending_mutex;
    std::string workspace;
    bool pending_viewport = false;
    int pending_width = 0;
    int pending_height = 0;
    int pending_inset = 0;
    float pending_density = 1.0f;
    bool pending_safe = false;
    int pending_safe_area[4] = {0, 0, 0, 0};
    bool pending_cutout = false;
    float pending_cutout_left = 0.0f;
    float pending_cutout_top = 0.0f;
    bool pending_blur = false;
    bool pending_blur_active = false;
    std::mutex snapshot_mutex;
    ui::render::InputState snapshot_input;
    bool snapshot_open = false;
    int snapshot_toggle[4] = {0, 0, 0, 0};
    std::vector<float> snapshot_blur;
    std::mutex clipboard_mutex;
    std::string clipboard;
    std::atomic<int> paste_requests{0};
    std::atomic<int> copy_requests{0};
    std::atomic<int> dropped_inputs{0};
    std::atomic<bool> tabs_save_pending{false};
    std::atomic<long long> tabs_save_deadline_ms{0};
};

Bridge& bridge() {
    static Bridge b;
    return b;
}

void log_dropped(const char* what) {
    int n = bridge().dropped_inputs.fetch_add(1) + 1;
    if (n == 1 || n % 100 == 0)
        log_native(("dropped " + std::string(what) +
                    " while render busy (x" + std::to_string(n) + ")")
                       .c_str());
}

void apply_pending_locked(Bridge& b) {
    bool viewport = false, safe = false, cutout = false, blur = false;
    int width = 0, height = 0, inset = 0;
    float density = 1.0f, cutout_left = 0.0f, cutout_top = 0.0f;
    int safe_area[4] = {0, 0, 0, 0};
    bool blur_active = false;
    {
        std::lock_guard<std::mutex> lock(b.pending_mutex);
        viewport = b.pending_viewport;
        width = b.pending_width;
        height = b.pending_height;
        inset = b.pending_inset;
        density = b.pending_density;
        safe = b.pending_safe;
        for (int i = 0; i < 4; ++i) safe_area[i] = b.pending_safe_area[i];
        cutout = b.pending_cutout;
        cutout_left = b.pending_cutout_left;
        cutout_top = b.pending_cutout_top;
        blur = b.pending_blur;
        blur_active = b.pending_blur_active;
        b.pending_viewport = b.pending_safe = b.pending_cutout =
            b.pending_blur = false;
    }
    if (viewport) {
        if (width > 0) b.width = std::min(width, 16384);
        if (height > 0) b.height = std::min(height, 16384);
        b.inset = std::clamp(inset, 0, 16384);
        if (std::isfinite(density) && density > 0)
            b.density = std::clamp(density, 0.25f, 16.0f);
        if (b.render) b.render->viewport(b.width, b.height, b.inset, b.density);
    }
    if (safe) {
        for (int i = 0; i < 4; ++i)
            b.safe[i] = std::clamp(safe_area[i], -16384, 16384);
        if (b.render) b.render->safe_area(b.safe[0], b.safe[1], b.safe[2], b.safe[3]);
    }
    if (cutout) {
        b.cutout_left = std::isfinite(cutout_left)
                            ? std::clamp(cutout_left, -16384.0f, 16384.0f) : 0.0f;
        b.cutout_top = std::isfinite(cutout_top)
                           ? std::clamp(cutout_top, -16384.0f, 16384.0f) : 0.0f;
        if (b.render)
            b.render->safe_area(static_cast<int>(b.cutout_left),
                                static_cast<int>(b.cutout_top), b.safe[2],
                                b.safe[3]);
    }
    if (blur) {
        b.blur.store(blur_active);
        if (b.render) b.render->blur_active(blur_active);
    }
}

void try_apply_pending() {
    Bridge& b = bridge();
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (lock.try_lock()) apply_pending_locked(b);
}

void update_snapshot_locked(Bridge& b, bool frame_ok) {
    ui::render::InputState input =
        b.render ? b.render->input_state() : ui::render::InputState{};
    bool open = b.render && ::ui::AppEditorOpen();
    thread_local std::vector<float> blur;
    blur.clear();
    if (b.render && frame_ok) {
        for (const std::array<float, 5>& rect : b.render->blur_rects())
            blur.insert(blur.end(), rect.begin(), rect.end());
    }
    int toggle[4] = {0, 0, 0, 0};
    ImVec2 tmin, tmax;
    if (b.render && frame_ok && ::ui::AppToggleRect(tmin, tmax)) {
        auto clamp_coord = [](float v) {
            return std::isfinite(v)
                       ? int(std::clamp(v, -16384.0f, 32768.0f)) : 0;
        };
        toggle[0] = clamp_coord(tmin.x);
        toggle[1] = clamp_coord(tmin.y);
        toggle[2] = clamp_coord(tmax.x);
        toggle[3] = clamp_coord(tmax.y);
    }
    std::lock_guard<std::mutex> lock(b.snapshot_mutex);
    b.snapshot_input = input;
    b.snapshot_open = open;
    for (int i = 0; i < 4; ++i) b.snapshot_toggle[i] = toggle[i];
    if (b.snapshot_blur != blur) b.snapshot_blur = blur;
}

void clear_snapshot(Bridge& b) {
    std::lock_guard<std::mutex> lock(b.snapshot_mutex);
    b.snapshot_input = ui::render::InputState{};
    b.snapshot_open = false;
    for (int i = 0; i < 4; ++i) b.snapshot_toggle[i] = 0;
    b.snapshot_blur.clear();
}

std::string tabs_path() { return overlay_state::path_of("/tabs.bin"); }

bool tabs_file_exists() {
    std::string path = tabs_path();
    if (path.empty()) return false;
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

void save_tabs(const std::vector<::ui::TabText>& tabs, int active) {
    std::string path = tabs_path();
    if (path.empty()) return;
    constexpr std::size_t kBudget = 15 * 1024 * 1024;
    std::size_t kept = 0;
    std::size_t total = 64;
    for (const ::ui::TabText& tab : tabs) {
        std::size_t entry = tab.name.size() + tab.path.size() + tab.text.size() + 64;
        if (total + entry > kBudget) break;
        total += entry;
        ++kept;
    }
    if (kept < tabs.size())
        log_native(("save_tabs: keeping " + std::to_string(kept) + " of " +
                    std::to_string(tabs.size()) + " tabs within size budget")
                       .c_str());
    std::string out = "R744TABS1\n" + std::to_string(active) + "\n" +
                      std::to_string(kept) + "\n";
    for (std::size_t i = 0; i < kept; ++i) {
        const ::ui::TabText& tab = tabs[i];
        out += std::to_string(tab.name.size()) + " " +
               std::to_string(tab.path.size()) + " " +
               std::to_string(tab.text.size()) + "\n";
        out += tab.name;
        out += tab.path;
        out += tab.text;
    }
    if (!overlay_state::write_whole(path, out))
        log_native(("save_tabs: write failed for " + path).c_str());
}

void save_tabs_guarded() {
    Bridge& b = bridge();
    if (!b.tabs_restored && tabs_file_exists()) {
        log_native("save_tabs skipped: persisted tabs not restored yet");
        return;
    }
    save_tabs(::ui::AppGetTabs(nullptr), ::ui::ActiveTab());
}

long long steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

enum class TabsRestore { Ok, Unavailable, Corrupt };

TabsRestore restore_tabs() {
    std::string path = tabs_path();
    std::string data;
    if (path.empty()) return TabsRestore::Unavailable;
    if (!overlay_state::read_whole(path, 16 * 1024 * 1024, data)) {
        std::error_code ec;
        bool exists = std::filesystem::exists(path, ec);
        bool parent_ok = std::filesystem::is_directory(
            std::filesystem::path(path).parent_path(), ec);
        return (!exists && parent_ok) ? TabsRestore::Corrupt
                                      : TabsRestore::Unavailable;
    }
    std::size_t pos = 0;
    auto line = [&]() -> std::string {
        std::size_t end = data.find('\n', pos);
        if (end == std::string::npos) return "";
        std::string out = data.substr(pos, end - pos);
        pos = end + 1;
        return out;
    };
    auto parse_long = [](const std::string& text, long& value) {
        if (text.empty() || text.size() > 12) return false;
        char* end = nullptr;
        value = std::strtol(text.c_str(), &end, 10);
        return end && *end == '\0';
    };
    if (line() != "R744TABS1") return TabsRestore::Corrupt;
    long active = 0, count = 0;
    if (!parse_long(line(), active) || !parse_long(line(), count) ||
        count <= 0 || count > 64)
        return TabsRestore::Corrupt;
    std::vector<::ui::TabText> tabs;
    std::size_t total_text = 0;
    for (long i = 0; i < count; ++i) {
        std::string header = line();
        long name_len = 0, path_len = 0, text_len = 0;
        if (std::sscanf(header.c_str(), "%ld %ld %ld", &name_len, &path_len,
                        &text_len) != 3 ||
            name_len < 0 || path_len < 0 || text_len < 0 ||
            name_len > 4096 || path_len > 8192 ||
            text_len > 8 * 1024 * 1024)
            return TabsRestore::Corrupt;
        total_text += static_cast<std::size_t>(text_len);
        if (total_text > 16 * 1024 * 1024 ||
            pos + static_cast<std::size_t>(name_len + path_len + text_len) >
                data.size())
            return TabsRestore::Corrupt;
        ::ui::TabText tab;
        tab.name = data.substr(pos, static_cast<std::size_t>(name_len));
        pos += static_cast<std::size_t>(name_len);
        tab.path = data.substr(pos, static_cast<std::size_t>(path_len));
        pos += static_cast<std::size_t>(path_len);
        tab.text = data.substr(pos, static_cast<std::size_t>(text_len));
        pos += static_cast<std::size_t>(text_len);
        tabs.push_back(std::move(tab));
    }
    ::ui::AppRestoreTabs(tabs, static_cast<int>(active));
    return TabsRestore::Ok;
}

::ui::AppCallbacks make_callbacks() {
    ::ui::AppCallbacks callbacks;
    callbacks.run_code = [](const std::string& name, const std::string& source) {
        uint64_t ticket = 0;
        std::string error;
        if (submit_engine(source, ticket, error)) {
            ::ui::PushLog("execute",
                          name + " queued as job " + std::to_string(ticket),
                          ::ui::LogLevel::Info);
        } else {
            ::ui::PushLog("execute", error, ::ui::LogLevel::Error);
        }
    };
    callbacks.get_clipboard = [] {
        bridge().paste_requests.fetch_add(1);
        return std::string();
    };
    callbacks.set_clipboard = [](const std::string& text) {
        {
            std::lock_guard<std::mutex> lock(bridge().clipboard_mutex);
            bridge().clipboard = text;
        }
        bridge().copy_requests.fetch_add(1);
    };
    callbacks.tabs_changed = [](const std::vector<::ui::TabText>&, int) {
        Bridge& b = bridge();
        b.tabs_save_deadline_ms.store(steady_ms() + 800);
        b.tabs_save_pending.store(true);
    };
    return callbacks;
}

void stop_frame_thread() {
    Bridge& b = bridge();
    b.framing.store(false);
    b.frame_generation.fetch_add(1);
    if (!b.frame_thread.joinable()) return;
    if (b.frame_thread.get_id() == std::this_thread::get_id()) {
        log_native("stop_frame_thread called from frame thread; detaching");
        b.frame_thread.detach();
        return;
    }
    b.frame_thread.join();
}

void start_frame_thread() {
    Bridge& b = bridge();
    stop_frame_thread();
    b.framing.store(true);
    int generation = b.frame_generation.load();
    try {
        b.frame_thread = std::thread([generation] {
            Bridge& inner = bridge();
            int consecutive_errors = 0;
            while (inner.framing.load() &&
                   inner.frame_generation.load() == generation) {
                auto frame_start = std::chrono::steady_clock::now();
                std::string error;
                bool ok = true;
                bool have_render = true;
                bool editor_open = false;
                std::vector<::ui::TabText> save_snapshot;
                int save_active = 0;
                bool save_due = false;
                try {
                    std::lock_guard<std::timed_mutex> lock(inner.mutex);
                    apply_pending_locked(inner);
                    have_render = inner.render != nullptr;
                    if (have_render) {
                        ok = inner.render->frame(error);
                        update_snapshot_locked(inner, ok);
                        editor_open = ::ui::AppEditorOpen();
                        if (inner.tabs_save_pending.load() &&
                            steady_ms() >=
                                inner.tabs_save_deadline_ms.load()) {
                            inner.tabs_save_pending.store(false);
                            if (inner.tabs_restored ||
                                !tabs_file_exists()) {
                                save_snapshot = ::ui::AppGetTabs(nullptr);
                                save_active = ::ui::ActiveTab();
                                save_due = true;
                            }
                        }
                    }
                } catch (const std::exception& e) {
                    ok = false;
                    error = std::string("frame exception: ") + e.what();
                } catch (...) {
                    ok = false;
                    error = "frame exception: unknown";
                }
                if (save_due) save_tabs(save_snapshot, save_active);
                if (!have_render) break;
                if (ok) {
                    if (consecutive_errors > 0)
                        log_native("frame recovered after transient surface error");
                    consecutive_errors = 0;
                    auto budget = std::chrono::milliseconds(
                        editor_open ? 16 : 33);
                    auto elapsed = std::chrono::steady_clock::now() -
                                   frame_start;
                    if (elapsed < budget)
                        std::this_thread::sleep_for(budget - elapsed);
                    continue;
                }
                ++consecutive_errors;
                if (consecutive_errors == 1 || consecutive_errors % 60 == 0) {
                    try {
                        ::ui::PushLog("editor", error, ::ui::LogLevel::Error);
                    } catch (...) {
                    }
                    log_native(("frame error x" +
                                std::to_string(consecutive_errors) + ": " + error)
                                   .c_str());
                }
                int backoff = consecutive_errors >= 600
                    ? 1000
                    : std::min(16 * consecutive_errors, 250);
                std::this_thread::sleep_for(std::chrono::milliseconds(backoff));
            }
            if (inner.frame_generation.load() == generation)
                inner.framing.store(false);
            if (inner.frame_generation.load() == generation)
                clear_snapshot(inner);
            log_native("frame thread exiting");
        });
    } catch (const std::exception& e) {
        b.framing.store(false);
        log_native((std::string("frame thread start failed: ") + e.what()).c_str());
    }
}

}

bool enable(std::string workspace_root) {
    Bridge& b = bridge();
    static ui::LicenseGate license_gate = make_license_gate();
    (void)license_gate;
    log_native(("enable workspace=" + workspace_root).c_str());
    if (!workspace_root.empty()) {
        {
            std::lock_guard<std::mutex> lock(b.pending_mutex);
            b.workspace = workspace_root;
        }
        set_workspace_root(workspace_root + "/Workspace");
    }
    b.enabled.store(true);
    return true;
}

bool enabled() { return bridge().enabled.load(); }

int64_t surface_create(ANativeWindow* window, int width, int height,
                       float density) {
    Bridge& b = bridge();
    if (!window) {
        log_native("surface_create rejected: null window");
        return 0;
    }
    auto started = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lifecycle_lock(b.lifecycle_mutex);
    ui::vulkan::breadcrumb("editor_bridge surface_create start");
    stop_frame_thread();
    int64_t handle = 0;
    bool created = false;
    std::string error;
    {
        std::lock_guard<std::timed_mutex> lock(b.mutex);
        ++b.surface_generation;
        apply_pending_locked(b);
        if (width > 0) b.width = std::min(width, 16384);
        if (height > 0) b.height = std::min(height, 16384);
        if (std::isfinite(density) && density > 0)
            b.density = std::clamp(density, 0.25f, 16.0f);
        std::string root;
        {
            std::lock_guard<std::mutex> pending_lock(b.pending_mutex);
            root = b.workspace;
        }
        if (root.empty()) {
            std::string internals = overlay_state::path_of("");
            if (!internals.empty())
                root = std::filesystem::path(internals).parent_path().string();
            if (!root.empty()) {
                std::lock_guard<std::mutex> pending_lock(b.pending_mutex);
                if (b.workspace.empty()) b.workspace = root;
            }
        }
        std::string workspace = root.empty() ? workspace_root()
                                             : root + "/Scripts";
        if (!workspace.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(workspace, ec);
            std::error_code dir_ec;
            if (!std::filesystem::is_directory(workspace, dir_ec))
                log_native(("surface_create: workspace not a directory: " +
                            workspace + " (continuing fail-open)")
                               .c_str());
        } else {
            log_native("surface_create: no workspace yet (storage not "
                       "configured); continuing fail-open");
        }
        log_native(("surface_create gen=" +
                    std::to_string(b.surface_generation) + " " +
                    std::to_string(b.width) + "x" + std::to_string(b.height) +
                    " workspace=" + workspace +
                    " replacing=" + (b.render ? "1" : "0"))
                       .c_str());

        bool carry_open = ::ui::AppEditorOpen() ||
            (b.restore_open &&
             std::chrono::steady_clock::now() - b.restore_open_at <
                 std::chrono::seconds(10));
        b.restore_open = false;
        if (b.render) {
            save_tabs_guarded();
            b.render->surface_destroy();
            b.render.reset();
        }
        if (b.window) {
#ifdef __ANDROID__
            ANativeWindow_release(b.window);
#endif
            b.window = nullptr;
        }
        b.handle = 0;
        clear_snapshot(b);
        if (!b.tabs_restored) {
            TabsRestore result = restore_tabs();
            if (result == TabsRestore::Ok) {
                b.tabs_restored = true;
                log_native("tabs restored from Internals/tabs.bin");
            } else if (result == TabsRestore::Corrupt) {
                b.tabs_restored = true;
                log_native("no valid persisted tabs; using defaults");
            } else {
                log_native("tabs restore deferred: storage unavailable, "
                           "will retry on next surface_create");
            }
        }

        b.render = std::make_unique<ui::render::EditorRender>();
        b.window = window;
        handle = b.next_handle++;
        if (handle <= 0) { handle = 1; b.next_handle = 2; }
        b.handle = handle;
        created = b.render->surface_create(window, b.width, b.height,
                                           b.density, workspace.c_str(),
                                           make_callbacks(), error);
        if (!created) {
            log_native(("surface_create incomplete, will retry in frame "
                        "thread: " +
                        error)
                           .c_str());
            ::ui::PushLog("editor", error, ::ui::LogLevel::Error);
        }
        if (carry_open) {
            ::ui::AppSetEditorOpen(true);
            log_native("surface_create restored editor_open across recreate");
        }
        b.render->viewport(b.width, b.height, b.inset, b.density);
        b.render->safe_area(b.safe[0], b.safe[1], b.safe[2], b.safe[3]);
        b.render->blur_active(b.blur.load());
        apply_pending_locked(b);
        update_snapshot_locked(b, created);
        b.enabled.store(true);
    }
    log_native(("surface_create done gen=" +
                std::to_string(b.surface_generation) +
                " created=" + (created ? "1" : "0") + " in " +
                std::to_string(elapsed_ms(started)) + "ms")
                   .c_str());
    start_frame_thread();
    ui::vulkan::breadcrumb("editor_bridge surface_create done");
    return handle;
}

void surface_destroy(int64_t handle) {
    Bridge& b = bridge();
    auto started = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lifecycle_lock(b.lifecycle_mutex);
    {
        std::lock_guard<std::timed_mutex> lock(b.mutex);
        if (handle != 0 && b.render && handle != b.handle) {
            log_native("surface_destroy ignored: stale handle");
            return;
        }
    }
    ui::vulkan::breadcrumb("editor_bridge surface_destroy start");
    stop_frame_thread();
    {
        std::lock_guard<std::timed_mutex> lock(b.mutex);
        if (handle != 0 && b.render && handle != b.handle) return;
        b.tabs_save_pending.store(false);
        b.restore_open = ::ui::AppEditorOpen();
        b.restore_open_at = std::chrono::steady_clock::now();
        if (b.render) {
            log_native(("surface_destroy gen=" +
                        std::to_string(b.surface_generation))
                           .c_str());
            save_tabs_guarded();
            b.render->surface_destroy();
            b.render.reset();
        }
        if (b.window) {
#ifdef __ANDROID__
            ANativeWindow_release(b.window);
#endif
            b.window = nullptr;
        }
        b.handle = 0;
        clear_snapshot(b);
    }
    log_native(("surface_destroy done in " +
                std::to_string(elapsed_ms(started)) + "ms")
                   .c_str());
    ui::vulkan::breadcrumb("editor_bridge surface_destroy done");
}

void viewport(int width, int height, int inset, float density) {
    Bridge& b = bridge();
    {
        std::lock_guard<std::mutex> lock(b.pending_mutex);
        b.pending_viewport = true;
        b.pending_width = width;
        b.pending_height = height;
        b.pending_inset = inset;
        b.pending_density = density;
    }
    try_apply_pending();
}

void safe_area(int left, int top, int right, int bottom) {
    Bridge& b = bridge();
    {
        std::lock_guard<std::mutex> lock(b.pending_mutex);
        b.pending_safe = true;
        b.pending_safe_area[0] = left;
        b.pending_safe_area[1] = top;
        b.pending_safe_area[2] = right;
        b.pending_safe_area[3] = bottom;
    }
    try_apply_pending();
}

void cutout(float left, float top) {
    Bridge& b = bridge();
    {
        std::lock_guard<std::mutex> lock(b.pending_mutex);
        b.pending_cutout = true;
        b.pending_cutout_left = left;
        b.pending_cutout_top = top;
    }
    try_apply_pending();
}

void blur_active(bool active) {
    Bridge& b = bridge();
    b.blur.store(active);
    ::ui::glass::set_backdrop_active(active);
    {
        std::lock_guard<std::mutex> lock(b.pending_mutex);
        b.pending_blur = true;
        b.pending_blur_active = active;
    }
    try_apply_pending();
}

std::vector<float> blur_rects() {
    Bridge& b = bridge();
    std::lock_guard<std::mutex> lock(b.snapshot_mutex);
    return b.snapshot_blur;
}

std::string clipboard() {
    Bridge& b = bridge();
    {
        std::lock_guard<std::mutex> lock(b.clipboard_mutex);
        if (!b.clipboard.empty()) return b.clipboard;
    }
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("clipboard read");
        return std::string();
    }
    return b.render ? b.render->clipboard_text() : std::string();
}

bool pointer(int action, float x, float y, int source) {
    Bridge& b = bridge();
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("pointer event");
        return false;
    }
    return b.render && b.render->pointer(action, x, y, source);
}

void scroll(float x, float y) {
    Bridge& b = bridge();
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("scroll event");
        return;
    }
    if (b.render) b.render->scroll(x, y);
}

void key(int keycode, bool down, int modifiers) {
    Bridge& b = bridge();
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("key event");
        return;
    }
    if (b.render) b.render->key(keycode, down, modifiers);
}

bool input(int edit_code, std::string_view text, int count) {
    Bridge& b = bridge();
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("text input");
        return false;
    }
    if (!b.render) return false;
    return b.render->text_input(edit_code, text, count);
}

bool action(int action_code) {
    Bridge& b = bridge();
    if (action_code == 6) {
        surface_destroy(0);
        return true;
    }
    std::unique_lock<std::timed_mutex> lock(b.mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(50))) {
        log_dropped("editor action");
        return false;
    }
    if (!b.render) return false;
    b.render->action(action_code);
    return true;
}

std::array<int, 13> state() {
    Bridge& b = bridge();
    std::array<int, 13> out{};
    ui::render::InputState input;
    bool open = false;
    int toggle[4] = {0, 0, 0, 0};
    {
        std::lock_guard<std::mutex> lock(b.snapshot_mutex);
        input = b.snapshot_input;
        open = b.snapshot_open;
        for (int i = 0; i < 4; ++i) toggle[i] = b.snapshot_toggle[i];
    }
    out[0] = 1;
    out[1] = input.want_mouse ? 1 : 0;
    out[2] = input.want_keyboard ? 1 : 0;
    out[3] = input.want_text_input ? 1 : 0;
    out[4] = open ? 1 : 0;
    out[5] = input.want_text_input ? 1 : 0;
    out[6] = b.blur.load() ? 1 : 0;
    out[7] = b.paste_requests.load();
    out[8] = b.copy_requests.load();
    for (int i = 0; i < 4; ++i) out[9 + i] = toggle[i];
    return out;
}

}
