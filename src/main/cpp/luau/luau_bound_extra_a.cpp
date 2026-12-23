#include "luau_bound_extra_a.h"

namespace r744::luau {
namespace {

constexpr BoundEntry kBoundExtraAEntries[] = {
    {"bound_extra_a", "remove", kRemoveOffset,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf3, 0x0b, 0x00, 0xf9, 0xfd, 0x03, 0x00, 0x91,
      0x3f, 0x04, 0x00, 0x71}},
    {"bound_extra_a", "insert", kInsertOffset,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x03, 0x00, 0x91,
      0x08, 0x08, 0x40, 0x39}},
    {"bound_extra_a", "replace", kReplaceOffset,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x03, 0x00, 0x91,
      0x08, 0x08, 0x40, 0x39}},
    {"bound_extra_a", "type_name", kTypeNameOffset,
     {0x3f, 0x04, 0x00, 0x31, 0xa0, 0x00, 0x00, 0x54, 0x08, 0x9e, 0x01, 0xb0,
      0x08, 0xe1, 0x31, 0x91}},
    {"bound_extra_a", "tointegerx", kToIntegerXOffset,
     {0xff, 0x03, 0x01, 0xd1, 0xfd, 0x7b, 0x02, 0xa9, 0xf4, 0x4f, 0x03, 0xa9,
      0xfd, 0x83, 0x00, 0x91}},
    {"bound_extra_a", "toboolean", kToBooleanOffset,
     {0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0x3f, 0x04, 0x00, 0x71,
      0x4b, 0x01, 0x00, 0x54}},
    {"bound_extra_a", "touserdata", kToUserdataOffset,
     {0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0x3f, 0x04, 0x00, 0x71,
      0x4b, 0x01, 0x00, 0x54}},
};

template <typename Fn>
void bind_as(Fn& slot, uintptr_t address) {
    slot = reinterpret_cast<Fn>(address);
}

}

std::span<const BoundEntry> bound_extra_a_entries() {
    return kBoundExtraAEntries;
}

bool bind_bound_extra_a(uintptr_t base, const PrologueCheck& verify,
                        BoundApi& api, std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }

    for (const BoundEntry& entry : kBoundExtraAEntries) {
        if (verify && !verify(base + entry.offset, entry)) {
            error = std::string("prologue mismatch for ") + entry.name;
            return false;
        }
    }

    bind_as(api.remove, base + kRemoveOffset);
    bind_as(api.insert, base + kInsertOffset);
    bind_as(api.replace, base + kReplaceOffset);
    bind_as(api.type_name, base + kTypeNameOffset);
    bind_as(api.tointegerx, base + kToIntegerXOffset);
    bind_as(api.toboolean, base + kToBooleanOffset);
    bind_as(api.touserdata, base + kToUserdataOffset);
    error.clear();
    return bound_extra_a_ready(api);
}

bool bound_extra_a_ready(const BoundApi& api) {
    return api.remove && api.insert && api.replace && api.type_name &&
           api.tointegerx && api.toboolean && api.touserdata;
}

}
