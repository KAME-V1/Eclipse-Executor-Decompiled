#pragma once

#include "debug_runtime.h"
#include "luau_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace r744::executor_proto {

using Layout = debug_runtime::Layout;
using ProtoView = debug_runtime::ProtoView;
using Value = debug_runtime::Value;

inline constexpr std::array<uint8_t, 256> kOpcodeDecode = {
    252, 201, 102, 194, 132, 67,  116, 86,  68,  27,  120, 244, 156, 213,
    254, 34,  22,  160, 202, 28,  224, 153, 247, 141, 6,   41,  229, 204,
    167, 133, 98,  134, 62,  171, 82,  95,  105, 221, 80,  199, 255, 73,
    142, 174, 40,  37,  88,  155, 114, 118, 210, 146, 112, 179, 211, 51,
    61,  12,  220, 42,  60,  223, 70,  47,  25,  32,  96,  235, 188, 77,
    123, 14,  79,  69,  138, 242, 250, 117, 113, 243, 131, 89,  200, 190,
    172, 20,  52,  195, 226, 237, 165, 115, 212, 154, 185, 64,  232, 111,
    59,  124, 248, 84,  50,  193, 196, 217, 43,  143, 139, 145, 191, 85,  56,
    147, 150, 30,  122, 38,  10,  90,  97,  187, 121, 76,  183, 197, 15,
    91,  110, 239, 162, 215, 74,  189, 24,  206, 17,  71,  16,  209, 57,
    53,  225, 94,  184, 169, 219, 166, 175, 9,   87,  198, 230, 231, 144,
    137, 149, 39,  46,  93,  44,  63,  236, 21,  4,   240, 176, 148, 203,
    3,   182, 129, 208, 161, 0,   99,  58,  83,  109, 19,  180, 23,  48,
    2,   130, 192, 92,  119, 170, 75,  29,  101, 18,  218, 103, 227, 163,
    157, 245, 181, 65,  159, 100, 127, 78,  177, 5,   152, 135, 104, 8,
    207, 158, 108, 249, 54,  31,  55,  228, 126, 26,  107, 36,  205, 35,
    168, 233, 81,  251, 13,  238, 49,  246, 72,  128, 241, 136, 140, 106,
    253, 222, 1,   7,   173, 216, 186, 33,  45,  11,  234, 66,  125, 164,
    151, 214, 178,
};
static_assert(kOpcodeDecode.size() == 256);

inline constexpr uint8_t kMaxCanonicalOpcode = 0x5e;
inline constexpr uint8_t kImportOpcode = 0x0c;
inline constexpr std::size_t kMaxProtoTree = 0x2000;
inline constexpr std::size_t kMaxSerializedSize = 0x800000;

uint8_t canonical_opcode(uint8_t native_opcode);
uint8_t native_opcode(uint8_t canonical);
const char* opcode_name(uint8_t canonical);
bool opcode_has_aux(uint8_t canonical);

bool decode_proto_code(const ProtoView& view, const uint8_t* opcode_table,
                       std::vector<uint32_t>& code,
                       std::vector<int64_t>& import_slots,
                       std::string& error);

bool collect_protos(void* root, std::vector<void*>& out, std::string& error,
                    const Layout& layout = {});

bool serialize_function(void* proto, const uint8_t* opcode_table,
                        std::string& out, std::string& error,
                        bool native_opcodes = false,
                        const Layout& layout = {});

bool disassemble_proto(void* proto, bool show_constants, bool show_lines,
                       std::string& out, std::string& error,
                       const Layout& layout = {});

std::string function_hash(void* proto, std::string& error,
                          const Layout& layout = {});
std::string sha384_hex(std::string_view data);

class Runtime {
public:
    explicit Runtime(luau::BoundApi& api, Layout layout = {});
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    int disassemble(State* L);
    int getfunctionbytecode(State* L);
    int getfunctionhash(State* L);
    int hookproto(State* L);
    int restoreproto(State* L);
    int isprotohooked(State* L);
    int filtergc(State* L);

    int getconstant(State* L);
    int getconstants(State* L);
    int setconstant(State* L);
    int getproto(State* L);
    int getprotos(State* L);
    int getstack(State* L);
    int getgc(State* L);

    void install(State* L, int table_index);
    void install_globals(State* L);

    void reset(State* L);
    std::size_t hooked_count() const { return hooks_.size(); }
    const Layout& layout() const { return layout_; }

private:
    struct SavedProto {
        uint8_t header[4] = {};
        void* source = nullptr;
        void* debugname = nullptr;
        const Value* constants = nullptr;
        const uint32_t* code = nullptr;
        void* const* children = nullptr;
        uint32_t sizep = 0;
        uint32_t sizek = 0;
        int32_t linedefined = -1;
        uint32_t sizecode = 0;
        int original_ref = -1;
        int replacement_ref = -1;
    };

    void apply_proto(void* proto, const SavedProto& saved);
    SavedProto capture_proto(void* proto) const;

    luau::BoundApi& api_;
    Layout layout_;
    debug_runtime::Runtime debug_;
    std::unordered_map<void*, SavedProto> hooks_;
};

void set_shared_runtime(Runtime* runtime);
Runtime* shared_runtime();

int lua_disassemble(State* L);
int lua_getfunctionbytecode(State* L);
int lua_getfunctionhash(State* L);
int lua_hookproto(State* L);
int lua_restoreproto(State* L);
int lua_isprotohooked(State* L);
int lua_filtergc(State* L);
int lua_proto_getconstant(State* L);
int lua_proto_getconstants(State* L);
int lua_proto_setconstant(State* L);
int lua_proto_getproto(State* L);
int lua_proto_getprotos(State* L);
int lua_proto_getstack(State* L);
int lua_proto_getgc(State* L);

}
