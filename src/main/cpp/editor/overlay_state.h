#pragma once

#include <string>
#include <string_view>

namespace r744 {

struct DeviceIdentifier {
    std::string hwid;
    std::string error;
};

DeviceIdentifier device_identifier();

namespace overlay_state {
bool configure_storage(const std::string& folder);
std::string path_of(const char* suffix);
bool read_whole(const std::string& path, long long max, std::string& out);
bool write_whole(const std::string& path, std::string_view data);
bool has_license_token();
void clear_license_token();
}

}
