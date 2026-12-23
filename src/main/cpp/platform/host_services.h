#pragma once

#include "executor_library.h"
#include "storage_runtime.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace r744::host {

inline constexpr int kOpClipboardSet = 30;
inline constexpr int kOpClipboardGet = 31;
inline constexpr int kOpInput = 32;
inline constexpr int kOpWindowActive = 33;
inline constexpr int kOpConsoleInput = 34;

struct Config {
    std::string workspace_root;
    std::string hidden_gui_name;
    int http_timeout_ms = 30000;
    int dialog_timeout_ms = 0;
    storage::UiSend ui_send;
    storage::UiCancel ui_cancel;
    std::function<bool(const std::string&)> set_clipboard;
    std::function<bool(std::string&)> get_clipboard;
    std::function<bool(const std::string& action, double a, double b)> input;
    std::function<bool()> window_active;
    std::function<bool(int cap)> set_fps_cap;
    std::function<void(const std::string& kind, const std::string& text)> console;
    std::function<bool(std::string&)> console_input;
    std::function<void(std::string message, bool binary)> on_websocket_message;
    std::function<void(uint16_t code, std::string reason)> on_websocket_close;
    std::function<void(std::string error)> on_websocket_error;
};

void configure(Config config);
Config current_config();

std::string workspace_root_resolved();
std::string hidden_gui_name();
std::string hwid();

executor::HttpResult http(const std::string& method, const std::string& url,
                          const std::string& body,
                          const std::vector<std::pair<std::string, std::string>>& headers);
bool set_clipboard(const std::string& text);
bool get_clipboard(std::string& text);
int messagebox(const std::string& text, const std::string& caption, int flags);
bool file_dialog(const std::string& kind, std::vector<std::string>& paths);
bool input(const std::string& action, double a, double b);
bool window_active();
bool set_fps_cap(int cap);
int get_fps_cap();
int desired_fps_cap();
void console(const std::string& kind, const std::string& text);
bool console_input(std::string& text);
std::vector<std::pair<std::string, std::string>> console_log();

bool websocket_connect(const std::string& url, std::string& error);
bool websocket_send(const std::string& data);
void websocket_close();
std::string websocket_status_json();
std::size_t websocket_queued_messages();
std::vector<std::pair<std::string, bool>> drain_websocket_messages();

bool deliver_ui_reply(uint64_t token, std::string_view payload);
void cancel_ui_request(uint64_t token);

executor::HostServices make_host_services();

bool host_call(State* L, const std::string& name, std::string& error);
bool handles(std::string_view name);
std::span<const char* const> host_call_names();

bool install_signal_globals(State* L, std::string& error);
void note_main_state(State* L);
void reset_session(State* L = nullptr);
std::string status_json();

}
