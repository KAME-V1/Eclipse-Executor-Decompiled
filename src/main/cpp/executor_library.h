#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace r744::executor {

struct HttpResult {
    long status = 0;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string error;
};

struct HostServices {
    std::string workspace_root;
    std::function<std::string()> hwid;
    std::function<std::string()> hidden_gui_name;
    std::function<HttpResult(const std::string& method, const std::string& url,
                             const std::string& body,
                             const std::vector<std::pair<std::string, std::string>>& headers)>
        http;
    std::function<bool(const std::string&)> set_clipboard;
    std::function<bool(std::string&)> get_clipboard;
    std::function<int(const std::string& text, const std::string& caption, int flags)>
        messagebox;
    std::function<void(const std::string& kind, const std::string& text)> console;
    std::function<bool(std::string&)> console_input;
    std::function<bool(const std::string& action, double a, double b)> input;
    std::function<bool()> window_active;
    std::function<bool(int cap)> set_fps_cap;
    std::function<int()> get_fps_cap;
    std::function<bool(const std::string& kind, std::vector<std::string>& paths)>
        file_dialog;
    std::function<bool(const std::string& url, std::string& error)> websocket_connect;
    std::function<bool(const std::string& data)> websocket_send;
    std::function<void()> websocket_close;
    std::function<bool(State*, const std::string& name, std::string& error)> host_call;
};

struct Library {
    luau::BoundApi* api = nullptr;
    luau::Runtime* runtime = nullptr;
    HostServices host;
    int genv_ref = -1;
    int env_ref = -1;
    bool installed = false;
};

Library& library();

bool install_executor_library(State* L, luau::Runtime& runtime, HostServices host,
                              std::string& error);
bool push_executor_environment(State* L, std::string& error);

struct Registration {
    const char* category;
    const char* qualified_name;
    const char* impl_key;
};

std::span<const Registration> registrations();

namespace detail {

std::string base64_encode(std::string_view data);
bool base64_decode(std::string_view data, std::string& out);
std::string hex_encode(std::span<const uint8_t> data);
bool hex_decode(std::string_view text, std::string& out);
std::string digest(std::string_view algorithm, std::string_view data, bool& ok);
std::string hmac(std::string_view algorithm, std::string_view key,
                 std::string_view data, bool& ok);
std::string random_bytes(std::size_t count);
std::string lz4_compress(std::string_view data);
bool lz4_decompress(std::string_view data, std::size_t expected_size, std::string& out);
bool aes_crypt(bool encrypt, std::string_view data, std::string_view key,
               std::string_view iv, std::string_view mode, std::string& out,
               std::string& error);
bool normalize_workspace_path(const std::string& root, std::string_view path,
                              std::string& out, std::string& error);

}
}
