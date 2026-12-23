#pragma once

#include "luau_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct ANativeWindow;

namespace r744 {

struct Image {
    uint64_t version = 0;
    uint64_t base = 0;
    uint64_t size = 0;
    std::string path;
    std::string build_id;
    void* ranges = nullptr;
};

struct Entry {
    uint64_t offset;
    uint8_t prologue[16];
};

struct NamedEntry {
    const char* name;
    Entry e;
};

struct Hook {
    void* target = nullptr;
    void* stub = nullptr;
    bool installed = false;
};

struct EngineApi {
    void* fn[0x460 / 8] = {};
};

inline bool fail(std::string& err, const char* message) {
    err = message;
    return false;
}

std::size_t page_size();
void* align_down(void* ptr, std::size_t alignment);

int locate_function(const Image& img, const Entry& e, uint64_t& out);
void* locate(const NamedEntry& entry);
bool bind_engine(const Image& img, EngineApi& api, std::string& err);
bool find_loaded_roblox(Image& img, std::string& err);
bool initialize_hooks(bool enabled, std::string& err);
bool attach_hook(void* target, void* repl, void** orig, Hook& h, std::string& err);
bool hook_raw(int slot, void* target, void* repl, void** orig);

template <typename Replacement, typename Original>
bool hook(int slot, void* target, Replacement repl, Original* orig) {
    return hook_raw(slot, target, reinterpret_cast<void*>(repl),
                    reinterpret_cast<void**>(orig));
}

extern const NamedEntry place_callback_entries[2];
extern const NamedEntry teleport_handler_entries[2];

using ResumeFn = int (*)(State*, State*, int);
using DestroyFn = void (*)(State*);
using PlaceFn = void (*)(void*, long);
using TeleportFn = void (*)(void*, void*, int, int);
using TeleportSubmitFn = void (*)(void*, const void*, const void*);

extern ResumeFn orig_resume;
extern DestroyFn orig_destroy;
extern PlaceFn orig_game_loaded;
extern PlaceFn orig_leave_begin;
extern TeleportFn orig_do_teleport;
extern TeleportSubmitFn orig_submit_teleport;

namespace engine_core {
int resume_hook(State* L, State* co, int nargs);
int resume_hook_shadowhook(State* L, State* co, int n);
void destroy_hook(State* L);
void game_loaded_hook(void* self, long arg);
void leave_begin_hook(void* self, long arg);
void teleport_hook(void* a, void* b, int c, int d);
void teleport_submit_hook(void* a, const void* b, const void* c);
int drain_runtime(State* L);
void reset_session();
}

bool install_engine(bool emulator_confirmed, std::string& err);
bool submit_engine(std::string_view source, uint64_t& ticket, std::string& err);
bool engine_installed();
bool engine_paused();
void set_engine_paused(bool paused);
std::size_t engine_queued();
std::string job_status_json(uint64_t ticket);
std::string engine_status_json();

void set_workspace_root(std::string root);
std::string workspace_root();

luau::BoundApi& bound_api();
luau::Compiler& compiler();
luau::Runtime& runtime();
bool runtime_bound();

std::size_t registration_count();
bool registration_matches_executor();

namespace platform {
bool ui_command(int op, std::string& reply, std::string& error);
bool ui_send(int op, std::string_view content, std::string_view heading,
             int flags, uint64_t token, int& status, std::string& payload,
             std::string& error);
void ui_cancel_extended(uint64_t token);
}

namespace editor_bridge {

bool enable(std::string workspace_root);
bool enabled();

int64_t surface_create(ANativeWindow* window, int width, int height, float density);
void surface_destroy(int64_t handle);
void viewport(int width, int height, int inset, float density);
void safe_area(int left, int top, int right, int bottom);
void cutout(float left, float top);
void blur_active(bool active);
std::vector<float> blur_rects();
std::string clipboard();
bool pointer(int action, float x, float y, int source);
void scroll(float x, float y);
void key(int keycode, bool down, int modifiers);
bool input(int edit_code, std::string_view text, int count);
bool action(int action_code);
std::array<int, 13> state();

}

}

extern "C" const char* shadowhook_errmsg();
extern "C" void shadowhook_pop_stack(void* return_address);
