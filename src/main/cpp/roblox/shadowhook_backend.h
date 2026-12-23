#pragma once

#include "stubs.h"

#include <string>

extern "C" {

enum {
    SHADOWHOOK_MODE_SHARED = 0,
    SHADOWHOOK_MODE_UNIQUE = 1,
    SHADOWHOOK_MODE_MULTI = 2,
};

int shadowhook_init(int mode, bool debuggable);
void* shadowhook_hook_func_addr_2(void* target, void* replacement,
                                  void** original, int flags);
int shadowhook_unhook(void* stub);
int shadowhook_get_errno();
const char* shadowhook_to_errmsg(int error_number);
void shadowhook_pop_stack(void* return_address);
void* shadowhook_get_prev_func(void* replacement);
void* shadowhook_get_return_address();
void shadowhook_allow_reentrant(void* replacement);
void shadowhook_disallow_reentrant(void* replacement);
const char* shadowhook_get_version();

}

namespace r744 {

bool detach_hook(Hook& hook);
bool detach_hook_slot(int slot);
bool hook_slot_installed(int slot);
void detach_all_hook_slots();

}
