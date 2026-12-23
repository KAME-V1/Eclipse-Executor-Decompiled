#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace r744::crash {

struct Installation {
    bool installed = false;
    std::string directory;
    std::string detail;

    std::string summary() const;
};

Installation install(std::string_view directory);
bool installed();
std::string directory();

void note(std::string_view key, std::string_view value);
void note_count(std::string_view key, unsigned long long delta);
std::string notes_json();

void refresh_maps();
void prune_dumps(const std::filesystem::path& directory, std::size_t keep = 10);

bool write_test_dump(std::string& path, std::string& error);
bool crash_test_available();
void crash_test();

}
