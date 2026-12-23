#include "storage_runtime.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace r744::storage {
namespace {

bool fail_with(std::string& error, std::string message) {
    error = std::move(message);
    return false;
}

std::string os_error(std::string_view what, int code) {
    std::string out(what);
    out += ": ";
    out += std::strerror(code);
    return out;
}

struct Fd {
    int value = -1;
    Fd() = default;
    explicit Fd(int fd) : value(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value(other.value) { other.value = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            reset();
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    void reset(int fd = -1) {
        if (value >= 0) ::close(value);
        value = fd;
    }
    int release() {
        int fd = value;
        value = -1;
        return fd;
    }
    bool valid() const { return value >= 0; }
};

std::vector<std::string> split_components(std::string_view relative) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < relative.size()) {
        std::size_t slash = relative.find('/', start);
        if (slash == std::string_view::npos) slash = relative.size();
        if (slash > start)
            parts.emplace_back(relative.substr(start, slash - start));
        start = slash + 1;
    }
    return parts;
}

std::string join_components(const std::vector<std::string>& parts,
                            std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        if (!out.empty()) out += '/';
        out += parts[i];
    }
    return out;
}

std::string lower_copy(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool ensure_dir_component(int parent, const std::string& name, bool create,
                          Fd& out, std::string& error) {
    int fd = ::openat(parent, name.c_str(),
                      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        out.reset(fd);
        return true;
    }
    int code = errno;
    if (code == ENOENT && create) {
        if (::mkdirat(parent, name.c_str(), 0755) != 0 && errno != EEXIST)
            return fail_with(error, os_error("could not create folder", errno));
        fd = ::openat(parent, name.c_str(),
                      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            out.reset(fd);
            return true;
        }
        code = errno;
    }
    if (code == ELOOP || code == ENOTDIR)
        return fail_with(error, "link or access is not allowed");
    if (code == ENOENT)
        return fail_with(error, "path does not exist");
    return fail_with(error, os_error("could not open folder", code));
}

bool open_directory_from(int root_fd, const std::vector<std::string>& parts,
                         std::size_t count, bool create, Fd& out,
                         std::string& error) {
    int dup_fd = ::dup(root_fd);
    if (dup_fd < 0)
        return fail_with(error, os_error("could not open workspace", errno));
    Fd current(dup_fd);
    for (std::size_t i = 0; i < count; ++i) {
        Fd next;
        if (!ensure_dir_component(current.value, parts[i], create, next, error))
            return false;
        current = std::move(next);
    }
    out = std::move(current);
    return true;
}

bool open_parent_from(int root_fd, const std::vector<std::string>& parts,
                      bool create, Fd& parent, std::string& leaf,
                      std::string& error) {
    if (parts.empty())
        return fail_with(error, "invalid workspace path");
    leaf = parts.back();
    return open_directory_from(root_fd, parts, parts.size() - 1, create, parent,
                               error);
}

bool stat_leaf(int parent, const std::string& leaf, struct stat& st,
               std::string& error, bool missing_ok = false) {
    if (::fstatat(parent, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0)
        return true;
    int code = errno;
    if (code == ENOENT && missing_ok) return false;
    if (code == ENOENT)
        return fail_with(error, "path does not exist");
    return fail_with(error, os_error("could not inspect path", code));
}

bool read_open_file(int fd, std::string& out, std::string& error) {
    struct stat st {};
    if (::fstat(fd, &st) != 0)
        return fail_with(error, os_error("could not inspect file", errno));
    if (!S_ISREG(st.st_mode))
        return fail_with(error, "path is not a file");
    if (st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > kMaxFileBytes)
        return fail_with(error, "file exceeds 64 MiB");
    out.clear();
    out.reserve(static_cast<std::size_t>(st.st_size));
    char buffer[65536];
    for (;;) {
        ssize_t got = ::read(fd, buffer, sizeof(buffer));
        if (got == 0) break;
        if (got < 0) {
            if (errno == EINTR) continue;
            return fail_with(error, os_error("could not read file", errno));
        }
        if (out.size() + static_cast<std::size_t>(got) > kMaxFileBytes)
            return fail_with(error, "file exceeds 64 MiB");
        out.append(buffer, static_cast<std::size_t>(got));
    }
    return true;
}

bool write_all(int fd, std::string_view data, std::string& error) {
    std::size_t done = 0;
    while (done < data.size()) {
        ssize_t put = ::write(fd, data.data() + done, data.size() - done);
        if (put < 0) {
            if (errno == EINTR) continue;
            return fail_with(error, os_error("could not write file", errno));
        }
        if (put == 0)
            return fail_with(error, "could not write file");
        done += static_cast<std::size_t>(put);
    }
    return true;
}

std::string percent_encode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) {
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '/' || c == '.' ||
                    c == '_' || c == '-' || c == '~' || c == ':';
        if (keep) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out;
}

bool percent_decode(std::string_view text, std::string& out) {
    auto hex_value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%') {
            if (i + 2 >= text.size()) return false;
            int hi = hex_value(text[i + 1]);
            int lo = hex_value(text[i + 2]);
            if (hi < 0 || lo < 0) return false;
            out += static_cast<char>((hi << 4) | lo);
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out.find('\0') == std::string::npos;
}

std::string json_escape(std::string_view text) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += kHex[c >> 4];
                    out += kHex[c & 15];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;

    const Json* field(std::string_view name) const {
        if (type != Type::Object) return nullptr;
        for (const auto& [key, value] : fields)
            if (key == name) return &value;
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(Json& out) {
        if (!value(out, 0)) return false;
        skip();
        return pos_ == text_.size();
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;
    std::size_t nodes_ = 0;

    void skip() {
        while (pos_ < text_.size() &&
               (text_[pos_] == ' ' || text_[pos_] == '\t' ||
                text_[pos_] == '\n' || text_[pos_] == '\r'))
            ++pos_;
    }

    bool consume(char c) {
        skip();
        if (pos_ < text_.size() && text_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool literal(std::string_view word) {
        skip();
        if (text_.substr(pos_, word.size()) == word) {
            pos_ += word.size();
            return true;
        }
        return false;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xc0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xe0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        }
    }

    bool hex4(uint32_t& out) {
        if (pos_ + 4 > text_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = text_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool string(std::string& out) {
        skip();
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            if (out.size() > 65536) return false;
            char c = text_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) return false;
            char esc = text_[pos_++];
            switch (esc) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (pos_ + 2 > text_.size() || text_[pos_] != '\\' ||
                            text_[pos_ + 1] != 'u')
                            return false;
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!hex4(low) || low < 0xdc00 || low > 0xdfff)
                            return false;
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                        return false;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool value(Json& out, int depth) {
        if (depth > 32 || ++nodes_ > 10000) return false;
        skip();
        if (pos_ >= text_.size()) return false;
        char c = text_[pos_];
        if (c == '{') {
            ++pos_;
            out.type = Json::Type::Object;
            if (consume('}')) return true;
            for (;;) {
                if (out.fields.size() >= 1024) return false;
                std::string key;
                if (!string(key) || key.size() > 256 || !consume(':'))
                    return false;
                Json item;
                if (!value(item, depth + 1)) return false;
                out.fields.emplace_back(std::move(key), std::move(item));
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++pos_;
            out.type = Json::Type::Array;
            if (consume(']')) return true;
            for (;;) {
                if (out.items.size() >= 1024) return false;
                Json item;
                if (!value(item, depth + 1)) return false;
                out.items.push_back(std::move(item));
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '"') {
            out.type = Json::Type::String;
            return string(out.text);
        }
        if (literal("true")) {
            out.type = Json::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (literal("false")) {
            out.type = Json::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (literal("null")) {
            out.type = Json::Type::Null;
            return true;
        }
        std::size_t start = pos_;
        while (pos_ < text_.size() &&
               std::strchr("-+0123456789.eE", text_[pos_]) != nullptr)
            ++pos_;
        if (pos_ == start) return false;
        out.type = Json::Type::Number;
        out.text = std::string(text_.substr(start, pos_ - start));
        return true;
    }
};

bool item_from_json(const Json& json, DialogItem& item, std::string& error) {
    const Json* uri = json.field("uri");
    const Json* name = json.field("name");
    const Json* folder = json.field("folder");
    if (!uri || uri->type != Json::Type::String || uri->text.empty() ||
        uri->text.size() > 8192 ||
        uri->text.find('\0') != std::string::npos ||
        !name || name->type != Json::Type::String || name->text.size() > 4096 ||
        name->text.find('\0') != std::string::npos ||
        !folder || folder->type != Json::Type::Bool)
        return fail_with(error, "invalid dialog result");
    item.uri = uri->text;
    item.name = name->text;
    item.folder = folder->boolean;
    return true;
}

}

bool normalize_relative(std::string_view path, std::string& out,
                        std::string& error, bool allow_root) {
    out.clear();
    if (path.size() > kMaxPathBytes)
        return fail_with(error, "invalid workspace path");
    if (path.find('\0') != std::string_view::npos)
        return fail_with(error, "invalid workspace path");
    if (!path.empty() && (path.front() == '/' || path.front() == '\\'))
        return fail_with(error, "link or access is not allowed");
    if (path.size() >= 2 && path[1] == ':' &&
        ((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')))
        return fail_with(error, "link or access is not allowed");
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t slash = path.find_first_of("/\\", start);
        if (slash == std::string_view::npos) slash = path.size();
        std::string_view part = path.substr(start, slash - start);
        if (part.empty() || part == ".") {
        } else if (part == "..") {
            if (parts.empty())
                return fail_with(error, "link or access is not allowed");
            parts.pop_back();
        } else {
            if (part.size() > 255)
                return fail_with(error, "invalid workspace path");
            parts.emplace_back(part);
        }
        if (slash == path.size()) break;
        start = slash + 1;
    }
    if (parts.empty()) {
        if (!allow_root)
            return fail_with(error, "invalid workspace path");
        out.clear();
        error.clear();
        return true;
    }
    out = join_components(parts, parts.size());
    error.clear();
    return true;
}

bool dangerous_extension(std::string_view path) {
    std::size_t slash = path.find_last_of("/\\");
    std::string_view name =
        slash == std::string_view::npos ? path : path.substr(slash + 1);
    std::size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= name.size())
        return false;
    std::string ext = lower_copy(name.substr(dot + 1));
    static constexpr std::string_view kDangerous[] = {
        "exe", "dll", "so", "dylib", "sh", "bat", "cmd", "ps1",
        "apk", "dex", "jar", "com", "msi", "elf", "bin",
    };
    for (std::string_view candidate : kDangerous)
        if (ext == candidate) return true;
    return false;
}

struct Workspace::Impl {
    mutable std::mutex mutex;
    std::string root;
    int root_fd = -1;
    std::map<std::string, std::string> assets;
    std::deque<std::string> asset_order;

    ~Impl() {
        if (root_fd >= 0) ::close(root_fd);
    }

    bool snapshot(int& fd, std::string& root_path, std::string& error) const {
        std::lock_guard<std::mutex> lock(mutex);
        if (root_fd < 0 || root.empty())
            return fail_with(error, "workspace is not configured");
        fd = ::dup(root_fd);
        if (fd < 0)
            return fail_with(error, os_error("could not open workspace", errno));
        root_path = root;
        return true;
    }
};

Workspace::Workspace() : impl_(std::make_shared<Impl>()) {}
Workspace::~Workspace() = default;

bool Workspace::configure(std::string_view root, std::string& error) {
    if (root.empty() || root.size() > kMaxPathBytes ||
        root.find('\0') != std::string_view::npos)
        return fail_with(error, "workspace is not configured");
    std::string root_text(root);
    bool absolute = root_text.front() == '/';
    Fd current(::open(absolute ? "/" : ".",
                      O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!current.valid())
        return fail_with(error, os_error("could not open workspace", errno));
    std::vector<std::string> parts = split_components(
        absolute ? std::string_view(root_text).substr(1)
                 : std::string_view(root_text));
    for (const std::string& part : parts) {
        int fd = ::openat(current.value, part.c_str(),
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0 && errno == ENOENT && part != "..") {
            if (::mkdirat(current.value, part.c_str(), 0755) != 0 &&
                errno != EEXIST)
                return fail_with(error,
                                 os_error("could not create workspace", errno));
            fd = ::openat(current.value, part.c_str(),
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        }
        if (fd < 0)
            return fail_with(error, os_error("could not open workspace", errno));
        current.reset(fd);
    }
    char* resolved = ::realpath(root_text.c_str(), nullptr);
    if (!resolved)
        return fail_with(error, os_error("could not open workspace", errno));
    std::string canonical(resolved);
    std::free(resolved);
    if (canonical.empty() || canonical == "/" ||
        canonical.size() > kMaxPathBytes)
        return fail_with(error, "workspace is not configured");
    Fd canonical_fd(::open(canonical.c_str(),
                           O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!canonical_fd.valid())
        return fail_with(error, os_error("could not open workspace", errno));
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->root_fd >= 0) ::close(impl_->root_fd);
    impl_->root_fd = canonical_fd.release();
    impl_->root = std::move(canonical);
    impl_->assets.clear();
    impl_->asset_order.clear();
    error.clear();
    return true;
}

bool Workspace::configured() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->root_fd >= 0 && !impl_->root.empty();
}

std::string Workspace::root() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->root;
}

bool Workspace::resolve(std::string_view path, ResolvedPath& out,
                        std::string& error, bool allow_root) const {
    std::string relative;
    if (!normalize_relative(path, relative, error, allow_root)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    if (!parts.empty()) {
        Fd parent;
        std::string leaf;
        std::string walk_error;
        if (open_parent_from(root_fd.value, parts, false, parent, leaf,
                             walk_error)) {
            struct stat st {};
            if (::fstatat(parent.value, leaf.c_str(), &st,
                          AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISLNK(st.st_mode))
                return fail_with(error, "link or access is not allowed");
        } else if (walk_error == "link or access is not allowed") {
            return fail_with(error, walk_error);
        }
    }
    out.relative = relative;
    out.absolute = relative.empty() ? root_path : root_path + "/" + relative;
    error.clear();
    return true;
}

bool Workspace::read(std::string_view path, std::string& out,
                     std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, false, parent, leaf, error))
        return false;
    Fd file(::openat(parent.value, leaf.c_str(),
                     O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!file.valid()) {
        int code = errno;
        if (code == ELOOP)
            return fail_with(error, "link or access is not allowed");
        if (code == ENOENT)
            return fail_with(error, "path does not exist: " + relative);
        return fail_with(error, os_error("could not open file", code));
    }
    if (!read_open_file(file.value, out, error)) return false;
    error.clear();
    return true;
}

bool Workspace::write(std::string_view path, std::string_view data, bool append,
                      std::string& error) const {
    if (data.size() > kMaxFileBytes)
        return fail_with(error, "file exceeds 64 MiB");
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, true, parent, leaf, error))
        return false;
    int flags = O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC |
                (append ? O_APPEND : 0);
    Fd file(::openat(parent.value, leaf.c_str(), flags, 0644));
    if (!file.valid()) {
        int code = errno;
        if (code == ELOOP || code == EISDIR)
            return fail_with(error, code == ELOOP
                                        ? "link or access is not allowed"
                                        : "path is a folder");
        return fail_with(error, os_error("could not open file for writing", code));
    }
    if (::flock(file.value, LOCK_EX) != 0)
        return fail_with(error, os_error("could not lock file", errno));
    struct stat st {};
    if (::fstat(file.value, &st) != 0)
        return fail_with(error, os_error("could not inspect file", errno));
    if (!S_ISREG(st.st_mode))
        return fail_with(error, "path is not a file");
    uint64_t current = append && st.st_size > 0
                           ? static_cast<uint64_t>(st.st_size)
                           : 0;
    if (current + data.size() > kMaxFileBytes)
        return fail_with(error, "file exceeds 64 MiB");
    if (!append && ::ftruncate(file.value, 0) != 0)
        return fail_with(error, os_error("could not write file", errno));
    if (!append && ::lseek(file.value, 0, SEEK_SET) < 0)
        return fail_with(error, os_error("could not write file", errno));
    if (!write_all(file.value, data, error)) return false;
    if (::close(file.release()) != 0)
        return fail_with(error, os_error("could not write file", errno));
    error.clear();
    return true;
}

namespace {

bool list_directory(int dir_fd, const std::string& prefix, bool recursive,
                    int depth, std::vector<Entry>& out, std::string& error) {
    if (depth > 64)
        return fail_with(error, "folder nesting is too deep");
    int dup_fd = ::dup(dir_fd);
    if (dup_fd < 0)
        return fail_with(error, os_error("could not list folder", errno));
    DIR* dir = ::fdopendir(dup_fd);
    if (!dir) {
        ::close(dup_fd);
        return fail_with(error, os_error("could not list folder", errno));
    }
    std::vector<Entry> local;
    for (;;) {
        errno = 0;
        dirent* entry = ::readdir(dir);
        if (!entry) {
            if (errno != 0) {
                int code = errno;
                ::closedir(dir);
                return fail_with(error, os_error("could not list folder", code));
            }
            break;
        }
        std::string name(entry->d_name);
        if (name == "." || name == "..") continue;
        if (out.size() + local.size() >= kMaxListEntries) {
            ::closedir(dir);
            return fail_with(error, "folder entry limit");
        }
        struct stat st {};
        bool folder = false;
        uint64_t size = 0;
        if (::fstatat(dir_fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
            folder = S_ISDIR(st.st_mode);
            size = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
        }
        Entry item;
        item.name = name;
        item.relative_path = prefix.empty() ? name : prefix + "/" + name;
        if (item.relative_path.size() > kMaxPathBytes) continue;
        item.folder = folder;
        item.size = folder ? 0 : size;
        local.push_back(std::move(item));
    }
    ::closedir(dir);
    std::sort(local.begin(), local.end(), [](const Entry& a, const Entry& b) {
        return a.name < b.name;
    });
    for (Entry& item : local) {
        if (out.size() >= kMaxListEntries)
            return fail_with(error, "folder entry limit");
        bool folder = item.folder;
        std::string relative = item.relative_path;
        std::string name = item.name;
        out.push_back(std::move(item));
        if (recursive && folder) {
            Fd child(::openat(dir_fd, name.c_str(),
                              O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (!child.valid()) continue;
            if (!list_directory(child.value, relative, recursive, depth + 1, out,
                                error))
                return false;
        }
    }
    return true;
}

bool remove_tree(int parent, const std::string& leaf, std::size_t& budget,
                 std::string& error, int depth = 0) {
    if (depth > 64)
        return fail_with(error, "folder nesting is too deep");
    struct stat st {};
    if (::fstatat(parent, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
        return fail_with(error, os_error("could not inspect path", errno));
    if (!S_ISDIR(st.st_mode)) {
        if (::unlinkat(parent, leaf.c_str(), 0) != 0)
            return fail_with(error, os_error("could not delete file", errno));
        return true;
    }
    Fd dir(::openat(parent, leaf.c_str(),
                    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!dir.valid())
        return fail_with(error, "link or access is not allowed");
    int dup_fd = ::dup(dir.value);
    DIR* stream = dup_fd >= 0 ? ::fdopendir(dup_fd) : nullptr;
    if (!stream) {
        if (dup_fd >= 0) ::close(dup_fd);
        return fail_with(error, os_error("could not list folder", errno));
    }
    std::vector<std::string> names;
    for (;;) {
        errno = 0;
        dirent* entry = ::readdir(stream);
        if (!entry) {
            if (errno != 0) {
                int code = errno;
                ::closedir(stream);
                return fail_with(error,
                                 os_error("could not list folder", code));
            }
            break;
        }
        std::string name(entry->d_name);
        if (name == "." || name == "..") continue;
        if (budget == 0) {
            ::closedir(stream);
            return fail_with(error, "folder entry limit");
        }
        --budget;
        names.push_back(std::move(name));
    }
    ::closedir(stream);
    for (const std::string& name : names)
        if (!remove_tree(dir.value, name, budget, error, depth + 1)) return false;
    if (::unlinkat(parent, leaf.c_str(), AT_REMOVEDIR) != 0)
        return fail_with(error, os_error("could not delete folder", errno));
    return true;
}

}

bool Workspace::list(std::string_view path, std::vector<Entry>& out,
                     std::string& error, bool recursive) const {
    std::string relative;
    if (!normalize_relative(path, relative, error, true)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd dir;
    if (!open_directory_from(root_fd.value, parts, parts.size(), false, dir,
                             error))
        return false;
    out.clear();
    if (!list_directory(dir.value, relative, recursive, 0, out, error))
        return false;
    error.clear();
    return true;
}

bool Workspace::kind(std::string_view path, Kind& out, std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error, true)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    if (relative.empty()) {
        out = Kind::Folder;
        error.clear();
        return true;
    }
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, false, parent, leaf, error)) {
        if (error == "path does not exist") {
            out = Kind::Missing;
            error.clear();
            return true;
        }
        return false;
    }
    struct stat st {};
    std::string stat_error;
    if (!stat_leaf(parent.value, leaf, st, stat_error, true)) {
        if (!stat_error.empty()) return fail_with(error, stat_error);
        out = Kind::Missing;
        error.clear();
        return true;
    }
    if (S_ISREG(st.st_mode)) out = Kind::File;
    else if (S_ISDIR(st.st_mode)) out = Kind::Folder;
    else out = Kind::Other;
    error.clear();
    return true;
}

bool Workspace::is_file(std::string_view path) const {
    Kind found = Kind::Missing;
    std::string error;
    return kind(path, found, error) && found == Kind::File;
}

bool Workspace::is_folder(std::string_view path) const {
    Kind found = Kind::Missing;
    std::string error;
    return kind(path, found, error) && found == Kind::Folder;
}

bool Workspace::make_folder(std::string_view path, std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd dir;
    if (!open_directory_from(root_fd.value, parts, parts.size(), true, dir,
                             error))
        return false;
    error.clear();
    return true;
}

bool Workspace::remove_file(std::string_view path, std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, false, parent, leaf, error))
        return false;
    struct stat st {};
    if (!stat_leaf(parent.value, leaf, st, error)) return false;
    if (S_ISDIR(st.st_mode))
        return fail_with(error, "path is a folder");
    if (::unlinkat(parent.value, leaf.c_str(), 0) != 0)
        return fail_with(error, os_error("could not delete file", errno));
    error.clear();
    return true;
}

bool Workspace::remove_folder(std::string_view path, std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, false, parent, leaf, error))
        return false;
    struct stat st {};
    if (!stat_leaf(parent.value, leaf, st, error)) return false;
    if (!S_ISDIR(st.st_mode))
        return fail_with(error, "path is not a folder");
    std::size_t budget = kMaxListEntries;
    if (!remove_tree(parent.value, leaf, budget, error)) return false;
    error.clear();
    return true;
}

bool Workspace::rename(std::string_view from, std::string_view to,
                       std::string& error) const {
    std::string source;
    std::string target;
    if (!normalize_relative(from, source, error)) return false;
    if (!normalize_relative(to, target, error)) return false;
    if (source == target) {
        error.clear();
        return true;
    }
    if (target.size() > source.size() &&
        target.compare(0, source.size(), source) == 0 &&
        target[source.size()] == '/')
        return fail_with(error, "cannot move a folder into itself");
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> source_parts = split_components(source);
    std::vector<std::string> target_parts = split_components(target);
    Fd source_parent;
    Fd target_parent;
    std::string source_leaf;
    std::string target_leaf;
    if (!open_parent_from(root_fd.value, source_parts, false, source_parent,
                          source_leaf, error))
        return false;
    struct stat st {};
    if (!stat_leaf(source_parent.value, source_leaf, st, error)) return false;
    if (S_ISLNK(st.st_mode))
        return fail_with(error, "link or access is not allowed");
    if (!open_parent_from(root_fd.value, target_parts, true, target_parent,
                          target_leaf, error))
        return false;
    if (::renameat(source_parent.value, source_leaf.c_str(),
                   target_parent.value, target_leaf.c_str()) != 0)
        return fail_with(error, os_error("could not rename path", errno));
    error.clear();
    return true;
}

bool Workspace::file_size(std::string_view path, uint64_t& out,
                          std::string& error) const {
    std::string relative;
    if (!normalize_relative(path, relative, error)) return false;
    int raw_fd = -1;
    std::string root_path;
    if (!impl_->snapshot(raw_fd, root_path, error)) return false;
    Fd root_fd(raw_fd);
    std::vector<std::string> parts = split_components(relative);
    Fd parent;
    std::string leaf;
    if (!open_parent_from(root_fd.value, parts, false, parent, leaf, error))
        return false;
    struct stat st {};
    if (!stat_leaf(parent.value, leaf, st, error)) return false;
    if (!S_ISREG(st.st_mode))
        return fail_with(error, "path is not a file");
    out = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
    error.clear();
    return true;
}

bool Workspace::custom_asset(std::string_view path, std::string& url,
                             std::string& error) {
    ResolvedPath resolved;
    if (!resolve(path, resolved, error)) return false;
    uint64_t size = 0;
    if (!file_size(resolved.relative, size, error)) return false;
    url = "file://" + percent_encode(resolved.absolute);
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->assets.count(url)) {
        impl_->asset_order.push_back(url);
        while (impl_->asset_order.size() > kMaxCustomAssets) {
            impl_->assets.erase(impl_->asset_order.front());
            impl_->asset_order.pop_front();
        }
    }
    impl_->assets[url] = resolved.relative;
    error.clear();
    return true;
}

bool Workspace::resolve_custom_asset(std::string_view url,
                                     std::string& absolute_path,
                                     std::string& error) const {
    std::string relative;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->assets.find(std::string(url));
        if (it != impl_->assets.end()) relative = it->second;
    }
    if (relative.empty()) {
        constexpr std::string_view kFileScheme = "file://";
        constexpr std::string_view kAssetScheme = "rbxasset://";
        std::string decoded;
        if (url.substr(0, kFileScheme.size()) == kFileScheme) {
            if (!percent_decode(url.substr(kFileScheme.size()), decoded))
                return fail_with(error, "invalid custom asset");
            std::string root_path = root();
            if (root_path.empty())
                return fail_with(error, "workspace is not configured");
            if (decoded.size() <= root_path.size() ||
                decoded.compare(0, root_path.size(), root_path) != 0 ||
                decoded[root_path.size()] != '/')
                return fail_with(error, "link or access is not allowed");
            if (!normalize_relative(
                    std::string_view(decoded).substr(root_path.size() + 1),
                    relative, error))
                return false;
        } else if (url.substr(0, kAssetScheme.size()) == kAssetScheme) {
            if (!percent_decode(url.substr(kAssetScheme.size()), decoded) ||
                !normalize_relative(decoded, relative, error))
                return fail_with(error, "invalid custom asset");
        } else {
            return fail_with(error, "invalid custom asset");
        }
    }
    ResolvedPath resolved;
    if (!resolve(relative, resolved, error)) return false;
    uint64_t size = 0;
    if (!file_size(relative, size, error)) return false;
    absolute_path = resolved.absolute;
    error.clear();
    return true;
}

std::size_t Workspace::custom_asset_count() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->assets.size();
}

void Workspace::clear_custom_assets() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->assets.clear();
    impl_->asset_order.clear();
}

std::shared_ptr<Workspace> shared_workspace() {
    static std::shared_ptr<Workspace> instance = std::make_shared<Workspace>();
    return instance;
}

Workspace& workspace() { return *shared_workspace(); }

bool configure_workspace(std::string_view root, std::string& error) {
    return workspace().configure(root, error);
}

struct FileService::Impl {
    struct Job {
        std::function<FileResult()> work;
        std::promise<FileResult> promise;
        std::size_t bytes = 0;
    };

    std::shared_ptr<Workspace> workspace;
    std::size_t capacity = kDefaultQueueCapacity;
    mutable std::mutex mutex;
    std::condition_variable ready;
    std::deque<std::shared_ptr<Job>> queue;
    std::size_t queued_bytes = 0;
    std::vector<std::thread> workers;
    bool stopping = false;

    void run() {
        for (;;) {
            std::shared_ptr<Job> job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ready.wait(lock, [this] { return stopping || !queue.empty(); });
                if (queue.empty()) {
                    if (stopping) return;
                    continue;
                }
                job = queue.front();
                queue.pop_front();
                queued_bytes -= std::min(queued_bytes, job->bytes);
            }
            FileResult result;
            try {
                result = job->work();
            } catch (const std::exception& e) {
                result.ok = false;
                result.error = e.what();
            } catch (...) {
                result.ok = false;
                result.error = "file operation failed";
            }
            job->promise.set_value(std::move(result));
        }
    }

    std::future<FileResult> submit(std::function<FileResult()> work,
                                   std::size_t bytes = 0) {
        auto job = std::make_shared<Job>();
        job->work = std::move(work);
        job->bytes = bytes;
        std::future<FileResult> future = job->promise.get_future();
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) {
                FileResult result;
                result.error = "storage is shutting down";
                job->promise.set_value(std::move(result));
                return future;
            }
            if (queue.size() >= capacity || bytes > (128u << 20) ||
                queued_bytes > (128u << 20) ||
                bytes > (128u << 20) - queued_bytes) {
                FileResult result;
                result.error = "file operation queue is full";
                job->promise.set_value(std::move(result));
                return future;
            }
            queued_bytes += bytes;
            queue.push_back(job);
        }
        ready.notify_one();
        return future;
    }

    void shutdown() {
        std::deque<std::shared_ptr<Job>> pending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping) return;
            stopping = true;
            pending.swap(queue);
            queued_bytes = 0;
        }
        for (auto& job : pending) {
            FileResult result;
            result.error = "storage is shutting down";
            job->promise.set_value(std::move(result));
        }
        ready.notify_all();
        for (std::thread& worker : workers)
            if (worker.joinable()) worker.join();
        workers.clear();
    }
};

FileService::FileService(std::shared_ptr<Workspace> workspace, unsigned workers,
                         std::size_t queue_capacity)
    : impl_(std::make_shared<Impl>()) {
    impl_->workspace =
        workspace ? std::move(workspace) : std::make_shared<Workspace>();
    impl_->capacity = std::clamp<std::size_t>(queue_capacity, 1, 1024);
    unsigned count = workers == 0 ? 1 : std::min(workers, 8u);
    for (unsigned i = 0; i < count; ++i) {
        try {
            impl_->workers.emplace_back([impl = impl_] { impl->run(); });
        } catch (...) {
            break;
        }
    }
    if (impl_->workers.empty()) {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping = true;
    }
}

FileService::~FileService() { impl_->shutdown(); }

std::future<FileResult> FileService::submit(std::function<FileResult()> work) {
    return impl_->submit(std::move(work));
}

std::future<FileResult> FileService::read_async(std::string path) {
    auto ws = impl_->workspace;
    return submit([ws, path = std::move(path)] {
        FileResult result;
        result.ok = ws->read(path, result.data, result.error);
        return result;
    });
}

std::future<FileResult> FileService::write_async(std::string path,
                                                 std::string data, bool append) {
    if (path.size() > kMaxPathBytes || data.size() > kMaxFileBytes) {
        std::promise<FileResult> promise;
        std::future<FileResult> future = promise.get_future();
        FileResult result;
        result.error = data.size() > kMaxFileBytes
                           ? "file exceeds 64 MiB"
                           : "invalid workspace path";
        promise.set_value(std::move(result));
        return future;
    }
    auto ws = impl_->workspace;
    std::size_t bytes = data.size() + path.size();
    return impl_->submit(
        [ws, path = std::move(path), data = std::move(data), append] {
            FileResult result;
            result.ok = ws->write(path, data, append, result.error);
            return result;
        },
        bytes);
}

std::future<FileResult> FileService::append_async(std::string path,
                                                  std::string data) {
    return write_async(std::move(path), std::move(data), true);
}

std::future<FileResult> FileService::load_async(std::string path) {
    auto ws = impl_->workspace;
    return submit([ws, path = std::move(path)] {
        FileResult result;
        std::string relative;
        if (!normalize_relative(path, relative, result.error)) return result;
        result.chunkname = "@" + relative;
        result.ok = ws->read(relative, result.data, result.error);
        return result;
    });
}

std::future<FileResult> FileService::list_async(std::string path, bool recursive) {
    auto ws = impl_->workspace;
    return submit([ws, path = std::move(path), recursive] {
        FileResult result;
        result.ok = ws->list(path, result.entries, result.error, recursive);
        return result;
    });
}

std::size_t FileService::queued() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->queue.size();
}

void FileService::shutdown() { impl_->shutdown(); }

FileService& file_service() {
    static FileService service(shared_workspace());
    return service;
}

std::string dialog_options_json(const DialogOptions& options, std::string& error) {
    if (options.title.size() > 1024 || options.default_path.size() > 4096 ||
        options.suggested_name.size() > 255 ||
        options.default_extension.size() > 32 ||
        options.extension_filter.size() > 64) {
        error = "invalid dialog options";
        return {};
    }
    for (const std::string* field :
         {&options.title, &options.default_path, &options.suggested_name,
          &options.default_extension}) {
        if (field->find('\0') != std::string::npos) {
            error = "invalid dialog options";
            return {};
        }
    }
    if (options.suggested_name.find_first_of("/\\") != std::string::npos ||
        options.suggested_name == "." || options.suggested_name == "..") {
        error = "invalid dialog options";
        return {};
    }
    std::vector<std::string> extensions;
    for (std::string ext : options.extension_filter) {
        if (!ext.empty() && ext.front() == '.') ext.erase(ext.begin());
        ext = lower_copy(ext);
        bool valid = !ext.empty() && ext.size() <= 16;
        for (char c : ext)
            valid = valid && ((c >= 'a' && c <= 'z') ||
                              (c >= '0' && c <= '9') || c == '*');
        if (!valid) {
            error = "invalid dialog options";
            return {};
        }
        extensions.push_back(std::move(ext));
    }
    std::string out = "{";
    bool first = true;
    auto add_string = [&](const char* key, const std::string& value) {
        if (value.empty()) return;
        if (!first) out += ',';
        first = false;
        out += '"';
        out += key;
        out += "\":\"";
        out += json_escape(value);
        out += '"';
    };
    add_string("title", options.title);
    add_string("defaultPath", options.default_path);
    add_string("suggestedName", options.suggested_name);
    add_string("defaultExtension", options.default_extension);
    if (!extensions.empty()) {
        if (!first) out += ',';
        out += "\"extensionFilter\":[";
        for (std::size_t i = 0; i < extensions.size(); ++i) {
            if (i) out += ',';
            out += '"';
            out += json_escape(extensions[i]);
            out += '"';
        }
        out += ']';
    }
    out += '}';
    if (out.size() > 8192) {
        error = "invalid dialog options";
        return {};
    }
    error.clear();
    return out;
}

bool parse_dialog_items(std::string_view json, bool multiple,
                        std::vector<DialogItem>& out, std::string& error) {
    out.clear();
    if (json.size() > (4u << 20))
        return fail_with(error, "invalid dialog result");
    Json root;
    JsonParser parser(json);
    if (!parser.parse(root))
        return fail_with(error, "invalid dialog result");
    if (multiple) {
        if (root.type != Json::Type::Array)
            return fail_with(error, "invalid dialog result");
        if (root.items.size() > 256)
            return fail_with(error, "invalid dialog result");
        for (const Json& item : root.items) {
            DialogItem parsed;
            if (!item_from_json(item, parsed, error)) return false;
            out.push_back(std::move(parsed));
        }
    } else {
        DialogItem parsed;
        if (!item_from_json(root, parsed, error)) return false;
        out.push_back(std::move(parsed));
    }
    error.clear();
    return true;
}

struct DialogService::Impl {
    struct RawResult {
        bool ok = false;
        bool cancelled = false;
        std::string payload;
        std::string error;
    };

    mutable std::mutex mutex;
    UiSend send;
    UiCancel cancel_fn;
    std::map<uint64_t, std::function<void(RawResult)>> pending;
    std::atomic<uint64_t> next_token{0};
    bool stopping = false;

    uint64_t allocate_token() {
        uint64_t token = next_token.fetch_add(1) + 1;
        if (token == 0) token = next_token.fetch_add(1) + 1;
        auto now = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        token ^= (now & 0x3fffffffULL) << 32;
        token &= 0x7fffffffffffffffULL;
        if (token == 0) token = 1;
        return token;
    }

    bool begin(int op, std::string_view content, std::string_view heading,
               int flags, std::function<void(RawResult)> complete,
               uint64_t& token, std::string& error) {
        if (content.size() > kMaxDocumentBytes || heading.size() > 8192)
            return fail_with(error, "dialog request is too large");
        UiSend sender;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopping)
                return fail_with(error, "dialog service is shutting down");
            if (!send)
                return fail_with(error, "dialog host is not wired");
            if (pending.size() >= 16)
                return fail_with(error, "too many pending dialog requests");
            sender = send;
            token = allocate_token();
            while (pending.count(token)) token = allocate_token();
            pending[token] = complete;
        }
        UiReply immediate;
        std::string send_error;
        bool sent = false;
        try {
            sent = sender(op, content, heading, flags, token, immediate,
                          send_error);
        } catch (const std::exception& e) {
            send_error = e.what();
        } catch (...) {
            send_error = "dialog host failed";
        }
        if (!sent || immediate.status == 2) {
            std::function<void(RawResult)> callback;
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto it = pending.find(token);
                if (it != pending.end()) {
                    callback = std::move(it->second);
                    pending.erase(it);
                }
            }
            if (callback) {
                RawResult result;
                result.error = !send_error.empty()
                                   ? send_error
                                   : (immediate.payload.empty()
                                          ? "dialog request failed"
                                          : immediate.payload);
                callback(std::move(result));
            }
            error.clear();
            return true;
        }
        if (immediate.status == 0) {
            deliver(token, 0, immediate.payload);
        } else if (immediate.status != 1) {
            std::function<void(RawResult)> callback;
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto it = pending.find(token);
                if (it != pending.end()) {
                    callback = std::move(it->second);
                    pending.erase(it);
                }
            }
            if (callback) {
                RawResult result;
                result.error = "invalid dialog host reply";
                callback(std::move(result));
            }
        }
        error.clear();
        return true;
    }

    bool deliver(uint64_t token, int status, std::string payload) {
        std::function<void(RawResult)> callback;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto it = pending.find(token);
            if (it == pending.end()) return false;
            callback = std::move(it->second);
            pending.erase(it);
        }
        RawResult result;
        if (status == 0 && payload.size() > kMaxDocumentBytes) {
            result.error = "dialog reply is too large";
        } else if (status == 0) {
            result.ok = true;
            result.cancelled = payload == "null";
            result.payload = std::move(payload);
        } else {
            if (payload.size() > 4096) payload.resize(4096);
            result.error = payload.empty() ? "dialog request failed"
                                           : std::move(payload);
        }
        try {
            callback(std::move(result));
        } catch (...) {
        }
        return true;
    }
};

DialogService::DialogService() : impl_(std::make_shared<Impl>()) {}
DialogService::~DialogService() { shutdown(); }

void DialogService::set_transport(UiSend send, UiCancel cancel) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->send = std::move(send);
    impl_->cancel_fn = std::move(cancel);
    impl_->stopping = false;
}

bool DialogService::transport_ready() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return static_cast<bool>(impl_->send);
}

std::future<DialogResult> DialogService::dialog_async(DialogKind kind,
                                                      DialogOptions options) {
    uint64_t token = 0;
    return dialog_async(kind, std::move(options), token);
}

std::future<DialogResult> DialogService::dialog_async(DialogKind kind,
                                                      DialogOptions options,
                                                      uint64_t& token) {
    token = 0;
    auto promise = std::make_shared<std::promise<DialogResult>>();
    std::future<DialogResult> future = promise->get_future();
    if (options.content.size() > kMaxDocumentBytes) {
        DialogResult result;
        result.error = "dialog content exceeds 16 MiB";
        promise->set_value(std::move(result));
        return future;
    }
    std::string heading;
    std::string error;
    heading = dialog_options_json(options, error);
    if (!error.empty()) {
        DialogResult result;
        result.error = error;
        promise->set_value(std::move(result));
        return future;
    }
    bool multiple = kind == DialogKind::OpenFiles;
    auto complete = [promise, multiple](Impl::RawResult raw) {
        DialogResult result;
        if (!raw.ok) {
            result.error = raw.error;
        } else if (raw.cancelled) {
            result.ok = true;
            result.cancelled = true;
        } else {
            result.ok = parse_dialog_items(raw.payload, multiple, result.items,
                                           result.error);
            if (result.ok && result.items.empty()) result.cancelled = true;
        }
        promise->set_value(std::move(result));
    };
    if (!impl_->begin(static_cast<int>(kind), options.content, heading, 0,
                      std::move(complete), token, error)) {
        DialogResult result;
        result.error = error;
        promise->set_value(std::move(result));
    }
    return future;
}

std::future<DialogResult> DialogService::open_file_async(DialogOptions options) {
    return dialog_async(DialogKind::OpenFile, std::move(options));
}

std::future<DialogResult> DialogService::open_files_async(DialogOptions options) {
    return dialog_async(DialogKind::OpenFiles, std::move(options));
}

std::future<DialogResult> DialogService::open_folder_async(DialogOptions options) {
    return dialog_async(DialogKind::OpenFolder, std::move(options));
}

std::future<DialogResult> DialogService::save_file_async(DialogOptions options) {
    return dialog_async(DialogKind::SaveFile, std::move(options));
}

std::future<MessageBoxResult> DialogService::messagebox_async(std::string text,
                                                              std::string caption,
                                                              int flags) {
    uint64_t token = 0;
    return messagebox_async(std::move(text), std::move(caption), flags, token);
}

std::future<MessageBoxResult> DialogService::messagebox_async(std::string text,
                                                              std::string caption,
                                                              int flags,
                                                              uint64_t& token) {
    token = 0;
    auto promise = std::make_shared<std::promise<MessageBoxResult>>();
    std::future<MessageBoxResult> future = promise->get_future();
    if (text.size() > 1024 * 1024 || caption.size() > 4096 ||
        text.find('\0') != std::string::npos ||
        caption.find('\0') != std::string::npos || (flags & 15) > 6) {
        MessageBoxResult result;
        result.error = (flags & 15) > 6
                           ? "unsupported messagebox button flags"
                           : "invalid messagebox text";
        promise->set_value(std::move(result));
        return future;
    }
    std::string error;
    auto complete = [promise](Impl::RawResult raw) {
        MessageBoxResult result;
        if (raw.cancelled) {
            result.error = "messagebox cancelled";
            promise->set_value(std::move(result));
            return;
        }
        if (!raw.ok) {
            result.error = raw.error;
            promise->set_value(std::move(result));
            return;
        }
        char* end = nullptr;
        errno = 0;
        long choice = raw.payload.size() <= 16
                          ? std::strtol(raw.payload.c_str(), &end, 10)
                          : -1;
        if (raw.payload.size() > 16 || errno != 0 ||
            end == raw.payload.c_str() || *end != '\0' || choice < 0 ||
            choice > 100) {
            result.error = "invalid messagebox result";
        } else {
            result.ok = true;
            result.choice = static_cast<int>(choice);
        }
        promise->set_value(std::move(result));
    };
    if (!impl_->begin(kOpMessageBox, text, caption, flags, std::move(complete),
                      token, error)) {
        MessageBoxResult result;
        result.error = error;
        promise->set_value(std::move(result));
    }
    return future;
}

DialogResult DialogService::dialog(DialogKind kind, DialogOptions options,
                                   std::chrono::milliseconds timeout) {
    uint64_t token = 0;
    std::future<DialogResult> future =
        dialog_async(kind, std::move(options), token);
    if (timeout.count() > 0 &&
        future.wait_for(timeout) != std::future_status::ready) {
        if (token != 0) cancel(token);
        DialogResult result;
        result.error = "dialog timed out";
        return result;
    }
    return future.get();
}

MessageBoxResult DialogService::messagebox(std::string text, std::string caption,
                                           int flags,
                                           std::chrono::milliseconds timeout) {
    uint64_t token = 0;
    std::future<MessageBoxResult> future =
        messagebox_async(std::move(text), std::move(caption), flags, token);
    if (timeout.count() > 0 &&
        future.wait_for(timeout) != std::future_status::ready) {
        if (token != 0) cancel(token);
        MessageBoxResult result;
        result.error = "messagebox timed out";
        return result;
    }
    return future.get();
}

std::future<DocumentResult> DialogService::document_async(int op, std::string uri,
                                                          std::string content,
                                                          int flags) {
    auto promise = std::make_shared<std::promise<DocumentResult>>();
    std::future<DocumentResult> future = promise->get_future();
    bool valid_op = op >= kOpDocumentName && op <= kOpDocumentMakeFolder;
    if (op == kOpDocumentMakeFolder &&
        (content.empty() || content.size() > 255 || content == "." ||
         content == ".." ||
         content.find_first_of("/\\") != std::string::npos)) {
        DocumentResult result;
        result.error = "invalid folder name";
        promise->set_value(std::move(result));
        return future;
    }
    if (!valid_op || uri.rfind("content://", 0) != 0 || uri.size() > 8192 ||
        uri.find('\0') != std::string::npos ||
        content.size() > kMaxDocumentBytes) {
        DocumentResult result;
        result.error = !valid_op ? "unknown document operation"
                                 : "a selected content URI is required";
        promise->set_value(std::move(result));
        return future;
    }
    uint64_t token = 0;
    std::string error;
    auto complete = [promise, op](Impl::RawResult raw) {
        DocumentResult result;
        if (raw.cancelled) {
            result.error = "document operation cancelled";
            promise->set_value(std::move(result));
            return;
        }
        if (!raw.ok) {
            result.error = raw.error;
            promise->set_value(std::move(result));
            return;
        }
        if (op == kOpDocumentList) {
            result.ok = parse_dialog_items(raw.payload, true, result.items,
                                           result.error);
        } else if (op == kOpDocumentMakeFolder) {
            result.ok = parse_dialog_items(raw.payload, false, result.items,
                                           result.error);
        } else {
            result.ok = true;
            result.data = std::move(raw.payload);
        }
        promise->set_value(std::move(result));
    };
    if (!impl_->begin(op, content, uri, flags, std::move(complete), token,
                      error)) {
        DocumentResult result;
        result.error = error;
        promise->set_value(std::move(result));
    }
    return future;
}

std::future<DocumentResult> DialogService::document_name_async(std::string uri) {
    return document_async(kOpDocumentName, std::move(uri));
}

std::future<DocumentResult> DialogService::document_read_async(std::string uri) {
    return document_async(kOpDocumentRead, std::move(uri));
}

std::future<DocumentResult> DialogService::document_write_async(std::string uri,
                                                                std::string data,
                                                                bool append) {
    return document_async(append ? kOpDocumentAppend : kOpDocumentWrite,
                          std::move(uri), std::move(data));
}

std::future<DocumentResult> DialogService::document_list_async(std::string uri,
                                                               bool recursive) {
    return document_async(kOpDocumentList, std::move(uri), {},
                          recursive ? 1 : 0);
}

std::future<DocumentResult> DialogService::document_delete_async(std::string uri) {
    return document_async(kOpDocumentDelete, std::move(uri));
}

std::future<DocumentResult> DialogService::document_make_folder_async(
    std::string uri, std::string name) {
    return document_async(kOpDocumentMakeFolder, std::move(uri),
                          std::move(name));
}

bool DialogService::deliver_reply(uint64_t token, std::string_view payload) {
    if (payload.empty()) return false;
    int status = static_cast<unsigned char>(payload.front());
    if (status == 1) return true;
    if (status != 0 && status != 2) return false;
    if (payload.size() > kMaxDocumentBytes + 1)
        return impl_->deliver(token, 2, "dialog reply is too large");
    return impl_->deliver(token, status, std::string(payload.substr(1)));
}

bool DialogService::cancel(uint64_t token) {
    std::function<void(Impl::RawResult)> callback;
    UiCancel cancel_fn;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto it = impl_->pending.find(token);
        if (it == impl_->pending.end()) return false;
        callback = std::move(it->second);
        impl_->pending.erase(it);
        cancel_fn = impl_->cancel_fn;
    }
    if (cancel_fn) {
        try {
            cancel_fn(token);
        } catch (...) {
        }
    }
    Impl::RawResult result;
    result.ok = true;
    result.cancelled = true;
    result.payload = "null";
    try {
        callback(std::move(result));
    } catch (...) {
    }
    return true;
}

std::size_t DialogService::pending() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->pending.size();
}

void DialogService::shutdown(std::string_view error) {
    std::map<uint64_t, std::function<void(Impl::RawResult)>> pending;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping = true;
        pending.swap(impl_->pending);
    }
    for (auto& [token, callback] : pending) {
        (void)token;
        Impl::RawResult result;
        result.error = std::string(error.substr(0, 4096));
        try {
            callback(std::move(result));
        } catch (...) {
        }
    }
}

DialogService& dialog_service() {
    static DialogService service;
    return service;
}

}
