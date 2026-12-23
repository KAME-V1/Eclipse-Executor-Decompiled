#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace r744 {
struct State;
}

namespace r744::luau {

inline constexpr int kRegistryIndex = -10000;
inline constexpr int kGlobalsIndex = -10002;
inline constexpr int kExecutorIdentity = 8;
inline constexpr uint8_t kBytecodeVersion = 100;
inline constexpr std::size_t kMaxChunkName = 8u << 20;
inline constexpr std::size_t kMaxQueueJobs = 256;

constexpr int upvalue_index(int i) { return kGlobalsIndex - i; }

enum Type : int {
    kTypeNone = -1,
    kTypeNil = 0,
    kTypeBoolean = 1,
    kTypeLightUserdata = 2,
    kTypeNumber = 3,
    kTypeVector = 4,
    kTypeString = 5,
    kTypeTable = 6,
    kTypeFunction = 7,
    kTypeUserdata = 8,
    kTypeThread = 9,
    kTypeBuffer = 10,
};

enum Status : int {
    kOk = 0,
    kYield = 1,
    kErrRun = 2,
    kErrSyntax = 3,
    kErrMem = 4,
    kErrErr = 5,
};

using CFunction = int (*)(State*);
using Continuation = int (*)(State*, int);
using Destructor = void (*)(State*, void*);

struct DebugInfo {
    const char* name = nullptr;
    const char* namewhat = nullptr;
    const char* what = nullptr;
    const char* source = nullptr;
    int currentline = -1;
    int linedefined = -1;
    unsigned char nups = 0;
    unsigned char ftransfer = 0;
    unsigned char ntransfer = 0;
    char short_src[60] = {};
    void* userdata = nullptr;
    void* proto = nullptr;
};

struct BoundApi {
    int (*gettop)(State*) = nullptr;
    void (*settop)(State*, int) = nullptr;
    void (*pushvalue)(State*, int) = nullptr;
    void (*remove)(State*, int) = nullptr;
    void (*insert)(State*, int) = nullptr;
    void (*replace)(State*, int) = nullptr;
    int (*checkstack)(State*, int) = nullptr;
    void (*xmove)(State*, State*, int) = nullptr;
    int (*type)(State*, int) = nullptr;
    const char* (*type_name)(State*, int) = nullptr;
    int (*equal)(State*, int, int) = nullptr;
    int (*rawequal)(State*, int, int) = nullptr;
    double (*tonumberx)(State*, int, int*) = nullptr;
    int (*tointegerx)(State*, int, int*) = nullptr;
    int (*toboolean)(State*, int) = nullptr;
    const char* (*tolstring)(State*, int, std::size_t*) = nullptr;
    void* (*touserdata)(State*, int) = nullptr;
    void (*pushnil)(State*) = nullptr;
    void (*pushnumber)(State*, double) = nullptr;
    void (*pushlstring)(State*, const char*, std::size_t) = nullptr;
    void (*pushstring)(State*, const char*) = nullptr;
    void (*pushcclosurek)(State*, CFunction, const char*, int, Continuation) = nullptr;
    void (*pushboolean)(State*, int) = nullptr;
    void (*pushlightuserdata)(State*, void*) = nullptr;
    void* (*newuserdata)(State*, std::size_t, int) = nullptr;
    void* (*newuserdatadtor)(State*, std::size_t, Destructor) = nullptr;
    int (*getfield)(State*, int, const char*) = nullptr;
    int (*rawget)(State*, int) = nullptr;
    int (*rawgeti)(State*, int, int) = nullptr;
    void (*createtable)(State*, int, int) = nullptr;
    void (*setreadonly)(State*, int, int) = nullptr;
    int (*getreadonly)(State*, int) = nullptr;
    int (*getmetatable)(State*, int) = nullptr;
    void (*getfenv)(State*, int) = nullptr;
    void (*setfield)(State*, int, const char*) = nullptr;
    void (*rawset)(State*, int) = nullptr;
    void (*rawseti)(State*, int, int) = nullptr;
    int (*setmetatable)(State*, int) = nullptr;
    int (*setfenv)(State*, int) = nullptr;
    int (*pcall)(State*, int, int, int) = nullptr;
    int (*pcallyieldable)(State*, int, int, int) = nullptr;
    int (*yield)(State*, int) = nullptr;
    int (*resume)(State*, State*, int) = nullptr;
    int (*status)(State*) = nullptr;
    int (*isyieldable)(State*) = nullptr;
    int (*raise)(State*) = nullptr;
    int (*next)(State*, int) = nullptr;
    int (*ref)(State*, int) = nullptr;
    int (*unref)(State*, int) = nullptr;
    int (*getinfo)(State*, int, const char*, DebugInfo*) = nullptr;
    const char* (*getupvalue)(State*, int, int) = nullptr;
    const char* (*setupvalue)(State*, int, int) = nullptr;
    State* (*newthread)(State*) = nullptr;

    int (*coreload)(State*, const char*, const char*, std::size_t, int) = nullptr;
    int (*rawrun)(State*, int, int) = nullptr;
    void* userthread_internal = nullptr;
    void* script_context_resume_internal = nullptr;
    void (*breakthread)(State*) = nullptr;
    void (*destroy)(State*) = nullptr;
    void* scriptcontextstate_internal = nullptr;
    void* chunkcontextfor_internal = nullptr;
    void* attachchunkcontext_internal = nullptr;
    uint64_t (*capabilities)(const int*) = nullptr;
    void* (*capabilityholder)(void*) = nullptr;
    void* (*threadcontext)(State*) = nullptr;
    void (*pushthread)(State*) = nullptr;
    int (*coroyield)(State*, int) = nullptr;
    int (*coroisyieldable)(State*) = nullptr;
    void (*newlclosure)(State*, int, void*, void*) = nullptr;
    void (*clonelclosure)(State*, int) = nullptr;
    void (*visitgc)(State*, void*, void (*)(void*, void*)) = nullptr;
    void (*objbarrier)(State*, void*, void*) = nullptr;
    void (*pushinstance)(State*, void*) = nullptr;
    void* (*instancecachekey)(State*, int) = nullptr;
    int (*instanceindex)(State*, int, const char*) = nullptr;
    int (*instancenewindex)(State*, int, const char*) = nullptr;
    void (*signalraise)(void*, void*) = nullptr;
    int64_t (*fpstarget)() = nullptr;
    int (*namecallatom)(State*) = nullptr;
    void* (*makethreadreference)(State*) = nullptr;
    void (*destroythreadreference)(void*) = nullptr;

    void* instance_new = nullptr;
    void* service_provider = nullptr;
    void* workspace = nullptr;
    void* push_singleton = nullptr;
    void* enum_opener = nullptr;
    void* instance_namecall = nullptr;
    void* signal_index = nullptr;
    void* enums_index = nullptr;
    void* enum_index = nullptr;
    void* enum_item_index = nullptr;
    void* vector2_index = nullptr;
    void* vector2_opener = nullptr;
    void* color3_index = nullptr;
    void* color3_opener = nullptr;
    void* propertyread = nullptr;
    void* propertywrite = nullptr;
    void* variantread = nullptr;
    void* objectshared = nullptr;
    void* weaklock = nullptr;
    void* sharedrelease = nullptr;
    void* proximitytrigger = nullptr;
    void* proximityend = nullptr;
    void* newinstanceuserdata = nullptr;
    void* variantstoreint32 = nullptr;
    void* threadcontextstate = nullptr;
    void* callframe = nullptr;
    uintptr_t image_base = 0;
    std::array<void*, 7> task_fn{};
    std::array<void*, 6> engine_library_fn{};
    std::array<void*, 11> profile_core{};
    void* on_game_loaded = nullptr;
    void* on_game_leave_begin = nullptr;
    void* do_teleport = nullptr;
    void* submit_teleport = nullptr;

    bool stack_ready() const;
    bool load_ready() const;
};

struct BoundEntry {
    const char* table;
    const char* name;
    uint64_t offset;
    uint8_t prologue[16];
};

std::span<const BoundEntry> bound_entries();

using PrologueCheck = std::function<bool(uintptr_t address, const BoundEntry&)>;

bool bind_bound_api(uintptr_t base, const PrologueCheck& verify, BoundApi& api,
                    std::string& error);

struct CompileOptions {
    int optimization_level = 1;
    int debug_level = 1;
    int type_info_level = 0;
    int coverage_level = 0;
    const char* vector_lib = nullptr;
    const char* vector_ctor = nullptr;
    const char* vector_type = nullptr;
    int vector_precision = 0;
    const char* const* mutable_globals = nullptr;
    const char* const* userdata_types = nullptr;
    const char* const* libraries_with_known_members = nullptr;
    void* library_member_type_cb = nullptr;
    void* library_member_constant_cb = nullptr;
    const char* const* disabled_builtins = nullptr;
};

using CompileFn = char* (*)(const char* source, std::size_t size,
                            CompileOptions* options, std::size_t* out_size);

struct CompileResult {
    std::string bytecode;
    std::string error;
    bool ok() const { return error.empty() && !bytecode.empty(); }
};

class Compiler {
public:
    void set_compile_fn(CompileFn fn) { fn_ = fn; }
    bool ready() const { return fn_ != nullptr; }
    CompileResult compile(std::string_view source, int optimization_level = 1);
    void clear_cache();

private:
    CompileFn fn_ = nullptr;
    std::mutex mutex_;
    std::unordered_map<std::string, std::string> cache_;
    std::size_t cache_bytes_ = 0;
};

bool looks_like_bytecode(std::string_view data);
std::string bytecode_error(std::string_view bytecode);

struct Job {
    uint64_t ticket = 0;
    std::string source;
    std::string chunkname = "=Eclipse";
};

struct JobResult {
    uint64_t ticket = 0;
    bool ok = false;
    bool yielded = false;
    std::string error;
};

struct RuntimeHooks {
    std::function<bool(State*)> install_environment;
    std::function<bool(State*, std::string&)> push_environment;
    std::function<void(const JobResult&)> publish;
    std::function<bool(State*)> is_foreign_thread;
};

class Runtime {
public:
    Runtime(BoundApi& api, Compiler& compiler) : api_(api), compiler_(compiler) {}

    void set_hooks(RuntimeHooks hooks) { hooks_ = std::move(hooks); }
    BoundApi& api() { return api_; }
    Compiler& compiler() { return compiler_; }

    bool submit(std::string_view source, uint64_t& ticket, std::string& error);
    std::size_t queued() const;
    void clear_queue();

    bool prepare_session(State* L, std::string& error);
    bool session_prepared() const { return prepared_.load(); }
    State* session_state() const { return session_state_.load(); }
    void reset_session();

    int drain(State* L, unsigned budget_ms = 8);
    int own_tick_step(State* L, unsigned budget_ms);
    JobResult run_job(State* L, const Job& job);

    bool load_source(State* L, std::string_view source, std::string_view chunkname,
                     int env_index, std::string& error);
    bool load_bytecode(State* L, std::string_view bytecode,
                       std::string_view chunkname, int env_index, std::string& error);
    CompileResult dump_bytecode(std::string_view source, int optimization_level = 1);

    void set_thread_identity(State* L, int identity);
    int thread_identity(State* L) const;
    void elevate_thread(State* L) { set_thread_identity(L, kExecutorIdentity); }
    bool owns_thread(State* L) const;

    void park_waiter(State* thread, uint64_t ticket,
                     std::chrono::steady_clock::time_point wake, int ref = -1);
    std::size_t waiter_count() const {
        std::lock_guard lock(mutex_);
        return waiters_.size();
    }

private:
    struct Waiter {
        State* thread;
        uint64_t ticket;
        std::chrono::steady_clock::time_point wake;
        int ref = -1;
    };
    int resume_waiters(State* L, std::chrono::steady_clock::time_point deadline);
    std::string stack_error(State* L) const;

    BoundApi& api_;
    Compiler& compiler_;
    RuntimeHooks hooks_;
    mutable std::mutex mutex_;
    std::deque<Job> queue_;
    uint64_t next_ticket_ = 1;
    bool accepting_ = true;
    std::atomic<bool> prepared_{false};
    std::atomic<State*> session_state_{nullptr};
    std::vector<Waiter> waiters_;
};

}
