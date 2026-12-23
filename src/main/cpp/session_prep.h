#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace r744::session_prep {

inline constexpr int kExecutorIdentity = 8;
inline constexpr uint64_t kExecutorCapabilities = ~uint64_t{0};
inline constexpr uint64_t kCapabilityFloor = ~uint64_t{0xff};

inline constexpr std::size_t kStateExtraSpaceOffset = 0x60;
inline constexpr std::size_t kExtraSpaceCapabilitiesOffset = 0x40;
inline constexpr std::size_t kExtraSpaceIdentityOffset = 0x78;
inline constexpr std::size_t kCapabilityContextIdentityOffset = 0x00;
inline constexpr std::size_t kCapabilityContextCapabilitiesOffset = 0x28;
inline constexpr std::size_t kCapabilityContextCheckedSize = 0x38;
inline constexpr std::size_t kExtraSpaceCheckedSizeA = 0x48;
inline constexpr std::size_t kExtraSpaceCheckedSizeB = 0xb8;

inline constexpr std::size_t kBoundCapabilitiesOffset = 0x1a0;
inline constexpr std::size_t kBoundThreadContextStateOffset = 0x1c0;
inline constexpr std::size_t kBoundCapabilityHolderOffset = 0x1c8;
inline constexpr std::size_t kBoundCanSetIdentityOffset = 0x2e0;
inline constexpr std::size_t kBoundImageBaseOffset = 0x458;
inline constexpr uintptr_t kDefaultContextGlobalOffset = 0x6b2f2c8;

inline constexpr uint64_t kCapabilitiesLibrobloxOffset = 0x20d20dc;
inline constexpr uint64_t kCapabilityHolderLibrobloxOffset = 0x235d3ac;
inline constexpr uint64_t kThreadContextStateLibrobloxOffset = 0x2363880;

struct IdentityApi {
    bool (*can_set_identity)(State* state, int index) = nullptr;
    uint64_t (*capabilities)(const int* identity) = nullptr;
    void* (*capability_holder)(State* state) = nullptr;
    void* (*thread_context_state)(void* context) = nullptr;
    uintptr_t image_base = 0;
    bool (*contains_writable)(void* address, std::size_t size, void* context) = nullptr;
    void* contains_context = nullptr;
};

struct IdentityResult {
    std::string error;
    bool failed = false;
};

IdentityApi identity_api_from_bound(const void* bound);
IdentityApi identity_api_from_luau(const luau::BoundApi& api, uintptr_t image_base,
                                   bool (*can_set_identity)(State*, int));

void* extra_space(State* state);
int thread_identity(State* state);
uint64_t capabilities_for(const IdentityApi& api, int identity);

IdentityResult set_thread_identity(const IdentityApi& api, State* state, int identity);
bool force_thread_identity(const IdentityApi& api, State* state, int identity);
void elevate_thread(const IdentityApi& api, State* state);
void prepare_session_thread(const IdentityApi& api, State* state);

}
