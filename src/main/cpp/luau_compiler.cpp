#include "luau_compiler.h"

#ifdef ECLIPSE_STATIC_LUAU

#include <cstddef>
#include <mutex>

#include "Luau/Common.h"
#include "luacode.h"

LUAU_FASTFLAG(DebugLuauUserDefinedClasses)

namespace r744 {
namespace {

static_assert(sizeof(luau::CompileOptions) == sizeof(lua_CompileOptions));
static_assert(offsetof(luau::CompileOptions, optimization_level) ==
              offsetof(lua_CompileOptions, optimizationLevel));
static_assert(offsetof(luau::CompileOptions, debug_level) ==
              offsetof(lua_CompileOptions, debugLevel));
static_assert(offsetof(luau::CompileOptions, type_info_level) ==
              offsetof(lua_CompileOptions, typeInfoLevel));
static_assert(offsetof(luau::CompileOptions, coverage_level) ==
              offsetof(lua_CompileOptions, coverageLevel));
static_assert(offsetof(luau::CompileOptions, vector_lib) ==
              offsetof(lua_CompileOptions, vectorLib));
static_assert(offsetof(luau::CompileOptions, vector_ctor) ==
              offsetof(lua_CompileOptions, vectorCtor));
static_assert(offsetof(luau::CompileOptions, vector_type) ==
              offsetof(lua_CompileOptions, vectorType));
static_assert(offsetof(luau::CompileOptions, vector_precision) ==
              offsetof(lua_CompileOptions, vectorPrecision));
static_assert(offsetof(luau::CompileOptions, mutable_globals) ==
              offsetof(lua_CompileOptions, mutableGlobals));
static_assert(offsetof(luau::CompileOptions, userdata_types) ==
              offsetof(lua_CompileOptions, userdataTypes));
static_assert(offsetof(luau::CompileOptions,
                       libraries_with_known_members) ==
              offsetof(lua_CompileOptions, librariesWithKnownMembers));
static_assert(offsetof(luau::CompileOptions, library_member_type_cb) ==
              offsetof(lua_CompileOptions, libraryMemberTypeCb));
static_assert(offsetof(luau::CompileOptions,
                       library_member_constant_cb) ==
              offsetof(lua_CompileOptions, libraryMemberConstantCb));
static_assert(offsetof(luau::CompileOptions, disabled_builtins) ==
              offsetof(lua_CompileOptions, disabledBuiltins));

}

char* eclipse_luau_compile(const char* source, std::size_t size,
                           luau::CompileOptions* options,
                           std::size_t* out_size) {
    static std::once_flag once;
    std::call_once(once, [] {
        FFlag::DebugLuauUserDefinedClasses.value = true;
    });
    if (!source || !out_size) return nullptr;
    try {
        return luau_compile(
            source, size,
            reinterpret_cast<lua_CompileOptions*>(options), out_size);
    } catch (...) {
        *out_size = 0;
        return nullptr;
    }
}

}

#endif
