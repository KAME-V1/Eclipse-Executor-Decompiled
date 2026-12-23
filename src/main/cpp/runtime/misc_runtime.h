#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace r744::misc {

inline constexpr std::size_t kMaxEncodedSize = 0x800000;
inline constexpr std::size_t kMaxCachedSourceSize = 0x100000;
inline constexpr std::size_t kMaxCacheEntrySize = 0x400000;
inline constexpr std::size_t kMaxCacheTotalSize = 0x800000;
inline constexpr std::size_t kCompileCacheEntries = 16;
inline constexpr std::size_t kMaxStringTableEntries = 0x100000;
inline constexpr std::size_t kMaxProtoCount = 0x2000;
inline constexpr std::size_t kMaxConstantCount = 0x10000;
inline constexpr std::size_t kMaxCodeWords = 0x100000;
inline constexpr uint8_t kMaxCanonicalOpcode = 0x5e;
inline constexpr uint8_t kImportOpcode = 0x0c;

struct Value {
    uint64_t payload = 0;
    uint32_t address = 0;
    uint32_t type = 0;
};

bool address_order(const Value& left, const Value& right);
void sort_by_address(std::vector<Value>& values,
                     std::vector<std::size_t>& order);

class Reader {
public:
    Reader(std::span<const uint8_t> data, std::string& error);

    uint8_t byte();
    uint32_t word();
    uint64_t var(unsigned bits);
    uint32_t count(uint32_t maximum, const char* message);
    uint32_t string_id(uint32_t maximum, bool allow_zero);
    std::span<const uint8_t> bytes(std::size_t size);
    void fail(const char* message);

    bool ok() const;
    std::size_t position() const;
    std::size_t remaining() const;
    std::span<const uint8_t> data() const;

private:
    std::span<const uint8_t> data_;
    std::string& error_;
    std::size_t position_ = 0;
};

class Writer {
public:
    Writer(std::string& output, std::string& error);

    bool byte(unsigned value);
    bool varint(uint64_t value);
    bool append(const void* data, std::size_t size);
    bool ok() const;

private:
    std::string& output_;
    std::string& error_;
    bool ok_ = true;
};

class Encoder {
public:
    Encoder(std::string& output, std::string& error);

    bool byte(unsigned value);
    bool append(const void* data, std::size_t size);
    bool varint(uint64_t value);
    bool ok() const;

private:
    Writer writer_;
};

struct Packet {
    uint8_t version = 0;
    uint8_t types_version = 0;
    std::vector<std::string> strings;
    uint32_t proto_count = 0;
    std::size_t protos_offset = 0;
};

bool parse_packet(std::span<const uint8_t> data, Packet& packet,
                  std::string& error);
bool body_valid(std::span<const uint8_t> body, uint8_t version,
                std::string& error);
void swap_body(std::string& left, std::string& right);
std::string_view string_bytes(std::span<const uint8_t> bytes);

bool import_slots(std::size_t constant_count,
                  std::span<const uint32_t> code,
                  const uint8_t* opcode_table,
                  std::vector<int64_t>& slots, std::string& error);
bool filter_constants(std::vector<Value>& constants,
                      std::span<const uint32_t> code,
                      const uint8_t* opcode_table, std::string& error);
std::string constant_key(const Value& value, std::string_view text);
bool table_keys(std::span<const std::string_view> keys,
                std::vector<std::string_view>& sorted, std::string& error);

struct ClassShape {
    std::string name;
    std::vector<std::string> properties;
    std::vector<std::string> methods;
};

bool read_class_shape(Reader& reader, ClassShape& shape, std::string& error);

class LuaStringBuffer {
public:
    void push(std::string_view text);
    std::string_view view() const;
    void clear();

private:
    std::string buffer_;
};

std::string format(const char* pattern, ...);

class Disassembler {
public:
    explicit Disassembler(std::span<const std::string> strings);

    std::string quote(std::string_view text) const;
    void line(std::string_view text);
    std::string constant(const std::vector<Value>& constants,
                         const std::vector<int64_t>& slots, int index) const;
    std::string import_path(const std::vector<Value>& constants,
                            uint32_t import_id) const;
    std::string_view output() const;

private:
    std::span<const std::string> strings_;
    std::string output_;
};

struct CompileResult {
    std::string bytecode;
    std::string error;
};

using CompileBackend =
    std::function<CompileResult(std::string_view source, int opt_level)>;

uint64_t source_hash(std::string_view source);

class CompileCache {
public:
    bool try_get(std::string_view source, int opt_level,
                 CompileResult& result);
    void store(std::string_view source, int opt_level,
               const CompileResult& result);
    std::size_t size() const;
    std::size_t total_size() const;

private:
    struct Entry {
        uint64_t hash = 0;
        uint64_t last_use = 0;
        int opt_level = 0;
        std::string source;
        CompileResult result;
        bool occupied = false;
    };

    std::array<Entry, kCompileCacheEntries> entries_{};
    uint64_t tick_ = 0;
    std::size_t total_size_ = 0;
    mutable std::mutex mutex_;
};

CompileCache& compile_cache();
bool try_cached_compile(std::string_view source, int opt_level,
                        CompileResult& result);
CompileResult compile_source_cached(std::string_view source, int opt_level,
                                    const CompileBackend& backend);

struct FunctionBinding {
    std::string name;
    void* address = nullptr;
};

bool bind_functions(std::span<const FunctionBinding> bindings,
                    std::vector<FunctionBinding>& bound, std::string& error);
bool visit_frames(std::span<const uint32_t> code,
                  const std::function<bool(std::size_t, uint32_t)>& visitor);

}
