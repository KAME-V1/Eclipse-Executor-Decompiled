#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace r744::process_status {

struct SchedulerView {
    uint64_t frame = 0;
    uint64_t observations = 0;
    uint64_t dispatches = 0;
    uint64_t gc_steps = 0;
    uint64_t gc_cycles = 0;
    uint64_t gc_micros = 0;
    uint64_t gc_max_micros = 0;
    uint32_t state = 0;
    uint32_t reason = 0;
    uint32_t gc_enabled = 0;
    uint32_t attempts = 0;
};

struct ThreadsStats {
    uint64_t live = 0;
    uint64_t refused = 0;
    uint64_t reclaimed = 0;
    uint32_t state = 0;
    uint32_t pressure = 0;
};

struct Faults {
    std::array<uint64_t, 7> counts{};
    uint64_t last_heap = 0;
    uint32_t last = 0;
};

struct SessionView {
    uint64_t generation = 0;
    uint32_t phase = 0;
};

struct RecentEntry {
    uint64_t ticket = 0;
    uint32_t outcome = 0;
    uint32_t failure = 0;
    int32_t native_status = 0;
    std::string reason;
};

struct EngineSnapshot {
    uint64_t submitted = 0;
    uint64_t completed = 0;
    uint64_t failed = 0;
    uint64_t cancelled = 0;
    uint64_t closed = 0;
    std::vector<RecentEntry> recent;
};

struct JobEntry {
    uint64_t ticket = 0;
    uint32_t bucket = 0;
    uint32_t status = 0;
    uint32_t outcome = 0;
    uint32_t failure = 0;
    uint32_t cancel_requested = 0;
};

struct Providers {
    std::mutex* reflection_mutex = nullptr;
    std::function<std::array<uint64_t, 6>()> reflection_cache;
    std::function<uint64_t()> proto_set_len;
    std::function<uint64_t()> proto_set_retired;
    std::function<SchedulerView()> scheduler_view;
    std::function<ThreadsStats()> threads_stats;
    std::function<Faults()> engine_faults;
    std::function<uint64_t()> observed_place;
    std::function<SessionView()> session_view;
    std::function<uint64_t()> selected_global;
    std::mutex* engine_mutex = nullptr;
    std::function<int32_t()> admission;
    std::function<uint64_t(uint32_t)> counted;
    std::function<std::optional<std::string>()> device_info;
    std::function<std::string()> place_state_json;
    std::function<std::string()> place_observations_json;
    std::function<EngineSnapshot(uint32_t)> engine_snapshot;
    std::function<uint32_t()> boot_attempts;
    std::function<uint32_t()> boot_ready;
    std::function<std::string()> boot_error;
    std::function<uint64_t()> async_waiting;
    std::function<std::string()> timeline_status_json;
    std::function<std::string()> actor_status_json;
    std::function<std::string()> websocket_status_json;
    std::function<std::string()> teleport_status_json;
    std::function<uint64_t()> teleport_blocked;
    std::function<uint64_t()> teleport_client_allowed;
    std::function<uint32_t()> teleport_client_pending;
    std::function<std::string()> autoexec_status_json;
    std::function<std::string()> session_output;
    std::function<std::string()> gc_snapshot_status;
    std::function<std::vector<JobEntry>(uint32_t)> engine_jobs;
    std::function<uint64_t(const JobEntry&)> job_source_bytes;
};

std::string build(const Providers& providers);

}
