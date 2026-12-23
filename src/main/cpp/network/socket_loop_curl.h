#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace r744::socket_loop_curl {

struct Callbacks {
    std::function<void(std::string message, bool binary)> on_message;
    std::function<void(std::uint16_t code, std::string reason)> on_close;
    std::function<void(std::string error)> on_error;
};

bool available();
bool connect(const std::string& url, Callbacks callbacks, std::string& error);
bool send_text(const std::string& data);
void close();
bool connected();
std::string status_json();

}
