#include "luau_unref.h"

namespace r744::luau {
namespace {

constexpr BoundEntry kUnrefEntry{
    "extended_bound_slots", "unref", kUnrefOffset,
    {0x3f, 0x04, 0x00, 0x71, 0x6b, 0x02, 0x00, 0x54, 0xfd, 0x7b, 0xbe, 0xa9,
     0xf4, 0x4f, 0x01, 0xa9}};

}

const BoundEntry& unref_entry() {
    return kUnrefEntry;
}

bool bind_unref(uintptr_t base, const PrologueCheck& verify, BoundApi& api,
                std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }

    const uintptr_t address = base + kUnrefOffset;
    if (verify && !verify(address, kUnrefEntry)) {
        error = "prologue mismatch for unref";
        return false;
    }

    api.unref = reinterpret_cast<int (*)(State*, int)>(address);
    return unref_ready(api);
}

bool unref_ready(const BoundApi& api) {
    return api.unref != nullptr;
}

}
