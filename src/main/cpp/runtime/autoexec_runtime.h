#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace r744::autoexec {

inline constexpr std::string_view kDirectoryName = "Autoexecute";
inline constexpr std::size_t kMaxScriptSize = 8u << 20;
inline constexpr std::size_t kMaxAutoexecuteFiles = 256;
inline constexpr std::size_t kMaxTeleportScripts = 256;
inline constexpr std::size_t kMaxTotalSize = 32u << 20;

enum class Origin { Autoexecute, Teleport };

enum class Phase { Idle, Teleporting, InGame };

const char* to_string(Origin origin);
const char* to_string(Phase phase);

struct Script {
    Origin origin = Origin::Autoexecute;
    std::string name;
    std::string chunkname;
    std::string source;
};

struct DispatchReport {
    uint64_t generation = 0;
    std::size_t submitted = 0;
    std::size_t remaining = 0;
    bool already_dispatched = false;
    std::vector<std::string> errors;

    bool ok() const { return errors.empty() && remaining == 0; }
};

struct Status {
    Phase phase = Phase::Idle;
    uint64_t generation = 0;
    std::string directory;
    std::size_t teleport_queued = 0;
    std::size_t teleport_bytes = 0;
    std::size_t pending = 0;
    bool dispatching = false;
};

using SubmitFn = std::function<bool(const Script& script, std::string& error)>;

class Runtime {
public:
    Runtime() = default;
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void configure_storage_root(std::string root);
    void set_directory(std::string directory);
    std::string directory() const;

    bool queue_teleport(std::string_view source);
    void clear_teleport();
    std::size_t teleport_queued() const;

    std::vector<Script> scan_autoexecute(std::vector<std::string>& errors) const;

    void on_teleport_begin();
    void on_leave_begin();
    DispatchReport on_game_loaded(const SubmitFn& submit);
    DispatchReport retry_pending(const SubmitFn& submit);

    Status status() const;
    void reset(bool clear_directory = false);

private:
    static std::vector<Script> scan_directory(
        const std::string& directory, std::vector<std::string>& errors);
    DispatchReport dispatch(const SubmitFn& submit, bool begin_session);

    mutable std::mutex mutex_;
    std::string directory_;
    Phase phase_ = Phase::Idle;
    uint64_t generation_ = 0;
    std::deque<std::string> teleport_queue_;
    std::size_t teleport_bytes_ = 0;
    std::deque<Script> pending_;
    bool dispatching_ = false;
};

Runtime& runtime();

void configure_storage_root(std::string root);
bool queue_teleport(std::string_view source);
void clear_teleport();
void on_teleport_begin();
void on_leave_begin();
DispatchReport on_game_loaded(const SubmitFn& submit);
Status status();

}

namespace r744 {

bool queue_teleport_script(std::string_view source);
void clear_teleport_scripts();

}
