#pragma once

#include "luau_runtime.h"

#include <cstdint>
#include <string>

namespace r744::luau {

inline constexpr uint64_t kUnrefOffset = 0x246ecac;
inline constexpr int kNoRef = -1;
inline constexpr int kRefNil = 0;

const BoundEntry& unref_entry();

bool bind_unref(uintptr_t base, const PrologueCheck& verify, BoundApi& api,
                std::string& error);

bool unref_ready(const BoundApi& api);

}
