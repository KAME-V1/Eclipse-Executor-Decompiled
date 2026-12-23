#include "misc_runtime.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <numeric>

namespace r744::misc {
namespace {

bool opcode_has_aux(uint8_t opcode) {
    if (opcode < 0x3c) {
        return ((0x829400003f02323ULL >> opcode) & 1ULL) != 0;
    }
    if (opcode >= 0x4a && opcode - 0x4a < 0x15) {
        return ((0x1b7e7bU >> (opcode - 0x4a)) & 1U) != 0;
    }
    return false;
}

std::size_t entry_size(std::string_view source, const CompileResult& result) {
    return source.size() + result.bytecode.size() + result.error.size();
}

}

bool address_order(const Value& left, const Value& right) {
    if (left.address != right.address) return left.address < right.address;
    if (left.type != right.type) return left.type < right.type;
    return left.payload < right.payload;
}

void sort_by_address(std::vector<Value>& values,
                     std::vector<std::size_t>& order) {
    order.resize(values.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return address_order(values[a], values[b]);
    });
    std::vector<Value> sorted;
    sorted.reserve(values.size());
    for (std::size_t index : order) sorted.push_back(values[index]);
    values = std::move(sorted);
}

Reader::Reader(std::span<const uint8_t> data, std::string& error)
    : data_(data), error_(error) {}

void Reader::fail(const char* message) {
    if (!error_.empty()) return;
    error_ = message;
    error_ += " at offset ";
    error_ += std::to_string(position_);
}

bool Reader::ok() const { return error_.empty(); }
std::size_t Reader::position() const { return position_; }
std::size_t Reader::remaining() const { return data_.size() - position_; }
std::span<const uint8_t> Reader::data() const { return data_; }

uint8_t Reader::byte() {
    if (position_ >= data_.size()) {
        fail("unexpected end of bytecode");
        return 0;
    }
    return data_[position_++];
}

uint32_t Reader::word() {
    uint32_t value = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        value |= static_cast<uint32_t>(byte()) << shift;
        if (!ok()) return 0;
    }
    return value;
}

uint64_t Reader::var(unsigned bits) {
    uint64_t value = 0;
    unsigned shift = 0;
    unsigned remaining_bits = bits;
    while (true) {
        uint8_t current = byte();
        if (!ok()) return 0;
        if (remaining_bits < 7 &&
            ((current & 0x7f) >> remaining_bits) != 0) {
            fail("varint overflow");
            return 0;
        }
        value |= static_cast<uint64_t>(current & 0x7f) << shift;
        if ((current & 0x80) == 0) return value;
        shift += 7;
        if (shift >= bits) {
            fail("varint is too long");
            return 0;
        }
        remaining_bits = bits - shift;
    }
}

uint32_t Reader::count(uint32_t maximum, const char* message) {
    uint64_t value = var(32);
    if (!ok()) return 0;
    if (value > maximum) {
        fail(message);
        return 0;
    }
    return static_cast<uint32_t>(value);
}

uint32_t Reader::string_id(uint32_t maximum, bool allow_zero) {
    uint64_t value = var(32);
    if (!ok()) return 0;
    if (value > maximum || (value == 0 && !allow_zero)) {
        fail("invalid string id");
        return 0;
    }
    return static_cast<uint32_t>(value);
}

std::span<const uint8_t> Reader::bytes(std::size_t size) {
    if (size > remaining()) {
        fail("unexpected end of bytecode");
        return {};
    }
    auto result = data_.subspan(position_, size);
    position_ += size;
    return result;
}

Writer::Writer(std::string& output, std::string& error)
    : output_(output), error_(error) {}

bool Writer::ok() const { return ok_; }

bool Writer::append(const void* data, std::size_t size) {
    if (!ok_) return false;
    if (output_.size() > kMaxEncodedSize ||
        size > kMaxEncodedSize - output_.size()) {
        ok_ = false;
        if (error_.empty()) error_ = "encoded bytecode is too large";
        return false;
    }
    if (size != 0) {
        output_.append(static_cast<const char*>(data), size);
    }
    return true;
}

bool Writer::byte(unsigned value) {
    char current = static_cast<char>(value & 0xff);
    return append(&current, 1);
}

bool Writer::varint(uint64_t value) {
    do {
        unsigned current = static_cast<unsigned>(value & 0x7f);
        value >>= 7;
        if (value != 0) current |= 0x80;
        if (!byte(current)) return false;
    } while (value != 0);
    return true;
}

Encoder::Encoder(std::string& output, std::string& error)
    : writer_(output, error) {}

bool Encoder::byte(unsigned value) { return writer_.byte(value); }
bool Encoder::append(const void* data, std::size_t size) {
    return writer_.append(data, size);
}
bool Encoder::varint(uint64_t value) { return writer_.varint(value); }
bool Encoder::ok() const { return writer_.ok(); }

bool parse_packet(std::span<const uint8_t> data, Packet& packet,
                  std::string& error) {
    packet = {};
    Reader reader(data, error);
    packet.version = reader.byte();
    if (!reader.ok()) return false;
    if (packet.version == 0) {
        std::size_t size = reader.remaining();
        auto message = reader.bytes(size);
        error.assign(reinterpret_cast<const char*>(message.data()),
                     message.size());
        if (error.empty()) error = "bytecode compilation failed";
        return false;
    }
    if (packet.version != 100 && (packet.version < 3 || packet.version > 6)) {
        reader.fail("unsupported bytecode version");
        return false;
    }
    if (packet.version >= 4) {
        packet.types_version = reader.byte();
        if (!reader.ok()) return false;
    }
    uint32_t string_count =
        reader.count(static_cast<uint32_t>(kMaxStringTableEntries),
                     "string table is too large");
    if (!reader.ok()) return false;
    packet.strings.reserve(string_count);
    for (uint32_t i = 0; i < string_count; ++i) {
        uint32_t size = reader.count(0x7fffffffU, "string is too large");
        if (!reader.ok()) return false;
        auto text = reader.bytes(size);
        if (!reader.ok()) return false;
        packet.strings.emplace_back(
            reinterpret_cast<const char*>(text.data()), text.size());
    }
    packet.proto_count =
        reader.count(static_cast<uint32_t>(kMaxProtoCount),
                     "proto count is too large");
    if (!reader.ok()) return false;
    packet.protos_offset = reader.position();
    return true;
}

bool body_valid(std::span<const uint8_t> body, uint8_t version,
                std::string& error) {
    Packet packet;
    if (!parse_packet(body, packet, error)) return false;
    if (version != 0 && packet.version != version) {
        error = "bytecode version mismatch";
        return false;
    }
    return true;
}

void swap_body(std::string& left, std::string& right) { left.swap(right); }

std::string_view string_bytes(std::span<const uint8_t> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

bool import_slots(std::size_t constant_count,
                  std::span<const uint32_t> code,
                  const uint8_t* opcode_table,
                  std::vector<int64_t>& slots, std::string& error) {
    slots.clear();
    if (constant_count > kMaxConstantCount || code.size() > kMaxCodeWords ||
        opcode_table == nullptr) {
        error = "invalid proto code or constants";
        return false;
    }
    slots.assign(constant_count, -1);
    for (std::size_t pc = 0; pc < code.size(); ++pc) {
        uint32_t instruction = code[pc];
        uint8_t opcode = opcode_table[instruction & 0xff];
        if (opcode > kMaxCanonicalOpcode) {
            error = "invalid opcode in proto code";
            slots.clear();
            return false;
        }
        if (opcode == kImportOpcode) {
            std::size_t slot = instruction >> 16;
            if (static_cast<int32_t>(instruction) < 0 ||
                slot >= constant_count || pc + 1 >= code.size()) {
                error = "invalid import instruction in proto code";
                slots.clear();
                return false;
            }
            slots[slot] = static_cast<int64_t>(code[pc + 1]);
        }
        if (opcode == kImportOpcode || opcode_has_aux(opcode)) {
            if (pc + 1 >= code.size()) {
                error = "truncated auxiliary instruction in proto code";
                slots.clear();
                return false;
            }
            ++pc;
        }
    }
    return true;
}

bool filter_constants(std::vector<Value>& constants,
                      std::span<const uint32_t> code,
                      const uint8_t* opcode_table, std::string& error) {
    std::vector<int64_t> slots;
    if (!import_slots(constants.size(), code, opcode_table, slots, error)) {
        return false;
    }
    for (std::size_t i = 0; i < constants.size(); ++i) {
        if (slots[i] < 0) {
            if (constants[i].type > 12) {
                error = "invalid constant type in proto";
                return false;
            }
            if ((constants[i].type & ~1U) != 6) continue;
        }
        constants[i] = {};
    }
    return true;
}

std::string constant_key(const Value& value, std::string_view text) {
    std::string key = std::to_string(value.type);
    key.push_back(':');
    if (!text.empty()) {
        key.append(text);
    } else {
        key += std::to_string(value.payload);
    }
    return key;
}

bool table_keys(std::span<const std::string_view> keys,
                std::vector<std::string_view>& sorted, std::string& error) {
    if (keys.size() > kMaxConstantCount) {
        error = "table has too many keys";
        return false;
    }
    sorted.assign(keys.begin(), keys.end());
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    return true;
}

bool read_class_shape(Reader& reader, ClassShape& shape, std::string& error) {
    shape = {};
    auto read_text = [&]() -> std::string {
        uint32_t size = reader.count(0x100000, "class shape text is too large");
        if (!reader.ok()) return {};
        auto text = reader.bytes(size);
        if (!reader.ok()) return {};
        return {reinterpret_cast<const char*>(text.data()), text.size()};
    };
    shape.name = read_text();
    if (!reader.ok()) {
        error = error.empty() ? "invalid class shape" : error;
        return false;
    }
    uint32_t properties = reader.count(0x10000, "class shape is too large");
    if (!reader.ok()) return false;
    for (uint32_t i = 0; i < properties; ++i) {
        shape.properties.push_back(read_text());
        if (!reader.ok()) return false;
    }
    uint32_t methods = reader.count(0x10000, "class shape is too large");
    if (!reader.ok()) return false;
    for (uint32_t i = 0; i < methods; ++i) {
        shape.methods.push_back(read_text());
        if (!reader.ok()) return false;
    }
    return true;
}

void LuaStringBuffer::push(std::string_view text) { buffer_.append(text); }
std::string_view LuaStringBuffer::view() const { return buffer_; }
void LuaStringBuffer::clear() { buffer_.clear(); }

std::string format(const char* pattern, ...) {
    char stack_buffer[1024];
    va_list args;
    va_start(args, pattern);
    va_list copy;
    va_copy(copy, args);
    int size = std::vsnprintf(stack_buffer, sizeof(stack_buffer), pattern, args);
    va_end(args);
    if (size < 0) {
        va_end(copy);
        return {};
    }
    if (static_cast<std::size_t>(size) < sizeof(stack_buffer)) {
        va_end(copy);
        return {stack_buffer, static_cast<std::size_t>(size)};
    }
    std::string result(static_cast<std::size_t>(size) + 1, '\0');
    std::vsnprintf(result.data(), result.size(), pattern, copy);
    va_end(copy);
    result.resize(static_cast<std::size_t>(size));
    return result;
}

Disassembler::Disassembler(std::span<const std::string> strings)
    : strings_(strings) {}

std::string Disassembler::quote(std::string_view text) const {
    std::string result = "\"";
    for (char current : text) {
        switch (current) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default:
                if (static_cast<unsigned char>(current) < 0x20) {
                    char escaped[5];
                    std::snprintf(escaped, sizeof(escaped), "\\%03u",
                                  static_cast<unsigned char>(current));
                    result += escaped;
                } else {
                    result.push_back(current);
                }
                break;
        }
    }
    result.push_back('"');
    return result;
}

void Disassembler::line(std::string_view text) {
    output_.append(text);
    output_.push_back('\n');
}

std::string Disassembler::constant(const std::vector<Value>& constants,
                                   const std::vector<int64_t>& slots,
                                   int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= constants.size()) {
        return "<invalid constant>";
    }
    const Value& value = constants[static_cast<std::size_t>(index)];
    if (static_cast<std::size_t>(index) < slots.size() &&
        slots[static_cast<std::size_t>(index)] >= 0) {
        return import_path(constants,
                           static_cast<uint32_t>(
                               slots[static_cast<std::size_t>(index)]));
    }
    switch (value.type) {
        case 0: return "nil";
        case 1: return value.payload != 0 ? "true" : "false";
        case 2: {
            double number = 0;
            std::memcpy(&number, &value.payload, sizeof(number));
            return format("%.17g", number);
        }
        case 3:
            if (value.payload >= 1 && value.payload <= strings_.size()) {
                return quote(strings_[static_cast<std::size_t>(value.payload - 1)]);
            }
            return "<invalid string>";
        default:
            return format("<constant type %u>", value.type);
    }
}

std::string Disassembler::import_path(const std::vector<Value>& constants,
                                      uint32_t import_id) const {
    std::string result;
    unsigned count = import_id >> 30;
    if (count == 0 || count > 3) return "<invalid import>";
    for (unsigned i = 0; i < count; ++i) {
        unsigned shift = 20 - i * 10;
        uint32_t constant_index = (import_id >> shift) & 0x3ff;
        if (constant_index >= constants.size()) return "<invalid import>";
        const Value& value = constants[constant_index];
        if (!result.empty()) result.push_back('.');
        if (value.type == 3 && value.payload >= 1 &&
            value.payload <= strings_.size()) {
            result.append(strings_[static_cast<std::size_t>(value.payload - 1)]);
        } else {
            result += format("<%u>", constant_index);
        }
    }
    return result;
}

std::string_view Disassembler::output() const { return output_; }

uint64_t source_hash(std::string_view source) {
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (char current : source) {
        hash = (hash ^ static_cast<uint8_t>(current)) * 0x100000001b3ULL;
    }
    return hash;
}

bool CompileCache::try_get(std::string_view source, int opt_level,
                           CompileResult& result) {
    if (source.empty() || source.size() > kMaxCachedSourceSize) return false;
    uint64_t hash = source_hash(source);
    std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& entry : entries_) {
        if (!entry.occupied || entry.hash != hash ||
            entry.opt_level != opt_level || entry.source != source) {
            continue;
        }
        entry.last_use = ++tick_;
        result = entry.result;
        return true;
    }
    return false;
}

void CompileCache::store(std::string_view source, int opt_level,
                         const CompileResult& result) {
    if (source.empty() || source.size() > kMaxCachedSourceSize) return;
    std::size_t size = entry_size(source, result);
    if (size >= kMaxCacheEntrySize) return;
    uint64_t hash = source_hash(source);
    std::lock_guard<std::mutex> lock(mutex_);
    Entry* target = nullptr;
    for (Entry& entry : entries_) {
        if (entry.occupied && entry.hash == hash &&
            entry.opt_level == opt_level && entry.source == source) {
            target = &entry;
            break;
        }
        if (!entry.occupied && target == nullptr) target = &entry;
    }
    while (target == nullptr || total_size_ + size >= kMaxCacheTotalSize) {
        Entry* oldest = nullptr;
        for (Entry& entry : entries_) {
            if (!entry.occupied || &entry == target) continue;
            if (oldest == nullptr || entry.last_use < oldest->last_use) {
                oldest = &entry;
            }
        }
        if (oldest == nullptr) return;
        total_size_ -= entry_size(oldest->source, oldest->result);
        *oldest = {};
        if (target == nullptr) target = oldest;
    }
    if (target->occupied) {
        total_size_ -= entry_size(target->source, target->result);
    }
    target->hash = hash;
    target->last_use = ++tick_;
    target->opt_level = opt_level;
    target->source = std::string(source);
    target->result = result;
    target->occupied = true;
    total_size_ += size;
}

std::size_t CompileCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t count = 0;
    for (const Entry& entry : entries_) count += entry.occupied ? 1 : 0;
    return count;
}

std::size_t CompileCache::total_size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return total_size_;
}

CompileCache& compile_cache() {
    static CompileCache cache;
    return cache;
}

bool try_cached_compile(std::string_view source, int opt_level,
                        CompileResult& result) {
    return compile_cache().try_get(source, opt_level, result);
}

CompileResult compile_source_cached(std::string_view source, int opt_level,
                                    const CompileBackend& backend) {
    CompileResult result;
    if (try_cached_compile(source, opt_level, result)) return result;
    if (!backend) return {{}, "Luau compiler backend is not bound"};
    result = backend(source, opt_level);
    compile_cache().store(source, opt_level, result);
    return result;
}

bool bind_functions(std::span<const FunctionBinding> bindings,
                    std::vector<FunctionBinding>& bound, std::string& error) {
    bound.clear();
    for (const FunctionBinding& binding : bindings) {
        if (binding.name.empty() || binding.address == nullptr) {
            error = "unbound function: " + binding.name;
            bound.clear();
            return false;
        }
        bound.push_back(binding);
    }
    return true;
}

bool visit_frames(std::span<const uint32_t> code,
                  const std::function<bool(std::size_t, uint32_t)>& visitor) {
    for (std::size_t pc = 0; pc < code.size(); ++pc) {
        if (!visitor(pc, code[pc])) return false;
    }
    return true;
}

}
