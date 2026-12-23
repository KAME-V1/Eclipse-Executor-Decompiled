#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace r744::closures {

struct Internals {
    bool (*replace_in_place)(State* L, int target_index, int replacement_index,
                             std::size_t capacity_hint, std::string& error) = nullptr;
    bool (*clone_cclosure)(State* L, int index, std::string& error) = nullptr;
    std::size_t (*closure_capacity)(State* L, int index) = nullptr;
};

bool replace_closure_contents(void* target, const void* replacement,
                              std::size_t target_capacity_bytes,
                              std::string& error);
std::size_t closure_allocation_size(const void* closure);

class Runtime {
public:
    explicit Runtime(luau::BoundApi& api, Internals internals = {});
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    int hookfunction(State* L);
    int hookmetamethod(State* L);
    int newcclosure(State* L);
    int clonefunction(State* L);
    int isfunctionhooked(State* L);
    int restorefunction(State* L);
    int gethook(State* L);
    int isnewcclosure(State* L);

    void install(State* L, int table_index);

    void reset(State* L);
    std::size_t hooked_count() const;
    bool in_place_replacement_available() const {
        return internals_.replace_in_place != nullptr;
    }

private:
    struct Record;
    struct Tag;

    enum class FindMode { Any, FunctionHook, MetamethodReplacement };
    int find_record(State* L, int function_index, FindMode mode);
    int find_metamethod_record(State* L, int metatable_index,
                               const std::string& method);
    bool push_clone(State* L, int index, std::string& error);
    bool push_trampoline(State* L, int target_index, const char* name);
    bool is_trampoline(State* L, int index);
    void erase_record(State* L, std::size_t at);

    static int trampoline(State* L);
    static int trampoline_continue(State* L, int status);
    static int dispatch(State* L);

    luau::BoundApi& api_;
    Internals internals_;
    std::unique_ptr<Tag> tag_;
    std::vector<Record> records_;
};

void set_shared_runtime(Runtime* runtime);
int lua_hookfunction(State* L);
int lua_hookmetamethod(State* L);
int lua_newcclosure(State* L);
int lua_clonefunction(State* L);
int lua_isfunctionhooked(State* L);
int lua_restorefunction(State* L);
int lua_gethook(State* L);
int lua_isnewcclosure(State* L);

}
