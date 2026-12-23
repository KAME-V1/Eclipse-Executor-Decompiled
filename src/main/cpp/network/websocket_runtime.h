#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace r744::websocket_runtime {

enum class IoStatus {
    Ok,
    WouldBlockRead,
    WouldBlockWrite,
    Eof,
    Error,
};

class TlsSession {
public:
    virtual ~TlsSession() = default;
    virtual IoStatus read(void* data, std::size_t capacity, std::size_t& size,
                          std::string& error) = 0;
    virtual IoStatus write(const void* data, std::size_t size, std::size_t& written,
                           std::string& error) = 0;
    virtual void shutdown() = 0;
};

using TlsFactory = std::function<std::unique_ptr<TlsSession>(
    int fd, const std::string& host, int timeout_ms, std::string& error)>;

std::unique_ptr<TlsSession> default_tls_session(int fd, const std::string& host,
                                                int timeout_ms, std::string& error);
bool tls_available();

struct Options {
    int connect_timeout_ms = 10000;
    int handshake_timeout_ms = 10000;
    int close_timeout_ms = 1000;
    std::size_t max_message_bytes = 16u * 1024u * 1024u;
    int max_redirects = 5;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<std::string> subprotocols;
    TlsFactory tls_factory;
};

struct Callbacks {
    std::function<void(std::string message, bool binary)> on_message;
    std::function<void(std::uint16_t code, std::string reason)> on_close;
    std::function<void(std::string error)> on_error;
};

class Client {
public:
    Client();
    ~Client();

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) = delete;
    Client& operator=(Client&&) = delete;

    void set_callbacks(Callbacks callbacks);
    bool connect(const std::string& url, std::string& error);
    bool connect(const std::string& url, Callbacks callbacks, std::string& error);
    bool connect(const std::string& url, Options options, Callbacks callbacks,
                 std::string& error);

    bool send(std::string_view data, bool binary = false);
    bool send_text(std::string_view data);
    bool send_binary(std::string_view data);
    bool ping(std::string_view data = {});

    void close(std::uint16_t code = 1000, std::string_view reason = {});
    void wait_closed();
    bool connected() const;
    bool closed() const;
    std::string url() const;
    std::string subprotocol() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

Client& host_client();
void set_host_callbacks(Callbacks callbacks);
bool host_connect(const std::string& url, std::string& error);
bool host_send(const std::string& data);
void host_close();

}
