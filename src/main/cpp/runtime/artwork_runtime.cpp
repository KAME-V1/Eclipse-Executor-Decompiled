#include "artwork_runtime.h"

#include "icon_artwork.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#ifdef __ANDROID__
#include <android/log.h>
#endif
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int kAtlasW = ImFontAtlas::kWidth;
constexpr int kAtlasH = ImFontAtlas::kHeight;
constexpr int kPackTop = ImFontAtlas::kFontHeight;
constexpr float kEmojiEm = 18.0f;
constexpr float kCharW = 9.0f;

float clamp01(float v) {
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}

void art_log(const char* what) {
    static std::atomic<int> lines{0};
    if (lines.fetch_add(1) >= 8) return;
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_WARN, "EclipseBootstrap", "artwork: %s", what);
#else
    std::fprintf(stderr, "EclipseBootstrap artwork: %s\n", what);
#endif
}

bool atlas_pixels_ready(const ImFontAtlas& atlas) {
    return atlas.pixels.size() >= std::size_t(kAtlasW) * kAtlasH * 4;
}

ImU32 with_alpha(ImU32 col, float mul) {
    std::uint32_t a = (col >> 24) & 0xffu;
    a = std::uint32_t(std::round(float(a) * clamp01(mul)));
    return (col & 0x00ffffffu) | (a << 24);
}

ImU32 vec4_col(ImVec4 c, float alpha_mul) {
    auto ch = [](float v) { return int(std::round(clamp01(v) * 255.0f)); };
    return IM_COL32(ch(c.x), ch(c.y), ch(c.z), int(std::round(clamp01(c.w * alpha_mul) * 255.0f)));
}

ImVec4 lerp4(ImVec4 a, ImVec4 b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
            a.w + (b.w - a.w) * t};
}

float rounded_inset(float rounding, float y_from_edge) {
    if (rounding <= 0.0f || y_from_edge >= rounding) return 0.0f;
    float dy = rounding - std::max(0.0f, y_from_edge);
    return rounding - std::sqrt(std::max(0.0f, rounding * rounding - dy * dy));
}

struct MergeConfig {
    float size_px = 0.0f;
    float scale = 0.0f;
    r744::ui::EmojiUse use = r744::ui::EmojiUse::Draw;
};

struct ArtSource {
    std::string path;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;
    bool baked = false;
    ImVec2 uv_min{0.0f, 0.0f};
    ImVec2 uv_max{0.0f, 0.0f};
    int baked_width = 0;
    int baked_height = 0;
};

struct AtlasState {
    ImFontAtlas* atlas = nullptr;
    int shelf_x = 4;
    int shelf_y = kPackTop;
    int shelf_h = 0;
    std::vector<MergeConfig> configs;
    std::map<std::uint64_t, r744::ui::MergedGlyph> glyphs;
    ArtSource art;
};

AtlasState& state() {
    static AtlasState s;
    return s;
}

float& alpha_mul_ref() {
    static float v = 1.0f;
    return v;
}

float& density_ref() {
    static float v = 1.0f;
    return v;
}

r744::ui::EmojiDrawer& drawer_ref() {
    static r744::ui::EmojiDrawer d;
    return d;
}

float& advance_per_em_ref() {
    static float v = 0.0f;
    return v;
}

void stamp_sentinel(ImFontAtlas& atlas) {
    if (!atlas_pixels_ready(atlas)) {
        art_log("atlas pixels missing; sentinel not stamped");
        return;
    }
    for (int y = kPackTop; y < kPackTop + 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            std::size_t i = (std::size_t(y) * kAtlasW + x) * 4;
            atlas.pixels[i] = atlas.pixels[i + 1] = atlas.pixels[i + 2] = 255;
            atlas.pixels[i + 3] = 255;
        }
    }
}

bool sentinel_ok(const ImFontAtlas& atlas) {
    if (!atlas_pixels_ready(atlas)) return false;
    std::size_t i = std::size_t(kPackTop) * kAtlasW * 4;
    return atlas.pixels[i] == 255 && atlas.pixels[i + 1] == 255 &&
           atlas.pixels[i + 2] == 255 && atlas.pixels[i + 3] == 255;
}

void reset_packer(ImFontAtlas& atlas, bool clear_pixels) {
    AtlasState& s = state();
    s.atlas = &atlas;
    s.shelf_x = 4;
    s.shelf_y = kPackTop;
    s.shelf_h = 0;
    s.glyphs.clear();
    s.art.baked = false;
    s.art.baked_width = 0;
    s.art.baked_height = 0;
    if (clear_pixels) {
        std::size_t begin = std::size_t(kPackTop) * kAtlasW * 4;
        if (atlas.pixels.size() > begin)
            std::fill(atlas.pixels.begin() + std::ptrdiff_t(begin), atlas.pixels.end(), 0);
    }
    stamp_sentinel(atlas);
    atlas.dirty = true;
}

void ensure_atlas(ImFontAtlas& atlas) {
    if (!atlas_pixels_ready(atlas)) atlas.build();
    if (!atlas_pixels_ready(atlas)) {
        art_log("atlas build produced no pixels; packer disabled");
        return;
    }
    AtlasState& s = state();
    if (s.atlas != &atlas || !sentinel_ok(atlas)) {
        bool same = s.atlas == &atlas;
        if (!same) s.configs.clear();
        art_log(same ? "packer reset: sentinel lost (atlas rebuilt?)"
                     : "packer reset: new atlas (surface recreated)");
        reset_packer(atlas, false);
    }
}

bool pack_rect(ImFontAtlas& atlas, int w, int h, int& out_x, int& out_y) {
    ensure_atlas(atlas);
    if (!atlas_pixels_ready(atlas)) return false;
    if (w <= 0 || h <= 0 || w > kAtlasW || h > kAtlasH - kPackTop) return false;
    AtlasState& s = state();
    int shelf_x = s.shelf_x;
    int shelf_y = s.shelf_y;
    int shelf_h = s.shelf_h;
    if (shelf_x < 0 || shelf_y < kPackTop || shelf_h < 0) {
        shelf_x = 4;
        shelf_y = kPackTop;
        shelf_h = 0;
    }
    if (shelf_x + w > kAtlasW) {
        shelf_y += shelf_h + 1;
        shelf_x = 0;
        shelf_h = 0;
    }
    if (shelf_y + h > kAtlasH) {
        art_log("pack_rect: artwork region full");
        return false;
    }
    out_x = shelf_x;
    out_y = shelf_y;
    s.shelf_x = shelf_x + w + 1;
    s.shelf_y = shelf_y;
    s.shelf_h = std::max(shelf_h, h);
    return true;
}

void blit(ImFontAtlas& atlas, int dx, int dy, const std::uint8_t* src, int w, int h,
          int stride) {
    if (!src || !atlas_pixels_ready(atlas) || dx < 0 || dy < kPackTop ||
        w <= 0 || h <= 0 || dx + w > kAtlasW || dy + h > kAtlasH ||
        stride < w * 4) {
        art_log("blit rejected: out of artwork region");
        return;
    }
    for (int y = 0; y < h; ++y) {
        std::uint8_t* dst = &atlas.pixels[(std::size_t(dy + y) * kAtlasW + dx) * 4];
        std::memcpy(dst, src + std::size_t(y) * stride, std::size_t(w) * 4);
    }
    atlas.dirty = true;
}

bool decode_bmp(const std::vector<std::uint8_t>& data, ArtSource& art) {
    if (data.size() < 54 || data[0] != 'B' || data[1] != 'M') return false;
    auto u16 = [&](std::size_t o) { return unsigned(data[o]) | (unsigned(data[o + 1]) << 8); };
    auto u32 = [&](std::size_t o) {
        return std::uint32_t(data[o]) | (std::uint32_t(data[o + 1]) << 8) |
               (std::uint32_t(data[o + 2]) << 16) | (std::uint32_t(data[o + 3]) << 24);
    };
    std::size_t offset = u32(10);
    int width = int(u32(18));
    int raw_height = int(u32(22));
    unsigned bpp = u16(28);
    std::int64_t abs_height =
        raw_height < 0 ? -std::int64_t(raw_height) : raw_height;
    if (width <= 0 || raw_height == 0 || width > 4096 || abs_height > 4096 ||
        (bpp != 24 && bpp != 32) || u32(30) != 0)
        return false;
    int height = int(abs_height);
    if (std::int64_t(width) * height > 4194304) return false;
    std::size_t row = ((std::size_t(width) * bpp + 31) / 32) * 4;
    if (offset + row * std::size_t(height) > data.size()) return false;
    art.width = width;
    art.height = height;
    art.pixels.assign(std::size_t(width) * height * 4, 255);
    for (int y = 0; y < height; ++y) {
        int src_y = raw_height > 0 ? height - 1 - y : y;
        const std::uint8_t* src = &data[offset + std::size_t(src_y) * row];
        std::uint8_t* dst = &art.pixels[std::size_t(y) * width * 4];
        for (int x = 0; x < width; ++x) {
            const std::uint8_t* p = src + std::size_t(x) * (bpp / 8);
            dst[x * 4] = p[2];
            dst[x * 4 + 1] = p[1];
            dst[x * 4 + 2] = p[0];
            dst[x * 4 + 3] = bpp == 32 ? p[3] : 255;
        }
    }
    return true;
}

bool decode_pnm(const std::vector<std::uint8_t>& data, ArtSource& art) {
    if (data.size() < 2 || data[0] != 'P' || (data[1] != '5' && data[1] != '6')) return false;
    bool color = data[1] == '6';
    std::size_t pos = 2;
    auto token = [&](int& out) {
        while (pos < data.size()) {
            if (data[pos] == '#') {
                while (pos < data.size() && data[pos] != '\n') ++pos;
            } else if (data[pos] == ' ' || data[pos] == '\t' || data[pos] == '\n' ||
                       data[pos] == '\r') {
                ++pos;
            } else {
                break;
            }
        }
        if (pos >= data.size() || data[pos] < '0' || data[pos] > '9') return false;
        out = 0;
        while (pos < data.size() && data[pos] >= '0' && data[pos] <= '9') {
            out = out * 10 + (data[pos++] - '0');
            if (out > 100000) return false;
        }
        return true;
    };
    int width = 0, height = 0, maxval = 0;
    if (!token(width) || !token(height) || !token(maxval)) return false;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 || maxval != 255 ||
        std::int64_t(width) * height > 4194304)
        return false;
    if (pos < data.size() && (data[pos] == ' ' || data[pos] == '\n' || data[pos] == '\r' ||
                              data[pos] == '\t'))
        ++pos;
    std::size_t need = std::size_t(width) * height * (color ? 3 : 1);
    if (pos + need > data.size()) return false;
    art.width = width;
    art.height = height;
    art.pixels.assign(std::size_t(width) * height * 4, 255);
    for (std::size_t i = 0; i < std::size_t(width) * height; ++i) {
        const std::uint8_t* p = &data[pos + i * (color ? 3 : 1)];
        art.pixels[i * 4] = p[0];
        art.pixels[i * 4 + 1] = color ? p[1] : p[0];
        art.pixels[i * 4 + 2] = color ? p[2] : p[0];
    }
    return true;
}

bool load_art_file(ArtSource& art) {
    if (art.path.empty()) return false;
    std::ifstream in(art.path, std::ios::binary);
    if (!in) return false;
    std::vector<std::uint8_t> data;
    char buf[16384];
    while (in) {
        in.read(buf, sizeof(buf));
        std::streamsize got = in.gcount();
        if (got <= 0) break;
        data.insert(data.end(), buf, buf + got);
        if (data.size() > 16777216) return false;
    }
    if (data.empty()) return false;
    return decode_bmp(data, art) || decode_pnm(data, art);
}

std::vector<std::uint8_t> downscale_premultiplied(const ArtSource& art, int dw, int dh) {
    if (dw <= 0 || dh <= 0 || art.width <= 0 || art.height <= 0 ||
        art.pixels.size() < std::size_t(art.width) * art.height * 4)
        return {};
    std::vector<std::uint8_t> out(std::size_t(dw) * dh * 4, 0);
    for (int y = 0; y < dh; ++y) {
        int y0 = y * art.height / dh;
        int y1 = std::max(y0 + 1, (y + 1) * art.height / dh);
        for (int x = 0; x < dw; ++x) {
            int x0 = x * art.width / dw;
            int x1 = std::max(x0 + 1, (x + 1) * art.width / dw);
            std::uint64_t sum[4] = {0, 0, 0, 0};
            std::uint64_t count = 0;
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const std::uint8_t* p =
                        &art.pixels[(std::size_t(sy) * art.width + sx) * 4];
                    sum[0] += std::uint64_t(p[0]) * p[3];
                    sum[1] += std::uint64_t(p[1]) * p[3];
                    sum[2] += std::uint64_t(p[2]) * p[3];
                    sum[3] += p[3];
                    ++count;
                }
            }
            std::uint8_t* dst = &out[(std::size_t(y) * dw + x) * 4];
            if (count && sum[3]) {
                dst[0] = std::uint8_t(sum[0] / (count * 255));
                dst[1] = std::uint8_t(sum[1] / (count * 255));
                dst[2] = std::uint8_t(sum[2] / (count * 255));
                dst[3] = std::uint8_t(sum[3] / count);
            }
        }
    }
    return out;
}

char32_t decode_utf8(std::string_view text, std::size_t& pos) {
    if (pos >= text.size()) return 0;
    unsigned char c = static_cast<unsigned char>(text[pos]);
    if (c < 0x80) {
        ++pos;
        return c;
    }
    int len = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
    if (!len || pos + std::size_t(len) > text.size()) {
        ++pos;
        return 0xfffd;
    }
    char32_t cp = c & (len == 2 ? 0x1f : len == 3 ? 0x0f : 0x07);
    for (int i = 1; i < len; ++i) {
        unsigned char cc = static_cast<unsigned char>(text[pos + i]);
        if ((cc & 0xc0) != 0x80) {
            ++pos;
            return 0xfffd;
        }
        cp = (cp << 6) | (cc & 0x3f);
    }
    pos += std::size_t(len);
    if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return 0xfffd;
    return cp;
}

std::string visible_id(const char* id) {
    std::string s = id ? id : "";
    std::size_t p = s.find("##");
    if (p != std::string::npos) s.erase(0, p + 2);
    return s;
}

std::string visible_label(const char* label) {
    std::string s = label ? label : "";
    std::size_t p = s.find("##");
    if (p != std::string::npos) s.resize(p);
    return s;
}

std::string ellipsize(std::string_view text, float max_width, float scale) {
    if (!std::isfinite(max_width) || max_width <= 0.0f ||
        !std::isfinite(scale) || scale <= 0.0f)
        return {};
    if (text.size() > 512) text = text.substr(0, 512);
    if (r744::ui::measure_merged_text(text, scale) <= max_width) return std::string(text);
    std::string out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t next = pos;
        decode_utf8(text, next);
        std::string cand = out + std::string(text.substr(pos, next - pos)) + "...";
        if (r744::ui::measure_merged_text(cand, scale) > max_width) break;
        out += text.substr(pos, next - pos);
        pos = next;
    }
    return out + "...";
}

}

namespace r744::platform {

bool store_premultiplied(const std::uint8_t* src, int width, int height, int stride,
                         int offset_x, int offset_y, EmojiGlyph& out) {
    out = EmojiGlyph{};
    if (!src || width <= 0 || height <= 0 || width > 1024 || height > 1024 ||
        stride < width * 4)
        return false;
    int x0 = width, y0 = height, x1 = -1, y1 = -1;
    bool colored = false;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = src + std::size_t(y) * stride;
        for (int x = 0; x < width; ++x) {
            const std::uint8_t* p = row + std::size_t(x) * 4;
            if (!p[3]) continue;
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
            if (p[0] != p[1] || p[1] != p[2]) colored = true;
        }
    }
    if (x1 < 0) return false;
    out.width = x1 - x0 + 1;
    out.height = y1 - y0 + 1;
    out.offset_x = offset_x + x0;
    out.offset_y = offset_y + y0;
    out.colored = colored;
    out.pixels.assign(std::size_t(out.width) * out.height * 4, 0);
    for (int y = 0; y < out.height; ++y) {
        const std::uint8_t* row = src + std::size_t(y0 + y) * stride;
        std::uint8_t* dst = &out.pixels[std::size_t(y) * out.width * 4];
        for (int x = 0; x < out.width; ++x) {
            const std::uint8_t* p = row + std::size_t(x0 + x) * 4;
            dst[x * 4] = std::uint8_t(unsigned(p[0]) * p[3] / 255);
            dst[x * 4 + 1] = std::uint8_t(unsigned(p[1]) * p[3] / 255);
            dst[x * 4 + 2] = std::uint8_t(unsigned(p[2]) * p[3] / 255);
            dst[x * 4 + 3] = p[3];
        }
    }
    return true;
}

bool decode_emoji_buffer(const std::uint8_t* data, std::size_t size, EmojiGlyph& out) {
    out = EmojiGlyph{};
    if (!data || size < 24) return false;
    auto i32 = [&](std::size_t o) {
        std::int32_t v = 0;
        std::memcpy(&v, data + o, 4);
        return v;
    };
    int width = i32(0);
    int height = i32(4);
    int stride = i32(8);
    int offset_x = i32(12);
    int offset_y = i32(16);
    float advance = 0.0f;
    std::memcpy(&advance, data + 20, 4);
    if (width <= 0 || height <= 0 || width > 1024 || height > 1024 || stride < width * 4 ||
        size < 24 + std::size_t(stride) * std::size_t(height))
        return false;
    if (!store_premultiplied(data + 24, width, height, stride, offset_x, offset_y, out))
        return false;
    out.advance = advance;
    return true;
}

}

namespace r744::ui {

void set_emoji_drawer(EmojiDrawer drawer) { drawer_ref() = std::move(drawer); }

void set_emoji_advance_per_em(float advance) {
    advance_per_em_ref() = std::isfinite(advance) && advance > 0.0f ? advance : 0.0f;
}

float emoji_advance_per_em() { return advance_per_em_ref(); }

bool emoji_is_zero_advance(char32_t cp) {
    return cp == 0x200d || cp == 0xfe0e || cp == 0xfe0f ||
           (cp >= 0x1f3fb && cp <= 0x1f3ff);
}

bool emoji_contains(char32_t cp) {
    if (cp == 0) return false;
    if (emoji_is_zero_advance(cp)) return true;
    if (advance_per_em_ref() <= 0.0f) return false;
    if (cp == 0x00a9 || cp == 0x00ae || cp == 0x203c || cp == 0x2049 || cp == 0x2122 ||
        cp == 0x2139 || cp == 0x2328 || cp == 0x2388 || cp == 0x23cf || cp == 0x24c2 ||
        cp == 0x3030 || cp == 0x303d || cp == 0x3297 || cp == 0x3299)
        return true;
    return (cp >= 0x2194 && cp <= 0x2199) || cp == 0x21a9 || cp == 0x21aa ||
           (cp >= 0x231a && cp <= 0x231b) || (cp >= 0x23e9 && cp <= 0x23f3) ||
           (cp >= 0x23f8 && cp <= 0x23fa) || (cp >= 0x25aa && cp <= 0x25ab) ||
           cp == 0x25b6 || cp == 0x25c0 || (cp >= 0x25fb && cp <= 0x25fe) ||
           (cp >= 0x2600 && cp <= 0x27bf) || (cp >= 0x2900 && cp <= 0x297f) ||
           (cp >= 0x2b00 && cp <= 0x2bff) || (cp >= 0x1f000 && cp <= 0x1faff);
}

char32_t emoji_glyph_index(char32_t cp) { return emoji_contains(cp) ? cp : 0; }

float emoji_advance(char32_t cp, float size_px) {
    if (emoji_is_zero_advance(cp) || !emoji_contains(cp) ||
        !std::isfinite(size_px) || size_px <= 0.0f)
        return 0.0f;
    return size_px * advance_per_em_ref();
}

bool merge_emoji(ImFontAtlas& atlas, float size_px, float scale, EmojiUse use) {
    if (!(size_px > 0.0f) || !(scale > 0.0f) || !std::isfinite(size_px) ||
        !std::isfinite(scale))
        return false;
    ensure_atlas(atlas);
    AtlasState& s = state();
    for (const MergeConfig& c : s.configs) {
        if (c.use == use && std::abs(c.size_px - size_px) < 0.01f &&
            std::abs(c.scale - scale) < 0.001f)
            return true;
    }
    if (s.configs.size() >= 64) return false;
    s.configs.push_back({size_px, scale, use});
    return true;
}

bool emoji_glyph(ImFontAtlas& atlas, char32_t cp, float size_px, float scale,
                 MergedGlyph& out) {
    out = MergedGlyph{};
    if (emoji_is_zero_advance(cp)) {
        out.valid = true;
        out.codepoint = cp;
        return true;
    }
    if (!emoji_contains(cp) || !std::isfinite(size_px) || !(size_px > 0.0f) ||
        !std::isfinite(scale) || !(scale > 0.0f) || !drawer_ref())
        return false;
    float request = std::min(size_px * scale, 256.0f);
    if (!(request > 0.0f)) return false;
    ensure_atlas(atlas);
    std::uint64_t key = (std::uint64_t(cp) << 16) |
                        std::uint64_t(std::clamp(int(std::round(request)), 1, 256));
    AtlasState& s = state();
    auto it = s.glyphs.find(key);
    if (it != s.glyphs.end()) {
        out = it->second;
        float ratio = size_px / request;
        out.size = out.size * ratio;
        out.offset = out.offset * ratio;
        out.advance = emoji_advance(cp, size_px);
        return true;
    }
    platform::EmojiGlyph glyph;
    if (!drawer_ref()(cp, request, glyph)) return false;
    if (glyph.width <= 0 || glyph.height <= 0 || glyph.width > 1024 ||
        glyph.height > 1024 ||
        glyph.pixels.size() < std::size_t(glyph.width) * glyph.height * 4)
        return false;
    if (s.glyphs.size() >= 4096) return false;
    int x = 0, y = 0;
    if (!pack_rect(atlas, glyph.width, glyph.height, x, y)) return false;
    blit(atlas, x, y, glyph.pixels.data(), glyph.width, glyph.height, glyph.width * 4);
    MergedGlyph packed;
    packed.valid = true;
    packed.colored = glyph.colored;
    packed.codepoint = cp;
    packed.uv_min = {float(x) / kAtlasW, float(y) / kAtlasH};
    packed.uv_max = {float(x + glyph.width) / kAtlasW, float(y + glyph.height) / kAtlasH};
    packed.size = {float(glyph.width), float(glyph.height)};
    packed.offset = {float(glyph.offset_x), float(glyph.offset_y)};
    packed.advance = emoji_advance(cp, request);
    s.glyphs[key] = packed;
    out = packed;
    float ratio = size_px / request;
    out.size = out.size * ratio;
    out.offset = out.offset * ratio;
    out.advance = emoji_advance(cp, size_px);
    return true;
}

void reset_glyph_atlas(ImFontAtlas& atlas) {
    if (!atlas_pixels_ready(atlas)) atlas.build();
    if (!atlas_pixels_ready(atlas)) {
        art_log("reset_glyph_atlas: no atlas pixels");
        return;
    }
    reset_packer(atlas, true);
}

float measure_merged_text(std::string_view text, float scale) {
    float s = std::isfinite(scale) ? std::clamp(scale, 0.0f, 64.0f) : 0.0f;
    float width = 0.0f;
    float line = 0.0f;
    std::size_t pos = 0;
    while (pos < text.size()) {
        char32_t cp = decode_utf8(text, pos);
        if (cp == '\n') {
            width = std::max(width, line);
            line = 0.0f;
        } else if (cp == '\t') {
            line += kCharW * 4.0f * s;
        } else if (emoji_is_zero_advance(cp)) {
        } else if (emoji_contains(cp)) {
            line += emoji_advance(cp, kEmojiEm * s);
        } else {
            line += kCharW * s;
        }
    }
    float result = std::max(width, line);
    return std::isfinite(result) ? result : 0.0f;
}

void draw_merged_text(ImFontAtlas& atlas, ImDrawList* dl, ImVec2 pos, ImU32 col,
                      std::string_view text, float scale) {
    if (!dl || !std::isfinite(scale) || scale <= 0.0f ||
        !std::isfinite(pos.x) || !std::isfinite(pos.y))
        return;
    scale = std::min(scale, 64.0f);
    float x = pos.x;
    float y = pos.y;
    std::size_t i = 0;
    while (i < text.size()) {
        std::size_t start = i;
        char32_t cp = decode_utf8(text, i);
        if (cp == '\n') {
            x = pos.x;
            y += (kEmojiEm + 3.0f) * scale;
            continue;
        }
        if (cp == '\t') {
            x += kCharW * 4.0f * scale;
            continue;
        }
        if (emoji_is_zero_advance(cp)) continue;
        if (emoji_contains(cp)) {
            MergedGlyph glyph;
            float em = kEmojiEm * scale;
            if (emoji_glyph(atlas, cp, em, 2.0f, glyph) && glyph.size.x > 0.0f) {
                ImVec2 min{x + glyph.offset.x, y + em * 0.82f + glyph.offset.y};
                ImU32 tint = glyph.colored ? with_alpha(0xffffffffu, float(col >> 24) / 255.0f)
                                           : col;
                dl->add_image_quad(min, min + glyph.size, glyph.uv_min, glyph.uv_max, tint);
            } else {
                dl->add_text({x, y + 1.5f * scale}, col, "?", scale);
            }
            x += emoji_advance(cp, em);
            continue;
        }
        if (cp < 0x80) {
            dl->add_text({x, y + 1.5f * scale}, col, text.substr(start, i - start), scale);
        } else {
            dl->add_text({x, y + 1.5f * scale}, col, "?", scale);
        }
        x += kCharW * scale;
    }
}

void draw_merged_text(ImDrawList* dl, ImVec2 pos, ImU32 col, std::string_view text,
                      float scale) {
    if (ImGui::GetCurrentContext() && ImGui::GetIO().fonts) {
        draw_merged_text(*ImGui::GetIO().fonts, dl, pos, col, text, scale);
    } else if (dl) {
        dl->add_text(pos, col, text, scale);
    }
}

GlyphAtlasStats glyph_atlas_stats() {
    AtlasState& s = state();
    GlyphAtlasStats out;
    out.merge_configs = int(s.configs.size());
    out.packed_glyphs = int(s.glyphs.size());
    out.artwork_baked = s.art.baked;
    out.artwork_width = s.art.baked_width;
    out.artwork_height = s.art.baked_height;
    return out;
}

}

namespace ui {

void SetAlphaMul(float alpha) { alpha_mul_ref() = clamp01(alpha); }
float AlphaMul() { return alpha_mul_ref(); }
void SetDensity(float density) {
    density_ref() = std::isfinite(density) && density > 0.0f
                        ? std::clamp(density, 0.25f, 16.0f) : 1.0f;
}
float Density() { return density_ref(); }

Press Behave(const char* id, ImVec2 min, ImVec2 max) {
    struct AnimState {
        std::map<std::string, float> anim;
        std::string pressed;
    };
    static AnimState s;
    Press out;
    std::string key = visible_id(id);
    if (key.empty()) key = "item";
    float dt = 1.0f / 60.0f;
    ImVec2 mouse{-100000.0f, -100000.0f};
    bool down = false, clicked_down = false, released = false;
    if (ImGui::GetCurrentContext()) {
        ImGuiIO& io = ImGui::GetIO();
        dt = std::clamp(io.delta_time, 0.0001f, 0.1f);
        mouse = io.mouse_pos;
        down = io.mouse_down[0];
        clicked_down = io.mouse_clicked[0];
        released = io.mouse_released[0];
    }
    out.hovered = mouse.x >= min.x && mouse.y >= min.y && mouse.x < max.x && mouse.y < max.y;
    if (out.hovered && ImGui::GetCurrentContext()) ImGui::GetIO().want_capture_mouse = true;
    if (out.hovered && clicked_down) s.pressed = key;
    out.held = down && s.pressed == key;
    out.clicked = released && out.hovered && s.pressed == key;
    if (released && s.pressed == key) s.pressed.clear();
    float target = out.held ? 1.0f : out.hovered ? 0.55f : 0.0f;
    float& anim = s.anim[key];
    float step = 1.0f - std::exp(-dt * 18.0f);
    anim += (target - anim) * step;
    if (std::abs(target - anim) < 0.001f) anim = target;
    out.anim = anim;
    return out;
}

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 col) {
    if (!dl || icon == Icon::None || !std::isfinite(size) || size <= 0.0f ||
        !std::isfinite(c.x) || !std::isfinite(c.y))
        return;
    icon_art::draw(dl, int(icon), c, size, col);
}
void DropShadow(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, ImVec2 offset,
                float spread, float alpha) {
    if (!dl || !std::isfinite(min.x) || !std::isfinite(min.y) ||
        !std::isfinite(max.x) || !std::isfinite(max.y) ||
        !std::isfinite(rounding) || !std::isfinite(spread) ||
        max.x <= min.x || max.y <= min.y)
        return;
    int layers = 6;
    for (int i = layers; i >= 1; --i) {
        float f = float(i) / float(layers);
        float grow = spread * f;
        float a = alpha * alpha_mul_ref() * (1.0f - f * 0.72f) / float(layers) * 2.2f;
        dl->add_rect_filled(min + offset - ImVec2{grow, grow * 0.55f},
                            max + offset + ImVec2{grow, grow * 0.55f},
                            IM_COL32(0, 0, 0, int(std::round(clamp01(a) * 255.0f))),
                            rounding + grow);
    }
}

void FillGradient(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, ImVec4 top,
                  ImVec4 bottom) {
    if (!dl || !std::isfinite(min.x) || !std::isfinite(min.y) ||
        !std::isfinite(max.x) || !std::isfinite(max.y) ||
        max.x <= min.x || max.y <= min.y)
        return;
    if (!std::isfinite(rounding)) rounding = 0.0f;
    float r = std::min({rounding, (max.x - min.x) * 0.5f, (max.y - min.y) * 0.5f});
    int strips = int(std::clamp((max.y - min.y) / 4.0f, 4.0f, 32.0f));
    float strip_h = (max.y - min.y) / float(strips);
    for (int i = 0; i < strips; ++i) {
        float y0 = min.y + strip_h * float(i);
        float y1 = i + 1 == strips ? max.y : y0 + strip_h + 0.5f;
        float inset = std::max(rounded_inset(r, y0 - min.y),
                               rounded_inset(r, max.y - y1));
        ImU32 col = vec4_col(lerp4(top, bottom, (float(i) + 0.5f) / float(strips)),
                             alpha_mul_ref());
        dl->add_rect_filled({min.x + inset, y0}, {max.x - inset, y1}, col);
    }
}

void EdgeBand(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, ImVec4 color,
              bool top_only) {
    if (!dl || max.x <= min.x || max.y <= min.y) return;
    float t = std::max(1.0f, density_ref() * 0.8333333f);
    ImU32 col = vec4_col(color, alpha_mul_ref());
    float inset = std::min(rounding, (max.x - min.x) * 0.5f);
    dl->add_rect_filled({min.x + inset * 0.55f, min.y}, {max.x - inset * 0.55f, min.y + t}, col);
    if (!top_only) dl->add_rect(min, max, col, rounding, t);
}

std::vector<ImVec4>& glass_rects_ref() {
    static std::vector<ImVec4> rects;
    return rects;
}

void RecordGlass(ImVec2 min, ImVec2 max, float rounding) {
    if (!std::isfinite(min.x) || !std::isfinite(min.y) ||
        !std::isfinite(max.x) || !std::isfinite(max.y))
        return;
    std::vector<ImVec4>& s_rects = glass_rects_ref();
    struct GlassState {
        std::vector<ImVec4>& rects;
    };
    GlassState s{s_rects};
    (void)rounding;
    if (max.x <= min.x || max.y <= min.y) return;
    ImVec4 rect{min.x, min.y, max.x, max.y};
    for (const ImVec4& r : s.rects) {
        if (r.x == rect.x && r.y == rect.y && r.z == rect.z && r.w == rect.w) return;
    }
    if (s.rects.size() >= 32) s.rects.erase(s.rects.begin());
    s.rects.push_back(rect);
}

std::vector<ImVec4> GlassRects() { return glass_rects_ref(); }

void ClearGlassRects() { glass_rects_ref().clear(); }

void Panel(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding) {
    if (!dl || max.x <= min.x || max.y <= min.y) return;
    float d = density_ref();
    DropShadow(dl, min, max, rounding, {0.0f, 10.0f * d * 0.35f}, 26.666666f * d * 0.35f,
               0.55f);
    float border_inset = d * 0.8333333f * 0.5f;
    dl->add_rect(min - ImVec2{border_inset, border_inset},
                 max + ImVec2{border_inset, border_inset},
                 with_alpha(IM_COL32(150, 150, 190, 153), alpha_mul_ref()),
                 rounding + border_inset, std::max(1.0f, d * 0.8333333f));
    FillGradient(dl, min, max, rounding, {0.115f, 0.115f, 0.165f, 0.97f},
                 {0.065f, 0.065f, 0.10f, 0.97f});
    EdgeBand(dl, min, max, rounding, {1.0f, 1.0f, 1.0f, 0.14f}, true);
}

void Glass(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding) {
    if (!dl || max.x <= min.x || max.y <= min.y) return;
    float d = density_ref();
    RecordGlass(min, max, rounding);
    DropShadow(dl, min, max, rounding, {0.0f, 10.0f * d * 0.35f}, 26.666666f * d * 0.35f,
               0.42f);
    float border_inset = d * 0.8333333f * 0.5f;
    dl->add_rect(min - ImVec2{border_inset, border_inset},
                 max + ImVec2{border_inset, border_inset},
                 with_alpha(IM_COL32(190, 190, 230, 153), alpha_mul_ref()),
                 rounding + border_inset, std::max(1.0f, d * 0.8333333f));
    FillGradient(dl, min, max, rounding, {0.16f, 0.16f, 0.24f, 0.42f},
                 {0.08f, 0.08f, 0.14f, 0.30f});
    float sheen_h = std::min((max.y - min.y) * 0.42f, 54.0f * d);
    FillGradient(dl, min, {max.x, min.y + sheen_h}, rounding, {1.0f, 1.0f, 1.0f, 0.10f},
                 {1.0f, 1.0f, 1.0f, 0.0f});
    EdgeBand(dl, min, max, rounding, {1.0f, 1.0f, 1.0f, 0.22f}, true);
}

bool RegisterArt(const char* path) {
    if (!path || !*path) return false;
    ArtSource& art = state().art;
    art.path = path;
    art.width = 0;
    art.height = 0;
    art.pixels.clear();
    art.baked = false;
    return true;
}

bool RegisterArtPixels(const char* name, int width, int height, const std::uint8_t* rgba,
                       int stride) {
    if (!rgba || width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        std::int64_t(width) * height > 4194304)
        return false;
    if (stride <= 0) stride = width * 4;
    if (stride < width * 4) return false;
    ArtSource& art = state().art;
    art.path = name ? name : "";
    art.width = width;
    art.height = height;
    art.pixels.assign(std::size_t(width) * height * 4, 0);
    for (int y = 0; y < height; ++y) {
        std::memcpy(&art.pixels[std::size_t(y) * width * 4],
                    rgba + std::size_t(y) * stride, std::size_t(width) * 4);
    }
    art.baked = false;
    return true;
}

bool BakeArt(ImFontAtlas& atlas) {
    ensure_atlas(atlas);
    ArtSource& art = state().art;
    if (art.baked) return true;
    if (art.pixels.empty() && !load_art_file(art)) return false;
    if (art.width <= 0 || art.height <= 0) return false;
    float fit = std::min({384.0f / float(art.width), 144.0f / float(art.height), 1.0f});
    int dw = std::max(1, int(std::round(float(art.width) * fit)));
    int dh = std::max(1, int(std::round(float(art.height) * fit)));
    while (dw >= 16 && dh >= 8) {
        int x = 0, y = 0;
        int saved_x = state().shelf_x;
        int saved_y = state().shelf_y;
        int saved_h = state().shelf_h;
        if (pack_rect(atlas, dw, dh, x, y)) {
            std::vector<std::uint8_t> scaled = downscale_premultiplied(art, dw, dh);
            if (scaled.size() < std::size_t(dw) * dh * 4) {
                state().shelf_x = saved_x;
                state().shelf_y = saved_y;
                state().shelf_h = saved_h;
                return false;
            }
            blit(atlas, x, y, scaled.data(), dw, dh, dw * 4);
            art.baked = true;
            art.baked_width = dw;
            art.baked_height = dh;
            art.uv_min = {float(x) / kAtlasW, float(y) / kAtlasH};
            art.uv_max = {float(x + dw) / kAtlasW, float(y + dh) / kAtlasH};
            return true;
        }
        state().shelf_x = saved_x;
        state().shelf_y = saved_y;
        state().shelf_h = saved_h;
        dw /= 2;
        dh /= 2;
    }
    return false;
}

bool BakeArt() {
    if (!ImGui::GetCurrentContext() || !ImGui::GetIO().fonts) return false;
    return BakeArt(*ImGui::GetIO().fonts);
}

bool ArtBaked() { return state().art.baked; }

ImVec2 ArtSize() {
    const ArtSource& art = state().art;
    return {float(art.width), float(art.height)};
}

void DrawArtwork(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, int flags) {
    if (!dl || !std::isfinite(min.x) || !std::isfinite(min.y) ||
        !std::isfinite(max.x) || !std::isfinite(max.y) ||
        !std::isfinite(rounding) || max.x <= min.x || max.y <= min.y)
        return;
    ArtSource& art = state().art;
    if (!art.baked && !BakeArt()) return;
    if (!art.baked || art.width <= 0 || art.height <= 0) return;
    float dst_aspect = (max.x - min.x) / std::max(1.0f, max.y - min.y);
    float src_aspect = float(art.width) / float(art.height);
    ImVec2 uv0 = art.uv_min;
    ImVec2 uv1 = art.uv_max;
    ImVec2 dst0 = min;
    ImVec2 dst1 = max;
    if (flags & kArtFit) {
        if (dst_aspect > src_aspect) {
            float w = (max.y - min.y) * src_aspect;
            dst0.x = min.x + ((max.x - min.x) - w) * 0.5f;
            dst1.x = dst0.x + w;
        } else {
            float h = (max.x - min.x) / src_aspect;
            dst0.y = min.y + ((max.y - min.y) - h) * 0.5f;
            dst1.y = dst0.y + h;
        }
    } else if (dst_aspect <= src_aspect) {
        float crop = (1.0f - dst_aspect / src_aspect) * 0.5f;
        float span = uv1.x - uv0.x;
        uv0.x += span * crop;
        uv1.x -= span * crop;
    } else {
        float crop = (1.0f - src_aspect / dst_aspect) * 0.5f;
        float span = uv1.y - uv0.y;
        uv0.y += span * crop;
        uv1.y -= span * crop;
    }
    float alpha = flags & kArtNoAlphaMul ? 1.0f : alpha_mul_ref();
    ImU32 tint = IM_COL32(255, 255, 255, int(std::round(clamp01(alpha) * 255.0f)));
    float r = std::min({rounding, (dst1.x - dst0.x) * 0.5f, (dst1.y - dst0.y) * 0.5f});
    if (r < 1.0f) {
        dl->add_image_quad(dst0, dst1, uv0, uv1, tint);
        return;
    }
    int strips = int(std::clamp((dst1.y - dst0.y) / 3.0f, 6.0f, 48.0f));
    float strip_h = (dst1.y - dst0.y) / float(strips);
    for (int i = 0; i < strips; ++i) {
        float y0 = dst0.y + strip_h * float(i);
        float y1 = i + 1 == strips ? dst1.y : y0 + strip_h + 0.5f;
        float inset = std::max(rounded_inset(r, y0 - dst0.y),
                               rounded_inset(r, dst1.y - y1));
        float fx0 = inset / (dst1.x - dst0.x);
        float fy0 = (y0 - dst0.y) / (dst1.y - dst0.y);
        float fy1 = (y1 - dst0.y) / (dst1.y - dst0.y);
        dl->add_image_quad(
            {dst0.x + inset, y0}, {dst1.x - inset, y1},
            {uv0.x + (uv1.x - uv0.x) * fx0, uv0.y + (uv1.y - uv0.y) * fy0},
            {uv1.x - (uv1.x - uv0.x) * fx0, uv0.y + (uv1.y - uv0.y) * fy1}, tint);
    }
}

float KeyWidth(const char* label, Icon icon, const KeyStyle& style) {
    std::string text = visible_label(label);
    float w = style.padding_x * 2.0f +
              r744::ui::measure_merged_text(text, style.text_scale);
    if (icon != Icon::None) w += style.icon_size + (text.empty() ? 0.0f : style.gap);
    return w;
}

bool KeyButton(const char* id, ImVec2 pos, float width, KeyKind kind, const char* label,
               Icon icon, const KeyStyle& style) {
    std::string text = visible_label(label);
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y)) return false;
    if (!std::isfinite(width) || width <= 0.0f)
        width = KeyWidth(label, icon, style);
    if (!std::isfinite(width) || width <= 0.0f) return false;
    float height = std::max(1.0f, style.height);
    ImVec2 min = pos;
    ImVec2 max = pos + ImVec2{width, height};
    Press press = Behave(id, min, max);
    ImDrawList* dl = ImGui::GetCurrentContext() ? ImGui::GetWindowDrawList() : nullptr;
    if (!dl) return press.clicked;
    ImVec4 top{0.13f, 0.13f, 0.20f, 1.0f};
    ImVec4 bottom{0.09f, 0.09f, 0.15f, 1.0f};
    ImU32 border = IM_COL32(86, 86, 124, 255);
    ImU32 text_col = IM_COL32(238, 238, 248, 255);
    if (kind == KeyKind::Primary) {
        top = {0.43f, 0.34f, 0.96f, 1.0f};
        bottom = {0.30f, 0.23f, 0.78f, 1.0f};
        border = IM_COL32(150, 132, 255, 255);
    } else if (kind == KeyKind::Danger) {
        top = {0.62f, 0.18f, 0.24f, 1.0f};
        bottom = {0.42f, 0.11f, 0.17f, 1.0f};
        border = IM_COL32(220, 96, 110, 255);
    } else if (kind == KeyKind::Ghost) {
        top = {1.0f, 1.0f, 1.0f, 0.05f};
        bottom = {1.0f, 1.0f, 1.0f, 0.02f};
        border = IM_COL32(120, 120, 160, 140);
        text_col = IM_COL32(210, 210, 228, 255);
    }
    float lift = press.anim * 0.10f;
    top = lerp4(top, {1.0f, 1.0f, 1.0f, top.w}, lift);
    bottom = lerp4(bottom, {1.0f, 1.0f, 1.0f, bottom.w}, lift * 0.7f);
    if (style.fill_col) {
        top = bottom = {float(style.fill_col & 0xffu) / 255.0f,
                        float((style.fill_col >> 8) & 0xffu) / 255.0f,
                        float((style.fill_col >> 16) & 0xffu) / 255.0f,
                        float((style.fill_col >> 24) & 0xffu) / 255.0f};
    }
    if (style.border_col) border = style.border_col;
    if (style.text_col) text_col = style.text_col;
    float sink = press.held ? 1.0f : 0.0f;
    min.y += sink;
    max.y += sink;
    DropShadow(dl, min, max, style.rounding, {0.0f, 3.0f}, 7.0f, 0.38f);
    FillGradient(dl, min, max, style.rounding, top, bottom);
    dl->add_rect(min, max, with_alpha(border, alpha_mul_ref()), style.rounding,
                 std::max(1.0f, density_ref() * 0.8333333f));
    EdgeBand(dl, min, max, style.rounding, {1.0f, 1.0f, 1.0f, 0.18f}, true);
    if (press.hovered) {
        dl->add_rect(min - ImVec2{2.0f, 2.0f}, max + ImVec2{2.0f, 2.0f},
                     with_alpha(IM_COL32(150, 140, 255, 170), alpha_mul_ref()),
                     style.rounding + 2.0f, 1.0f);
    }
    float content_w = r744::ui::measure_merged_text(text, style.text_scale);
    if (icon != Icon::None) content_w += style.icon_size + (text.empty() ? 0.0f : style.gap);
    float x = min.x + std::max(style.padding_x, (width - content_w) * 0.5f);
    float cy = (min.y + max.y) * 0.5f;
    if (icon != Icon::None) {
        DrawIcon(dl, icon, {x + style.icon_size * 0.5f, cy}, style.icon_size,
                 with_alpha(text_col, alpha_mul_ref()));
        x += style.icon_size + (text.empty() ? 0.0f : style.gap);
    }
    if (!text.empty()) {
        float avail = max.x - style.padding_x - x;
        std::string shown = ellipsize(text, std::max(0.0f, avail), style.text_scale);
        r744::ui::draw_merged_text(
            dl, {x, cy - 9.0f * style.text_scale},
            with_alpha(text_col, alpha_mul_ref()), shown, style.text_scale);
    }
    return press.clicked;
}

TabRowResult TabRow(const char* id, ImVec2 min, ImVec2 max, const char* label, bool active,
                    const char* badge, bool closable) {
    TabRowResult out;
    if (!std::isfinite(min.x) || !std::isfinite(min.y) ||
        !std::isfinite(max.x) || !std::isfinite(max.y) || max.x <= min.x ||
        max.y <= min.y)
        return out;
    float height = max.y - min.y;
    float close_w = closable ? std::min({height, 34.0f * density_ref(),
                                         (max.x - min.x) * 0.5f})
                             : 0.0f;
    ImVec2 main_max{max.x - close_w, max.y};
    std::string base = visible_id(id);
    if (base.empty()) base = visible_label(label);
    Press press = Behave(base.c_str(), min, main_max);
    Press close_press;
    if (closable) close_press = Behave((base + "/close").c_str(), {main_max.x, min.y}, max);
    out.clicked = press.clicked;
    out.close_clicked = close_press.clicked;
    out.hovered = press.hovered;
    out.close_hovered = close_press.hovered;
    ImDrawList* dl = ImGui::GetCurrentContext() ? ImGui::GetWindowDrawList() : nullptr;
    if (!dl) return out;
    float rounding = std::min(10.0f * density_ref(), height * 0.32f);
    float anim = std::max(press.anim, active ? 1.0f : 0.0f);
    if (active || press.hovered || press.held) {
        ImVec4 top = active ? ImVec4{0.20f, 0.18f, 0.34f, 0.98f}
                            : ImVec4{1.0f, 1.0f, 1.0f, 0.05f + 0.05f * press.anim};
        ImVec4 bottom = active ? ImVec4{0.13f, 0.12f, 0.24f, 0.98f}
                               : ImVec4{1.0f, 1.0f, 1.0f, 0.02f + 0.03f * press.anim};
        FillGradient(dl, min, max, rounding, top, bottom);
        dl->add_rect(min, max,
                     with_alpha(active ? IM_COL32(124, 108, 240, 255)
                                       : IM_COL32(110, 110, 150, 120),
                                alpha_mul_ref()),
                     rounding, 1.0f);
    }
    if (active) {
        float bar_w = std::max(18.0f, (max.x - min.x) * 0.34f);
        float bar_x = min.x + ((max.x - min.x) - bar_w) * 0.5f;
        dl->add_rect_filled({bar_x, max.y - 3.0f * density_ref()},
                            {bar_x + bar_w, max.y - 1.0f * density_ref()},
                            with_alpha(IM_COL32(140, 124, 255, 255), alpha_mul_ref()),
                            1.5f);
    }
    float scale = std::clamp(height / 36.0f, 0.65f, 1.6f);
    float pad = 12.0f * density_ref() * scale;
    float badge_w = 0.0f;
    std::string badge_text = badge ? badge : "";
    if (!badge_text.empty()) {
        badge_w = r744::ui::measure_merged_text(badge_text, scale * 0.82f) + 14.0f * scale;
        ImVec2 badge_max{main_max.x - pad * 0.55f, min.y + height * 0.5f + 10.0f * scale};
        ImVec2 badge_min{badge_max.x - badge_w, min.y + height * 0.5f - 10.0f * scale};
        dl->add_rect_filled(badge_min, badge_max,
                            with_alpha(IM_COL32(96, 82, 220, 235), alpha_mul_ref()),
                            9.0f * scale);
        r744::ui::draw_merged_text(
            dl, {badge_min.x + 7.0f * scale, badge_min.y + 1.5f * scale},
            with_alpha(IM_COL32(245, 245, 255, 255), alpha_mul_ref()), badge_text,
            scale * 0.82f);
    }
    std::string text = visible_label(label);
    float avail = main_max.x - pad - badge_w - (min.x + pad);
    std::string shown = ellipsize(text, std::max(0.0f, avail), scale);
    ImU32 text_col = active ? IM_COL32(245, 245, 252, 255) : IM_COL32(188, 188, 210, 255);
    if (press.hovered) text_col = IM_COL32(232, 232, 245, 255);
    (void)anim;
    r744::ui::draw_merged_text(dl, {min.x + pad, min.y + (height - 18.0f * scale) * 0.5f},
                               with_alpha(text_col, alpha_mul_ref()), shown, scale);
    if (closable) {
        ImVec2 center{(main_max.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
        if (close_press.hovered) {
            dl->add_circle_filled(center, close_w * 0.34f,
                                  with_alpha(IM_COL32(190, 70, 84, 220), alpha_mul_ref()));
        }
        DrawIcon(dl, Icon::Close, center, std::min(15.0f * scale, close_w * 0.55f),
                 with_alpha(close_press.hovered ? IM_COL32(255, 255, 255, 255)
                                                : IM_COL32(170, 170, 195, 255),
                            alpha_mul_ref()));
    }
    return out;
}

}
