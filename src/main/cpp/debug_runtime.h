#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace r744::debug_runtime {

struct Layout {
    std::size_t state_base = 0x20;
    std::size_t state_stack_last = 0x28;
    std::size_t state_ci = 0x30;
    std::size_t state_top = 0x38;
    std::size_t state_stack = 0x40;
    std::size_t state_base_ci = 0x50;
    std::size_t callinfo_size = 0x30;
    std::size_t ci_base = 0x00;
    std::size_t ci_proto = 0x08;
    std::size_t ci_func = 0x10;
    std::size_t ci_top = 0x18;
    std::size_t ci_flags = 0x2c;
    std::size_t gc_tt = 0x01;
    std::size_t closure_is_c = 0x03;
    std::size_t closure_nupvalues = 0x04;
    std::size_t closure_env = 0x10;
    std::size_t closure_proto = 0x18;
    std::size_t closure_uprefs = 0x20;
    std::size_t closure_c_function = 0x28;
    std::size_t proto_maxstacksize = 0x03;
    std::size_t proto_numparams = 0x04;
    std::size_t proto_is_vararg = 0x05;
    std::size_t proto_nups = 0x06;
    std::size_t proto_source = 0x08;
    std::size_t proto_debugname = 0x48;
    std::size_t proto_constants = 0x60;
    std::size_t proto_code = 0x68;
    std::size_t proto_children = 0x90;
    std::size_t proto_sizep = 0x9c;
    std::size_t proto_sizek = 0xa8;
    std::size_t proto_linedefined = 0xb0;
    std::size_t proto_sizecode = 0xb4;
    std::size_t tstring_data = 0x18;
};

struct Value {
    uint64_t lo = 0;
    uint32_t extra = 0;
    int32_t tt = 0;
};
static_assert(sizeof(Value) == 16);

inline constexpr int32_t kTagNil = 0;
inline constexpr int32_t kTagBoolean = 1;
inline constexpr int32_t kTagLightUserdata = 2;
inline constexpr int32_t kTagNumber = 3;
inline constexpr int32_t kTagVector = 4;
inline constexpr int32_t kTagString = 5;
inline constexpr int32_t kTagTable = 6;
inline constexpr int32_t kTagFunction = 7;
inline constexpr int32_t kTagUserdata = 8;
inline constexpr int32_t kTagThread = 9;
inline constexpr int32_t kTagBuffer = 10;
inline constexpr int32_t kTagProto = 14;

inline constexpr uint32_t kMaxConstants = 0x10000;
inline constexpr uint32_t kMaxCode = 0x100000;
inline constexpr uint32_t kMaxChildProtos = 0x2000;
inline constexpr std::size_t kMaxFrameRegisters = 8000;
inline constexpr std::size_t kMaxGcObjects = 100000;

struct ProtoView {
    void* proto = nullptr;
    const uint32_t* code = nullptr;
    uint32_t sizecode = 0;
    void* const* children = nullptr;
    uint32_t sizep = 0;
    const Value* constants = nullptr;
    uint32_t sizek = 0;
    uint8_t maxstacksize = 0;
    uint8_t numparams = 0;
    uint8_t is_vararg = 0;
    uint8_t nups = 0;
    int32_t linedefined = -1;
    const char* source = nullptr;
    const char* debugname = nullptr;
};

struct Frame {
    void* callinfo = nullptr;
    Value* base = nullptr;
    Value* func = nullptr;
    void* proto = nullptr;
    std::size_t registers = 0;
    bool is_c = false;
    bool native = false;
};

bool stack_value(State* L, int index, Value& out, const Layout& layout = {});
void* function_proto(State* L, int index, const Layout& layout = {});
bool read_proto(void* proto, ProtoView& out, std::string& error,
                const Layout& layout = {});
bool proto_constants(void* proto, std::vector<Value>& out, std::string& error,
                     const Layout& layout = {});
bool resolve_frame(State* L, int level, Frame& out, std::string& error,
                   const Layout& layout = {});
bool native_stack(State* L, int level, std::vector<Value>& out,
                  std::string& error, const Layout& layout = {});
bool native_setstack(State* L, int level, int index, const Value& value,
                     std::string& error, const Layout& layout = {});

class Runtime {
public:
    explicit Runtime(luau::BoundApi& api, Layout layout = {});
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    int traceback(State* L);
    int getinfo(State* L);
    int info(State* L);
    int validlevel(State* L);
    int getregistry(State* L);
    int getcallstack(State* L);
    int getupvalue(State* L);
    int getupvalues(State* L);
    int setupvalue(State* L);
    int getconstant(State* L);
    int getconstants(State* L);
    int setconstant(State* L);
    int getproto(State* L);
    int getprotos(State* L);
    int getstack(State* L);
    int setstack(State* L);
    int setinfo(State* L);
    int setname(State* L);
    int getgc(State* L);

    void install(State* L, int table_index);
    bool install_debug_library(State* L, std::string& error);

    const Layout& layout() const { return layout_; }

private:
    luau::BoundApi& api_;
    Layout layout_;
};

void set_shared_runtime(Runtime* runtime);
Runtime* shared_runtime();

int lua_debug_traceback(State* L);
int lua_debug_getinfo(State* L);
int lua_debug_info(State* L);
int lua_debug_validlevel(State* L);
int lua_debug_getregistry(State* L);
int lua_debug_getcallstack(State* L);
int lua_debug_getupvalue(State* L);
int lua_debug_getupvalues(State* L);
int lua_debug_setupvalue(State* L);
int lua_debug_getconstant(State* L);
int lua_debug_getconstants(State* L);
int lua_debug_setconstant(State* L);
int lua_debug_getproto(State* L);
int lua_debug_getprotos(State* L);
int lua_debug_getstack(State* L);
int lua_debug_setstack(State* L);
int lua_debug_setinfo(State* L);
int lua_debug_setname(State* L);
int lua_debug_getgc(State* L);

}
