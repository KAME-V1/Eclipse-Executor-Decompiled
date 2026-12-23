#pragma once

#include "editor_render.h"
#include "font_data.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "../../../../third_party/imgui/imstb_truetype.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace font_atlas {

inline void log_line(bool error, const char* fmt, ...) {
    char buffer[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
#if defined(__ANDROID__)
    __android_log_print(error ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO,
                        "EclipseBootstrap", "font_atlas: %s", buffer);
#else
    (void)error;
    std::fprintf(stderr, "EclipseBootstrap font_atlas: %s\n", buffer);
#endif
}

struct Glyph {
    float advance = 0.0f;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
    int source = -1;
};

struct Atlas {
    std::vector<uint8_t> pixels;
    std::array<std::unordered_map<char32_t, Glyph>, 3> glyphs;
    std::vector<std::vector<uint8_t>> font_bytes;
    std::array<stbtt_fontinfo, 6> fonts{};
    std::array<bool, 6> font_ok{};
    float baked_em = 0.0f;
};

inline bool valid_face(ImFontFace face) {
    int value = int(face);
    return value >= 0 && value < 3;
}

inline float em_per_scale(ImFontFace face) {
    return face == ImFontFace::Mono ? 20.1613f : 17.4731f;
}

inline float line_per_scale(ImFontFace face) {
    return face == ImFontFace::Mono ? 24.1935f : 22.8495f;
}

inline float cap_ratio(ImFontFace face) {
    return face == ImFontFace::Mono ? 0.623f : 0.729f;
}

inline float baseline_per_scale(ImFontFace face) {
    return (line_per_scale(face) + cap_ratio(face) * em_per_scale(face)) * 0.5f;
}

inline float mono_cell_per_scale() { return em_per_scale(ImFontFace::Mono) * 0.5f; }

inline bool zero_advance(char32_t cp) {
    return (cp >= 0x300 && cp <= 0x36f) || (cp >= 0xfe00 && cp <= 0xfe0f) ||
           cp == 0x200b || cp == 0x200d || cp == 0xfeff;
}

inline char32_t decode_utf8(std::string_view text, size_t& pos) {
    if (pos >= text.size()) return 0;
    uint8_t c = uint8_t(text[pos]);
    if (c < 0x80) {
        ++pos;
        return c;
    }
    int extra = c >= 0xf0 && c <= 0xf4 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : 0;
    if (extra == 0 || pos + size_t(extra) >= text.size()) {
        ++pos;
        return 0xfffd;
    }
    char32_t cp = c & (0x7f >> (extra + 1));
    for (int i = 1; i <= extra; ++i) {
        uint8_t next = uint8_t(text[pos + size_t(i)]);
        if ((next & 0xc0) != 0x80) {
            ++pos;
            return 0xfffd;
        }
        cp = (cp << 6) | (next & 0x3f);
    }
    pos += size_t(extra) + 1;
    char32_t minimum = extra == 1 ? 0x80 : extra == 2 ? 0x800 : 0x10000;
    if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return 0xfffd;
    return cp;
}

namespace detail {

inline std::vector<uint8_t> decode_base85(const font_data::EmbeddedFont& font) {
    static const char kAlphabet[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
        "!#$%&()*+-;<=>?@^_`{|}~";
    static const std::array<int8_t, 128> kValue = [] {
        std::array<int8_t, 128> table{};
        table.fill(-1);
        for (int i = 0; kAlphabet[i]; ++i) table[uint8_t(kAlphabet[i])] = int8_t(i);
        return table;
    }();
    if (!font.base85 || font.size == 0 || font.size > 4 * 1024 * 1024) {
        log_line(true, "embedded font %s has no usable data (size %zu)",
                 font.name ? font.name : "?", font.size);
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(font.size);
    size_t length = std::strlen(font.base85);
    for (size_t i = 0; i + 5 <= length && out.size() < font.size; i += 5) {
        uint32_t value = 0;
        for (int j = 0; j < 5; ++j) {
            uint8_t c = uint8_t(font.base85[i + size_t(j)]);
            int8_t digit = c < 128 ? kValue[c] : -1;
            if (digit < 0) {
                log_line(true, "embedded font %s has invalid base85 at %zu",
                         font.name ? font.name : "?", i + size_t(j));
                return {};
            }
            value = value * 85u + uint32_t(digit);
        }
        for (int shift = 24; shift >= 0 && out.size() < font.size; shift -= 8)
            out.push_back(uint8_t(value >> shift));
    }
    if (out.size() != font.size) {
        log_line(true, "embedded font %s decoded %zu of %zu bytes",
                 font.name ? font.name : "?", out.size(), font.size);
        return {};
    }
    return out;
}

struct BakeJob {
    int source;
    int face;
    char32_t codepoint;
    int glyph_index;
    int width = 0;
    int height = 0;
    int x = 0;
    int y = 0;
    float advance = 0.0f;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

inline void add_codepoints(std::vector<BakeJob>& jobs, const Atlas& atlas, int source,
                           int face, const std::vector<std::pair<char32_t, char32_t>>& ranges) {
    if (!atlas.font_ok[size_t(source)]) return;
    const stbtt_fontinfo& font = atlas.fonts[size_t(source)];
    for (auto [first, last] : ranges) {
        for (char32_t cp = first; cp <= last; ++cp) {
            int index = stbtt_FindGlyphIndex(&font, int(cp));
            if (index == 0 && cp != 0x20) continue;
            jobs.push_back({source, face, cp, index});
        }
    }
}

inline bool bake(Atlas& atlas, float baked_em) {
    if (!std::isfinite(baked_em) || baked_em <= 0.0f || baked_em > 256.0f)
        return false;
    std::vector<BakeJob> jobs;
    const std::vector<std::pair<char32_t, char32_t>> primary = {
        {0x20, 0x7e}, {0xa0, 0xff}, {0x2013, 0x2014}, {0x2018, 0x201a},
        {0x201c, 0x201e}, {0x2020, 0x2022}, {0x2026, 0x2026}, {0x2190, 0x2193},
        {0x2212, 0x2212}, {0x2713, 0x2713},
    };
    const std::vector<std::pair<char32_t, char32_t>> cyrillic = {{0x400, 0x4ff}};
    add_codepoints(jobs, atlas, 0, 0, primary);
    add_codepoints(jobs, atlas, 3, 0, cyrillic);
    add_codepoints(jobs, atlas, 1, 1, primary);
    add_codepoints(jobs, atlas, 4, 1, cyrillic);
    add_codepoints(jobs, atlas, 2, 2, primary);
    add_codepoints(jobs, atlas, 5, 2, cyrillic);

    for (BakeJob& job : jobs) {
        const stbtt_fontinfo& font = atlas.fonts[size_t(job.source)];
        float scale = stbtt_ScaleForMappingEmToPixels(&font, baked_em);
        if (!std::isfinite(scale) || scale <= 0.0f) return false;
        int advance = 0;
        int bearing = 0;
        stbtt_GetGlyphHMetrics(&font, job.glyph_index, &advance, &bearing);
        job.advance = float(advance) * scale / baked_em;
        if (!std::isfinite(job.advance) || job.advance < 0.0f) job.advance = 0.0f;
        job.advance = std::min(job.advance, 4.0f);
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphBitmapBox(&font, job.glyph_index, scale, scale, &x0, &y0, &x1, &y1);
        int64_t box_w = int64_t(x1) - int64_t(x0);
        int64_t box_h = int64_t(y1) - int64_t(y0);
        if (box_w < 0 || box_h < 0 || box_w > ImFontAtlas::kWidth ||
            box_h > ImFontAtlas::kFontHeight)
            return false;
        job.width = int(box_w);
        job.height = int(box_h);
        job.x0 = float(x0) / baked_em;
        job.y0 = float(y0) / baked_em;
        job.x1 = float(x1) / baked_em;
        job.y1 = float(y1) / baked_em;
    }

    std::vector<BakeJob*> order;
    order.reserve(jobs.size());
    for (BakeJob& job : jobs) order.push_back(&job);
    std::sort(order.begin(), order.end(), [](const BakeJob* a, const BakeJob* b) {
        return a->height > b->height;
    });

    int shelf_x = 0;
    int shelf_y = 8;
    int shelf_h = 0;
    for (BakeJob* job : order) {
        if (job->width == 0 || job->height == 0) continue;
        if (job->width + 2 > ImFontAtlas::kWidth ||
            job->height + 2 > ImFontAtlas::kFontHeight)
            return false;
        if (shelf_x + job->width + 2 > ImFontAtlas::kWidth) {
            shelf_y += shelf_h + 2;
            shelf_x = 0;
            shelf_h = 0;
        }
        if (shelf_y + job->height + 2 > ImFontAtlas::kFontHeight) return false;
        job->x = shelf_x + 1;
        job->y = shelf_y + 1;
        shelf_x += job->width + 2;
        shelf_h = std::max(shelf_h, job->height + 2);
    }

    atlas.pixels.assign(size_t(ImFontAtlas::kWidth) * ImFontAtlas::kHeight * 4, 0);
    for (size_t i = 0; i < atlas.pixels.size(); i += 4)
        atlas.pixels[i] = atlas.pixels[i + 1] = atlas.pixels[i + 2] = 255;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x)
            atlas.pixels[(size_t(y) * ImFontAtlas::kWidth + size_t(x)) * 4 + 3] = 255;
    }

    for (auto& map : atlas.glyphs) map.clear();
    std::vector<uint8_t> big;
    for (const BakeJob& job : jobs) {
        Glyph glyph;
        glyph.advance = job.advance;
        glyph.x0 = job.x0;
        glyph.y0 = job.y0;
        glyph.x1 = job.x1;
        glyph.y1 = job.y1;
        glyph.source = job.source;
        if (job.width > 0 && job.height > 0) {
            glyph.u0 = float(job.x) / ImFontAtlas::kWidth;
            glyph.v0 = float(job.y) / ImFontAtlas::kHeight;
            glyph.u1 = float(job.x + job.width) / ImFontAtlas::kWidth;
            glyph.v1 = float(job.y + job.height) / ImFontAtlas::kHeight;
            const stbtt_fontinfo& font = atlas.fonts[size_t(job.source)];
            float scale = stbtt_ScaleForMappingEmToPixels(&font, baked_em * 2.0f);
            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (std::isfinite(scale) && scale > 0.0f)
                stbtt_GetGlyphBitmapBox(&font, job.glyph_index, scale, scale, &x0, &y0,
                                        &x1, &y1);
            int64_t big_w64 = int64_t(x1) - int64_t(x0);
            int64_t big_h64 = int64_t(y1) - int64_t(y0);
            if (big_w64 < 0 || big_h64 < 0 || big_w64 > 1024 || big_h64 > 1024 ||
                big_w64 * big_h64 > 1024 * 1024) {
                big_w64 = 0;
                big_h64 = 0;
            }
            int big_w = int(big_w64);
            int big_h = int(big_h64);
            big.assign(size_t(big_w) * size_t(big_h), 0);
            if (big_w > 0 && big_h > 0) {
                stbtt_MakeGlyphBitmap(&font, big.data(), big_w, big_h, big_w, scale, scale,
                                      job.glyph_index);
            }
            for (int y = 0; y < job.height; ++y) {
                for (int x = 0; x < job.width; ++x) {
                    int sum = 0;
                    int count = 0;
                    for (int dy = 0; dy < 2; ++dy) {
                        for (int dx = 0; dx < 2; ++dx) {
                            int sx = x * 2 + dx + (x0 - int(std::lround(job.x0 * baked_em * 2.0f)));
                            int sy = y * 2 + dy + (y0 - int(std::lround(job.y0 * baked_em * 2.0f)));
                            if (sx >= 0 && sy >= 0 && sx < big_w && sy < big_h) {
                                sum += big[size_t(sy) * size_t(big_w) + size_t(sx)];
                                ++count;
                            }
                        }
                    }
                    uint8_t alpha = count ? uint8_t((sum + count / 2) / count) : 0;
                    int px = job.x + x;
                    int py = job.y + y;
                    if (px < 0 || py < 0 || px >= ImFontAtlas::kWidth ||
                        py >= ImFontAtlas::kFontHeight)
                        continue;
                    size_t at = (size_t(py) * ImFontAtlas::kWidth + size_t(px)) * 4;
                    if (at + 3 >= atlas.pixels.size()) continue;
                    atlas.pixels[at + 3] = std::max(atlas.pixels[at + 3], alpha);
                }
            }
        }
        atlas.glyphs[size_t(job.face)][job.codepoint] = glyph;
    }
    atlas.baked_em = baked_em;
    return true;
}

inline Atlas build_atlas() {
    Atlas atlas;
    const font_data::EmbeddedFont* sources[6] = {
        &font_data::kMonaSansRegularFont,   &font_data::kMonaSansSemiBoldFont,
        &font_data::kInconsolataMediumFont, &font_data::kGeistRegularFont,
        &font_data::kGeistMediumFont,       &font_data::kGeistMonoRegularFont,
    };
    int fonts_ok = 0;
    for (int i = 0; i < 6; ++i) {
        atlas.font_bytes.push_back(decode_base85(*sources[i]));
        const std::vector<uint8_t>& bytes = atlas.font_bytes.back();
        bool plausible = bytes.size() == sources[i]->size && bytes.size() >= 12 &&
                         ((bytes[0] == 0x00 && bytes[1] == 0x01 && bytes[2] == 0x00 &&
                           bytes[3] == 0x00) ||
                          std::memcmp(bytes.data(), "OTTO", 4) == 0 ||
                          std::memcmp(bytes.data(), "true", 4) == 0 ||
                          std::memcmp(bytes.data(), "ttcf", 4) == 0);
        int offset = plausible ? stbtt_GetFontOffsetForIndex(bytes.data(), 0) : -1;
        atlas.font_ok[size_t(i)] =
            offset >= 0 && size_t(offset) + 12 <= bytes.size() &&
            stbtt_InitFont(&atlas.fonts[size_t(i)], bytes.data(), offset) != 0;
        if (atlas.font_ok[size_t(i)]) ++fonts_ok;
        log_line(!atlas.font_ok[size_t(i)], "font %d %s %s (%zu bytes)", i,
                 sources[i]->name, atlas.font_ok[size_t(i)] ? "ok" : "FAILED",
                 bytes.size());
    }
    bool baked = false;
    for (float baked_em : {64.0f, 56.0f, 48.0f, 40.0f, 32.0f}) {
        if (bake(atlas, baked_em)) {
            baked = true;
            break;
        }
        log_line(true, "bake at em %.0f did not fit %dx%d font region", baked_em,
                 ImFontAtlas::kWidth, ImFontAtlas::kFontHeight);
    }
    if (!baked) {
        atlas.pixels.assign(size_t(ImFontAtlas::kWidth) * ImFontAtlas::kHeight * 4, 0);
        for (size_t i = 0; i < atlas.pixels.size(); i += 4)
            atlas.pixels[i] = atlas.pixels[i + 1] = atlas.pixels[i + 2] = 255;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                atlas.pixels[(size_t(y) * ImFontAtlas::kWidth + size_t(x)) * 4 + 3] = 255;
        for (auto& map : atlas.glyphs) map.clear();
        atlas.baked_em = 0.0f;
        log_line(true, "all bakes failed; using blank %dx%d atlas", ImFontAtlas::kWidth,
                 ImFontAtlas::kHeight);
    }
    log_line(fonts_ok == 0,
             "atlas ready fonts_ok=%d/6 baked_em=%.0f pixels=%zu glyphs=%zu/%zu/%zu",
             fonts_ok, atlas.baked_em, atlas.pixels.size(), atlas.glyphs[0].size(),
             atlas.glyphs[1].size(), atlas.glyphs[2].size());
    return atlas;
}

}

inline const Atlas& get() {
    static const Atlas* atlas = []() -> const Atlas* {
        try {
            return new Atlas(detail::build_atlas());
        } catch (...) {
            log_line(true, "atlas build threw (out of memory?); blank fallback");
            try {
                return new Atlas();
            } catch (...) {
                static Atlas empty;
                return &empty;
            }
        }
    }();
    return *atlas;
}

inline const Glyph* find(ImFontFace face, char32_t cp) {
    if (!valid_face(face)) return nullptr;
    const Atlas& atlas = get();
    const auto& map = atlas.glyphs[size_t(face)];
    auto it = map.find(cp);
    if (it != map.end()) return &it->second;
    it = map.find(U'?');
    return it == map.end() ? nullptr : &it->second;
}

inline float kern(ImFontFace face, char32_t left, char32_t right) {
    if (!valid_face(face) || face == ImFontFace::Mono) return 0.0f;
    if (left > 0x10ffff || right > 0x10ffff ||
        (left >= 0xd800 && left <= 0xdfff) || (right >= 0xd800 && right <= 0xdfff))
        return 0.0f;
    const Atlas& atlas = get();
    const auto& map = atlas.glyphs[size_t(face)];
    auto it = map.find(left);
    if (it == map.end()) return 0.0f;
    const Glyph* glyph = &it->second;
    if (glyph->source < 0 || glyph->source > 1 ||
        !atlas.font_ok[size_t(glyph->source)])
        return 0.0f;
    const stbtt_fontinfo& font = atlas.fonts[size_t(glyph->source)];
    int amount = stbtt_GetCodepointKernAdvance(&font, int(left), int(right));
    if (amount == 0) return 0.0f;
    float scale = stbtt_ScaleForMappingEmToPixels(&font, 1.0f);
    float result = float(amount) * scale;
    return std::isfinite(result) ? std::clamp(result, -1.0f, 1.0f) : 0.0f;
}

inline float advance(ImFontFace face, char32_t cp) {
    if (!valid_face(face) || zero_advance(cp)) return 0.0f;
    if (face == ImFontFace::Mono) return mono_cell_per_scale();
    const Glyph* glyph = find(face, cp);
    float result = glyph ? glyph->advance * em_per_scale(face) : 0.0f;
    return std::isfinite(result) && result > 0.0f ? result : 0.0f;
}

inline float measure(ImFontFace face, std::string_view text, float scale) {
    if (!valid_face(face) || !std::isfinite(scale) || scale <= 0.0f) return 0.0f;
    scale = std::min(scale, 64.0f);
    float widest = 0.0f;
    float line = 0.0f;
    char32_t previous = 0;
    size_t pos = 0;
    while (pos < text.size()) {
        char32_t cp = decode_utf8(text, pos);
        if (cp == U'\n') {
            widest = std::max(widest, line);
            line = 0.0f;
            previous = 0;
        } else if (cp == U'\t') {
            line += advance(face, U' ') * 4.0f * scale;
            previous = 0;
        } else {
            if (previous) line += kern(face, previous, cp) * em_per_scale(face) * scale;
            line += advance(face, cp) * scale;
            previous = cp;
        }
    }
    float result = std::max(widest, line);
    return std::isfinite(result) ? result : 0.0f;
}

}
