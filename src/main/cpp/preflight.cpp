#include "preflight.h"

#include "crash_handler.h"
#include "luau_compiler.h"
#include "roblox_binding.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <link.h>
#include <mutex>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <utility>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace r744::preflight {
namespace {

std::mutex g_mutex;
Inputs g_inputs;

void add(Report& report, std::string name, bool ok, std::string detail,
         bool required = true) {
    report.checks.push_back(
        {std::move(name), ok, required, std::move(detail)});
}

std::size_t field_value(const std::string& json, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return pos;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return pos;
    ++pos;
    while (pos < json.size() &&
           std::isspace(static_cast<unsigned char>(json[pos])))
        ++pos;
    return pos;
}

bool json_string(const std::string& json, const char* key, std::string& out) {
    std::size_t pos = field_value(json, key);
    if (pos == std::string::npos || pos >= json.size() || json[pos] != '"')
        return false;
    out.clear();
    for (std::size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            out += json[++i];
        } else if (json[i] == '"') {
            return true;
        } else {
            out += json[i];
        }
    }
    return false;
}

bool json_bool(const std::string& json, const char* key, bool& out) {
    std::size_t pos = field_value(json, key);
    if (pos == std::string::npos) return false;
    if (json.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

bool json_number(const std::string& json, const char* key, long long& out) {
    std::size_t pos = field_value(json, key);
    if (pos == std::string::npos || pos >= json.size()) return false;
    char* end = nullptr;
    long long value = std::strtoll(json.c_str() + pos, &end, 10);
    if (end == json.c_str() + pos) return false;
    out = value;
    return true;
}

bool json_object(const std::string& json) {
    std::size_t first = json.find_first_not_of(" \t\r\n");
    std::size_t last = json.find_last_not_of(" \t\r\n");
    return first != std::string::npos && json[first] == '{' &&
           json[last] == '}';
}

struct ImageScan {
    int matches = 0;
    bool notes_valid = true;
    Image image;
};

bool basename_is(const char* path, const char* name) {
    if (!path || !*path) return false;
    const char* base = std::strrchr(path, '/');
    base = base ? base + 1 : path;
    return std::strcmp(base, name) == 0;
}

std::string build_id_from_notes(const dl_phdr_info& info, bool& valid) {
    static constexpr char hex[] = "0123456789abcdef";
    valid = true;
    for (int i = 0; i < info.dlpi_phnum; ++i) {
        const ElfW(Phdr)& phdr = info.dlpi_phdr[i];
        if (phdr.p_type != PT_NOTE) continue;
        const uint8_t* note =
            reinterpret_cast<const uint8_t*>(info.dlpi_addr + phdr.p_vaddr);
        const uint8_t* end = note + phdr.p_memsz;
        while (note + 12 <= end) {
            uint32_t namesz = 0;
            uint32_t descsz = 0;
            uint32_t type = 0;
            std::memcpy(&namesz, note, 4);
            std::memcpy(&descsz, note + 4, 4);
            std::memcpy(&type, note + 8, 4);
            uint64_t name_padded = (uint64_t(namesz) + 3) & ~uint64_t(3);
            uint64_t desc_padded = (uint64_t(descsz) + 3) & ~uint64_t(3);
            if (name_padded > uint64_t(end - note - 12) ||
                desc_padded > uint64_t(end - note - 12) - name_padded) {
                valid = false;
                return {};
            }
            const uint8_t* name = note + 12;
            const uint8_t* desc = name + name_padded;
            if (type == NT_GNU_BUILD_ID && namesz == 4 &&
                std::memcmp(name, "GNU\0", 4) == 0) {
                std::string id;
                id.reserve(descsz * 2);
                for (uint32_t j = 0; j < descsz; ++j) {
                    id += hex[desc[j] >> 4];
                    id += hex[desc[j] & 0xf];
                }
                return id;
            }
            note = desc + desc_padded;
        }
    }
    return {};
}

int scan_callback(dl_phdr_info* info, std::size_t, void* data) {
    auto* scan = static_cast<ImageScan*>(data);
    if (!basename_is(info->dlpi_name, "libroblox.so")) return 0;
    ++scan->matches;
    if (scan->matches > 1) return 0;
    Image image;
    image.version = update::profile.version;
    image.base = info->dlpi_addr;
    image.path = info->dlpi_name;
    image.build_id = build_id_from_notes(*info, scan->notes_valid);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr)& phdr = info->dlpi_phdr[i];
        if (phdr.p_type != PT_LOAD) continue;
        uint64_t end = phdr.p_vaddr + phdr.p_memsz;
        if (end > image.size) image.size = end;
    }
    scan->image = image;
    return 0;
}

ImageScan scan_libroblox() {
    ImageScan scan;
    dl_iterate_phdr(scan_callback, &scan);
    return scan;
}

bool entry_matches(const Image& image, const Entry& entry, bool resume) {
    if (entry.offset > image.size || image.size - entry.offset < 16)
        return false;
    const uint8_t* actual =
        reinterpret_cast<const uint8_t*>(image.base + entry.offset);
    if (std::memcmp(actual, entry.prologue, 16) == 0) return true;
    if (!resume) return false;
    uint32_t insn = 0;
    std::memcpy(&insn, actual, 4);
    return (insn >> 26) == 0b000101 &&
           (insn & 0x3ffffff) == uint32_t(kResumeBranchOffset / 4) &&
           std::memcmp(actual + 4, entry.prologue + 4, 12) == 0;
}

void check_libroblox(Report& report, bool entries) {
    ImageScan scan = scan_libroblox();
    report.libroblox_path = scan.image.path;
    report.libroblox_build_id = scan.image.build_id;
    report.libroblox_base = scan.image.base;
    report.libroblox_size = scan.image.size;
    if (scan.matches == 0) {
        add(report, "libroblox", false,
            "libroblox.so is not loaded in this process");
        return;
    }
    if (scan.matches > 1) {
        add(report, "libroblox", false, "multiple libroblox.so images");
        return;
    }
    add(report, "libroblox", true,
        scan.image.path + " size=" + std::to_string(scan.image.size));
    if (!scan.notes_valid || scan.image.build_id.empty()) {
        add(report, "libroblox_build", false, "invalid ELF/build ID notes");
        return;
    }
    bool supported = scan.image.build_id == kRobloxBuildId;
    add(report, "libroblox_build", supported,
        supported ? scan.image.build_id
                  : "unsupported libroblox build ID " + scan.image.build_id);
    if (!entries || !supported) return;

    std::size_t matched = 0;
    std::size_t total = 0;
    for (std::size_t i = 0; i < kCoreEntryCount; ++i) {
        ++total;
        if (entry_matches(scan.image, update::profile.core[i],
                          i == kEngineApiResumeIndex))
            ++matched;
    }
    for (const NamedEntry& entry : update::place_callback_entries) {
        ++total;
        if (entry_matches(scan.image, entry.e, false)) ++matched;
    }
    for (const NamedEntry& entry : update::teleport_handler_entries) {
        ++total;
        if (entry_matches(scan.image, entry.e, false)) ++matched;
    }
    report.entries_matched = matched;
    report.entries_total = total;
    add(report, "libroblox_entries", matched == total,
        std::to_string(matched) + "/" + std::to_string(total) +
            " core/place/teleport prologues match");
}

bool writable_directory(const std::string& path) {
    std::error_code ec;
    return !path.empty() && std::filesystem::is_directory(path, ec) &&
           ::access(path.c_str(), W_OK) == 0;
}

unsigned long long free_bytes(const std::string& path) {
    struct statvfs stat {};
    if (path.empty() || statvfs(path.c_str(), &stat) != 0) return 0;
    return static_cast<unsigned long long>(stat.f_bavail) * stat.f_frsize;
}

struct Arena {
    unsigned char* block = nullptr;
    std::size_t capacity = 0;

    static void* allocate(void* context, void* old, std::size_t old_size,
                          std::size_t new_size) {
        auto* arena = static_cast<Arena*>(context);
        if (new_size == 0) return nullptr;
        if (new_size > arena->capacity) return nullptr;
        if (old && old != arena->block) return nullptr;
        if (old && old_size != 0)
            std::memmove(arena->block, old, std::min(old_size, new_size));
        return arena->block;
    }
};

}

bool Report::ok() const {
    return std::all_of(checks.begin(), checks.end(), [](const Check& check) {
        return !check.required || check.ok;
    });
}

int Report::code() const { return ok() ? 0 : 1; }

std::string Report::summary(std::string_view label) const {
    std::string out = "code=" + std::to_string(code()) + "; " +
                      std::string(label) + (ok() ? " ok: " : " failed: ");
    bool first = true;
    for (const Check& check : checks) {
        if (ok() && !check.ok) continue;
        if (!ok() && (check.ok || !check.required)) continue;
        if (!first) out += "; ";
        first = false;
        out += check.name;
        if (!check.detail.empty()) out += "=" + check.detail;
    }
    if (first) out += "no checks ran";
    return out;
}

void configure(Inputs inputs) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_inputs = std::move(inputs);
}

void configure_assets(std::string config_json, std::string profile_json) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_inputs.config_json = std::move(config_json);
    g_inputs.profile_json = std::move(profile_json);
    g_inputs.assets_configured =
        !g_inputs.config_json.empty() && !g_inputs.profile_json.empty();
}

void configure_workspace(std::string workspace_root,
                         std::string crash_directory) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_inputs.workspace_root = std::move(workspace_root);
    g_inputs.crash_directory = std::move(crash_directory);
}

Inputs inputs() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_inputs;
}

Report run(const Inputs& inputs) {
    Report report;

    utsname system {};
    std::string machine = uname(&system) == 0 ? system.machine : "unknown";
#if defined(__aarch64__)
    add(report, "arch", machine == "aarch64" || machine == "arm64",
        machine);
#else
    add(report, "arch", false,
        machine + " (this build is not arm64; libroblox profile is arm64-v8a)",
        false);
#endif
    long page = sysconf(_SC_PAGESIZE);
    add(report, "page_size", page == 4096 || page == 16384,
        std::to_string(page));

#if defined(__ANDROID__)
    char sdk[PROP_VALUE_MAX] = {};
    int sdk_length = __system_property_get("ro.build.version.sdk", sdk);
    long long device_api = sdk_length > 0 ? std::atoll(sdk) : 0;
#else
    long long device_api = 0;
#endif

    bool config_ok = json_object(inputs.config_json);
    std::string run_id;
    std::string mode;
    bool runtime_allowed = false;
    bool emulator_confirmed = false;
    bool interactive = false;
    config_ok = config_ok && json_string(inputs.config_json, "run", run_id) &&
                !run_id.empty() &&
                json_string(inputs.config_json, "mode", mode) &&
                json_bool(inputs.config_json, "runtime_allowed",
                          runtime_allowed) &&
                json_bool(inputs.config_json, "emulator_confirmed",
                          emulator_confirmed);
    json_bool(inputs.config_json, "interactive", interactive);
    bool mode_known = mode == "preflight" || mode == "owned" ||
                      mode == "engine" || mode == "disabled";
    add(report, "config", config_ok && mode_known,
        config_ok ? "run=" + run_id + " mode=" + mode
                  : "config.json missing or invalid");
    add(report, "runtime_gate", runtime_allowed && mode != "disabled",
        runtime_allowed ? "runtime_allowed=true" : "runtime gate is closed");
    add(report, "emulator_gate", mode != "engine" || emulator_confirmed,
        emulator_confirmed ? "emulator_confirmed=true"
                           : "emulator not confirmed");
    add(report, "interactive", mode != "engine" || interactive,
        interactive ? "interactive=true" : "interactive=false",
        mode == "engine");

    bool profile_ok = json_object(inputs.profile_json);
    std::string version;
    std::string package;
    std::string abi;
    std::string engine_library;
    std::string build_id;
    long long version_code = 0;
    long long minimum_api = 0;
    profile_ok = profile_ok &&
                 json_string(inputs.profile_json, "version", version) &&
                 json_string(inputs.profile_json, "package", package) &&
                 json_string(inputs.profile_json, "abi", abi) &&
                 json_string(inputs.profile_json, "engine_library",
                             engine_library) &&
                 json_string(inputs.profile_json, "native_build_id",
                             build_id) &&
                 json_number(inputs.profile_json, "version_code",
                             version_code) &&
                 json_number(inputs.profile_json, "minimum_android_api",
                             minimum_api);
    bool profile_matches = profile_ok && package == "com.roblox.client" &&
                           abi == "arm64-v8a" &&
                           engine_library == "libroblox.so" &&
                           build_id == kRobloxBuildId && version_code > 0;
    add(report, "client_profile", profile_matches,
        profile_ok ? version + " (" + std::to_string(version_code) + ") " +
                         abi + " build=" + build_id
                   : "client-profile.json missing or invalid");
    if (device_api > 0 && minimum_api > 0)
        add(report, "android_api", device_api >= minimum_api,
            std::to_string(device_api) + " >= " +
                std::to_string(minimum_api));
    add(report, "assets", inputs.assets_configured,
        inputs.assets_configured ? "config+profile configured"
                                 : "assets not configured",
        false);

    check_libroblox(report, true);

    std::string crash_directory = inputs.crash_directory.empty()
                                      ? crash::directory()
                                      : inputs.crash_directory;
    add(report, "crash_handler", crash::installed(),
        crash::installed() ? crash::directory() : "not installed", false);
    add(report, "crash_storage", writable_directory(crash_directory),
        crash_directory.empty() ? "no crash directory" : crash_directory,
        false);

    if (inputs.workspace_root.empty()) {
        add(report, "workspace", false, "workspace not configured", false);
    } else {
        std::string missing;
        for (const char* dir :
             {"Autoexecute", "Crashes", "Internals", "Scripts", "Workspace"}) {
            if (!writable_directory(inputs.workspace_root + "/" + dir)) {
                if (!missing.empty()) missing += ",";
                missing += dir;
            }
        }
        add(report, "workspace", missing.empty(),
            missing.empty() ? inputs.workspace_root
                            : "missing/unwritable: " + missing,
            false);
        unsigned long long free = free_bytes(inputs.workspace_root);
        add(report, "storage_free", free >= 16ull * 1024 * 1024,
            std::to_string(free / (1024 * 1024)) + " MiB free", false);
    }
    return report;
}

Report run() { return run(inputs()); }

Report probe_owned_vm(const Inputs& inputs) {
    (void)inputs;
    Report report;
    check_libroblox(report, true);

    std::vector<unsigned char> storage(64 * 1024);
    Arena arena{storage.data(), storage.size()};
    void* block = Arena::allocate(&arena, nullptr, 0, 4096);
    bool allocator_ok = block == storage.data();
    if (allocator_ok) {
        std::memset(block, 0xa5, 4096);
        void* grown = Arena::allocate(&arena, block, 4096, 8192);
        allocator_ok = grown == block &&
                       static_cast<unsigned char*>(grown)[0] == 0xa5 &&
                       Arena::allocate(&arena, block, 8192,
                                       storage.size() + 1) == nullptr;
    }
    add(report, "owned_allocator", allocator_ok,
        "64 KiB arena alloc/grow/overflow-refusal");

#ifdef ECLIPSE_STATIC_LUAU
    static constexpr char kProbeSource[] = "return 1 + 1";
    luau::CompileOptions options;
    std::size_t bytecode_size = 0;
    char* bytecode = eclipse_luau_compile(
        kProbeSource, sizeof(kProbeSource) - 1, &options, &bytecode_size);
    bool compile_ok = bytecode != nullptr && bytecode_size > 1 &&
                      static_cast<unsigned char>(bytecode[0]) == 100;
    add(report, "owned_vm", compile_ok,
        compile_ok ? "owned Luau compile lifecycle ok (bytecode v100)"
                   : "owned Luau compile failed");
    std::free(bytecode);
#else
    add(report, "owned_vm", false,
        "owned Luau compiler not linked in this build", false);
#endif
    return report;
}

Report probe_owned_vm() { return probe_owned_vm(inputs()); }

}

extern "C" __attribute__((visibility("default"))) int r744_probe_owned_vm(
    char* out, std::size_t cap) {
    r744::preflight::Report report = r744::preflight::probe_owned_vm();
    std::string message = report.summary("owned-vm");
    int code = report.ok() ? 0 : -1;
    if (out && cap) {
        std::size_t n = message.size() < cap - 1 ? message.size() : cap - 1;
        std::memcpy(out, message.data(), n);
        out[n] = '\0';
        if (message.size() > cap - 1) return -92;
    }
    return code;
}
