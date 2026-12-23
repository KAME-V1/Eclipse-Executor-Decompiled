#pragma once

#include "luau_runtime.h"

#include <cstdint>
#include <span>
#include <string>

namespace r744::luau {

inline constexpr uint64_t kRemoveOffset = 0x2276f64;
inline constexpr uint64_t kInsertOffset = 0x23f4b6c;
inline constexpr uint64_t kReplaceOffset = 0x2354250;
inline constexpr uint64_t kTypeNameOffset = 0x31b81d0;
inline constexpr uint64_t kToIntegerXOffset = 0x235c654;
inline constexpr uint64_t kToBooleanOffset = 0x235dbdc;
inline constexpr uint64_t kToUserdataOffset = 0x23bf3b8;

std::span<const BoundEntry> bound_extra_a_entries();

bool bind_bound_extra_a(uintptr_t base, const PrologueCheck& verify,
                        BoundApi& api, std::string& error);

bool bound_extra_a_ready(const BoundApi& api);

}
