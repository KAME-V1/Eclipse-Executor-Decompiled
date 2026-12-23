#include "luau_bound_extra_b.h"

#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace r744::luau {
namespace {

constexpr BoundEntry kBoundExtraBEntries[] = {
    {"bound_extra_b", "yield", kYieldOffset,
     {0x09, 0xf0, 0x40, 0x79, 0x0a, 0xf4, 0x40, 0x79, 0xe8, 0x03, 0x00, 0xaa,
      0x3f, 0x01, 0x0a, 0x6b}},
    {"bound_extra_b", "resume", kResumeOffset,
     {0x78, 0x31, 0x15, 0x14, 0xf5, 0x0b, 0x00, 0xf9, 0xf4, 0x4f, 0x02, 0xa9,
      0xfd, 0x03, 0x00, 0x91}},
    {"bound_extra_b", "status", kStatusOffset,
     {0x00, 0x0c, 0x40, 0x39, 0xc0, 0x03, 0x5f, 0xd6, 0x08, 0x00, 0x40, 0xf9,
      0x01, 0x99, 0x41, 0xf9}},
    {"bound_extra_b", "isyieldable", kIsyieldableOffset,
     {0xc8, 0x3b, 0x02, 0xb0, 0x09, 0xf0, 0x40, 0x79, 0x0a, 0xf4, 0x40, 0x79,
      0x08, 0xa1, 0x6c, 0x39}},
    {"bound_extra_b", "newthread", kNewthreadOffset,
     {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x03, 0x00, 0x91,
      0x08, 0x0c, 0x40, 0xf9}},
    {"bound_extra_b", "checkstack", kExtraBCheckstackOffset,
     {0xff, 0x03, 0x01, 0xd1, 0xfd, 0x7b, 0x01, 0xa9, 0xf5, 0x13, 0x00, 0xf9,
      0xf4, 0x4f, 0x03, 0xa9}},
    {"bound_extra_b", "pushfstring", kExtraBPushfstringOffset,
     {0xff, 0x83, 0x04, 0xd1, 0xfd, 0x7b, 0x10, 0xa9, 0xfc, 0x4f, 0x11, 0xa9,
      0xfd, 0x03, 0x04, 0x91}},
    {"bound_extra_b", "raise", kExtraBRaiseOffset,
     {0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0x41, 0x00, 0x80, 0x52,
      0x6d, 0x9a, 0xd4, 0x97}},
    {"bound_extra_b", "newuserdatatagged", kNewuserdatataggedOffset,
     {0xfd, 0x7b, 0xbd, 0xa9, 0xf5, 0x0b, 0x00, 0xf9, 0xf4, 0x4f, 0x02, 0xa9,
      0xfd, 0x03, 0x00, 0x91}},
    {"bound_extra_b", "setuserdatadtor", kSetuserdatadtorOffset,
     {0x08, 0x0c, 0x40, 0xf9, 0x08, 0xcd, 0x21, 0x8b, 0x02, 0x25, 0x22, 0xf9,
      0xc0, 0x03, 0x5f, 0xd6}},
};

struct TValue {
    void* value;
    uint32_t extra;
    int32_t tt;
};

static_assert(sizeof(TValue) == 16);

constexpr int kInternalLightUserdataType = 2;
constexpr std::size_t kStateGlobalOffset = 0x18;
constexpr std::size_t kStateCallInfoOffset = 0x30;
constexpr std::size_t kStateTopOffset = 0x38;
constexpr std::size_t kCallInfoTopOffset = 0x18;

constexpr std::size_t kGlobalUdataNameOffset = 0x4048;
constexpr std::size_t kGlobalUdataDtorOffset = 0x4448;
constexpr std::size_t kGlobalUdataMetatableOffset = 0x4848;
constexpr int kMaxUdataTag = 0x7f;

using CheckStackFn = int (*)(State*, int);
using PushFStringFn = const char* (*)(State*, const char*, ...);
using RaiseFn = int (*)(State*);
using NewUserdataTaggedFn = void* (*)(State*, std::size_t, int);
using SetUserdataDtorFn = void (*)(State*, int, Destructor);

CheckStackFn g_checkstack = nullptr;
PushFStringFn g_pushfstring = nullptr;
RaiseFn g_raise = nullptr;
NewUserdataTaggedFn g_newuserdatatagged = nullptr;
SetUserdataDtorFn g_setuserdatadtor = nullptr;

char* as_bytes(void* pointer) { return static_cast<char*>(pointer); }

TValue*& state_top(State* L) {
    return *reinterpret_cast<TValue**>(as_bytes(L) + kStateTopOffset);
}

void pushlightuserdata_wrapper(State* L, void* pointer) {
    if (!L) return;
    void* call_info =
        *reinterpret_cast<void**>(as_bytes(L) + kStateCallInfoOffset);
    TValue* top = state_top(L);
    TValue* limit = call_info ? *reinterpret_cast<TValue**>(
                                    as_bytes(call_info) + kCallInfoTopOffset)
                              : top;
    if (top + 1 > limit) {
        if (!g_checkstack || !g_checkstack(L, 1)) {
            if (g_pushfstring) g_pushfstring(L, "stack overflow");
            if (g_raise) g_raise(L);
            return;
        }
        top = state_top(L);
    }
    top->value = pointer;
    top->extra = 0;
    top->tt = kInternalLightUserdataType;
    state_top(L) = top + 1;
}

std::mutex& tag_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<std::pair<void*, Destructor>, int>& tag_cache() {
    static std::map<std::pair<void*, Destructor>, int> cache;
    return cache;
}

void** global_tag_slot(void* global, std::size_t array_offset, int tag) {
    return reinterpret_cast<void**>(as_bytes(global) + array_offset +
                                    static_cast<std::size_t>(tag) * sizeof(void*));
}

int tag_for_destructor(State* L, Destructor dtor) {
    void* global =
        *reinterpret_cast<void**>(as_bytes(L) + kStateGlobalOffset);
    if (!global || !g_setuserdatadtor) return -1;
    std::lock_guard lock(tag_mutex());
    auto& cache = tag_cache();
    auto key = std::make_pair(global, dtor);
    auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    for (int tag = kMaxUdataTag; tag >= 1; --tag) {
        if (*global_tag_slot(global, kGlobalUdataNameOffset, tag) ||
            *global_tag_slot(global, kGlobalUdataDtorOffset, tag) ||
            *global_tag_slot(global, kGlobalUdataMetatableOffset, tag))
            continue;
        g_setuserdatadtor(L, tag, dtor);
        cache.emplace(key, tag);
        return tag;
    }
    return -1;
}

void* newuserdatadtor_wrapper(State* L, std::size_t size, Destructor dtor) {
    if (!L || !g_newuserdatatagged) return nullptr;
    int tag = dtor ? tag_for_destructor(L, dtor) : 0;
    if (tag < 0) return nullptr;
    return g_newuserdatatagged(L, size, tag);
}

template <typename Fn>
void bind_as(Fn& slot, uintptr_t address) {
    slot = reinterpret_cast<Fn>(address);
}

}

std::span<const BoundEntry> bound_extra_b_entries() {
    return kBoundExtraBEntries;
}

bool bind_bound_extra_b(uintptr_t base, const PrologueCheck& verify,
                        BoundApi& api, std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }

    for (const BoundEntry& entry : kBoundExtraBEntries) {
        if (verify && !verify(base + entry.offset, entry)) {
            error = std::string("prologue mismatch for bound extra b entry ") +
                    entry.name;
            return false;
        }
    }

    bind_as(api.yield, base + kYieldOffset);
    bind_as(api.resume, base + kResumeOffset);
    bind_as(api.status, base + kStatusOffset);
    bind_as(api.isyieldable, base + kIsyieldableOffset);
    bind_as(api.newthread, base + kNewthreadOffset);
    bind_as(g_checkstack, base + kExtraBCheckstackOffset);
    bind_as(g_pushfstring, base + kExtraBPushfstringOffset);
    bind_as(g_raise, base + kExtraBRaiseOffset);
    bind_as(g_newuserdatatagged, base + kNewuserdatataggedOffset);
    bind_as(g_setuserdatadtor, base + kSetuserdatadtorOffset);
    api.pushlightuserdata = &pushlightuserdata_wrapper;
    api.newuserdatadtor = &newuserdatadtor_wrapper;
    error.clear();
    return bound_extra_b_ready(api);
}

bool bound_extra_b_ready(const BoundApi& api) {
    return api.pushlightuserdata && api.newuserdatadtor && api.yield &&
           api.resume && api.status && api.isyieldable && api.newthread &&
           g_checkstack && g_pushfstring && g_raise && g_newuserdatatagged &&
           g_setuserdatadtor;
}

}
