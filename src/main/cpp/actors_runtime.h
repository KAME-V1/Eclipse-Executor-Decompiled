#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace r744::actors_runtime {

struct MarshalValue {
    enum class Kind {
        Nil,
        Boolean,
        Number,
        String,
        Table,
        Instance,
        Actor,
    };

    Kind kind = Kind::Nil;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<std::pair<MarshalValue, MarshalValue>> table;
    uint64_t id = 0;
    void* instance = nullptr;

    static MarshalValue nil() { return {}; }
    static MarshalValue from_bool(bool value) {
        MarshalValue out;
        out.kind = Kind::Boolean;
        out.boolean = value;
        return out;
    }
    static MarshalValue from_number(double value) {
        MarshalValue out;
        out.kind = Kind::Number;
        out.number = value;
        return out;
    }
    static MarshalValue from_string(std::string value) {
        MarshalValue out;
        out.kind = Kind::String;
        out.string = std::move(value);
        return out;
    }
};

enum class JobStage {
    Queued,
    Starting,
    Running,
    Yielded,
    Finished,
    Failed,
    Stopped,
};

enum class Cause {
    None,
    Cancelled,
    Destroyed,
    HeapClosed,
    ThreadGone,
    TickDead,
    FailedToStart,
    Abandoned,
    QueueFull,
    TargetUnavailable,
};

const char* stage_name(JobStage stage);
const char* cause_name(Cause cause);

struct ActorInfo {
    uint64_t id = 0;
    void* instance = nullptr;
    State* state = nullptr;
    State* thread = nullptr;
    std::string name;
    bool parallel = false;
    bool deleted = false;
    bool created = false;
    bool env_captured = false;
    std::size_t queued_jobs = 0;
    std::size_t running_jobs = 0;
};

struct ScriptInfo {
    uint64_t id = 0;
    uint64_t actor_id = 0;
    void* instance = nullptr;
    std::string name;
    bool running = false;
    bool module = false;
};

struct JobInfo {
    uint64_t ticket = 0;
    uint64_t actor_id = 0;
    JobStage stage = JobStage::Queued;
    Cause cause = Cause::None;
    bool sync = false;
    std::string error;
};

struct HostHooks {
    std::function<bool(State* L, int index, uint64_t& id, void*& instance)>
        instance_id;
    std::function<bool(State* L, uint64_t id, void* instance)> push_instance;
    std::function<bool(State* L, int index, ActorInfo& actor)> inspect_actor;
    std::function<void(std::vector<ActorInfo>& actors)> list_actors;
    std::function<bool(uint64_t actor_id, bool running_only,
                       std::vector<ScriptInfo>& scripts)>
        list_scripts;
    std::function<bool(uint64_t actor_id, std::vector<ScriptInfo>& modules)>
        list_modules;
    std::function<bool(State* L, uint64_t actor_id, std::string& error)>
        install_job_environment;
    std::function<bool(State* L, std::string_view source,
                       std::string_view chunkname, int env_index,
                       std::string& error)>
        load_source;
    std::function<bool(State* child, int nargs, int& status)> resume_job;
    std::function<State*(uint64_t actor_id, std::string& error)> create_state;
    std::function<void(State* L, uint64_t actor_id)> destroy_state;
    std::function<bool(State* L)> is_parallel;
    std::function<bool(State* L, bool parallel)> set_parallel;
    std::function<bool(State* L, int index, std::string& hash)> script_hash;
    std::function<void(const ActorInfo& actor)> on_actor_created;
    std::function<void(const ActorInfo& actor)> on_actor_destroyed;
    std::function<void(const JobInfo& job)> on_job_finished;
    std::function<void(const std::string& message)> log;
};

struct Config {
    std::size_t max_queue_per_actor = 256;
    std::size_t max_channels = 1024;
    std::size_t max_history = 256;
    std::size_t max_string_bytes = 1u << 20;
    std::size_t max_table_entries = 4096;
    std::size_t max_marshal_nodes = 16384;
    int max_marshal_depth = 16;
    std::size_t max_actors = 512;
    std::size_t max_marshal_bytes = 16u << 20;
    std::size_t max_source_bytes = 16u << 20;
    std::size_t max_name_bytes = 256;
    std::size_t max_handlers_per_channel = 1024;
    std::size_t max_waiters_per_channel = 1024;
    std::size_t max_deliveries = 4096;
    std::size_t max_scripts_per_actor = 10000;
    unsigned sync_timeout_ms = 0;
    unsigned default_tick_budget_ms = 8;
};

namespace detail {
struct RuntimeImpl;
}

class Runtime {
public:
    Runtime();
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void configure(luau::BoundApi* api, luau::Runtime* luau_runtime,
                   HostHooks hooks, Config config = {});
    bool configured() const;
    void set_main_state(State* L);
    State* main_state() const;

    bool install(State* L, std::string& error);
    bool install_job_environment(State* L, int env_index, uint64_t actor_id,
                                 std::string& error);
    bool host_call(State* L, const std::string& name, std::string& error);
    int last_host_result() const;
    bool handles(std::string_view name) const;

    uint64_t observe_actor(ActorInfo actor);
    uint64_t create_actor(const std::string& name, std::string& error);
    void observe_thread(State* thread, uint64_t actor_id, bool parallel);
    void actor_destroyed(uint64_t actor_id);
    void heap_closed(State* L);
    void note_script(ScriptInfo script);
    void note_module(ScriptInfo module);

    bool submit(uint64_t actor_id, std::string source,
                std::vector<MarshalValue> args, uint64_t& ticket,
                std::string& error);
    bool cancel(uint64_t ticket);
    int tick(State* L, unsigned budget_ms = 0);
    void shutdown();
    void reset_session();

    std::vector<ActorInfo> actors(bool include_deleted = false);
    std::vector<JobInfo> jobs() const;
    std::string status_json() const;
    uint64_t current_actor(State* L) const;
    bool is_parallel(State* L) const;

    bool capture_value(State* L, int index, MarshalValue& out,
                       std::string& error) const;
    bool push_value(State* L, const MarshalValue& value,
                    std::string& error) const;

    uint32_t create_channel(const std::string& name, std::string& error);
    bool fire_channel(uint32_t id, std::vector<MarshalValue> args,
                      State* from_heap, std::string& error);

private:
    std::shared_ptr<detail::RuntimeImpl> impl_;
};

Runtime& runtime();
bool install_actor_api(State* L, std::string& error);
bool actor_host_call(State* L, const std::string& name, std::string& error);
std::string actor_status_json();

}
