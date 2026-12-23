#include "platform_runtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <utility>

#ifdef __ANDROID__
#include <jni.h>
#endif

#include <fcntl.h>
#include <unistd.h>

extern "C" {
__attribute__((weak)) int r747_security_class_blacklisted(const uint8_t*,
                                                          std::size_t);
__attribute__((weak)) int r747_security_class_has_blocked_members(
    const uint8_t*, std::size_t);
__attribute__((weak)) int r747_security_member_blocked(const uint8_t*,
                                                       std::size_t,
                                                       const uint8_t*,
                                                       std::size_t);
__attribute__((weak)) int r747_security_cclosure_name_blocked(const uint8_t*,
                                                              std::size_t);
__attribute__((weak)) int r747_security_taint_closure(uint64_t);
__attribute__((weak)) int r747_security_taint_proto(uint64_t);
__attribute__((weak)) int r747_security_taint_thread(uint64_t);
__attribute__((weak)) int r747_security_is_closure_tainted(uint64_t);
__attribute__((weak)) int r747_security_is_proto_tainted(uint64_t);
__attribute__((weak)) int r747_security_is_thread_tainted(uint64_t);
__attribute__((weak)) int r747_security_has_taints();
__attribute__((weak)) int r747_security_clear_taints();
__attribute__((weak)) int r747_security_lookup_kind(const uint8_t*, std::size_t,
                                                    const uint8_t*, std::size_t,
                                                    uint64_t);
}

namespace r744 {
namespace {

bool read_raw(uintptr_t address, void* output, std::size_t size,
              const MemoryView* view) {
    if (!address || !output) return false;
    if (view && !view->contains(address, size)) return false;
    std::memcpy(output, reinterpret_cast<const void*>(address), size);
    return true;
}

template <typename T>
bool read_raw(uintptr_t address, T& value, const MemoryView* view) {
    return read_raw(address, &value, sizeof(T), view);
}

bool read_libcxx_string(uintptr_t address, std::string_view& name,
                        std::string& storage, const MemoryView* view,
                        std::size_t max_size) {
    uint8_t first = 0;
    if (!read_raw(address, first, view)) return false;
    std::size_t size = 0;
    uintptr_t data = 0;
    if ((first & 1) == 0) {
        size = first >> 1;
        data = address + 1;
        if (size > 22) return false;
    } else {
        uint64_t long_size = 0;
        uintptr_t long_data = 0;
        if (!read_raw(address + 8, long_size, view) ||
            !read_raw(address + 16, long_data, view))
            return false;
        if (long_size > max_size) return false;
        size = static_cast<std::size_t>(long_size);
        data = long_data;
    }
    if (size > max_size || (size && !data)) return false;
    if (view && size && !view->contains(data, size)) return false;
    storage.assign(reinterpret_cast<const char*>(data), size);
    name = storage;
    return true;
}

std::mutex& console_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::function<void(std::string_view)>& console_sink() {
    static std::function<void(std::string_view)> sink;
    return sink;
}

bool parse_hex(std::string_view text, uintptr_t& value) {
    if (text.empty() || text.size() > 16) return false;
    uintptr_t result = 0;
    for (char c : text) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
        else return false;
        result = (result << 4) | digit;
    }
    value = result;
    return true;
}

}

MemoryView::MemoryView(std::vector<MemoryRange> ranges) {
    std::string error;
    assign(std::move(ranges), error);
}

bool MemoryView::assign(std::vector<MemoryRange> ranges, std::string& error) {
    error.clear();
    if (ranges.size() > kMaxMemoryRanges) {
        error = "memory snapshot has too many ranges";
        return false;
    }
    std::sort(ranges.begin(), ranges.end(),
              [](const MemoryRange& a, const MemoryRange& b) {
                  return a.begin < b.begin;
              });
    std::vector<MemoryRange> merged;
    merged.reserve(ranges.size());
    for (const MemoryRange& range : ranges) {
        if (range.empty()) continue;
        if (!merged.empty() && range.begin <= merged.back().end) {
            merged.back().end = std::max(merged.back().end, range.end);
        } else {
            merged.push_back(range);
        }
    }
    ranges_ = std::move(merged);
    return true;
}

bool MemoryView::contains(uintptr_t address, std::size_t size) const {
    if (!address || !size || ranges_.empty()) return false;
    if (size > UINTPTR_MAX - address) return false;
    uintptr_t end = address + size;
    auto it = std::upper_bound(
        ranges_.begin(), ranges_.end(), address,
        [](uintptr_t value, const MemoryRange& range) {
            return value < range.begin;
        });
    if (it == ranges_.begin()) return false;
    --it;
    return it->begin <= address && end <= it->end;
}

bool MemoryView::copy(uintptr_t address, void* output, std::size_t size) const {
    if (!size) return true;
    if (!output || !contains(address, size)) return false;
    std::memcpy(output, reinterpret_cast<const void*>(address), size);
    return true;
}

void MemoryView::clear() {
    ranges_.clear();
    refreshable_ = false;
}

bool parse_maps_snapshot(std::string_view maps, MapsAccess access,
                         MemoryView& view, std::string& error) {
    error.clear();
    std::vector<MemoryRange> ranges;
    std::size_t pos = 0;
    while (pos < maps.size()) {
        std::size_t line_end = maps.find('\n', pos);
        if (line_end == std::string_view::npos) line_end = maps.size();
        std::string_view line = maps.substr(pos, line_end - pos);
        pos = line_end + 1;
        std::size_t dash = line.find('-');
        if (dash == std::string_view::npos) continue;
        std::size_t space = line.find(' ', dash);
        if (space == std::string_view::npos) continue;
        uintptr_t begin = 0;
        uintptr_t end = 0;
        if (!parse_hex(line.substr(0, dash), begin) ||
            !parse_hex(line.substr(dash + 1, space - dash - 1), end))
            continue;
        std::size_t perms = space + 1;
        while (perms < line.size() && line[perms] == ' ') ++perms;
        if (perms + 4 > line.size()) continue;
        bool readable = line[perms] == 'r';
        bool writable = line[perms + 1] == 'w';
        if (access == MapsAccess::Readable ? !readable : !writable) continue;
        if (begin < end) ranges.push_back({begin, end});
        if (ranges.size() > kMaxMemoryRanges) {
            error = "memory snapshot has too many ranges";
            return false;
        }
    }
    if (ranges.empty()) {
        error = "memory snapshot is empty";
        return false;
    }
    if (!view.assign(std::move(ranges), error)) return false;
    view.set_refreshable(true);
    return true;
}

namespace {

bool capture_memory(MapsAccess access, MemoryView& view, std::string& error) {
    error.clear();
    int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        error = "memory snapshot is unavailable";
        return false;
    }
    std::string maps;
    std::array<char, 0x10000> buffer{};
    for (;;) {
        ssize_t count = ::read(fd, buffer.data(), buffer.size());
        if (count < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            error = "memory snapshot read failed";
            return false;
        }
        if (count == 0) break;
        maps.append(buffer.data(), static_cast<std::size_t>(count));
        if (maps.size() > 0x4000000) {
            ::close(fd);
            error = "memory snapshot is too large";
            return false;
        }
    }
    ::close(fd);
    return parse_maps_snapshot(maps, access, view, error);
}

struct CachedMemory {
    std::shared_ptr<const MemoryView> readable;
    std::shared_ptr<const MemoryView> writable;
    std::chrono::steady_clock::time_point readable_at{};
    std::chrono::steady_clock::time_point writable_at{};
    std::mutex mutex;
};

CachedMemory& cached_memory() {
    static CachedMemory cache;
    return cache;
}

}

bool capture_readable_memory(MemoryView& view, std::string& error) {
    return capture_memory(MapsAccess::Readable, view, error);
}

bool capture_writable_memory(MemoryView& view, std::string& error) {
    return capture_memory(MapsAccess::Writable, view, error);
}

std::shared_ptr<const MemoryView> capture_cached_readable_memory(bool writable) {
    CachedMemory& cache = cached_memory();
    std::lock_guard<std::mutex> lock(cache.mutex);
    auto now = std::chrono::steady_clock::now();
    auto& slot = writable ? cache.writable : cache.readable;
    auto& at = writable ? cache.writable_at : cache.readable_at;
    if (slot && now - at < std::chrono::milliseconds(250)) return slot;
    auto view = std::make_shared<MemoryView>();
    std::string error;
    bool ok = writable ? capture_writable_memory(*view, error)
                       : capture_readable_memory(*view, error);
    if (!ok) return slot;
    slot = view;
    at = now;
    return slot;
}

void invalidate_cached_memory() {
    CachedMemory& cache = cached_memory();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.readable.reset();
    cache.writable.reset();
    cache.readable_at = {};
    cache.writable_at = {};
}

bool class_name(uintptr_t instance, std::string_view& name,
                std::string& storage, const MemoryView* view) {
    name = {};
    storage.clear();
    uintptr_t descriptor = 0;
    if (!read_raw(instance + 0x18, descriptor, view) || !descriptor)
        return false;
    return read_libcxx_string(descriptor + 8, name, storage, view, 256);
}

bool under_core_container(uintptr_t instance, const MemoryView& view) {
    uintptr_t current = instance;
    for (int depth = 0; depth < 64 && current; ++depth) {
        std::string_view name;
        std::string storage;
        if (!class_name(current, name, storage, &view)) return false;
        if (name == "CoreGui" || name == "CorePackages" ||
            name == "RobloxPluginGuiService")
            return true;
        uintptr_t parent = 0;
        if (!read_raw(current + 0x60, parent, &view)) return false;
        if (parent == current) return false;
        current = parent;
    }
    return false;
}

bool game_ancestry(uintptr_t instance, const MemoryView& view,
                   GameAncestry& ancestry) {
    ancestry = {};
    std::string_view name;
    std::string storage;
    if (!class_name(instance, name, storage, &view)) return false;
    ancestry.class_name = storage;
    uintptr_t parent = 0;
    if (read_raw(instance + 0x60, parent, &view) && parent &&
        parent != instance) {
        ancestry.parent = parent;
        std::string_view parent_name;
        std::string parent_storage;
        if (class_name(parent, parent_name, parent_storage, &view))
            ancestry.parent_class_name = parent_storage;
    }
    ancestry.under_core = under_core_container(instance, view);
    ancestry.valid = true;
    return true;
}

void set_console_sink(std::function<void(std::string_view)> sink) {
    std::lock_guard<std::mutex> lock(console_mutex());
    console_sink() = std::move(sink);
}

void console_line(std::string_view line) {
    std::function<void(std::string_view)> sink;
    {
        std::lock_guard<std::mutex> lock(console_mutex());
        sink = console_sink();
    }
    if (sink) {
        sink(line);
        return;
    }
    std::fwrite(line.data(), 1, line.size(), stderr);
    if (line.empty() || line.back() != '\n') std::fputc('\n', stderr);
}

bool is_equivalent(const std::filesystem::path& left,
                   const std::filesystem::path& right) {
    std::error_code error;
    if (std::filesystem::equivalent(left, right, error)) return true;
    error.clear();
    auto a = std::filesystem::weakly_canonical(left, error);
    if (error) return false;
    error.clear();
    auto b = std::filesystem::weakly_canonical(right, error);
    return !error && a == b;
}

bool remove_emptied(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_directory(path, error)) return false;
    error.clear();
    if (!std::filesystem::is_empty(path, error) || error) return false;
    return std::filesystem::remove(path, error) && !error;
}

bool move_across_filesystems(const std::filesystem::path& from,
                             const std::filesystem::path& to,
                             std::error_code& error, std::size_t max_bytes) {
    error.clear();
    if (is_equivalent(from, to)) return true;
    std::filesystem::rename(from, to, error);
    if (!error) return true;
    if (error != std::errc::cross_device_link) return false;
    error.clear();
    if (!std::filesystem::is_regular_file(from, error) || error) {
        if (!error) error = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    auto size = std::filesystem::file_size(from, error);
    if (error) return false;
    if (max_bytes && size > max_bytes) {
        error = std::make_error_code(std::errc::file_too_large);
        return false;
    }
    auto parent = to.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, error);
        if (error) return false;
    }
    auto temporary = to;
    temporary += ".tmp";
    {
        std::ifstream input(from, std::ios::binary);
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!input || !output) {
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
        std::array<char, 0x10000> buffer{};
        std::size_t copied = 0;
        while (input) {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize count = input.gcount();
            if (count <= 0) break;
            output.write(buffer.data(), count);
            copied += static_cast<std::size_t>(count);
            if (!output || (max_bytes && copied > max_bytes)) {
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
                error = std::make_error_code(
                    max_bytes && copied > max_bytes
                        ? std::errc::file_too_large
                        : std::errc::io_error);
                return false;
            }
        }
        output.flush();
        if (!output || copied != size) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            error = std::make_error_code(std::errc::io_error);
            return false;
        }
    }
    std::filesystem::rename(temporary, to, error);
    if (error) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
    }
    std::filesystem::remove(from, error);
    return !error;
}

namespace dialog_json {
namespace {

struct Reader {
    std::string_view text;
    std::size_t pos = 0;

    void skip() {
        while (pos < text.size() &&
               (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' ||
                text[pos] == '\r'))
            ++pos;
    }
    bool consume(char c) {
        skip();
        if (pos < text.size() && text[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }
    bool literal(std::string_view word) {
        skip();
        if (text.substr(pos, word.size()) == word) {
            pos += word.size();
            return true;
        }
        return false;
    }
    bool hex4(uint32_t& value) {
        if (pos + 4 > text.size()) return false;
        value = 0;
        for (int i = 0; i < 4; ++i) {
            char c = text[pos++];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    static void append_utf8(std::string& output, uint32_t cp) {
        if (cp < 0x80) {
            output.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            output.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            output.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp < 0x10000) {
            output.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            output.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else {
            output.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            output.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }
    bool string(std::string& output) {
        skip();
        if (pos >= text.size() || text[pos] != '"') return false;
        ++pos;
        output.clear();
        while (pos < text.size()) {
            char c = text[pos++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                output.push_back(c);
                continue;
            }
            if (pos >= text.size()) return false;
            char escape = text[pos++];
            switch (escape) {
                case '"': output.push_back('"'); break;
                case '\\': output.push_back('\\'); break;
                case '/': output.push_back('/'); break;
                case 'b': output.push_back('\b'); break;
                case 'f': output.push_back('\f'); break;
                case 'n': output.push_back('\n'); break;
                case 'r': output.push_back('\r'); break;
                case 't': output.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (pos + 2 > text.size() || text[pos] != '\\' ||
                            text[pos + 1] != 'u')
                            return false;
                        pos += 2;
                        uint32_t low = 0;
                        if (!hex4(low) || low < 0xdc00 || low > 0xdfff)
                            return false;
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                        return false;
                    }
                    append_utf8(output, cp);
                    break;
                }
                default: return false;
            }
            if (output.size() > 0x1000000) return false;
        }
        return false;
    }
    bool skip_value(int depth = 0) {
        if (depth > 32) return false;
        skip();
        if (pos >= text.size()) return false;
        char c = text[pos];
        if (c == '"') {
            std::string ignored;
            return string(ignored);
        }
        if (c == '{') {
            ++pos;
            if (consume('}')) return true;
            for (;;) {
                std::string key;
                if (!string(key) || !consume(':') || !skip_value(depth + 1))
                    return false;
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos;
            if (consume(']')) return true;
            for (;;) {
                if (!skip_value(depth + 1)) return false;
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (literal("true") || literal("false") || literal("null")) return true;
        std::size_t start = pos;
        while (pos < text.size() &&
               std::string_view("-+0123456789.eE").find(text[pos]) !=
                   std::string_view::npos)
            ++pos;
        return pos > start;
    }
    bool document(Document& output) {
        output = {};
        if (!consume('{')) return false;
        if (consume('}')) return true;
        for (;;) {
            std::string key;
            if (!string(key) || !consume(':')) return false;
            skip();
            if (pos < text.size() && text[pos] == '"') {
                std::string value;
                if (!string(value)) return false;
                output.strings[key] = value;
                if (key == "name") output.name = value;
                if (key == "uri") output.uri = value;
            } else if (literal("true")) {
                output.booleans[key] = true;
                if (key == "folder") output.folder = true;
            } else if (literal("false")) {
                output.booleans[key] = false;
                if (key == "folder") output.folder = false;
            } else if (!skip_value()) {
                return false;
            }
            if (consume('}')) return true;
            if (!consume(',')) return false;
        }
    }
};

}

void append_string(std::string& output, std::string_view text) {
    output.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
            case '"': output += "\\\""; break;
            case '\\': output += "\\\\"; break;
            case '\b': output += "\\b"; break;
            case '\f': output += "\\f"; break;
            case '\n': output += "\\n"; break;
            case '\r': output += "\\r"; break;
            case '\t': output += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    output += buffer;
                } else {
                    output.push_back(static_cast<char>(c));
                }
        }
    }
    output.push_back('"');
}

Documents parse_documents(std::string_view json, Shape shape) {
    Documents result;
    Reader reader{json, 0};
    if (shape == Shape::Single) {
        Document document;
        if (!reader.document(document)) {
            result.error = "invalid document reply";
            return result;
        }
        result.items.push_back(std::move(document));
    } else {
        if (!reader.consume('[')) {
            result.error = "invalid document reply";
            return result;
        }
        if (!reader.consume(']')) {
            for (;;) {
                Document document;
                if (!reader.document(document)) {
                    result.error = "invalid document reply";
                    result.items.clear();
                    return result;
                }
                result.items.push_back(std::move(document));
                if (result.items.size() > 10000) {
                    result.error = "document reply has too many entries";
                    result.items.clear();
                    return result;
                }
                if (reader.consume(']')) break;
                if (!reader.consume(',')) {
                    result.error = "invalid document reply";
                    result.items.clear();
                    return result;
                }
            }
        }
    }
    reader.skip();
    if (reader.pos != json.size()) {
        result.error = "invalid document reply";
        result.items.clear();
        return result;
    }
    result.ok = true;
    return result;
}

}

namespace platform {
namespace {

std::atomic<void*> process_vm_slot{nullptr};

struct PlatformState {
    Backend backend;
    std::function<void(UiCommand, std::string_view, int)> observer;
    std::function<UiReply(UiCommand, std::string_view, std::string_view, int)>
        console_host;
    std::mutex mutex;
};

PlatformState& state() {
    static PlatformState value;
    return value;
}

struct RequestEntry {
    UiReceiver receiver;
    bool claimed = false;
    bool finished = false;
    UiReply reply;
};

struct Requests {
    std::unordered_map<uint64_t, RequestEntry> entries;
    uint64_t next_token = 1;
    std::mutex mutex;
};

Requests& requests() {
    static Requests value;
    return value;
}

Backend current_backend() {
    std::lock_guard<std::mutex> lock(state().mutex);
    return state().backend;
}

#ifdef __ANDROID__
JNIEnv* as_env(void* env) { return static_cast<JNIEnv*>(env); }

bool android_command(UiCommand command, std::string_view first,
                     std::string_view second, int flags, uint64_t token,
                     UiReply& reply) {
    jni::ThreadAttachment attachment;
    if (!attachment) return false;
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/NativeUserInterface");
    if (!clazz) return false;
    jmethodID method = env->GetStaticMethodID(
        static_cast<jclass>(clazz.get()), "command", "(I[B[BIJ)[B");
    if (!method) {
        jni::clear_exception(env);
        return false;
    }
    void* first_bytes = jni::make_byte_array(env, first);
    void* second_bytes = jni::make_byte_array(env, second);
    if (!first_bytes || !second_bytes) {
        jni::clear_exception(env);
        if (first_bytes) env->DeleteLocalRef(static_cast<jobject>(first_bytes));
        if (second_bytes)
            env->DeleteLocalRef(static_cast<jobject>(second_bytes));
        return false;
    }
    auto result = static_cast<jbyteArray>(env->CallStaticObjectMethod(
        static_cast<jclass>(clazz.get()), method, static_cast<jint>(command),
        static_cast<jbyteArray>(first_bytes),
        static_cast<jbyteArray>(second_bytes), static_cast<jint>(flags),
        static_cast<jlong>(token)));
    if (first_bytes) env->DeleteLocalRef(static_cast<jobject>(first_bytes));
    if (second_bytes) env->DeleteLocalRef(static_cast<jobject>(second_bytes));
    bool ok = false;
    if (result && !env->ExceptionCheck()) {
        std::string raw;
        if (jni::read_byte_array(env, result, raw, kMaxUiDocumentSize + 1) &&
            !raw.empty()) {
            reply.status = static_cast<uint8_t>(raw[0]);
            reply.payload = raw.substr(1);
            ok = true;
        }
    }
    jni::clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    return ok;
}

bool android_clipboard_write(std::string_view text, std::string& error) {
    jni::ThreadAttachment attachment;
    if (!attachment) {
        error = "clipboard is unavailable";
        return false;
    }
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/PlatformServices");
    jmethodID method = clazz ? env->GetStaticMethodID(
                                   static_cast<jclass>(clazz.get()),
                                   "setClipboard", "([B)Z")
                             : nullptr;
    if (!method) {
        jni::clear_exception(env);
        error = "clipboard is unavailable";
        return false;
    }
    void* bytes = jni::make_byte_array(env, text);
    if (!bytes) {
        jni::clear_exception(env);
        error = "clipboard write failed";
        return false;
    }
    jboolean ok = env->CallStaticBooleanMethod(
        static_cast<jclass>(clazz.get()), method,
        static_cast<jbyteArray>(bytes));
    if (bytes) env->DeleteLocalRef(static_cast<jobject>(bytes));
    if (jni::clear_exception(env) || !ok) {
        error = "clipboard write failed";
        return false;
    }
    return true;
}

bool android_clipboard_read(std::string& text, std::string& error) {
    jni::ThreadAttachment attachment;
    if (!attachment) {
        error = "clipboard is unavailable";
        return false;
    }
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/PlatformServices");
    jmethodID method = clazz ? env->GetStaticMethodID(
                                   static_cast<jclass>(clazz.get()),
                                   "getClipboard", "()[B")
                             : nullptr;
    if (!method) {
        jni::clear_exception(env);
        error = "clipboard is unavailable";
        return false;
    }
    auto result = static_cast<jbyteArray>(
        env->CallStaticObjectMethod(static_cast<jclass>(clazz.get()), method));
    bool ok = result && !env->ExceptionCheck() &&
              jni::read_byte_array(env, result, text, kMaxUiDocumentSize);
    jni::clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    if (!ok) error = "clipboard read failed";
    return ok;
}

bool android_focused(bool& focused, std::string& error) {
    jni::ThreadAttachment attachment;
    if (!attachment) {
        error = "UI bridge is unavailable";
        return false;
    }
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/NativeUserInterface");
    jmethodID method = clazz ? env->GetStaticMethodID(
                                   static_cast<jclass>(clazz.get()), "focused",
                                   "()I")
                             : nullptr;
    if (!method) {
        jni::clear_exception(env);
        error = "UI bridge is unavailable";
        return false;
    }
    jint value = env->CallStaticIntMethod(static_cast<jclass>(clazz.get()), method);
    if (jni::clear_exception(env) || value < 0) {
        error = "UI focus check failed";
        return false;
    }
    focused = value != 0;
    return true;
}

void android_cancel(uint64_t token) {
    jni::ThreadAttachment attachment;
    if (!attachment) return;
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/NativeUserInterface");
    if (!clazz) return;
    jmethodID method = env->GetStaticMethodID(
        static_cast<jclass>(clazz.get()), "cancel", "(J)V");
    if (method)
        env->CallStaticVoidMethod(static_cast<jclass>(clazz.get()), method,
                                  static_cast<jlong>(token));
    jni::clear_exception(env);
}

bool android_decode_image(std::string_view bytes,
                          std::vector<int32_t>& values, std::string& error) {
    jni::ThreadAttachment attachment;
    if (!attachment) {
        error = "image decoder is unavailable";
        return false;
    }
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/ImageDecoder");
    jmethodID method = clazz ? env->GetStaticMethodID(
                                   static_cast<jclass>(clazz.get()), "decode",
                                   "([B)[I")
                             : nullptr;
    if (!method) {
        jni::clear_exception(env);
        error = "image decoder is unavailable";
        return false;
    }
    void* input = jni::make_byte_array(env, bytes);
    if (!input) {
        jni::clear_exception(env);
        error = "image decode failed";
        return false;
    }
    auto result = static_cast<jintArray>(env->CallStaticObjectMethod(
        static_cast<jclass>(clazz.get()), method,
        static_cast<jbyteArray>(input)));
    if (input) env->DeleteLocalRef(static_cast<jobject>(input));
    bool ok = false;
    if (result && !env->ExceptionCheck()) {
        jsize length = env->GetArrayLength(result);
        if (length >= 2 && length <= static_cast<jsize>(kMaxImagePixels + 2)) {
            values.resize(static_cast<std::size_t>(length));
            env->GetIntArrayRegion(result, 0, length, values.data());
            ok = !env->ExceptionCheck();
        }
    }
    jni::clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    if (!ok) error = "image decode failed";
    return ok;
}

bool android_draw_emoji(char32_t codepoint, float size_px, std::string& buffer,
                        std::string& error) {
    if (!codepoint || codepoint > 0x10ffff ||
        (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
        !std::isfinite(size_px) || size_px <= 0.0f || size_px > 256.0f) {
        error = "emoji request is invalid";
        return false;
    }
    jni::ThreadAttachment attachment;
    if (!attachment) {
        error = "emoji renderer is unavailable";
        return false;
    }
    JNIEnv* env = as_env(attachment.env());
    jni::GlobalRef clazz = jni::find_class(env, "org/dev/runtime744/EmojiGlyphs");
    jmethodID method = clazz ? env->GetStaticMethodID(
                                   static_cast<jclass>(clazz.get()), "draw",
                                   "(IF)Ljava/nio/ByteBuffer;")
                             : nullptr;
    if (!method) {
        jni::clear_exception(env);
        error = "emoji renderer is unavailable";
        return false;
    }
    jobject result = env->CallStaticObjectMethod(
        static_cast<jclass>(clazz.get()), method,
        static_cast<jint>(codepoint), static_cast<jfloat>(size_px));
    bool ok = false;
    if (result && !env->ExceptionCheck()) {
        void* address = env->GetDirectBufferAddress(result);
        jlong capacity = env->GetDirectBufferCapacity(result);
        if (address && capacity > 0 && capacity <= 0x400000) {
            buffer.assign(static_cast<const char*>(address),
                          static_cast<std::size_t>(capacity));
            ok = true;
        }
    }
    jni::clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    if (!ok) error = "emoji render failed";
    return ok;
}
#endif

}

namespace jni {

void set_process_vm(void* vm) { process_vm_slot.store(vm); }
void* process_vm() { return process_vm_slot.load(); }

void* attach_env(bool& attached) {
    attached = false;
#ifdef __ANDROID__
    auto* vm = static_cast<JavaVM*>(process_vm());
    if (!vm) return nullptr;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK)
        return env;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    attached = true;
    return env;
#else
    return nullptr;
#endif
}

void detach_env(bool attached) {
#ifdef __ANDROID__
    if (!attached) return;
    auto* vm = static_cast<JavaVM*>(process_vm());
    if (vm) vm->DetachCurrentThread();
#else
    (void)attached;
#endif
}

ThreadAttachment::ThreadAttachment() { env_ = attach_env(attached_); }
ThreadAttachment::~ThreadAttachment() { detach_env(attached_); }

GlobalRef::~GlobalRef() { reset(); }
GlobalRef::GlobalRef(GlobalRef&& other) noexcept : ref_(other.release()) {}
GlobalRef& GlobalRef::operator=(GlobalRef&& other) noexcept {
    if (this != &other) reset(other.release());
    return *this;
}
void* GlobalRef::release() {
    void* ref = ref_;
    ref_ = nullptr;
    return ref;
}
void GlobalRef::reset(void* ref) {
    if (ref_ && ref_ != ref) {
#ifdef __ANDROID__
        bool attached = false;
        if (void* env = attach_env(attached)) {
            as_env(env)->DeleteGlobalRef(static_cast<jobject>(ref_));
            detach_env(attached);
        }
#endif
    }
    ref_ = ref;
}

bool clear_exception(void* env) {
#ifdef __ANDROID__
    if (!env || !as_env(env)->ExceptionCheck()) return false;
    as_env(env)->ExceptionClear();
    return true;
#else
    (void)env;
    return false;
#endif
}

bool read_byte_array(void* env, void* array, std::string& output,
                     std::size_t max_size) {
    output.clear();
#ifdef __ANDROID__
    if (!env || !array || max_size > (64u << 20)) return false;
    auto* bytes = static_cast<jbyteArray>(array);
    jsize length = as_env(env)->GetArrayLength(bytes);
    if (length < 0 || static_cast<std::size_t>(length) > max_size) return false;
    output.resize(static_cast<std::size_t>(length));
    if (length)
        as_env(env)->GetByteArrayRegion(
            bytes, 0, length, reinterpret_cast<jbyte*>(output.data()));
    return !as_env(env)->ExceptionCheck();
#else
    (void)env;
    (void)array;
    (void)max_size;
    return false;
#endif
}

void* make_byte_array(void* env, std::string_view bytes) {
#ifdef __ANDROID__
    if (!env || bytes.size() > (64u << 20)) return nullptr;
    jbyteArray array =
        as_env(env)->NewByteArray(static_cast<jsize>(bytes.size()));
    if (array && !bytes.empty())
        as_env(env)->SetByteArrayRegion(
            array, 0, static_cast<jsize>(bytes.size()),
            reinterpret_cast<const jbyte*>(bytes.data()));
    if (clear_exception(env)) {
        if (array) as_env(env)->DeleteLocalRef(array);
        return nullptr;
    }
    return array;
#else
    (void)env;
    (void)bytes;
    return nullptr;
#endif
}

GlobalRef find_class(void* env, const char* name) {
#ifdef __ANDROID__
    if (!env || !name) return {};
    jclass local = as_env(env)->FindClass(name);
    if (!local) {
        clear_exception(env);
        return {};
    }
    jobject global = as_env(env)->NewGlobalRef(local);
    as_env(env)->DeleteLocalRef(local);
    clear_exception(env);
    return GlobalRef(global);
#else
    (void)env;
    (void)name;
    return {};
#endif
}

}

void set_backend(Backend backend) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().backend = std::move(backend);
}

void set_ui_observer(
    std::function<void(UiCommand, std::string_view, int)> observer) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().observer = std::move(observer);
}

void set_console_host(
    std::function<UiReply(UiCommand, std::string_view, std::string_view, int)>
        host) {
    std::lock_guard<std::mutex> lock(state().mutex);
    state().console_host = std::move(host);
}

bool ui_command_is_async(UiCommand command) {
    int value = static_cast<int>(command);
    return value == 10 || value == 11 || (value >= 14 && value <= 26);
}

bool ui_command_is_output(UiCommand command) {
    int value = static_cast<int>(command);
    return (value >= 6 && value <= 9) || value == 12;
}

bool ui_command_is_console(UiCommand command) {
    int value = static_cast<int>(command);
    return value <= 10 || value == 12;
}

UiReply ui_command(UiCommand command, std::string_view first,
                   std::string_view second, int flags) {
    int value = static_cast<int>(command);
    std::size_t first_limit = value < 14 ? kMaxUiTextSize : kMaxUiDocumentSize;
    if (first.size() > first_limit || second.size() > kMaxUiHeadingSize)
        return {2, "Invalid UI text"};
    std::function<void(UiCommand, std::string_view, int)> observer;
    std::function<UiReply(UiCommand, std::string_view, std::string_view, int)>
        console_host;
    Backend backend;
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        observer = state().observer;
        console_host = state().console_host;
        backend = state().backend;
    }
    if (observer && ui_command_is_output(command)) {
        try {
            observer(command, first, flags);
        } catch (...) {
        }
    }
    if (console_host && ui_command_is_console(command)) {
        UiReply hosted;
        try {
            hosted = console_host(command, first, second, flags);
        } catch (...) {
            return {2, "UI bridge is unavailable"};
        }
        if (hosted.payload.size() > kMaxUiDocumentSize)
            return {2, "UI reply is too large"};
        return hosted;
    }
    uint64_t token = 0;
    if (ui_command_is_async(command)) {
        std::lock_guard<std::mutex> lock(requests().mutex);
        if (requests().entries.size() >= 64)
            return {2, "Too many pending UI requests"};
        token = requests().next_token++;
        while (!token || requests().entries.count(token))
            token = requests().next_token++;
        requests().entries.emplace(token, RequestEntry{});
    }
    UiReply reply;
    bool delivered = false;
    if (backend.command) {
        try {
            reply = backend.command(command, first, second, flags, token);
            delivered = true;
        } catch (...) {
            reply = {2, "UI bridge is unavailable"};
            delivered = true;
        }
    }
#ifdef __ANDROID__
    if (!delivered)
        delivered = android_command(command, first, second, flags, token, reply);
#endif
    if (!delivered) reply = {2, "UI bridge is unavailable"};
    if (reply.payload.size() > kMaxUiDocumentSize)
        reply = {2, "UI reply is too large"};
    if (token && !reply.pending()) {
        std::lock_guard<std::mutex> lock(requests().mutex);
        requests().entries.erase(token);
    }
    return reply;
}

uint64_t ui_token(std::string_view text) {
    if (text.empty() || text.size() > 20) return 0;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return 0;
        unsigned digit = static_cast<unsigned>(c - '0');
        if (value > (UINT64_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    return value;
}

bool ui_claim(uint64_t token, const UiReceiver& receiver) {
    if (!token || !receiver.deliver) return false;
    UiReply ready;
    bool deliver_now = false;
    {
        std::lock_guard<std::mutex> lock(requests().mutex);
        auto it = requests().entries.find(token);
        if (it == requests().entries.end() || it->second.claimed) return false;
        it->second.claimed = true;
        it->second.receiver = receiver;
        if (it->second.finished) {
            ready = it->second.reply;
            deliver_now = true;
            requests().entries.erase(it);
        }
    }
    if (deliver_now) {
        try {
            receiver.deliver(std::move(ready));
        } catch (...) {
        }
    }
    return true;
}

void ui_reply(uint64_t token, UiReply reply) {
    if (reply.payload.size() > kMaxUiDocumentSize)
        reply = {2, "UI reply is too large"};
    UiReceiver receiver;
    {
        std::lock_guard<std::mutex> lock(requests().mutex);
        auto it = requests().entries.find(token);
        if (it == requests().entries.end() || it->second.finished) return;
        if (!it->second.claimed) {
            it->second.finished = true;
            it->second.reply = std::move(reply);
            return;
        }
        receiver = it->second.receiver;
        requests().entries.erase(it);
    }
    if (receiver.deliver) {
        try {
            receiver.deliver(std::move(reply));
        } catch (...) {
        }
    }
}

void ui_cancel(uint64_t token) {
    if (!token) return;
    {
        std::lock_guard<std::mutex> lock(requests().mutex);
        requests().entries.erase(token);
    }
    Backend backend = current_backend();
    if (backend.cancel) {
        try {
            backend.cancel(token);
        } catch (...) {
        }
        return;
    }
#ifdef __ANDROID__
    android_cancel(token);
#endif
}

std::size_t ui_pending_count() {
    std::lock_guard<std::mutex> lock(requests().mutex);
    return requests().entries.size();
}

void ui_reset() {
    std::lock_guard<std::mutex> lock(requests().mutex);
    requests().entries.clear();
}

bool clipboard_write(std::string_view text, std::string& error) {
    error.clear();
    if (text.size() > kMaxUiDocumentSize) {
        error = "clipboard text is too large";
        return false;
    }
    Backend backend = current_backend();
    if (backend.clipboard_write) {
        bool ok = false;
        try {
            ok = backend.clipboard_write(text, error);
        } catch (...) {
            error = "clipboard write failed";
        }
        if (error.size() > 4096) error.resize(4096);
        return ok;
    }
#ifdef __ANDROID__
    return android_clipboard_write(text, error);
#else
    error = "clipboard is unavailable";
    return false;
#endif
}

bool clipboard_read(std::string& text, std::string& error) {
    error.clear();
    text.clear();
    Backend backend = current_backend();
    if (backend.clipboard_read) {
        bool ok = false;
        try {
            ok = backend.clipboard_read(text, error);
        } catch (...) {
            error = "clipboard read failed";
        }
        if (ok && text.size() > kMaxUiDocumentSize) {
            text.clear();
            error = "clipboard text is too large";
            return false;
        }
        if (error.size() > 4096) error.resize(4096);
        return ok;
    }
#ifdef __ANDROID__
    return android_clipboard_read(text, error);
#else
    error = "clipboard is unavailable";
    return false;
#endif
}

bool ui_focused(bool& focused, std::string& error) {
    error.clear();
    focused = false;
    Backend backend = current_backend();
    if (backend.focused) {
        try {
            return backend.focused(focused, error);
        } catch (...) {
            error = "UI focus check failed";
            return false;
        }
    }
#ifdef __ANDROID__
    return android_focused(focused, error);
#else
    error = "UI bridge is unavailable";
    return false;
#endif
}

namespace {

struct ResidentImages {
    std::vector<std::weak_ptr<const DecodedImage>> images;
    std::mutex mutex;
};

ResidentImages& resident_images() {
    static ResidentImages value;
    return value;
}

std::size_t resident_bytes_locked() {
    auto& images = resident_images().images;
    std::size_t total = 0;
    images.erase(std::remove_if(images.begin(), images.end(),
                                [&total](const auto& weak) {
                                    auto image = weak.lock();
                                    if (!image) return true;
                                    total += image->charged_bytes;
                                    return false;
                                }),
                 images.end());
    return total;
}

}

bool decode_image(std::string_view bytes,
                  std::shared_ptr<const DecodedImage>& image,
                  std::string& error) {
    image.reset();
    error.clear();
    if (bytes.empty() || bytes.size() > kMaxImageInputSize) {
        error = "image input is invalid";
        return false;
    }
    std::vector<int32_t> values;
    Backend backend = current_backend();
    bool ok = false;
    if (backend.decode_image) {
        try {
            ok = backend.decode_image(bytes, values, error);
        } catch (...) {
            error = "image decode failed";
        }
    }
#ifdef __ANDROID__
    if (!ok && !backend.decode_image)
        ok = android_decode_image(bytes, values, error);
#endif
    if (!ok) {
        if (error.empty()) error = "image decode failed";
        return false;
    }
    if (values.size() < 2 || values.size() > kMaxImagePixels + 2) {
        error = "image decode failed";
        return false;
    }
    if (error.size() > 4096) error.resize(4096);
    int width = values[0];
    int height = values[1];
    if (width <= 0 || height <= 0 || width > kMaxImageSide ||
        height > kMaxImageSide ||
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) >
            kMaxImagePixels ||
        values.size() !=
            2 + static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        error = "image dimensions are invalid";
        return false;
    }
    auto decoded = std::make_shared<DecodedImage>();
    decoded->width = width;
    decoded->height = height;
    decoded->pixels.reserve(values.size() - 2);
    for (std::size_t i = 2; i < values.size(); ++i)
        decoded->pixels.push_back(static_cast<uint32_t>(values[i]));
    std::size_t pixel_bytes = decoded->pixels.size() * sizeof(uint32_t);
    decoded->charged_bytes = pixel_bytes < 256 ? bytes.size() : pixel_bytes;
    {
        std::lock_guard<std::mutex> lock(resident_images().mutex);
        if (decoded->charged_bytes > kResidentImageBudget ||
            resident_bytes_locked() >
                kResidentImageBudget - decoded->charged_bytes) {
            error = "resident image budget exceeded";
            return false;
        }
        resident_images().images.push_back(decoded);
    }
    image = decoded;
    return true;
}

std::size_t resident_image_bytes() {
    std::lock_guard<std::mutex> lock(resident_images().mutex);
    return resident_bytes_locked();
}

void clear_resident_images() {
    std::lock_guard<std::mutex> lock(resident_images().mutex);
    resident_images().images.clear();
}

bool draw_emoji(char32_t codepoint, float size_px, std::string& buffer,
                std::string& error) {
    buffer.clear();
    error.clear();
    if (!codepoint || codepoint > 0x10ffff ||
        (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
        !std::isfinite(size_px) || size_px <= 0.0f || size_px > 256.0f) {
        error = "emoji request is invalid";
        return false;
    }
    Backend backend = current_backend();
    if (backend.draw_emoji) {
        bool ok = false;
        try {
            ok = backend.draw_emoji(codepoint, size_px, buffer, error);
        } catch (...) {
            error = "emoji render failed";
        }
        if (ok && buffer.size() > 0x400000) {
            buffer.clear();
            error = "emoji render failed";
            return false;
        }
        if (error.size() > 4096) error.resize(4096);
        return ok;
    }
#ifdef __ANDROID__
    return android_draw_emoji(codepoint, size_px, buffer, error);
#else
    error = "emoji renderer is unavailable";
    return false;
#endif
}

}

namespace security {
namespace {

std::atomic<uint8_t> learned_tag{0};
std::atomic<int> dispatch_depth_value{0};

struct ClassCacheEntry {
    std::string name;
    bool blacklisted = false;
    bool has_blocked_members = false;
    bool is_datamodel = false;
};

struct SecurityState {
    std::unordered_map<uintptr_t, ClassCacheEntry> cache;
    std::function<bool(uintptr_t, std::string&)> resolver;
    std::array<uintptr_t, 32> bridges{};
    std::mutex mutex;
};

SecurityState& security_state() {
    static SecurityState value;
    return value;
}

bool rust_string(int (*fn)(const uint8_t*, std::size_t), std::string_view text) {
    return fn && fn(reinterpret_cast<const uint8_t*>(text.data()),
                    text.size()) != 0;
}

}

void set_instance_tag(uint8_t tag) { learned_tag.store(tag); }
uint8_t instance_tag() { return learned_tag.load(); }

bool class_blacklisted(std::string_view name) {
    return rust_string(r747_security_class_blacklisted, name);
}

bool class_has_blocked_members(std::string_view name) {
    return rust_string(r747_security_class_has_blocked_members, name);
}

bool member_blocked(std::string_view class_name, std::string_view member) {
    return r747_security_member_blocked &&
           r747_security_member_blocked(
               reinterpret_cast<const uint8_t*>(class_name.data()),
               class_name.size(),
               reinterpret_cast<const uint8_t*>(member.data()),
               member.size()) != 0;
}

bool cclosure_name_blocked(std::string_view name) {
    return rust_string(r747_security_cclosure_name_blocked, name);
}

bool fast_userdata_flags(uintptr_t userdata, ClassFlags& flags,
                         const MemoryView* view) {
    flags = {};
    uint8_t tag = learned_tag.load();
    if (!userdata || tag < 1) return false;
    uint8_t actual_tag = 0;
    int32_t kind = 0;
    uintptr_t instance = 0;
    if (!read_raw(userdata + 3, actual_tag, view) || actual_tag != tag ||
        !read_raw(userdata + 4, kind, view) || kind != 0x10 ||
        !read_raw(userdata + 0x10, instance, view) || !instance)
        return false;
    uintptr_t descriptor = 0;
    if (!read_raw(instance + 0x18, descriptor, view) || !descriptor)
        return false;
    {
        std::lock_guard<std::mutex> lock(security_state().mutex);
        auto it = security_state().cache.find(descriptor);
        if (it != security_state().cache.end()) {
            flags.name = it->second.name;
            flags.blacklisted = it->second.blacklisted;
            flags.has_blocked_members = it->second.has_blocked_members;
            flags.is_datamodel = it->second.is_datamodel;
            return true;
        }
    }
    std::string_view name;
    std::string storage;
    if (!read_libcxx_string(descriptor + 8, name, storage, view, 256))
        return false;
    ClassCacheEntry entry;
    entry.name = storage;
    entry.blacklisted = class_blacklisted(name);
    entry.has_blocked_members = class_has_blocked_members(name);
    entry.is_datamodel = name == "DataModel";
    {
        std::lock_guard<std::mutex> lock(security_state().mutex);
        if (security_state().cache.size() >= 1024)
            security_state().cache.clear();
        auto inserted =
            security_state().cache.emplace(descriptor, std::move(entry));
        const ClassCacheEntry& stored = inserted.first->second;
        flags.name = stored.name;
        flags.blacklisted = stored.blacklisted;
        flags.has_blocked_members = stored.has_blocked_members;
        flags.is_datamodel = stored.is_datamodel;
    }
    return true;
}

bool userdata_blacklisted(const Value& value, const MemoryView* view) {
    if (value.type != kValueTypeUserdata || !value.payload) return false;
    ClassFlags flags;
    return fast_userdata_flags(value.payload, flags, view) && flags.blacklisted;
}

void set_instance_class_resolver(
    std::function<bool(uintptr_t, std::string&)> resolver) {
    std::lock_guard<std::mutex> lock(security_state().mutex);
    security_state().resolver = std::move(resolver);
}

bool object_blacklisted(uintptr_t instance, const MemoryView* view) {
    if (!instance) return false;
    std::function<bool(uintptr_t, std::string&)> resolver;
    {
        std::lock_guard<std::mutex> lock(security_state().mutex);
        resolver = security_state().resolver;
    }
    std::string resolved;
    if (resolver && resolver(instance, resolved))
        return class_blacklisted(resolved);
    std::string_view name;
    std::string storage;
    if (!class_name(instance, name, storage, view)) return false;
    return class_blacklisted(name);
}

void clear_class_cache() {
    std::lock_guard<std::mutex> lock(security_state().mutex);
    security_state().cache.clear();
}

bool is_blocked_cdebugname(uintptr_t name_address, const MemoryView* view) {
    if (!name_address) return false;
    std::string name;
    for (std::size_t i = 0; i < 256; ++i) {
        char c = 0;
        if (!read_raw(name_address + i, c, view)) return false;
        if (!c) return cclosure_name_blocked(name);
        name.push_back(c);
    }
    return false;
}

void CallbackTable::add(uintptr_t entry) {
    if (entry && entries_.size() < 100000 && !contains(entry))
        entries_.push_back(entry);
}

bool CallbackTable::contains(uintptr_t entry) const {
    if (!entry) return false;
    return std::find(entries_.begin(), entries_.end(), entry) != entries_.end();
}

void taint_closure(uintptr_t closure) {
    if (r747_security_taint_closure)
        r747_security_taint_closure(closure);
}
void taint_proto(uintptr_t proto) {
    if (r747_security_taint_proto) r747_security_taint_proto(proto);
}
void taint_thread(uintptr_t thread) {
    if (r747_security_taint_thread) r747_security_taint_thread(thread);
}
bool is_closure_tainted(uintptr_t closure) {
    return r747_security_is_closure_tainted &&
           r747_security_is_closure_tainted(closure) != 0;
}
bool is_proto_tainted(uintptr_t proto) {
    return r747_security_is_proto_tainted &&
           r747_security_is_proto_tainted(proto) != 0;
}
bool is_thread_tainted(uintptr_t thread) {
    return r747_security_is_thread_tainted &&
           r747_security_is_thread_tainted(thread) != 0;
}
bool has_taints() {
    return r747_security_has_taints && r747_security_has_taints() != 0;
}
void clear_taints() {
    if (r747_security_clear_taints) r747_security_clear_taints();
}
int lookup_kind(std::string_view class_name, std::string_view member,
                uint64_t flags) {
    if (!r747_security_lookup_kind) return 0;
    return r747_security_lookup_kind(
        reinterpret_cast<const uint8_t*>(class_name.data()), class_name.size(),
        reinterpret_cast<const uint8_t*>(member.data()), member.size(), flags);
}

void set_dispatch_depth(int depth) { dispatch_depth_value.store(depth); }
int dispatch_depth() { return dispatch_depth_value.load(); }

bool register_engine_bridge(uintptr_t bridge) {
    if (!bridge) return false;
    std::lock_guard<std::mutex> lock(security_state().mutex);
    for (uintptr_t existing : security_state().bridges)
        if (existing == bridge) return true;
    for (uintptr_t& slot : security_state().bridges) {
        if (!slot) {
            slot = bridge;
            return true;
        }
    }
    return false;
}

bool is_engine_bridge(uintptr_t bridge) {
    if (!bridge) return false;
    std::lock_guard<std::mutex> lock(security_state().mutex);
    for (uintptr_t existing : security_state().bridges)
        if (existing == bridge) return true;
    return false;
}

void clear_engine_bridges() {
    std::lock_guard<std::mutex> lock(security_state().mutex);
    security_state().bridges.fill(0);
}

}

}
