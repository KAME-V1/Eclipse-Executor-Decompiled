#pragma once

#include "luau_runtime.h"

#include <cstdint>
#include <string>

namespace r744::luau {

inline constexpr uint64_t kPushlstringOffset = 0x2276b88;
inline constexpr uint64_t kPushstringOffset = 0x2277fb4;
inline constexpr uint64_t kNewlstrOffset = 0x227595c;

const BoundEntry& pushlstring_entry();
const BoundEntry& pushstring_entry();

bool bind_pushlstring(uintptr_t base, const PrologueCheck& verify,
                      BoundApi& api, std::string& error);

bool pushlstring_ready(const BoundApi& api);

}
