#include "pipeline_runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_set>

namespace r744::pipeline {
namespace {

bool fail(std::string& error, const char* message) {
    error = message;
    return false;
}

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return out;
}

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           text.compare(0, prefix.size(), prefix) == 0;
}

constexpr char kContainerMagic[] = "ECLP";
constexpr std::size_t kContainerHeader = 12;

uint32_t read_u32(std::string_view data, std::size_t at) {
    uint32_t value = 0;
    std::memcpy(&value, data.data() + at, sizeof(value));
    return value;
}

void append_u32(std::string& out, uint32_t value) {
    char bytes[sizeof(value)];
    std::memcpy(bytes, &value, sizeof(value));
    out.append(bytes, sizeof(bytes));
}

uint32_t checksum(std::string_view data) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : data) {
        hash ^= c;
        hash *= 16777619u;
    }
    return hash;
}

bool bytecode_version_ok(uint8_t version) {
    return version >= kMinBytecodeVersion &&
           version <= luau::kBytecodeVersion;
}

bool looks_like_source(std::string_view data) {
    std::size_t checked = std::min<std::size_t>(data.size(), 4096);
    for (std::size_t i = 0; i < checked; ++i) {
        unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) return false;
        if (c < 0x09 || (c > 0x0d && c < 0x20) || c == 0x7f) return false;
    }
    return true;
}

int push_string(luau::BoundApi& api, State* L, std::string_view text) {
    if (!api.pushlstring) return 0;
    api.pushlstring(L, text.data(), text.size());
    return 1;
}

int push_error(luau::BoundApi& api, State* L, const WorkResult& result) {
    std::string message = result.error.empty()
                              ? std::string(to_string(result.kind)) + " failed"
                              : result.error;
    return push_string(api, L, message);
}

bool api_ready(luau::BoundApi& api, State* L) {
    return L && api.pushlstring && api.pushnil && api.pushboolean &&
           api.pushnumber;
}

thread_local int dispatch_depth_value = 0;

const std::unordered_set<std::string>& blacklisted_classes() {
    static const std::unordered_set<std::string> classes = {
        "coregui", "corescripts", "robloxsecurity", "playerscripts",
    };
    return classes;
}

const std::unordered_set<std::string>& blocked_members() {
    static const std::unordered_set<std::string> members = {
        "httpget", "httpgetasync", "httppost", "httppostasync",
        "getservice", "loadstring", "require", "openscript",
        "robloxlocked", "archivable",
    };
    return members;
}

}

const char* to_string(WorkKind kind) {
    switch (kind) {
        case WorkKind::Compile: return "compile";
        case WorkKind::Http: return "http";
        case WorkKind::FileRead: return "file_read";
        case WorkKind::FileWrite: return "file_write";
        case WorkKind::FileAppend: return "file_append";
        case WorkKind::UiDialog: return "ui_dialog";
        case WorkKind::MessageBox: return "messagebox";
        case WorkKind::SourceChunk: return "source_chunk";
        case WorkKind::Custom: return "custom";
    }
    return "custom";
}

const char* to_string(ScriptKind kind) {
    switch (kind) {
        case ScriptKind::Source: return "source";
        case ScriptKind::Bytecode: return "bytecode";
        case ScriptKind::LegacyBytecode: return "legacy_bytecode";
        case ScriptKind::Container: return "container";
        case ScriptKind::Empty: return "empty";
        case ScriptKind::Invalid: return "invalid";
    }
    return "invalid";
}

WorkPool::~WorkPool() { stop(); }

bool WorkPool::start(std::string& error, unsigned workers) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (accepting_) {
            error.clear();
            return true;
        }
        if (stopping_) return fail(error, "work pool is stopping");
        workers = std::clamp(workers, 1u, kMaxWorkers);
        accepting_ = true;
    }
    try {
        for (unsigned i = 0; i < workers; ++i) {
            std::thread worker([this] { worker_loop(); });
            std::lock_guard<std::mutex> lock(mutex_);
            workers_.push_back(std::move(worker));
        }
    } catch (...) {
        stop();
        return fail(error, "work pool could not start workers");
    }
    error.clear();
    return true;
}

void WorkPool::stop() {
    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_in_progress_) return;
        if (!accepting_ && workers_.empty()) return;
        stop_in_progress_ = true;
        accepting_ = false;
        stopping_ = true;
        for (auto& entry : inflight_) entry.second->store(true);
        queue_.clear();
        workers.swap(workers_);
    }
    wake_.notify_all();
    for (auto& worker : workers) {
        if (!worker.joinable()) continue;
        if (worker.get_id() == std::this_thread::get_id())
            worker.detach();
        else
            worker.join();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    inflight_.clear();
    active_ = 0;
    stopping_ = false;
    stop_in_progress_ = false;
    idle_.notify_all();
}

bool WorkPool::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return accepting_;
}

unsigned WorkPool::worker_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<unsigned>(workers_.size());
}

void WorkPool::set_handler(WorkKind kind, WorkHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (handler)
        handlers_[static_cast<int>(kind)] = std::move(handler);
    else
        handlers_.erase(static_cast<int>(kind));
}

void WorkPool::set_callbacks(CompletionSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
}

bool WorkPool::submit(WorkRequest request, std::string& error) {
    if (request.id == 0) request.id = next_work_id();
    auto flag = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!accepting_) return fail(error, "work pool is not running");
        if (queue_.size() >= kMaxWorkQueue)
            return fail(error, "work queue limit reached");
        if (inflight_.count(request.id))
            return fail(error, "work id is already in flight");
        inflight_.emplace(request.id, flag);
        queue_.push_back(Queued{std::move(request), flag});
    }
    wake_.notify_one();
    error.clear();
    return true;
}

bool WorkPool::cancel(uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = inflight_.find(id);
    if (found == inflight_.end()) return false;
    found->second->store(true);
    auto queued = std::find_if(queue_.begin(), queue_.end(),
                               [id](const Queued& q) {
                                   return q.request.id == id;
                               });
    if (queued != queue_.end()) {
        WorkResult result;
        result.id = id;
        result.kind = queued->request.kind;
        result.cancelled = true;
        result.error = "cancelled";
        queue_.erase(queued);
        inflight_.erase(found);
        if (completions_.size() < kMaxCompletions)
            completions_.push_back(std::move(result));
        idle_.notify_all();
    }
    return true;
}

std::size_t WorkPool::queued() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

std::size_t WorkPool::active() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_;
}

std::vector<WorkResult> WorkPool::take_completions(std::size_t limit) {
    std::vector<WorkResult> out;
    CompletionSink sink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::size_t count = limit == 0
                                ? completions_.size()
                                : std::min(limit, completions_.size());
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.push_back(std::move(completions_.front()));
            completions_.pop_front();
        }
        sink = sink_;
    }
    if (sink)
        for (const auto& result : out) sink(result);
    return out;
}

std::size_t WorkPool::completion_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return completions_.size();
}

bool WorkPool::wait_idle(std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] {
        return queue_.empty() && active_ == 0;
    });
}

WorkResult WorkPool::execute(const Queued& queued) {
    const WorkRequest& request = queued.request;
    WorkResult result;
    result.id = request.id;
    result.kind = request.kind;
    if (queued.cancel_flag->load()) {
        result.cancelled = true;
        result.error = "cancelled";
        return result;
    }
    WorkHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = handlers_.find(static_cast<int>(request.kind));
        if (found != handlers_.end()) handler = found->second;
    }
    try {
        if (request.run) {
            std::string error;
            result.body = request.run(*queued.cancel_flag, error);
            result.error = std::move(error);
            result.ok = result.error.empty();
        } else if (handler) {
            result = handler(request, *queued.cancel_flag);
            result.id = request.id;
            result.kind = request.kind;
        } else {
            result.error = std::string("no handler for ") +
                           to_string(request.kind) + " work";
        }
    } catch (const std::exception& e) {
        result.ok = false;
        result.error = e.what();
    } catch (...) {
        result.ok = false;
        result.error = "work handler failed";
    }
    if (queued.cancel_flag->load() && !result.ok) {
        result.cancelled = true;
        if (result.error.empty()) result.error = "cancelled";
    }
    return result;
}

void WorkPool::worker_loop() {
    for (;;) {
        Queued queued;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            queued = std::move(queue_.front());
            queue_.pop_front();
            ++active_;
        }
        WorkResult result = execute(queued);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            --active_;
            inflight_.erase(queued.request.id);
            if (completions_.size() >= kMaxCompletions)
                completions_.pop_front();
            completions_.push_back(std::move(result));
            idle_.notify_all();
        }
    }
}

WorkPool& work_pool() {
    static WorkPool pool;
    return pool;
}

uint64_t next_work_id() {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1);
}

bool AsyncWaiters::park(Waiter waiter, std::string& error) {
    if (waiter.id == 0) return fail(error, "async waiter id is required");
    if (!waiter.thread && waiter.thread_ref < 0 &&
        waiter.mode == CompletionMode::ResumeCoroutine)
        return fail(error, "async waiter thread is required");
    std::lock_guard<std::mutex> lock(mutex_);
    if (waiters_.size() >= kMaxWaiters)
        return fail(error, "async waiter limit reached");
    if (waiters_.count(waiter.id))
        return fail(error, "async waiter already parked");
    waiter.generation = generation_;
    waiters_.emplace(waiter.id, waiter);
    error.clear();
    return true;
}

std::optional<Resume> AsyncWaiters::complete(WorkResult result) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = waiters_.find(result.id);
    if (found == waiters_.end()) return std::nullopt;
    Resume resume;
    resume.waiter = found->second;
    waiters_.erase(found);
    if (resume.waiter.generation != generation_ ||
        resume.waiter.mode == CompletionMode::Drop)
        return std::nullopt;
    resume.result = std::move(result);
    return resume;
}

std::vector<Resume> AsyncWaiters::expire(
    std::chrono::steady_clock::time_point now) {
    std::vector<Resume> out;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = waiters_.begin(); it != waiters_.end();) {
        if (it->second.has_deadline && it->second.deadline <= now) {
            Resume resume;
            resume.waiter = it->second;
            resume.result.id = it->first;
            resume.result.kind = it->second.kind;
            resume.result.error = "async work timed out";
            out.push_back(std::move(resume));
            it = waiters_.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

bool AsyncWaiters::cancel(uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiters_.erase(id) != 0;
}

std::size_t AsyncWaiters::forget_thread(State* thread) {
    if (!thread) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t removed = 0;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
        if (it->second.thread == thread) {
            it = waiters_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

std::size_t AsyncWaiters::forget_heap(uint64_t heap) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t removed = 0;
    for (auto it = waiters_.begin(); it != waiters_.end();) {
        if (it->second.heap == heap) {
            it = waiters_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

void AsyncWaiters::reset_session() {
    std::lock_guard<std::mutex> lock(mutex_);
    waiters_.clear();
    ++generation_;
}

uint64_t AsyncWaiters::generation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return generation_;
}

std::size_t AsyncWaiters::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiters_.size();
}

bool AsyncWaiters::contains(uint64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiters_.count(id) != 0;
}

AsyncWaiters& async_waiters() {
    static AsyncWaiters waiters;
    return waiters;
}

bool begin_async(State* thread, int thread_ref, uint64_t heap,
                 WorkRequest request, CompletionMode mode,
                 std::string& error, uint64_t* out_id) {
    if (request.id == 0) request.id = next_work_id();
    Waiter waiter;
    waiter.id = request.id;
    waiter.thread = thread;
    waiter.thread_ref = thread_ref;
    waiter.heap = heap;
    waiter.kind = request.kind;
    waiter.mode = mode;
    if (request.timeout_ms > 0) {
        waiter.has_deadline = true;
        waiter.deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(request.timeout_ms);
    }
    if (!async_waiters().park(waiter, error)) return false;
    uint64_t id = request.id;
    if (!work_pool().submit(std::move(request), error)) {
        async_waiters().cancel(id);
        return false;
    }
    if (out_id) *out_id = id;
    error.clear();
    return true;
}

std::vector<Resume> drain_completions(std::size_t limit) {
    std::vector<Resume> out;
    for (auto& result : work_pool().take_completions(limit)) {
        if (auto resume = async_waiters().complete(std::move(result)))
            out.push_back(std::move(*resume));
    }
    auto expired = async_waiters().expire(std::chrono::steady_clock::now());
    for (auto& resume : expired) {
        work_pool().cancel(resume.waiter.id);
        out.push_back(std::move(resume));
    }
    return out;
}

uint64_t ScriptingHeaps::intern(State* main_thread, uint64_t parent,
                                bool actor, bool foreign) {
    if (!main_thread) return 0;
    std::lock_guard<std::mutex> lock(mutex_);
    auto existing = by_thread_.find(main_thread);
    if (existing != by_thread_.end()) return existing->second;
    if (heaps_.size() >= kMaxHeaps) return 0;
    HeapRecord record;
    record.id = next_id_++;
    record.main_thread = main_thread;
    record.parent = parent;
    record.actor = actor;
    record.foreign = foreign;
    record.generation = async_waiters().generation();
    heaps_.emplace(record.id, record);
    by_thread_.emplace(main_thread, record.id);
    return record.id;
}

std::optional<HeapRecord> ScriptingHeaps::find(uint64_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = heaps_.find(id);
    if (found == heaps_.end()) return std::nullopt;
    return found->second;
}

std::optional<HeapRecord> ScriptingHeaps::find_by_thread(
    State* thread) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = by_thread_.find(thread);
    if (found == by_thread_.end()) return std::nullopt;
    auto heap = heaps_.find(found->second);
    if (heap == heaps_.end()) return std::nullopt;
    return heap->second;
}

bool ScriptingHeaps::forget(uint64_t id) {
    HeapRecord record;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = heaps_.find(id);
        if (found == heaps_.end()) return false;
        record = found->second;
        heaps_.erase(found);
        by_thread_.erase(record.main_thread);
    }
    async_waiters().forget_heap(id);
    loaded_modules().forget_heap(id);
    chunk_contexts().forget(id);
    return true;
}

bool ScriptingHeaps::forget_thread(State* thread) {
    auto record = find_by_thread(thread);
    if (!record) return false;
    return forget(record->id);
}

std::vector<uint64_t> ScriptingHeaps::ancestry(uint64_t id) const {
    std::vector<uint64_t> out;
    std::unordered_set<uint64_t> seen;
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t current = id;
    while (current != 0 && seen.insert(current).second) {
        auto found = heaps_.find(current);
        if (found == heaps_.end()) break;
        out.push_back(current);
        current = found->second.parent;
    }
    return out;
}

State* ScriptingHeaps::main_thread(uint64_t id) const {
    auto record = find(id);
    return record ? record->main_thread : nullptr;
}

std::size_t ScriptingHeaps::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return heaps_.size();
}

void ScriptingHeaps::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    heaps_.clear();
    by_thread_.clear();
}

ScriptingHeaps& scripting_heaps() {
    static ScriptingHeaps heaps;
    return heaps;
}

uint64_t scripting_heap(State* main_thread, uint64_t parent) {
    return scripting_heaps().intern(main_thread, parent);
}

bool forget_scripting_heap(uint64_t heap) {
    return scripting_heaps().forget(heap);
}

std::vector<uint64_t> vm_ancestry(uint64_t heap) {
    return scripting_heaps().ancestry(heap);
}

bool LoadedModules::record(LoadedModule module) {
    if (module.key.empty()) module.key = module.name;
    if (module.key.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& existing : modules_) {
        if (existing.heap == module.heap && existing.key == module.key) {
            existing = std::move(module);
            return true;
        }
    }
    if (modules_.size() >= kMaxLoadedModules) return false;
    modules_.push_back(std::move(module));
    return true;
}

std::vector<LoadedModule> LoadedModules::query(uint64_t heap) const {
    std::vector<LoadedModule> out;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& module : modules_)
        if (heap == 0 || module.heap == heap) out.push_back(module);
    return out;
}

std::optional<LoadedModule> LoadedModules::find(
    uint64_t heap, std::string_view key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& module : modules_)
        if (module.heap == heap && module.key == key) return module;
    return std::nullopt;
}

std::size_t LoadedModules::forget_heap(uint64_t heap) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t before = modules_.size();
    modules_.erase(std::remove_if(modules_.begin(), modules_.end(),
                                   [heap](const LoadedModule& module) {
                                       return module.heap == heap;
                                   }),
                   modules_.end());
    return before - modules_.size();
}

std::size_t LoadedModules::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return modules_.size();
}

void LoadedModules::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    modules_.clear();
}

LoadedModules& loaded_modules() {
    static LoadedModules modules;
    return modules;
}

std::vector<LoadedModule> query_loaded_modules(uint64_t heap) {
    return loaded_modules().query(heap);
}

std::size_t forget_loaded_modules(uint64_t heap) {
    return loaded_modules().forget_heap(heap);
}

ScriptKind classify_script(std::string_view data) {
    if (data.empty()) return ScriptKind::Empty;
    if (data.size() > kMaxBytecodeSize) return ScriptKind::Invalid;
    if (starts_with(data, kContainerMagic)) return ScriptKind::Container;
    uint8_t version = static_cast<uint8_t>(data[0]);
    if (bytecode_version_ok(version) && !looks_like_source(data))
        return version <= kLegacyBytecodeVersion
                   ? ScriptKind::LegacyBytecode
                   : ScriptKind::Bytecode;
    if (looks_like_source(data)) return ScriptKind::Source;
    return ScriptKind::Invalid;
}

bool validate_bytecode_input(std::string_view data, std::string& error) {
    if (data.empty()) return fail(error, "bytecode is empty");
    if (data.size() > kMaxBytecodeSize)
        return fail(error, "bytecode exceeds size limit");
    if (data[0] == 0) {
        std::string embedded(data.substr(1));
        return fail(error, embedded.empty() ? "bytecode compile failed"
                                            : embedded.c_str());
    }
    ScriptKind kind = classify_script(data);
    if (kind == ScriptKind::Source)
        return fail(error, "source cannot be loaded as bytecode");
    if (kind == ScriptKind::Invalid)
        return fail(error, "unrecognized bytecode");
    if (kind == ScriptKind::Container) {
        std::string bytecode;
        return decode_script_container(data, bytecode, error);
    }
    error.clear();
    return true;
}

std::string encode_script_container(std::string_view bytecode) {
    std::string out(kContainerMagic);
    append_u32(out, static_cast<uint32_t>(bytecode.size()));
    append_u32(out, checksum(bytecode));
    out.append(bytecode);
    return out;
}

bool decode_script_container(std::string_view data, std::string& bytecode,
                             std::string& error) {
    bytecode.clear();
    if (!starts_with(data, kContainerMagic))
        return fail(error, "script container magic mismatch");
    if (data.size() < kContainerHeader)
        return fail(error, "script container is truncated");
    uint32_t size = read_u32(data, 4);
    uint32_t expected = read_u32(data, 8);
    if (size > kMaxBytecodeSize)
        return fail(error, "script container exceeds size limit");
    if (data.size() - kContainerHeader < size)
        return fail(error, "script container payload is truncated");
    std::string_view payload = data.substr(kContainerHeader, size);
    if (checksum(payload) != expected)
        return fail(error, "script container checksum mismatch");
    bytecode.assign(payload);
    if (!bytecode.empty() &&
        !bytecode_version_ok(static_cast<uint8_t>(bytecode[0])) &&
        !looks_like_source(bytecode))
        return fail(error, "script container payload is not bytecode");
    error.clear();
    return true;
}

bool export_legacy_bytecode(std::string_view data, std::string& bytecode,
                            std::string& error) {
    bytecode.clear();
    ScriptBytes parsed = read_script_bytes(data);
    if (!parsed.ok()) return fail(error, parsed.error.c_str());
    if (parsed.kind == ScriptKind::Source)
        return fail(error, "source has no legacy bytecode export");
    bytecode = parsed.bytecode;
    if (bytecode.empty()) return fail(error, "bytecode is empty");
    if (static_cast<uint8_t>(bytecode[0]) > kLegacyBytecodeVersion)
        bytecode[0] = static_cast<char>(kLegacyBytecodeVersion);
    error.clear();
    return true;
}

ScriptBytes read_script_bytes(std::string_view data) {
    ScriptBytes out;
    out.kind = classify_script(data);
    switch (out.kind) {
        case ScriptKind::Empty:
            out.error = "script is empty";
            break;
        case ScriptKind::Source:
            if (data.size() > kMaxChunkSize)
                out.error = "source exceeds size limit";
            else
                out.source.assign(data);
            break;
        case ScriptKind::Bytecode:
        case ScriptKind::LegacyBytecode:
            out.version = static_cast<uint8_t>(data[0]);
            out.bytecode.assign(data);
            break;
        case ScriptKind::Container: {
            std::string error;
            if (!decode_script_container(data, out.bytecode, error)) {
                out.kind = ScriptKind::Invalid;
                out.error = std::move(error);
            } else if (!out.bytecode.empty()) {
                out.version = static_cast<uint8_t>(out.bytecode[0]);
            }
            break;
        }
        case ScriptKind::Invalid:
            out.error = data.size() > kMaxBytecodeSize
                            ? "script exceeds size limit"
                            : "unrecognized script bytes";
            break;
    }
    return out;
}

std::string strip_position(std::string_view message) {
    std::string_view text = message;
    while (!text.empty() &&
           std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    if (starts_with(text, "[string")) {
        std::size_t close = text.find("]:");
        if (close != std::string_view::npos) {
            text.remove_prefix(close + 2);
            std::size_t colon = text.find(':');
            if (colon != std::string_view::npos &&
                std::all_of(text.begin(), text.begin() + colon,
                            [](unsigned char c) { return std::isdigit(c); }))
                text.remove_prefix(colon + 1);
            while (!text.empty() && text.front() == ' ')
                text.remove_prefix(1);
            return std::string(text);
        }
    }
    std::size_t first = text.find(':');
    if (first != std::string_view::npos) {
        std::size_t second = text.find(':', first + 1);
        if (second != std::string_view::npos) {
            std::string_view line = text.substr(first + 1, second - first - 1);
            bool digits = !line.empty() &&
                          std::all_of(line.begin(), line.end(),
                                      [](unsigned char c) {
                                          return std::isdigit(c);
                                      });
            bool pathish = text.substr(0, first).find_first_of("/\\.") !=
                           std::string_view::npos;
            if (digits && pathish) {
                text.remove_prefix(second + 1);
                while (!text.empty() && text.front() == ' ')
                    text.remove_prefix(1);
                return std::string(text);
            }
        }
    }
    return std::string(text);
}

std::string chunk_name_for(std::string_view name) {
    if (name.empty()) return "=Eclipse";
    if (name.front() == '=' || name.front() == '@')
        return std::string(name.substr(0, kMaxChunkSize));
    return "=" + std::string(name.substr(0, kMaxChunkSize - 1));
}

std::string describe_value(const Value& value) {
    switch (value.type) {
        case luau::kTypeNil: return "nil";
        case luau::kTypeBoolean: return value.boolean ? "true" : "false";
        case luau::kTypeNumber: {
            if (std::isnan(value.number)) return "nan";
            if (std::isinf(value.number))
                return value.number > 0 ? "inf" : "-inf";
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%.14g", value.number);
            return buffer;
        }
        case luau::kTypeString: return value.text;
        case luau::kTypeTable: return "table";
        case luau::kTypeFunction: return "function";
        case luau::kTypeUserdata: return "userdata";
        case luau::kTypeThread: return "thread";
        case luau::kTypeVector: return "vector";
        default: return "unknown";
    }
}

std::string describe_values(const std::vector<Value>& values) {
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += '\t';
        out += describe_value(values[i]);
    }
    return out;
}

int push_value(luau::BoundApi& api, State* L, const Value& value) {
    if (!api_ready(api, L)) return 0;
    if (value.ref >= 0 && api.rawgeti) {
        api.rawgeti(L, luau::kRegistryIndex, value.ref);
        return 1;
    }
    switch (value.type) {
        case luau::kTypeBoolean:
            api.pushboolean(L, value.boolean ? 1 : 0);
            return 1;
        case luau::kTypeNumber:
            api.pushnumber(L, value.number);
            return 1;
        case luau::kTypeString:
            return push_string(api, L, value.text);
        default:
            api.pushnil(L);
            return 1;
    }
}

int push_value_array(luau::BoundApi& api, State* L,
                     const std::vector<Value>& values) {
    if (!L || !api.createtable || !api.rawseti) return 0;
    api.createtable(L, static_cast<int>(values.size()), 0);
    return fill_array(api, L, -1, values) ? 1 : 0;
}

bool fill_array(luau::BoundApi& api, State* L, int table_index,
                const std::vector<Value>& values) {
    if (!L || !api.rawseti || !api_ready(api, L)) return false;
    if (table_index == 0 || table_index <= luau::kRegistryIndex)
        return false;
    int table = table_index < 0 && api.gettop
                    ? api.gettop(L) + table_index + 1
                    : table_index;
    if (table <= 0) return false;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (push_value(api, L, values[i]) != 1) return false;
        api.rawseti(L, table, static_cast<int>(i + 1));
    }
    return true;
}

int push_work_result(luau::BoundApi& api, State* L,
                     const WorkResult& result) {
    if (!api_ready(api, L)) return 0;
    if (!result.ok) {
        api.pushnil(L);
        push_error(api, L, result);
        return 2;
    }
    return push_string(api, L, result.body);
}

int push_file_done(luau::BoundApi& api, State* L, const WorkResult& result) {
    if (!api_ready(api, L)) return 0;
    api.pushboolean(L, result.ok ? 1 : 0);
    if (result.ok) return 1;
    push_error(api, L, result);
    return 2;
}

int push_file_bytes(luau::BoundApi& api, State* L,
                    const WorkResult& result) {
    return push_work_result(api, L, result);
}

int push_file_chunk(luau::BoundApi& api, State* L,
                    const WorkResult& result) {
    if (!api_ready(api, L)) return 0;
    if (!result.ok) {
        api.pushnil(L);
        push_error(api, L, result);
        return 2;
    }
    if (result.body.empty()) {
        api.pushnil(L);
        return 1;
    }
    return push_string(api, L, result.body);
}

int push_source_chunk(luau::BoundApi& api, State* L,
                      const WorkResult& result) {
    if (!api_ready(api, L)) return 0;
    if (!result.ok) {
        api.pushnil(L);
        push_error(api, L, result);
        return 2;
    }
    ScriptBytes parsed = read_script_bytes(result.body);
    if (!parsed.ok()) {
        api.pushnil(L);
        push_string(api, L, parsed.error);
        return 2;
    }
    return push_string(api, L, parsed.kind == ScriptKind::Source
                                   ? parsed.source
                                   : parsed.bytecode);
}

int push_ui_completion(luau::BoundApi& api, State* L,
                       const WorkResult& result) {
    if (!api_ready(api, L)) return 0;
    if (!result.ok) {
        api.pushnil(L);
        push_error(api, L, result);
        return 2;
    }
    if (result.items.empty()) return push_string(api, L, result.body);
    if (result.items.size() == 1 && result.kind != WorkKind::UiDialog)
        return push_string(api, L, result.items.front());
    std::vector<Value> values;
    values.reserve(result.items.size());
    for (const auto& item : result.items) {
        Value value;
        value.type = luau::kTypeString;
        value.text = item;
        values.push_back(std::move(value));
    }
    return push_value_array(api, L, values);
}

bool class_blacklisted(std::string_view class_name) {
    return blacklisted_classes().count(lower(class_name)) != 0;
}

bool member_blocked(std::string_view class_name, std::string_view member) {
    if (class_blacklisted(class_name)) return true;
    return blocked_members().count(lower(member)) != 0;
}

LookupDecision route_lookup(const ClassFlags& flags, std::string_view member,
                            bool writing, bool executor_caller) {
    LookupDecision decision;
    std::string name = lower(member);
    if (flags.blacklisted && !executor_caller) {
        decision.route = LookupRoute::Blocked;
        decision.error = "member is not accessible";
        return decision;
    }
    if (blocked_members().count(name) && !executor_caller) {
        decision.route = LookupRoute::Blocked;
        decision.error = "member is not accessible";
        return decision;
    }
    if (flags.has_blocked_members || flags.is_datamodel) {
        decision.route = writing ? LookupRoute::Redirect
                                 : LookupRoute::Guarded;
        decision.pre_filter = true;
        decision.post_filter = !writing;
        return decision;
    }
    decision.route = LookupRoute::Direct;
    return decision;
}

bool HiddenNatives::register_native(luau::CFunction fn) {
    if (!fn) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return natives_.insert(reinterpret_cast<uintptr_t>(fn)).second;
}

bool HiddenNatives::contains(luau::CFunction fn) const {
    if (!fn) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return natives_.count(reinterpret_cast<uintptr_t>(fn)) != 0;
}

std::size_t HiddenNatives::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return natives_.size();
}

void HiddenNatives::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    natives_.clear();
}

HiddenNatives& hidden_natives() {
    static HiddenNatives natives;
    return natives;
}

bool register_hidden_native(luau::CFunction fn) {
    return hidden_natives().register_native(fn);
}

bool untrusted_caller(bool executor_thread, bool tainted_thread,
                      int identity) {
    if (tainted_thread) return true;
    if (executor_thread && identity >= luau::kExecutorIdentity) return false;
    return identity < luau::kExecutorIdentity;
}

void ChunkContexts::set(uint64_t heap, uint64_t context, bool executor) {
    std::lock_guard<std::mutex> lock(mutex_);
    contexts_[heap] = ChunkContext{heap, context, executor};
}

ChunkContext ChunkContexts::effective(uint64_t heap,
                                      uint64_t fallback) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = contexts_.find(heap);
    if (found != contexts_.end() && found->second.context != 0)
        return found->second;
    return ChunkContext{heap, fallback, false};
}

void ChunkContexts::forget(uint64_t heap) {
    std::lock_guard<std::mutex> lock(mutex_);
    contexts_.erase(heap);
}

void ChunkContexts::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    contexts_.clear();
}

ChunkContexts& chunk_contexts() {
    static ChunkContexts contexts;
    return contexts;
}

DispatchGuard::DispatchGuard(int limit) {
    if (dispatch_depth_value < limit) {
        ++dispatch_depth_value;
        entered_ = true;
    }
}

DispatchGuard::~DispatchGuard() {
    if (entered_) --dispatch_depth_value;
}

int DispatchGuard::depth() { return dispatch_depth_value; }

bool call_dispatch_protected(const std::function<bool(std::string&)>& call,
                             std::string& error) {
    DispatchGuard guard;
    if (!guard.entered())
        return fail(error, "dispatch depth limit reached");
    try {
        return call(error);
    } catch (const std::exception& e) {
        return fail(error, e.what());
    } catch (...) {
        return fail(error, "dispatch failed");
    }
}

PipelineStatus status() {
    PipelineStatus out;
    out.pool_running = work_pool().running();
    out.workers = work_pool().worker_count();
    out.queued = work_pool().queued();
    out.active = work_pool().active();
    out.completions = work_pool().completion_count();
    out.waiters = async_waiters().size();
    out.heaps = scripting_heaps().size();
    out.loaded_modules = loaded_modules().size();
    out.generation = async_waiters().generation();
    return out;
}

void reset_session() {
    async_waiters().reset_session();
    loaded_modules().clear();
    chunk_contexts().clear();
}

}
