#include "debug_runtime.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace r744::debug_runtime {
namespace {

template <typename T>
T read_at(const void* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset,
                sizeof(T));
    return value;
}

template <typename T>
void write_at(void* base, std::size_t offset, T value) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(T));
}

bool aligned(const void* ptr, std::size_t alignment = alignof(void*)) {
    return ptr && reinterpret_cast<uintptr_t>(ptr) % alignment == 0;
}

uint8_t gc_tt(const void* object, const Layout& layout) {
    return read_at<uint8_t>(object, layout.gc_tt);
}

bool is_proto(const void* ptr, const Layout& layout) {
    return aligned(ptr) && gc_tt(ptr, layout) == kTagProto;
}

bool is_closure(const void* ptr, const Layout& layout) {
    return aligned(ptr) && gc_tt(ptr, layout) == kTagFunction &&
           read_at<uint8_t>(ptr, layout.closure_is_c) <= 1;
}

struct StackBounds {
    Value* base = nullptr;
    Value* top = nullptr;
    Value* stack = nullptr;
    Value* stack_last = nullptr;
    int slots = 0;
};

bool stack_bounds(State* L, StackBounds& out, const Layout& layout) {
    if (!L) return false;
    out.base = read_at<Value*>(L, layout.state_base);
    out.stack_last = read_at<Value*>(L, layout.state_stack_last);
    out.top = read_at<Value*>(L, layout.state_top);
    out.stack = read_at<Value*>(L, layout.state_stack);
    if (!aligned(out.base, 16) || !aligned(out.top, 16) ||
        !aligned(out.stack, 16) || !aligned(out.stack_last, 16))
        return false;
    if (out.top > out.stack_last || out.base > out.top ||
        out.stack > out.base)
        return false;
    std::size_t bytes =
        static_cast<std::size_t>(out.top - out.base) * sizeof(Value);
    if (bytes >= 0x1f410) return false;
    out.slots = static_cast<int>(out.top - out.base);
    return true;
}

Value* slot_at(State* L, int index, const Layout& layout) {
    StackBounds bounds;
    if (!stack_bounds(L, bounds, layout) || index == 0) return nullptr;
    int at = index > 0 ? index - 1 : bounds.slots + index;
    if (at < 0 || at >= bounds.slots) return nullptr;
    return bounds.base + at;
}

void* closure_of_value(const Value& value, const Layout& layout) {
    if (value.tt != kTagFunction) return nullptr;
    void* closure = reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo));
    return is_closure(closure, layout) ? closure : nullptr;
}

void* proto_of_closure(void* closure, const Layout& layout) {
    if (!closure || read_at<uint8_t>(closure, layout.closure_is_c) != 0)
        return nullptr;
    void* proto = read_at<void*>(closure, layout.closure_proto);
    return is_proto(proto, layout) ? proto : nullptr;
}

const char* tstring_chars(const void* tstring, const Layout& layout) {
    if (!aligned(tstring) || gc_tt(tstring, layout) != kTagString)
        return nullptr;
    return static_cast<const char*>(tstring) + layout.tstring_data;
}

bool valid_value(const Value& value, const Layout& layout) {
    if (value.tt < kTagNil || value.tt > kTagBuffer) return false;
    if (value.tt == kTagBoolean && value.lo > 1) return false;
    if (value.tt >= kTagString) {
        void* object =
            reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo));
        if (!aligned(object)) return false;
        if (gc_tt(object, layout) != value.tt) return false;
    }
    return true;
}

bool parse_int(double value, int min_value, int max_value, int& out) {
    if (!std::isfinite(value) || std::floor(value) != value ||
        value < min_value || value > max_value)
        return false;
    out = static_cast<int>(value);
    return true;
}

}

bool stack_value(State* L, int index, Value& out, const Layout& layout) {
    Value* slot = slot_at(L, index, layout);
    if (!slot) return false;
    out = *slot;
    return true;
}

void* function_proto(State* L, int index, const Layout& layout) {
    Value value;
    if (!stack_value(L, index, value, layout)) return nullptr;
    return proto_of_closure(closure_of_value(value, layout), layout);
}

bool read_proto(void* proto, ProtoView& out, std::string& error,
                const Layout& layout) {
    out = {};
    if (!is_proto(proto, layout)) {
        error = "invalid native Proto";
        return false;
    }
    uint32_t sizecode = read_at<uint32_t>(proto, layout.proto_sizecode);
    uint32_t sizep = read_at<uint32_t>(proto, layout.proto_sizep);
    uint32_t sizek = read_at<uint32_t>(proto, layout.proto_sizek);
    if (sizecode > kMaxCode || sizep > kMaxChildProtos ||
        sizek > kMaxConstants) {
        error = "Proto introspection limits";
        return false;
    }
    out.proto = proto;
    out.code = read_at<const uint32_t*>(proto, layout.proto_code);
    out.sizecode = sizecode;
    out.children = read_at<void* const*>(proto, layout.proto_children);
    out.sizep = sizep;
    out.constants = read_at<const Value*>(proto, layout.proto_constants);
    out.sizek = sizek;
    out.maxstacksize = read_at<uint8_t>(proto, layout.proto_maxstacksize);
    out.numparams = read_at<uint8_t>(proto, layout.proto_numparams);
    out.is_vararg = read_at<uint8_t>(proto, layout.proto_is_vararg);
    out.nups = read_at<uint8_t>(proto, layout.proto_nups);
    out.linedefined = read_at<int32_t>(proto, layout.proto_linedefined);
    out.source =
        tstring_chars(read_at<void*>(proto, layout.proto_source), layout);
    out.debugname =
        tstring_chars(read_at<void*>(proto, layout.proto_debugname), layout);
    if ((sizecode && !aligned(out.code, 4)) ||
        (sizep && !aligned(out.children)) ||
        (sizek && !aligned(out.constants, 16))) {
        error = "invalid Proto storage";
        return false;
    }
    return true;
}

bool proto_constants(void* proto, std::vector<Value>& out, std::string& error,
                     const Layout& layout) {
    ProtoView view;
    if (!read_proto(proto, view, error, layout)) return false;
    out.assign(view.constants, view.constants + view.sizek);
    return true;
}

namespace {

bool is_library_frame(void* ci, const Layout& layout);

struct FrameWalk {
    uint8_t* base_ci = nullptr;
    uint8_t* ci = nullptr;
    std::size_t count = 0;
};

bool frame_walk(State* L, FrameWalk& out, const Layout& layout) {
    if (!L) return false;
    out.ci = read_at<uint8_t*>(L, layout.state_ci);
    out.base_ci = read_at<uint8_t*>(L, layout.state_base_ci);
    if (!aligned(out.ci) || !aligned(out.base_ci) || out.ci < out.base_ci)
        return false;
    std::size_t bytes = static_cast<std::size_t>(out.ci - out.base_ci);
    if (bytes % layout.callinfo_size != 0) return false;
    out.count = bytes / layout.callinfo_size + 1;
    if (out.count > 0xea62f / layout.callinfo_size) return false;
    return true;
}

uint8_t* frame_at(const FrameWalk& walk, std::size_t index,
                  const Layout& layout) {
    return walk.base_ci + index * layout.callinfo_size;
}

std::size_t level_frame_index(State* L, int level, const FrameWalk& walk,
                              const Layout& layout) {
    if (level < 0) return walk.count;
    std::size_t anchor = walk.count;
    for (std::size_t i = walk.count; i-- > 0;) {
        if (!is_library_frame(frame_at(walk, i, layout), layout)) break;
        anchor = i;
    }
    long target = static_cast<long>(anchor) - level;
    if (target < 0 || target >= static_cast<long>(walk.count))
        return walk.count;
    (void)L;
    return static_cast<std::size_t>(target);
}

bool fill_frame(State* L, uint8_t* ci, Frame& out, std::string& error,
                const Layout& layout) {
    out = {};
    out.callinfo = ci;
    out.base = read_at<Value*>(ci, layout.ci_base);
    out.func = read_at<Value*>(ci, layout.ci_func);
    out.proto = read_at<void*>(ci, layout.ci_proto);
    uint8_t flags = read_at<uint8_t>(ci, layout.ci_flags);
    out.native = (flags & 0x4) != 0;

    StackBounds bounds;
    if (!stack_bounds(L, bounds, layout) || !aligned(out.base, 16) ||
        !aligned(out.func, 16) || out.func < bounds.stack ||
        out.func >= bounds.top || out.base < bounds.stack ||
        out.base > bounds.top) {
        error = "invalid native frame bounds";
        return false;
    }
    void* closure = closure_of_value(*out.func, layout);
    if (!closure) {
        error = "invalid native frame bounds";
        return false;
    }
    out.is_c = read_at<uint8_t>(closure, layout.closure_is_c) != 0;
    if (out.is_c || !is_proto(out.proto, layout)) {
        out.is_c = true;
        out.proto = nullptr;
        return true;
    }
    if (out.native) return true;

    Value* frame_top = read_at<Value*>(ci, layout.ci_top);
    if (!aligned(frame_top, 16) || frame_top < out.base ||
        frame_top > bounds.stack_last) {
        error = "invalid native frame bounds";
        return false;
    }
    std::size_t count = static_cast<std::size_t>(frame_top - out.base);
    uint8_t maxstack = read_at<uint8_t>(out.proto, layout.proto_maxstacksize);
    if (maxstack != 0) count = maxstack;
    std::size_t available = static_cast<std::size_t>(bounds.top - out.base);
    count = std::min(count, available);
    if (count > kMaxFrameRegisters) {
        error = "frame register limit";
        return false;
    }
    out.registers = count;
    return true;
}

}

bool resolve_frame(State* L, int level, Frame& out, std::string& error,
                   const Layout& layout) {
    FrameWalk walk;
    if (!frame_walk(L, walk, layout)) {
        error = "stack level out of range";
        return false;
    }
    std::size_t index = level_frame_index(L, level, walk, layout);
    if (index >= walk.count) {
        error = "stack level out of range";
        return false;
    }
    return fill_frame(L, frame_at(walk, index, layout), out, error, layout);
}

bool native_stack(State* L, int level, std::vector<Value>& out,
                  std::string& error, const Layout& layout) {
    Frame frame;
    if (!resolve_frame(L, level, frame, error, layout)) return false;
    if (frame.is_c) {
        error = "cannot read registers of a C frame";
        return false;
    }
    if (frame.native) {
        error = "native-compiled frame registers are unavailable";
        return false;
    }
    out.assign(frame.base, frame.base + frame.registers);
    for (const Value& value : out) {
        if (!valid_value(value, layout)) {
            error = "non-public stack value";
            return false;
        }
    }
    return true;
}

bool native_setstack(State* L, int level, int index, const Value& value,
                     std::string& error, const Layout& layout) {
    Frame frame;
    if (!resolve_frame(L, level, frame, error, layout)) return false;
    if (frame.is_c) {
        error = "cannot read registers of a C frame";
        return false;
    }
    if (frame.native) {
        error = "native-compiled frame registers are unavailable";
        return false;
    }
    if (index < 1 || static_cast<std::size_t>(index) > frame.registers) {
        error = "stack index out of range";
        return false;
    }
    if (!valid_value(value, layout)) {
        error = "non-public stack value";
        return false;
    }
    Value* target = frame.base + (index - 1);
    StackBounds bounds;
    if (!stack_bounds(L, bounds, layout) || target >= bounds.top) {
        error = "inactive stack register";
        return false;
    }
    FrameWalk walk;
    if (frame_walk(L, walk, layout)) {
        for (std::size_t i = 0; i < walk.count; ++i) {
            uint8_t* ci = frame_at(walk, i, layout);
            if (read_at<Value*>(ci, layout.ci_func) == target) {
                error = "cannot replace an active function slot";
                return false;
            }
        }
    }
    *target = value;
    return true;
}

namespace {

std::atomic<Runtime*>& shared_slot() {
    static std::atomic<Runtime*> slot{nullptr};
    return slot;
}

struct LiveRuntimes {
    std::mutex mutex;
    std::unordered_set<const void*> runtimes;
};

LiveRuntimes& live_runtimes() {
    static LiveRuntimes live;
    return live;
}

void register_runtime(const void* runtime) {
    LiveRuntimes& live = live_runtimes();
    std::lock_guard<std::mutex> lock(live.mutex);
    live.runtimes.insert(runtime);
}

void unregister_runtime(const void* runtime) {
    LiveRuntimes& live = live_runtimes();
    std::lock_guard<std::mutex> lock(live.mutex);
    live.runtimes.erase(runtime);
}

bool runtime_is_live(const void* runtime) {
    if (!runtime) return false;
    LiveRuntimes& live = live_runtimes();
    std::lock_guard<std::mutex> lock(live.mutex);
    return live.runtimes.count(runtime) != 0;
}

int absolute_index(luau::BoundApi& api, State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return api.gettop(L) + index + 1;
}

std::string type_name(luau::BoundApi& api, State* L, int index) {
    int type = api.type(L, index);
    if (api.type_name) {
        if (const char* name = api.type_name(L, type)) return name;
    }
    switch (type) {
        case luau::kTypeNil: return "nil";
        case luau::kTypeBoolean: return "boolean";
        case luau::kTypeNumber: return "number";
        case luau::kTypeString: return "string";
        case luau::kTypeTable: return "table";
        case luau::kTypeFunction: return "function";
        case luau::kTypeUserdata: return "userdata";
        case luau::kTypeThread: return "thread";
        case luau::kTypeVector: return "vector";
        default: return "none";
    }
}

int fail(luau::BoundApi& api, State* L, const std::string& message) {
    api.pushlstring(L, message.data(), message.size());
    return api.raise(L);
}

int arg_fail(luau::BoundApi& api, State* L, const char* function, int arg,
             const char* expected, int index) {
    return fail(api, L,
                std::string(function) + ": bad argument #" +
                    std::to_string(arg) + " (" + expected + " expected, got " +
                    type_name(api, L, index) + ")");
}

bool require_api(luau::BoundApi& api, State* L, const char* function) {
    if (api.gettop && api.settop && api.pushvalue && api.type &&
        api.pushlstring && api.raise && api.pushnil && api.pushboolean &&
        api.pushnumber && api.createtable && api.setfield && api.rawseti &&
        api.checkstack && api.tolstring && api.tonumberx && api.remove)
        return true;
    if (api.pushlstring && api.raise)
        fail(api, L, std::string(function) + ": Luau API is not bound");
    return false;
}

void push_string(luau::BoundApi& api, State* L, const char* text) {
    if (!text) text = "";
    api.pushlstring(L, text, std::strlen(text));
}

void set_string_field(luau::BoundApi& api, State* L, int table,
                      const char* name, const char* value) {
    push_string(api, L, value);
    api.setfield(L, table, name);
}

void set_number_field(luau::BoundApi& api, State* L, int table,
                      const char* name, double value) {
    api.pushnumber(L, value);
    api.setfield(L, table, name);
}

bool check_number(luau::BoundApi& api, State* L, const char* function,
                  int arg, double& out) {
    int ok = 0;
    out = api.tonumberx(L, arg, &ok);
    if (!ok) arg_fail(api, L, function, arg, "number", arg);
    return ok != 0;
}

bool opt_number(luau::BoundApi& api, State* L, int arg, double fallback,
                double& out) {
    if (api.gettop(L) < arg || api.type(L, arg) == luau::kTypeNil) {
        out = fallback;
        return true;
    }
    int ok = 0;
    out = api.tonumberx(L, arg, &ok);
    return ok != 0;
}

std::string opt_string(luau::BoundApi& api, State* L, int arg,
                       const char* fallback, std::size_t max_size = 65536) {
    if (api.gettop(L) < arg || api.type(L, arg) != luau::kTypeString)
        return fallback;
    std::size_t size = 0;
    const char* text = api.tolstring(L, arg, &size);
    if (!text) return fallback;
    if (size > max_size) size = max_size;
    return std::string(text, size);
}

bool push_value(luau::BoundApi& api, State* L, const Value& value,
                const Layout& layout) {
    if (!L || !valid_value(value, layout)) return false;
    if (api.checkstack && !api.checkstack(L, 1)) return false;
    StackBounds bounds;
    if (stack_bounds(L, bounds, layout) && bounds.top < bounds.stack_last) {
        *bounds.top = value;
        write_at<Value*>(L, layout.state_top, bounds.top + 1);
        return true;
    }
    switch (value.tt) {
        case kTagNil: api.pushnil(L); return true;
        case kTagBoolean:
            api.pushboolean(L, value.lo != 0 ? 1 : 0);
            return true;
        case kTagNumber: {
            double number;
            std::memcpy(&number, &value.lo, sizeof(number));
            api.pushnumber(L, number);
            return true;
        }
        case kTagString: {
            const char* chars = tstring_chars(
                reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo)),
                layout);
            if (!chars) return false;
            push_string(api, L, chars);
            return true;
        }
        default: return false;
    }
}

void barrier(luau::BoundApi& api, State* L, void* parent, const Value& value) {
    if (!api.objbarrier || !parent) return;
    if (value.tt >= kTagString && value.tt <= kTagBuffer && value.lo)
        api.objbarrier(L, parent,
                       reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo)));
}

struct FunctionArg {
    int index = 0;
    bool pushed = false;
    void* closure = nullptr;
    void* proto = nullptr;
};

bool resolve_function(luau::BoundApi& api, State* L, const char* function,
                      int arg, FunctionArg& out, const Layout& layout) {
    out = {};
    int type = api.type(L, arg);
    if (type == luau::kTypeFunction) {
        out.index = absolute_index(api, L, arg);
    } else if (type == luau::kTypeNumber) {
        double level = 0;
        if (!check_number(api, L, function, arg, level)) return false;
        if (!api.getinfo)
            return fail(api, L,
                        std::string(function) + ": Luau API is not bound"),
                   false;
        luau::DebugInfo info;
        int at = -1;
        int level_int = 0;
        if (parse_int(level, 1, 100000, level_int)) {
            FrameWalk walk;
            if (frame_walk(L, walk, layout)) {
                std::size_t index =
                    level_frame_index(L, level_int, walk, layout);
                if (index < walk.count)
                    at = static_cast<int>(walk.count - 1 - index);
            } else {
                at = level_int;
            }
        }
        if (at < 0 || !api.getinfo(L, at, "f", &info)) {
            fail(api, L, "invalid level");
            return false;
        }
        out.index = api.gettop(L);
        out.pushed = true;
    } else {
        arg_fail(api, L, function, arg, "function or level", arg);
        return false;
    }
    Value value;
    if (stack_value(L, out.index, value, layout)) {
        out.closure = closure_of_value(value, layout);
        out.proto = proto_of_closure(out.closure, layout);
    }
    return true;
}

void release_function(luau::BoundApi& api, State* L, FunctionArg& arg) {
    if (arg.pushed) api.remove(L, arg.index);
    arg.pushed = false;
}

bool is_library_c_function(void* fn) {
    static void* const functions[] = {
        reinterpret_cast<void*>(&lua_debug_traceback),
        reinterpret_cast<void*>(&lua_debug_getinfo),
        reinterpret_cast<void*>(&lua_debug_info),
        reinterpret_cast<void*>(&lua_debug_validlevel),
        reinterpret_cast<void*>(&lua_debug_getregistry),
        reinterpret_cast<void*>(&lua_debug_getcallstack),
        reinterpret_cast<void*>(&lua_debug_getupvalue),
        reinterpret_cast<void*>(&lua_debug_getupvalues),
        reinterpret_cast<void*>(&lua_debug_setupvalue),
        reinterpret_cast<void*>(&lua_debug_getconstant),
        reinterpret_cast<void*>(&lua_debug_getconstants),
        reinterpret_cast<void*>(&lua_debug_setconstant),
        reinterpret_cast<void*>(&lua_debug_getproto),
        reinterpret_cast<void*>(&lua_debug_getprotos),
        reinterpret_cast<void*>(&lua_debug_getstack),
        reinterpret_cast<void*>(&lua_debug_setstack),
        reinterpret_cast<void*>(&lua_debug_setinfo),
        reinterpret_cast<void*>(&lua_debug_setname),
        reinterpret_cast<void*>(&lua_debug_getgc),
    };
    for (void* candidate : functions)
        if (candidate == fn) return true;
    return false;
}

bool is_library_frame(void* ci, const Layout& layout) {
    Value* func = read_at<Value*>(ci, layout.ci_func);
    if (!aligned(func, 16)) return false;
    void* closure = closure_of_value(*func, layout);
    if (!closure || read_at<uint8_t>(closure, layout.closure_is_c) == 0)
        return false;
    return is_library_c_function(
        read_at<void*>(closure, layout.closure_c_function));
}

State* target_thread(luau::BoundApi& api, State* L, int& first,
                     const Layout& layout) {
    first = 1;
    if (api.gettop(L) >= 1 && api.type(L, 1) == luau::kTypeThread) {
        Value value;
        if (stack_value(L, 1, value, layout) && value.tt == kTagThread &&
            value.lo) {
            first = 2;
            return reinterpret_cast<State*>(static_cast<uintptr_t>(value.lo));
        }
    }
    return L;
}

int api_level(State* L, int level, const Layout& layout) {
    if (level < 1) return -1;
    FrameWalk walk;
    if (!frame_walk(L, walk, layout)) return level;
    std::size_t index = level_frame_index(L, level, walk, layout);
    if (index >= walk.count) return -1;
    return static_cast<int>(walk.count - 1 - index);
}

bool level_info(luau::BoundApi& api, State* L, State* target, int level,
                const char* what, luau::DebugInfo& info,
                const Layout& layout) {
    if (!api.getinfo || level < 1) return false;
    int at = target == L ? api_level(L, level, layout) : level - 1;
    if (at < 0) return false;
    return api.getinfo(target, at, what, &info) != 0;
}

bool level_info_function(luau::BoundApi& api, State* L, State* target,
                         int level, luau::DebugInfo& info,
                         bool& have_function, const Layout& layout) {
    have_function = false;
    if (!level_info(api, L, target, level, "Slnuf", info, layout))
        return false;
    if (target == L) {
        have_function = true;
        return true;
    }
    if (api.xmove) {
        api.xmove(target, L, 1);
        have_function = true;
    } else {
        api.settop(target, -2);
    }
    return true;
}

}

Runtime::Runtime(luau::BoundApi& api, Layout layout)
    : api_(api), layout_(layout) {
    register_runtime(this);
}

Runtime::~Runtime() {
    unregister_runtime(this);
    Runtime* expected = this;
    shared_slot().compare_exchange_strong(expected, nullptr);
}

int Runtime::getinfo(State* L) {
    if (!require_api(api_, L, "debug.getinfo")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    luau::DebugInfo info;
    void* proto = nullptr;
    bool have_function = false;
    if (api_.type(L, first) == luau::kTypeFunction) {
        if (!api_.getinfo)
            return fail(api_, L, "debug.getinfo: Luau API is not bound");
        api_.pushvalue(L, first);
        int ok = api_.getinfo(L, -1, ">Slnu", &info);
        if (!ok) {
            api_.pushnil(L);
            return 1;
        }
        proto = function_proto(L, first, layout_);
        api_.pushvalue(L, first);
        have_function = true;
    } else {
        double level = 1;
        if (api_.gettop(L) >= first &&
            !check_number(api_, L, "debug.getinfo", first, level))
            return 0;
        int level_int = 0;
        if (!parse_int(level, 1, 100000, level_int) ||
            !level_info_function(api_, L, target, level_int, info,
                                 have_function, layout_)) {
            api_.pushnil(L);
            return 1;
        }
        if (have_function) proto = function_proto(L, -1, layout_);
    }
    ProtoView view;
    std::string error;
    bool have_proto = proto && read_proto(proto, view, error, layout_);
    api_.createtable(L, 0, 12);
    int table = api_.gettop(L);
    set_string_field(api_, L, table, "source",
                     have_proto && view.source ? view.source
                                               : (info.source ? info.source : ""));
    set_string_field(api_, L, table, "short_src", info.short_src);
    set_number_field(api_, L, table, "linedefined",
                     have_proto ? view.linedefined : info.linedefined);
    set_number_field(api_, L, table, "currentline", info.currentline);
    set_string_field(api_, L, table, "what", info.what ? info.what : "");
    set_string_field(api_, L, table, "name",
                     have_proto && view.debugname
                         ? view.debugname
                         : (info.name ? info.name : ""));
    set_string_field(api_, L, table, "namewhat",
                     info.namewhat ? info.namewhat : "");
    set_number_field(api_, L, table, "nups",
                     have_proto ? view.nups : info.nups);
    if (have_proto) {
        set_number_field(api_, L, table, "numparams", view.numparams);
        api_.pushboolean(L, view.is_vararg ? 1 : 0);
        api_.setfield(L, table, "is_vararg");
    }
    if (have_function) {
        api_.pushvalue(L, table - 1);
        api_.setfield(L, table, "func");
        api_.remove(L, table - 1);
    }
    return 1;
}

int Runtime::info(State* L) {
    if (!require_api(api_, L, "debug.info")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    std::string options = opt_string(api_, L, first + 1, "", 65);
    if (options.size() > 64)
        return fail(api_, L, "debug.info: options string is too long");
    if (options.empty())
        return arg_fail(api_, L, "debug.info", first + 1, "string", first + 1);
    luau::DebugInfo info;
    void* proto = nullptr;
    bool pushed_function = false;
    if (api_.type(L, first) == luau::kTypeFunction) {
        if (!api_.getinfo)
            return fail(api_, L, "debug.info: Luau API is not bound");
        api_.pushvalue(L, first);
        int ok = api_.getinfo(L, -1, ">Slnu", &info);
        if (!ok) {
            api_.pushnil(L);
            return 1;
        }
        proto = function_proto(L, first, layout_);
        api_.pushvalue(L, first);
        pushed_function = true;
    } else {
        double level = 0;
        if (!check_number(api_, L, "debug.info", first, level)) return 0;
        int level_int = 0;
        if (!parse_int(level, 1, 100000, level_int) ||
            !level_info_function(api_, L, target, level_int, info,
                                 pushed_function, layout_)) {
            api_.pushnil(L);
            return 1;
        }
        if (pushed_function) proto = function_proto(L, -1, layout_);
    }
    ProtoView view;
    std::string error;
    bool have_proto = proto && read_proto(proto, view, error, layout_);
    int base = api_.gettop(L) - (pushed_function ? 1 : 0);
    int results = 0;
    for (char option : options) {
        switch (option) {
            case 's':
                push_string(api_, L,
                            have_proto && view.source
                                ? view.source
                                : (info.source ? info.source : ""));
                ++results;
                break;
            case 'l':
                api_.pushnumber(L, info.currentline);
                ++results;
                break;
            case 'n':
                push_string(api_, L,
                            have_proto && view.debugname
                                ? view.debugname
                                : (info.name ? info.name : ""));
                ++results;
                break;
            case 'f':
                if (pushed_function)
                    api_.pushvalue(L, base + 1);
                else
                    api_.pushnil(L);
                ++results;
                break;
            case 'u':
                api_.pushnumber(L, have_proto ? view.nups : info.nups);
                ++results;
                break;
            case 'a':
                api_.pushnumber(L, have_proto ? view.numparams : 0);
                api_.pushboolean(L, have_proto && view.is_vararg ? 1 : 0);
                results += 2;
                break;
            default:
                api_.settop(L, base);
                return fail(api_, L,
                            std::string("debug.info: invalid option '") +
                                option + "'");
        }
    }
    if (pushed_function) api_.remove(L, base + 1);
    return results;
}

int Runtime::traceback(State* L) {
    if (!require_api(api_, L, "debug.traceback")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    std::string message;
    double level = 1;
    int arg = first;
    if (api_.gettop(L) >= arg && api_.type(L, arg) == luau::kTypeString) {
        message = opt_string(api_, L, arg, "");
        ++arg;
    }
    if (!opt_number(api_, L, arg, 1, level))
        return arg_fail(api_, L, "debug.traceback", arg, "number", arg);
    std::string out = message;
    if (!out.empty()) out += "\n";
    out += "stack traceback:";
    int level_int = 0;
    if (api_.getinfo && parse_int(level, 1, 100000, level_int)) {
        for (int count = 0; count < 64; ++count) {
            int i = level_int + count;
            luau::DebugInfo info;
            if (!level_info(api_, L, target, i, "Sln", info, layout_)) break;
            out += "\n\t";
            out += info.short_src;
            out += ":";
            out += std::to_string(info.currentline);
            if (info.name && *info.name) {
                out += " in function '";
                out += info.name;
                out += "'";
            } else if (info.what && std::strcmp(info.what, "main") == 0) {
                out += " in main chunk";
            } else if (info.what && std::strcmp(info.what, "C") == 0) {
                out += " in ?";
            }
        }
    }
    api_.pushlstring(L, out.data(), out.size());
    return 1;
}

int Runtime::validlevel(State* L) {
    if (!require_api(api_, L, "debug.validlevel")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    double level = 0;
    if (!check_number(api_, L, "debug.validlevel", first, level)) return 0;
    bool valid = false;
    int level_int = 0;
    luau::DebugInfo info;
    if (parse_int(level, 1, 100000, level_int)) {
        if (api_.getinfo) {
            valid = level_info(api_, L, target, level_int, "S", info,
                               layout_);
        } else {
            Frame frame;
            std::string error;
            valid = resolve_frame(target, level_int, frame, error, layout_);
        }
    }
    api_.pushboolean(L, valid ? 1 : 0);
    return 1;
}

int Runtime::getregistry(State* L) {
    if (!require_api(api_, L, "debug.getregistry")) return 0;
    api_.pushvalue(L, luau::kRegistryIndex);
    return 1;
}

int Runtime::getcallstack(State* L) {
    if (!require_api(api_, L, "debug.getcallstack")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    double level = 1;
    if (!opt_number(api_, L, first, 1, level))
        return arg_fail(api_, L, "debug.getcallstack", first, "number", first);
    api_.createtable(L, 0, 0);
    int table = api_.gettop(L);
    int at = 1;
    int level_int = 0;
    if (!parse_int(level, 1, 100000, level_int)) return 1;
    FrameWalk walk;
    if (target == L && frame_walk(L, walk, layout_)) {
        std::size_t start = level_frame_index(L, level_int, walk, layout_);
        if (start < walk.count) {
            for (std::size_t i = start + 1; i-- > 0;) {
                Frame frame;
                std::string error;
                if (!fill_frame(L, frame_at(walk, i, layout_), frame, error,
                                layout_))
                    break;
                if (!push_value(api_, L, *frame.func, layout_)) break;
                api_.rawseti(L, table, at++);
            }
            return 1;
        }
    }
    if (api_.getinfo) {
        for (int count = 0; count < 64; ++count) {
            int i = level_int + count;
            luau::DebugInfo info;
            if (!level_info(api_, L, target, i, "f", info, layout_)) break;
            if (target != L && api_.xmove) api_.xmove(target, L, 1);
            if (target != L && !api_.xmove) {
                api_.settop(target, -2);
                break;
            }
            api_.rawseti(L, table, at++);
        }
    }
    return 1;
}

int Runtime::getupvalue(State* L) {
    if (!require_api(api_, L, "debug.getupvalue")) return 0;
    if (!api_.getupvalue)
        return fail(api_, L, "debug.getupvalue: Luau API is not bound");
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getupvalue", 1, fn, layout_))
        return 0;
    double index = 0;
    bool ok = check_number(api_, L, "debug.getupvalue", 2, index);
    const char* name = nullptr;
    int index_int = 0;
    if (ok && parse_int(index, 1, 255, index_int))
        name = api_.getupvalue(L, fn.index, index_int);
    release_function(api_, L, fn);
    if (!ok) return 0;
    if (!name) {
        api_.pushnil(L);
        return 1;
    }
    return 1;
}

int Runtime::getupvalues(State* L) {
    if (!require_api(api_, L, "debug.getupvalues")) return 0;
    if (!api_.getupvalue)
        return fail(api_, L, "debug.getupvalues: Luau API is not bound");
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getupvalues", 1, fn, layout_))
        return 0;
    api_.createtable(L, 0, 0);
    int table = api_.gettop(L);
    for (int i = 1; i <= 255; ++i) {
        if (!api_.getupvalue(L, fn.index, i)) break;
        api_.rawseti(L, table, i);
    }
    release_function(api_, L, fn);
    return 1;
}

int Runtime::setupvalue(State* L) {
    if (!require_api(api_, L, "debug.setupvalue")) return 0;
    if (!api_.setupvalue)
        return fail(api_, L, "debug.setupvalue: Luau API is not bound");
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.setupvalue", 1, fn, layout_))
        return 0;
    double index = 0;
    bool ok = check_number(api_, L, "debug.setupvalue", 2, index);
    const char* name = nullptr;
    int index_int = 0;
    if (ok && parse_int(index, 1, 255, index_int) && api_.gettop(L) >= 3) {
        api_.pushvalue(L, 3);
        name = api_.setupvalue(L, fn.index, index_int);
        if (!name) api_.settop(L, -2);
    }
    release_function(api_, L, fn);
    if (!ok) return 0;
    api_.pushboolean(L, name ? 1 : 0);
    return 1;
}

namespace {

bool require_proto(luau::BoundApi& api, State* L, const char* function,
                   FunctionArg& fn, ProtoView& view, const Layout& layout) {
    if (!fn.proto) {
        fail(api, L,
             std::string(function) + ": function has no proto (C function)");
        return false;
    }
    std::string error;
    if (!read_proto(fn.proto, view, error, layout)) {
        fail(api, L, error);
        return false;
    }
    return true;
}

}

int Runtime::getconstant(State* L) {
    if (!require_api(api_, L, "debug.getconstant")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getconstant", 1, fn, layout_))
        return 0;
    double index = 0;
    bool ok = check_number(api_, L, "debug.getconstant", 2, index);
    ProtoView view;
    Value value;
    bool have = false;
    std::string error;
    if (ok && require_proto(api_, L, "debug.getconstant", fn, view, layout_)) {
        int index_int = 0;
        if (view.sizek == 0) error = "function has no constants";
        else if (!parse_int(index, 1, static_cast<int>(view.sizek),
                            index_int))
            error = "constant index out of range";
        else {
            value = view.constants[static_cast<std::size_t>(index_int) - 1];
            have = true;
        }
    }
    release_function(api_, L, fn);
    if (!ok) return 0;
    if (!error.empty()) return fail(api_, L, error);
    if (!have || !push_value(api_, L, value, layout_)) {
        api_.pushnil(L);
        return 1;
    }
    return 1;
}

int Runtime::getconstants(State* L) {
    if (!require_api(api_, L, "debug.getconstants")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getconstants", 1, fn, layout_))
        return 0;
    ProtoView view;
    std::vector<Value> constants;
    if (require_proto(api_, L, "debug.getconstants", fn, view, layout_))
        constants.assign(view.constants, view.constants + view.sizek);
    release_function(api_, L, fn);
    api_.createtable(L, static_cast<int>(constants.size()), 0);
    int table = api_.gettop(L);
    for (std::size_t i = 0; i < constants.size(); ++i) {
        if (!push_value(api_, L, constants[i], layout_)) api_.pushnil(L);
        api_.rawseti(L, table, static_cast<int>(i) + 1);
    }
    return 1;
}

int Runtime::setconstant(State* L) {
    if (!require_api(api_, L, "debug.setconstant")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.setconstant", 1, fn, layout_))
        return 0;
    double index = 0;
    bool ok = check_number(api_, L, "debug.setconstant", 2, index);
    Value replacement;
    bool have_value = ok && api_.gettop(L) >= 3 &&
                      stack_value(L, 3, replacement, layout_);
    ProtoView view;
    std::string error;
    if (ok && !have_value) error = "debug.setconstant: value expected";
    if (ok && have_value &&
        require_proto(api_, L, "debug.setconstant", fn, view, layout_)) {
        int index_int = 0;
        if (view.sizek == 0) error = "function has no constants";
        else if (!parse_int(index, 1, static_cast<int>(view.sizek),
                            index_int))
            error = "constant index out of range";
        else if (!valid_value(replacement, layout_)) {
            error = "constant value is invalid";
        } else {
            Value* slot = const_cast<Value*>(view.constants) +
                          (static_cast<std::size_t>(index_int) - 1);
            if (slot->tt != replacement.tt)
                error = "constant type does not match";
            else {
                *slot = replacement;
                barrier(api_, L, fn.proto, replacement);
            }
        }
    }
    release_function(api_, L, fn);
    if (!ok) return 0;
    if (!error.empty()) return fail(api_, L, error);
    api_.pushboolean(L, 1);
    return 1;
}

namespace {

bool push_child_closure(luau::BoundApi& api, State* L, const FunctionArg& fn,
                        void* child, const Layout& layout) {
    ProtoView view;
    std::string error;
    if (!read_proto(child, view, error, layout)) return false;
    if (!api.newlclosure) return false;
    void* env = fn.closure
                    ? read_at<void*>(fn.closure, layout.closure_env)
                    : nullptr;
    int base = api.gettop(L);
    api.newlclosure(L, view.nups, env, child);
    if (api.gettop(L) != base + 1 || api.type(L, -1) != luau::kTypeFunction) {
        api.settop(L, base);
        return false;
    }
    Value value;
    void* closure = nullptr;
    if (stack_value(L, -1, value, layout))
        closure = closure_of_value(value, layout);
    if (!closure) {
        api.settop(L, base);
        return false;
    }
    if (api.objbarrier && env && aligned(env))
        api.objbarrier(L, closure, env);
    if (fn.closure) {
        uint8_t parent_nups =
            read_at<uint8_t>(fn.closure, layout.closure_nupvalues);
        std::size_t copy = std::min<std::size_t>(view.nups, parent_nups);
        if (copy) {
            std::memcpy(static_cast<uint8_t*>(closure) + layout.closure_uprefs,
                        static_cast<const uint8_t*>(fn.closure) +
                            layout.closure_uprefs,
                        copy * sizeof(void*));
            if (api.objbarrier) {
                for (std::size_t i = 0; i < copy; ++i) {
                    void* upref = read_at<void*>(
                        closure, layout.closure_uprefs + i * sizeof(void*));
                    if (upref && aligned(upref))
                        api.objbarrier(L, closure, upref);
                }
            }
        }
    }
    return true;
}

}

int Runtime::getproto(State* L) {
    if (!require_api(api_, L, "debug.getproto")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getproto", 1, fn, layout_))
        return 0;
    double index = 0;
    bool ok = check_number(api_, L, "debug.getproto", 2, index);
    ProtoView view;
    void* child = nullptr;
    std::string error;
    if (ok && require_proto(api_, L, "debug.getproto", fn, view, layout_)) {
        int index_int = 0;
        if (!parse_int(index, 1, static_cast<int>(view.sizep), index_int))
            error = "proto index out of range";
        else {
            child = view.children[static_cast<std::size_t>(index_int) - 1];
            if (!is_proto(child, layout_)) error = "invalid child Proto";
        }
    }
    bool pushed = false;
    if (ok && error.empty() && child)
        pushed = push_child_closure(api_, L, fn, child, layout_);
    release_function(api_, L, fn);
    if (!ok) return 0;
    if (!error.empty()) return fail(api_, L, error);
    if (!pushed)
        return fail(api_, L, "debug.getproto: Luau API is not bound");
    return 1;
}

int Runtime::getprotos(State* L) {
    if (!require_api(api_, L, "debug.getprotos")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.getprotos", 1, fn, layout_))
        return 0;
    ProtoView view;
    std::vector<void*> children;
    if (require_proto(api_, L, "debug.getprotos", fn, view, layout_)) {
        for (uint32_t i = 0; i < view.sizep; ++i) {
            void* child = view.children[i];
            if (is_proto(child, layout_)) children.push_back(child);
        }
    }
    api_.createtable(L, static_cast<int>(children.size()), 0);
    int table = api_.gettop(L);
    for (std::size_t i = 0; i < children.size(); ++i) {
        if (!push_child_closure(api_, L, fn, children[i], layout_))
            api_.pushnil(L);
        api_.rawseti(L, table, static_cast<int>(i) + 1);
    }
    release_function(api_, L, fn);
    return 1;
}

int Runtime::getstack(State* L) {
    if (!require_api(api_, L, "debug.getstack")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    double level = 0;
    if (!check_number(api_, L, "debug.getstack", first, level)) return 0;
    int level_int = 0;
    if (!parse_int(level, 1, 100000, level_int))
        return fail(api_, L, "stack level out of range");
    std::vector<Value> registers;
    std::string error;
    if (!native_stack(target, level_int, registers, error, layout_))
        return fail(api_, L, error);
    if (api_.gettop(L) >= first + 1 &&
        api_.type(L, first + 1) == luau::kTypeNumber) {
        double index = 0;
        if (!check_number(api_, L, "debug.getstack", first + 1, index))
            return 0;
        int index_int = 0;
        if (!parse_int(index, 1, static_cast<int>(registers.size()),
                       index_int))
            return fail(api_, L, "stack index out of range");
        if (!push_value(api_, L,
                        registers[static_cast<std::size_t>(index_int) - 1],
                        layout_))
            api_.pushnil(L);
        return 1;
    }
    api_.createtable(L, static_cast<int>(registers.size()), 0);
    int table = api_.gettop(L);
    for (std::size_t i = 0; i < registers.size(); ++i) {
        if (!push_value(api_, L, registers[i], layout_)) api_.pushnil(L);
        api_.rawseti(L, table, static_cast<int>(i) + 1);
    }
    return 1;
}

int Runtime::setstack(State* L) {
    if (!require_api(api_, L, "debug.setstack")) return 0;
    int first = 1;
    State* target = target_thread(api_, L, first, layout_);
    double level = 0, index = 0;
    if (!check_number(api_, L, "debug.setstack", first, level)) return 0;
    if (!check_number(api_, L, "debug.setstack", first + 1, index)) return 0;
    int level_int = 0;
    int index_int = 0;
    if (!parse_int(level, 1, 100000, level_int) ||
        !parse_int(index, 1, 100000, index_int))
        return fail(api_, L, "stack index out of range");
    Value value;
    if (api_.gettop(L) < first + 2 ||
        !stack_value(L, first + 2, value, layout_))
        return arg_fail(api_, L, "debug.setstack", first + 2, "value",
                        first + 2);
    std::string error;
    if (!native_setstack(target, level_int, index_int, value, error,
                         layout_))
        return fail(api_, L, error);
    barrier(api_, L, target, value);
    api_.pushboolean(L, 1);
    return 1;
}

namespace {

void* intern_string(luau::BoundApi& api, State* L, const std::string& text,
                    const Layout& layout) {
    api.pushlstring(L, text.data(), text.size());
    Value value;
    void* tstring = nullptr;
    if (stack_value(L, -1, value, layout) && value.tt == kTagString)
        tstring = reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo));
    api.settop(L, -2);
    return tstring;
}

bool set_proto_text(luau::BoundApi& api, State* L, void* proto,
                    std::size_t offset, const std::string& text,
                    const Layout& layout) {
    void* tstring = intern_string(api, L, text, layout);
    if (!tstring) return false;
    write_at<void*>(proto, offset, tstring);
    if (api.objbarrier) api.objbarrier(L, proto, tstring);
    return true;
}

}

int Runtime::setname(State* L) {
    if (!require_api(api_, L, "debug.setname")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.setname", 1, fn, layout_)) return 0;
    std::string name = opt_string(api_, L, 2, "", 4096);
    bool ok = fn.proto && api_.type(L, 2) == luau::kTypeString &&
              set_proto_text(api_, L, fn.proto, layout_.proto_debugname, name,
                             layout_);
    release_function(api_, L, fn);
    if (!ok)
        return fail(api_, L,
                    "debug.setname: cannot set name of a C function");
    api_.pushboolean(L, 1);
    return 1;
}

int Runtime::setinfo(State* L) {
    if (!require_api(api_, L, "debug.setinfo")) return 0;
    FunctionArg fn;
    if (!resolve_function(api_, L, "debug.setinfo", 1, fn, layout_)) return 0;
    if (api_.type(L, 2) != luau::kTypeTable) {
        release_function(api_, L, fn);
        return arg_fail(api_, L, "debug.setinfo", 2, "table", 2);
    }
    if (!fn.proto) {
        release_function(api_, L, fn);
        return fail(api_, L, "debug.setinfo: cannot set info of a C function");
    }
    auto text_field = [&](const char* name, std::size_t offset,
                          std::size_t max_size) {
        if (!api_.getfield) return;
        api_.getfield(L, 2, name);
        if (api_.type(L, -1) == luau::kTypeString) {
            std::size_t size = 0;
            const char* text = api_.tolstring(L, -1, &size);
            if (text && size <= max_size)
                set_proto_text(api_, L, fn.proto, offset,
                               std::string(text, size), layout_);
        }
        api_.settop(L, -2);
    };
    text_field("source", layout_.proto_source, 65536);
    text_field("name", layout_.proto_debugname, 4096);
    if (api_.getfield) {
        api_.getfield(L, 2, "linedefined");
        int ok = 0;
        double line = api_.tonumberx(L, -1, &ok);
        int line_int = 0;
        if (ok && parse_int(line, 0, INT32_MAX, line_int))
            write_at<int32_t>(fn.proto, layout_.proto_linedefined,
                              static_cast<int32_t>(line_int));
        api_.settop(L, -2);
    }
    release_function(api_, L, fn);
    api_.pushboolean(L, 1);
    return 1;
}

namespace {

struct GcCollect {
    luau::BoundApi* api = nullptr;
    State* L = nullptr;
    int table = 0;
    void* table_object = nullptr;
    int at = 1;
    bool include_tables = false;
    const Layout* layout = nullptr;
};

void gc_visit(void* context, void* object) {
    auto* collect = static_cast<GcCollect*>(context);
    if (!collect || !collect->api || !collect->L || !object ||
        collect->at > static_cast<int>(kMaxGcObjects))
        return;
    uint8_t tt = gc_tt(object, *collect->layout);
    bool wanted = tt == kTagFunction || tt == kTagUserdata ||
                  tt == kTagThread ||
                  (collect->include_tables && tt == kTagTable);
    if (!wanted) return;
    Value value;
    value.lo = reinterpret_cast<uintptr_t>(object);
    value.tt = tt;
    StackBounds bounds;
    if (!stack_bounds(collect->L, bounds, *collect->layout) ||
        bounds.top >= bounds.stack_last)
        return;
    *bounds.top = value;
    write_at<Value*>(collect->L, collect->layout->state_top,
                     bounds.top + 1);
    collect->api->rawseti(collect->L, collect->table, collect->at++);
    if (collect->api->objbarrier && collect->table_object)
        collect->api->objbarrier(collect->L, collect->table_object, object);
}

}

int Runtime::getgc(State* L) {
    if (!require_api(api_, L, "debug.getgc")) return 0;
    if (!api_.visitgc)
        return fail(api_, L, "debug.getgc: Luau API is not bound");
    if (api_.checkstack && !api_.checkstack(L, 2))
        return fail(api_, L, "debug.getgc: stack overflow");
    api_.createtable(L, static_cast<int>(kMaxGcObjects), 0);
    int table = api_.gettop(L);
    GcCollect collect;
    collect.api = &api_;
    collect.L = L;
    collect.table = table;
    Value table_value;
    if (stack_value(L, table, table_value, layout_) &&
        table_value.tt == kTagTable)
        collect.table_object =
            reinterpret_cast<void*>(static_cast<uintptr_t>(table_value.lo));
    collect.include_tables =
        api_.gettop(L) >= 2 && api_.toboolean && api_.toboolean(L, 1) != 0;
    collect.layout = &layout_;
    api_.visitgc(L, &collect, &gc_visit);
    return 1;
}

namespace {

struct Entry {
    const char* name;
    luau::CFunction fn;
};

const Entry kDebugEntries[] = {
    {"traceback", &lua_debug_traceback},
    {"getinfo", &lua_debug_getinfo},
    {"getupvalue", &lua_debug_getupvalue},
    {"getupvalues", &lua_debug_getupvalues},
    {"info", &lua_debug_info},
    {"setinfo", &lua_debug_setinfo},
    {"setconstant", &lua_debug_setconstant},
    {"getregistry", &lua_debug_getregistry},
    {"validlevel", &lua_debug_validlevel},
    {"isvalidlevel", &lua_debug_validlevel},
    {"getcallstack", &lua_debug_getcallstack},
    {"getconstant", &lua_debug_getconstant},
    {"getconstants", &lua_debug_getconstants},
    {"getstack", &lua_debug_getstack},
    {"setupvalue", &lua_debug_setupvalue},
    {"setstack", &lua_debug_setstack},
    {"getproto", &lua_debug_getproto},
    {"getprotos", &lua_debug_getprotos},
};

const Entry kGlobalEntries[] = {
    {"getconstant", &lua_debug_getconstant},
    {"getconstants", &lua_debug_getconstants},
    {"getgc", &lua_debug_getgc},
    {"getinfo", &lua_debug_getinfo},
    {"getproto", &lua_debug_getproto},
    {"getprotos", &lua_debug_getprotos},
    {"getstack", &lua_debug_getstack},
    {"getupvalue", &lua_debug_getupvalue},
    {"getupvalues", &lua_debug_getupvalues},
    {"setconstant", &lua_debug_setconstant},
    {"setinfo", &lua_debug_setinfo},
    {"setname", &lua_debug_setname},
    {"setstack", &lua_debug_setstack},
    {"setupvalue", &lua_debug_setupvalue},
    {"getreg", &lua_debug_getregistry},
};

void publish(luau::BoundApi& api, State* L, int table, const Entry& entry) {
    api.pushcclosurek(L, entry.fn, entry.name, 0, nullptr);
    api.setfield(L, table, entry.name);
}

}

void Runtime::install(State* L, int table_index) {
    if (!L || !api_.pushcclosurek || !api_.setfield || !api_.gettop ||
        !api_.type)
        return;
    int table = absolute_index(api_, L, table_index);
    if (api_.type(L, table) != luau::kTypeTable) return;
    for (const Entry& entry : kDebugEntries) publish(api_, L, table, entry);
}

bool Runtime::install_debug_library(State* L, std::string& error) {
    if (!L || !api_.createtable || !api_.setfield || !api_.pushcclosurek ||
        !api_.gettop) {
        error = "debug library: Luau API is not bound";
        return false;
    }
    set_shared_runtime(this);
    api_.createtable(L, 0, 18);
    int table = api_.gettop(L);
    install(L, table);
    api_.setfield(L, luau::kGlobalsIndex, "debug");
    for (const Entry& entry : kGlobalEntries)
        publish(api_, L, luau::kGlobalsIndex, entry);
    return true;
}

void set_shared_runtime(Runtime* runtime) {
    shared_slot().store(runtime_is_live(runtime) ? runtime : nullptr);
}
Runtime* shared_runtime() {
    Runtime* runtime = shared_slot().load();
    return runtime_is_live(runtime) ? runtime : nullptr;
}

namespace {

int dispatch(State* L, int (Runtime::*method)(State*), const char* name) {
    Runtime* runtime = shared_runtime();
    if (!runtime) return 0;
    (void)name;
    return (runtime->*method)(L);
}

}

int lua_debug_traceback(State* L) { return dispatch(L, &Runtime::traceback, "debug.traceback"); }
int lua_debug_getinfo(State* L) { return dispatch(L, &Runtime::getinfo, "debug.getinfo"); }
int lua_debug_info(State* L) { return dispatch(L, &Runtime::info, "debug.info"); }
int lua_debug_validlevel(State* L) { return dispatch(L, &Runtime::validlevel, "debug.validlevel"); }
int lua_debug_getregistry(State* L) { return dispatch(L, &Runtime::getregistry, "debug.getregistry"); }
int lua_debug_getcallstack(State* L) { return dispatch(L, &Runtime::getcallstack, "debug.getcallstack"); }
int lua_debug_getupvalue(State* L) { return dispatch(L, &Runtime::getupvalue, "debug.getupvalue"); }
int lua_debug_getupvalues(State* L) { return dispatch(L, &Runtime::getupvalues, "debug.getupvalues"); }
int lua_debug_setupvalue(State* L) { return dispatch(L, &Runtime::setupvalue, "debug.setupvalue"); }
int lua_debug_getconstant(State* L) { return dispatch(L, &Runtime::getconstant, "debug.getconstant"); }
int lua_debug_getconstants(State* L) { return dispatch(L, &Runtime::getconstants, "debug.getconstants"); }
int lua_debug_setconstant(State* L) { return dispatch(L, &Runtime::setconstant, "debug.setconstant"); }
int lua_debug_getproto(State* L) { return dispatch(L, &Runtime::getproto, "debug.getproto"); }
int lua_debug_getprotos(State* L) { return dispatch(L, &Runtime::getprotos, "debug.getprotos"); }
int lua_debug_getstack(State* L) { return dispatch(L, &Runtime::getstack, "debug.getstack"); }
int lua_debug_setstack(State* L) { return dispatch(L, &Runtime::setstack, "debug.setstack"); }
int lua_debug_setinfo(State* L) { return dispatch(L, &Runtime::setinfo, "debug.setinfo"); }
int lua_debug_setname(State* L) { return dispatch(L, &Runtime::setname, "debug.setname"); }
int lua_debug_getgc(State* L) { return dispatch(L, &Runtime::getgc, "debug.getgc"); }

}
