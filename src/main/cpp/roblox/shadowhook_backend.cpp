#include "shadowhook_backend.h"

#include <mutex>

namespace r744 {
namespace {

constexpr int kHookFlags = 1;
constexpr int kHookSlots = 6;

Hook hook_slots[kHookSlots];
std::mutex hook_mutex;
bool hooks_initialized = false;

std::string shadowhook_error() {
    const char* message = shadowhook_to_errmsg(shadowhook_get_errno());
    return message ? message : "unknown error";
}

}

bool initialize_hooks(bool enabled, std::string& err) {
    if (!enabled) {
        err = "hook installation is disabled";
        return false;
    }
    std::lock_guard<std::mutex> lock(hook_mutex);
    if (hooks_initialized) return true;
    int result = shadowhook_init(SHADOWHOOK_MODE_SHARED, false);
    if (result != 0) {
        const char* message = shadowhook_to_errmsg(result);
        err = std::string("ShadowHook initialization failed: ") +
              (message ? message : "unknown error");
        return false;
    }
    hooks_initialized = true;
    return true;
}

bool attach_hook(void* target, void* replacement, void** original, Hook& hook,
                 std::string& err) {
    if (!target || !replacement || !original || hook.target) {
        err = "invalid hook arguments";
        return false;
    }
    *original = nullptr;
    err.clear();
    void* stub = shadowhook_hook_func_addr_2(target, replacement, original,
                                             kHookFlags);
    if (!stub) {
        err = "ShadowHook installation failed: " + shadowhook_error();
        return false;
    }
    if (!*original) {
        shadowhook_unhook(stub);
        err = "ShadowHook returned no original";
        return false;
    }
    hook = {target, stub, true};
    return true;
}

bool detach_hook(Hook& hook) {
    if (!hook.target) return true;
    if (!hook.installed || !hook.stub) {
        hook = {};
        return true;
    }
    if (shadowhook_unhook(hook.stub) == 0) {
        hook = {};
        return true;
    }
    return false;
}

bool hook_raw(int slot, void* target, void* replacement, void** original) {
    if (slot < 0 || slot >= kHookSlots) return false;
    std::string err;
    std::lock_guard<std::mutex> lock(hook_mutex);
    return attach_hook(target, replacement, original, hook_slots[slot], err);
}

bool detach_hook_slot(int slot) {
    if (slot < 0 || slot >= kHookSlots) return false;
    std::lock_guard<std::mutex> lock(hook_mutex);
    return detach_hook(hook_slots[slot]);
}

bool hook_slot_installed(int slot) {
    if (slot < 0 || slot >= kHookSlots) return false;
    std::lock_guard<std::mutex> lock(hook_mutex);
    return hook_slots[slot].installed;
}

void detach_all_hook_slots() {
    std::lock_guard<std::mutex> lock(hook_mutex);
    for (int slot = kHookSlots - 1; slot >= 0; --slot)
        detach_hook(hook_slots[slot]);
}

}

extern "C" const char* shadowhook_errmsg() {
    const char* message = shadowhook_to_errmsg(shadowhook_get_errno());
    return message ? message : "unknown error";
}
