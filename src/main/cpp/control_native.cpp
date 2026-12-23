#include "control_native.h"

#include "stubs.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <unistd.h>
#include <utility>

#if defined(__linux__) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
#include <sys/random.h>
#endif

namespace r744::control {
namespace {

std::mutex g_device_mu;
std::string g_device_id;
std::string g_device_material;
std::string g_device_info;

bool is_lower_hex(std::string_view value) {
    return std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool has_control_chars(std::string_view value) {
    return std::any_of(value.begin(), value.end(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
    });
}

bool valid_device_id(std::string_view value) {
    return value.size() == 64 && is_lower_hex(value);
}

bool valid_device_material(std::string_view value) {
    if (value.empty() || value.size() > kMaxAuthLineBytes ||
        has_control_chars(value))
        return false;
    constexpr std::string_view widevine = "widevine:";
    if (value.starts_with(widevine)) {
        std::string_view hex = value.substr(widevine.size());
        return hex.size() >= 2 && hex.size() % 2 == 0 && is_lower_hex(hex);
    }
    constexpr std::string_view android_id = "android-id:";
    if (value.starts_with(android_id)) {
        std::string_view rest = value.substr(android_id.size());
        std::size_t split = rest.find(':');
        if (split == std::string_view::npos || split == 0 ||
            split + 1 >= rest.size())
            return false;
        return rest.find(' ') == std::string_view::npos;
    }
    return false;
}

bool json_string_field(std::string_view json, std::string_view key,
                       std::string& out) {
    std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string_view::npos) return false;
    pos = json.find('"', pos);
    if (pos == std::string_view::npos) return false;
    out.clear();
    for (std::size_t i = pos + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            out += json[++i];
        } else if (c == '"') {
            return true;
        } else {
            out += c;
        }
    }
    return false;
}

bool json_int_field(std::string_view json, std::string_view key, int64_t& out) {
    std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string_view::npos) return false;
    ++pos;
    while (pos < json.size() && json[pos] == ' ') ++pos;
    bool negative = false;
    if (pos < json.size() && json[pos] == '-') {
        negative = true;
        ++pos;
    }
    if (pos >= json.size() || json[pos] < '0' || json[pos] > '9') return false;
    int64_t value = 0;
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        value = value * 10 + (json[pos] - '0');
        ++pos;
    }
    out = negative ? -value : value;
    return true;
}

bool valid_device_info(std::string_view value) {
    if (value.size() < 2 || value.size() > kMaxAuthLineBytes ||
        value.front() != '{' || value.back() != '}')
        return false;
    std::string field;
    for (const char* key : {"manufacturer", "model", "android",
                            "security_patch"}) {
        if (!json_string_field(value, key, field) || has_control_chars(field))
            return false;
    }
    int64_t sdk = 0;
    return json_int_field(value, "sdk", sdk) && sdk > 0;
}

bool valid_device_reply(int op, std::string_view reply) {
    switch (op) {
        case kOpDeviceId:
            return valid_device_id(reply);
        case kOpDeviceMaterial:
            return valid_device_material(reply);
        case kOpDeviceInfo:
            return valid_device_info(reply);
        default:
            return false;
    }
}

const char* invalid_device_reply(int op) {
    switch (op) {
        case kOpDeviceId:
            return "Invalid Android device identifier response";
        case kOpDeviceMaterial:
            return "Invalid Android device material response";
        case kOpDeviceInfo:
            return "Invalid device info response";
        default:
            return "unknown operation";
    }
}

std::string& device_cache_slot(int op) {
    switch (op) {
        case kOpDeviceMaterial:
            return g_device_material;
        case kOpDeviceInfo:
            return g_device_info;
        default:
            return g_device_id;
    }
}

struct JobRecord {
    uint64_t ticket = 0;
    uint64_t engine_ticket = 0;
    JobState state = JobState::queued;
    std::size_t source_bytes = 0;
    std::string error;
    std::chrono::steady_clock::time_point submitted{};
};

std::mutex g_jobs_mu;
std::map<uint64_t, JobRecord> g_jobs;
std::deque<uint64_t> g_job_order;
uint64_t g_next_ticket = 1;
uint64_t g_last_ticket = 0;
std::string g_last_submit_error = "executor is not accepting work";

void evict_jobs_locked() {
    while (g_jobs.size() > kMaxTrackedJobs && !g_job_order.empty()) {
        uint64_t oldest = g_job_order.front();
        auto it = g_jobs.find(oldest);
        if (it != g_jobs.end() && it->second.state == JobState::queued &&
            g_jobs.size() > kMaxTrackedJobs) {
            bool evicted_finished = false;
            for (uint64_t candidate : g_job_order) {
                auto found = g_jobs.find(candidate);
                if (found != g_jobs.end() &&
                    found->second.state != JobState::queued &&
                    found->second.state != JobState::running) {
                    g_jobs.erase(found);
                    evicted_finished = true;
                    break;
                }
            }
            if (evicted_finished) continue;
        }
        g_job_order.pop_front();
        g_jobs.erase(oldest);
    }
    while (!g_job_order.empty() &&
           g_jobs.find(g_job_order.front()) == g_jobs.end())
        g_job_order.pop_front();
}

std::string job_json_locked(const JobRecord& job) {
    auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - job.submitted)
                   .count();
    if (age < 0) age = 0;
    std::string out = "{\"ticket\":" + std::to_string(job.ticket) +
                      ",\"state\":\"" + job_state_name(job.state) +
                      "\",\"source_bytes\":" +
                      std::to_string(job.source_bytes) +
                      ",\"age_ms\":" + std::to_string(age);
    if (job.engine_ticket != 0)
        out += ",\"engine_ticket\":" + std::to_string(job.engine_ticket);
    if (!job.error.empty())
        out += ",\"error\":\"" + json_escape(job.error) + "\"";
    out += "}";
    return out;
}

Response failure(std::string error, bool close = false) {
    Response response;
    response.ok = false;
    response.close = close;
    response.error = std::move(error);
    return response;
}

Response success(std::string result_json, bool close = false) {
    Response response;
    response.ok = true;
    response.close = close;
    response.result_json = std::move(result_json);
    return response;
}

bool fill_random(uint8_t* out, std::size_t size) {
    std::size_t done = 0;
#if defined(__linux__) && (!defined(__ANDROID__) || __ANDROID_API__ >= 28)
    while (done < size) {
        ssize_t count = ::getrandom(out + done, size - done, 0);
        if (count > 0) {
            done += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        break;
    }
    if (done == size) return true;
    done = 0;
#endif
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (done < size) {
        ssize_t count = ::read(fd, out + done, size - done);
        if (count > 0) {
            done += static_cast<std::size_t>(count);
            continue;
        }
        if (count < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fd);
    return done == size;
}

}

bool dispatch_device_op(int op, std::string& reply, std::string& error) {
    reply.clear();
    error.clear();
    if (op != kOpDeviceId && op != kOpDeviceMaterial && op != kOpDeviceInfo) {
        error = "unknown operation";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_device_mu);
        const std::string& cached = device_cache_slot(op);
        if (!cached.empty()) {
            reply = cached;
            return true;
        }
    }
    std::string raw;
    if (!platform::ui_command(op, raw, error)) {
        if (error.empty()) error = "UI request failed";
        return false;
    }
    if (!valid_device_reply(op, raw)) {
        error = invalid_device_reply(op);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_device_mu);
        std::string& cached = device_cache_slot(op);
        if (cached.empty()) cached = raw;
        reply = cached;
    }
    return true;
}

bool device_id(std::string& reply, std::string& error) {
    return dispatch_device_op(kOpDeviceId, reply, error);
}

bool device_material(std::string& reply, std::string& error) {
    return dispatch_device_op(kOpDeviceMaterial, reply, error);
}

bool device_info(std::string& reply, std::string& error) {
    return dispatch_device_op(kOpDeviceInfo, reply, error);
}

void clear_device_cache() {
    std::lock_guard<std::mutex> lock(g_device_mu);
    secure_zero(g_device_id);
    secure_zero(g_device_material);
    secure_zero(g_device_info);
}

bool token_equal(std::string_view provided, std::string_view expected) noexcept {
    std::size_t length = std::max(provided.size(), expected.size());
    unsigned int diff = static_cast<unsigned int>(provided.size() ^ expected.size());
    for (std::size_t i = 0; i < length; ++i) {
        unsigned char a =
            i < provided.size() ? static_cast<unsigned char>(provided[i]) : 0;
        unsigned char b =
            i < expected.size() ? static_cast<unsigned char>(expected[i]) : 0;
        diff |= static_cast<unsigned int>(a ^ b);
    }
    return diff == 0 && !expected.empty();
}

bool valid_token_format(std::string_view token) noexcept {
    if (token.size() != kTokenHexLength) return false;
    for (char c : token) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

std::string make_token() {
    uint8_t bytes[kTokenBytes];
    if (!fill_random(bytes, sizeof bytes)) return "";
    static constexpr char hex[] = "0123456789abcdef";
    std::string token;
    token.resize(kTokenHexLength);
    for (std::size_t i = 0; i < kTokenBytes; ++i) {
        token[2 * i] = hex[bytes[i] >> 4];
        token[2 * i + 1] = hex[bytes[i] & 0x0f];
    }
    std::memset(bytes, 0, sizeof bytes);
    return token;
}

void secure_zero(std::string& value) noexcept {
    if (!value.empty()) {
        volatile char* data = value.data();
        for (std::size_t i = 0; i < value.size(); ++i) data[i] = 0;
    }
    value.clear();
    value.shrink_to_fit();
}

const char* job_state_name(JobState state) noexcept {
    switch (state) {
        case JobState::queued:
            return "queued";
        case JobState::running:
            return "running";
        case JobState::completed:
            return "completed";
        case JobState::failed:
            return "failed";
        case JobState::cancelled:
            return "cancelled";
        case JobState::unknown:
            return "unknown";
    }
    return "unknown";
}

bool execute(std::string_view source, uint64_t& ticket, std::string& error) {
    ticket = 0;
    error.clear();
    if (source.empty()) {
        error = "source is required";
    } else if (source.size() > kMaxSourceBytes) {
        error = "source exceeds 8 MiB";
    }
    if (!error.empty()) {
        std::lock_guard<std::mutex> lock(g_jobs_mu);
        g_last_submit_error = error;
        return false;
    }
    uint64_t engine_ticket = 0;
    if (!submit_engine(source, engine_ticket, error)) {
        if (error.empty()) error = "executor is not accepting work";
        std::lock_guard<std::mutex> lock(g_jobs_mu);
        g_last_submit_error = error;
        return false;
    }
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    ticket = g_next_ticket++;
    if (g_next_ticket == 0) g_next_ticket = 1;
    JobRecord job;
    job.ticket = ticket;
    job.engine_ticket = engine_ticket;
    job.state = JobState::queued;
    job.source_bytes = source.size();
    job.submitted = std::chrono::steady_clock::now();
    g_jobs[ticket] = std::move(job);
    g_job_order.push_back(ticket);
    g_last_ticket = ticket;
    g_last_submit_error.clear();
    evict_jobs_locked();
    return true;
}

std::string status_json(int64_t ticket) {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    if (ticket > 0) {
        auto it = g_jobs.find(static_cast<uint64_t>(ticket));
        if (it != g_jobs.end()) return job_json_locked(it->second);
        return "{\"ticket\":" + std::to_string(ticket) +
               ",\"state\":\"unknown\",\"error\":\"unknown ticket\"}";
    }
    std::size_t queued = 0;
    std::size_t running = 0;
    std::size_t completed = 0;
    std::size_t failed = 0;
    std::size_t cancelled = 0;
    for (const auto& [id, job] : g_jobs) {
        (void)id;
        switch (job.state) {
            case JobState::queued:
                ++queued;
                break;
            case JobState::running:
                ++running;
                break;
            case JobState::completed:
                ++completed;
                break;
            case JobState::failed:
                ++failed;
                break;
            case JobState::cancelled:
                ++cancelled;
                break;
            case JobState::unknown:
                break;
        }
    }
    const char* state = g_jobs.empty() ? "not_installed" : "ready";
    std::string out = "{\"ticket\":0,\"state\":\"";
    out += state;
    out += "\",\"port\":" + std::to_string(kPreferredPort) +
           ",\"jobs\":" + std::to_string(g_jobs.size()) +
           ",\"queued\":" + std::to_string(queued) +
           ",\"running\":" + std::to_string(running) +
           ",\"completed\":" + std::to_string(completed) +
           ",\"failed\":" + std::to_string(failed) +
           ",\"cancelled\":" + std::to_string(cancelled) +
           ",\"last_ticket\":" + std::to_string(g_last_ticket);
    if (!g_last_submit_error.empty())
        out += ",\"error\":\"" + json_escape(g_last_submit_error) + "\"";
    out += "}";
    return out;
}

bool cancel(uint64_t ticket) {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    auto it = g_jobs.find(ticket);
    if (it == g_jobs.end() || it->second.state != JobState::queued)
        return false;
    it->second.state = JobState::cancelled;
    it->second.error = "cancelled before completion";
    return true;
}

bool mark_running(uint64_t ticket) {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    auto it = g_jobs.find(ticket);
    if (it == g_jobs.end() || it->second.state != JobState::queued)
        return false;
    it->second.state = JobState::running;
    return true;
}

bool mark_finished(uint64_t ticket, bool ok, std::string_view error) {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    auto it = g_jobs.find(ticket);
    if (it == g_jobs.end() || it->second.state == JobState::completed ||
        it->second.state == JobState::failed)
        return false;
    it->second.state = ok ? JobState::completed : JobState::failed;
    it->second.error = ok ? std::string() : std::string(error);
    if (!ok && it->second.error.empty()) it->second.error = "execution failed";
    return true;
}

JobState job_state(uint64_t ticket) {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    auto it = g_jobs.find(ticket);
    return it == g_jobs.end() ? JobState::unknown : it->second.state;
}

std::string last_submit_error() {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    return g_last_submit_error;
}

void reset_jobs_for_test() {
    std::lock_guard<std::mutex> lock(g_jobs_mu);
    g_jobs.clear();
    g_job_order.clear();
    g_next_ticket = 1;
    g_last_ticket = 0;
    g_last_submit_error = "executor is not accepting work";
}

Session::Session(std::string expected_token, std::string run, int64_t pid)
    : expected_token_(std::move(expected_token)),
      run_(std::move(run)),
      pid_(pid) {}

Session::~Session() {
    secure_zero(expected_token_);
}

Response Session::handle(const Request& request) {
    if (closed_) return failure("authentication required", true);
    if (!authenticated_) {
        if (request.op != "hello" ||
            !token_equal(request.token, expected_token_)) {
            closed_ = true;
            secure_zero(expected_token_);
            return failure("authentication required", true);
        }
        authenticated_ = true;
        secure_zero(expected_token_);
        return success("{\"run\":\"" + json_escape(run_) +
                       "\",\"pid\":" + std::to_string(pid_) +
                       ",\"version\":\"dev\"}");
    }
    if (request.op == "ping") return success("{\"pong\":true}");
    if (request.op == "status") return success(status_json(request.ticket));
    if (request.op == "jobs") return success(status_json(0));
    if (request.op == "run" || request.op == "execute") {
        uint64_t ticket = 0;
        std::string error;
        if (!execute(request.source, ticket, error))
            return failure("submit rejected: " + error);
        return success("{\"ticket\":" + std::to_string(ticket) + "}");
    }
    if (request.op == "cancel") {
        bool cancelled =
            request.ticket > 0 &&
            cancel(static_cast<uint64_t>(request.ticket));
        return success(std::string("{\"cancelled\":") +
                       (cancelled ? "true" : "false") + "}");
    }
    if (request.op == "shutdown") {
        closed_ = true;
        return success("{\"shutdown\":true}", true);
    }
    return failure("unknown operation");
}

std::string json_escape(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char raw : value) {
        unsigned char c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof buffer, "\\u%04x", c);
                    out += buffer;
                } else {
                    out += raw;
                }
                break;
        }
    }
    return out;
}

}
