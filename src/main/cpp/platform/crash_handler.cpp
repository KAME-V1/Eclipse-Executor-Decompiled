#include "crash_handler.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <unwind.h>
#include <utility>
#include <vector>

extern "C" {
__attribute__((weak)) int r747_crash_format_sidecar(unsigned char* out,
                                                     std::size_t cap);
}

namespace r744::crash {
namespace {

constexpr std::size_t kMaxDirectory = 1024;
constexpr std::size_t kMaxSidecar = 16384;
constexpr std::size_t kMaxMaps = 512 * 1024;
constexpr std::size_t kAltStackSize = 64 * 1024;
constexpr int kSignals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGILL,
                            SIGFPE,  SIGTRAP, SIGSYS};

std::mutex g_mutex;
bool g_installed = false;
std::string g_directory;
std::map<std::string, std::string> g_notes;
std::map<std::string, unsigned long long> g_counts;

char g_directory_buffer[kMaxDirectory] = {};
std::atomic<std::size_t> g_directory_length{0};
char g_sidecar_buffers[2][kMaxSidecar] = {};
std::size_t g_sidecar_lengths[2] = {0, 0};
std::atomic<int> g_sidecar_index{0};
char g_maps_buffer[kMaxMaps] = {};
std::atomic<std::size_t> g_maps_length{0};
std::atomic<bool> g_handling{false};
struct sigaction g_previous[64] = {};
bool g_have_previous[64] = {};
alignas(16) unsigned char g_alt_stack[kAltStackSize] = {};

std::size_t append(char* out, std::size_t cap, std::size_t length,
                   const char* text, std::size_t count) {
    if (length >= cap) return length;
    std::size_t take = std::min(count, cap - length);
    std::memcpy(out + length, text, take);
    return length + take;
}

std::size_t append_text(char* out, std::size_t cap, std::size_t length,
                        const char* text) {
    return append(out, cap, length, text, std::strlen(text));
}

std::size_t append_unsigned(char* out, std::size_t cap, std::size_t length,
                            unsigned long long value, unsigned base = 10) {
    char digits[32];
    std::size_t count = 0;
    if (value == 0) digits[count++] = '0';
    while (value != 0) {
        unsigned digit = static_cast<unsigned>(value % base);
        digits[count++] = static_cast<char>(digit < 10 ? '0' + digit
                                                       : 'a' + digit - 10);
        value /= base;
    }
    while (count != 0) {
        char digit = digits[--count];
        length = append(out, cap, length, &digit, 1);
    }
    return length;
}

std::size_t append_signed(char* out, std::size_t cap, std::size_t length,
                          long long value) {
    if (value < 0) {
        length = append_text(out, cap, length, "-");
        return append_unsigned(out, cap, length,
                               static_cast<unsigned long long>(-(value + 1)) + 1);
    }
    return append_unsigned(out, cap, length,
                           static_cast<unsigned long long>(value));
}

std::size_t append_hex(char* out, std::size_t cap, std::size_t length,
                       unsigned long long value) {
    length = append_text(out, cap, length, "0x");
    return append_unsigned(out, cap, length, value, 16);
}

void write_all(int fd, const char* data, std::size_t length) {
    while (length != 0) {
        ssize_t written = ::write(fd, data, length);
        if (written < 0) {
            if (errno == EINTR) continue;
            return;
        }
        data += written;
        length -= static_cast<std::size_t>(written);
    }
}

const char* signal_name(int signal) {
    switch (signal) {
        case SIGSEGV: return "SIGSEGV";
        case SIGABRT: return "SIGABRT";
        case SIGBUS: return "SIGBUS";
        case SIGILL: return "SIGILL";
        case SIGFPE: return "SIGFPE";
        case SIGTRAP: return "SIGTRAP";
        case SIGSYS: return "SIGSYS";
        default: return "SIGUNKNOWN";
    }
}

struct FrameState {
    uintptr_t frames[64] = {};
    std::size_t count = 0;
};

_Unwind_Reason_Code collect_frame(_Unwind_Context* context, void* data) {
    auto* state = static_cast<FrameState*>(data);
    uintptr_t ip = _Unwind_GetIP(context);
    if (ip != 0 && state->count < 64) state->frames[state->count++] = ip;
    return state->count < 64 ? _URC_NO_REASON : _URC_END_OF_STACK;
}

std::size_t build_path(char* out, std::size_t cap, long long seconds,
                       long pid, int signal, const char* extension) {
    std::size_t length = 0;
    std::size_t directory_length =
        g_directory_length.load(std::memory_order_acquire);
    length = append(out, cap, length, g_directory_buffer,
                    std::min(directory_length, kMaxDirectory));
    if (length == 0 || out[length - 1] != '/')
        length = append_text(out, cap, length, "/");
    length = append_text(out, cap, length, "crash-");
    length = append_signed(out, cap, length, seconds);
    length = append_text(out, cap, length, "-");
    length = append_signed(out, cap, length, pid);
    length = append_text(out, cap, length, "-");
    length = append_text(out, cap, length, signal_name(signal));
    length = append_text(out, cap, length, extension);
    if (length < cap) out[length] = '\0';
    return length;
}

bool write_dump(int signal, int code, uintptr_t fault, void* context,
                char* path_out, std::size_t path_cap) {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    long pid = static_cast<long>(getpid());
    long tid = static_cast<long>(syscall(SYS_gettid));

    char dump_path[kMaxDirectory + 128] = {};
    build_path(dump_path, sizeof(dump_path), now.tv_sec, pid, signal, ".dmp");
    int fd = ::open(dump_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0 && errno == EEXIST) {
        build_path(dump_path, sizeof(dump_path), now.tv_sec, tid, signal,
                   ".dmp");
        fd = ::open(dump_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    }
    if (fd < 0) return false;
    if (path_out && path_cap != 0) {
        std::size_t length = std::strlen(dump_path);
        std::size_t take = std::min(length, path_cap - 1);
        std::memcpy(path_out, dump_path, take);
        path_out[take] = '\0';
    }

    char line[512];
    auto emit = [&](std::size_t length) { write_all(fd, line, length); };
    std::size_t length = 0;
    length = append_text(line, sizeof(line), length,
                         "eclipse-minidump-lite format=1\nsignal=");
    length = append_text(line, sizeof(line), length, signal_name(signal));
    length = append_text(line, sizeof(line), length, " (");
    length = append_signed(line, sizeof(line), length, signal);
    length = append_text(line, sizeof(line), length, ")\ncode=");
    length = append_signed(line, sizeof(line), length, code);
    length = append_text(line, sizeof(line), length, "\nfault=");
    length = append_hex(line, sizeof(line), length, fault);
    length = append_text(line, sizeof(line), length, "\npid=");
    length = append_signed(line, sizeof(line), length, pid);
    length = append_text(line, sizeof(line), length, "\ntid=");
    length = append_signed(line, sizeof(line), length, tid);
    length = append_text(line, sizeof(line), length, "\ntime=");
    length = append_signed(line, sizeof(line), length, now.tv_sec);
    length = append_text(line, sizeof(line), length, ".");
    length = append_signed(line, sizeof(line), length, now.tv_nsec);
    length = append_text(line, sizeof(line), length, "\n");
    emit(length);

    if (context) {
        auto* uc = static_cast<ucontext_t*>(context);
        length = append_text(line, sizeof(line), 0, "registers:\n");
        emit(length);
#if defined(__aarch64__)
        for (int i = 0; i < 31; ++i) {
            length = append_text(line, sizeof(line), 0, "x");
            length = append_signed(line, sizeof(line), length, i);
            length = append_text(line, sizeof(line), length, "=");
            length = append_hex(line, sizeof(line), length,
                                uc->uc_mcontext.regs[i]);
            length = append_text(line, sizeof(line), length, "\n");
            emit(length);
        }
        length = append_text(line, sizeof(line), 0, "pc=");
        length = append_hex(line, sizeof(line), length, uc->uc_mcontext.pc);
        length = append_text(line, sizeof(line), length, "\nsp=");
        length = append_hex(line, sizeof(line), length, uc->uc_mcontext.sp);
        length = append_text(line, sizeof(line), length, "\n");
        emit(length);
#elif defined(__x86_64__)
        const greg_t* regs = uc->uc_mcontext.gregs;
        const struct {
            const char* name;
            int index;
        } named[] = {{"rip", REG_RIP}, {"rsp", REG_RSP}, {"rbp", REG_RBP},
                     {"rax", REG_RAX}, {"rbx", REG_RBX}, {"rcx", REG_RCX},
                     {"rdx", REG_RDX}, {"rsi", REG_RSI}, {"rdi", REG_RDI}};
        for (const auto& reg : named) {
            length = append_text(line, sizeof(line), 0, reg.name);
            length = append_text(line, sizeof(line), length, "=");
            length = append_hex(line, sizeof(line), length,
                                static_cast<unsigned long long>(regs[reg.index]));
            length = append_text(line, sizeof(line), length, "\n");
            emit(length);
        }
#else
        (void)uc;
#endif
    }

    FrameState frames;
    if (signal == 0) {
        _Unwind_Backtrace(collect_frame, &frames);
    } else if (context) {
#if defined(__aarch64__)
        auto* uc = static_cast<ucontext_t*>(context);
        if (uc->uc_mcontext.pc != 0)
            frames.frames[frames.count++] = uc->uc_mcontext.pc;
        if (uc->uc_mcontext.regs[30] != 0 &&
            uc->uc_mcontext.regs[30] != uc->uc_mcontext.pc)
            frames.frames[frames.count++] = uc->uc_mcontext.regs[30];
        uintptr_t stack_low = uc->uc_mcontext.sp;
        uintptr_t stack_high = stack_low + (8u << 20);
        uintptr_t fp = uc->uc_mcontext.regs[29];
        for (int depth = 0; depth < 32 && frames.count < 64; ++depth) {
            if (fp < stack_low || fp + 16 > stack_high || (fp & 0xf) != 0)
                break;
            const uintptr_t* pair = reinterpret_cast<const uintptr_t*>(fp);
            uintptr_t next_fp = pair[0];
            uintptr_t return_address = pair[1];
            if (return_address != 0)
                frames.frames[frames.count++] = return_address;
            if (next_fp <= fp) break;
            fp = next_fp;
        }
#endif
    }
    length = append_text(line, sizeof(line), 0, "frames:\n");
    emit(length);
    for (std::size_t i = 0; i < frames.count; ++i) {
        length = append_text(line, sizeof(line), 0, "#");
        length = append_unsigned(line, sizeof(line), length, i);
        length = append_text(line, sizeof(line), length, " ");
        length = append_hex(line, sizeof(line), length, frames.frames[i]);
        length = append_text(line, sizeof(line), length, "\n");
        emit(length);
    }

    int sidecar_index = g_sidecar_index.load(std::memory_order_acquire);
    length = append_text(line, sizeof(line), 0, "notes=");
    emit(length);
    write_all(fd, g_sidecar_buffers[sidecar_index],
              g_sidecar_lengths[sidecar_index]);
    write_all(fd, "\nmaps:\n", 7);
    write_all(fd, g_maps_buffer,
              g_maps_length.load(std::memory_order_acquire));
    fsync(fd);
    ::close(fd);

    char sidecar_path[kMaxDirectory + 128] = {};
    build_path(sidecar_path, sizeof(sidecar_path), now.tv_sec, pid, signal,
               ".json");
    int sidecar = ::open(sidecar_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                         0600);
    if (sidecar < 0) return true;
    const char* base = std::strrchr(dump_path, '/');
    base = base ? base + 1 : dump_path;
    char json[kMaxSidecar + 512];
    length = 0;
    length = append_text(json, sizeof(json), length, "{\"signal\":\"");
    length = append_text(json, sizeof(json), length, signal_name(signal));
    length = append_text(json, sizeof(json), length, "\",\"code\":");
    length = append_signed(json, sizeof(json), length, code);
    length = append_text(json, sizeof(json), length, ",\"fault\":\"");
    length = append_hex(json, sizeof(json), length, fault);
    length = append_text(json, sizeof(json), length, "\",\"pid\":");
    length = append_signed(json, sizeof(json), length, pid);
    length = append_text(json, sizeof(json), length, ",\"tid\":");
    length = append_signed(json, sizeof(json), length, tid);
    length = append_text(json, sizeof(json), length, ",\"time\":");
    length = append_signed(json, sizeof(json), length, now.tv_sec);
    length = append_text(json, sizeof(json), length, ",\"dump\":\"");
    length = append_text(json, sizeof(json), length, base);
    length = append_text(json, sizeof(json), length,
                         "\",\"dump_written\":true,\"notes\":");
    length = append(json, sizeof(json), length,
                    g_sidecar_buffers[sidecar_index],
                    g_sidecar_lengths[sidecar_index]);
    length = append_text(json, sizeof(json), length, "}\n");
    write_all(sidecar, json, length);
    fsync(sidecar);
    ::close(sidecar);
    return true;
}

void handle_signal(int signal, siginfo_t* info, void* context) {
    if (!g_handling.exchange(true)) {
        uintptr_t fault =
            info ? reinterpret_cast<uintptr_t>(info->si_addr) : 0;
        write_dump(signal, info ? info->si_code : 0, fault, context, nullptr,
                   0);
    }
    if (signal >= 0 && signal < 64 && g_have_previous[signal]) {
        const struct sigaction& previous = g_previous[signal];
        if ((previous.sa_flags & SA_SIGINFO) && previous.sa_sigaction) {
            previous.sa_sigaction(signal, info, context);
            return;
        }
        if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN &&
            previous.sa_handler) {
            previous.sa_handler(signal);
            return;
        }
    }
    struct sigaction action {};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigaction(signal, &action, nullptr);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, signal);
    sigprocmask(SIG_UNBLOCK, &set, nullptr);
    raise(signal);
    _exit(128 + signal);
}

std::string json_escape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out += '"';
    for (char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    const char* hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(c >> 4) & 0xf];
                    out += hex[c & 0xf];
                } else {
                    out += c;
                }
        }
    }
    out += '"';
    return out;
}

std::string render_notes_locked() {
    std::string out = "{";
    bool first = true;
    for (const auto& [key, value] : g_notes) {
        if (!first) out += ',';
        first = false;
        out += json_escape(key);
        out += ':';
        out += json_escape(value);
    }
    for (const auto& [key, value] : g_counts) {
        if (!first) out += ',';
        first = false;
        out += json_escape(key);
        out += ':';
        out += std::to_string(value);
    }
    out += '}';
    return out;
}

void publish_sidecar_locked() {
    std::string rendered = render_notes_locked();
    if (r747_crash_format_sidecar) {
        std::array<unsigned char, 4096> extra{};
        int length = r747_crash_format_sidecar(extra.data(), extra.size());
        if (length > 0) {
            std::size_t take = std::min<std::size_t>(
                static_cast<std::size_t>(length), extra.size());
            std::string text(reinterpret_cast<const char*>(extra.data()), take);
            if (!text.empty() && text.front() == '{') rendered = text;
        }
    }
    int next = 1 - g_sidecar_index.load(std::memory_order_relaxed);
    std::size_t length = std::min(rendered.size(), kMaxSidecar - 1);
    std::memcpy(g_sidecar_buffers[next], rendered.data(), length);
    g_sidecar_buffers[next][length] = '\0';
    g_sidecar_lengths[next] = length;
    g_sidecar_index.store(next, std::memory_order_release);
}

void set_directory_buffer_locked(const std::string& directory) {
    std::size_t length = std::min(directory.size(), kMaxDirectory - 1);
    g_directory_length.store(0, std::memory_order_release);
    std::memcpy(g_directory_buffer, directory.data(), length);
    g_directory_buffer[length] = '\0';
    g_directory_length.store(length, std::memory_order_release);
}

}

std::string Installation::summary() const {
    return std::string(installed ? "code=0; crash handler installed in "
                                 : "code=1; ") +
           (installed ? directory : detail);
}

Installation install(std::string_view directory) {
    if (directory.empty() || directory.size() >= kMaxDirectory)
        return {false, {}, "crash directory is empty or too long"};
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (!std::filesystem::is_directory(directory, ec))
        return {false, std::string(directory),
                "crash directory is not writable"};
    if (::access(std::string(directory).c_str(), W_OK) != 0)
        return {false, std::string(directory),
                "crash directory is not writable"};

    std::lock_guard<std::mutex> lock(g_mutex);
    bool first = !g_installed;
    g_directory = directory;
    set_directory_buffer_locked(g_directory);
    publish_sidecar_locked();
    if (first) {
        stack_t stack{};
        stack.ss_sp = g_alt_stack;
        stack.ss_size = sizeof(g_alt_stack);
        sigaltstack(&stack, nullptr);
        for (int signal : kSignals) {
            struct sigaction action {};
            action.sa_sigaction = handle_signal;
            action.sa_flags = SA_SIGINFO | SA_ONSTACK;
            sigemptyset(&action.sa_mask);
            for (int other : kSignals) sigaddset(&action.sa_mask, other);
            struct sigaction previous {};
            if (sigaction(signal, &action, &previous) == 0 &&
                signal >= 0 && signal < 64) {
                g_previous[signal] = previous;
                g_have_previous[signal] = true;
            }
        }
        g_installed = true;
    }
    prune_dumps(directory, 10);
    refresh_maps();
    return {true, g_directory,
            first ? "installed" : "already installed; directory updated"};
}

bool installed() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_installed;
}

std::string directory() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_directory;
}

namespace {
void append_breadcrumb_locked(std::string_view key, std::string_view value) {
    char line[1200];
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    std::size_t length = append_signed(line, sizeof(line), 0, now.tv_sec);
    length = append_text(line, sizeof(line), length, " ");
    length = append(line, sizeof(line), length, key.data(), key.size());
    length = append_text(line, sizeof(line), length, ": ");
    length = append(line, sizeof(line), length, value.data(), value.size());
    length = append_text(line, sizeof(line), length, "\n");
    std::string paths[4];
    std::size_t count = 0;
    if (!g_directory.empty()) {
        std::filesystem::path parent =
            std::filesystem::path(g_directory).parent_path();
        if (!parent.empty())
            paths[count++] = (parent / "crash.txt").string();
    }
    paths[count++] =
        "/storage/emulated/0/Android/data/com.roblox.client/files/crash.txt";
    paths[count++] = "/storage/emulated/0/Eclipse/crash.txt";
    paths[count++] = "/storage/emulated/0/Download/Eclipse-crash.txt";
    for (std::size_t i = 0; i < count; ++i) {
        bool duplicate = false;
        for (std::size_t j = 0; j < i; ++j)
            duplicate = duplicate || paths[j] == paths[i];
        if (duplicate) continue;
        std::error_code ec;
        std::filesystem::create_directories(
            std::filesystem::path(paths[i]).parent_path(), ec);
        int fd = ::open(paths[i].c_str(),
                        O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd < 0) continue;
        write_all(fd, line, length);
        ::fsync(fd);
        ::close(fd);
        std::string dir =
            std::filesystem::path(paths[i]).parent_path().string();
        int dir_fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
        if (dir_fd >= 0) {
            ::fsync(dir_fd);
            ::close(dir_fd);
        }
    }
}
}

void note(std::string_view key, std::string_view value) {
    if (key.empty() || key.size() > 64 || value.size() > 1024) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_notes[std::string(key)] = value;
    publish_sidecar_locked();
    append_breadcrumb_locked(key, value);
}

void note_count(std::string_view key, unsigned long long delta) {
    if (key.empty() || key.size() > 64) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_counts[std::string(key)] += delta;
    publish_sidecar_locked();
}

std::string notes_json() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return render_notes_locked();
}

void refresh_maps() {
    int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    std::size_t length = 0;
    while (length < kMaxMaps - 1) {
        ssize_t count = ::read(fd, g_maps_buffer + length,
                               kMaxMaps - 1 - length);
        if (count < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (count == 0) break;
        length += static_cast<std::size_t>(count);
    }
    ::close(fd);
    g_maps_buffer[length] = '\0';
    g_maps_length.store(length, std::memory_order_release);
}

void prune_dumps(const std::filesystem::path& directory, std::size_t keep) {
    std::error_code ec;
    struct Record {
        std::filesystem::path dump;
        std::filesystem::file_time_type modified;
    };
    std::vector<Record> records;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory, ec)) {
        if (ec) return;
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".dmp")
            continue;
        records.push_back({entry.path(), entry.last_write_time(ec)});
    }
    if (records.size() <= keep) return;
    std::sort(records.begin(), records.end(),
              [](const Record& a, const Record& b) {
                  return a.modified > b.modified;
              });
    for (std::size_t i = keep; i < records.size(); ++i) {
        std::filesystem::path sidecar = records[i].dump;
        sidecar.replace_extension(".json");
        std::filesystem::remove(records[i].dump, ec);
        std::filesystem::remove(sidecar, ec);
    }
}

bool write_test_dump(std::string& path, std::string& error) {
    path.clear();
    error.clear();
    if (!installed()) {
        error = "crash handler is not installed";
        return false;
    }
    refresh_maps();
    char buffer[kMaxDirectory + 128] = {};
    if (!write_dump(0, 0, 0, nullptr, buffer, sizeof(buffer))) {
        error = "could not write test dump";
        return false;
    }
    path = buffer;
    return true;
}

bool crash_test_available() { return installed(); }

void crash_test() { raise(SIGABRT); }

}
