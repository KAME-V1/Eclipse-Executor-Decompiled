#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace r744::config {

inline constexpr std::string_view kConfigAsset = "Ausfuhrer/config.json";
inline constexpr std::string_view kClientProfileAsset =
    "Ausfuhrer/client-profile.json";

enum class Mode { Disabled, Preflight, Owned, Engine };

const char* to_string(Mode mode);
std::optional<Mode> mode_from_string(std::string_view name);

struct LoggingConfig {
    std::string configuration = "Release";
    bool debug = false;
    std::string profile = "off";
    bool present = false;

    bool operator==(const LoggingConfig&) const = default;
};

struct Config {
    std::string run;
    Mode mode = Mode::Disabled;
    bool emulator_confirmed = false;
    bool runtime_allowed = false;
    bool interactive = false;
    bool dev_executor = false;
    std::string game_orientation = "sensor-landscape";
    LoggingConfig logging;
    std::vector<std::string> unknown_fields;

    bool sensor_landscape() const {
        return game_orientation == "sensor-landscape";
    }
    bool runtime_gate_open() const {
        return runtime_allowed && mode != Mode::Disabled;
    }
    bool engine_gate_open() const {
        return mode == Mode::Engine && emulator_confirmed && interactive;
    }

    bool operator==(const Config&) const = default;
};

struct ClientProfile {
    std::string version;
    int64_t version_code = 0;
    int64_t minimum_android_api = 0;
    std::string package;
    std::string abi;
    std::string native_profile_name;
    std::string engine_library;
    std::string native_build_id;
    std::string native_elf_sha256;
    std::string compiler_vendor;
    std::string main_activity;
    std::string session_owner_class;
    std::string session_owner_factory;
    std::string session_controller_getter;
    std::string session_instance_field;
    std::string session_cancel_exit;
    std::string session_schedule_exit;
    std::map<std::string, std::string> apk_input_sha256;
    std::map<std::string, std::string> split_apk_input_sha256;
    std::string packaging;
    std::string universal_apk;
    std::string base_apk;
    std::string native_split_apk;
    std::vector<std::string> unknown_fields;

    std::optional<std::string> setting(std::string_view key) const;

    bool operator==(const ClientProfile&) const = default;
};

struct ConfigResult {
    bool ok = false;
    Config config;
    std::string error;
};

struct ClientProfileResult {
    bool ok = false;
    ClientProfile profile;
    std::string error;
};

ConfigResult parse_config(std::string_view json);
ClientProfileResult parse_client_profile(std::string_view json);

struct Validation {
    std::vector<std::string> errors;
    std::vector<std::string> warnings;

    bool ok() const { return errors.empty(); }
};

Validation validate(const Config& config, const ClientProfile& profile);
bool matches_pinned_build(const ClientProfile& profile,
                          std::string_view expected_build_id);

std::array<std::string, 4> configuration_fields(const Config& config);

std::string to_json(const Config& config);
std::string to_json(const ClientProfile& profile);

bool configure(std::string_view config_json, std::string_view profile_json,
               std::string& error);
bool configured();
std::optional<Config> current_config();
std::optional<ClientProfile> current_client_profile();
void reset();

}
