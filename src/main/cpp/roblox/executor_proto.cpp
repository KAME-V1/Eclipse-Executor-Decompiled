#include "executor_proto.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace r744::executor_proto {
namespace {

using debug_runtime::kTagBoolean;
using debug_runtime::kTagFunction;
using debug_runtime::kTagNil;
using debug_runtime::kTagNumber;
using debug_runtime::kTagProto;
using debug_runtime::kTagString;
using debug_runtime::kTagTable;
using debug_runtime::kTagThread;
using debug_runtime::kTagUserdata;
using debug_runtime::kTagVector;

template <typename T>
T read_at(const void* base, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset,
                sizeof(T));
    return value;
}

template <typename T>
void write_at(void* base, std::size_t offset, T value) {
    std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(T));
}

bool aligned(const void* ptr, std::size_t alignment = alignof(void*)) {
    return ptr && reinterpret_cast<uintptr_t>(ptr) % alignment == 0;
}

uint8_t gc_tt(const void* object, const Layout& layout) {
    return read_at<uint8_t>(object, layout.gc_tt);
}

bool is_proto(const void* ptr, const Layout& layout) {
    return aligned(ptr) && gc_tt(ptr, layout) == kTagProto;
}

std::string_view tstring_view(const void* tstring, const Layout& layout) {
    if (!aligned(tstring) || gc_tt(tstring, layout) != kTagString)
        return {};
    uint32_t size = read_at<uint32_t>(tstring, 0x14);
    if (size > 0x4000000) return {};
    return {static_cast<const char*>(tstring) + layout.tstring_data, size};
}

std::string quote(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char escaped[5];
                    std::snprintf(escaped, sizeof(escaped), "\\%03u",
                                  static_cast<unsigned char>(c));
                    out += escaped;
                } else {
                    out.push_back(c);
                }
        }
    }
    out.push_back('"');
    return out;
}

std::string number_text(double value) {
    char buffer[64];
    if (std::isnan(value)) return "nan";
    if (std::isinf(value)) return value < 0 ? "-inf" : "inf";
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

double value_number(const Value& value) {
    double number = 0;
    std::memcpy(&number, &value.lo, sizeof(number));
    return number;
}

std::string constant_text(const Value& value, const Layout& layout) {
    switch (value.tt) {
        case kTagNil: return "nil";
        case kTagBoolean: return value.lo ? "true" : "false";
        case kTagNumber: return number_text(value_number(value));
        case kTagString:
            return quote(tstring_view(
                reinterpret_cast<const void*>(static_cast<uintptr_t>(value.lo)),
                layout));
        case kTagVector: {
            float xyz[3];
            uint32_t words[3] = {static_cast<uint32_t>(value.lo),
                                 static_cast<uint32_t>(value.lo >> 32),
                                 value.extra};
            for (int i = 0; i < 3; ++i)
                std::memcpy(&xyz[i], &words[i], sizeof(float));
            return "vector(" + number_text(xyz[0]) + ", " +
                   number_text(xyz[1]) + ", " + number_text(xyz[2]) + ")";
        }
        case kTagTable: return "<table constant>";
        case kTagFunction:
        case kTagProto: return "<closure constant>";
        default: return "<constant type " + std::to_string(value.tt) + ">";
    }
}

std::string import_path(const ProtoView& view, uint32_t import_id,
                        const Layout& layout) {
    unsigned count = import_id >> 30;
    if (count == 0 || count > 3) return "<invalid import>";
    std::string out;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t index = (import_id >> (20 - i * 10)) & 0x3ff;
        if (!out.empty()) out.push_back('.');
        if (index < view.sizek &&
            view.constants[index].tt == kTagString) {
            out += tstring_view(reinterpret_cast<const void*>(
                                    static_cast<uintptr_t>(
                                        view.constants[index].lo)),
                                layout);
        } else {
            out += "<" + std::to_string(index) + ">";
        }
    }
    return out;
}

}

uint8_t canonical_opcode(uint8_t native_opcode) {
    return kOpcodeDecode[native_opcode];
}

uint8_t native_opcode(uint8_t canonical) {
    static const std::array<uint8_t, 256> inverse = [] {
        std::array<uint8_t, 256> table{};
        for (int i = 0; i < 256; ++i) table[kOpcodeDecode[i]] = uint8_t(i);
        return table;
    }();
    return inverse[canonical];
}

const char* opcode_name(uint8_t canonical) {
    static const char* const names[] = {
        "NOP",          "BREAK",        "LOADNIL",      "LOADB",
        "LOADN",        "LOADK",        "MOVE",         "GETGLOBAL",
        "SETGLOBAL",    "GETUPVAL",     "SETUPVAL",     "CLOSEUPVALS",
        "GETIMPORT",    "GETTABLE",     "SETTABLE",     "GETTABLEKS",
        "SETTABLEKS",   "GETTABLEN",    "SETTABLEN",    "NEWCLOSURE",
        "NAMECALL",     "CALL",         "RETURN",       "JUMP",
        "JUMPBACK",     "JUMPIF",       "JUMPIFNOT",    "JUMPIFEQ",
        "JUMPIFLE",     "JUMPIFLT",     "JUMPIFNOTEQ",  "JUMPIFNOTLE",
        "JUMPIFNOTLT",  "ADD",          "SUB",          "MUL",
        "DIV",          "MOD",          "POW",          "ADDK",
        "SUBK",         "MULK",         "DIVK",         "MODK",
        "POWK",         "AND",          "OR",           "ANDK",
        "ORK",          "CONCAT",       "NOT",          "MINUS",
        "LENGTH",       "NEWTABLE",     "DUPTABLE",     "SETLIST",
        "FORNPREP",     "FORNLOOP",     "FORGLOOP",     "FORGPREP",
        "FASTCALL",     "COVERAGE",     "CAPTURE",      "SUBRK",
        "DIVRK",        "FASTCALL1",    "FASTCALL2",    "FASTCALL2K",
        "FORGPREP_NEXT", "FORGPREP_INEXT", "JUMPX",     "JUMPIFEQK",
        "JUMPIFNOTEQK", "JUMPIFLEK",    "JUMPIFLTK",    "JUMPIFNOTLEK",
        "JUMPIFNOTLTK", "PREPVARARGS",  "LOADKX",       "JUMPXEQKNIL",
        "JUMPXEQKB",    "JUMPXEQKN",    "JUMPXEQKS",    "IDIV",
        "IDIVK",        "FASTCALL3",    "GETVARARGS",   "DUPCLOSURE",
        "CALLFB",       "CALLF",        "RETURNF",      "NOP1",
        "NOP2",         "NOP3",         "NOP4",         "NOP5",
    };
    if (canonical < sizeof(names) / sizeof(names[0]))
        return names[canonical];
    return "UNKNOWN";
}

bool opcode_has_aux(uint8_t canonical) {
    if (canonical >= 7 && canonical - 7 < 0x3c)
        return ((0x829400003f02323ULL >> (canonical - 7)) & 1ULL) != 0;
    if (canonical >= 0x4a && canonical - 0x4a < 0x15)
        return ((0x1b7e7bU >> (canonical - 0x4a)) & 1U) != 0;
    return false;
}

bool decode_proto_code(const ProtoView& view, const uint8_t* opcode_table,
                       std::vector<uint32_t>& code,
                       std::vector<int64_t>& import_slots,
                       std::string& error) {
    const uint8_t* table = opcode_table ? opcode_table : kOpcodeDecode.data();
    code.assign(view.code, view.code + view.sizecode);
    import_slots.assign(view.sizek, -1);
    for (std::size_t pc = 0; pc < code.size();) {
        uint32_t instruction = code[pc];
        uint8_t canonical = table[instruction & 0xff];
        if (canonical > kMaxCanonicalOpcode) {
            error = "invalid opcode in proto code";
            return false;
        }
        code[pc] = (instruction & 0xffffff00u) | canonical;
        bool aux = opcode_has_aux(canonical);
        if (aux && pc + 1 >= code.size()) {
            error = "truncated auxiliary instruction in proto code";
            return false;
        }
        if (canonical == kImportOpcode) {
            std::size_t slot = instruction >> 16;
            if (slot >= view.sizek) {
                error = "invalid import instruction in proto code";
                return false;
            }
            import_slots[slot] = static_cast<int64_t>(code[pc + 1]);
        }
        pc += aux ? 2 : 1;
    }
    error.clear();
    return true;
}

bool collect_protos(void* root, std::vector<void*>& out, std::string& error,
                    const Layout& layout) {
    out.clear();
    std::unordered_set<void*> seen;
    std::vector<void*> stack;
    if (!is_proto(root, layout)) {
        error = "invalid native Proto";
        return false;
    }
    stack.push_back(root);
    while (!stack.empty()) {
        void* proto = stack.back();
        stack.pop_back();
        if (!seen.insert(proto).second) continue;
        if (seen.size() > kMaxProtoTree) {
            error = "proto tree is too large";
            return false;
        }
        ProtoView view;
        if (!debug_runtime::read_proto(proto, view, error, layout))
            return false;
        out.push_back(proto);
        for (uint32_t i = 0; i < view.sizep; ++i) {
            void* child = view.children[i];
            if (!is_proto(child, layout)) {
                error = "invalid child Proto";
                return false;
            }
            stack.push_back(child);
        }
        for (uint32_t i = 0; i < view.sizek; ++i) {
            const Value& value = view.constants[i];
            if (value.tt == kTagProto || value.tt == kTagFunction) {
                void* target = reinterpret_cast<void*>(
                    static_cast<uintptr_t>(value.lo));
                if (is_proto(target, layout)) stack.push_back(target);
            }
        }
    }
    std::reverse(out.begin(), out.end());
    error.clear();
    return true;
}

namespace {

struct Writer {
    std::string& out;
    std::string& error;
    bool ok = true;

    bool append(const void* data, std::size_t size) {
        if (!ok) return false;
        if (out.size() > kMaxSerializedSize ||
            size > kMaxSerializedSize - out.size()) {
            ok = false;
            if (error.empty()) error = "encoded bytecode is too large";
            return false;
        }
        out.append(static_cast<const char*>(data), size);
        return true;
    }
    bool byte(unsigned value) {
        char c = static_cast<char>(value & 0xff);
        return append(&c, 1);
    }
    bool varint(uint64_t value) {
        do {
            unsigned current = static_cast<unsigned>(value & 0x7f);
            value >>= 7;
            if (value) current |= 0x80;
            if (!byte(current)) return false;
        } while (value);
        return true;
    }
    bool word(uint32_t value) {
        char bytes[4] = {char(value), char(value >> 8), char(value >> 16),
                         char(value >> 24)};
        return append(bytes, 4);
    }
};

struct StringTable {
    std::vector<std::string> strings;
    std::unordered_map<std::string, uint32_t> ids;

    uint32_t id(std::string_view text) {
        auto it = ids.find(std::string(text));
        if (it != ids.end()) return it->second;
        uint32_t id = static_cast<uint32_t>(strings.size()) + 1;
        strings.emplace_back(text);
        ids.emplace(strings.back(), id);
        return id;
    }
};

}

bool serialize_function(void* proto, const uint8_t* opcode_table,
                        std::string& out, std::string& error,
                        bool native_opcodes, const Layout& layout) {
    out.clear();
    std::vector<void*> protos;
    if (!collect_protos(proto, protos, error, layout)) return false;
    std::unordered_map<void*, uint32_t> proto_ids;
    for (std::size_t i = 0; i < protos.size(); ++i)
        proto_ids[protos[i]] = static_cast<uint32_t>(i);

    struct Record {
        ProtoView view;
        std::vector<uint32_t> code;
        std::vector<int64_t> imports;
    };
    std::vector<Record> records;
    records.reserve(protos.size());
    StringTable strings;
    std::size_t total_code = 0;
    for (void* entry : protos) {
        Record record;
        if (!debug_runtime::read_proto(entry, record.view, error, layout))
            return false;
        if (!decode_proto_code(record.view, opcode_table, record.code,
                               record.imports, error))
            return false;
        total_code += record.code.size();
        if (total_code > 0x100000) {
            error = "bytecode tree instruction limit";
            return false;
        }
        if (record.view.debugname && record.view.debugname[0])
            strings.id(record.view.debugname);
        for (uint32_t i = 0; i < record.view.sizek; ++i) {
            const Value& value = record.view.constants[i];
            if (value.tt == kTagString && record.imports[i] < 0) {
                std::string_view text = tstring_view(
                    reinterpret_cast<const void*>(
                        static_cast<uintptr_t>(value.lo)),
                    layout);
                if (text.size() > 0x100000) {
                    error = "bytecode string size limit";
                    return false;
                }
                strings.id(text);
            }
        }
        records.push_back(std::move(record));
    }

    Writer writer{out, error};
    writer.byte(native_opcodes ? luau::kBytecodeVersion : 6);
    writer.byte(3);
    writer.varint(strings.strings.size());
    for (const std::string& text : strings.strings) {
        writer.varint(text.size());
        writer.append(text.data(), text.size());
    }
    writer.varint(records.size());
    for (const Record& record : records) {
        const ProtoView& view = record.view;
        writer.byte(view.maxstacksize);
        writer.byte(view.numparams);
        writer.byte(view.nups);
        writer.byte(view.is_vararg);
        writer.byte(0);
        writer.varint(record.code.size());
        for (uint32_t instruction : record.code) {
            if (native_opcodes) {
                instruction = (instruction & 0xffffff00u) |
                              native_opcode(uint8_t(instruction & 0xff));
            }
            writer.word(instruction);
        }
        writer.varint(view.sizek);
        for (uint32_t i = 0; i < view.sizek; ++i) {
            const Value& value = view.constants[i];
            if (record.imports[i] >= 0) {
                writer.byte(4);
                writer.word(static_cast<uint32_t>(record.imports[i]));
                continue;
            }
            switch (value.tt) {
                case kTagNil:
                    writer.byte(0);
                    break;
                case kTagBoolean:
                    writer.byte(1);
                    writer.byte(value.lo ? 1 : 0);
                    break;
                case kTagNumber: {
                    writer.byte(2);
                    double number = value_number(value);
                    writer.append(&number, sizeof(number));
                    break;
                }
                case kTagString: {
                    writer.byte(3);
                    writer.varint(strings.id(tstring_view(
                        reinterpret_cast<const void*>(
                            static_cast<uintptr_t>(value.lo)),
                        layout)));
                    break;
                }
                case kTagVector: {
                    writer.byte(7);
                    uint32_t words[4] = {static_cast<uint32_t>(value.lo),
                                         static_cast<uint32_t>(value.lo >> 32),
                                         value.extra, 0};
                    for (uint32_t word : words) writer.word(word);
                    break;
                }
                case kTagTable:
                    writer.byte(5);
                    writer.varint(0);
                    break;
                case kTagFunction:
                case kTagProto: {
                    void* target = reinterpret_cast<void*>(
                        static_cast<uintptr_t>(value.lo));
                    auto it = proto_ids.find(target);
                    if (it == proto_ids.end()) {
                        writer.byte(0);
                    } else {
                        writer.byte(6);
                        writer.varint(it->second);
                    }
                    break;
                }
                default:
                    error = "unsupported constant type in bytecode";
                    return false;
            }
        }
        writer.varint(view.sizep);
        for (uint32_t i = 0; i < view.sizep; ++i)
            writer.varint(proto_ids[view.children[i]]);
        writer.varint(view.linedefined > 0 ? view.linedefined : 0);
        writer.varint(view.debugname && view.debugname[0]
                          ? strings.id(view.debugname)
                          : 0);
        writer.byte(0);
        writer.byte(0);
        writer.varint(0);
    }
    writer.varint(proto_ids[proto]);
    if (!writer.ok) return false;
    error.clear();
    return true;
}

namespace {

bool disassemble_into(void* proto, bool show_constants, bool show_lines,
                      int depth, std::unordered_set<void*>& seen,
                      std::string& out, std::string& error,
                      const Layout& layout) {
    if (depth > 32 || !seen.insert(proto).second) return true;
    ProtoView view;
    if (!debug_runtime::read_proto(proto, view, error, layout)) return false;
    std::vector<uint32_t> code;
    std::vector<int64_t> imports;
    if (!decode_proto_code(view, nullptr, code, imports, error)) return false;
    std::string indent(static_cast<std::size_t>(depth) * 2, ' ');
    char header[256];
    std::snprintf(header, sizeof(header),
                  "%s-- proto %s params=%u vararg=%u maxstack=%u nups=%u "
                  "constants=%u children=%u linedefined=%d\n",
                  indent.c_str(),
                  view.debugname && view.debugname[0] ? view.debugname
                                                      : "<anonymous>",
                  view.numparams, view.is_vararg, view.maxstacksize,
                  view.nups, view.sizek, view.sizep, view.linedefined);
    out += header;
    if (show_constants) {
        for (uint32_t i = 0; i < view.sizek; ++i) {
            out += indent + "  K" + std::to_string(i) + " = ";
            out += imports[i] >= 0
                       ? import_path(view, static_cast<uint32_t>(imports[i]),
                                     layout)
                       : constant_text(view.constants[i], layout);
            out.push_back('\n');
        }
    }
    for (std::size_t pc = 0; pc < code.size();) {
        uint32_t instruction = code[pc];
        uint8_t canonical = uint8_t(instruction & 0xff);
        unsigned a = (instruction >> 8) & 0xff;
        unsigned b = (instruction >> 16) & 0xff;
        unsigned c = (instruction >> 24) & 0xff;
        int32_t d = static_cast<int32_t>(instruction) >> 16;
        int32_t e = static_cast<int32_t>(instruction) >> 8;
        char line[192];
        if (show_lines)
            std::snprintf(line, sizeof(line), "%s[%zu] %-14s", indent.c_str(),
                          pc, opcode_name(canonical));
        else
            std::snprintf(line, sizeof(line), "%s%-14s", indent.c_str(),
                          opcode_name(canonical));
        out += line;
        bool aux = opcode_has_aux(canonical);
        uint32_t aux_word = aux && pc + 1 < code.size() ? code[pc + 1] : 0;
        switch (canonical) {
            case 2:
                out += "R" + std::to_string(a);
                break;
            case 3:
                out += "R" + std::to_string(a) + " " +
                       (b ? "true" : "false") + " +" + std::to_string(c);
                break;
            case 4:
                out += "R" + std::to_string(a) + " " + std::to_string(d);
                break;
            case 5:
            case 54:
            case 88:
                out += "R" + std::to_string(a) + " K" +
                       std::to_string(instruction >> 16);
                if ((instruction >> 16) < view.sizek) {
                    out += " ; ";
                    out += constant_text(
                        view.constants[instruction >> 16], layout);
                }
                break;
            case 7:
            case 8:
            case 15:
            case 16:
            case 20:
                out += "R" + std::to_string(a) + " R" + std::to_string(b) +
                       " K" + std::to_string(aux_word) + " ; ";
                out += aux_word < view.sizek
                           ? constant_text(view.constants[aux_word], layout)
                           : "<invalid constant>";
                break;
            case 12:
                out += "R" + std::to_string(a) + " " +
                       import_path(view, aux_word, layout);
                break;
            case 19:
                out += "R" + std::to_string(a) + " P" +
                       std::to_string(instruction >> 16);
                break;
            case 21:
            case 89:
                out += "R" + std::to_string(a) + " " + std::to_string(b) +
                       " " + std::to_string(c);
                break;
            case 22:
                out += "R" + std::to_string(a) + " " + std::to_string(b);
                break;
            case 23:
            case 24:
            case 70:
                out += std::to_string(static_cast<int64_t>(pc) + 1 +
                                       (canonical == 70 ? e : d));
                break;
            case 39: case 40: case 41: case 42: case 43: case 44:
            case 47: case 48: case 85:
                out += "R" + std::to_string(a) + " R" + std::to_string(b) +
                       " K" + std::to_string(c);
                if (c < view.sizek) {
                    out += " ; ";
                    out += constant_text(view.constants[c], layout);
                }
                break;
            default:
                out += "R" + std::to_string(a) + " R" + std::to_string(b) +
                       " R" + std::to_string(c);
                if (aux) out += " aux=" + std::to_string(aux_word);
                break;
        }
        out.push_back('\n');
        pc += aux ? 2 : 1;
    }
    for (uint32_t i = 0; i < view.sizep; ++i) {
        if (!disassemble_into(view.children[i], show_constants, show_lines,
                              depth + 1, seen, out, error, layout))
            return false;
    }
    return true;
}

}

bool disassemble_proto(void* proto, bool show_constants, bool show_lines,
                       std::string& out, std::string& error,
                       const Layout& layout) {
    out.clear();
    if (!is_proto(proto, layout)) {
        error = "invalid native Proto";
        return false;
    }
    std::unordered_set<void*> seen;
    if (!disassemble_into(proto, show_constants, show_lines, 0, seen, out,
                          error, layout))
        return false;
    error.clear();
    return true;
}

std::string sha384_hex(std::string_view data) {
    static const uint64_t k[80] = {
        0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL,
        0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
        0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL,
        0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
        0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
        0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
        0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL, 0x2de92c6f592b0275ULL,
        0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
        0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL,
        0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
        0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL,
        0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
        0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL,
        0x92722c851482353bULL, 0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
        0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
        0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
        0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL,
        0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
        0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL,
        0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
        0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL,
        0xc67178f2e372532bULL, 0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
        0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL,
        0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
        0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
        0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
        0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};
    uint64_t h[8] = {0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL,
                     0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
                     0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
                     0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL};
    auto rotr = [](uint64_t x, int n) { return (x >> n) | (x << (64 - n)); };
    std::vector<uint8_t> msg(data.begin(), data.end());
    uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    msg.push_back(0x80);
    while (msg.size() % 128 != 112) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(0);
    for (int i = 7; i >= 0; --i)
        msg.push_back(static_cast<uint8_t>(bits >> (8 * i)));
    for (std::size_t off = 0; off < msg.size(); off += 128) {
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = 0;
            for (int j = 0; j < 8; ++j)
                w[i] = (w[i] << 8) | msg[off + 8 * i + j];
        }
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^
                          (w[i - 15] >> 7);
            uint64_t s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^
                          (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint64_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5],
                 g = h[6], hh = h[7];
        for (int i = 0; i < 80; ++i) {
            uint64_t s1 = rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41);
            uint64_t ch = (e & f) ^ (~e & g);
            uint64_t t1 = hh + s1 + ch + k[i] + w[i];
            uint64_t s0 = rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 6; ++i)
        for (int j = 7; j >= 0; --j) {
            uint8_t byte = static_cast<uint8_t>(h[i] >> (8 * j));
            out.push_back(hex[byte >> 4]);
            out.push_back(hex[byte & 0xf]);
        }
    return out;
}

std::string function_hash(void* proto, std::string& error,
                          const Layout& layout) {
    std::string bytecode;
    if (!serialize_function(proto, nullptr, bytecode, error, false, layout))
        return {};
    return sha384_hex(bytecode);
}

namespace {

bool require_api(luau::BoundApi& api, State* L, const char* function) {
    if (api.gettop && api.pushlstring && api.raise && api.type &&
        api.pushvalue && api.settop)
        return true;
    (void)L;
    (void)function;
    return false;
}

int fail(luau::BoundApi& api, State* L, const std::string& message) {
    api.pushlstring(L, message.data(), message.size());
    return api.raise(L);
}

int arg_fail(luau::BoundApi& api, State* L, const char* function, int arg,
             const char* expected) {
    return fail(api, L, std::string(function) + ": argument #" +
                            std::to_string(arg) + ": " + expected +
                            " expected");
}

void push_string(luau::BoundApi& api, State* L, std::string_view text) {
    api.pushlstring(L, text.data(), text.size());
}

std::string check_string(luau::BoundApi& api, State* L, int index,
                         bool& ok) {
    ok = api.type(L, index) == luau::kTypeString && api.tolstring;
    if (!ok) return {};
    std::size_t size = 0;
    const char* text = api.tolstring(L, index, &size);
    return text ? std::string(text, size) : std::string{};
}

bool opt_bool(luau::BoundApi& api, State* L, int index, bool fallback) {
    int type = api.type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return fallback;
    return api.toboolean && api.toboolean(L, index) != 0;
}

bool push_value(luau::BoundApi& api, State* L, const Value& value,
                const Layout& layout) {
    if (value.tt == kTagNil) {
        api.pushnil(L);
        return true;
    }
    if (value.tt == kTagBoolean) {
        api.pushboolean(L, value.lo ? 1 : 0);
        return true;
    }
    if (value.tt == kTagNumber) {
        api.pushnumber(L, value_number(value));
        return true;
    }
    if (value.tt < 0 || value.tt > 10) return false;
    if (api.checkstack && !api.checkstack(L, 1)) return false;
    Value* top = read_at<Value*>(L, layout.state_top);
    Value* last = read_at<Value*>(L, layout.state_stack_last);
    if (!aligned(top, 16) || !aligned(last, 16) || top >= last) return false;
    *top = value;
    write_at<Value*>(L, layout.state_top, top + 1);
    return true;
}

void* closure_at(State* L, int index, const Layout& layout) {
    Value value;
    if (!debug_runtime::stack_value(L, index, value, layout) ||
        value.tt != kTagFunction)
        return nullptr;
    void* closure =
        reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo));
    if (!aligned(closure) || gc_tt(closure, layout) != kTagFunction ||
        read_at<uint8_t>(closure, layout.closure_is_c) > 1)
        return nullptr;
    return closure;
}

bool require_lclosure(luau::BoundApi& api, State* L, const char* function,
                      int index, void*& closure, void*& proto,
                      const Layout& layout) {
    closure = closure_at(L, index, layout);
    if (!closure) {
        arg_fail(api, L, function, index, "function");
        return false;
    }
    if (read_at<uint8_t>(closure, layout.closure_is_c) != 0) {
        fail(api, L, std::string(function) + ": Luau function expected");
        return false;
    }
    proto = read_at<void*>(closure, layout.closure_proto);
    if (!is_proto(proto, layout)) {
        fail(api, L, std::string(function) + ": Luau function expected");
        return false;
    }
    return true;
}

int registry_ref(luau::BoundApi& api, State* L, int index) {
    if (!api.ref) return -1;
    api.pushvalue(L, index);
    return api.ref(L, -1);
}

void release_ref(luau::BoundApi& api, State* L, int ref) {
    if (L && ref >= 0 && api.unref) api.unref(L, ref);
}

}

Runtime::Runtime(luau::BoundApi& api, Layout layout)
    : api_(api), layout_(layout), debug_(api, layout) {}

Runtime::~Runtime() = default;

int Runtime::disassemble(State* L) {
    if (!require_api(api_, L, "disassemble")) return 0;
    void* closure = nullptr;
    void* proto = nullptr;
    if (!require_lclosure(api_, L, "disassemble", 1, closure, proto, layout_))
        return 0;
    bool show_constants = false;
    bool show_lines = false;
    if (api_.type(L, 2) == luau::kTypeTable && api_.getfield) {
        api_.getfield(L, 2, "ShowConstants");
        show_constants = opt_bool(api_, L, -1, false);
        api_.settop(L, -2);
        api_.getfield(L, 2, "ShowLines");
        show_lines = opt_bool(api_, L, -1, false);
        api_.settop(L, -2);
    } else {
        show_constants = opt_bool(api_, L, 2, false);
    }
    std::string out;
    std::string error;
    if (!disassemble_proto(proto, show_constants, show_lines, out, error,
                           layout_))
        return fail(api_, L, "disassemble: " + error);
    push_string(api_, L, out);
    return 1;
}

int Runtime::getfunctionbytecode(State* L) {
    if (!require_api(api_, L, "getfunctionbytecode")) return 0;
    void* closure = nullptr;
    void* proto = nullptr;
    if (!require_lclosure(api_, L, "getfunctionbytecode", 1, closure, proto,
                          layout_))
        return 0;
    std::string out;
    std::string error;
    if (!serialize_function(proto, nullptr, out, error, false, layout_))
        return fail(api_, L, "getfunctionbytecode: " + error);
    push_string(api_, L, out);
    return 1;
}

int Runtime::getfunctionhash(State* L) {
    if (!require_api(api_, L, "getfunctionhash")) return 0;
    void* closure = nullptr;
    void* proto = nullptr;
    if (!require_lclosure(api_, L, "getfunctionhash", 1, closure, proto,
                          layout_))
        return 0;
    std::string error;
    std::string hash = function_hash(proto, error, layout_);
    if (hash.empty()) return fail(api_, L, "getfunctionhash: " + error);
    push_string(api_, L, hash);
    return 1;
}

Runtime::SavedProto Runtime::capture_proto(void* proto) const {
    SavedProto saved;
    saved.header[0] = read_at<uint8_t>(proto, layout_.proto_maxstacksize);
    saved.header[1] = read_at<uint8_t>(proto, layout_.proto_numparams);
    saved.header[2] = read_at<uint8_t>(proto, layout_.proto_is_vararg);
    saved.header[3] = read_at<uint8_t>(proto, layout_.proto_nups);
    saved.source = read_at<void*>(proto, layout_.proto_source);
    saved.debugname = read_at<void*>(proto, layout_.proto_debugname);
    saved.constants = read_at<const Value*>(proto, layout_.proto_constants);
    saved.code = read_at<const uint32_t*>(proto, layout_.proto_code);
    saved.children = read_at<void* const*>(proto, layout_.proto_children);
    saved.sizep = read_at<uint32_t>(proto, layout_.proto_sizep);
    saved.sizek = read_at<uint32_t>(proto, layout_.proto_sizek);
    saved.linedefined = read_at<int32_t>(proto, layout_.proto_linedefined);
    saved.sizecode = read_at<uint32_t>(proto, layout_.proto_sizecode);
    return saved;
}

void Runtime::apply_proto(void* proto, const SavedProto& saved) {
    write_at<uint8_t>(proto, layout_.proto_maxstacksize, saved.header[0]);
    write_at<uint8_t>(proto, layout_.proto_numparams, saved.header[1]);
    write_at<uint8_t>(proto, layout_.proto_is_vararg, saved.header[2]);
    write_at<uint8_t>(proto, layout_.proto_nups, saved.header[3]);
    write_at<void*>(proto, layout_.proto_source, saved.source);
    write_at<void*>(proto, layout_.proto_debugname, saved.debugname);
    write_at<const Value*>(proto, layout_.proto_constants, saved.constants);
    write_at<const uint32_t*>(proto, layout_.proto_code, saved.code);
    write_at<void* const*>(proto, layout_.proto_children, saved.children);
    write_at<uint32_t>(proto, layout_.proto_sizep, saved.sizep);
    write_at<uint32_t>(proto, layout_.proto_sizek, saved.sizek);
    write_at<int32_t>(proto, layout_.proto_linedefined, saved.linedefined);
    write_at<uint32_t>(proto, layout_.proto_sizecode, saved.sizecode);
}

int Runtime::hookproto(State* L) {
    if (!require_api(api_, L, "hookproto")) return 0;
    void* target_closure = nullptr;
    void* target = nullptr;
    void* replacement_closure = nullptr;
    void* replacement = nullptr;
    if (!require_lclosure(api_, L, "hookproto", 1, target_closure, target,
                          layout_))
        return 0;
    if (!require_lclosure(api_, L, "hookproto", 2, replacement_closure,
                          replacement, layout_))
        return 0;
    if (target == replacement)
        return fail(api_, L, "hookproto: cannot hook a proto with itself");
    ProtoView view;
    std::string error;
    if (!debug_runtime::read_proto(replacement, view, error, layout_))
        return fail(api_, L, "hookproto: " + error);
    auto existing = hooks_.find(target);
    if (existing == hooks_.end()) {
        SavedProto saved = capture_proto(target);
        saved.original_ref = registry_ref(api_, L, 1);
        saved.replacement_ref = registry_ref(api_, L, 2);
        hooks_.emplace(target, saved);
    } else {
        release_ref(api_, L, existing->second.replacement_ref);
        existing->second.replacement_ref = registry_ref(api_, L, 2);
    }
    apply_proto(target, capture_proto(replacement));
    if (api_.objbarrier) {
        api_.objbarrier(L, target, const_cast<Value*>(view.constants));
        for (uint32_t i = 0; i < view.sizep; ++i)
            api_.objbarrier(L, target, view.children[i]);
    }
    api_.pushvalue(L, 1);
    return 1;
}

int Runtime::restoreproto(State* L) {
    if (!require_api(api_, L, "restoreproto")) return 0;
    void* closure = nullptr;
    void* proto = nullptr;
    if (!require_lclosure(api_, L, "restoreproto", 1, closure, proto,
                          layout_))
        return 0;
    auto it = hooks_.find(proto);
    if (it == hooks_.end())
        return fail(api_, L, "restoreproto: proto is not hooked");
    SavedProto saved = it->second;
    hooks_.erase(it);
    apply_proto(proto, saved);
    release_ref(api_, L, saved.original_ref);
    release_ref(api_, L, saved.replacement_ref);
    api_.pushboolean(L, 1);
    return 1;
}

int Runtime::isprotohooked(State* L) {
    if (!require_api(api_, L, "isprotohooked")) return 0;
    void* closure = closure_at(L, 1, layout_);
    bool hooked = false;
    if (closure && read_at<uint8_t>(closure, layout_.closure_is_c) == 0) {
        void* proto = read_at<void*>(closure, layout_.closure_proto);
        hooked = hooks_.count(proto) != 0;
    }
    api_.pushboolean(L, hooked ? 1 : 0);
    return 1;
}

int Runtime::getconstant(State* L) { return debug_.getconstant(L); }
int Runtime::getconstants(State* L) { return debug_.getconstants(L); }
int Runtime::setconstant(State* L) { return debug_.setconstant(L); }
int Runtime::getproto(State* L) { return debug_.getproto(L); }
int Runtime::getprotos(State* L) { return debug_.getprotos(L); }
int Runtime::getstack(State* L) { return debug_.getstack(L); }
int Runtime::getgc(State* L) { return debug_.getgc(L); }

void Runtime::reset(State* L) {
    for (auto& [proto, saved] : hooks_) {
        (void)proto;
        release_ref(api_, L, saved.original_ref);
        release_ref(api_, L, saved.replacement_ref);
    }
    hooks_.clear();
}

namespace {

struct GcCollect {
    std::vector<Value> values;
    int32_t wanted_tt = 0;
    const Layout* layout = nullptr;
};

void gc_visit(void* context, void* object) {
    auto* collect = static_cast<GcCollect*>(context);
    if (!collect || !object ||
        collect->values.size() >= debug_runtime::kMaxGcObjects)
        return;
    if (gc_tt(object, *collect->layout) != collect->wanted_tt) return;
    Value value;
    value.lo = reinterpret_cast<uintptr_t>(object);
    value.tt = collect->wanted_tt;
    collect->values.push_back(value);
}

struct FilterOptions {
    bool has_name = false;
    std::string name;
    bool has_hash = false;
    std::string hash;
    bool ignore_executor = false;
    int constants_index = 0;
    int upvalues_index = 0;
    int keys_index = 0;
    int values_index = 0;
    int metatable_index = 0;
};

bool read_options(luau::BoundApi& api, State* L, FilterOptions& options) {
    if (api.type(L, 2) == luau::kTypeNone ||
        api.type(L, 2) == luau::kTypeNil)
        return true;
    if (api.type(L, 2) != luau::kTypeTable || !api.getfield) return false;
    auto field = [&](const char* name) {
        api.getfield(L, 2, name);
        int index = api.gettop(L);
        if (api.type(L, index) == luau::kTypeNil) {
            api.settop(L, -2);
            return 0;
        }
        return index;
    };
    if (int index = field("Name")) {
        bool ok = false;
        options.name = check_string(api, L, index, ok);
        options.has_name = ok;
        api.settop(L, -2);
    }
    if (int index = field("Hash")) {
        bool ok = false;
        options.hash = check_string(api, L, index, ok);
        options.has_hash = ok;
        api.settop(L, -2);
    }
    if (int index = field("IgnoreExecutor")) {
        options.ignore_executor = opt_bool(api, L, index, false);
        api.settop(L, -2);
    }
    options.constants_index = field("Constants");
    options.upvalues_index = field("Upvalues");
    options.keys_index = field("Keys");
    options.values_index = field("Values");
    options.metatable_index = field("Metatable");
    return true;
}

bool values_equal(luau::BoundApi& api, State* L, const Value& left,
                  int right_index, const Layout& layout) {
    Value right;
    if (debug_runtime::stack_value(L, right_index, right, layout)) {
        if (left.tt != right.tt) return false;
        if (left.tt == kTagString) {
            return tstring_view(reinterpret_cast<const void*>(
                                    static_cast<uintptr_t>(left.lo)),
                                layout) ==
                   tstring_view(reinterpret_cast<const void*>(
                                    static_cast<uintptr_t>(right.lo)),
                                layout);
        }
        if (left.tt == kTagNumber)
            return value_number(left) == value_number(right);
        return left.lo == right.lo && left.extra == right.extra;
    }
    if (!api.equal || !push_value(api, L, left, layout)) return false;
    bool equal = api.equal(L, -1, right_index) != 0;
    api.settop(L, -2);
    return equal;
}

bool subset_matches(luau::BoundApi& api, State* L, int options_index,
                    const std::vector<Value>& candidates,
                    const Layout& layout) {
    if (!options_index) return true;
    if (api.type(L, options_index) != luau::kTypeTable || !api.rawgeti)
        return false;
    for (int i = 1;; ++i) {
        api.rawgeti(L, options_index, i);
        if (api.type(L, -1) == luau::kTypeNil) {
            api.settop(L, -2);
            return true;
        }
        bool found = false;
        for (const Value& candidate : candidates) {
            if (values_equal(api, L, candidate, -1, layout)) {
                found = true;
                break;
            }
        }
        api.settop(L, -2);
        if (!found) return false;
    }
}

bool metatable_matches(luau::BoundApi& api, State* L, const Value& value,
                       int options_index, const Layout& layout) {
    if (!options_index) return true;
    if (!api.getmetatable || !push_value(api, L, value, layout))
        return false;
    bool has = api.getmetatable(L, -1) != 0;
    bool matches = false;
    if (has) {
        matches = api.rawequal && api.rawequal(L, -1, options_index) != 0;
        api.settop(L, -2);
    }
    api.settop(L, -2);
    return matches;
}

}

int Runtime::filtergc(State* L) {
    if (!require_api(api_, L, "filtergc")) return 0;
    bool ok = false;
    std::string type = check_string(api_, L, 1, ok);
    if (!ok) return arg_fail(api_, L, "filtergc", 1, "string");
    int32_t wanted_tt = 0;
    if (type == "function") wanted_tt = kTagFunction;
    else if (type == "table") wanted_tt = kTagTable;
    else if (type == "thread") wanted_tt = kTagThread;
    else if (type == "userdata") wanted_tt = kTagUserdata;
    else
        return fail(api_, L,
                    "filtergc: expected 'function', 'table', 'thread' or "
                    "'userdata'");
    if (!api_.visitgc || !api_.createtable || !api_.rawseti)
        return fail(api_, L, "filtergc: Luau API is not bound");
    FilterOptions options;
    if (!read_options(api_, L, options))
        return arg_fail(api_, L, "filtergc", 2, "table");
    bool return_one = opt_bool(api_, L, 3, false);

    GcCollect collect;
    collect.wanted_tt = wanted_tt;
    collect.layout = &layout_;
    api_.visitgc(L, &collect, &gc_visit);

    std::vector<Value> matches;
    for (const Value& value : collect.values) {
        void* object =
            reinterpret_cast<void*>(static_cast<uintptr_t>(value.lo));
        bool match = true;
        if (wanted_tt == kTagFunction) {
            bool is_c =
                read_at<uint8_t>(object, layout_.closure_is_c) != 0;
            if (options.ignore_executor && is_c) match = false;
            void* proto =
                is_c ? nullptr
                     : read_at<void*>(object, layout_.closure_proto);
            if (match && options.has_name) {
                std::string name;
                if (proto && is_proto(proto, layout_)) {
                    ProtoView view;
                    std::string error;
                    if (debug_runtime::read_proto(proto, view, error,
                                                  layout_) &&
                        view.debugname)
                        name = view.debugname;
                }
                match = name == options.name;
            }
            if (match && options.has_hash) {
                std::string error;
                match = proto && is_proto(proto, layout_) &&
                        function_hash(proto, error, layout_) == options.hash;
            }
            if (match && options.constants_index) {
                std::vector<Value> constants;
                std::string error;
                match = proto &&
                        debug_runtime::proto_constants(proto, constants,
                                                       error, layout_) &&
                        subset_matches(api_, L, options.constants_index,
                                       constants, layout_);
            }
            if (match && options.upvalues_index) {
                match = false;
                if (api_.getupvalue && push_value(api_, L, value, layout_)) {
                    std::vector<Value> upvalues;
                    for (int i = 1; i <= 255; ++i) {
                        if (!api_.getupvalue(L, -1, i)) break;
                        Value upvalue;
                        if (debug_runtime::stack_value(L, -1, upvalue,
                                                       layout_))
                            upvalues.push_back(upvalue);
                        api_.settop(L, -2);
                    }
                    api_.settop(L, -2);
                    match = subset_matches(api_, L, options.upvalues_index,
                                           upvalues, layout_);
                }
            }
        } else if (wanted_tt == kTagTable) {
            if (options.keys_index || options.values_index) {
                std::vector<Value> keys;
                std::vector<Value> values;
                if (api_.next && push_value(api_, L, value, layout_)) {
                    api_.pushnil(L);
                    while (api_.next(L, -2)) {
                        Value key;
                        Value entry;
                        if (debug_runtime::stack_value(L, -2, key, layout_))
                            keys.push_back(key);
                        if (debug_runtime::stack_value(L, -1, entry,
                                                       layout_))
                            values.push_back(entry);
                        api_.settop(L, -2);
                    }
                    api_.settop(L, -2);
                }
                match = subset_matches(api_, L, options.keys_index, keys,
                                       layout_) &&
                        subset_matches(api_, L, options.values_index, values,
                                       layout_);
            }
            if (match)
                match = metatable_matches(api_, L, value,
                                          options.metatable_index, layout_);
        } else {
            match = metatable_matches(api_, L, value,
                                      options.metatable_index, layout_);
        }
        if (match) {
            matches.push_back(value);
            if (return_one) break;
        }
    }

    if (return_one) {
        if (matches.empty() || !push_value(api_, L, matches[0], layout_))
            api_.pushnil(L);
        return 1;
    }
    api_.createtable(L, static_cast<int>(matches.size()), 0);
    int table = api_.gettop(L);
    int at = 1;
    for (const Value& value : matches) {
        if (push_value(api_, L, value, layout_))
            api_.rawseti(L, table, at++);
    }
    return 1;
}

namespace {

struct Entry {
    const char* name;
    luau::CFunction fn;
};

const Entry kEntries[] = {
    {"disassemble", &lua_disassemble},
    {"getfunctionbytecode", &lua_getfunctionbytecode},
    {"getfunctionhash", &lua_getfunctionhash},
    {"hookproto", &lua_hookproto},
    {"restoreproto", &lua_restoreproto},
    {"isprotohooked", &lua_isprotohooked},
    {"filtergc", &lua_filtergc},
    {"getconstant", &lua_proto_getconstant},
    {"getconstants", &lua_proto_getconstants},
    {"setconstant", &lua_proto_setconstant},
    {"getproto", &lua_proto_getproto},
    {"getprotos", &lua_proto_getprotos},
    {"getstack", &lua_proto_getstack},
    {"getgc", &lua_proto_getgc},
};

void publish(luau::BoundApi& api, State* L, int table, const Entry& entry) {
    api.pushcclosurek(L, entry.fn, entry.name, 0, nullptr);
    api.setfield(L, table, entry.name);
}

std::atomic<Runtime*>& shared_slot() {
    static std::atomic<Runtime*> slot{nullptr};
    return slot;
}

int dispatch(State* L, int (Runtime::*method)(State*)) {
    Runtime* runtime = shared_runtime();
    if (!runtime) return 0;
    return (runtime->*method)(L);
}

}

void Runtime::install(State* L, int table_index) {
    if (!api_.pushcclosurek || !api_.setfield) return;
    set_shared_runtime(this);
    int table = table_index < 0 ? api_.gettop(L) + table_index + 1
                                : table_index;
    for (const Entry& entry : kEntries) publish(api_, L, table, entry);
}

void Runtime::install_globals(State* L) {
    if (!api_.pushcclosurek || !api_.setfield) return;
    set_shared_runtime(this);
    for (const Entry& entry : kEntries)
        publish(api_, L, luau::kGlobalsIndex, entry);
}

void set_shared_runtime(Runtime* runtime) { shared_slot().store(runtime); }
Runtime* shared_runtime() { return shared_slot().load(); }

int lua_disassemble(State* L) { return dispatch(L, &Runtime::disassemble); }
int lua_getfunctionbytecode(State* L) {
    return dispatch(L, &Runtime::getfunctionbytecode);
}
int lua_getfunctionhash(State* L) {
    return dispatch(L, &Runtime::getfunctionhash);
}
int lua_hookproto(State* L) { return dispatch(L, &Runtime::hookproto); }
int lua_restoreproto(State* L) {
    return dispatch(L, &Runtime::restoreproto);
}
int lua_isprotohooked(State* L) {
    return dispatch(L, &Runtime::isprotohooked);
}
int lua_filtergc(State* L) { return dispatch(L, &Runtime::filtergc); }
int lua_proto_getconstant(State* L) {
    return dispatch(L, &Runtime::getconstant);
}
int lua_proto_getconstants(State* L) {
    return dispatch(L, &Runtime::getconstants);
}
int lua_proto_setconstant(State* L) {
    return dispatch(L, &Runtime::setconstant);
}
int lua_proto_getproto(State* L) { return dispatch(L, &Runtime::getproto); }
int lua_proto_getprotos(State* L) {
    return dispatch(L, &Runtime::getprotos);
}
int lua_proto_getstack(State* L) { return dispatch(L, &Runtime::getstack); }
int lua_proto_getgc(State* L) { return dispatch(L, &Runtime::getgc); }

}
