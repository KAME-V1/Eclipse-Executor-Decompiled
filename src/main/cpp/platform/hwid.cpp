#include "overlay_state.h"
#include "stubs.h"
#include <cstdio>
#include <filesystem>
#include <mutex>

namespace r744 {

DeviceIdentifier device_identifier() {
    static std::mutex mu;
    static DeviceIdentifier cache;
    std::lock_guard<std::mutex> lock(mu);
    if (!cache.hwid.empty()) return cache;

    std::string reply, error;
    if (!platform::ui_command(27, reply, error))
        return {"", error};
    bool valid = reply.size() == 64;
    for (char c : reply)
        valid &= (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!valid) return {"", "Invalid Android device identifier response"};
    cache = {reply, ""};
    return cache;
}

namespace overlay_state {
namespace {
std::string g_folder;
std::mutex g_mu;
}

bool configure_storage(const std::string& folder) {
    if (folder.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    if (!std::filesystem::is_directory(folder, ec)) return false;
    std::lock_guard<std::mutex> lock(g_mu);
    g_folder = folder;
    return true;
}

std::string path_of(const char* suffix) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_folder.empty()) return "";
    return g_folder + suffix;
}

bool read_whole(const std::string& path, long long max, std::string& out) {
    std::FILE* f = std::fopen(path.c_str(), "rbe");
    if (!f) return false;
    out.clear();
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        out.append(buf, n);
        if (static_cast<long long>(out.size()) > max) { std::fclose(f); return false; }
    }
    std::fclose(f);
    return true;
}

bool write_whole(const std::string& path, std::string_view data) {
    std::error_code ec;
    std::filesystem::path p(path);
    std::filesystem::create_directories(p.parent_path(), ec);
    std::string tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wbe");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok &= std::fclose(f) == 0;
    if (ok) ok = std::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) std::remove(tmp.c_str());
    return ok;
}

bool has_license_token() {
    std::string path = path_of("/license.jwt");
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

void clear_license_token() {
    std::string path = path_of("/license.jwt");
    std::error_code ec;
    if (!path.empty()) std::filesystem::remove(path, ec);
}

}

}
