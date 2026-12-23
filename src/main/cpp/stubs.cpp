#include "stubs.h"

#include <unistd.h>

#include <cstdint>

namespace r744 {

std::size_t page_size() {
    long size = sysconf(_SC_PAGESIZE);
    return size > 0 ? static_cast<std::size_t>(size) : 4096;
}

void* align_down(void* ptr, std::size_t alignment) {
    auto value = reinterpret_cast<uintptr_t>(ptr);
    return reinterpret_cast<void*>(value & ~(alignment - 1));
}

}

#ifndef __ANDROID__
extern "C" {

int shadowhook_init(int, bool) { return -1; }
void* shadowhook_hook_func_addr_2(void*, void*, void**, int) { return nullptr; }
int shadowhook_unhook(void*) { return -1; }
int shadowhook_get_errno() { return -1; }
const char* shadowhook_to_errmsg(int) {
    return "ShadowHook is only available in the Android build";
}
void shadowhook_pop_stack(void*) {}
void* shadowhook_get_prev_func(void*) { return nullptr; }
void* shadowhook_get_return_address() { return nullptr; }
void shadowhook_allow_reentrant(void*) {}
void shadowhook_disallow_reentrant(void*) {}
const char* shadowhook_get_version() { return "host-stub"; }

}
#endif
