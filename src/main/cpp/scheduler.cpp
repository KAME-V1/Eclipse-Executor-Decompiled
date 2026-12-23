#include "stubs.h"

#include <atomic>

namespace r744 {
namespace engine_core {
namespace {

std::atomic<bool> draining{false};
std::atomic<bool> game_loaded{false};

struct DrainGuard {
    bool held = false;
    DrainGuard() {
        bool expected = false;
        held = draining.compare_exchange_strong(expected, true);
    }
    ~DrainGuard() {
        if (held) draining.store(false);
    }
};

}

int drain_runtime(State* L) {
    if (!L || !engine_installed() || engine_paused()) return 0;
    if (!game_loaded.load() && !runtime().session_prepared()) return 0;
    if (runtime().queued() == 0 && runtime().waiter_count() == 0) return 0;
    DrainGuard guard;
    if (!guard.held) return 0;
    return runtime().drain(L, 8);
}

void reset_session() { runtime().reset_session(); }

int resume_hook(State* L, State* co, int nargs) {
    drain_runtime(L);
    if (orig_resume) return orig_resume(L, co, nargs);
    if (L && bound_api().pushstring)
        bound_api().pushstring(L, "resume original is not bound");
    return luau::kErrRun;
}

int resume_hook_shadowhook(State* L, State* co, int nargs) {
    shadowhook_pop_stack(__builtin_return_address(0));
    return resume_hook(L, co, nargs);
}

void destroy_hook(State* L) {
    shadowhook_pop_stack(__builtin_return_address(0));
    if (L && L == runtime().session_state()) reset_session();
    if (orig_destroy) orig_destroy(L);
}

void game_loaded_hook(void* self, long arg) {
    shadowhook_pop_stack(__builtin_return_address(0));
    if (orig_game_loaded) orig_game_loaded(self, arg);
    game_loaded.store(true);
}

void leave_begin_hook(void* self, long arg) {
    shadowhook_pop_stack(__builtin_return_address(0));
    game_loaded.store(false);
    reset_session();
    if (orig_leave_begin) orig_leave_begin(self, arg);
}

void teleport_hook(void* a, void* b, int c, int d) {
    shadowhook_pop_stack(__builtin_return_address(0));
    if (orig_do_teleport) orig_do_teleport(a, b, c, d);
}

void teleport_submit_hook(void* a, const void* b, const void* c) {
    shadowhook_pop_stack(__builtin_return_address(0));
    if (orig_submit_teleport) orig_submit_teleport(a, b, c);
}

}
}
