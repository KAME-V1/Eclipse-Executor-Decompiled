#include "autoexec_runtime.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace r744::autoexec {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool script_extension(const std::filesystem::path& path) {
    std::string extension = lower(path.extension().string());
    return extension == ".lua" || extension == ".luau" || extension == ".txt";
}

bool read_script(const std::filesystem::path& path, std::string& source,
                 std::string& error) {
    std::error_code ec;
    uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "autoexecute: cannot stat " + path.filename().string();
        return false;
    }
    if (size > kMaxScriptSize) {
        error = "autoexecute: script exceeds size limit: " +
                path.filename().string();
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "autoexecute: cannot read " + path.filename().string();
        return false;
    }
    source.assign(std::istreambuf_iterator<char>(in),
                  std::istreambuf_iterator<char>());
    if (in.bad()) {
        error = "autoexecute: cannot read " + path.filename().string();
        return false;
    }
    return true;
}

}

const char* to_string(Origin origin) {
    return origin == Origin::Teleport ? "teleport" : "autoexecute";
}

const char* to_string(Phase phase) {
    switch (phase) {
        case Phase::Teleporting: return "teleporting";
        case Phase::InGame: return "in_game";
        case Phase::Idle: return "idle";
    }
    return "idle";
}

void Runtime::configure_storage_root(std::string root) {
    if (root.empty()) return;
    std::filesystem::path path(root);
    std::string leaf = lower(path.filename().string());
    if (leaf == "workspace" || leaf == lower(kDirectoryName))
        path = path.parent_path();
    set_directory((path / std::string(kDirectoryName)).string());
}

void Runtime::set_directory(std::string directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    directory_ = std::move(directory);
}

std::string Runtime::directory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return directory_;
}

bool Runtime::queue_teleport(std::string_view source) {
    if (source.empty() || source.size() > kMaxScriptSize) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (teleport_queue_.size() >= kMaxTeleportScripts) return false;
    if (teleport_bytes_ + source.size() > kMaxTotalSize) return false;
    teleport_queue_.emplace_back(source);
    teleport_bytes_ += source.size();
    return true;
}

void Runtime::clear_teleport() {
    std::lock_guard<std::mutex> lock(mutex_);
    teleport_queue_.clear();
    teleport_bytes_ = 0;
    std::erase_if(pending_, [](const Script& script) {
        return script.origin == Origin::Teleport;
    });
}

std::size_t Runtime::teleport_queued() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return teleport_queue_.size();
}

std::vector<Script> Runtime::scan_autoexecute(
    std::vector<std::string>& errors) const {
    return scan_directory(directory(), errors);
}

std::vector<Script> Runtime::scan_directory(
    const std::string& directory, std::vector<std::string>& errors) {
    std::vector<Script> scripts;
    if (directory.empty()) {
        errors.push_back("autoexecute: storage root is not configured");
        return scripts;
    }
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (!std::filesystem::is_directory(directory, ec)) {
        errors.push_back("autoexecute: directory is unavailable: " + directory);
        return scripts;
    }
    std::vector<std::filesystem::path> files;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory, ec)) {
        std::error_code entry_ec;
        if (!entry.is_regular_file(entry_ec)) continue;
        const std::filesystem::path& path = entry.path();
        std::string name = path.filename().string();
        if (name.empty() || name.front() == '.') continue;
        if (!script_extension(path)) continue;
        files.push_back(path);
    }
    if (ec)
        errors.push_back("autoexecute: cannot list directory: " + directory);
    std::sort(files.begin(), files.end(),
              [](const std::filesystem::path& left,
                 const std::filesystem::path& right) {
                  std::string a = lower(left.filename().string());
                  std::string b = lower(right.filename().string());
                  if (a != b) return a < b;
                  return left.filename().string() <
                         right.filename().string();
              });
    std::size_t total = 0;
    for (const std::filesystem::path& path : files) {
        if (scripts.size() >= kMaxAutoexecuteFiles) {
            errors.push_back("autoexecute: file limit reached, skipping " +
                             path.filename().string());
            break;
        }
        std::string source;
        std::string error;
        if (!read_script(path, source, error)) {
            errors.push_back(std::move(error));
            continue;
        }
        if (source.empty()) continue;
        if (total + source.size() > kMaxTotalSize) {
            errors.push_back("autoexecute: total size limit reached, skipping " +
                             path.filename().string());
            break;
        }
        total += source.size();
        Script script;
        script.origin = Origin::Autoexecute;
        script.name = path.filename().string();
        script.chunkname = "=Autoexecute/" + script.name;
        script.source = std::move(source);
        scripts.push_back(std::move(script));
    }
    return scripts;
}

void Runtime::on_teleport_begin() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ == Phase::InGame) {
        std::erase_if(pending_, [](const Script& script) {
            return script.origin == Origin::Autoexecute;
        });
    }
    phase_ = Phase::Teleporting;
}

void Runtime::on_leave_begin() { on_teleport_begin(); }

DispatchReport Runtime::on_game_loaded(const SubmitFn& submit) {
    return dispatch(submit, true);
}

DispatchReport Runtime::retry_pending(const SubmitFn& submit) {
    return dispatch(submit, false);
}

DispatchReport Runtime::dispatch(const SubmitFn& submit, bool begin_session) {
    DispatchReport report;
    if (!submit) {
        report.errors.push_back("autoexecute: no submit function is wired");
        return report;
    }
    bool collect = false;
    std::string directory;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        report.generation = generation_;
        if (dispatching_) {
            report.errors.push_back("autoexecute: dispatch already in progress");
            report.remaining = pending_.size();
            return report;
        }
        if (begin_session && phase_ == Phase::InGame && pending_.empty()) {
            report.already_dispatched = true;
            return report;
        }
        if (!begin_session && phase_ != Phase::InGame) {
            report.remaining = pending_.size();
            return report;
        }
        dispatching_ = true;
        collect = begin_session && phase_ != Phase::InGame;
        if (collect) {
            phase_ = Phase::InGame;
            report.generation = ++generation_;
            directory = directory_;
        }
    }
    std::vector<Script> scanned;
    if (collect) scanned = scan_directory(directory, report.errors);
    std::deque<Script> batch;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (collect && (phase_ != Phase::InGame ||
                        generation_ != report.generation)) {
            dispatching_ = false;
            report.remaining = pending_.size() + teleport_queue_.size();
            report.errors.push_back(
                "autoexecute: session ended before dispatch");
            return report;
        }
        if (collect) {
            for (Script& script : scanned)
                pending_.push_back(std::move(script));
            std::size_t index = 0;
            while (!teleport_queue_.empty()) {
                Script script;
                script.origin = Origin::Teleport;
                script.name = "queue_on_teleport";
                script.chunkname =
                    "=queue_on_teleport[" + std::to_string(++index) + "]";
                script.source = std::move(teleport_queue_.front());
                teleport_queue_.pop_front();
                pending_.push_back(std::move(script));
            }
            teleport_bytes_ = 0;
        }
        batch.swap(pending_);
    }
    std::size_t submitted = 0;
    while (!batch.empty()) {
        std::string error;
        if (!submit(batch.front(), error)) {
            if (error.empty())
                error = "autoexecute: submit failed for " + batch.front().name;
            report.errors.push_back(std::move(error));
            break;
        }
        batch.pop_front();
        ++submitted;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        report.submitted = submitted;
        report.remaining = batch.size() + pending_.size();
        while (!batch.empty()) {
            pending_.push_front(std::move(batch.back()));
            batch.pop_back();
        }
        dispatching_ = false;
    }
    return report;
}

Status Runtime::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Status status;
    status.phase = phase_;
    status.generation = generation_;
    status.directory = directory_;
    status.teleport_queued = teleport_queue_.size();
    status.teleport_bytes = teleport_bytes_;
    status.pending = pending_.size();
    status.dispatching = dispatching_;
    return status;
}

void Runtime::reset(bool clear_directory) {
    std::lock_guard<std::mutex> lock(mutex_);
    phase_ = Phase::Idle;
    teleport_queue_.clear();
    teleport_bytes_ = 0;
    pending_.clear();
    if (clear_directory) directory_.clear();
}

Runtime& runtime() {
    static Runtime instance;
    return instance;
}

void configure_storage_root(std::string root) {
    runtime().configure_storage_root(std::move(root));
}

bool queue_teleport(std::string_view source) {
    return runtime().queue_teleport(source);
}

void clear_teleport() { runtime().clear_teleport(); }

void on_teleport_begin() { runtime().on_teleport_begin(); }

void on_leave_begin() { runtime().on_leave_begin(); }

DispatchReport on_game_loaded(const SubmitFn& submit) {
    return runtime().on_game_loaded(submit);
}

Status status() { return runtime().status(); }

}

namespace r744 {

bool queue_teleport_script(std::string_view source) {
    return autoexec::queue_teleport(source);
}

void clear_teleport_scripts() { autoexec::clear_teleport(); }

}
