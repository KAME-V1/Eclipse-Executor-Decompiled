#pragma once

#include "editor_render.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace r744::platform {

struct EmojiGlyph {
    int width = 0;
    int height = 0;
    int offset_x = 0;
    int offset_y = 0;
    float advance = 0.0f;
    bool colored = false;
    std::vector<std::uint8_t> pixels;
};

bool store_premultiplied(const std::uint8_t* src, int width, int height, int stride,
                         int offset_x, int offset_y, EmojiGlyph& out);
bool decode_emoji_buffer(const std::uint8_t* data, std::size_t size, EmojiGlyph& out);

}

namespace r744::ui {

enum class EmojiUse : int { Draw = 0, Measure = 1 };

using EmojiDrawer =
    std::function<bool(char32_t codepoint, float size_px, platform::EmojiGlyph& out)>;

void set_emoji_drawer(EmojiDrawer drawer);
void set_emoji_advance_per_em(float advance);
float emoji_advance_per_em();

bool emoji_contains(char32_t codepoint);
char32_t emoji_glyph_index(char32_t codepoint);
bool emoji_is_zero_advance(char32_t codepoint);
float emoji_advance(char32_t codepoint, float size_px);

struct MergedGlyph {
    bool valid = false;
    bool colored = false;
    char32_t codepoint = 0;
    ImVec2 uv_min{0.0f, 0.0f};
    ImVec2 uv_max{0.0f, 0.0f};
    ImVec2 size{0.0f, 0.0f};
    ImVec2 offset{0.0f, 0.0f};
    float advance = 0.0f;
};

bool merge_emoji(ImFontAtlas& atlas, float size_px, float scale, EmojiUse use);
bool emoji_glyph(ImFontAtlas& atlas, char32_t codepoint, float size_px, float scale,
                 MergedGlyph& out);
void reset_glyph_atlas(ImFontAtlas& atlas);

float measure_merged_text(std::string_view text, float scale = 1.0f);
void draw_merged_text(ImDrawList* draw_list, ImVec2 pos, ImU32 col, std::string_view text,
                      float scale = 1.0f);
void draw_merged_text(ImFontAtlas& atlas, ImDrawList* draw_list, ImVec2 pos, ImU32 col,
                      std::string_view text, float scale = 1.0f);

struct GlyphAtlasStats {
    int merge_configs = 0;
    int packed_glyphs = 0;
    bool artwork_baked = false;
    int artwork_width = 0;
    int artwork_height = 0;
};

GlyphAtlasStats glyph_atlas_stats();

}

namespace ui {

enum class KeyKind : int { Normal = 0, Primary = 1, Danger = 2, Ghost = 3 };

enum class Icon : int {
    Eclipse = 0,
    Terminal,
    Close,
    Play,
    RunCopied,
    Paste,
    Rename,
    Trash,
    Plus,
    Search,
    Key,
    External,
    Swoosh,
    Folder,
    File,
    Back,
    None,
};

struct KeyStyle {
    float height = 36.0f;
    float padding_x = 16.0f;
    float rounding = 10.0f;
    float icon_size = 16.0f;
    float gap = 8.0f;
    float text_scale = 1.0f;
    ImU32 text_col = 0;
    ImU32 fill_col = 0;
    ImU32 border_col = 0;
};

struct Press {
    bool hovered = false;
    bool held = false;
    bool clicked = false;
    float anim = 0.0f;
};

void SetAlphaMul(float alpha);
float AlphaMul();
void SetDensity(float density);
float Density();

Press Behave(const char* id, ImVec2 min, ImVec2 max);
void DrawIcon(ImDrawList* draw_list, Icon icon, ImVec2 center, float size, ImU32 col);

void DropShadow(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                ImVec2 offset, float spread, float alpha);
void FillGradient(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                  ImVec4 top, ImVec4 bottom);
void EdgeBand(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
              ImVec4 color, bool top_only);
void RecordGlass(ImVec2 min, ImVec2 max, float rounding);
std::vector<ImVec4> GlassRects();
void ClearGlassRects();

void Panel(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding);
void Glass(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding);

bool RegisterArt(const char* path);
bool RegisterArtPixels(const char* name, int width, int height,
                       const std::uint8_t* rgba, int stride = 0);
bool BakeArt(ImFontAtlas& atlas);
bool BakeArt();
bool ArtBaked();
ImVec2 ArtSize();

constexpr int kArtFit = 1;
constexpr int kArtNoAlphaMul = 2;
void DrawArtwork(ImDrawList* draw_list, ImVec2 min, ImVec2 max, float rounding,
                 int flags = 0);

float KeyWidth(const char* label, Icon icon, const KeyStyle& style);
bool KeyButton(const char* id, ImVec2 pos, float width, KeyKind kind, const char* label,
               Icon icon, const KeyStyle& style);

struct TabRowResult {
    bool clicked = false;
    bool close_clicked = false;
    bool hovered = false;
    bool close_hovered = false;
    explicit operator bool() const { return clicked; }
};

TabRowResult TabRow(const char* id, ImVec2 min, ImVec2 max, const char* label,
                    bool active, const char* badge, bool closable);

}
