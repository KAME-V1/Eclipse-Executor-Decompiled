#pragma once

#include "stubs.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace r744 {

inline constexpr char kRobloxBuildId[] =
    "30aaed76a78f97865af9cf76c7ef0c5005cdf440";
inline constexpr uint64_t kResumeOffset = 0x235c26c;
inline constexpr uint64_t kResumeBranchOffset = 0x54c5e0;
inline constexpr uint64_t kResumeSlotOffset =
    kResumeOffset + kResumeBranchOffset + 0x24;
inline constexpr uint64_t kDefaultContextOffset = 0x6c04398;
inline constexpr std::size_t kCoreEntryCount = 11;
inline constexpr std::size_t kNamedEntryCount = 103;
inline constexpr std::size_t kEngineApiResumeIndex = 3;
inline constexpr std::size_t kEngineApiLibraryIndex = 11;
inline constexpr std::size_t kEngineApiEngineIndex = 0x258 / 8;
inline constexpr std::size_t kEngineApiDestroyIndex = 0x2b0 / 8;

namespace update {

struct EngineLibraryEntry {
    const char* name;
    const char* member;
    Entry entry;
    uint64_t global_offset;
};

struct Profile {
    uint64_t version;
    const char* arch;
    const char* build_id;
    Entry core[kCoreEntryCount];
};

extern const NamedEntry place_callback_entries[2];
extern const NamedEntry teleport_handler_entries[2];
extern const NamedEntry engine_entries[15];
extern const NamedEntry chunk_entries[3];
extern const NamedEntry library_entries[53];
extern const NamedEntry session_object_entries[6];
extern const EngineLibraryEntry engine_library_entries[6];
extern const NamedEntry engine_member_entries[9];
extern const NamedEntry task_entries[7];
extern const Profile profile;

}

namespace binding {

struct Range {
    uint64_t begin = 0;
    uint64_t end = 0;
    bool readable = false;
    bool executable = false;
    bool writable = false;
};

struct BoundFunctions {
    void* core[kCoreEntryCount] = {};
    void* place_callbacks[2] = {};
    void* teleport_handlers[2] = {};
    void* engine[15] = {};
    void* chunk[3] = {};
    void* library[53] = {};
    void* session_objects[6] = {};
    void* engine_library[6] = {};
    void* engine_library_globals[6] = {};
    void* engine_members[9] = {};
    void* task[7] = {};

    void* lookup(std::string_view name) const;
};

struct HookReplacements {
    ResumeFn resume_shadowhook = nullptr;
    void* resume_direct = nullptr;
    DestroyFn destroy = nullptr;
    PlaceFn game_loaded = nullptr;
    PlaceFn leave_begin = nullptr;
    TeleportFn do_teleport = nullptr;
    TeleportSubmitFn submit_teleport = nullptr;
};

const Range* ranges(const Image& image, std::size_t& count);
void release_image(Image& image);
bool range_contains(const Image& image, uint64_t address, uint64_t size,
                    bool executable);
bool bind_all(const Image& image, BoundFunctions& bound, std::string& err);
const BoundFunctions* bound_functions();
const Image* bound_image();
void* bound_function(std::string_view name);
bool install_runtime_hooks(const Image& image, EngineApi& api,
                           const HookReplacements& replacements,
                           std::string& err);
bool remove_runtime_hooks();
bool patch_resume_slot(const Image& image, void* replacement,
                       std::string& err);
void clear_resume_slot();

}

}
