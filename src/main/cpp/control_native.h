#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace r744::control {

inline constexpr int kPreferredPort = 38474;
inline constexpr int kMaxClients = 8;
inline constexpr int kAuthTimeoutMs = 10000;
inline constexpr std::size_t kMaxAuthLineBytes = 4096;
inline constexpr std::size_t kMaxLineBytes = 8392704;
inline constexpr std::size_t kMaxSourceBytes = 8388608;
inline constexpr std::size_t kTokenBytes = 24;
inline constexpr std::size_t kTokenHexLength = kTokenBytes * 2;
inline constexpr std::size_t kMaxTrackedJobs = 128;

inline constexpr int kOpDeviceId = 27;
inline constexpr int kOpDeviceMaterial = 28;
inline constexpr int kOpDeviceInfo = 29;

bool dispatch_device_op(int op, std::string& reply, std::string& error);
bool device_id(std::string& reply, std::string& error);
bool device_material(std::string& reply, std::string& error);
bool device_info(std::string& reply, std::string& error);
void clear_device_cache();

bool token_equal(std::string_view provided, std::string_view expected) noexcept;
bool valid_token_format(std::string_view token) noexcept;
std::string make_token();
void secure_zero(std::string& value) noexcept;

enum class JobState {
    queued,
    running,
    completed,
    failed,
    cancelled,
    unknown,
};

const char* job_state_name(JobState state) noexcept;

bool execute(std::string_view source, uint64_t& ticket, std::string& error);
std::string status_json(int64_t ticket);
bool cancel(uint64_t ticket);
bool mark_running(uint64_t ticket);
bool mark_finished(uint64_t ticket, bool ok, std::string_view error);
JobState job_state(uint64_t ticket);
std::string last_submit_error();
void reset_jobs_for_test();

struct Request {
    std::string_view op;
    std::string_view token;
    std::string_view source;
    int64_t ticket = 0;
};

struct Response {
    bool ok = false;
    bool close = false;
    std::string result_json;
    std::string error;
};

class Session {
public:
    Session(std::string expected_token, std::string run, int64_t pid);
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    Response handle(const Request& request);
    bool authenticated() const noexcept { return authenticated_; }

private:
    std::string expected_token_;
    std::string run_;
    int64_t pid_ = 0;
    bool authenticated_ = false;
    bool closed_ = false;
};

std::string json_escape(std::string_view value);

}
