#include "session_prep.h"

#include <cstring>

namespace r744::session_prep {
namespace {

template <typename Fn>
Fn bound_field(const void* bound, std::size_t offset) {
    Fn fn = nullptr;
    std::memcpy(&fn, static_cast<const char*>(bound) + offset, sizeof(fn));
    return fn;
}

bool contains(const IdentityApi& api, void* address, std::size_t size) {
    return api.contains_writable &&
           api.contains_writable(address, size, api.contains_context);
}

void write_context(void* context, int identity, uint64_t capabilities) {
    *reinterpret_cast<int*>(static_cast<char*>(context) +
                            kCapabilityContextIdentityOffset) = identity;
    *reinterpret_cast<uint64_t*>(static_cast<char*>(context) +
                                 kCapabilityContextCapabilitiesOffset) = capabilities;
}

void write_extra_space(void* extra, int identity, uint64_t capabilities) {
    *reinterpret_cast<int*>(static_cast<char*>(extra) +
                            kExtraSpaceIdentityOffset) = identity;
    *reinterpret_cast<uint64_t*>(static_cast<char*>(extra) +
                                 kExtraSpaceCapabilitiesOffset) = capabilities;
}

IdentityResult failure(const char* error) {
    return {error, true};
}

}

IdentityApi identity_api_from_bound(const void* bound) {
    IdentityApi api;
    if (!bound) return api;
    api.can_set_identity =
        bound_field<bool (*)(State*, int)>(bound, kBoundCanSetIdentityOffset);
    api.capabilities =
        bound_field<uint64_t (*)(const int*)>(bound, kBoundCapabilitiesOffset);
    api.capability_holder =
        bound_field<void* (*)(State*)>(bound, kBoundCapabilityHolderOffset);
    api.thread_context_state =
        bound_field<void* (*)(void*)>(bound, kBoundThreadContextStateOffset);
    std::memcpy(&api.image_base,
                static_cast<const char*>(bound) + kBoundImageBaseOffset,
                sizeof(api.image_base));
    return api;
}

IdentityApi identity_api_from_luau(const luau::BoundApi& bound, uintptr_t image_base,
                                   bool (*can_set_identity)(State*, int)) {
    IdentityApi api;
    api.can_set_identity = can_set_identity;
    api.capabilities = bound.capabilities;
    api.capability_holder =
        reinterpret_cast<void* (*)(State*)>(bound.capabilityholder);
    api.thread_context_state =
        reinterpret_cast<void* (*)(void*)>(bound.threadcontextstate);
    api.image_base = image_base;
    return api;
}

void* extra_space(State* state) {
    if (!state) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<char*>(state) +
                                     kStateExtraSpaceOffset);
}

int thread_identity(State* state) {
    void* extra = extra_space(state);
    if (!extra) return 0;
    return *reinterpret_cast<int*>(static_cast<char*>(extra) +
                                  kExtraSpaceIdentityOffset);
}

uint64_t capabilities_for(const IdentityApi& api, int identity) {
    if (identity == kExecutorIdentity) return kExecutorCapabilities;
    if (!api.capabilities) return kCapabilityFloor;
    return api.capabilities(&identity) | kCapabilityFloor;
}

IdentityResult set_thread_identity(const IdentityApi& api, State* state, int identity) {
    if (identity < 0 || identity > kExecutorIdentity)
        return failure("identity is out of range");
    if (!state || !api.can_set_identity || !api.can_set_identity(state, 0))
        return failure("The current thread cannot set thread identity");
    void* extra = extra_space(state);
    if (!extra) return failure("the current thread has no ExtraSpace");
    if (!api.capabilities)
        return failure("the capability contract is unavailable");
    uint64_t capabilities = capabilities_for(api, identity);
    if (!api.capability_holder)
        return failure("the state capability context entry point is absent");
    void* context = api.capability_holder(state);
    if (!context) return failure("the capability context is unavailable");
    if (!contains(api, context, kCapabilityContextCheckedSize))
        return failure("the capability context is not writable");
    write_context(context, identity, capabilities);
    if (api.thread_context_state && api.image_base) {
        void* other = api.thread_context_state(
            reinterpret_cast<void*>(api.image_base + kDefaultContextGlobalOffset));
        if (other && other != context &&
            contains(api, other, kCapabilityContextCheckedSize))
            write_context(other, identity, capabilities);
    }
    write_extra_space(extra, identity, capabilities);
    return {};
}

bool force_thread_identity(const IdentityApi& api, State* state, int identity) {
    if (identity < 0 || identity > kExecutorIdentity) return false;
    void* extra = extra_space(state);
    if (!extra || !api.capability_holder) return false;
    void* context = api.capability_holder(state);
    if (!context) return false;
    if (identity != kExecutorIdentity && !api.capabilities) return false;
    uint64_t capabilities = capabilities_for(api, identity);
    write_context(context, identity, capabilities);
    write_extra_space(extra, identity, capabilities);
    return true;
}

void elevate_thread(const IdentityApi& api, State* state) {
    if (!state) return;
    if (!set_thread_identity(api, state, kExecutorIdentity).failed) return;
    void* extra = extra_space(state);
    if (!extra) return;
    if (!contains(api, extra, kExtraSpaceCheckedSizeA)) return;
    if (!contains(api, extra, kExtraSpaceCheckedSizeB)) return;
    *reinterpret_cast<uint64_t*>(static_cast<char*>(extra) +
                                 kExtraSpaceCapabilitiesOffset) =
        kExecutorCapabilities;
    *reinterpret_cast<int*>(static_cast<char*>(extra) +
                           kExtraSpaceIdentityOffset) = kExecutorIdentity;
}

void prepare_session_thread(const IdentityApi& api, State* state) {
    elevate_thread(api, state);
}

}
