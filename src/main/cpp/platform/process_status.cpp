#include "process_status.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace r744::process_status {
namespace {

std::string boolean(bool value) { return value ? "true" : "false"; }

void append_json_string(std::string& out, std::string_view value) {
    static constexpr char kHex[] = "0123456789abcdef";
    out += '"';
    for (std::size_t i = 0; i < value.size();) {
        const unsigned char c = static_cast<unsigned char>(value[i]);
        if (c < 0x80) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        out += "\\u00";
                        out += kHex[c >> 4];
                        out += kHex[c & 0xf];
                    } else {
                        out += static_cast<char>(c);
                    }
            }
            ++i;
            continue;
        }
        std::size_t length = 0;
        uint32_t codepoint = 0;
        if ((c & 0xe0) == 0xc0) {
            length = 2;
            codepoint = c & 0x1f;
        } else if ((c & 0xf0) == 0xe0) {
            length = 3;
            codepoint = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            length = 4;
            codepoint = c & 0x07;
        }
        bool valid = length != 0 && i + length <= value.size();
        for (std::size_t j = 1; valid && j < length; ++j) {
            const unsigned char next =
                static_cast<unsigned char>(value[i + j]);
            valid = (next & 0xc0) == 0x80;
            codepoint = (codepoint << 6) | (next & 0x3f);
        }
        if (valid) {
            valid = (length == 2 && codepoint >= 0x80) ||
                    (length == 3 && codepoint >= 0x800) ||
                    (length == 4 && codepoint >= 0x10000);
            valid = valid && codepoint <= 0x10ffff &&
                    !(codepoint >= 0xd800 && codepoint <= 0xdfff);
        }
        if (valid) {
            out.append(value.substr(i, length));
            i += length;
        } else {
            out += "\\ufffd";
            ++i;
        }
    }
    out += '"';
}

std::string quoted(std::string_view value) {
    std::string out;
    append_json_string(out, value);
    return out;
}

constexpr std::array<std::string_view, 5> kSessionPhases = {
    "closed", "preparing", "installing", "ready", "broken"};
constexpr std::array<std::string_view, 4> kThreadStates = {
    "closed", "open", "full", "failed"};
constexpr std::array<std::string_view, 4> kTickStates = {
    "detached", "attached", "dead", "attaching"};
constexpr std::array<std::string_view, 8> kFaultNames = {
    "",           "job_callback", "job_cleanup", "async_cleanup",
    "async_delivery", "thread_callback", "tracking", "tick"};
constexpr std::array<std::string_view, 4> kJobStatuses = {
    "queued", "running", "running", "suspended"};
constexpr std::array<std::string_view, 6> kJobFailures = {
    "setup_failed", "native_error", "schedule_failed",
    "cleanup_failed", "callback_failed", "invalid_parent_stack"};

std::string_view fault_name(uint32_t last) {
    return last <= 7 ? kFaultNames[last] : "unknown";
}

std::string_view job_status(const JobEntry& job) {
    if (job.status >= 1 && job.status <= 4)
        return kJobStatuses[job.status - 1];
    if (job.outcome == 1) return "completed";
    if (job.outcome == 4) return "heap_closed";
    if (job.outcome == 3) return "cancelled";
    if (job.failure >= 1 && job.failure <= 6)
        return kJobFailures[job.failure - 1];
    return "native_error";
}

}

std::string build(const Providers& p) {
    std::array<uint64_t, 6> reflection{};
    if (p.reflection_mutex != nullptr) {
        std::lock_guard<std::mutex> lock(*p.reflection_mutex);
        reflection = p.reflection_cache();
    } else {
        reflection = p.reflection_cache();
    }
    const uint64_t proto_len = p.proto_set_len();
    const uint64_t proto_retired = p.proto_set_retired();
    const SchedulerView scheduler = p.scheduler_view();
    const ThreadsStats threads = p.threads_stats();
    const Faults faults = p.engine_faults();
    const uint64_t observed_place = p.observed_place();
    const SessionView session = p.session_view();
    const uint64_t selected_global = p.selected_global();

    std::unique_lock<std::mutex> engine_lock;
    if (p.engine_mutex != nullptr)
        engine_lock = std::unique_lock<std::mutex>(*p.engine_mutex);

    std::string out;
    const int32_t admission = p.admission();
    out += "{\"installed\":";
    out += boolean(admission >= 1 && admission <= 3);
    out += ",\"accepting\":";
    out += boolean(p.admission() == 1);
    out += ",\"observations\":" + std::to_string(scheduler.observations);
    out += ",\"resume_hook_calls\":" + std::to_string(p.counted(0));
    out += ",\"runtime_lock\":{\"waits\":" + std::to_string(p.counted(9));
    out += ",\"yields\":" + std::to_string(p.counted(10));
    out += "},\"device\":";
    if (const auto device = p.device_info())
        out += *device;
    else
        out += "null";
    out += ",\"scheduler_tick_us\":" + std::to_string(p.counted(4));
    out += ",\"destroy_hook_calls\":" + std::to_string(p.counted(1));
    out += ",\"observed_place\":" + std::to_string(observed_place);
    out += ",\"place\":" + p.place_state_json();
    out += ",\"place_observations\":" + p.place_observations_json();

    const EngineSnapshot snapshot = p.engine_snapshot(8);
    out += ",\"engine\":{\"submitted\":" + std::to_string(snapshot.submitted);
    out += ",\"completed\":" + std::to_string(snapshot.completed);
    out += ",\"failed\":" + std::to_string(snapshot.failed);
    out += ",\"cancelled\":" + std::to_string(snapshot.cancelled);
    out += ",\"closed\":" + std::to_string(snapshot.closed);
    out += ",\"recent\":[";
    const std::size_t recent_count =
        std::min<std::size_t>(snapshot.recent.size(), 8);
    for (std::size_t i = 0; i < recent_count; ++i) {
        const RecentEntry& entry = snapshot.recent[i];
        if (i != 0) out += ',';
        out += "{\"ticket\":" + std::to_string(entry.ticket);
        out += ",\"outcome\":" + std::to_string(entry.outcome);
        out += ",\"failure\":" + std::to_string(entry.failure);
        out += ",\"native_status\":" + std::to_string(entry.native_status);
        out += ",\"reason\":";
        out += quoted(std::string_view(entry.reason).substr(0, 128));
        out += '}';
    }
    out += "]}";

    out += ",\"session_ready\":" + boolean(session.phase == 3);
    out += ",\"session_phase\":\"";
    out += session.phase <= 4 ? kSessionPhases[session.phase] : "unknown";
    out += "\",\"session_generation\":" + std::to_string(session.generation);
    out += ",\"session_boot\":{\"attempts\":" +
           std::to_string(p.boot_attempts());
    out += ",\"ready\":" + std::to_string(p.boot_ready());
    out += ",\"error\":" + quoted(p.boot_error());
    out += "},\"tracked_threads\":" + std::to_string(threads.live);
    out += ",\"thread_table\":{\"state\":\"";
    out += kThreadStates[threads.state < 4 ? threads.state : 0];
    out += "\",\"live\":" + std::to_string(threads.live);
    out += ",\"refused\":" + std::to_string(threads.refused);
    out += ",\"reclaimed\":" + std::to_string(threads.reclaimed);
    out += "},\"prototype_ownership\":{\"live\":" + std::to_string(proto_len);
    out += ",\"retired\":" + std::to_string(proto_retired);
    out += "},\"reclaimed_threads\":" + std::to_string(threads.reclaimed);
    out += ",\"thread_pressure\":" + boolean(threads.pressure != 0);
    out += ",\"async_pending\":" + std::to_string(p.async_waiting());
    out += ",\"async_dropped\":" + std::to_string(p.counted(8));
    out += ",\"timeline\":" + p.timeline_status_json();
    out += ",\"actors\":" + p.actor_status_json();
    out += ",\"websocket\":" + p.websocket_status_json();
    out += ",\"teleport\":" + p.teleport_status_json();
    out += ",\"teleport_filter\":{\"blocked\":" +
           std::to_string(p.teleport_blocked());
    out += ",\"client_allowed\":" + std::to_string(p.teleport_client_allowed());
    out += ",\"client_pending\":" + std::to_string(p.teleport_client_pending());
    out += "},\"autoexec\":" + p.autoexec_status_json();

    const SchedulerView tick = p.scheduler_view();
    out += ",\"tick\":{\"frame\":" + std::to_string(tick.frame);
    out += ",\"state\":\"";
    out += kTickStates[tick.state < 4 ? tick.state : 0];
    out += "\",\"reason\":" + std::to_string(tick.reason);
    out += ",\"attempts\":" + std::to_string(tick.attempts);
    out += ",\"drains\":" + std::to_string(tick.dispatches);
    out += ",\"gc_enabled\":" + boolean(tick.gc_enabled != 0);
    out += ",\"gc_steps\":" + std::to_string(tick.gc_steps);
    out += ",\"gc_cycles\":" + std::to_string(tick.gc_cycles);
    out += ",\"gc_micros\":" + std::to_string(tick.gc_micros);
    out += ",\"gc_max_micros\":" + std::to_string(tick.gc_max_micros);
    out += "},\"scheduler_pending\":";
    out += boolean(selected_global != 0 && scheduler.state != 1);
    out += ",\"scheduler_dispatches\":" + std::to_string(scheduler.dispatches);
    out += ",\"scheduler_rejections\":" + std::to_string(faults.counts[6]);
    out += ",\"faults\":{\"last\":\"";
    out += fault_name(faults.last);
    out += "\",\"last_heap\":" + std::to_string(faults.last_heap);
    for (std::size_t i = 0; i < faults.counts.size(); ++i) {
        out += ",\"";
        out += kFaultNames[i + 1];
        out += "\":" + std::to_string(faults.counts[i]);
    }
    out += "},\"tracking_failed\":" + boolean(threads.state == 3);
    out += ",\"descendant_resumes\":" + std::to_string(p.counted(2));
    out += ",\"descendant_budget_hits\":" + std::to_string(p.counted(3));
    out += ",\"session_output\":" + quoted(p.session_output());
    out += ",\"gc_snapshot\":" + p.gc_snapshot_status();
    out += ",\"reflection_cache\":{\"classes\":" + std::to_string(reflection[0]);
    out += ",\"members\":" + std::to_string(reflection[1]);
    out += ",\"name_bytes\":" + std::to_string(reflection[2]);
    out += ",\"hits\":" + std::to_string(reflection[3]);
    out += ",\"misses\":" + std::to_string(reflection[4]);
    out += ",\"bypassed\":" + std::to_string(reflection[5]);
    out += "},\"api_trace\":{\"enabled\":false}";
    out += ",\"selected_heap\":" + boolean(selected_global != 0);
    out += ",\"interrupt\":\"\"";
    out += ",\"last_error\":\"";
    out += fault_name(faults.last);
    out += "\",\"jobs\":[";

    const std::vector<JobEntry> jobs = p.engine_jobs(64);
    const std::size_t job_count = std::min<std::size_t>(jobs.size(), 64);
    for (std::size_t i = 0; i < job_count; ++i) {
        const JobEntry& job = jobs[i];
        if (i != 0) out += ',';
        out += "{\"ticket\":" + std::to_string(job.ticket);
        out += ",\"status\":\"";
        out += job_status(job);
        out += "\",\"source_bytes\":" + std::to_string(p.job_source_bytes(job));
        out += ",\"cancel_requested\":" +
               boolean(job.cancel_requested != 0);
        out += '}';
    }
    out += "]}";
    return out;
}

}
