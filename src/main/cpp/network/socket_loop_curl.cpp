#include "socket_loop_curl.h"

#include "socket_loop.h"

#ifndef ECLIPSE_STATIC_CURL

namespace r744::socket_loop_curl {

bool available() { return false; }

bool connect(const std::string&, Callbacks, std::string& error) {
    error = "WebSocket initialization failed";
    return false;
}

bool send_text(const std::string&) { return false; }
void close() {}
bool connected() { return false; }
std::string status_json() { return "{\"connected\":false,\"queued\":0}"; }

}

#else

#include "http_client.h"

#include <curl/curl.h>
#include <curl/websockets.h>

#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace r744::socket_loop_curl {
namespace {

using namespace socket_loop;

std::atomic<std::uint64_t> g_cleanup_failures{0};
std::atomic<std::uint64_t> g_wake_failures{0};

bool validate(const Request& request, std::string& error) {
    const std::string& url = request.url;
    bool scheme = url.starts_with("ws://") || url.starts_with("wss://");
    if (!scheme || url.size() >= 0x2001) {
        error = "WebSocket URL must use ws or wss and include a host";
        return false;
    }
    for (unsigned char c : url) {
        if (c < 0x20 || c > 0x7e) {
            error = "invalid WebSocket URL";
            return false;
        }
    }
    if (request.handshake_timeout_ms < 1 ||
        request.handshake_timeout_ms > 30000) {
        error = "WebSocket timeout must be between 1 and 30000 ms";
        return false;
    }
    if (request.ca_info.size() > 4096 || request.headers.size() > 128) {
        error = "invalid WebSocket request";
        return false;
    }
    std::size_t header_bytes = 0;
    for (const auto& [name, value] : request.headers) {
        header_bytes += name.size() + value.size() + 4;
        if (name.empty() || name.size() > 256 || value.size() > 8192 ||
            header_bytes > 65536) {
            error = "invalid WebSocket request";
            return false;
        }
        for (unsigned char c : name) {
            bool token = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') ||
                         std::string_view("!#$%&'*+-.^_`|~").find(char(c)) !=
                             std::string_view::npos;
            if (!token) {
                error = "invalid WebSocket request";
                return false;
            }
        }
        for (unsigned char c : value) {
            if (c < 0x20 || c == 0x7f) {
                error = "invalid WebSocket request";
                return false;
            }
        }
    }
    return true;
}

std::string base64(const unsigned char* data, std::size_t size) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t value = std::uint32_t(data[i]) << 16;
        if (i + 1 < size) value |= std::uint32_t(data[i + 1]) << 8;
        if (i + 2 < size) value |= data[i + 2];
        out += kAlphabet[(value >> 18) & 63];
        out += kAlphabet[(value >> 12) & 63];
        out += i + 1 < size ? kAlphabet[(value >> 6) & 63] : '=';
        out += i + 2 < size ? kAlphabet[value & 63] : '=';
    }
    return out;
}

std::array<unsigned char, 20> sha1(std::string_view input) {
    std::uint32_t h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476,
                          0xc3d2e1f0};
    std::string message(input);
    std::uint64_t bits = std::uint64_t(message.size()) * 8;
    message += char(0x80);
    while (message.size() % 64 != 56) message += char(0);
    for (int i = 7; i >= 0; --i) message += char(bits >> (i * 8));
    for (std::size_t block = 0; block < message.size(); block += 64) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(
                message.data() + block + i * 4);
            w[i] = std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 |
                   std::uint32_t(p[2]) << 8 | p[3];
        }
        for (int i = 16; i < 80; ++i) {
            std::uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = x << 1 | x >> 31;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5a827999;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdc;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6;
            }
            std::uint32_t temp = (a << 5 | a >> 27) + f + e + k + w[i];
            e = d;
            d = c;
            c = b << 30 | b >> 2;
            b = a;
            a = temp;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::array<unsigned char, 20> digest{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j)
            digest[i * 4 + j] =
                static_cast<unsigned char>(h[i] >> (24 - j * 8));
    return digest;
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return out;
}

std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' ||
            text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

bool has_token(std::string_view value, std::string_view token) {
    while (!value.empty()) {
        std::size_t comma = value.find(',');
        if (lower(trim(value.substr(0, comma))) == token) return true;
        if (comma == std::string_view::npos) break;
        value.remove_prefix(comma + 1);
    }
    return false;
}

class CurlTransport : public Transport {
public:
    CurlTransport(CURL* easy, CURLM* multi) : easy_(easy), multi_(multi) {}
    ~CurlTransport() override { release(); }

    int ws_send(const char* data, std::size_t size, std::size_t& sent,
                std::uint32_t flags) override {
        sent = 0;
        if (!easy_ || (!data && size != 0)) return kCurlClosedByPeer;
        int code = int(curl_ws_send(easy_, data, size, &sent, 0, flags));
        if (sent > size) sent = size;
        return code;
    }

    int ws_recv(char* buffer, std::size_t capacity, std::size_t& received,
                const FrameMeta*& meta) override {
        received = 0;
        meta = nullptr;
        if (!easy_ || !buffer || capacity == 0) return kCurlClosedByPeer;
        const curl_ws_frame* frame = nullptr;
        int code = int(curl_ws_recv(easy_, buffer, capacity, &received, &frame));
        if (received > capacity) received = capacity;
        if (frame) {
            meta_storage_ = FrameMeta{std::uint32_t(frame->flags),
                                      std::int64_t(frame->bytesleft)};
            meta = &meta_storage_;
        }
        return code;
    }

    bool active_socket(int& fd) override {
        curl_socket_t socket = CURL_SOCKET_BAD;
        if (!easy_ ||
            curl_easy_getinfo(easy_, CURLINFO_ACTIVESOCKET, &socket) != CURLE_OK ||
            socket == CURL_SOCKET_BAD)
            return false;
        fd = int(socket);
        return true;
    }

    bool clear_handshake_options() override {
        return easy_ &&
               curl_easy_setopt(easy_, CURLOPT_HTTPHEADER, nullptr) == CURLE_OK &&
               curl_easy_setopt(easy_, CURLOPT_HEADERFUNCTION, nullptr) ==
                   CURLE_OK &&
               curl_easy_setopt(easy_, CURLOPT_HEADERDATA, nullptr) == CURLE_OK &&
               curl_easy_setopt(easy_, CURLOPT_TIMEOUT_MS, 0L) == CURLE_OK;
    }

    std::string strerror(int code) override {
        const char* text = curl_easy_strerror(CURLcode(code));
        return text ? text : "WebSocket handshake failed";
    }

    void release() override {
        if (easy_ && multi_ &&
            curl_multi_remove_handle(multi_, easy_) != CURLM_OK)
            g_cleanup_failures.fetch_add(1);
        if (easy_) curl_easy_cleanup(easy_);
        if (multi_ && curl_multi_cleanup(multi_) != CURLM_OK)
            g_cleanup_failures.fetch_add(1);
        easy_ = nullptr;
        multi_ = nullptr;
    }

private:
    CURL* easy_ = nullptr;
    CURLM* multi_ = nullptr;
    FrameMeta meta_storage_;
};

class CurlHandshake : public Handshake {
public:
    explicit CurlHandshake(Request request)
        : request_(std::move(request)), current_url_(request_.url) {}
    ~CurlHandshake() override { drop_hop(); }

    bool start_hop(TimePoint now, std::string& error) override {
        if (easy_ || multi_ || headers_) drop_hop();
        if (deadline_ == TimePoint{}) {
            deadline_ = now + std::chrono::milliseconds(
                                  request_.handshake_timeout_ms);
        }
        easy_ = curl_easy_init();
        multi_ = curl_multi_init();
        if (!easy_ || !multi_) {
            error = "WebSocket allocation failed";
            return false;
        }
        header_bytes_ = 0;
        status_ = 0;
        accept_seen_ = false;
        connection_upgrade_ = false;
        upgrade_websocket_ = false;
        header_error_ = nullptr;
        location_.clear();

        unsigned char nonce[16];
        arc4random_buf(nonce, sizeof(nonce));
        std::string key = base64(nonce, sizeof(nonce));
        auto digest = sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
        expected_accept_ = base64(digest.data(), digest.size());

        bool headers_ok = append_header("Sec-WebSocket-Key: " + key);
        for (const auto& [name, value] : request_.headers)
            headers_ok = append_header(name + ": " + value) && headers_ok;

        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline_ - now)
                             .count();
        if ((deadline_ - now) >
            std::chrono::milliseconds(remaining))
            ++remaining;
        long timeout_ms = long(std::max<std::int64_t>(remaining, 1));

        bool ok = headers_ok &&
                  setopt(CURLOPT_HTTPHEADER, headers_) &&
                  setopt(CURLOPT_HEADERFUNCTION, &CurlHandshake::header_entry) &&
                  setopt(CURLOPT_HEADERDATA, this) &&
                  setopt(CURLOPT_URL, current_url_.c_str()) &&
                  setopt(CURLOPT_PROXY, "") &&
                  setopt(CURLOPT_PROTOCOLS_STR, "ws,wss") &&
                  setopt(CURLOPT_CONNECT_ONLY, 2L) &&
                  setopt(CURLOPT_NOSIGNAL, 1L) &&
                  setopt(CURLOPT_TIMEOUT_MS, timeout_ms) &&
                  setopt(CURLOPT_SSL_VERIFYPEER, 1L) &&
                  setopt(CURLOPT_SSL_VERIFYHOST, 2L) &&
                  setopt(CURLOPT_TCP_KEEPALIVE, 1L) &&
                  setopt(CURLOPT_TCP_KEEPIDLE, 30L) &&
                  setopt(CURLOPT_TCP_KEEPINTVL, 10L) &&
                  setopt(CURLOPT_TCP_KEEPCNT, 3L) &&
                  setopt(CURLOPT_WS_OPTIONS, long(CURLWS_NOAUTOPONG));
        if (ok && !request_.ca_info.empty()) {
            ok = setopt(CURLOPT_CAINFO, request_.ca_info.c_str());
        } else if (ok) {
            ok = setopt(CURLOPT_CAINFO, static_cast<const char*>(nullptr));
            std::string capath = platform::system_ca_bundle();
            if (ok && !capath.empty())
                ok = setopt(CURLOPT_CAPATH, capath.c_str());
        }
        if (!ok) {
            error = "WebSocket setup failed";
            return false;
        }
        added_ = curl_multi_add_handle(multi_, easy_) == CURLM_OK;
        if (!added_) error = "WebSocket setup failed";
        return added_;
    }

    AdvanceResult advance(TimePoint now, std::string& error) override {
        int running = 0;
        if (!multi_ || curl_multi_perform(multi_, &running) != CURLM_OK) {
            error = "WebSocket handshake failed";
            return AdvanceResult::Failed;
        }
        int queued = 0;
        CURLMsg* message = curl_multi_info_read(multi_, &queued);
        if (!message || message->msg != CURLMSG_DONE) {
            if (deadline_ <= now) {
                error = "WebSocket connection timed out";
                return AdvanceResult::Failed;
            }
            return AdvanceResult::Pending;
        }
        return finished(message->data.result, now, error);
    }

    void poll(TimePoint now, PollSet& poll_set) const override {
        curl_waitfd fds[4]{};
        unsigned count = 0;
        int result = multi_ ? int(curl_multi_waitfds(multi_, fds, 4, &count)) : -1;
        if (result == 0 || result == 3) {
            for (unsigned i = 0; i < std::min(count, 4u); ++i)
                poll_set.add(int(fds[i].fd), fds[i].events);
        }
        long timeout = -1;
        if (multi_) curl_multi_timeout(multi_, &timeout);
        if (timeout >= 0)
            poll_set.wake_at(now + std::chrono::milliseconds(
                                       std::min<long>(timeout, 60000)));
        if (!(result == 0 && count < 5 && (count != 0 || timeout >= 0)))
            poll_set.wake_at(now + std::chrono::milliseconds(20));
        poll_set.wake_at(deadline_);
    }

    void drop_hop() override {
        if (added_ && easy_ && multi_ &&
            curl_multi_remove_handle(multi_, easy_) != CURLM_OK)
            g_cleanup_failures.fetch_add(1);
        added_ = false;
        if (easy_) curl_easy_cleanup(easy_);
        if (multi_ && curl_multi_cleanup(multi_) != CURLM_OK)
            g_cleanup_failures.fetch_add(1);
        easy_ = nullptr;
        multi_ = nullptr;
        clear_header_list();
    }

    std::unique_ptr<Transport> take_transport() override {
        auto transport = std::make_unique<CurlTransport>(easy_, multi_);
        easy_ = nullptr;
        multi_ = nullptr;
        added_ = false;
        return transport;
    }

    void clear_header_list() override {
        curl_slist_free_all(headers_);
        headers_ = nullptr;
    }

private:
    template <typename T>
    bool setopt(CURLoption option, T value) {
        return curl_easy_setopt(easy_, option, value) == CURLE_OK;
    }

    bool append_header(const std::string& line) {
        if (line.size() > 16384 ||
            line.find_first_of("\r\n") != std::string::npos)
            return false;
        curl_slist* next = curl_slist_append(headers_, line.c_str());
        if (!next) return false;
        headers_ = next;
        return true;
    }

    static std::size_t header_entry(char* data, std::size_t size,
                                    std::size_t count, void* user) {
        auto* self = static_cast<CurlHandshake*>(user);
        if (!self || !data) return 0;
        if (size != 0 && count > (std::size_t(1) << 20) / size) return 0;
        try {
            return self->read_header(std::string_view(data, size * count));
        } catch (...) {
            return 0;
        }
    }

    std::size_t read_header(std::string_view line) {
        if (header_bytes_ > 0x10000 ||
            line.size() > 0x10000 - header_bytes_) {
            header_error_ = "WebSocket handshake headers are too large";
            return 0;
        }
        header_bytes_ += line.size();
        std::string_view text = trim(line);
        if (text.starts_with("HTTP/")) {
            std::size_t space = text.find(' ');
            status_ = 0;
            accept_seen_ = false;
            connection_upgrade_ = false;
            upgrade_websocket_ = false;
            location_.clear();
            if (space != std::string_view::npos) {
                std::string_view digits = text.substr(space + 1, 3);
                if (digits.size() == 3 &&
                    std::all_of(digits.begin(), digits.end(), [](char c) {
                        return c >= '0' && c <= '9';
                    }))
                    status_ = (digits[0] - '0') * 100 +
                              (digits[1] - '0') * 10 + (digits[2] - '0');
            }
            return line.size();
        }
        std::size_t colon = text.find(':');
        if (colon == std::string_view::npos) return line.size();
        std::string name = lower(trim(text.substr(0, colon)));
        std::string_view value = trim(text.substr(colon + 1));
        if (name == "connection") {
            if (has_token(value, "upgrade")) connection_upgrade_ = true;
        } else if (name == "upgrade") {
            if (has_token(value, "websocket")) upgrade_websocket_ = true;
        } else if (name == "sec-websocket-accept") {
            accept_seen_ = true;
            if (status_ == 101 && value != expected_accept_)
                header_error_ =
                    "WebSocket server sent a wrong Sec-WebSocket-Accept";
        } else if (name == "sec-websocket-protocol") {
            if (status_ == 101)
                header_error_ =
                    "WebSocket server selected a subprotocol that was not "
                    "requested";
        } else if (name == "sec-websocket-extensions") {
            if (status_ == 101)
                header_error_ =
                    "WebSocket server selected an extension that was not "
                    "offered";
        } else if (name == "location") {
            location_ = std::string(value);
        }
        return header_error_ ? 0 : line.size();
    }

    AdvanceResult finished(CURLcode code, TimePoint now, std::string& error) {
        long status = 0;
        if (!easy_ ||
            curl_easy_getinfo(easy_, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
            status = 0;
        if (header_error_) {
            error = header_error_;
            return AdvanceResult::Failed;
        }
        if (code == CURLE_OK && status == 101) {
            if (!accept_seen_) {
                error = "WebSocket server sent no Sec-WebSocket-Accept";
                return AdvanceResult::Failed;
            }
            if (connection_upgrade_ && upgrade_websocket_)
                return AdvanceResult::Connected;
            error = "WebSocket server did not confirm the upgrade";
            return AdvanceResult::Failed;
        }
        if (status >= 300 && status < 400 && !location_.empty()) {
            if (++hops_ > 3) {
                error = "WebSocket redirect limit";
                return AdvanceResult::Failed;
            }
            std::string next;
            CURLU* url = curl_url();
            char* resolved = nullptr;
            bool ok = url &&
                      curl_url_set(url, CURLUPART_URL, current_url_.c_str(),
                                   CURLU_NON_SUPPORT_SCHEME) == CURLUE_OK &&
                      curl_url_set(url, CURLUPART_URL, location_.c_str(),
                                   CURLU_NON_SUPPORT_SCHEME) == CURLUE_OK &&
                      curl_url_get(url, CURLUPART_URL, &resolved, 0) ==
                          CURLUE_OK &&
                      resolved;
            if (ok) next = resolved;
            curl_free(resolved);
            if (url) curl_url_cleanup(url);
            if (next.starts_with("http://"))
                next = "ws://" + next.substr(7);
            else if (next.starts_with("https://"))
                next = "wss://" + next.substr(8);
            Request check = request_;
            check.url = next;
            std::string validate_error;
            if (!ok || !validate(check, validate_error)) {
                error = "invalid WebSocket redirect";
                return AdvanceResult::Failed;
            }
            if (current_url_.starts_with("wss://") &&
                next.starts_with("ws://")) {
                error = "WebSocket redirect from wss to ws refused";
                return AdvanceResult::Failed;
            }
            drop_hop();
            current_url_ = std::move(next);
            return start_hop(now, error) ? AdvanceResult::Pending
                                          : AdvanceResult::Failed;
        }
        if (status > 199) {
            error = "WebSocket upgrade refused (HTTP " +
                    std::to_string(status) + ")";
            return AdvanceResult::Failed;
        }
        if (code == CURLE_GOT_NOTHING) {
            error =
                "WebSocket server closed the connection during the handshake";
        } else if (code == CURLE_OPERATION_TIMEDOUT) {
            error = "WebSocket connection timed out";
        } else {
            const char* text = curl_easy_strerror(code);
            error = text ? text : "WebSocket handshake failed";
        }
        return AdvanceResult::Failed;
    }

    Request request_;
    std::string current_url_;
    TimePoint deadline_{};
    int hops_ = 0;
    CURL* easy_ = nullptr;
    CURLM* multi_ = nullptr;
    curl_slist* headers_ = nullptr;
    bool added_ = false;
    std::size_t header_bytes_ = 0;
    int status_ = 0;
    bool accept_seen_ = false;
    bool connection_upgrade_ = false;
    bool upgrade_websocket_ = false;
    const char* header_error_ = nullptr;
    std::string expected_accept_;
    std::string location_;
};

struct Loop {
    int wake_read = -1;
    int wake_write = -1;
    std::unique_ptr<SocketLoop> loop;

    ~Loop() {
        loop.reset();
        if (wake_read >= 0) ::close(wake_read);
        if (wake_write >= 0) ::close(wake_write);
    }

    Loop() {
        int fds[2];
        if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) return;
        wake_read = fds[0];
        wake_write = fds[1];
        loop = std::make_unique<SocketLoop>(
            [this](int timeout_ms, PollSet& poll_set) { return wait(timeout_ms, poll_set); },
            [this] { wake(); },
            [](const Request& request) {
                return std::make_unique<CurlHandshake>(request);
            });
    }

    int wait(int timeout_ms, PollSet& poll_set) {
        std::array<pollfd, kMaxPollEntries + 1> fds{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < poll_set.count; ++i)
            fds[count++] = {poll_set.entries[i].fd, poll_set.entries[i].events, 0};
        fds[count++] = {wake_read, POLLIN, 0};
        if (timeout_ms < -1) timeout_ms = -1;
        int result;
        do {
            result = ::poll(fds.data(), count, timeout_ms);
        } while (result < 0 && errno == EINTR);
        if (result < 0) return 1;
        char buffer[64];
        while (::read(wake_read, buffer, sizeof(buffer)) > 0) {
        }
        return 0;
    }

    void wake() {
        if (wake_write < 0) return;
        char byte = 1;
        ssize_t written;
        do {
            written = ::write(wake_write, &byte, 1);
        } while (written < 0 && errno == EINTR);
        if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            g_wake_failures.fetch_add(1);
    }
};

Loop& loop() {
    static Loop instance;
    return instance;
}

bool initialize_network() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        ok = curl_global_init(CURL_GLOBAL_ALL) == CURLE_OK;
    });
    return ok;
}

struct Host {
    std::mutex mutex;
    std::shared_ptr<WebSocket> socket;
    std::thread pump;
    std::uint64_t generation = 0;
};

Host& host() {
    static Host instance;
    return instance;
}

void stop_pump() {
    Host& state = host();
    std::thread pump;
    {
        std::lock_guard lock(state.mutex);
        ++state.generation;
        pump = std::move(state.pump);
    }
    if (pump.joinable() && pump.get_id() != std::this_thread::get_id())
        pump.join();
    else if (pump.joinable())
        pump.detach();
}

void pump_events(std::shared_ptr<WebSocket> socket, Callbacks callbacks,
                 std::uint64_t generation) {
    for (;;) {
        {
            std::lock_guard lock(host().mutex);
            if (host().generation != generation) return;
        }
        SocketEvent event;
        if (!socket->take(event)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        try {
            if (event.type == SocketEvent::Type::Message) {
                if (callbacks.on_message)
                    callbacks.on_message(std::move(event.payload),
                                         event.binary);
            } else {
                if (callbacks.on_close)
                    callbacks.on_close(event.code, std::move(event.reason));
                return;
            }
        } catch (...) {
            if (event.type != SocketEvent::Type::Message) return;
        }
    }
}

}

bool available() { return initialize_network() && loop().loop != nullptr; }

bool connect(const std::string& url, Callbacks callbacks, std::string& error) {
    static std::mutex connect_mutex;
    std::lock_guard connect_lock(connect_mutex);
    Request request;
    request.url = url;
    if (!validate(request, error)) return false;
    if (!initialize_network() || !loop().loop) {
        error = "WebSocket initialization failed";
        return false;
    }
    stop_pump();
    {
        std::lock_guard lock(host().mutex);
        if (host().socket) host().socket->request_close(1000, "");
        host().socket.reset();
    }
    auto socket = std::make_shared<WebSocket>(request);
    auto promise = std::make_shared<
        std::promise<std::pair<std::shared_ptr<WebSocket>, std::string>>>();
    auto future = promise->get_future();
    if (!loop().loop->open(
            socket,
            [promise](std::shared_ptr<WebSocket> connected, std::string error) {
                try {
                    promise->set_value(
                        {std::move(connected), std::move(error)});
                } catch (...) {
                }
            },
            error))
        return false;
    if (future.wait_for(std::chrono::milliseconds(
            request.handshake_timeout_ms + 1000)) != std::future_status::ready) {
        socket->abort_connect();
        error = "WebSocket connection timed out";
        return false;
    }
    auto [connected, connect_error] = future.get();
    if (!connected) {
        error = connect_error.empty() ? "WebSocket handshake failed"
                                      : connect_error;
        return false;
    }
    std::uint64_t generation;
    {
        std::lock_guard lock(host().mutex);
        host().socket = connected;
        generation = host().generation;
    }
    std::thread pump;
    try {
        pump = std::thread(pump_events, connected, std::move(callbacks),
                           generation);
    } catch (...) {
        connected->request_close(1000, "");
        std::lock_guard lock(host().mutex);
        if (host().socket == connected) host().socket.reset();
        error = "WebSocket initialization failed";
        return false;
    }
    {
        std::lock_guard lock(host().mutex);
        if (host().pump.joinable()) host().pump.detach();
        host().pump = std::move(pump);
    }
    return true;
}

bool send_text(const std::string& data) {
    std::shared_ptr<WebSocket> socket;
    {
        std::lock_guard lock(host().mutex);
        socket = host().socket;
    }
    if (!socket) return false;
    std::string error;
    return socket->send(data, false, error);
}

void close() {
    std::shared_ptr<WebSocket> socket;
    {
        std::lock_guard lock(host().mutex);
        socket = host().socket;
    }
    if (socket) socket->request_close(1000, "");
}

bool connected() {
    std::lock_guard lock(host().mutex);
    return host().socket && host().socket->connected();
}

std::string status_json() {
    return std::string("{\"connected\":") + (connected() ? "true" : "false") +
           ",\"poll_failures\":" +
           std::to_string(loop().loop ? loop().loop->poll_failures() : 0) +
           ",\"wake_failures\":" + std::to_string(g_wake_failures.load()) +
           ",\"cleanup_failures\":" +
           std::to_string(g_cleanup_failures.load()) + "}";
}

}

#endif
