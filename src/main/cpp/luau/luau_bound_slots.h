#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace r744::luau {

inline constexpr std::size_t kBoundSlotCount = 140;
inline constexpr std::size_t kBoundSize = 0x460;

inline constexpr std::size_t kBoundCoreIndex = 0;
inline constexpr std::size_t kBoundCoreCount = 11;
inline constexpr std::size_t kBoundCoreOffset = 0x000;

inline constexpr std::size_t kBoundLibraryIndex = 11;
inline constexpr std::size_t kBoundLibraryCount = 64;
inline constexpr std::size_t kBoundLibraryOffset = 0x058;

inline constexpr std::size_t kBoundEngineIndex = 75;
inline constexpr std::size_t kBoundEngineCount = 15;
inline constexpr std::size_t kBoundEngineOffset = 0x258;

inline constexpr std::size_t kBoundExtendedIndex = 90;
inline constexpr std::size_t kBoundExtendedCount = 49;
inline constexpr std::size_t kBoundExtendedOffset = 0x2d0;

inline constexpr std::size_t kBoundDefaultContextIndex = 139;
inline constexpr std::size_t kBoundDefaultContextOffset = 0x458;

inline constexpr int kNoBoundSlot = -1;

struct ExtendedBoundSlot {
    const char* name;
    int bound_index;
    std::size_t bound_offset;
    uint64_t offset;
    uint8_t prologue[16];
    bool local_wrapper;
};

std::span<const ExtendedBoundSlot> extended_bound_slots();

bool bind_extended_bound_slots(uintptr_t base, const PrologueCheck& verify,
                               BoundApi& api, std::string& error);

bool extended_bound_slots_ready(const BoundApi& api);

}
