#include "luau_bound_slots.h"

#include <cstring>

namespace r744::luau {
namespace {

constexpr ExtendedBoundSlot kExtendedBoundSlots[] = {
    {"gettop", kNoBoundSlot, 0, 0x235d984,
     {0x08, 0x1c, 0x40, 0xf9, 0x09, 0x10, 0x40, 0xf9, 0x08, 0x01, 0x09, 0xcb,
      0x00, 0xfd, 0x44, 0xd3},
     false},
    {"settop", 6, 0x030, 0x2276d68,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x03, 0x00, 0x91,
      0x08, 0x1c, 0x40, 0xf9},
     false},
    {"pushcclosurek", 8, 0x040, 0x2277348,
     {0xfd, 0x7b, 0xbc, 0xa9, 0xf8, 0x5f, 0x01, 0xa9, 0xf6, 0x57, 0x02, 0xa9,
      0xf4, 0x4f, 0x03, 0xa9},
     false},
    {"setfield", 9, 0x048, 0x22761f8,
     {0xff, 0x43, 0x01, 0xd1, 0xfd, 0x7b, 0x02, 0xa9, 0xf6, 0x57, 0x03, 0xa9,
      0xf4, 0x4f, 0x04, 0xa9},
     false},
    {"rawgeti", kNoBoundSlot, 0, 0, {}, true},
    {"rawseti", kNoBoundSlot, 0, 0, {}, true},
    {"ref", kNoBoundSlot, 0, 0x2280884,
     {0xfd, 0x7b, 0xbc, 0xa9, 0xf7, 0x0b, 0x00, 0xf9, 0xf6, 0x57, 0x02, 0xa9,
      0xf4, 0x4f, 0x03, 0xa9},
     false},
    {"tolstring", 81, 0x288, 0x235c754,
     {0xfd, 0x7b, 0xbd, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9,
      0xfd, 0x03, 0x00, 0x91},
     false},
    {"checkstack", 77, 0x268, 0x23bfc58,
     {0xff, 0x03, 0x01, 0xd1, 0xfd, 0x7b, 0x01, 0xa9, 0xf5, 0x13, 0x00, 0xf9,
      0xf4, 0x4f, 0x03, 0xa9},
     false},
    {"toobject", kNoBoundSlot, 0, 0x22778b8,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf3, 0x0b, 0x00, 0xf9, 0xfd, 0x03, 0x00, 0x91,
      0x3f, 0x04, 0x00, 0x71},
     false},
    {"table_getint", kNoBoundSlot, 0, 0x2280ba8,
     {0x09, 0x08, 0x40, 0xb9, 0x28, 0x04, 0x00, 0x51, 0x1f, 0x01, 0x09, 0x6b,
      0x82, 0x00, 0x00, 0x54},
     false},
    {"table_setint", kNoBoundSlot, 0, 0x2280af4,
     {0xff, 0x43, 0x01, 0xd1, 0xfd, 0x7b, 0x02, 0xa9, 0xf6, 0x57, 0x03, 0xa9,
      0xf4, 0x4f, 0x04, 0xa9},
     false},
    {"barrierback", kNoBoundSlot, 0, 0x227d718,
     {0x00, 0x0c, 0x40, 0xf9, 0x08, 0xa4, 0x40, 0x39, 0x1f, 0x09, 0x00, 0x71,
      0x61, 0x00, 0x00, 0x54},
     false},
};

struct TValue {
    void* value;
    uint32_t extra;
    int32_t tt;
};

static_assert(sizeof(TValue) == 16);

constexpr int kInternalTableType = 6;
constexpr std::size_t kStateTopOffset = 0x38;
constexpr std::size_t kStateBaseOffset = 0x20;

using ToObjectFn = const TValue* (*)(State*, int);
using TableGetIntFn = const TValue* (*)(void*, int);
using TableSetIntFn = TValue* (*)(State*, void*, int);
using BarrierBackFn = void (*)(State*, void*, void*);
using CheckStackFn = int (*)(State*, int);

ToObjectFn g_toobject = nullptr;
TableGetIntFn g_table_getint = nullptr;
TableSetIntFn g_table_setint = nullptr;
BarrierBackFn g_barrierback = nullptr;
CheckStackFn g_checkstack = nullptr;

TValue*& state_top(State* L) {
    return *reinterpret_cast<TValue**>(reinterpret_cast<char*>(L) +
                                       kStateTopOffset);
}

void* table_at(State* L, int index) {
    if (!L || !g_toobject) return nullptr;
    const TValue* object = g_toobject(L, index);
    if (!object || object->tt != kInternalTableType) return nullptr;
    return object->value;
}

int rawgeti_wrapper(State* L, int index, int n) {
    if (!L || !g_table_getint) return kTypeNone;
    void* table = table_at(L, index);
    if (g_checkstack && !g_checkstack(L, 1)) return kTypeNone;

    TValue value{};
    if (table) {
        const TValue* slot = g_table_getint(table, n);
        if (slot) std::memcpy(&value, slot, sizeof(value));
    }

    TValue* top = state_top(L);
    std::memcpy(top, &value, sizeof(value));
    state_top(L) = top + 1;
    return value.tt;
}

void rawseti_wrapper(State* L, int index, int n) {
    if (!L || !g_table_setint) return;

    void* table = table_at(L, index);
    TValue* top = state_top(L);
    TValue* base = *reinterpret_cast<TValue**>(
        reinterpret_cast<char*>(L) + kStateBaseOffset);
    if (!top || !base || top <= base) return;
    TValue value{};
    std::memcpy(&value, top - 1, sizeof(value));
    state_top(L) = top - 1;
    if (!table) return;

    TValue* slot = g_table_setint(L, table, n);
    if (!slot) return;
    std::memcpy(slot, &value, sizeof(value));

    if (value.tt >= 5 && value.value && g_barrierback) {
        const uint8_t table_marked =
            static_cast<const uint8_t*>(table)[2];
        const uint8_t value_marked =
            static_cast<const uint8_t*>(value.value)[2];
        if ((table_marked & 0x04) && (value_marked & 0x03))
            g_barrierback(L, table, value.value);
    }
}

template <typename Fn>
void bind_as(Fn& slot, uintptr_t address) {
    slot = reinterpret_cast<Fn>(address);
}

}

std::span<const ExtendedBoundSlot> extended_bound_slots() {
    return kExtendedBoundSlots;
}

bool bind_extended_bound_slots(uintptr_t base, const PrologueCheck& verify,
                               BoundApi& api, std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }

    for (const ExtendedBoundSlot& slot : kExtendedBoundSlots) {
        if (!slot.offset) continue;
        const uintptr_t address = base + slot.offset;
        if (!verify) continue;
        BoundEntry entry{"extended_bound_slots", slot.name, slot.offset, {}};
        std::memcpy(entry.prologue, slot.prologue, sizeof(entry.prologue));
        if (!verify(address, entry)) {
            error = std::string("prologue mismatch for extended bound slot ") +
                    slot.name;
            return false;
        }
    }

    for (const ExtendedBoundSlot& slot : kExtendedBoundSlots) {
        if (!slot.offset) continue;
        const uintptr_t address = base + slot.offset;
        const std::string_view name = slot.name;
        if (name == "gettop") bind_as(api.gettop, address);
        else if (name == "settop") bind_as(api.settop, address);
        else if (name == "pushcclosurek") bind_as(api.pushcclosurek, address);
        else if (name == "setfield") bind_as(api.setfield, address);
        else if (name == "ref") bind_as(api.ref, address);
        else if (name == "tolstring") bind_as(api.tolstring, address);
        else if (name == "checkstack") {
            bind_as(api.checkstack, address);
            bind_as(g_checkstack, address);
        } else if (name == "toobject") bind_as(g_toobject, address);
        else if (name == "table_getint") bind_as(g_table_getint, address);
        else if (name == "table_setint") bind_as(g_table_setint, address);
        else if (name == "barrierback") bind_as(g_barrierback, address);
    }

    api.rawgeti = &rawgeti_wrapper;
    api.rawseti = &rawseti_wrapper;
    return extended_bound_slots_ready(api);
}

bool extended_bound_slots_ready(const BoundApi& api) {
    return api.gettop && api.settop && api.pushcclosurek && api.setfield &&
           api.rawgeti && api.rawseti && api.ref && api.tolstring &&
           g_toobject && g_table_getint && g_table_setint && g_barrierback;
}

}
