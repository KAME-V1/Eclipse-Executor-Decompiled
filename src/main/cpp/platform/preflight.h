#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace r744::preflight {

struct Inputs {
    std::string config_json;
    std::string profile_json;
    std::string workspace_root;
    std::string crash_directory;
    bool assets_configured = false;
};

struct Check {
    std::string name;
    bool ok = false;
    bool required = true;
    std::string detail;
};

struct Report {
    std::vector<Check> checks;
    std::string libroblox_path;
    std::string libroblox_build_id;
    uint64_t libroblox_base = 0;
    uint64_t libroblox_size = 0;
    std::size_t entries_matched = 0;
    std::size_t entries_total = 0;

    bool ok() const;
    int code() const;
    std::string summary(std::string_view label) const;
};

void configure(Inputs inputs);
void configure_assets(std::string config_json, std::string profile_json);
void configure_workspace(std::string workspace_root,
                         std::string crash_directory);
Inputs inputs();

Report run(const Inputs& inputs);
Report run();
Report probe_owned_vm(const Inputs& inputs);
Report probe_owned_vm();

}

extern "C" int r744_probe_owned_vm(char* out, std::size_t cap);
