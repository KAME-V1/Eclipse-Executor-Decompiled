#pragma once

#include "luau_runtime.h"

#include <cstdint>
#include <span>
#include <string>

namespace r744::luau {

inline constexpr uint64_t kYieldOffset = 0x23f9c28;
inline constexpr uint64_t kResumeOffset = 0x235c26c;
inline constexpr uint64_t kStatusOffset = 0x25f283c;
inline constexpr uint64_t kIsyieldableOffset = 0x23bf024;
inline constexpr uint64_t kNewthreadOffset = 0x2353b34;
inline constexpr uint64_t kExtraBCheckstackOffset = 0x23bfc58;
inline constexpr uint64_t kExtraBPushfstringOffset = 0x26dea68;
inline constexpr uint64_t kExtraBRaiseOffset = 0x31b8140;
inline constexpr uint64_t kNewuserdatataggedOffset = 0x23bdf34;
inline constexpr uint64_t kSetuserdatadtorOffset = 0x31b933c;

std::span<const BoundEntry> bound_extra_b_entries();

bool bind_bound_extra_b(uintptr_t base, const PrologueCheck& verify,
                        BoundApi& api, std::string& error);

bool bound_extra_b_ready(const BoundApi& api);

}
