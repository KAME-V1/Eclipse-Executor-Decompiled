#include "websocket_runtime.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

namespace r744::websocket_runtime {
namespace {

using Clock = std::chrono::steady_clock;

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.remove_suffix(1);
    return text;
}

bool has_token(std::string_view list, std::string_view token) {
    std::size_t pos = 0;
    while (pos <= list.size()) {
        std::size_t comma = list.find(',', pos);
        std::string_view part = trim(list.substr(
            pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos));
        if (lower(part) == lower(token)) return true;
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return false;
}

bool valid_token(std::string_view text) {
    if (text.empty()) return false;
    for (unsigned char c : text) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') ||
                  std::string_view("!#$%&'*+-.^_`|~").find(static_cast<char>(c)) !=
                      std::string_view::npos;
        if (!ok) return false;
    }
    return true;
}

bool valid_header_value(std::string_view text) {
    for (unsigned char c : text)
        if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
    return true;
}

bool valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        std::uint32_t min_cp = 0;
        if ((c & 0xe0) == 0xc0) {
            cp = c & 0x1f;
            extra = 1;
            min_cp = 0x80;
        } else if ((c & 0xf0) == 0xe0) {
            cp = c & 0x0f;
            extra = 2;
            min_cp = 0x800;
        } else if ((c & 0xf8) == 0xf0) {
            cp = c & 0x07;
            extra = 3;
            min_cp = 0x10000;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (std::size_t j = 1; j <= extra; ++j) {
            unsigned char next = static_cast<unsigned char>(text[i + j]);
            if ((next & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (next & 0x3f);
        }
        if (cp < min_cp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        i += extra + 1;
    }
    return true;
}

bool valid_received_close_code(std::uint16_t code) {
    if (code >= 3000 && code <= 4999) return true;
    if (code < 1000 || code > 1014) return false;
    return code != 1004 && code != 1005 && code != 1006;
}

bool valid_sent_close_code(std::uint16_t code) {
    return valid_received_close_code(code);
}

std::string errno_text(const char* what) {
    return std::string(what) + ": " + std::strerror(errno);
}

void random_bytes(void* data, std::size_t size) {
    auto* bytes = static_cast<unsigned char*>(data);
    int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::size_t done = 0;
        while (done < size) {
            ssize_t n = ::read(fd, bytes + done, size - done);
            if (n <= 0) break;
            done += static_cast<std::size_t>(n);
        }
        ::close(fd);
        if (done == size) return;
    }
    std::random_device device;
    for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<unsigned char>(device());
}

std::string base64_encode(std::string_view data) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < data.size(); i += 3) {
        std::uint32_t value = static_cast<unsigned char>(data[i]) << 16;
        int count = 1;
        if (i + 1 < data.size()) {
            value |= static_cast<unsigned char>(data[i + 1]) << 8;
            ++count;
        }
        if (i + 2 < data.size()) {
            value |= static_cast<unsigned char>(data[i + 2]);
            ++count;
        }
        out.push_back(kTable[(value >> 18) & 63]);
        out.push_back(kTable[(value >> 12) & 63]);
        out.push_back(count > 1 ? kTable[(value >> 6) & 63] : '=');
        out.push_back(count > 2 ? kTable[value & 63] : '=');
    }
    return out;
}

std::string sha1(std::string_view data) {
    std::uint32_t h[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u,
                          0xc3d2e1f0u};
    std::string msg(data);
    std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    msg.push_back(static_cast<char>(0x80));
    while (msg.size() % 64 != 56) msg.push_back('\0');
    for (int i = 7; i >= 0; --i)
        msg.push_back(static_cast<char>(bits >> (i * 8)));
    auto rotl = [](std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(msg.data() + off + i * 4);
            w[i] = (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
                   (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5a827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdcu;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6u;
            }
            std::uint32_t tmp = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = tmp;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::string out;
    for (std::uint32_t value : h)
        for (int i = 3; i >= 0; --i)
            out.push_back(static_cast<char>(value >> (i * 8)));
    return out;
}

std::string accept_key(std::string_view key) {
    return base64_encode(sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
}

struct Url {
    bool tls = false;
    std::string host;
    std::uint16_t port = 80;
    bool explicit_port = false;
    std::string target = "/";

    std::string origin() const {
        std::string out = tls ? "wss://" : "ws://";
        out += host_header();
        return out;
    }
    std::string host_header() const {
        std::string out = host.find(':') == std::string::npos ? host : "[" + host + "]";
        if (explicit_port) out += ":" + std::to_string(port);
        return out;
    }
};

bool parse_url(const std::string& text, Url& url, std::string& error) {
    for (unsigned char c : text)
        if (c <= 0x20 || c == 0x7f) {
            error = "invalid websocket url";
            return false;
        }
    std::size_t scheme_end = text.find("://");
    if (scheme_end == std::string::npos) {
        error = "websocket url must start with ws:// or wss://";
        return false;
    }
    std::string scheme = lower(std::string_view(text).substr(0, scheme_end));
    if (scheme == "ws" || scheme == "http") {
        url.tls = false;
        url.port = 80;
    } else if (scheme == "wss" || scheme == "https") {
        url.tls = true;
        url.port = 443;
    } else {
        error = "unsupported websocket url scheme: " + scheme;
        return false;
    }
    std::string rest = text.substr(scheme_end + 3);
    std::size_t fragment = rest.find('#');
    if (fragment != std::string::npos) rest.erase(fragment);
    std::size_t path_pos = rest.find_first_of("/?");
    std::string authority = rest.substr(0, path_pos);
    std::string path = path_pos == std::string::npos ? "/" : rest.substr(path_pos);
    if (path.empty() || path[0] == '?') path = "/" + path;
    if (authority.empty() || authority.find('@') != std::string::npos) {
        error = "invalid websocket url authority";
        return false;
    }
    url.explicit_port = false;
    if (authority.front() == '[') {
        std::size_t close_bracket = authority.find(']');
        if (close_bracket == std::string::npos || close_bracket == 1) {
            error = "invalid websocket url host";
            return false;
        }
        url.host = authority.substr(1, close_bracket - 1);
        std::string tail = authority.substr(close_bracket + 1);
        if (!tail.empty()) {
            if (tail.front() != ':' || tail.size() == 1) {
                error = "invalid websocket url port";
                return false;
            }
            authority = tail.substr(1);
            url.explicit_port = true;
        }
    } else {
        std::size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            url.host = authority.substr(0, colon);
            authority = authority.substr(colon + 1);
            url.explicit_port = true;
        } else {
            url.host = authority;
        }
    }
    if (url.explicit_port) {
        if (authority.empty() || authority.size() > 5) {
            error = "invalid websocket url port";
            return false;
        }
        long port = 0;
        for (char c : authority) {
            if (c < '0' || c > '9') {
                error = "invalid websocket url port";
                return false;
            }
            port = port * 10 + (c - '0');
        }
        if (port < 1 || port > 65535) {
            error = "invalid websocket url port";
            return false;
        }
        url.port = static_cast<std::uint16_t>(port);
    }
    if (url.host.empty()) {
        error = "invalid websocket url host";
        return false;
    }
    url.target = path;
    return true;
}

std::string resolve_redirect(const Url& base, const std::string& location) {
    if (location.find("://") != std::string::npos) return location;
    if (location.rfind("//", 0) == 0)
        return std::string(base.tls ? "wss:" : "ws:") + location;
    if (!location.empty() && location.front() == '/') return base.origin() + location;
    if (!location.empty() && location.front() == '?') {
        std::string target = base.target.substr(0, base.target.find('?'));
        return base.origin() + target + location;
    }
    std::string target = base.target.substr(0, base.target.find('?'));
    std::size_t slash = target.rfind('/');
    std::string dir = slash == std::string::npos ? "/" : target.substr(0, slash + 1);
    return base.origin() + dir + location;
}

bool set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int remaining_ms(Clock::time_point deadline) {
    auto now = Clock::now();
    if (now >= deadline) return 0;
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
}

bool wait_fd(int fd, bool want_read, Clock::time_point deadline, std::string& error) {
    while (true) {
        int timeout = remaining_ms(deadline);
        if (timeout <= 0) {
            error = "websocket handshake timed out";
            return false;
        }
        pollfd pfd{fd, static_cast<short>(want_read ? POLLIN : POLLOUT), 0};
        int result = ::poll(&pfd, 1, timeout);
        if (result > 0) return true;
        if (result == 0) {
            error = "websocket handshake timed out";
            return false;
        }
        if (errno != EINTR) {
            error = errno_text("websocket poll failed");
            return false;
        }
    }
}

struct Transport {
    int fd = -1;
    virtual ~Transport() = default;
    virtual IoStatus read(void* data, std::size_t capacity, std::size_t& size,
                          std::string& error) = 0;
    virtual IoStatus write(const void* data, std::size_t size, std::size_t& written,
                           std::string& error) = 0;
    virtual void shutdown() = 0;
};

struct PlainTransport final : Transport {
    IoStatus read(void* data, std::size_t capacity, std::size_t& size,
                  std::string& error) override {
        ssize_t n = ::recv(fd, data, capacity, 0);
        if (n > 0) {
            size = static_cast<std::size_t>(n);
            return IoStatus::Ok;
        }
        if (n == 0) return IoStatus::Eof;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return IoStatus::WouldBlockRead;
        if (errno == EINTR) return IoStatus::WouldBlockRead;
        error = errno_text("websocket read failed");
        return IoStatus::Error;
    }
    IoStatus write(const void* data, std::size_t size, std::size_t& written,
                   std::string& error) override {
        ssize_t n = ::send(fd, data, size, MSG_NOSIGNAL);
        if (n > 0) {
            written = static_cast<std::size_t>(n);
            return IoStatus::Ok;
        }
        if (n == 0) return IoStatus::WouldBlockWrite;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return IoStatus::WouldBlockWrite;
        error = errno_text("websocket write failed");
        return IoStatus::Error;
    }
    void shutdown() override {
        if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
    }
};

struct TlsTransport final : Transport {
    std::unique_ptr<TlsSession> session;
    IoStatus read(void* data, std::size_t capacity, std::size_t& size,
                  std::string& error) override {
        if (!session) {
            error = "websocket TLS session is unavailable";
            return IoStatus::Error;
        }
        return session->read(data, capacity, size, error);
    }
    IoStatus write(const void* data, std::size_t size, std::size_t& written,
                   std::string& error) override {
        if (!session) {
            error = "websocket TLS session is unavailable";
            return IoStatus::Error;
        }
        return session->write(data, size, written, error);
    }
    void shutdown() override {
        if (session) session->shutdown();
        if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
    }
};

struct SslApi {
    void* handle = nullptr;
    const void* (*tls_client_method)() = nullptr;
    void* (*ctx_new)(const void*) = nullptr;
    void (*ctx_free)(void*) = nullptr;
    void* (*ssl_new)(void*) = nullptr;
    void (*ssl_free)(void*) = nullptr;
    int (*set_fd)(void*, int) = nullptr;
    long (*ssl_ctrl)(void*, int, long, void*) = nullptr;
    int (*connect)(void*) = nullptr;
    int (*read)(void*, void*, int) = nullptr;
    int (*write)(void*, const void*, int) = nullptr;
    int (*shutdown)(void*) = nullptr;
    int (*get_error)(const void*, int) = nullptr;
    void (*ctx_set_verify)(void*, int, void*) = nullptr;
    int (*ctx_set_default_verify_paths)(void*) = nullptr;
    int (*ctx_load_verify_locations)(void*, const char*, const char*) = nullptr;
    int (*set1_host)(void*, const char*) = nullptr;
    long (*get_verify_result)(const void*) = nullptr;
    unsigned long (*err_get_error)() = nullptr;
    const char* (*err_reason_error_string)(unsigned long) = nullptr;

    bool ready = false;

    bool complete() const {
        return handle && tls_client_method && ctx_new && ctx_free && ssl_new &&
               ssl_free && set_fd && ssl_ctrl && connect && read && write &&
               shutdown && get_error && ctx_set_verify && set1_host &&
               get_verify_result;
    }

    void clear(bool close_handle = true) {
        if (close_handle && handle &&
            handle != reinterpret_cast<void*>(1))
            ::dlclose(handle);
        handle = nullptr;
        tls_client_method = nullptr;
        ctx_new = nullptr;
        ctx_free = nullptr;
        ssl_new = nullptr;
        ssl_free = nullptr;
        set_fd = nullptr;
        ssl_ctrl = nullptr;
        connect = nullptr;
        read = nullptr;
        write = nullptr;
        shutdown = nullptr;
        get_error = nullptr;
        ctx_set_verify = nullptr;
        ctx_set_default_verify_paths = nullptr;
        ctx_load_verify_locations = nullptr;
        set1_host = nullptr;
        get_verify_result = nullptr;
        err_get_error = nullptr;
        err_reason_error_string = nullptr;
        ready = false;
    }

    bool resolve(void* candidate) {
        handle = candidate;
        auto sym = [this](const char* name) {
            return ::dlsym(handle == reinterpret_cast<void*>(1) ? RTLD_DEFAULT
                                                                 : handle,
                           name);
        };
        tls_client_method =
            reinterpret_cast<decltype(tls_client_method)>(sym("TLS_client_method"));
        ctx_new = reinterpret_cast<decltype(ctx_new)>(sym("SSL_CTX_new"));
        ctx_free = reinterpret_cast<decltype(ctx_free)>(sym("SSL_CTX_free"));
        ssl_new = reinterpret_cast<decltype(ssl_new)>(sym("SSL_new"));
        ssl_free = reinterpret_cast<decltype(ssl_free)>(sym("SSL_free"));
        set_fd = reinterpret_cast<decltype(set_fd)>(sym("SSL_set_fd"));
        ssl_ctrl = reinterpret_cast<decltype(ssl_ctrl)>(sym("SSL_ctrl"));
        connect = reinterpret_cast<decltype(connect)>(sym("SSL_connect"));
        read = reinterpret_cast<decltype(read)>(sym("SSL_read"));
        write = reinterpret_cast<decltype(write)>(sym("SSL_write"));
        shutdown = reinterpret_cast<decltype(shutdown)>(sym("SSL_shutdown"));
        get_error = reinterpret_cast<decltype(get_error)>(sym("SSL_get_error"));
        ctx_set_verify =
            reinterpret_cast<decltype(ctx_set_verify)>(sym("SSL_CTX_set_verify"));
        ctx_set_default_verify_paths = reinterpret_cast<decltype(
            ctx_set_default_verify_paths)>(sym("SSL_CTX_set_default_verify_paths"));
        ctx_load_verify_locations = reinterpret_cast<decltype(ctx_load_verify_locations)>(
            sym("SSL_CTX_load_verify_locations"));
        set1_host = reinterpret_cast<decltype(set1_host)>(sym("SSL_set1_host"));
        get_verify_result =
            reinterpret_cast<decltype(get_verify_result)>(sym("SSL_get_verify_result"));
        err_get_error =
            reinterpret_cast<decltype(err_get_error)>(sym("ERR_get_error"));
        err_reason_error_string = reinterpret_cast<decltype(err_reason_error_string)>(
            sym("ERR_reason_error_string"));
        if (complete()) {
            ready = true;
            return true;
        }
        clear();
        return false;
    }

    bool load() {
        if (ready) return true;
        if (::dlsym(RTLD_DEFAULT, "TLS_client_method") != nullptr &&
            resolve(reinterpret_cast<void*>(1)))
            return true;
        for (const char* name : {"libssl.so", "libboringssl.so", "libssl.so.3",
                                 "libssl.so.1.1", "libssl.so.1.0.0"}) {
            void* candidate = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (candidate && resolve(candidate)) return true;
        }
        return false;
    }

    std::string error_text(const char* what) {
        std::string out = what;
        if (err_get_error && err_reason_error_string) {
            unsigned long code = err_get_error();
            if (code != 0) {
                const char* reason = err_reason_error_string(code);
                if (reason) out += std::string(": ") + reason;
            }
        }
        return out;
    }
};

SslApi& ssl_api() {
    static SslApi api;
    static std::once_flag once;
    std::call_once(once, [] { api.load(); });
    return api;
}

class OpenSslSession final : public TlsSession {
public:
    OpenSslSession(SslApi& api, void* ctx, void* ssl) : api_(api), ctx_(ctx), ssl_(ssl) {}
    ~OpenSslSession() override {
        if (ssl_ && api_.ssl_free) api_.ssl_free(ssl_);
        if (ctx_ && api_.ctx_free) api_.ctx_free(ctx_);
    }

    IoStatus read(void* data, std::size_t capacity, std::size_t& size,
                  std::string& error) override {
        if (!ssl_ || !data || capacity == 0) {
            error = "websocket TLS read failed";
            return IoStatus::Error;
        }
        int want = static_cast<int>(std::min<std::size_t>(capacity, 1u << 20));
        int n = api_.read(ssl_, data, want);
        if (n > want) {
            error = "websocket TLS read failed";
            return IoStatus::Error;
        }
        if (n > 0) {
            size = static_cast<std::size_t>(n);
            return IoStatus::Ok;
        }
        return map_error(n, "websocket TLS read failed", error);
    }

    IoStatus write(const void* data, std::size_t size, std::size_t& written,
                   std::string& error) override {
        if (!ssl_ || !data || size == 0) {
            error = "websocket TLS write failed";
            return IoStatus::Error;
        }
        int want = static_cast<int>(std::min<std::size_t>(size, 1u << 20));
        int n = api_.write(ssl_, data, want);
        if (n > want) {
            error = "websocket TLS write failed";
            return IoStatus::Error;
        }
        if (n > 0) {
            written = static_cast<std::size_t>(n);
            return IoStatus::Ok;
        }
        return map_error(n, "websocket TLS write failed", error);
    }

    void shutdown() override {
        if (!shutdown_done_ && ssl_ && api_.shutdown) {
            shutdown_done_ = true;
            api_.shutdown(ssl_);
        }
    }

private:
    IoStatus map_error(int result, const char* what, std::string& error) {
        int code = api_.get_error(ssl_, result);
        if (code == 2) return IoStatus::WouldBlockRead;
        if (code == 3) return IoStatus::WouldBlockWrite;
        if (code == 6) return IoStatus::Eof;
        if (code == 5 && result == 0) return IoStatus::Eof;
        error = api_.error_text(what);
        return IoStatus::Error;
    }

    SslApi& api_;
    void* ctx_ = nullptr;
    void* ssl_ = nullptr;
    bool shutdown_done_ = false;
};

bool is_ip_literal(const std::string& host) {
    in_addr v4{};
    in6_addr v6{};
    return ::inet_pton(AF_INET, host.c_str(), &v4) == 1 ||
           ::inet_pton(AF_INET6, host.c_str(), &v6) == 1;
}

}

bool tls_available() { return ssl_api().ready && ssl_api().complete(); }

std::unique_ptr<TlsSession> default_tls_session(int fd, const std::string& host,
                                                int timeout_ms, std::string& error) {
    SslApi& api = ssl_api();
    if (fd < 0 || host.empty() || host.size() > 1024 ||
        host.find_first_of("\r\n\0") != std::string::npos) {
        error = "websocket TLS handshake failed";
        return nullptr;
    }
    timeout_ms = std::clamp(timeout_ms, 1, 30000);
    if (!api.ready || !api.complete()) {
        error = "wss:// requires a TLS library (libssl) or a TLS hook";
        return nullptr;
    }
    void* ctx = api.ctx_new(api.tls_client_method());
    if (!ctx) {
        error = api.error_text("could not create TLS context");
        return nullptr;
    }
    api.ctx_set_verify(ctx, 1, nullptr);
    bool ca_loaded = false;
    if (api.ctx_set_default_verify_paths)
        ca_loaded = api.ctx_set_default_verify_paths(ctx) == 1;
    if (api.ctx_load_verify_locations) {
        ca_loaded = api.ctx_load_verify_locations(
                        ctx, nullptr, "/system/etc/security/cacerts") == 1 ||
                    ca_loaded;
        for (const char* file : {"/etc/ssl/certs/ca-certificates.crt",
                                 "/etc/pki/tls/certs/ca-bundle.crt",
                                 "/etc/ssl/cert.pem"}) {
            if (api.ctx_load_verify_locations(ctx, file, nullptr) == 1) {
                ca_loaded = true;
                break;
            }
        }
    }
    (void)ca_loaded;
    void* ssl = api.ssl_new(ctx);
    if (!ssl || api.set_fd(ssl, fd) != 1) {
        error = api.error_text("could not create TLS session");
        if (ssl) api.ssl_free(ssl);
        api.ctx_free(ctx);
        return nullptr;
    }
    if (!is_ip_literal(host))
        api.ssl_ctrl(ssl, 55, 0, const_cast<char*>(host.c_str()));
    api.set1_host(ssl, host.c_str());
    auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeout_ms, 1));
    while (true) {
        int result = api.connect(ssl);
        if (result == 1) break;
        int code = api.get_error(ssl, result);
        if (code == 2 || code == 3) {
            if (!wait_fd(fd, code == 2, deadline, error)) {
                api.ssl_free(ssl);
                api.ctx_free(ctx);
                return nullptr;
            }
            continue;
        }
        error = api.error_text("websocket TLS handshake failed");
        api.ssl_free(ssl);
        api.ctx_free(ctx);
        return nullptr;
    }
    if (api.get_verify_result(ssl) != 0) {
        error = "websocket TLS certificate verification failed for " + host;
        api.ssl_free(ssl);
        api.ctx_free(ctx);
        return nullptr;
    }
    return std::make_unique<OpenSslSession>(api, ctx, ssl);
}

namespace {

int tcp_connect(const Url& url, int timeout_ms, std::string& error) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* results = nullptr;
    std::string service = std::to_string(url.port);
    int gai = ::getaddrinfo(url.host.c_str(), service.c_str(), &hints, &results);
    if (gai != 0) {
        error = "could not resolve " + url.host + ": " + ::gai_strerror(gai);
        return -1;
    }
    auto deadline = Clock::now() + std::chrono::milliseconds(std::max(timeout_ms, 1));
    std::string last_error = "websocket connect failed";
    for (addrinfo* item = results; item; item = item->ai_next) {
        int fd = ::socket(item->ai_family, item->ai_socktype | SOCK_CLOEXEC,
                          item->ai_protocol);
        if (fd < 0) {
            last_error = errno_text("websocket socket failed");
            continue;
        }
        if (!set_nonblocking(fd)) {
            last_error = errno_text("websocket socket failed");
            ::close(fd);
            continue;
        }
        int result = ::connect(fd, item->ai_addr, item->ai_addrlen);
        if (result != 0 && errno == EINPROGRESS) {
            std::string wait_error;
            if (!wait_fd(fd, false, deadline, wait_error)) {
                last_error = wait_error == "websocket handshake timed out"
                                 ? "websocket connect timed out"
                                 : wait_error;
                ::close(fd);
                continue;
            }
            int socket_error = 0;
            socklen_t length = sizeof(socket_error);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) != 0 ||
                socket_error != 0) {
                last_error = std::string("websocket connect failed: ") +
                             std::strerror(socket_error != 0 ? socket_error : errno);
                ::close(fd);
                continue;
            }
        } else if (result != 0) {
            last_error = errno_text("websocket connect failed");
            ::close(fd);
            continue;
        }
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        ::freeaddrinfo(results);
        return fd;
    }
    ::freeaddrinfo(results);
    error = last_error;
    return -1;
}

bool write_all(Transport& transport, std::string_view data,
               Clock::time_point deadline, std::string& error) {
    std::size_t done = 0;
    while (done < data.size()) {
        std::size_t written = 0;
        IoStatus status =
            transport.write(data.data() + done, data.size() - done, written, error);
        if (status == IoStatus::Ok) {
            if (written == 0 || written > data.size() - done) {
                error = "websocket transport write failed";
                return false;
            }
            done += written;
        } else if (status == IoStatus::WouldBlockRead ||
                   status == IoStatus::WouldBlockWrite) {
            if (!wait_fd(transport.fd, status == IoStatus::WouldBlockRead, deadline,
                         error))
                return false;
        } else {
            if (error.empty()) error = "websocket connection closed during handshake";
            return false;
        }
    }
    return true;
}

struct HandshakeResult {
    int status = 0;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string leftover;

    std::string header(const std::string& name) const {
        std::string out;
        for (const auto& [key, value] : headers) {
            if (key != name) continue;
            if (!out.empty()) out += ",";
            out += value;
        }
        return out;
    }
};

bool read_handshake(Transport& transport, Clock::time_point deadline,
                    HandshakeResult& result, std::string& error) {
    std::string buffer;
    std::array<char, 8192> chunk{};
    std::size_t header_end = std::string::npos;
    while ((header_end = buffer.find("\r\n\r\n")) == std::string::npos) {
        if (buffer.size() > 65536) {
            error = "websocket handshake response is too large";
            return false;
        }
        std::size_t size = 0;
        IoStatus status = transport.read(chunk.data(), chunk.size(), size, error);
        if (status == IoStatus::Ok) {
            if (size == 0 || size > chunk.size() ||
                buffer.size() + size > 73728) {
                error = "websocket handshake response is too large";
                return false;
            }
            buffer.append(chunk.data(), size);
        } else if (status == IoStatus::WouldBlockRead ||
                   status == IoStatus::WouldBlockWrite) {
            if (!wait_fd(transport.fd, status == IoStatus::WouldBlockRead, deadline,
                         error))
                return false;
        } else {
            if (error.empty()) error = "websocket connection closed during handshake";
            return false;
        }
    }
    result.leftover = buffer.substr(header_end + 4);
    std::string head = buffer.substr(0, header_end);
    std::size_t line_end = head.find("\r\n");
    std::string status_line = head.substr(0, line_end);
    if (status_line.rfind("HTTP/", 0) != 0) {
        error = "invalid websocket handshake response";
        return false;
    }
    std::size_t space = status_line.find(' ');
    if (space == std::string::npos) {
        error = "invalid websocket handshake response";
        return false;
    }
    result.status = std::atoi(status_line.c_str() + space + 1);
    std::size_t pos = line_end == std::string::npos ? head.size() : line_end + 2;
    while (pos < head.size()) {
        std::size_t end = head.find("\r\n", pos);
        std::string line = head.substr(
            pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? head.size() : end + 2;
        std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        if (result.headers.size() >= 256) {
            error = "websocket handshake response is too large";
            return false;
        }
        result.headers.emplace_back(
            lower(trim(std::string_view(line).substr(0, colon))),
            std::string(trim(std::string_view(line).substr(colon + 1))));
    }
    return true;
}

std::string build_frame(std::uint8_t opcode, std::string_view payload) {
    std::string frame;
    frame.reserve(payload.size() + 14);
    frame.push_back(static_cast<char>(0x80 | opcode));
    if (payload.size() < 126) {
        frame.push_back(static_cast<char>(0x80 | payload.size()));
    } else if (payload.size() <= 0xffff) {
        frame.push_back(static_cast<char>(0x80 | 126));
        frame.push_back(static_cast<char>(payload.size() >> 8));
        frame.push_back(static_cast<char>(payload.size()));
    } else {
        frame.push_back(static_cast<char>(0x80 | 127));
        std::uint64_t size = payload.size();
        for (int i = 7; i >= 0; --i)
            frame.push_back(static_cast<char>(size >> (i * 8)));
    }
    std::array<unsigned char, 4> mask{};
    random_bytes(mask.data(), mask.size());
    frame.append(reinterpret_cast<const char*>(mask.data()), mask.size());
    std::size_t offset = frame.size();
    frame.append(payload);
    for (std::size_t i = 0; i < payload.size(); ++i)
        frame[offset + i] = static_cast<char>(
            static_cast<unsigned char>(frame[offset + i]) ^ mask[i % 4]);
    return frame;
}

}

struct Client::Impl : std::enable_shared_from_this<Impl> {
    enum class State { Idle, Connecting, Open, Closing, Closed };

    struct Queued {
        std::shared_ptr<const std::string> frame;
        bool is_close = false;
    };

    std::mutex mu;
    std::mutex join_mu;
    std::timed_mutex connect_mu;
    std::thread::id connect_id{};
    State state = State::Idle;
    Callbacks callbacks;
    Options options;
    std::string url_text;
    std::string subprotocol_text;
    int fd = -1;
    int connecting_fd = -1;
    int wake_r = -1;
    int wake_w = -1;
    std::unique_ptr<Transport> transport;
    std::thread io_thread;
    std::thread::id io_id{};
    std::deque<Queued> out_queue;
    std::size_t queued_bytes = 0;
    std::size_t out_offset = 0;
    bool close_queued = false;
    std::uint16_t local_close_code = 1000;
    std::string local_close_reason;
    std::atomic<bool> force_stop{false};
    std::atomic<bool> cancel_connect{false};
    bool io_running = false;
    bool finished = false;

    std::string inbound;
    int fragment_opcode = -1;
    std::string fragment;
    bool write_blocked_on_read = false;
    bool peer_close_received = false;
    std::uint16_t peer_close_code = 1005;
    std::string peer_close_reason;
    std::uint16_t pending_finish_code = 0;
    std::string pending_finish_reason;
    std::string pending_finish_error;

    void wake_locked() {
        if (wake_w >= 0) {
            char byte = 1;
            ssize_t ignored = ::write(wake_w, &byte, 1);
            (void)ignored;
        }
    }

    bool queue_frame(std::uint8_t opcode, std::string_view payload, bool internal,
                     bool is_close = false) {
        std::size_t max_message = 0;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (state != State::Open && !(internal && state == State::Closing))
                return false;
            if (is_close && close_queued) return false;
            max_message = options.max_message_bytes;
        }
        if (internal && opcode >= 8 && payload.size() > 125) return false;
        if (!internal &&
            payload.size() > std::min<std::size_t>(max_message, 64u << 20))
            return false;
        if (payload.size() > (64u << 20)) return false;
        auto frame = std::make_shared<const std::string>(build_frame(opcode, payload));
        std::lock_guard<std::mutex> lock(mu);
        if (state != State::Open && !(internal && state == State::Closing))
            return false;
        if (is_close) {
            if (close_queued) return false;
        } else if (!internal) {
            if (out_queue.size() >= 4096 ||
                queued_bytes > (64u << 20) ||
                frame->size() > (64u << 20) - queued_bytes)
                return false;
        } else if (out_queue.size() >= 8192) {
            return false;
        }
        if (is_close) {
            close_queued = true;
            state = State::Closing;
        }
        queued_bytes += frame->size();
        out_queue.push_back(Queued{frame, is_close});
        wake_locked();
        return true;
    }

    Callbacks callbacks_copy() {
        std::lock_guard<std::mutex> lock(mu);
        return callbacks;
    }

    bool reap_thread(bool reject_self) {
        {
            std::lock_guard<std::mutex> lock(mu);
            if (reject_self && io_running &&
                io_id == std::this_thread::get_id())
                return false;
        }
        std::lock_guard<std::mutex> lock(join_mu);
        if (!io_thread.joinable()) return true;
        if (io_thread.get_id() == std::this_thread::get_id()) {
            if (reject_self) return false;
            io_thread.detach();
            return true;
        }
        io_thread.join();
        return true;
    }

    bool connect(const std::string& url, std::string& error,
                 const Options* new_options = nullptr,
                 const Callbacks* new_callbacks = nullptr) {
        std::unique_lock<std::timed_mutex> connect_lock(connect_mu);
        {
            std::lock_guard<std::mutex> lock(mu);
            connect_id = std::this_thread::get_id();
            if (new_options) options = *new_options;
            if (new_callbacks) callbacks = *new_callbacks;
            options.connect_timeout_ms =
                std::clamp(options.connect_timeout_ms, 1, 30000);
            options.handshake_timeout_ms =
                std::clamp(options.handshake_timeout_ms, 1, 30000);
            options.close_timeout_ms =
                std::clamp(options.close_timeout_ms, 0, 30000);
            options.max_message_bytes = std::clamp<std::size_t>(
                options.max_message_bytes, 1024, 64u << 20);
            options.max_redirects = std::clamp(options.max_redirects, 0, 10);
            if (state == State::Open || state == State::Closing ||
                state == State::Connecting) {
                error = "websocket is already connected";
                return false;
            }
        }
        if (!reap_thread(true)) {
            error = "websocket cannot reconnect from its own callback";
            return false;
        }
        Options opts;
        {
            std::lock_guard<std::mutex> lock(mu);
            opts = options;
            state = State::Connecting;
            connecting_fd = -1;
            url_text = url;
            subprotocol_text.clear();
            out_queue.clear();
            queued_bytes = 0;
            out_offset = 0;
            close_queued = false;
            finished = false;
            force_stop = false;
            cancel_connect = false;
            inbound.clear();
            fragment.clear();
            fragment_opcode = -1;
            write_blocked_on_read = false;
            peer_close_received = false;
            pending_finish_code = 0;
            pending_finish_reason.clear();
            pending_finish_error.clear();
        }
        auto fail = [this, &error](std::string message) {
            error = std::move(message);
            std::lock_guard<std::mutex> lock(mu);
            state = State::Idle;
            return false;
        };
        if (opts.headers.size() > 128 || opts.subprotocols.size() > 32)
            return fail("invalid websocket header");
        std::size_t header_bytes = 0;
        for (const auto& [name, value] : opts.headers) {
            header_bytes += name.size() + value.size();
            if (header_bytes > 65536 || !valid_token(name) ||
                !valid_header_value(value))
                return fail("invalid websocket header");
        }
        for (const std::string& protocol : opts.subprotocols) {
            if (protocol.size() > 256 || !valid_token(protocol))
                return fail("invalid websocket subprotocol");
        }
        if (url.size() > 8192) return fail("invalid websocket url");

        std::string current = url;
        for (int hop = 0;; ++hop) {
            Url parsed;
            if (!parse_url(current, parsed, error)) return fail(error);
            int socket_fd = tcp_connect(parsed, opts.connect_timeout_ms, error);
            if (socket_fd < 0) return fail(error);
            {
                std::lock_guard<std::mutex> lock(mu);
                connecting_fd = socket_fd;
            }
            auto clear_connecting = [this, socket_fd] {
                std::lock_guard<std::mutex> lock(mu);
                if (connecting_fd == socket_fd) connecting_fd = -1;
            };
            if (cancel_connect || force_stop) {
                clear_connecting();
                ::close(socket_fd);
                return fail("websocket connection cancelled");
            }
            std::unique_ptr<Transport> link;
            if (parsed.tls) {
                std::unique_ptr<TlsSession> session;
                if (opts.tls_factory) {
                    session = opts.tls_factory(socket_fd, parsed.host,
                                               opts.handshake_timeout_ms, error);
                } else {
                    session = default_tls_session(socket_fd, parsed.host,
                                                  opts.handshake_timeout_ms, error);
                }
                if (!session) {
                    clear_connecting();
                ::close(socket_fd);
                    if (error.empty()) error = "websocket TLS handshake failed";
                    return fail(error);
                }
                auto tls = std::make_unique<TlsTransport>();
                tls->fd = socket_fd;
                tls->session = std::move(session);
                link = std::move(tls);
            } else {
                auto plain = std::make_unique<PlainTransport>();
                plain->fd = socket_fd;
                link = std::move(plain);
            }

            std::array<unsigned char, 16> nonce{};
            random_bytes(nonce.data(), nonce.size());
            std::string key = base64_encode(std::string_view(
                reinterpret_cast<const char*>(nonce.data()), nonce.size()));
            std::string request = "GET " + parsed.target + " HTTP/1.1\r\n";
            request += "Host: " + parsed.host_header() + "\r\n";
            request += "Upgrade: websocket\r\n";
            request += "Connection: Upgrade\r\n";
            request += "Sec-WebSocket-Key: " + key + "\r\n";
            request += "Sec-WebSocket-Version: 13\r\n";
            if (!opts.subprotocols.empty()) {
                request += "Sec-WebSocket-Protocol: ";
                for (std::size_t i = 0; i < opts.subprotocols.size(); ++i) {
                    if (i) request += ", ";
                    request += opts.subprotocols[i];
                }
                request += "\r\n";
            }
            for (const auto& [name, value] : opts.headers) {
                std::string lowered = lower(name);
                if (lowered == "host" || lowered == "upgrade" ||
                    lowered == "connection" ||
                    lowered.rfind("sec-websocket-", 0) == 0)
                    continue;
                request += name + ": " + value + "\r\n";
            }
            request += "\r\n";

            auto deadline = Clock::now() +
                            std::chrono::milliseconds(
                                std::max(opts.handshake_timeout_ms, 1));
            HandshakeResult response;
            bool ok = write_all(*link, request, deadline, error) &&
                      read_handshake(*link, deadline, response, error);
            if (!ok) {
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail(error);
            }
            if (response.status == 301 || response.status == 302 ||
                response.status == 303 || response.status == 307 ||
                response.status == 308) {
                std::string location = response.header("location");
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                if (location.empty() || hop >= std::max(opts.max_redirects, 0))
                    return fail("websocket handshake redirect failed");
                std::string next = resolve_redirect(parsed, location);
                Url next_url;
                std::string parse_error;
                if (!parse_url(next, next_url, parse_error))
                    return fail("websocket handshake redirect failed");
                if (parsed.tls && !next_url.tls)
                    return fail("websocket redirect from wss to ws refused");
                if (next_url.origin() != parsed.origin()) {
                    opts.headers.erase(
                        std::remove_if(opts.headers.begin(), opts.headers.end(),
                                       [](const auto& header) {
                                           std::string name = lower(header.first);
                                           return name == "authorization" ||
                                                  name == "cookie";
                                       }),
                        opts.headers.end());
                }
                current = next;
                continue;
            }
            if (response.status != 101) {
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail("websocket handshake failed with HTTP " +
                            std::to_string(response.status));
            }
            if (!has_token(response.header("upgrade"), "websocket") ||
                !has_token(response.header("connection"), "upgrade") ||
                trim(response.header("sec-websocket-accept")) != accept_key(key)) {
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail("invalid websocket handshake response");
            }
            std::string selected =
                std::string(trim(response.header("sec-websocket-protocol")));
            if (!selected.empty() &&
                std::find(opts.subprotocols.begin(), opts.subprotocols.end(),
                          selected) == opts.subprotocols.end()) {
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail("websocket server selected an unoffered subprotocol");
            }

            if (cancel_connect || force_stop) {
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail("websocket connection cancelled");
            }
            int pipe_fds[2] = {-1, -1};
            if (::pipe2(pipe_fds, O_NONBLOCK | O_CLOEXEC) != 0) {
                std::string message = errno_text("websocket pipe failed");
                link->shutdown();
                clear_connecting();
                ::close(socket_fd);
                return fail(message);
            }
            {
                std::lock_guard<std::mutex> lock(mu);
                fd = socket_fd;
                connecting_fd = -1;
                wake_r = pipe_fds[0];
                wake_w = pipe_fds[1];
                transport = std::move(link);
                inbound = std::move(response.leftover);
                url_text = current;
                subprotocol_text = selected;
                state = State::Open;
            }
            auto self = shared_from_this();
            try {
                std::lock_guard<std::mutex> lock(join_mu);
                if (io_thread.joinable()) io_thread.join();
                io_thread = std::thread([self] {
                    try {
                        self->io_loop();
                    } catch (...) {
                        try {
                            self->cleanup_io();
                        } catch (...) {
                        }
                    }
                });
            } catch (...) {
                cleanup_io();
                return fail("websocket thread creation failed");
            }
            return true;
        }
    }

    void close(std::uint16_t code, std::string_view reason) {
        if (!valid_sent_close_code(code)) code = 1000;
        std::string text(reason.substr(0, std::min<std::size_t>(reason.size(), 123)));
        while (!text.empty() && !valid_utf8(text)) text.pop_back();
        {
            std::lock_guard<std::mutex> lock(mu);
            if (state == State::Connecting) {
                cancel_connect = true;
                if (connecting_fd >= 0)
                    ::shutdown(connecting_fd, SHUT_RDWR);
                if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
                return;
            }
            if (state != State::Open) return;
            local_close_code = code;
            local_close_reason = text;
        }
        std::string payload;
        payload.push_back(static_cast<char>(code >> 8));
        payload.push_back(static_cast<char>(code));
        payload += text;
        queue_frame(8, payload, true, true);
    }

    void destroy() {
        force_stop = true;
        cancel_connect = true;
        std::thread::id connecting;
        {
            std::lock_guard<std::mutex> lock(mu);
            connecting = connect_id;
            if (connecting_fd >= 0)
                ::shutdown(connecting_fd, SHUT_RDWR);
            if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
            wake_locked();
        }
        if (connecting != std::this_thread::get_id()) {
            std::unique_lock<std::timed_mutex> lock(
                connect_mu, std::chrono::seconds(2));
        }
        reap_thread(false);
    }

    void finish(std::uint16_t code, std::string reason, std::string error) {
        Callbacks current;
        {
            std::lock_guard<std::mutex> lock(mu);
            if (finished) return;
            finished = true;
            state = State::Closed;
            current = callbacks;
        }
        try {
            if (!error.empty() && current.on_error) current.on_error(error);
        } catch (...) {
        }
        try {
            if (current.on_close) current.on_close(code, std::move(reason));
        } catch (...) {
        }
    }

    void cleanup_io() {
        int socket_fd = -1;
        int read_pipe = -1;
        int write_pipe = -1;
        std::unique_ptr<Transport> link;
        {
            std::lock_guard<std::mutex> lock(mu);
            socket_fd = fd;
            read_pipe = wake_r;
            write_pipe = wake_w;
            fd = -1;
            wake_r = -1;
            wake_w = -1;
            link = std::move(transport);
            out_queue.clear();
            queued_bytes = 0;
            out_offset = 0;
        }
        if (link) link->shutdown();
        if (socket_fd >= 0) ::close(socket_fd);
        if (read_pipe >= 0) ::close(read_pipe);
        if (write_pipe >= 0) ::close(write_pipe);
    }

    enum class Flow { Continue, Done };

    Flow fail_connection(std::uint16_t code, const std::string& reason,
                         bool& close_sent, Clock::time_point& close_deadline) {
        std::string payload;
        payload.push_back(static_cast<char>(code >> 8));
        payload.push_back(static_cast<char>(code));
        payload += reason.substr(0, 123);
        if (queue_frame(8, payload, true, true)) {
            Flow flow = flush_out(close_sent, close_deadline);
            if (flow == Flow::Done) return flow;
            if (close_sent) {
                finish(code, reason, reason);
                return Flow::Done;
            }
            pending_finish_code = code;
            pending_finish_reason = reason;
            pending_finish_error = reason;
            return Flow::Continue;
        }
        finish(code, reason, reason);
        return Flow::Done;
    }

    Flow flush_out(bool& close_sent, Clock::time_point& close_deadline) {
        while (true) {
            Queued item;
            std::size_t offset = 0;
            {
                std::lock_guard<std::mutex> lock(mu);
                if (out_queue.empty()) {
                    write_blocked_on_read = false;
                    return Flow::Continue;
                }
                item = out_queue.front();
                offset = out_offset;
            }
            if (!transport || offset > item.frame->size()) {
                finish(1006, "websocket transport unavailable",
                       "websocket transport unavailable");
                return Flow::Done;
            }
            std::size_t remaining = item.frame->size() - offset;
            std::size_t written = 0;
            std::string error;
            IoStatus status = transport->write(item.frame->data() + offset,
                                               remaining, written, error);
            if (status == IoStatus::Ok &&
                (written == 0 || written > remaining)) {
                finish(1006, "websocket transport write failed",
                       "websocket transport write failed");
                return Flow::Done;
            }
            if (status == IoStatus::Ok) {
                bool popped_close = false;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    out_offset += written;
                    if (!out_queue.empty() &&
                        out_offset >= out_queue.front().frame->size()) {
                        popped_close = out_queue.front().is_close;
                        queued_bytes -= std::min(
                            queued_bytes, out_queue.front().frame->size());
                        out_queue.pop_front();
                        out_offset = 0;
                    }
                }
                if (popped_close && !close_sent) {
                    close_sent = true;
                    int timeout = 1000;
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        timeout = options.close_timeout_ms;
                    }
                    close_deadline = Clock::now() +
                                     std::chrono::milliseconds(std::max(timeout, 0));
                    if (peer_close_received) {
                        finish(peer_close_code, peer_close_reason, "");
                        return Flow::Done;
                    }
                    if (pending_finish_code != 0) {
                        finish(pending_finish_code, pending_finish_reason,
                               pending_finish_error);
                        return Flow::Done;
                    }
                }
                continue;
            }
            if (status == IoStatus::WouldBlockRead) {
                write_blocked_on_read = true;
                return Flow::Continue;
            }
            if (status == IoStatus::WouldBlockWrite) {
                write_blocked_on_read = false;
                return Flow::Continue;
            }
            if (close_sent || peer_close_received) {
                finish(peer_close_received ? peer_close_code : local_close_code,
                       peer_close_received ? peer_close_reason : local_close_reason,
                       "");
            } else if (pending_finish_code != 0) {
                finish(pending_finish_code, pending_finish_reason,
                       pending_finish_error);
            } else {
                if (error.empty()) error = "websocket connection closed";
                finish(1006, error, error);
            }
            return Flow::Done;
        }
    }

    Flow process_frames(bool& close_sent, Clock::time_point& close_deadline) {
        while (true) {
            if (inbound.size() < 2) return Flow::Continue;
            const auto* bytes =
                reinterpret_cast<const unsigned char*>(inbound.data());
            bool fin = (bytes[0] & 0x80) != 0;
            bool rsv = (bytes[0] & 0x70) != 0;
            std::uint8_t opcode = bytes[0] & 0x0f;
            bool masked = (bytes[1] & 0x80) != 0;
            std::uint64_t length = bytes[1] & 0x7f;
            std::size_t header = 2;
            if (length == 126) {
                if (inbound.size() < 4) return Flow::Continue;
                length = (std::uint64_t(bytes[2]) << 8) | bytes[3];
                header = 4;
            } else if (length == 127) {
                if (inbound.size() < 10) return Flow::Continue;
                if (bytes[2] & 0x80)
                    return fail_connection(1002, "invalid websocket frame length",
                                           close_sent, close_deadline);
                length = 0;
                for (int i = 0; i < 8; ++i) length = (length << 8) | bytes[2 + i];
                header = 10;
            }
            std::size_t max_message = 0;
            {
                std::lock_guard<std::mutex> lock(mu);
                max_message = options.max_message_bytes;
            }
            if (rsv || masked)
                return fail_connection(1002, "invalid websocket frame", close_sent,
                                       close_deadline);
            bool control = opcode >= 8;
            if (control && (!fin || length > 125))
                return fail_connection(1002, "invalid websocket control frame",
                                       close_sent, close_deadline);
            if (!control && length > max_message)
                return fail_connection(1009, "websocket message is too large",
                                       close_sent, close_deadline);
            if (inbound.size() < header + length) return Flow::Continue;
            std::string payload = inbound.substr(header, static_cast<std::size_t>(length));
            inbound.erase(0, header + static_cast<std::size_t>(length));

            if (opcode == 9) {
                if (!peer_close_received) queue_frame(10, payload, true);
                Flow flow = flush_out(close_sent, close_deadline);
                if (flow == Flow::Done) return flow;
                continue;
            }
            if (opcode == 10) continue;
            if (opcode == 8) {
                if (payload.size() == 1)
                    return fail_connection(1002, "invalid websocket close frame",
                                           close_sent, close_deadline);
                peer_close_received = true;
                peer_close_code = 1005;
                peer_close_reason.clear();
                if (payload.size() >= 2) {
                    peer_close_code = static_cast<std::uint16_t>(
                        (static_cast<unsigned char>(payload[0]) << 8) |
                        static_cast<unsigned char>(payload[1]));
                    peer_close_reason = payload.substr(2);
                    if (!valid_received_close_code(peer_close_code))
                        return fail_connection(1002, "invalid websocket close code",
                                               close_sent, close_deadline);
                    if (!valid_utf8(peer_close_reason))
                        return fail_connection(1007, "invalid websocket close reason",
                                               close_sent, close_deadline);
                }
                if (close_sent) {
                    finish(peer_close_code, peer_close_reason, "");
                    return Flow::Done;
                }
                if (queue_frame(8, payload, true, true)) {
                    Flow flow = flush_out(close_sent, close_deadline);
                    if (flow == Flow::Done) return flow;
                    if (close_sent) {
                        finish(peer_close_code, peer_close_reason, "");
                        return Flow::Done;
                    }
                    pending_finish_code = peer_close_code;
                    pending_finish_reason = peer_close_reason;
                    pending_finish_error.clear();
                    return Flow::Continue;
                }
                finish(peer_close_code, peer_close_reason, "");
                return Flow::Done;
            }
            if (opcode == 1 || opcode == 2) {
                if (fragment_opcode != -1)
                    return fail_connection(1002, "interleaved websocket message",
                                           close_sent, close_deadline);
                if (fin) {
                    Flow flow = deliver(opcode, std::move(payload), close_sent,
                                        close_deadline);
                    if (flow == Flow::Done) return flow;
                } else {
                    fragment_opcode = opcode;
                    fragment = std::move(payload);
                }
                continue;
            }
            if (opcode == 0) {
                if (fragment_opcode == -1)
                    return fail_connection(1002, "unexpected websocket continuation",
                                           close_sent, close_deadline);
                if (fragment.size() + payload.size() > max_message)
                    return fail_connection(1009, "websocket message is too large",
                                           close_sent, close_deadline);
                fragment += payload;
                if (fin) {
                    int message_opcode = fragment_opcode;
                    std::string message = std::move(fragment);
                    fragment.clear();
                    fragment_opcode = -1;
                    Flow flow = deliver(static_cast<std::uint8_t>(message_opcode),
                                        std::move(message), close_sent,
                                        close_deadline);
                    if (flow == Flow::Done) return flow;
                }
                continue;
            }
            return fail_connection(1002, "unknown websocket opcode", close_sent,
                                   close_deadline);
        }
    }

    Flow deliver(std::uint8_t opcode, std::string message, bool& close_sent,
                 Clock::time_point& close_deadline) {
        if (opcode == 1 && !valid_utf8(message))
            return fail_connection(1007, "invalid UTF-8 in websocket message",
                                   close_sent, close_deadline);
        Callbacks current = callbacks_copy();
        try {
            if (current.on_message)
                current.on_message(std::move(message), opcode == 2);
        } catch (...) {
        }
        return Flow::Continue;
    }

    void io_loop() {
        {
            std::lock_guard<std::mutex> lock(mu);
            io_id = std::this_thread::get_id();
            io_running = true;
        }
        bool close_sent = false;
        Clock::time_point close_deadline{};
        Flow flow = process_frames(close_sent, close_deadline);
        while (flow == Flow::Continue) {
            if (force_stop) {
                bool closing = false;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    closing = state == State::Closing;
                }
                finish(closing ? local_close_code : 1006,
                       closing ? local_close_reason : "websocket closed locally",
                       "");
                break;
            }
            flow = flush_out(close_sent, close_deadline);
            if (flow == Flow::Done) break;
            if (close_sent && Clock::now() >= close_deadline) {
                if (pending_finish_code != 0)
                    finish(pending_finish_code, pending_finish_reason,
                           pending_finish_error);
                else
                    finish(local_close_code, local_close_reason, "");
                break;
            }
            bool has_out = false;
            int socket_fd = -1;
            int read_pipe = -1;
            {
                std::lock_guard<std::mutex> lock(mu);
                has_out = !out_queue.empty();
                socket_fd = fd;
                read_pipe = wake_r;
            }
            short events = POLLIN;
            if (has_out && !write_blocked_on_read) events |= POLLOUT;
            pollfd fds[2] = {{socket_fd, events, 0}, {read_pipe, POLLIN, 0}};
            int timeout = -1;
            if (close_sent) timeout = std::max(remaining_ms(close_deadline), 0);
            int result = ::poll(fds, 2, timeout);
            if (result < 0) {
                if (errno == EINTR) continue;
                std::string error = errno_text("websocket poll failed");
                finish(1006, error, error);
                break;
            }
            if (result == 0) continue;
            if (fds[1].revents & POLLIN) {
                std::array<char, 64> drain{};
                while (::read(read_pipe, drain.data(), drain.size()) > 0) {
                }
            }
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                for (int i = 0; i < 64; ++i) {
                    std::array<char, 16384> chunk{};
                    std::size_t size = 0;
                    std::string error;
                    if (!transport) {
                        flow = Flow::Done;
                        break;
                    }
                    IoStatus status =
                        transport->read(chunk.data(), chunk.size(), size, error);
                    if (status == IoStatus::Ok) {
                        std::size_t max_message = 0;
                        {
                            std::lock_guard<std::mutex> lock(mu);
                            max_message = options.max_message_bytes;
                        }
                        if (size == 0 || size > chunk.size() ||
                            inbound.size() > max_message + 73728 ||
                            size > max_message + 73728 - inbound.size()) {
                            finish(1009, "websocket message is too large",
                                   "websocket message is too large");
                            flow = Flow::Done;
                            break;
                        }
                        inbound.append(chunk.data(), size);
                        flow = process_frames(close_sent, close_deadline);
                        if (flow == Flow::Done) break;
                        if (size < chunk.size()) break;
                        continue;
                    }
                    if (status == IoStatus::WouldBlockRead ||
                        status == IoStatus::WouldBlockWrite) {
                        if (status == IoStatus::WouldBlockWrite && has_out)
                            flow = flush_out(close_sent, close_deadline);
                        break;
                    }
                    if (close_sent || peer_close_received) {
                        finish(peer_close_received ? peer_close_code
                                                    : local_close_code,
                               peer_close_received ? peer_close_reason
                                                    : local_close_reason,
                               "");
                    } else if (pending_finish_code != 0) {
                        finish(pending_finish_code, pending_finish_reason,
                               pending_finish_error);
                    } else if (force_stop) {
                        finish(1006, "websocket closed locally", "");
                    } else {
                        if (error.empty())
                            error = "websocket connection closed by peer";
                        finish(1006, error, error);
                    }
                    flow = Flow::Done;
                    break;
                }
                if (flow == Flow::Done) break;
            }
        }
        cleanup_io();
        {
            std::lock_guard<std::mutex> lock(mu);
            io_running = false;
        }
    }
};

Client::Client() : impl_(std::make_shared<Impl>()) {}
Client::~Client() { impl_->destroy(); }

void Client::set_callbacks(Callbacks callbacks) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->callbacks = std::move(callbacks);
}

bool Client::connect(const std::string& url, std::string& error) {
    return impl_->connect(url, error);
}

bool Client::connect(const std::string& url, Callbacks callbacks, std::string& error) {
    return impl_->connect(url, error, nullptr, &callbacks);
}

bool Client::connect(const std::string& url, Options options, Callbacks callbacks,
                     std::string& error) {
    return impl_->connect(url, error, &options, &callbacks);
}

bool Client::send(std::string_view data, bool binary) {
    if (!binary && !valid_utf8(data)) return false;
    return impl_->queue_frame(binary ? 2 : 1, data, false);
}

bool Client::send_text(std::string_view data) { return send(data, false); }
bool Client::send_binary(std::string_view data) { return send(data, true); }

bool Client::ping(std::string_view data) {
    if (data.size() > 125) return false;
    return impl_->queue_frame(9, data, false);
}

void Client::close(std::uint16_t code, std::string_view reason) {
    impl_->close(code, reason);
}

void Client::wait_closed() { impl_->reap_thread(true); }

bool Client::connected() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->state == Impl::State::Open;
}

bool Client::closed() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->state == Impl::State::Closed || impl_->state == Impl::State::Idle;
}

std::string Client::url() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->url_text;
}

std::string Client::subprotocol() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->subprotocol_text;
}

Client& host_client() {
    static Client client;
    return client;
}

void set_host_callbacks(Callbacks callbacks) {
    host_client().set_callbacks(std::move(callbacks));
}

bool host_connect(const std::string& url, std::string& error) {
    static std::mutex host_connect_mu;
    std::lock_guard<std::mutex> lock(host_connect_mu);
    Client& client = host_client();
    if (client.connected()) {
        client.close();
        client.wait_closed();
    }
    return client.connect(url, error);
}

bool host_send(const std::string& data) { return host_client().send_text(data); }

void host_close() { host_client().close(); }

}
