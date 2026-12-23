#include "luau_runtime.h"

#include "crash_handler.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace r744::luau {
namespace {

constexpr BoundEntry kBoundEntries[] = {
    {"place_callback_entries", "onGameLoaded", 0x2412edc, {0xff,0x43,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf6,0x57,0x03,0xa9,0xf4,0x4f,0x04,0xa9}},
    {"place_callback_entries", "onGameLeaveBegin", 0x2a41f3c, {0x01,0x01,0x00,0xb4,0xe3,0x03,0x01,0xaa,0x61,0xdb,0xfe,0xf0,0x21,0x48,0x0c,0x91}},
    {"teleport_handler_entries", "doTeleport", 0x5944de0, {0xfd,0x7b,0xba,0xa9,0xfc,0x6f,0x01,0xa9,0xfa,0x67,0x02,0xa9,0xf8,0x5f,0x03,0xa9}},
    {"teleport_handler_entries", "submitTeleport", 0x4af235c, {0xfd,0x7b,0xba,0xa9,0xfc,0x6f,0x01,0xa9,0xfa,0x67,0x02,0xa9,0xf8,0x5f,0x03,0xa9}},
    {"engine_entries", "getfield", 0x2276ff8, {0xff,0x43,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf6,0x57,0x03,0xa9,0xf4,0x4f,0x04,0xa9}},
    {"engine_entries", "type", 0x2276cfc, {0xfd,0x7b,0xbf,0xa9,0xfd,0x03,0x00,0x91,0x3f,0x04,0x00,0x71,0x0b,0x01,0x00,0x54}},
    {"engine_entries", "checkstack", 0x23bfc58, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf5,0x13,0x00,0xf9,0xf4,0x4f,0x03,0xa9}},
    {"engine_entries", "pushvalue", 0x227611c, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"engine_entries", "pushnil", 0x2278700, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x09,0x20,0x43,0xa9}},
    {"engine_entries", "pushstring", 0x2276b88, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_entries", "tostring", 0x235c754, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_entries", "createtable", 0x2276e10, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_entries", "setmetatable", 0x2277d30, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x3f,0x04,0x00,0x71}},
    {"engine_entries", "setfenv", 0x31b8764, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x3f,0x04,0x00,0x71}},
    {"engine_entries", "rawrun", 0x2275210, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_entries", "destroy", 0x31d1630, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x01,0x20,0x40,0xf9}},
    {"engine_entries", "breakthread", 0x31c1284, {0x09,0xf0,0x40,0x79,0x0a,0xf4,0x40,0x79,0xe8,0x03,0x00,0xaa,0x3f,0x01,0x0a,0x6b}},
    {"engine_entries", "userthread", 0x2353c94, {0xfd,0x7b,0xbc,0xa9,0xf7,0x0b,0x00,0xf9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"engine_entries", "script_context_resume", 0x23595b8, {0xfd,0x7b,0xbb,0xa9,0xfc,0x67,0x01,0xa9,0xf8,0x5f,0x02,0xa9,0xf6,0x57,0x03,0xa9}},
    {"chunk_entries", "scriptcontextstate", 0x23557d0, {0xfd,0x7b,0xbf,0xa9,0xfd,0x03,0x00,0x91,0xbd,0x64,0xf5,0x97,0x08,0x0c,0x40,0xf9}},
    {"chunk_entries", "chunkcontextfor", 0x23557ec, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x01,0xaa}},
    {"chunk_entries", "attachchunkcontext", 0x2358a80, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x02,0xaa}},
    {"library_entries", "pushnumber", 0x22781ec, {0xe8,0x0f,0x1e,0xfc,0xfd,0xfb,0x00,0xa9,0xf3,0x0f,0x00,0xf9,0xfd,0x23,0x00,0x91}},
    {"library_entries", "pushboolean", 0x235ec88, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x09,0x20,0x43,0xa9}},
    {"library_entries", "tonumber", 0x23ba8b8, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf4,0x4f,0x03,0xa9,0xfd,0x83,0x00,0x91}},
    {"library_entries", "raise", 0x31b8140, {0xfd,0x7b,0xbf,0xa9,0xfd,0x03,0x00,0x91,0x41,0x00,0x80,0x52,0x6d,0x9a,0xd4,0x97}},
    {"library_entries", "rawget", 0x2276c50, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"library_entries", "rawset", 0x227e124, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "getmetatable", 0x2277e34, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"library_entries", "next", 0x23c0bbc, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"library_entries", "setreadonly", 0x22779c4, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x02,0x2a}},
    {"library_entries", "getreadonly", 0x23b9ba4, {0xfd,0x7b,0xbf,0xa9,0xfd,0x03,0x00,0x91,0x3f,0x04,0x00,0x71,0x4b,0x01,0x00,0x54}},
    {"library_entries", "rawequal", 0x31b82d8, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "equal", 0x31b83c4, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "protectedcall", 0x23575bc, {0xfd,0x7b,0xba,0xa9,0xfb,0x0b,0x00,0xf9,0xfa,0x67,0x02,0xa9,0xf8,0x5f,0x03,0xa9}},
    {"library_entries", "pcallyieldable", 0x23bef10, {0xff,0x43,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf5,0x1b,0x00,0xf9,0xf4,0x4f,0x04,0xa9}},
    {"library_entries", "callframe", 0x23747fc, {0xe3,0x03,0x1f,0x2a,0x01,0x00,0x00,0x14,0xfd,0x7b,0xbb,0xa9,0xf9,0x0b,0x00,0xf9}},
    {"library_entries", "getfenv", 0x2360d4c, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"library_entries", "pushthread", 0x22807e8, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x08,0x08,0x40,0x39}},
    {"library_entries", "coroyield", 0x415ad40, {0x08,0x1c,0x40,0xf9,0x09,0x10,0x40,0xf9,0x08,0x01,0x09,0xcb,0x01,0xfd,0x44,0xd3}},
    {"library_entries", "coroisyieldable", 0x415ad54, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x00,0xaa}},
    {"library_entries", "getinfo", 0x235c8a8, {0xe8,0x0f,0x19,0xfc,0xfd,0x7b,0x01,0xa9,0xfc,0x6f,0x02,0xa9,0xfa,0x67,0x03,0xa9}},
    {"library_entries", "getupvalue", 0x31b8f08, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "xmove", 0x23f6ab4, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "newlclosure", 0x23578a0, {0xfd,0x7b,0xbc,0xa9,0xf7,0x0b,0x00,0xf9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "visitgc", 0x31ba3ec, {0xfd,0x7b,0xbc,0xa9,0xf8,0x5f,0x01,0xa9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "newuserdata", 0x23bdf34, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "clonelclosure", 0x23be000, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x0c,0x40,0xf9}},
    {"library_entries", "setupvalue", 0x31b90d4, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "objbarrier", 0x2662540, {0x00,0x0c,0x40,0xf9,0x08,0xa4,0x40,0x39,0x08,0x05,0x00,0x51,0x1f,0x09,0x00,0x71}},
    {"library_entries", "pushinstance", 0x227fd84, {0xff,0xc3,0x00,0xd1,0xfd,0x7b,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x43,0x00,0x91}},
    {"library_entries", "instancecachekey", 0x227fb50, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x01,0xaa}},
    {"library_entries", "weaklock", 0x29edfa4, {0x3f,0x23,0x03,0xd5,0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "sharedrelease", 0x1c39b98, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x13,0x04,0x40,0xf9}},
    {"library_entries", "coreload", 0x2356308, {0xff,0xc3,0x02,0xd1,0xfd,0x7b,0x06,0xa9,0xfa,0x67,0x07,0xa9,0xf8,0x5f,0x08,0xa9}},
    {"library_entries", "instanceindex", 0x23bbcbc, {0x01,0x00,0x00,0x14,0xff,0x03,0x05,0xd1,0xfd,0x7b,0x0e,0xa9,0xfc,0x7b,0x00,0xf9}},
    {"library_entries", "objectshared", 0x20d8b7c, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf4,0x4f,0x03,0xa9,0xfd,0x83,0x00,0x91}},
    {"library_entries", "instancenewindex", 0x2405178, {0x01,0x00,0x00,0x14,0xff,0x03,0x04,0xd1,0xfd,0x7b,0x0b,0xa9,0xf9,0x63,0x00,0xf9}},
    {"library_entries", "propertyread", 0x23bce48, {0xea,0x0f,0x1a,0xfc,0xe9,0x23,0x01,0x6d,0xfd,0x7b,0x02,0xa9,0xfc,0x5f,0x03,0xa9}},
    {"library_entries", "propertywrite", 0x23ca660, {0xff,0x43,0x06,0xd1,0xe8,0x9b,0x00,0xfd,0xfd,0xfb,0x13,0xa9,0xfc,0xa7,0x00,0xf9}},
    {"library_entries", "variantread", 0x235f4c4, {0xff,0x83,0x04,0xd1,0xe8,0x5b,0x00,0xfd,0xfd,0x7b,0x0c,0xa9,0xfc,0x6f,0x0d,0xa9}},
    {"library_entries", "capabilities", 0x20d20dc, {0x08,0x00,0x40,0xb9,0x08,0x05,0x00,0x51,0x1f,0x31,0x00,0x71,0xa8,0x00,0x00,0x54}},
    {"library_entries", "signalraise", 0x5562910, {0xff,0x03,0x02,0xd1,0xfd,0x7b,0x04,0xa9,0xf7,0x2b,0x00,0xf9,0xf6,0x57,0x06,0xa9}},
    {"library_entries", "fpstarget", 0x212c7d8, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x48,0x80,0x02,0xf0}},
    {"library_entries", "capabilityholder", 0x235d3ac, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "threadcontext", 0x6485264, {0x21,0x00,0x80,0x52,0xb6,0x4e,0x15,0x17,0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9}},
    {"library_entries", "threadcontextstate", 0x2363880, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x00,0xaa}},
    {"library_entries", "threadcontextalloc", 0x2353c94, {0xfd,0x7b,0xbc,0xa9,0xf7,0x0b,0x00,0xf9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "proximitytrigger", 0x48d65b8, {0xfd,0x7b,0xbc,0xa9,0xfc,0x0b,0x00,0xf9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"library_entries", "proximityend", 0x48d6ae8, {0xff,0xc3,0x01,0xd1,0xfd,0x7b,0x04,0xa9,0xf5,0x2b,0x00,0xf9,0xf4,0x4f,0x06,0xa9}},
    {"library_entries", "namecallatom", 0x244721c, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x14,0x04,0x40,0xf9}},
    {"library_entries", "newinstanceuserdata", 0x412c404, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x88,0x45,0x01,0xd0}},
    {"library_entries", "variantstoreint32", 0x1c6eeec, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"library_entries", "makethreadreference", 0x23f9abc, {0xff,0x03,0x02,0xd1,0xfd,0x7b,0x05,0xa9,0xf5,0x33,0x00,0xf9,0xf4,0x4f,0x07,0xa9}},
    {"library_entries", "destroythreadreference", 0x1d21258, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x00,0xaa}},
    {"session_object_entries", "instance_new", 0x23c9730, {0xff,0x83,0x03,0xd1,0xfd,0x7b,0x08,0xa9,0xfb,0x4b,0x00,0xf9,0xfa,0x67,0x0a,0xa9}},
    {"session_object_entries", "tostring", 0x415a280, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x21,0x00,0x80,0x52}},
    {"session_object_entries", "service_provider", 0x21553b0, {0x80,0x02,0x00,0xb4,0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91}},
    {"session_object_entries", "workspace", 0x2195a4c, {0xfd,0x7b,0xbf,0xa9,0xfd,0x03,0x00,0x91,0x57,0xfe,0xfe,0x97,0x60,0x00,0x00,0xb4}},
    {"session_object_entries", "push_singleton", 0x2280468, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0xf3,0x03,0x00,0xaa}},
    {"session_object_entries", "enum_opener", 0x2280430, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x01,0x4c,0x02,0xf0}},
    {"engine_library_entries", "Color3.new", 0x23e1ccc, {0xff,0xc3,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf9,0x1b,0x00,0xf9,0xf8,0x5f,0x04,0xa9}},
    {"engine_library_entries", "Color3.fromRGB", 0x23c9618, {0xff,0xc3,0x01,0xd1,0xe8,0x13,0x00,0xfd,0xfd,0xfb,0x02,0xa9,0xf9,0x1f,0x00,0xf9}},
    {"engine_library_entries", "Vector2.new", 0x23bf914, {0xff,0x83,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf9,0x13,0x00,0xf9,0xf8,0x5f,0x03,0xa9}},
    {"engine_library_entries", "Vector3.new", 0x4109638, {0xff,0xc3,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf9,0x1b,0x00,0xf9,0xf8,0x5f,0x04,0xa9}},
    {"engine_library_entries", "CFrame.new", 0x2404c00, {0xff,0x43,0x02,0xd1,0xfd,0x7b,0x05,0xa9,0xf8,0x5f,0x06,0xa9,0xf6,0x57,0x07,0xa9}},
    {"engine_library_entries", "require", 0x235efa4, {0xff,0x83,0x05,0xd1,0xfd,0x7b,0x12,0xa9,0xfc,0x5f,0x13,0xa9,0xf6,0x57,0x14,0xa9}},
    {"engine_member_entries", "instance_namecall", 0x2473cb4, {0xff,0x83,0x03,0xd1,0xfd,0x7b,0x0a,0xa9,0xf8,0x5f,0x0b,0xa9,0xf6,0x57,0x0c,0xa9}},
    {"engine_member_entries", "signal_index", 0x23c55d4, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x41,0x00,0x80,0x52}},
    {"engine_member_entries", "enums_index", 0x2374974, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x41,0x00,0x80,0x52}},
    {"engine_member_entries", "enum_index", 0x2374c40, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_member_entries", "enum_item_index", 0x23e3e40, {0xfd,0x7b,0xbd,0xa9,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"engine_member_entries", "vector2_index", 0x412435c, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf5,0x13,0x00,0xf9,0xf4,0x4f,0x03,0xa9}},
    {"engine_member_entries", "vector2_opener", 0x227a5f0, {0xff,0x83,0x02,0xd1,0xfd,0x7b,0x07,0xa9,0xf5,0x43,0x00,0xf9,0xf4,0x4f,0x09,0xa9}},
    {"engine_member_entries", "color3_index", 0x4122b2c, {0xff,0x03,0x01,0xd1,0xfd,0x7b,0x01,0xa9,0xf5,0x13,0x00,0xf9,0xf4,0x4f,0x03,0xa9}},
    {"engine_member_entries", "color3_opener", 0x227aa70, {0xff,0x83,0x02,0xd1,0xfd,0x7b,0x07,0xa9,0xf5,0x43,0x00,0xf9,0xf4,0x4f,0x09,0xa9}},
    {"task_entries", "synchronize", 0x4145c94, {0xff,0x03,0x02,0xd1,0xfd,0x7b,0x05,0xa9,0xf6,0x57,0x06,0xa9,0xf4,0x4f,0x07,0xa9}},
    {"task_entries", "desynchronize", 0x4145e14, {0xff,0x03,0x02,0xd1,0xfd,0x7b,0x05,0xa9,0xf6,0x57,0x06,0xa9,0xf4,0x4f,0x07,0xa9}},
    {"task_entries", "defer", 0x2462374, {0xff,0x83,0x04,0xd1,0xfd,0x7b,0x0d,0xa9,0xfc,0x73,0x00,0xf9,0xf8,0x5f,0x0f,0xa9}},
    {"task_entries", "spawn", 0x23f671c, {0xff,0x83,0x02,0xd1,0xfd,0x7b,0x07,0xa9,0xf6,0x57,0x08,0xa9,0xf4,0x4f,0x09,0xa9}},
    {"task_entries", "delay", 0x240de50, {0xff,0x43,0x02,0xd1,0xfd,0x7b,0x05,0xa9,0xf7,0x33,0x00,0xf9,0xf6,0x57,0x07,0xa9}},
    {"task_entries", "wait", 0x25d5378, {0xff,0x83,0x01,0xd1,0xfd,0x7b,0x03,0xa9,0xf6,0x57,0x04,0xa9,0xf4,0x4f,0x05,0xa9}},
    {"task_entries", "cancel", 0x25f277c, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x21,0x00,0x80,0x52}},
    {"profiles_core", "profile0", 0x2274f88, {0xfd,0x7b,0xbd,0xa9,0xf6,0x57,0x01,0xa9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"profiles_core", "profile1", 0x31d16ac, {0xfd,0x7b,0xbe,0xa9,0xf3,0x0b,0x00,0xf9,0xfd,0x03,0x00,0x91,0x08,0x0c,0x40,0xf9}},
    {"profiles_core", "profile2", 0x2356308, {0xff,0xc3,0x02,0xd1,0xfd,0x7b,0x06,0xa9,0xfa,0x67,0x07,0xa9,0xf8,0x5f,0x08,0xa9}},
    {"profiles_core", "profile3", 0x235c26c, {0x78,0x31,0x15,0x14,0xf5,0x0b,0x00,0xf9,0xf4,0x4f,0x02,0xa9,0xfd,0x03,0x00,0x91}},
    {"profiles_core", "profile4", 0x2275fc0, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x21,0xe2,0x84,0x12}},
    {"profiles_core", "profile5", 0x2277920, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x21,0x17,0xff,0xf0}},
    {"profiles_core", "profile6", 0x2276d68, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x1c,0x40,0xf9}},
    {"profiles_core", "profile7", 0x2275d9c, {0xe9,0x23,0xbb,0x6d,0xfd,0x7b,0x01,0xa9,0xf7,0x13,0x00,0xf9,0xf6,0x57,0x03,0xa9}},
    {"profiles_core", "profile8", 0x2277348, {0xfd,0x7b,0xbc,0xa9,0xf8,0x5f,0x01,0xa9,0xf6,0x57,0x02,0xa9,0xf4,0x4f,0x03,0xa9}},
    {"profiles_core", "profile9", 0x22761f8, {0xff,0x43,0x01,0xd1,0xfd,0x7b,0x02,0xa9,0xf6,0x57,0x03,0xa9,0xf4,0x4f,0x04,0xa9}},
    {"profiles_core", "profile10", 0x2353b34, {0xfd,0x7b,0xbe,0xa9,0xf4,0x4f,0x01,0xa9,0xfd,0x03,0x00,0x91,0x08,0x0c,0x40,0xf9}},
};

template <typename Fn>
void bind_as(Fn& slot, uintptr_t address) {
    slot = reinterpret_cast<Fn>(address);
}

}

std::span<const BoundEntry> bound_entries() { return kBoundEntries; }

bool BoundApi::stack_ready() const {
    return gettop && settop && pushvalue && type && tolstring && pushnil &&
           pushnumber && pushlstring && pushstring && pushboolean &&
           pushcclosurek && createtable && getfield && setfield && rawget &&
           rawset && rawgeti && rawseti && pcall && raise && ref &&
           setmetatable;
}

bool BoundApi::load_ready() const {
    return coreload && setfenv && newthread && resume;
}

bool bind_bound_api(uintptr_t base, const PrologueCheck& verify, BoundApi& api,
                    std::string& error) {
    if (!base) {
        error = "libroblox base address is null";
        return false;
    }
    api.image_base = base;
    for (const BoundEntry& entry : kBoundEntries) {
        uintptr_t address = base + entry.offset;
        if (verify && !verify(address, entry)) {
            error = std::string("prologue mismatch for bound entry ") + entry.name;
            return false;
        }
        std::string_view table = entry.table;
        std::string_view name = entry.name;
        if (table == "profiles_core") {
            int index = std::atoi(entry.name + 7);
            if (index >= 0 && index < 11) api.profile_core[index] = reinterpret_cast<void*>(address);
            if (index == 2) bind_as(api.coreload, address);
            continue;
        }
        if (name == "getfield") bind_as(api.getfield, address);
        else if (name == "type") bind_as(api.type, address);
        else if (name == "checkstack") bind_as(api.checkstack, address);
        else if (name == "pushvalue") bind_as(api.pushvalue, address);
        else if (name == "pushnil") bind_as(api.pushnil, address);
        else if (name == "pushstring") bind_as(api.pushlstring, address);  
        else if (name == "createtable") bind_as(api.createtable, address);
        else if (name == "setmetatable") bind_as(api.setmetatable, address);
        else if (name == "setfenv") bind_as(api.setfenv, address);
        else if (name == "rawrun") bind_as(api.rawrun, address);
        else if (name == "destroy") bind_as(api.destroy, address);
        else if (name == "breakthread") bind_as(api.breakthread, address);
        else if (name == "userthread") api.userthread_internal = reinterpret_cast<void*>(address);
        else if (name == "script_context_resume") api.script_context_resume_internal = reinterpret_cast<void*>(address);
        else if (name == "scriptcontextstate") api.scriptcontextstate_internal = reinterpret_cast<void*>(address);
        else if (name == "chunkcontextfor") api.chunkcontextfor_internal = reinterpret_cast<void*>(address);
        else if (name == "attachchunkcontext") api.attachchunkcontext_internal = reinterpret_cast<void*>(address);
        else if (name == "pushnumber") bind_as(api.pushnumber, address);
        else if (name == "pushboolean") bind_as(api.pushboolean, address);
        else if (name == "tonumber") bind_as(api.tonumberx, address);
        else if (name == "raise") bind_as(api.raise, address);
        else if (name == "rawget") bind_as(api.rawget, address);
        else if (name == "rawset") bind_as(api.rawset, address);
        else if (name == "getmetatable") bind_as(api.getmetatable, address);
        else if (name == "next") bind_as(api.next, address);
        else if (name == "setreadonly") bind_as(api.setreadonly, address);
        else if (name == "getreadonly") bind_as(api.getreadonly, address);
        else if (name == "rawequal") bind_as(api.rawequal, address);
        else if (name == "equal") bind_as(api.equal, address);
        else if (name == "protectedcall") bind_as(api.pcall, address);
        else if (name == "pcallyieldable") bind_as(api.pcallyieldable, address);
        else if (name == "callframe") api.callframe = reinterpret_cast<void*>(address);
        else if (name == "getfenv") bind_as(api.getfenv, address);
        else if (name == "pushthread") bind_as(api.pushthread, address);
        else if (name == "coroyield") {   }
        else if (name == "coroisyieldable") {   }
        else if (name == "getinfo") bind_as(api.getinfo, address);
        else if (name == "getupvalue") bind_as(api.getupvalue, address);
        else if (name == "setupvalue") bind_as(api.setupvalue, address);
        else if (name == "xmove") bind_as(api.xmove, address);
        else if (name == "newlclosure") bind_as(api.newlclosure, address);
        else if (name == "visitgc") bind_as(api.visitgc, address);
        else if (name == "newuserdata") bind_as(api.newuserdata, address);
        else if (name == "clonelclosure") bind_as(api.clonelclosure, address);
        else if (name == "objbarrier") bind_as(api.objbarrier, address);
        else if (name == "pushinstance") bind_as(api.pushinstance, address);
        else if (name == "instancecachekey") bind_as(api.instancecachekey, address);
        else if (name == "weaklock") api.weaklock = reinterpret_cast<void*>(address);
        else if (name == "sharedrelease") api.sharedrelease = reinterpret_cast<void*>(address);
        else if (name == "coreload") bind_as(api.coreload, address);
        else if (name == "instanceindex") bind_as(api.instanceindex, address);
        else if (name == "objectshared") api.objectshared = reinterpret_cast<void*>(address);
        else if (name == "instancenewindex") bind_as(api.instancenewindex, address);
        else if (name == "propertyread") api.propertyread = reinterpret_cast<void*>(address);
        else if (name == "propertywrite") api.propertywrite = reinterpret_cast<void*>(address);
        else if (name == "variantread") api.variantread = reinterpret_cast<void*>(address);
        else if (name == "capabilities") bind_as(api.capabilities, address);
        else if (name == "signalraise") bind_as(api.signalraise, address);
        else if (name == "fpstarget") bind_as(api.fpstarget, address);
        else if (name == "capabilityholder") bind_as(api.capabilityholder, address);
        else if (name == "threadcontext") bind_as(api.threadcontext, address);
        else if (name == "threadcontextstate") api.threadcontextstate = reinterpret_cast<void*>(address);
        else if (name == "threadcontextalloc") api.userthread_internal = reinterpret_cast<void*>(address);
        else if (name == "proximitytrigger") api.proximitytrigger = reinterpret_cast<void*>(address);
        else if (name == "proximityend") api.proximityend = reinterpret_cast<void*>(address);
        else if (name == "namecallatom") bind_as(api.namecallatom, address);
        else if (name == "newinstanceuserdata") api.newinstanceuserdata = reinterpret_cast<void*>(address);
        else if (name == "variantstoreint32") api.variantstoreint32 = reinterpret_cast<void*>(address);
        else if (name == "makethreadreference") bind_as(api.makethreadreference, address);
        else if (name == "destroythreadreference") bind_as(api.destroythreadreference, address);
        else if (name == "instance_new") api.instance_new = reinterpret_cast<void*>(address);
        else if (name == "service_provider") api.service_provider = reinterpret_cast<void*>(address);
        else if (name == "workspace") api.workspace = reinterpret_cast<void*>(address);
        else if (name == "push_singleton") api.push_singleton = reinterpret_cast<void*>(address);
        else if (name == "enum_opener") api.enum_opener = reinterpret_cast<void*>(address);
        else if (name == "instance_namecall") api.instance_namecall = reinterpret_cast<void*>(address);
        else if (name == "signal_index") api.signal_index = reinterpret_cast<void*>(address);
        else if (name == "enums_index") api.enums_index = reinterpret_cast<void*>(address);
        else if (name == "enum_index") api.enum_index = reinterpret_cast<void*>(address);
        else if (name == "enum_item_index") api.enum_item_index = reinterpret_cast<void*>(address);
        else if (name == "vector2_index") api.vector2_index = reinterpret_cast<void*>(address);
        else if (name == "vector2_opener") api.vector2_opener = reinterpret_cast<void*>(address);
        else if (name == "color3_index") api.color3_index = reinterpret_cast<void*>(address);
        else if (name == "color3_opener") api.color3_opener = reinterpret_cast<void*>(address);
        else if (name == "onGameLoaded") api.on_game_loaded = reinterpret_cast<void*>(address);
        else if (name == "onGameLeaveBegin") api.on_game_leave_begin = reinterpret_cast<void*>(address);
        else if (name == "doTeleport") api.do_teleport = reinterpret_cast<void*>(address);
        else if (name == "submitTeleport") api.submit_teleport = reinterpret_cast<void*>(address);
        else if (table == "task_entries") {
            static const char* order[] = {"synchronize", "desynchronize", "defer",
                                          "spawn", "delay", "wait", "cancel"};
            for (int i = 0; i < 7; ++i)
                if (name == order[i]) api.task_fn[i] = reinterpret_cast<void*>(address);
        } else if (table == "engine_library_entries") {
            static const char* order[] = {"Color3.new", "Color3.fromRGB", "Vector2.new",
                                          "Vector3.new", "CFrame.new", "require"};
            for (int i = 0; i < 6; ++i)
                if (name == order[i]) api.engine_library_fn[i] = reinterpret_cast<void*>(address);
        }
    }
    if (!api.coreload || !api.capabilities || !api.capabilityholder) {
        error = "core bound entries are missing after bind";
        return false;
    }
    error.clear();
    return true;
}

bool looks_like_bytecode(std::string_view data) {
    if (data.size() < 2) return false;
    uint8_t version = static_cast<uint8_t>(data[0]);
    if (!((version >= 3 && version <= 14) || version == kBytecodeVersion))
        return false;
    std::size_t checked = std::min<std::size_t>(data.size(), 4096);
    for (std::size_t i = 1; i < checked; ++i) {
        unsigned char c = static_cast<unsigned char>(data[i]);
        if (c < 0x09 || (c > 0x0d && c < 0x20) || c == 0x7f) return true;
    }
    return false;
}

std::string bytecode_error(std::string_view bytecode) {
    if (bytecode.empty()) return "empty bytecode";
    if (bytecode[0] != 0) return "";
    return std::string(bytecode.substr(1));
}

CompileResult Compiler::compile(std::string_view source, int optimization_level) {
    if (!fn_) return {"", "Luau compiler is not linked in this build"};
    if (source.empty()) return {"", "source is empty"};
    if (source.size() > (16u << 20)) return {"", "source exceeds size limit"};
    if (looks_like_bytecode(source))
        return {"", "bytecode cannot be compiled as source"};
    std::string key(source);
    key.push_back(static_cast<char>('0' + std::clamp(optimization_level, 0, 2)));
    {
        std::lock_guard lock(mutex_);
        auto it = cache_.find(key);
        if (it != cache_.end()) return {it->second, ""};
    }
    CompileOptions options;
    options.optimization_level = std::clamp(optimization_level, 0, 2);
    options.debug_level = 1;
    options.type_info_level = 1;
    std::size_t out_size = 0;
    char* raw = nullptr;
    try {
        raw = fn_(source.data(), source.size(), &options, &out_size);
    } catch (...) {
        return {"", "Luau compiler failed"};
    }
    if (!raw || out_size == 0) {
        std::free(raw);
        return {"", "Luau compiler returned no bytecode"};
    }
    std::string bytecode(raw, out_size);
    std::free(raw);
    std::string error = bytecode_error(bytecode);
    if (!error.empty()) return {"", error};
    {
        std::lock_guard lock(mutex_);
        if (cache_.size() >= 128 ||
            cache_bytes_ + key.size() + bytecode.size() > (32u << 20)) {
            cache_.clear();
            cache_bytes_ = 0;
        }
        cache_bytes_ += key.size() + bytecode.size();
        cache_.emplace(std::move(key), bytecode);
    }
    return {bytecode, ""};
}

void Compiler::clear_cache() {
    std::lock_guard lock(mutex_);
    cache_.clear();
    cache_bytes_ = 0;
}

bool Runtime::submit(std::string_view source, uint64_t& ticket, std::string& error) {
    std::lock_guard lock(mutex_);
    if (!accepting_) {
        error = "executor is not accepting work";
        return false;
    }
    if (queue_.size() >= kMaxQueueJobs) {
        error = "script queue limit reached";
        return false;
    }
    if (source.size() > (16u << 20)) {
        error = "script exceeds size limit";
        return false;
    }
    ticket = next_ticket_++;
    queue_.push_back(Job{ticket, std::string(source), "=Eclipse"});
    error.clear();
    return true;
}

std::size_t Runtime::queued() const {
    std::lock_guard lock(mutex_);
    return queue_.size();
}

void Runtime::clear_queue() {
    std::vector<Waiter> dropped;
    {
        std::lock_guard lock(mutex_);
        queue_.clear();
        dropped.swap(waiters_);
    }
    State* session = session_state_.load();
    if (session && api_.unref)
        for (const Waiter& waiter : dropped)
            if (waiter.ref >= 0) api_.unref(session, waiter.ref);
}

void Runtime::reset_session() {
    prepared_.store(false);
    clear_queue();
    session_state_.store(nullptr);
}

bool Runtime::prepare_session(State* L, std::string& error) {
    if (!L) {
        error = "no Roblox Luau state";
        return false;
    }
    if (prepared_.load() && session_state_.load() == L) return true;
    crash::note("execute_stage", "prepare_session");
    elevate_thread(L);
    int saved_top = api_.gettop ? api_.gettop(L) : 0;
    if (api_.checkstack && !api_.checkstack(L, 64)) {
        error = "Luau stack cannot grow for environment installation";
        return false;
    }
    bool installed = !hooks_.install_environment ||
                     hooks_.install_environment(L);
    if (api_.settop) api_.settop(L, saved_top);
    if (!installed) {
        error = "executor environment installation failed";
        return false;
    }
    crash::note("execute_stage", "session_prepared");
    session_state_.store(L);
    prepared_.store(true);
    error.clear();
    return true;
}

void Runtime::set_thread_identity(State* L, int identity) {
    if (!L) return;
    if (identity < 0 || identity > kExecutorIdentity) return;
    void* extra = *reinterpret_cast<void**>(reinterpret_cast<char*>(L) + 0x60);
    if (!extra) return;
    uint64_t caps = identity == kExecutorIdentity
                        ? ~uint64_t{0}
                        : ((api_.capabilities ? api_.capabilities(&identity) : 0) |
                           ~uint64_t{0xff});
    void* holder = api_.capabilityholder ? api_.capabilityholder(L) : nullptr;
    if (holder) {
        *reinterpret_cast<int*>(holder) = identity;
        *reinterpret_cast<uint64_t*>(reinterpret_cast<char*>(holder) + 0x28) = caps;
    }
    if (api_.threadcontextstate && api_.image_base) {
        using ThreadContextState = void* (*)(void*);
        void* other = reinterpret_cast<ThreadContextState>(api_.threadcontextstate)(
            reinterpret_cast<void*>(api_.image_base + 0x6b2f2c8));
        if (other && other != holder) {
            *reinterpret_cast<int*>(other) = identity;
            *reinterpret_cast<uint64_t*>(reinterpret_cast<char*>(other) + 0x28) = caps;
        }
    }
    *reinterpret_cast<int*>(reinterpret_cast<char*>(extra) + 0x78) = identity;
    *reinterpret_cast<uint64_t*>(reinterpret_cast<char*>(extra) + 0x40) = caps;
}

int Runtime::thread_identity(State* L) const {
    if (!L) return -1;
    void* extra = *reinterpret_cast<void**>(reinterpret_cast<char*>(L) + 0x60);
    if (!extra) return -1;
    return *reinterpret_cast<int*>(reinterpret_cast<char*>(extra) + 0x78);
}

bool Runtime::owns_thread(State* L) const {
    return L && prepared_.load() &&
           thread_identity(L) == kExecutorIdentity;
}

bool Runtime::load_bytecode(State* L, std::string_view bytecode,
                            std::string_view chunkname, int env_index,
                            std::string& error) {
    if (!L) {
        error = "no Roblox Luau state";
        return false;
    }
    if (!api_.coreload) {
        error = "Roblox coreload entry is not bound";
        return false;
    }
    if (bytecode.empty() || bytecode.size() > (64u << 20)) {
        error = "bytecode size is invalid";
        return false;
    }
    {
        uint8_t version = static_cast<uint8_t>(bytecode[0]);
        if (version != 0 &&
            !((version >= 3 && version <= 14) ||
              version == kBytecodeVersion)) {
            error = "unsupported bytecode version";
            return false;
        }
    }
    if (env_index < 0 ||
        (api_.gettop && env_index > api_.gettop(L))) {
        error = "environment index is out of range";
        return false;
    }
    if (chunkname.size() > kMaxChunkName) {
        error = "chunk name exceeds limit";
        return false;
    }
    std::string embedded = bytecode_error(bytecode);
    if (!embedded.empty()) {
        error = embedded;
        return false;
    }
    std::string name(chunkname);
    int status = api_.coreload(L, name.c_str(), bytecode.data(), bytecode.size(), env_index);
    if (status != kOk) {
        error = stack_error(L);
        if (error.empty()) error = "coreload failed";
        return false;
    }
    error.clear();
    return true;
}

bool Runtime::load_source(State* L, std::string_view source,
                          std::string_view chunkname, int env_index,
                          std::string& error) {
    CompileResult compiled = compiler_.compile(source);
    if (!compiled.ok()) {
        error = compiled.error;
        return false;
    }
    return load_bytecode(L, compiled.bytecode, chunkname, env_index, error);
}

CompileResult Runtime::dump_bytecode(std::string_view source, int optimization_level) {
    return compiler_.compile(source, optimization_level);
}

std::string Runtime::stack_error(State* L) const {
    if (!api_.tolstring || !api_.gettop || api_.gettop(L) == 0) return "";
    std::size_t len = 0;
    const char* text = api_.tolstring(L, -1, &len);
    if (!text) return "";
    std::string error(text, len);
    if (api_.settop) api_.settop(L, -2);
    return error;
}

JobResult Runtime::run_job(State* L, const Job& job) {
    JobResult result;
    result.ticket = job.ticket;
    if (!api_.newthread || !api_.resume || !api_.gettop || !api_.settop) {
        result.error = "engine is not installed";
        return result;
    }
    crash::note("execute_stage", "run_job_newthread");
    int saved_top = api_.gettop(L);
    if (api_.checkstack) api_.checkstack(L, 4);
    State* child = api_.newthread(L);
    if (!child) {
        api_.settop(L, saved_top);
        result.error = "could not create child thread";
        return result;
    }
    int child_ref = api_.ref ? api_.ref(L, -1) : -1;
    api_.settop(L, saved_top);
    if (api_.userthread_internal &&
        !*reinterpret_cast<void**>(reinterpret_cast<char*>(child) + 0x60) &&
        *reinterpret_cast<void**>(reinterpret_cast<char*>(L) + 0x60)) {
        using ThreadContextAlloc = void (*)(State*, State*);
        reinterpret_cast<ThreadContextAlloc>(api_.userthread_internal)(L, child);
    }
    elevate_thread(child);
    if (api_.checkstack) api_.checkstack(child, 4);
    std::string error;
    int env_index = 0;
    if (hooks_.push_environment) {
        if (!hooks_.push_environment(child, error)) {
            if (child_ref >= 0 && api_.unref) api_.unref(child, child_ref);
            result.error = error;
            return result;
        }
        env_index = api_.gettop(child);
    }
    crash::note("execute_stage", "run_job_load");
    bool loaded = load_source(child, job.source, job.chunkname, env_index,
                              error);
    if (env_index != 0 && loaded && api_.remove)
        api_.remove(child, env_index);
    else if (env_index != 0 && loaded && api_.replace)
        api_.replace(child, env_index);
    else if (env_index != 0 && !loaded)
        api_.settop(child, env_index - 1);
    if (!loaded) {
        if (child_ref >= 0 && api_.unref) api_.unref(child, child_ref);
        result.error = error;
        return result;
    }
    elevate_thread(child);
    crash::note("execute_stage", "run_job_resume");
    int status = api_.resume(child, L, 0);
    crash::note("execute_stage",
                status == kOk ? "run_job_done" : "run_job_yield_or_error");
    if (status == kYield) {
        result.yielded = true;
        park_waiter(child, job.ticket,
                    std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(16),
                    child_ref);
        return result;
    }
    result.ok = status == kOk;
    if (!result.ok) result.error = stack_error(child);
    if (child_ref >= 0 && api_.unref) api_.unref(child, child_ref);
    return result;
}

void Runtime::park_waiter(State* thread, uint64_t ticket,
                          std::chrono::steady_clock::time_point wake,
                          int ref) {
    if (!thread) return;
    std::lock_guard lock(mutex_);
    if (waiters_.size() >= 1024) return;
    waiters_.push_back(Waiter{thread, ticket, wake, ref});
}

int Runtime::resume_waiters(State* L, std::chrono::steady_clock::time_point deadline) {
    std::vector<Waiter> due;
    {
        std::lock_guard lock(mutex_);
        auto now = std::chrono::steady_clock::now();
        for (auto it = waiters_.begin(); it != waiters_.end();) {
            if (it->wake <= now) {
                due.push_back(*it);
                it = waiters_.erase(it);
            } else {
                ++it;
            }
        }
    }
    int resumed = 0;
    for (const Waiter& waiter : due) {
        if (std::chrono::steady_clock::now() >= deadline) {
            park_waiter(waiter.thread, waiter.ticket, waiter.wake,
                        waiter.ref);
            continue;
        }
        ++resumed;
        int status = api_.resume ? api_.resume(waiter.thread, L, 0) : kErrRun;
        if (status == kYield) {
            park_waiter(waiter.thread, waiter.ticket,
                        std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(16),
                        waiter.ref);
        } else {
            if (hooks_.publish) {
                JobResult result;
                result.ticket = waiter.ticket;
                result.ok = status == kOk;
                if (!result.ok) result.error = stack_error(waiter.thread);
                hooks_.publish(result);
            }
            if (waiter.ref >= 0 && api_.unref)
                api_.unref(waiter.thread, waiter.ref);
        }
    }
    return resumed;
}

int Runtime::drain(State* L, unsigned budget_ms) {
    if (!L) return 0;
    if (hooks_.is_foreign_thread && hooks_.is_foreign_thread(L)) return 0;
    std::string error;
    if (!prepare_session(L, error)) {
        crash::note("execute_stage", "prepare_failed: " + error);
        std::deque<Job> failed;
        {
            std::lock_guard lock(mutex_);
            failed.swap(queue_);
        }
        for (const Job& job : failed) {
            if (!hooks_.publish) break;
            JobResult result;
            result.ticket = job.ticket;
            result.error = error;
            hooks_.publish(result);
        }
        return static_cast<int>(failed.size());
    }
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(budget_ms);
    int ran = resume_waiters(L, deadline);
    while (std::chrono::steady_clock::now() < deadline) {
        Job job;
        {
            std::lock_guard lock(mutex_);
            if (queue_.empty()) break;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        JobResult result = run_job(L, job);
        ++ran;
        if (!result.yielded && hooks_.publish) hooks_.publish(result);
    }
    return ran;
}

int Runtime::own_tick_step(State* L, unsigned budget_ms) {
    return drain(L, budget_ms);
}

}
