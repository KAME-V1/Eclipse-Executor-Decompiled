#include "closures_runtime.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <unordered_set>
#include <cstring>
#include <utility>

namespace r744::closures {
namespace {

struct ClosureLayout {
    uint8_t marked;
    uint8_t tt;
    uint8_t memcat;
    uint8_t is_c;
    uint8_t nupvalues;
    uint8_t stacksize;
    uint8_t preload;
    uint8_t reserved;
    void* gclist;
    void* env;
    union {
        struct {
            void* f;
            void* cont;
            void* debugname;
            uint8_t upvals[16];
        } c;
        struct {
            void* proto;
            uint8_t uprefs[16];
        } l;
    };
};

static_assert(offsetof(ClosureLayout, is_c) == 3);
static_assert(offsetof(ClosureLayout, gclist) == 8);
static_assert(offsetof(ClosureLayout, env) == 16);
static_assert(offsetof(ClosureLayout, c.f) == 24);
static_assert(offsetof(ClosureLayout, c.upvals) == 48);
static_assert(offsetof(ClosureLayout, l.proto) == 24);
static_assert(offsetof(ClosureLayout, l.uprefs) == 32);

bool plausible(const ClosureLayout* closure) {
    if (!closure) return false;
    if (reinterpret_cast<uintptr_t>(closure) % alignof(void*) != 0) return false;
    if (closure->tt != luau::kTypeFunction) return false;
    if (closure->is_c > 1 || closure->nupvalues > 200) return false;
    const void* entry = closure->is_c ? closure->c.f : closure->l.proto;
    return entry != nullptr &&
           reinterpret_cast<uintptr_t>(entry) % alignof(void*) == 0;
}

std::atomic<luau::BoundApi*>& bound_api_slot() {
    static std::atomic<luau::BoundApi*> slot{nullptr};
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
        api.pushlstring && api.raise && api.pushcclosurek && api.pushboolean &&
        api.pushnil && api.checkstack && api.ref && api.rawgeti && api.rawequal)
        return true;
    if (api.pushlstring && api.raise)
        fail(api, L, std::string(function) + ": Luau API is not bound");
    return false;
}

void check_function(luau::BoundApi& api, State* L, const char* function,
                    int arg) {
    if (api.type(L, arg) != luau::kTypeFunction)
        arg_fail(api, L, function, arg, "function", arg);
}

int make_ref(luau::BoundApi& api, State* L, int index) {
    api.pushvalue(L, absolute_index(api, L, index));
    int ref = api.ref(L, -1);
    api.settop(L, -2);
    return ref;
}

void push_ref(luau::BoundApi& api, State* L, int ref) {
    if (ref < 0) {
        api.pushnil(L);
        return;
    }
    api.rawgeti(L, luau::kRegistryIndex, ref);
}

void release_ref(luau::BoundApi& api, State* L, int& ref) {
    if (ref >= 0 && L && api.unref) api.unref(L, ref);
    ref = -1;
}

bool function_info(luau::BoundApi& api, State* L, int index, std::string& what,
                   std::string& name) {
    if (!api.getinfo) return false;
    api.pushvalue(L, absolute_index(api, L, index));
    luau::DebugInfo info;
    int ok = api.getinfo(L, -1, ">Sn", &info);
    if (!ok) {
        api.settop(L, -2);
        return false;
    }
    what = info.what ? info.what : "";
    name = info.name ? info.name : "";
    return true;
}

}

std::size_t closure_allocation_size(const void* closure) {
    const auto* layout = static_cast<const ClosureLayout*>(closure);
    if (!plausible(layout)) return 0;
    std::size_t base = layout->is_c ? offsetof(ClosureLayout, c.upvals)
                                    : offsetof(ClosureLayout, l.uprefs);
    return base + 16u * layout->nupvalues;
}

bool replace_closure_contents(void* target, const void* replacement,
                              std::size_t target_capacity_bytes,
                              std::string& error) {
    auto* dst = static_cast<ClosureLayout*>(target);
    const auto* src = static_cast<const ClosureLayout*>(replacement);
    if (!plausible(dst) || !plausible(src)) {
        error = "closure pointer does not match the Luau closure layout";
        return false;
    }
    if (dst == src) return true;
    std::size_t capacity =
        target_capacity_bytes ? target_capacity_bytes
                              : closure_allocation_size(dst);
    std::size_t needed = closure_allocation_size(src);
    if (!needed || capacity > (1u << 20) || needed > (1u << 20)) {
        error = "closure allocation size is invalid";
        return false;
    }
    if (needed > capacity) {
        error = "replacement closure needs " + std::to_string(needed) +
                " bytes, target allocation holds " +
                std::to_string(capacity);
        return false;
    }
    dst->is_c = src->is_c;
    dst->nupvalues = src->nupvalues;
    dst->stacksize = src->stacksize;
    dst->preload = src->preload;
    dst->env = src->env;
    std::memcpy(&dst->c, &src->c, needed - offsetof(ClosureLayout, c.f));
    return true;
}

struct Runtime::Tag {
    const void* magic;
    luau::BoundApi* api;
};

struct Runtime::Record {
    enum class Kind { InPlace, Trampoline, Metamethod };

    Kind kind = Kind::InPlace;
    int target_ref = -1;
    int original_ref = -1;
    int replacement_ref = -1;
    int restore_ref = -1;
    int metatable_ref = -1;
    std::string method;
    std::size_t capacity = 0;
    bool original_is_nil = false;
};

namespace {
const char kTagMagic = 0;
}

Runtime::Runtime(luau::BoundApi& api, Internals internals)
    : api_(api), internals_(internals), tag_(std::make_unique<Tag>()) {
    tag_->magic = &kTagMagic;
    tag_->api = &api_;
    bound_api_slot().store(&api_);
    register_runtime(this);
}

Runtime::~Runtime() {
    unregister_runtime(this);
    if (bound_api_slot().load() == &api_)
        bound_api_slot().store(nullptr);
}

bool Runtime::is_trampoline(State* L, int index) {
    if (!api_.getupvalue || !api_.touserdata) return false;
    if (!api_.getupvalue(L, absolute_index(api_, L, index), 2)) return false;
    void* value =
        api_.type(L, -1) == luau::kTypeUserdata ? api_.touserdata(L, -1)
                                                : nullptr;
    api_.settop(L, -2);
    auto* tag = static_cast<Tag*>(value);
    return tag == tag_.get() && tag->magic == &kTagMagic && tag->api == &api_;
}

bool Runtime::push_trampoline(State* L, int target_index, const char* name) {
    if (!api_.pushlightuserdata) return false;
    if (!api_.checkstack(L, 3)) return false;
    api_.pushvalue(L, absolute_index(api_, L, target_index));
    api_.pushlightuserdata(L, tag_.get());
    api_.pushcclosurek(L, &Runtime::trampoline, name, 2,
                       &Runtime::trampoline_continue);
    return true;
}

int Runtime::trampoline(State* L) {
    luau::BoundApi* api = bound_api_slot().load();
    if (!api || !api->gettop || !api->pushvalue || !api->pcall) return 0;
    int nargs = api->gettop(L);
    if (!api->checkstack(L, nargs + 2))
        return fail(*api, L, "stack overflow in newcclosure");
    if (!api->insert) return fail(*api, L, "newcclosure: insert is not bound");
    api->pushvalue(L, luau::upvalue_index(1));
    api->insert(L, 1);
    if (api->pcallyieldable)
        return api->pcallyieldable(L, nargs, -1, 0);
    int status = api->pcall(L, nargs, -1, 0);
    if (status != luau::kOk) return api->raise(L);
    return api->gettop(L);
}

int Runtime::trampoline_continue(State* L, int status) {
    luau::BoundApi* api = bound_api_slot().load();
    if (!api || !api->gettop) return 0;
    if (status != luau::kOk) return api->raise(L);
    return api->gettop(L);
}

bool Runtime::push_clone(State* L, int index, std::string& error) {
    int target = absolute_index(api_, L, index);
    int base = api_.gettop(L);
    std::string what, name;
    bool known = function_info(api_, L, target, what, name);

    if (is_trampoline(L, target)) {
        if (!api_.getupvalue(L, target, 1)) {
            error = "clonefunction: trampoline target is missing";
            return false;
        }
        if (!push_trampoline(L, -1, name.empty() ? "newcclosure" : name.c_str())) {
            api_.settop(L, base);
            error = "clonefunction: pushlightuserdata is not bound";
            return false;
        }
        api_.remove(L, -2);
    } else if (known && what != "C") {
        if (!api_.clonelclosure) {
            error = "clonefunction: clonelclosure is not bound";
            return false;
        }
        api_.clonelclosure(L, target);
    } else if (internals_.clone_cclosure) {
        if (!internals_.clone_cclosure(L, target, error)) {
            api_.settop(L, base);
            if (error.empty()) error = "clonefunction: C closure clone failed";
            return false;
        }
    } else if (!push_trampoline(L, target,
                                name.empty() ? nullptr : name.c_str())) {
        error = "clonefunction: pushlightuserdata is not bound";
        return false;
    }

    if (api_.type(L, -1) != luau::kTypeFunction) {
        api_.settop(L, base);
        error = "clonefunction: clone did not produce a function";
        return false;
    }
    if (api_.getfenv && api_.setfenv) {
        api_.getfenv(L, target);
        if (api_.type(L, -1) == luau::kTypeTable)
            api_.setfenv(L, -2);
        else
            api_.settop(L, -2);
    }
    return true;
}

int Runtime::find_record(State* L, int function_index, FindMode mode) {
    int target = absolute_index(api_, L, function_index);
    for (std::size_t i = 0; i < records_.size(); ++i) {
        const Record& record = records_[i];
        if (mode == FindMode::FunctionHook &&
            record.kind == Record::Kind::Metamethod)
            continue;
        int ref = mode == FindMode::MetamethodReplacement
                      ? record.replacement_ref
                      : record.target_ref;
        if (mode == FindMode::MetamethodReplacement &&
            record.kind != Record::Kind::Metamethod)
            continue;
        if (ref < 0) continue;
        push_ref(api_, L, ref);
        bool same = api_.rawequal(L, -1, target) != 0;
        api_.settop(L, -2);
        if (same) return static_cast<int>(i);
    }
    return -1;
}

int Runtime::find_metamethod_record(State* L, int metatable_index,
                                    const std::string& method) {
    int metatable = absolute_index(api_, L, metatable_index);
    for (std::size_t i = 0; i < records_.size(); ++i) {
        const Record& record = records_[i];
        if (record.kind != Record::Kind::Metamethod ||
            record.method != method || record.metatable_ref < 0)
            continue;
        push_ref(api_, L, record.metatable_ref);
        bool same = api_.rawequal(L, -1, metatable) != 0;
        api_.settop(L, -2);
        if (same) return static_cast<int>(i);
    }
    return -1;
}

void Runtime::erase_record(State* L, std::size_t at) {
    Record record = records_[at];
    records_.erase(records_.begin() + static_cast<std::ptrdiff_t>(at));
    release_ref(api_, L, record.target_ref);
    release_ref(api_, L, record.original_ref);
    release_ref(api_, L, record.replacement_ref);
    release_ref(api_, L, record.restore_ref);
    release_ref(api_, L, record.metatable_ref);
}

int Runtime::newcclosure(State* L) {
    if (!require_api(api_, L, "newcclosure")) return 0;
    check_function(api_, L, "newcclosure", 1);
    std::string name = "newcclosure";
    int second = api_.type(L, 2);
    if (second != luau::kTypeNone && second != luau::kTypeNil) {
        if (second != luau::kTypeString || !api_.tolstring)
            return arg_fail(api_, L, "newcclosure", 2, "string", 2);
        std::size_t size = 0;
        const char* text = api_.tolstring(L, 2, &size);
        if (size > 256) size = 256;
        name.assign(text ? text : "", text ? size : 0);
    }
    if (!push_trampoline(L, 1, name.c_str()))
        return fail(api_, L, "newcclosure: pushlightuserdata is not bound");
    return 1;
}

int Runtime::clonefunction(State* L) {
    if (!require_api(api_, L, "clonefunction")) return 0;
    check_function(api_, L, "clonefunction", 1);
    std::string error;
    if (!push_clone(L, 1, error)) return fail(api_, L, error);
    return 1;
}

int Runtime::hookfunction(State* L) {
    if (!require_api(api_, L, "hookfunction")) return 0;
    check_function(api_, L, "hookfunction", 1);
    check_function(api_, L, "hookfunction", 2);

    if (api_.rawequal(L, 1, 2)) {
        std::string error;
        if (!push_clone(L, 1, error)) return fail(api_, L, error);
        return 1;
    }

    int existing = find_record(L, 1, FindMode::FunctionHook);
    if (existing < 0 && records_.size() >= 10000)
        return fail(api_, L, "hookfunction: hook limit reached");
    bool trampoline = is_trampoline(L, 1);
    if (!trampoline && !internals_.replace_in_place)
        return fail(api_, L,
                    "hookfunction: in-place closure replacement is not "
                    "bound in this build");
    if (trampoline && (!api_.getupvalue || !api_.setupvalue))
        return fail(api_, L, "hookfunction: upvalue access is not bound");

    int original_ref = -1;
    int restore_ref = -1;
    int return_ref = -1;
    std::size_t capacity = 0;
    if (existing >= 0) {
        return_ref = records_[existing].replacement_ref;
        capacity = records_[existing].capacity;
    } else {
        std::string error;
        if (!push_clone(L, 1, error)) return fail(api_, L, error);
        original_ref = make_ref(api_, L, -1);
        api_.settop(L, -2);
        return_ref = original_ref;
        if (internals_.closure_capacity)
            capacity = internals_.closure_capacity(L, 1);
    }

    if (trampoline) {
        if (existing < 0) {
            if (!api_.getupvalue(L, 1, 1)) {
                release_ref(api_, L, original_ref);
                return fail(api_, L, "hookfunction: trampoline target is missing");
            }
            restore_ref = make_ref(api_, L, -1);
            api_.settop(L, -2);
        }
        api_.pushvalue(L, 2);
        if (!api_.setupvalue(L, 1, 1)) {
            api_.settop(L, -2);
            release_ref(api_, L, original_ref);
            release_ref(api_, L, restore_ref);
            return fail(api_, L, "hookfunction: could not replace closure target");
        }
    } else {
        std::string error;
        if (!internals_.replace_in_place(L, 1, 2, capacity, error)) {
            release_ref(api_, L, original_ref);
            return fail(api_, L,
                        error.empty() ? "hookfunction: replacement failed"
                                      : "hookfunction: " + error);
        }
    }

    int replacement_ref = make_ref(api_, L, 2);
    int old_replacement_ref = -1;
    if (existing >= 0) {
        old_replacement_ref = records_[existing].replacement_ref;
        records_[existing].replacement_ref = replacement_ref;
    } else {
        Record record;
        record.kind = trampoline ? Record::Kind::Trampoline
                                 : Record::Kind::InPlace;
        record.target_ref = make_ref(api_, L, 1);
        record.original_ref = original_ref;
        record.replacement_ref = replacement_ref;
        record.restore_ref = restore_ref;
        record.capacity = capacity;
        records_.push_back(std::move(record));
    }
    api_.settop(L, 2);
    push_ref(api_, L, return_ref);
    release_ref(api_, L, old_replacement_ref);
    return 1;
}

int Runtime::hookmetamethod(State* L) {
    if (!require_api(api_, L, "hookmetamethod")) return 0;
    int object_type = api_.type(L, 1);
    if (object_type != luau::kTypeTable && object_type != luau::kTypeUserdata)
        return arg_fail(api_, L, "hookmetamethod", 1, "table or userdata", 1);
    if (api_.type(L, 2) != luau::kTypeString || !api_.tolstring)
        return arg_fail(api_, L, "hookmetamethod", 2, "string", 2);
    check_function(api_, L, "hookmetamethod", 3);
    if (!api_.getmetatable || !api_.rawget || !api_.setfield)
        return fail(api_, L, "hookmetamethod: metatable access is not bound");

    std::size_t size = 0;
    const char* text = api_.tolstring(L, 2, &size);
    if (size > 256)
        return fail(api_, L, "hookmetamethod: method name is too long");
    std::string method(text ? text : "", text ? size : 0);
    if (method.empty())
        return fail(api_, L, "hookmetamethod: method name is empty");

    if (!api_.getmetatable(L, 1))
        return fail(api_, L, "hookmetamethod: object has no metatable");
    int metatable = api_.gettop(L);
    api_.pushlstring(L, method.data(), method.size());
    api_.rawget(L, metatable);
    int original = api_.gettop(L);
    bool original_is_nil = api_.type(L, original) == luau::kTypeNil;
    if (!original_is_nil && api_.type(L, original) != luau::kTypeFunction) {
        api_.settop(L, 3);
        return fail(api_, L,
                    "hookmetamethod: " + method + " is not a function");
    }

    int existing = find_metamethod_record(L, metatable, method);
    if (existing < 0 && records_.size() >= 10000) {
        api_.settop(L, 3);
        return fail(api_, L, "hookmetamethod: hook limit reached");
    }
    int original_ref = -1;
    int target_ref = -1;
    int return_ref = -1;
    if (existing >= 0) {
        return_ref = records_[existing].replacement_ref;
    } else if (!original_is_nil) {
        original_ref = make_ref(api_, L, original);
        target_ref = make_ref(api_, L, original);
        return_ref = original_ref;
    }

    bool was_readonly = api_.getreadonly && api_.getreadonly(L, metatable);
    if (was_readonly && !api_.setreadonly) {
        release_ref(api_, L, original_ref);
        release_ref(api_, L, target_ref);
        api_.settop(L, 3);
        return fail(api_, L,
                    "hookmetamethod: metatable is readonly and "
                    "setreadonly is not bound");
    }
    if (was_readonly) api_.setreadonly(L, metatable, 0);
    api_.pushvalue(L, 3);
    api_.setfield(L, metatable, method.c_str());

    api_.pushlstring(L, method.data(), method.size());
    api_.rawget(L, metatable);
    bool replaced = api_.rawequal(L, -1, 3) != 0;
    api_.settop(L, -2);
    if (!replaced) {
        api_.pushvalue(L, original);
        api_.setfield(L, metatable, method.c_str());
        if (was_readonly) api_.setreadonly(L, metatable, 1);
        release_ref(api_, L, original_ref);
        release_ref(api_, L, target_ref);
        api_.settop(L, 3);
        return fail(api_, L,
                    "hookmetamethod: metatable field did not change");
    }
    if (was_readonly) api_.setreadonly(L, metatable, 1);

    int replacement_ref = make_ref(api_, L, 3);
    int old_replacement_ref = -1;
    if (existing >= 0) {
        old_replacement_ref = records_[existing].replacement_ref;
        records_[existing].replacement_ref = replacement_ref;
    } else {
        Record record;
        record.kind = Record::Kind::Metamethod;
        record.target_ref = target_ref;
        record.original_ref = original_ref;
        record.replacement_ref = replacement_ref;
        record.metatable_ref = make_ref(api_, L, metatable);
        record.method = method;
        record.original_is_nil = original_is_nil;
        records_.push_back(std::move(record));
    }
    api_.settop(L, 3);
    push_ref(api_, L, return_ref);
    release_ref(api_, L, old_replacement_ref);
    return 1;
}

int Runtime::isfunctionhooked(State* L) {
    if (!require_api(api_, L, "isfunctionhooked")) return 0;
    check_function(api_, L, "isfunctionhooked", 1);
    api_.pushboolean(L, find_record(L, 1, FindMode::Any) >= 0 ? 1 : 0);
    return 1;
}

int Runtime::gethook(State* L) {
    if (!require_api(api_, L, "gethook")) return 0;
    check_function(api_, L, "gethook", 1);
    int at = find_record(L, 1, FindMode::Any);
    if (at < 0)
        api_.pushnil(L);
    else
        push_ref(api_, L, records_[at].replacement_ref);
    return 1;
}

int Runtime::isnewcclosure(State* L) {
    if (!require_api(api_, L, "isnewcclosure")) return 0;
    bool result = api_.type(L, 1) == luau::kTypeFunction &&
                  is_trampoline(L, 1);
    api_.pushboolean(L, result ? 1 : 0);
    return 1;
}

int Runtime::restorefunction(State* L) {
    if (!require_api(api_, L, "restorefunction")) return 0;
    check_function(api_, L, "restorefunction", 1);
    int at = find_record(L, 1, FindMode::Any);
    if (at < 0) at = find_record(L, 1, FindMode::MetamethodReplacement);
    if (at < 0) {
        api_.pushboolean(L, 0);
        return 1;
    }

    const Record& record = records_[at];
    if (record.kind == Record::Kind::Trampoline) {
        if (!api_.setupvalue)
            return fail(api_, L, "restorefunction: setupvalue is not bound");
        push_ref(api_, L, record.restore_ref);
        if (!api_.setupvalue(L, 1, 1)) {
            api_.settop(L, -2);
            return fail(api_, L, "restorefunction: could not restore closure");
        }
    } else if (record.kind == Record::Kind::InPlace) {
        if (!internals_.replace_in_place)
            return fail(api_, L,
                        "restorefunction: in-place closure replacement is "
                        "not bound in this build");
        push_ref(api_, L, record.original_ref);
        std::string error;
        bool ok = internals_.replace_in_place(L, 1, api_.gettop(L),
                                              record.capacity, error);
        api_.settop(L, -2);
        if (!ok)
            return fail(api_, L,
                        error.empty() ? "restorefunction: restore failed"
                                      : "restorefunction: " + error);
    } else {
        if (!api_.setfield)
            return fail(api_, L, "restorefunction: setfield is not bound");
        push_ref(api_, L, record.metatable_ref);
        int metatable = api_.gettop(L);
        if (api_.type(L, metatable) != luau::kTypeTable) {
            api_.settop(L, -2);
            return fail(api_, L, "restorefunction: metatable is gone");
        }
        bool was_readonly =
            api_.getreadonly && api_.getreadonly(L, metatable);
        if (was_readonly && !api_.setreadonly) {
            api_.settop(L, -2);
            return fail(api_, L,
                        "restorefunction: metatable is readonly and "
                        "setreadonly is not bound");
        }
        if (was_readonly) api_.setreadonly(L, metatable, 0);
        if (record.original_is_nil)
            api_.pushnil(L);
        else
            push_ref(api_, L, record.original_ref);
        api_.setfield(L, metatable, record.method.c_str());
        if (was_readonly) api_.setreadonly(L, metatable, 1);
        api_.settop(L, -2);
    }

    erase_record(L, static_cast<std::size_t>(at));
    api_.pushboolean(L, 1);
    return 1;
}

void Runtime::install(State* L, int table_index) {
    if (!require_api(api_, L, "closures.install")) return;
    int table = absolute_index(api_, L, table_index);
    if (api_.type(L, table) != luau::kTypeTable) {
        arg_fail(api_, L, "closures.install", 1, "table", table);
        return;
    }
    if (!api_.pushlightuserdata || !api_.setfield) {
        fail(api_, L, "closures.install: pushlightuserdata/setfield not bound");
        return;
    }
    struct Entry {
        const char* name;
        int op;
    };
    const Entry entries[] = {
        {"hookfunction", 0},    {"replaceclosure", 0},
        {"hookmetamethod", 1},  {"newcclosure", 2},
        {"clonefunction", 3},   {"isfunctionhooked", 4},
        {"restorefunction", 5}, {"restorefunc", 5},
        {"gethook", 6},         {"isnewcclosure", 7},
    };
    for (const Entry& entry : entries) {
        api_.pushlightuserdata(L, this);
        api_.pushlightuserdata(
            L, reinterpret_cast<void*>(static_cast<uintptr_t>(entry.op + 1)));
        api_.pushcclosurek(L, &Runtime::dispatch, entry.name, 2, nullptr);
        api_.setfield(L, table, entry.name);
    }
}

int Runtime::dispatch(State* L) {
    luau::BoundApi* api = bound_api_slot().load();
    if (!api || !api->touserdata) return 0;
    void* runtime_ptr = api->touserdata(L, luau::upvalue_index(1));
    if (!runtime_is_live(runtime_ptr)) return 0;
    auto* runtime = static_cast<Runtime*>(runtime_ptr);
    auto op = static_cast<uintptr_t>(
        reinterpret_cast<uintptr_t>(api->touserdata(L, luau::upvalue_index(2))));
    if (op == 0 || op > 8) return 0;
    switch (op - 1) {
        case 0: return runtime->hookfunction(L);
        case 1: return runtime->hookmetamethod(L);
        case 2: return runtime->newcclosure(L);
        case 3: return runtime->clonefunction(L);
        case 4: return runtime->isfunctionhooked(L);
        case 5: return runtime->restorefunction(L);
        case 6: return runtime->gethook(L);
        case 7: return runtime->isnewcclosure(L);
        default: return 0;
    }
}

std::size_t Runtime::hooked_count() const { return records_.size(); }

void Runtime::reset(State* L) {
    while (!records_.empty()) erase_record(L, records_.size() - 1);
}

namespace {
struct SharedSlot {
    std::mutex mutex;
    Runtime* runtime = nullptr;
};

SharedSlot& shared_slot() {
    static SharedSlot slot;
    return slot;
}

Runtime* shared_runtime() {
    SharedSlot& slot = shared_slot();
    std::lock_guard<std::mutex> lock(slot.mutex);
    return runtime_is_live(slot.runtime) ? slot.runtime : nullptr;
}
}

void set_shared_runtime(Runtime* runtime) {
    SharedSlot& slot = shared_slot();
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.runtime = runtime;
}

int lua_hookfunction(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->hookfunction(L) : 0;
}
int lua_hookmetamethod(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->hookmetamethod(L) : 0;
}
int lua_newcclosure(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->newcclosure(L) : 0;
}
int lua_clonefunction(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->clonefunction(L) : 0;
}
int lua_isfunctionhooked(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->isfunctionhooked(L) : 0;
}
int lua_restorefunction(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->restorefunction(L) : 0;
}
int lua_gethook(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->gethook(L) : 0;
}
int lua_isnewcclosure(State* L) {
    Runtime* runtime = shared_runtime();
    return runtime ? runtime->isnewcclosure(L) : 0;
}

}
