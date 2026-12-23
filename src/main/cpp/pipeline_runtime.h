#pragma once

#include "luau_runtime.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace r744::pipeline {

inline constexpr std::size_t kMaxWorkQueue = 512;
inline constexpr std::size_t kMaxCompletions = 512;
inline constexpr std::size_t kMaxWaiters = 1024;
inline constexpr std::size_t kMaxHeaps = 256;
inline constexpr std::size_t kMaxLoadedModules = 4096;
inline constexpr std::size_t kMaxBytecodeSize = 64u << 20;
inline constexpr std::size_t kMaxChunkSize = 16u << 20;
inline constexpr uint8_t kMinBytecodeVersion = 3;
inline constexpr uint8_t kLegacyBytecodeVersion = 6;
inline constexpr unsigned kDefaultWorkers = 4;
inline constexpr unsigned kMaxWorkers = 16;
inline constexpr int kMaxDispatchDepth = 64;

enum class WorkKind {
    Compile,
    Http,
    FileRead,
    FileWrite,
    FileAppend,
    UiDialog,
    MessageBox,
    SourceChunk,
    Custom,
};

const char* to_string(WorkKind kind);

enum class CompletionMode {
    ResumeCoroutine,
    PublishOnly,
    Drop,
};

struct WorkRequest {
    uint64_t id = 0;
    WorkKind kind = WorkKind::Custom;
    std::string text;
    std::string secondary;
    std::vector<std::pair<std::string, std::string>> headers;
    int flags = 0;
    int timeout_ms = 0;
    std::function<std::string(const std::atomic<bool>&, std::string&)> run;
};

struct WorkResult {
    uint64_t id = 0;
    WorkKind kind = WorkKind::Custom;
    bool ok = false;
    bool cancelled = false;
    int status = 0;
    std::string body;
    std::string error;
    std::vector<std::string> items;
};

using WorkHandler =
    std::function<WorkResult(const WorkRequest&, const std::atomic<bool>&)>;
using CompletionSink = std::function<void(WorkResult)>;

class WorkPool {
public:
    WorkPool() = default;
    ~WorkPool();
    WorkPool(const WorkPool&) = delete;
    WorkPool& operator=(const WorkPool&) = delete;

    bool start(std::string& error, unsigned workers = kDefaultWorkers);
    void stop();
    bool running() const;
    unsigned worker_count() const;

    void set_handler(WorkKind kind, WorkHandler handler);
    void set_callbacks(CompletionSink sink);

    bool submit(WorkRequest request, std::string& error);
    bool cancel(uint64_t id);
    std::size_t queued() const;
    std::size_t active() const;

    std::vector<WorkResult> take_completions(std::size_t limit = 0);
    std::size_t completion_count() const;
    bool wait_idle(std::chrono::milliseconds timeout) const;

private:
    struct Queued {
        WorkRequest request;
        std::shared_ptr<std::atomic<bool>> cancel_flag;
    };

    void worker_loop();
    WorkResult execute(const Queued& queued);

    mutable std::mutex mutex_;
    mutable std::condition_variable wake_;
    mutable std::condition_variable idle_;
    std::vector<std::thread> workers_;
    std::deque<Queued> queue_;
    std::deque<WorkResult> completions_;
    std::unordered_map<uint64_t, std::shared_ptr<std::atomic<bool>>> inflight_;
    std::unordered_map<int, WorkHandler> handlers_;
    CompletionSink sink_;
    bool accepting_ = false;
    bool stopping_ = false;
    bool stop_in_progress_ = false;
    std::size_t active_ = 0;
};

WorkPool& work_pool();

struct Waiter {
    uint64_t id = 0;
    State* thread = nullptr;
    int thread_ref = -1;
    uint64_t heap = 0;
    WorkKind kind = WorkKind::Custom;
    CompletionMode mode = CompletionMode::ResumeCoroutine;
    uint64_t generation = 0;
    std::chrono::steady_clock::time_point deadline{};
    bool has_deadline = false;
};

struct Resume {
    Waiter waiter;
    WorkResult result;
};

class AsyncWaiters {
public:
    bool park(Waiter waiter, std::string& error);
    std::optional<Resume> complete(WorkResult result);
    std::vector<Resume> expire(std::chrono::steady_clock::time_point now);
    bool cancel(uint64_t id);
    std::size_t forget_thread(State* thread);
    std::size_t forget_heap(uint64_t heap);
    void reset_session();
    uint64_t generation() const;
    std::size_t size() const;
    bool contains(uint64_t id) const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, Waiter> waiters_;
    uint64_t generation_ = 1;
};

AsyncWaiters& async_waiters();

uint64_t next_work_id();

bool begin_async(State* thread, int thread_ref, uint64_t heap,
                 WorkRequest request, CompletionMode mode,
                 std::string& error, uint64_t* out_id = nullptr);
std::vector<Resume> drain_completions(std::size_t limit = 0);

struct HeapRecord {
    uint64_t id = 0;
    State* main_thread = nullptr;
    uint64_t parent = 0;
    bool actor = false;
    bool foreign = false;
    uint64_t generation = 0;
};

class ScriptingHeaps {
public:
    uint64_t intern(State* main_thread, uint64_t parent = 0,
                    bool actor = false, bool foreign = false);
    std::optional<HeapRecord> find(uint64_t id) const;
    std::optional<HeapRecord> find_by_thread(State* thread) const;
    bool forget(uint64_t id);
    bool forget_thread(State* thread);
    std::vector<uint64_t> ancestry(uint64_t id) const;
    State* main_thread(uint64_t id) const;
    std::size_t size() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, HeapRecord> heaps_;
    std::unordered_map<State*, uint64_t> by_thread_;
    uint64_t next_id_ = 1;
};

ScriptingHeaps& scripting_heaps();
uint64_t scripting_heap(State* main_thread, uint64_t parent = 0);
bool forget_scripting_heap(uint64_t heap);
std::vector<uint64_t> vm_ancestry(uint64_t heap);

struct LoadedModule {
    uint64_t heap = 0;
    std::string key;
    std::string name;
    uintptr_t instance = 0;
    int value_ref = -1;
};

class LoadedModules {
public:
    bool record(LoadedModule module);
    std::vector<LoadedModule> query(uint64_t heap) const;
    std::optional<LoadedModule> find(uint64_t heap,
                                     std::string_view key) const;
    std::size_t forget_heap(uint64_t heap);
    std::size_t size() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::vector<LoadedModule> modules_;
};

LoadedModules& loaded_modules();
std::vector<LoadedModule> query_loaded_modules(uint64_t heap);
std::size_t forget_loaded_modules(uint64_t heap);

enum class ScriptKind {
    Source,
    Bytecode,
    LegacyBytecode,
    Container,
    Empty,
    Invalid,
};

const char* to_string(ScriptKind kind);

struct ScriptBytes {
    ScriptKind kind = ScriptKind::Empty;
    uint8_t version = 0;
    std::string bytecode;
    std::string source;
    std::string error;
    bool ok() const { return error.empty() && kind != ScriptKind::Invalid; }
};

ScriptKind classify_script(std::string_view data);
bool validate_bytecode_input(std::string_view data, std::string& error);
bool decode_script_container(std::string_view data, std::string& bytecode,
                             std::string& error);
bool export_legacy_bytecode(std::string_view data, std::string& bytecode,
                            std::string& error);
ScriptBytes read_script_bytes(std::string_view data);
std::string encode_script_container(std::string_view bytecode);

std::string strip_position(std::string_view message);
std::string chunk_name_for(std::string_view name);

struct Value {
    int type = luau::kTypeNil;
    bool boolean = false;
    double number = 0;
    std::string text;
    int ref = -1;
};

std::string describe_value(const Value& value);
std::string describe_values(const std::vector<Value>& values);
int push_value(luau::BoundApi& api, State* L, const Value& value);
int push_value_array(luau::BoundApi& api, State* L,
                     const std::vector<Value>& values);
bool fill_array(luau::BoundApi& api, State* L, int table_index,
                const std::vector<Value>& values);

int push_work_result(luau::BoundApi& api, State* L, const WorkResult& result);
int push_file_done(luau::BoundApi& api, State* L, const WorkResult& result);
int push_file_bytes(luau::BoundApi& api, State* L, const WorkResult& result);
int push_file_chunk(luau::BoundApi& api, State* L, const WorkResult& result);
int push_source_chunk(luau::BoundApi& api, State* L,
                      const WorkResult& result);
int push_ui_completion(luau::BoundApi& api, State* L,
                       const WorkResult& result);

struct ClassFlags {
    bool blacklisted = false;
    bool has_blocked_members = false;
    bool is_datamodel = false;
};

enum class LookupRoute {
    Direct,
    Guarded,
    Blocked,
    Redirect,
};

struct LookupDecision {
    LookupRoute route = LookupRoute::Direct;
    bool pre_filter = false;
    bool post_filter = false;
    std::string error;
};

LookupDecision route_lookup(const ClassFlags& flags, std::string_view member,
                            bool writing, bool executor_caller);
bool member_blocked(std::string_view class_name, std::string_view member);
bool class_blacklisted(std::string_view class_name);

class HiddenNatives {
public:
    bool register_native(luau::CFunction fn);
    bool contains(luau::CFunction fn) const;
    std::size_t size() const;
    void clear();

private:
    mutable std::mutex mutex_;
    std::unordered_set<uintptr_t> natives_;
};

HiddenNatives& hidden_natives();
bool register_hidden_native(luau::CFunction fn);
bool untrusted_caller(bool executor_thread, bool tainted_thread,
                      int identity);

struct ChunkContext {
    uint64_t heap = 0;
    uint64_t context = 0;
    bool executor = false;
};

class ChunkContexts {
public:
    void set(uint64_t heap, uint64_t context, bool executor);
    ChunkContext effective(uint64_t heap, uint64_t fallback) const;
    void forget(uint64_t heap);
    void clear();

private:
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, ChunkContext> contexts_;
};

ChunkContexts& chunk_contexts();

class DispatchGuard {
public:
    explicit DispatchGuard(int limit = kMaxDispatchDepth);
    ~DispatchGuard();
    DispatchGuard(const DispatchGuard&) = delete;
    DispatchGuard& operator=(const DispatchGuard&) = delete;
    bool entered() const { return entered_; }
    static int depth();

private:
    bool entered_ = false;
};

bool call_dispatch_protected(const std::function<bool(std::string&)>& call,
                             std::string& error);

struct PipelineStatus {
    bool pool_running = false;
    unsigned workers = 0;
    std::size_t queued = 0;
    std::size_t active = 0;
    std::size_t completions = 0;
    std::size_t waiters = 0;
    std::size_t heaps = 0;
    std::size_t loaded_modules = 0;
    uint64_t generation = 0;
};

PipelineStatus status();
void reset_session();

}
