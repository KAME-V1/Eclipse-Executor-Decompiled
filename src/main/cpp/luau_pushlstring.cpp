#include "luau_pushlstring.h"

namespace r744::luau {
namespace {

constexpr BoundEntry kPushlstringEntry{
    "extended_bound_slots", "pushlstring", kPushlstringOffset,
    {0xfd, 0x7b, 0xbd, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9,
     0xfd, 0x03, 0x00, 0x91}};

constexpr BoundEntry kPushstringEntry{
    "extended_bound_slots", "pushstring", kPushstringOffset,
    {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x03, 0x00, 0x91,
     0xf4, 0x03, 0x00, 0xaa}};

}

const BoundEntry& pushlstring_entry() {
    return kPushlstringEntry;
}

const BoundEntry& pushstring_entry() {
    return kPushstringEntry;
}

bool bind_pushlstring(uintptr_t base, const PrologueCheck& verify,
                      BoundApi& api, std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }

    const uintptr_t pushlstring_address = base + kPushlstringOffset;
    const uintptr_t pushstring_address = base + kPushstringOffset;
    if (verify && !verify(pushlstring_address, kPushlstringEntry)) {
        error = "prologue mismatch for pushlstring";
        return false;
    }
    if (verify && !verify(pushstring_address, kPushstringEntry)) {
        error = "prologue mismatch for pushstring";
        return false;
    }

    api.pushlstring =
        reinterpret_cast<void (*)(State*, const char*, std::size_t)>(
            pushlstring_address);
    api.pushstring =
        reinterpret_cast<void (*)(State*, const char*)>(pushstring_address);
    error.clear();
    return pushlstring_ready(api);
}

bool pushlstring_ready(const BoundApi& api) {
    return api.pushlstring != nullptr && api.pushstring != nullptr;
}

}
