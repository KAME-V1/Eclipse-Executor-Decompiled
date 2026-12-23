#include "editor_render.h"

#include "crash_handler.h"

#include "font_atlas.h"

#include "editor_glass.h"
#include "icon_artwork.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#ifdef __ANDROID__
#include <fcntl.h>
#include <unistd.h>
#endif
#include <unordered_map>
#include <utility>
#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace {

constexpr ImU32 kPalette[32] = {
    IM_COL32(0, 0, 0, 255),       IM_COL32(242, 244, 247, 255),
    IM_COL32(163, 170, 181, 255), IM_COL32(128, 134, 143, 255),
    IM_COL32(12, 13, 16, 255),    IM_COL32(84, 89, 98, 255),
    IM_COL32(214, 218, 225, 255), IM_COL32(95, 178, 255, 255),
    IM_COL32(51, 54, 61, 255),    IM_COL32(242, 244, 247, 255),
    IM_COL32(255, 99, 99, 255),   IM_COL32(255, 190, 60, 255),
    IM_COL32(95, 178, 255, 255),  IM_COL32(61, 220, 132, 255),
    IM_COL32(234, 234, 234, 255), IM_COL32(215, 174, 255, 255),
    IM_COL32(131, 206, 255, 255), IM_COL32(196, 255, 193, 255),
    IM_COL32(255, 125, 125, 255), IM_COL32(140, 140, 155, 255),
    IM_COL32(255, 239, 148, 255), IM_COL32(0, 0, 0, 115),
    IM_COL32(0, 0, 0, 204),       IM_COL32(255, 255, 255, 8),
    IM_COL32(255, 255, 255, 13),  IM_COL32(19, 20, 24, 240),
    IM_COL32(12, 13, 16, 240),    IM_COL32(17, 18, 22, 140),
    IM_COL32(22, 23, 27, 255),    IM_COL32(15, 16, 19, 255),
    IM_COL32(47, 50, 58, 255),    IM_COL32(34, 37, 43, 255),
};

}

void ImFontAtlas::build() {
    static std::mutex build_mutex;
    std::lock_guard<std::mutex> lock(build_mutex);
    const size_t expected = size_t(kWidth) * size_t(kHeight) * 4;
    if (pixels.size() == expected) {
        font_atlas::log_line(false, "atlas build skipped, already %zu bytes", expected);
        return;
    }
    try {
        pixels = font_atlas::get().pixels;
        if (pixels.size() != expected) {
            font_atlas::log_line(true, "atlas source %zu bytes, expected %zu; blank fill",
                                 pixels.size(), expected);
            pixels.assign(expected, 0);
            for (size_t i = 0; i < pixels.size(); i += 4)
                pixels[i] = pixels[i + 1] = pixels[i + 2] = 255;
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                    pixels[(size_t(y) * kWidth + size_t(x)) * 4 + 3] = 255;
        }
    } catch (...) {
        font_atlas::log_line(true, "atlas build allocation failed");
        pixels.clear();
    }
    font_atlas::log_line(pixels.size() != expected,
                         "atlas build done pixels=%zu baked_em=%.0f", pixels.size(),
                         font_atlas::get().baked_em);
    dirty = true;
}

ImVec2 ImFontAtlas::white_uv() {
    return {2.0f / kWidth, 2.0f / kHeight};
}

void ImDrawList::clear() {
    vtx_buffer.clear();
    idx_buffer.clear();
    cmd_buffer.clear();
    clip_stack.clear();
}

void ImDrawList::push_clip_rect(ImVec2 min, ImVec2 max) {
    ImVec4 c{min.x, min.y, max.x, max.y};
    if (!clip_stack.empty()) {
        ImVec4 p = clip_stack.back();
        c.x = std::max(c.x, p.x); c.y = std::max(c.y, p.y);
        c.z = std::min(c.z, p.z); c.w = std::min(c.w, p.w);
    }
    clip_stack.push_back(c);
}

void ImDrawList::pop_clip_rect() {
    if (!clip_stack.empty()) clip_stack.pop_back();
}

ImVec4 ImDrawList::current_clip() const {
    if (clip_stack.empty()) return {-100000.0f, -100000.0f, 100000.0f, 100000.0f};
    return clip_stack.back();
}

namespace {
void emit_quad(ImDrawList& dl, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d,
               ImVec2 ua, ImVec2 ub, ImVec2 uc, ImVec2 ud, ImU32 col) {
    if (dl.vtx_buffer.size() > (1u << 20) || dl.idx_buffer.size() > (3u << 19))
        return;
    if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(b.x) ||
        !std::isfinite(b.y) || !std::isfinite(c.x) || !std::isfinite(c.y) ||
        !std::isfinite(d.x) || !std::isfinite(d.y) ||
        !std::isfinite(ua.x) || !std::isfinite(ua.y) ||
        !std::isfinite(ub.x) || !std::isfinite(ub.y) ||
        !std::isfinite(uc.x) || !std::isfinite(uc.y) ||
        !std::isfinite(ud.x) || !std::isfinite(ud.y))
        return;
    ImVec4 clip = dl.current_clip();
    if (!dl.cmd_buffer.empty()) {
        ImDrawCmd& last = dl.cmd_buffer.back();
        bool same = last.texture_id == dl.texture_id &&
                    last.clip_rect.x == clip.x && last.clip_rect.y == clip.y &&
                    last.clip_rect.z == clip.z && last.clip_rect.w == clip.w &&
                    last.idx_offset + last.elem_count == dl.idx_buffer.size();
        if (!same) {
            ImDrawCmd cmd;
            cmd.clip_rect = clip;
            cmd.texture_id = dl.texture_id;
            cmd.idx_offset = uint32_t(dl.idx_buffer.size());
            dl.cmd_buffer.push_back(cmd);
        }
    } else {
        ImDrawCmd cmd;
        cmd.clip_rect = clip;
        cmd.texture_id = dl.texture_id;
        cmd.idx_offset = 0;
        dl.cmd_buffer.push_back(cmd);
    }
    float alpha_mul = std::isfinite(dl.alpha_mul)
                          ? std::clamp(dl.alpha_mul, 0.0f, 1.0f) : 1.0f;
    if (alpha_mul < 0.999f) {
        uint32_t a = uint32_t(float((col >> 24) & 0xff) * alpha_mul);
        col = (col & 0x00ffffffu) | (a << 24);
    }
    uint32_t base = uint32_t(dl.vtx_buffer.size());
    ImVec2 w = ImFontAtlas::white_uv();
    if (ua.x < 0.0f) ua = ub = uc = ud = w;
    dl.vtx_buffer.push_back({a, ua, col});
    dl.vtx_buffer.push_back({b, ub, col});
    dl.vtx_buffer.push_back({c, uc, col});
    dl.vtx_buffer.push_back({d, ud, col});
    dl.idx_buffer.insert(dl.idx_buffer.end(),
                         {base, base + 1, base + 2, base, base + 2, base + 3});
    dl.cmd_buffer.back().elem_count += 6;
}
}

void ImDrawList::add_image_quad(ImVec2 min, ImVec2 max, ImVec2 uv_min, ImVec2 uv_max, ImU32 col) {
    emit_quad(*this, min, {max.x, min.y}, max, {min.x, max.y},
              uv_min, {uv_max.x, uv_min.y}, uv_max, {uv_min.x, uv_max.y}, col);
}

namespace {
std::vector<ImVec2> rounded_perimeter(ImVec2 min, ImVec2 max, float r) {
    r = std::min({r, (max.x - min.x) * 0.5f, (max.y - min.y) * 0.5f});
    std::vector<ImVec2> pts;
    if (r < 0.5f) {
        return {min, {max.x, min.y}, max, {min.x, max.y}};
    }
    const ImVec2 centers[4] = {{max.x - r, min.y + r}, {max.x - r, max.y - r},
                               {min.x + r, max.y - r}, {min.x + r, min.y + r}};
    const float starts[4] = {-1.5707963f, 0.0f, 1.5707963f, 3.1415927f};
    constexpr int kSeg = 6;
    for (int c = 0; c < 4; ++c) {
        for (int i = 0; i <= kSeg; ++i) {
            float a = starts[c] + float(i) / kSeg * 1.5707963f;
            pts.push_back({centers[c].x + std::cos(a) * r,
                           centers[c].y + std::sin(a) * r});
        }
    }
    return pts;
}
ImU32 lerp_col(ImU32 a, ImU32 b, float t) {
    uint32_t out = 0;
    for (int c = 0; c < 4; ++c) {
        float va = float((a >> (c * 8)) & 0xff);
        float vb = float((b >> (c * 8)) & 0xff);
        out |= uint32_t(va + (vb - va) * t) << (c * 8);
    }
    return out;
}
}

void ImDrawList::add_rect_gradient(ImVec2 min, ImVec2 max, ImU32 top, ImU32 bottom,
                                   float rounding) {
    if (!std::isfinite(min.x) || !std::isfinite(min.y) || !std::isfinite(max.x) ||
        !std::isfinite(max.y) || max.x <= min.x || max.y <= min.y)
        return;
    if (!std::isfinite(rounding) || rounding < 0.5f) {
        size_t before = vtx_buffer.size();
        emit_quad(*this, min, {max.x, min.y}, max, {min.x, max.y},
                  {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, top);
        if (top != bottom && vtx_buffer.size() == before + 4) {
            float am = std::isfinite(alpha_mul) ? std::clamp(alpha_mul, 0.0f, 1.0f) : 1.0f;
            ImU32 c = bottom;
            if (am < 0.999f) {
                uint32_t a = uint32_t(float((c >> 24) & 0xff) * am);
                c = (c & 0x00ffffffu) | (a << 24);
            }
            vtx_buffer[vtx_buffer.size() - 2].col = c;
            vtx_buffer[vtx_buffer.size() - 1].col = c;
        }
        return;
    }
    std::vector<ImVec2> pts = rounded_perimeter(min, max, rounding);
    ImVec2 center{(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f};
    auto col_at = [&](ImVec2 p) {
        float t = (p.y - min.y) / std::max(1.0f, max.y - min.y);
        return lerp_col(top, bottom, std::clamp(t, 0.0f, 1.0f));
    };
    for (size_t i = 0; i < pts.size(); ++i) {
        ImVec2 p0 = pts[i];
        ImVec2 p1 = pts[(i + 1) % pts.size()];
        size_t before = vtx_buffer.size();
        emit_quad(*this, center, p0, p1, p1, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1},
                  col_at(center));
        if (vtx_buffer.size() != before + 4) continue;
        size_t n = vtx_buffer.size();
        float am = std::isfinite(alpha_mul) ? std::clamp(alpha_mul, 0.0f, 1.0f) : 1.0f;
        auto apply = [&](size_t idx, ImU32 c) {
            if (am < 0.999f) {
                uint32_t a = uint32_t(float((c >> 24) & 0xff) * am);
                c = (c & 0x00ffffffu) | (a << 24);
            }
            vtx_buffer[idx].col = c;
        };
        apply(n - 3, col_at(p0));
        apply(n - 2, col_at(p1));
        apply(n - 1, col_at(p1));
    }
}

void ImDrawList::add_rect_filled(ImVec2 min, ImVec2 max, ImU32 col, float rounding) {
    add_rect_gradient(min, max, col, col, rounding);
}

void ImDrawList::add_rect(ImVec2 min, ImVec2 max, ImU32 col, float rounding, float thickness) {
    if (!std::isfinite(min.x) || !std::isfinite(min.y) || !std::isfinite(max.x) ||
        !std::isfinite(max.y) || max.x <= min.x || max.y <= min.y)
        return;
    if (!std::isfinite(rounding)) rounding = 0.0f;
    float t = std::isfinite(thickness) ? std::max(0.5f, thickness) : 0.5f;
    std::vector<ImVec2> outer = rounded_perimeter(min, max, rounding);
    std::vector<ImVec2> inner = rounded_perimeter(
        {min.x + t, min.y + t}, {max.x - t, max.y - t}, std::max(0.0f, rounding - t));
    if (outer.size() != inner.size()) {
        add_rect_filled(min, {max.x, min.y + t}, col);
        add_rect_filled({min.x, max.y - t}, max, col);
        add_rect_filled(min, {min.x + t, max.y}, col);
        add_rect_filled({max.x - t, min.y}, max, col);
        return;
    }
    for (size_t i = 0; i < outer.size(); ++i) {
        size_t j = (i + 1) % outer.size();
        emit_quad(*this, outer[i], outer[j], inner[j], inner[i], {-1, -1}, {-1, -1},
                  {-1, -1}, {-1, -1}, col);
    }
}

void ImDrawList::add_circle_filled(ImVec2 center, float radius, ImU32 col) {
    add_rect_filled({center.x - radius, center.y - radius},
                    {center.x + radius, center.y + radius}, col, radius);
}

void ImDrawList::add_line(ImVec2 a, ImVec2 b, ImU32 col, float thickness) {
    if (!std::isfinite(thickness)) thickness = 1.0f;
    ImVec2 d = b - a;
    float len = std::hypot(d.x, d.y);
    if (len < 0.001f) return;
    ImVec2 n{-d.y / len * thickness * 0.5f, d.x / len * thickness * 0.5f};
    emit_quad(*this, a + n, b + n, b - n, a - n, {-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}, col);
}

void ImDrawList::add_text(ImVec2 pos, ImU32 col, std::string_view text, float scale,
                          ImFontFace face) {
    if (!std::isfinite(scale) || scale <= 0.0f || !std::isfinite(pos.x) ||
        !std::isfinite(pos.y))
        return;
    scale = std::min(scale, 64.0f);
    float em = font_atlas::em_per_scale(face) * scale;
    float x = pos.x;
    float baseline = pos.y + font_atlas::baseline_per_scale(face) * scale;
    char32_t previous = 0;
    size_t at = 0;
    while (at < text.size()) {
        char32_t cp = font_atlas::decode_utf8(text, at);
        if (cp == U'\n') {
            x = pos.x;
            baseline += font_atlas::line_per_scale(face) * scale;
            previous = 0;
            continue;
        }
        if (cp == U'\t') {
            x += font_atlas::advance(face, U' ') * 4.0f * scale;
            previous = 0;
            continue;
        }
        if (font_atlas::zero_advance(cp)) continue;
        if (previous) x += font_atlas::kern(face, previous, cp) * em;
        const font_atlas::Glyph* glyph = font_atlas::find(face, cp);
        if (glyph && glyph->u1 > glyph->u0 && glyph->v1 > glyph->v0) {
            add_image_quad({x + glyph->x0 * em, baseline + glyph->y0 * em},
                           {x + glyph->x1 * em, baseline + glyph->y1 * em},
                           {glyph->u0, glyph->v0}, {glyph->u1, glyph->v1}, col);
        }
        x += font_atlas::advance(face, cp) * scale;
        previous = cp;
    }
}

struct ImGuiContext {
    ImGuiIO io;
    ImFontAtlas atlas;
    ImDrawList draw_list;
    ImDrawData draw_data;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last = start;
    bool frame_started = false;
    ImVec2 next_pos{-1, -1};
    ImVec2 next_size{-1, -1};
    struct Window {
        std::string title;
        ImVec2 pos;
        ImVec2 size;
        ImVec2 cursor;
        ImVec2 line_start;
        float line_height = 0.0f;
        float indent = 10.0f;
        bool child = false;
    };
    std::vector<Window> windows;
    std::vector<std::string> id_stack;
    std::string active_id;
    std::string focus_id;
    std::string hovered_id;
    bool last_hovered = false;
    bool last_active = false;
    std::string text_input;
    std::vector<int> key_events;
    std::unordered_map<std::string, float> scroll_offsets;
    std::unordered_map<std::string, float> anims;
};

namespace {
ImGuiContext* g_ctx = nullptr;

std::string make_id(const char* label) {
    std::string id;
    if (g_ctx) {
        for (const std::string& s : g_ctx->id_stack) { id += s; id += '/'; }
        if (!g_ctx->windows.empty()) { id += g_ctx->windows.back().title; id += '/'; }
    }
    id += label ? label : "";
    return id;
}

std::string visible_label(const char* label) {
    std::string s = label ? label : "";
    size_t p = s.find("##");
    if (p != std::string::npos) s.resize(p);
    return s;
}

bool point_in(ImVec2 p, ImVec2 min, ImVec2 max) {
    return p.x >= min.x && p.y >= min.y && p.x < max.x && p.y < max.y;
}

float ui_scale() { return g_ctx ? std::max(0.5f, g_ctx->io.font_scale) : 1.0f; }

ImGuiContext::Window& cur_window() { return g_ctx->windows.back(); }

void advance(ImVec2 item_size) {
    ImGuiContext::Window& w = cur_window();
    w.line_height = std::max(w.line_height, item_size.y);
    w.cursor.y += w.line_height + 6.0f * ui_scale();
    w.cursor.x = w.pos.x + w.indent;
    w.line_start = w.cursor;
    w.line_height = 0.0f;
}

bool behavior(const std::string& id, ImVec2 min, ImVec2 max) {
    ImGuiIO& io = g_ctx->io;
    bool hovered = point_in(io.mouse_pos, min, max);
    g_ctx->last_hovered = hovered;
    if (hovered) {
        io.want_capture_mouse = true;
        g_ctx->hovered_id = id;
        if (io.mouse_clicked[0]) g_ctx->active_id = id;
    }
    bool clicked = hovered && io.mouse_released[0] && g_ctx->active_id == id;
    g_ctx->last_active = g_ctx->active_id == id && io.mouse_down[0];
    if (io.mouse_released[0] && g_ctx->active_id == id && !hovered) g_ctx->active_id.clear();
    return clicked;
}

void consume_text_into(char* buf, size_t buf_size, bool multiline) {
    if (!g_ctx || !buf || buf_size == 0) return;
    if (g_ctx->text_input.empty() && g_ctx->key_events.empty()) return;
    std::string cur = buf;
    for (int key : g_ctx->key_events) {
        if (key == 11 && !cur.empty()) {
            size_t n = cur.size() - 1;
            while (n > 0 && (uint8_t(cur[n]) & 0xc0) == 0x80) --n;
            cur.resize(n);
        } else if (key == 8 && multiline) {
            cur += '\n';
        } else if (key == 9) {
            cur += multiline ? "    " : "\t";
        }
    }
    for (char c : g_ctx->text_input) {
        if (c == '\n' && !multiline) continue;
        if (uint8_t(c) >= 32 || uint8_t(c) >= 0x80 || c == '\n') cur += c;
    }
    if (cur.size() >= buf_size) cur.resize(buf_size - 1);
    std::memcpy(buf, cur.c_str(), cur.size() + 1);
    g_ctx->text_input.clear();
    g_ctx->key_events.clear();
}

}

namespace ImGui {

ImGuiContext* CreateContext() {
    auto* ctx = new ImGuiContext();
    ctx->atlas.build();
    ctx->io.fonts = &ctx->atlas;
    g_ctx = ctx;
    return ctx;
}

void DestroyContext(ImGuiContext* ctx) {
    if (g_ctx == ctx) g_ctx = nullptr;
    delete ctx;
}

ImGuiContext* GetCurrentContext() { return g_ctx; }
void SetCurrentContext(ImGuiContext* ctx) { g_ctx = ctx; }
ImGuiIO& GetIO() { return g_ctx->io; }
ImDrawList* GetWindowDrawList() { return &g_ctx->draw_list; }
ImDrawList* GetForegroundDrawList() { return &g_ctx->draw_list; }
ImDrawData* GetDrawData() { return &g_ctx->draw_data; }

double GetTime() {
    if (!g_ctx) return 0.0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_ctx->start).count();
}

void NewFrame() {
    auto now = std::chrono::steady_clock::now();
    g_ctx->io.delta_time =
        std::clamp(std::chrono::duration<float>(now - g_ctx->last).count(), 0.0001f, 0.1f);
    g_ctx->last = now;
    g_ctx->draw_list.clear();
    g_ctx->draw_data.valid = false;
    g_ctx->windows.clear();
    g_ctx->io.want_capture_mouse = false;
    g_ctx->io.want_capture_keyboard = false;
    g_ctx->io.want_text_input = false;
    g_ctx->frame_started = true;
}

void Render() {
    g_ctx->draw_data.draw_list = &g_ctx->draw_list;
    g_ctx->draw_data.display_pos = {0, 0};
    g_ctx->draw_data.display_size = g_ctx->io.display_size;
    g_ctx->draw_data.valid = true;
    g_ctx->io.mouse_clicked[0] = g_ctx->io.mouse_clicked[1] = g_ctx->io.mouse_clicked[2] = false;
    g_ctx->io.mouse_released[0] = g_ctx->io.mouse_released[1] = g_ctx->io.mouse_released[2] = false;
    g_ctx->io.mouse_wheel = 0.0f;
    g_ctx->io.mouse_wheel_h = 0.0f;
    if (!g_ctx->io.mouse_down[0]) g_ctx->active_id.clear();
    g_ctx->text_input.clear();
    g_ctx->key_events.clear();
    g_ctx->frame_started = false;
}

void EndFrame() {}

void SetNextWindowPos(ImVec2 pos) { g_ctx->next_pos = pos; }
void SetNextWindowSize(ImVec2 size) { g_ctx->next_size = size; }

bool Begin(const char* title, bool* open) {
    if (open && !*open) return false;
    ImVec2 disp = g_ctx->io.display_size;
    ImVec2 size = g_ctx->next_size.x > 0 ? g_ctx->next_size : ImVec2{disp.x * 0.8f, disp.y * 0.8f};
    ImVec2 pos = g_ctx->next_pos.x >= 0 ? g_ctx->next_pos
                                        : ImVec2{(disp.x - size.x) * 0.5f, (disp.y - size.y) * 0.5f};
    g_ctx->next_pos = {-1, -1};
    g_ctx->next_size = {-1, -1};
    float s = ui_scale();
    ImDrawList* dl = GetWindowDrawList();
    for (int i = 6; i >= 1; --i) {
        float e = float(i) * 2.2f * s;
        dl->add_rect_filled(pos + ImVec2{-e, 10 * s - e * 0.4f},
                            pos + size + ImVec2{e, 10 * s + e * 0.4f},
                            IM_COL32(0, 0, 0, 14), 10.4167f * s + e);
    }
    dl->add_rect_gradient(pos, pos + size, kPalette[28], kPalette[29], 9.1667f * s);
    dl->add_rect(pos, pos + size, IM_COL32(0, 0, 0, 230), 9.1667f * s, 0.8333f * s);
    dl->add_rect_filled({pos.x + 9.1667f * s, pos.y + 0.8333f * s},
                        {pos.x + size.x - 9.1667f * s, pos.y + 1.6667f * s},
                        IM_COL32(255, 255, 255, 23));
    std::string label = visible_label(title);
    if (!label.empty()) {
        dl->add_text(pos + ImVec2{14 * s, 10 * s}, kPalette[1], label, s);
        dl->add_rect_filled({pos.x + 12 * s, pos.y + 34 * s},
                            {pos.x + size.x - 12 * s, pos.y + 34 * s + 0.8333f * s}, kPalette[8]);
    }
    if (point_in(g_ctx->io.mouse_pos, pos, pos + size)) g_ctx->io.want_capture_mouse = true;
    ImGuiContext::Window w;
    w.title = title ? title : "";
    w.pos = pos;
    w.size = size;
    w.indent = 14 * s;
    w.cursor = {pos.x + w.indent, pos.y + (label.empty() ? 12 * s : 44 * s)};
    w.line_start = w.cursor;
    g_ctx->windows.push_back(std::move(w));
    dl->push_clip_rect(pos, pos + size);
    return true;
}

void End() {
    if (g_ctx->windows.empty()) return;
    GetWindowDrawList()->pop_clip_rect();
    g_ctx->windows.pop_back();
}

bool BeginChild(const char* id, ImVec2 size) {
    ImGuiContext::Window& parent = cur_window();
    ImVec2 pos = parent.cursor;
    ImVec2 avail = GetContentRegionAvail();
    if (size.x <= 0) size.x = avail.x;
    if (size.y <= 0) size.y = avail.y;
    float s = ui_scale();
    ImDrawList* dl = GetWindowDrawList();
    dl->add_rect_filled(pos, pos + size, kPalette[21], 7.5f * s);
    dl->add_rect_filled({pos.x + 7.5f * s, pos.y},
                        {pos.x + size.x - 7.5f * s, pos.y + 0.8333f * s},
                        IM_COL32(0, 0, 0, 107));
    dl->add_rect_filled({pos.x + 7.5f * s, pos.y + size.y - 0.8333f * s},
                        {pos.x + size.x - 7.5f * s, pos.y + size.y},
                        IM_COL32(255, 255, 255, 13));
    ImGuiContext::Window w;
    w.title = id ? id : "";
    w.pos = pos;
    w.size = size;
    w.indent = 8 * s;
    w.cursor = {pos.x + w.indent, pos.y + 8 * s};
    w.line_start = w.cursor;
    w.child = true;
    g_ctx->windows.push_back(std::move(w));
    dl->push_clip_rect(pos, pos + size);
    return true;
}

void EndChild() {
    if (g_ctx->windows.size() < 2) return;
    ImVec2 size = g_ctx->windows.back().size;
    GetWindowDrawList()->pop_clip_rect();
    g_ctx->windows.pop_back();
    advance(size);
}

ImVec2 GetCursorScreenPos() { return cur_window().cursor; }
void SetCursorScreenPos(ImVec2 pos) {
    cur_window().cursor = pos;
    cur_window().line_start = pos;
}

ImVec2 GetContentRegionAvail() {
    ImGuiContext::Window& w = cur_window();
    return {std::max(0.0f, w.pos.x + w.size.x - w.indent - w.cursor.x),
            std::max(0.0f, w.pos.y + w.size.y - 10.0f * ui_scale() - w.cursor.y)};
}

float GetFrameHeight() { return 34.0f * ui_scale(); }

void SameLine(float offset) {
    ImGuiContext::Window& w = cur_window();
    w.cursor.x = w.line_start.x + offset;
    if (offset == 0.0f) w.cursor.x = w.cursor.x;
    w.cursor.y = w.line_start.y;
}

void Spacing() { advance({0, 4 * ui_scale()}); }
void Separator() {
    ImGuiContext::Window& w = cur_window();
    ImVec2 avail = GetContentRegionAvail();
    GetWindowDrawList()->add_rect_filled(w.cursor, {w.cursor.x + avail.x, w.cursor.y + 1},
                                         kPalette[8]);
    advance({avail.x, 2});
}
void Dummy(ImVec2 size) { advance(size); }

ImVec2 CalcTextSize(std::string_view text, float scale, ImFontFace face) {
    float s = scale * ui_scale();
    int lines = 1;
    for (char c : text) {
        if (c == '\n') ++lines;
    }
    return {font_atlas::measure(face, text, s),
            float(lines) * font_atlas::line_per_scale(face) * s};
}

void TextUnformatted(std::string_view text) {
    ImVec2 pos = cur_window().cursor;
    GetWindowDrawList()->add_text(pos, kPalette[1], text, ui_scale());
    advance(CalcTextSize(text));
}

void Text(const char* fmt, ...) {
    if (!fmt) return;
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    TextUnformatted(buf);
}

void TextWrapped(std::string_view text) {
    float avail = GetContentRegionAvail().x;
    std::string line;
    std::string word;
    auto flush = [&]() {
        if (!line.empty()) { TextUnformatted(line); line.clear(); }
    };
    for (size_t i = 0; i <= text.size(); ++i) {
        char c = i < text.size() ? text[i] : ' ';
        if (c == ' ' || c == '\n') {
            std::string cand = line.empty() ? word : line + " " + word;
            if (CalcTextSize(cand).x > avail && !line.empty()) { flush(); line = word; }
            else line = cand;
            word.clear();
            if (c == '\n') flush();
        } else word += c;
    }
    flush();
}

void TextColored(ImVec4 color, std::string_view text) {
    ImVec2 pos = cur_window().cursor;
    ImU32 col = IM_COL32(int(color.x * 255), int(color.y * 255), int(color.z * 255),
                         int(color.w * 255));
    GetWindowDrawList()->add_text(pos, col, text, ui_scale());
    advance(CalcTextSize(text));
}

bool Button(const char* label, ImVec2 size) {
    float s = ui_scale();
    std::string text = visible_label(label);
    if (size.x <= 0) size.x = CalcTextSize(text).x + 28 * s;
    if (size.y <= 0) size.y = 34 * s;
    ImVec2 pos = cur_window().cursor;
    ImVec2 max = pos + size;
    bool clicked = behavior(make_id(label), pos, max);
    bool hovered = g_ctx->last_hovered;
    bool active = g_ctx->last_active;
    ImDrawList* dl = GetWindowDrawList();
    ImU32 top = active ? IM_COL32(39, 41, 47, 255)
                        : hovered ? IM_COL32(49, 53, 61, 255) : IM_COL32(44, 47, 54, 255);
    ImU32 bot = active ? IM_COL32(25, 27, 31, 255)
                        : hovered ? IM_COL32(31, 34, 39, 255) : IM_COL32(28, 30, 35, 255);
    dl->add_rect_filled({pos.x, pos.y + 1.6667f * s}, {max.x, max.y + 1.6667f * s},
                        IM_COL32(0, 0, 0, 90), 7.5f * s);
    dl->add_rect_gradient(pos, max, top, bot, 7.5f * s);
    dl->add_rect(pos, max, IM_COL32(0, 0, 0, 217), 7.5f * s, 0.8333f * s);
    dl->add_rect_filled({pos.x + 7.5f * s, pos.y + 0.8333f * s},
                        {max.x - 7.5f * s, pos.y + 1.6667f * s},
                        IM_COL32(255, 255, 255, 41));
    ImVec2 ts = CalcTextSize(text, 0.92f);
    dl->add_text({pos.x + (size.x - ts.x) * 0.5f, pos.y + (size.y - ts.y) * 0.5f + 1},
                 kPalette[1], text, s * 0.92f);
    ImVec2 saved_line = cur_window().line_start;
    float saved_h = cur_window().line_height;
    cur_window().line_start = {pos.x + size.x + 8 * s, pos.y};
    cur_window().line_height = std::max(saved_h, size.y);
    cur_window().cursor = {pos.x, pos.y};
    (void)saved_line;
    advance(size);
    cur_window().line_start = {pos.x + size.x + 8 * s, pos.y};
    return clicked;
}

bool Selectable(const char* label, bool selected, ImVec2 size) {
    float s = ui_scale();
    std::string text = visible_label(label);
    ImVec2 avail = GetContentRegionAvail();
    if (size.x <= 0) size.x = avail.x;
    if (size.y <= 0) size.y = 28 * s;
    ImVec2 pos = cur_window().cursor;
    bool clicked = behavior(make_id(label), pos, pos + size);
    ImDrawList* dl = GetWindowDrawList();
    if (selected) {
        dl->add_rect_gradient(pos, pos + size, kPalette[30], kPalette[31], 7.5f * s);
        dl->add_rect(pos, pos + size, IM_COL32(0, 0, 0, 217), 7.5f * s, 0.8333f * s);
    } else if (g_ctx->last_hovered) {
        dl->add_rect_filled(pos, pos + size, kPalette[23], 7.5f * s);
    }
    dl->add_text(pos + ImVec2{8 * s, (size.y - CalcTextSize(text).y) * 0.5f + 1},
                 selected ? kPalette[1] : kPalette[2], text, s);
    advance(size);
    cur_window().line_start = {pos.x + size.x + 8 * s, pos.y};
    return clicked;
}

bool Checkbox(const char* label, bool* value) {
    if (!value) return false;
    float s = ui_scale();
    std::string text = visible_label(label);
    ImVec2 pos = cur_window().cursor;
    ImVec2 size{24 * s + CalcTextSize(text).x + 8 * s, 28 * s};
    bool clicked = behavior(make_id(label), pos, pos + size);
    if (clicked) *value = !*value;
    ImDrawList* dl = GetWindowDrawList();
    dl->add_rect_filled(pos + ImVec2{0, 4 * s}, pos + ImVec2{20 * s, 24 * s},
                        *value ? kPalette[7] : kPalette[31], 5 * s);
    dl->add_rect(pos + ImVec2{0, 4 * s}, pos + ImVec2{20 * s, 24 * s},
                 kPalette[5], 5 * s, 1.0f);
    if (*value) {
        dl->add_line(pos + ImVec2{4 * s, 14 * s}, pos + ImVec2{8 * s, 19 * s},
                     IM_COL32(255, 255, 255, 255), 2.5f * s);
        dl->add_line(pos + ImVec2{8 * s, 19 * s}, pos + ImVec2{16 * s, 8 * s},
                     IM_COL32(255, 255, 255, 255), 2.5f * s);
    }
    dl->add_text(pos + ImVec2{28 * s, 5 * s}, kPalette[1], text, s);
    advance(size);
    return clicked;
}

bool SliderFloat(const char* label, float* value, float min, float max) {
    if (!value || !std::isfinite(min) || !std::isfinite(max)) return false;
    if (!std::isfinite(*value)) *value = min;
    float s = ui_scale();
    std::string text = visible_label(label);
    ImVec2 avail = GetContentRegionAvail();
    float track_w = std::max(80.0f, avail.x - CalcTextSize(text).x - 90 * s);
    ImVec2 pos = cur_window().cursor;
    ImVec2 size{track_w + CalcTextSize(text).x + 90 * s, 30 * s};
    std::string id = make_id(label);
    bool hovered = point_in(g_ctx->io.mouse_pos, pos, pos + ImVec2{track_w, size.y});
    g_ctx->last_hovered = hovered;
    if (hovered && g_ctx->io.mouse_clicked[0]) g_ctx->active_id = id;
    bool changed = false;
    if (g_ctx->active_id == id && g_ctx->io.mouse_down[0]) {
        float t = std::clamp((g_ctx->io.mouse_pos.x - pos.x) / track_w, 0.0f, 1.0f);
        float nv = min + t * (max - min);
        if (nv != *value) { *value = nv; changed = true; }
    }
    float t = max > min ? std::clamp((*value - min) / (max - min), 0.0f, 1.0f) : 0.0f;
    ImDrawList* dl = GetWindowDrawList();
    dl->add_rect_filled({pos.x, pos.y + 11 * s}, {pos.x + track_w, pos.y + 17 * s},
                        kPalette[31], 3 * s);
    dl->add_rect_filled({pos.x, pos.y + 11 * s}, {pos.x + track_w * t, pos.y + 17 * s},
                        kPalette[7], 3 * s);
    dl->add_circle_filled({pos.x + track_w * t, pos.y + 14 * s}, 8 * s,
                          kPalette[1]);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f  %s", *value, text.c_str());
    dl->add_text({pos.x + track_w + 10 * s, pos.y + 6 * s}, kPalette[1], buf, s);
    advance(size);
    return changed;
}

bool SliderInt(const char* label, int* value, int min, int max) {
    if (!value) return false;
    float f = float(*value);
    bool changed = SliderFloat(label, &f, float(min), float(max));
    int nv = int(std::round(f));
    if (nv != *value) { *value = nv; return true; }
    return changed;
}

bool InputText(const char* label, char* buf, size_t buf_size, bool password) {
    if (!buf || buf_size == 0) return false;
    buf[buf_size - 1] = '\0';
    float s = ui_scale();
    std::string text = visible_label(label);
    ImVec2 avail = GetContentRegionAvail();
    float label_w = text.empty() ? 0.0f : CalcTextSize(text).x + 10 * s;
    ImVec2 pos = cur_window().cursor;
    ImVec2 size{avail.x, 38 * s};
    ImVec2 box_min{pos.x + label_w, pos.y};
    ImVec2 box_max{pos.x + size.x, pos.y + size.y};
    std::string id = make_id(label);
    bool clicked = behavior(id, box_min, box_max);
    if (clicked || (g_ctx->last_hovered && g_ctx->io.mouse_clicked[0])) g_ctx->focus_id = id;
    if (g_ctx->io.mouse_clicked[0] && !g_ctx->last_hovered && g_ctx->focus_id == id)
        g_ctx->focus_id.clear();
    bool focused = g_ctx->focus_id == id;
    bool changed = false;
    if (focused) {
        g_ctx->io.want_capture_keyboard = true;
        g_ctx->io.want_text_input = true;
        std::string before = buf;
        consume_text_into(buf, buf_size, false);
        changed = before != buf;
        for (int key : g_ctx->key_events) {
            if (key == 8) changed = true;
        }
    }
    ImDrawList* dl = GetWindowDrawList();
    if (!text.empty())
        dl->add_text({pos.x, pos.y + 10 * s}, kPalette[6], text, s);
    dl->add_rect_filled(box_min, box_max, kPalette[29], 8 * s);
    dl->add_rect(box_min, box_max,
                 focused ? kPalette[7] : kPalette[30], 8 * s,
                 focused ? 2.0f : 1.0f);
    dl->push_clip_rect(box_min, box_max);
    std::string shown = buf;
    if (password) shown.assign(shown.size(), '*');
    float text_w = CalcTextSize(shown).x;
    float tx = box_min.x + 10 * s;
    if (text_w > box_max.x - box_min.x - 24 * s) tx = box_max.x - 14 * s - text_w;
    if (!shown.empty())
        dl->add_text({tx, box_min.y + 10 * s}, kPalette[1], shown, s);
    if (focused && std::fmod(GetTime(), 1.0) < 0.55) {
        float cx = std::min(box_max.x - 8 * s, tx + text_w + 2);
        dl->add_rect_filled({cx, box_min.y + 8 * s}, {cx + 2, box_max.y - 8 * s},
                            kPalette[16]);
    }
    dl->pop_clip_rect();
    advance(size);
    return changed;
}

bool IsItemHovered() { return g_ctx->last_hovered; }
bool IsItemActive() { return g_ctx->last_active; }
bool IsMouseClicked(int button) {
    return g_ctx && button >= 0 && button <= 2 && g_ctx->io.mouse_clicked[button];
}
bool IsMouseDown(int button) {
    return g_ctx && button >= 0 && button <= 2 && g_ctx->io.mouse_down[button];
}
ImVec2 GetMousePos() { return g_ctx->io.mouse_pos; }

void PushID(const char* id) { g_ctx->id_stack.emplace_back(id ? id : ""); }
void PushID(int id) { g_ctx->id_stack.push_back(std::to_string(id)); }
void PopID() { if (!g_ctx->id_stack.empty()) g_ctx->id_stack.pop_back(); }

void AddMousePosEvent(float x, float y) { if (g_ctx) g_ctx->io.mouse_pos = {x, y}; }
void AddMouseButtonEvent(int button, bool down) {
    if (!g_ctx || button < 0 || button > 2) return;
    if (down && !g_ctx->io.mouse_down[button]) g_ctx->io.mouse_clicked[button] = true;
    if (!down && g_ctx->io.mouse_down[button]) g_ctx->io.mouse_released[button] = true;
    g_ctx->io.mouse_down[button] = down;
}
void AddMouseWheelEvent(float wheel_x, float wheel_y) {
    if (!g_ctx) return;
    g_ctx->io.mouse_wheel_h += wheel_x;
    g_ctx->io.mouse_wheel += wheel_y;
}
void AddInputCharacter(char32_t c) {
    if (!g_ctx || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return;
    if (g_ctx->text_input.size() >= 1024 * 1024) return;
    if (c < 0x80) g_ctx->text_input += char(c);
    else if (c < 0x800) {
        g_ctx->text_input += char(0xc0 | (c >> 6));
        g_ctx->text_input += char(0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        g_ctx->text_input += char(0xe0 | (c >> 12));
        g_ctx->text_input += char(0x80 | ((c >> 6) & 0x3f));
        g_ctx->text_input += char(0x80 | (c & 0x3f));
    } else {
        g_ctx->text_input += char(0xf0 | (c >> 18));
        g_ctx->text_input += char(0x80 | ((c >> 12) & 0x3f));
        g_ctx->text_input += char(0x80 | ((c >> 6) & 0x3f));
        g_ctx->text_input += char(0x80 | (c & 0x3f));
    }
}
void AddInputCharactersUTF8(std::string_view text) {
    if (!g_ctx) return;
    size_t room = g_ctx->text_input.size() < 1024 * 1024
                      ? 1024 * 1024 - g_ctx->text_input.size() : 0;
    g_ctx->text_input += text.substr(0, room);
}
void AddKeyEvent(int android_keycode, bool down) {
    if (g_ctx && down && g_ctx->key_events.size() < 4096)
        g_ctx->key_events.push_back(android_keycode);
}

}

namespace ui {
namespace {

struct LogEntry {
    std::string tag;
    std::string message;
    std::string time;
    LogLevel level = LogLevel::Info;
};

struct Toast {
    std::string message;
    double expires = 0.0;
};

struct Settings {
    float font_scale = 1.0f;
    float opacity = 0.96f;
    int tab_width = 4;
    bool line_numbers = true;
    bool syntax_highlight = true;
    bool show_console = true;
    bool show_files = false;
};

struct Tab {
    TabText file;
    LuauEditor::Widget editor;
    bool dirty = false;
};

struct State {
    std::string workspace;
    AppCallbacks callbacks;
    std::vector<Tab> tabs;
    int active = 0;
    std::vector<LogEntry> logs;
    std::vector<Toast> toasts;
    std::mutex logs_mutex;
    Settings settings;
    bool show_settings = false;
    bool editor_open = false;
    std::string files_path;
    std::vector<TabFile> files;
    bool files_loaded = false;
    float files_scroll = 0.0f;
    float console_scroll = 0.0f;
    std::string undo_text;
    bool clipboard_wait_paste = false;
    bool clipboard_wait_run = false;
    float unit = 1.0f;
    int view = 0;
    float toggle_nx = 0.0f;
    float toggle_ny = 0.0f;
    bool toggle_loaded = false;
    double toggle_retry_at = 0.0;
    bool toggle_load_logged = false;
    bool toggle_dragging = false;
    bool toggle_down = false;
    ImVec2 toggle_down_pos{-1, -1};
    ImVec2 toggle_last{-1, -1};
    ImVec2 toggle_center{-1, -1};
    double open_time = -10.0;
    std::string log_search;
    int log_filter = 0;
    bool rename_open = false;
    char rename_buf[128] = {};
    char search_buf[128] = {};
    int init_count = 0;
};

State& state() {
    static State s;
    return s;
}

void ui_log(const std::string& message) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "EclipseBootstrap", "editor-ui: %s",
                        message.c_str());
#else
    std::fprintf(stderr, "EclipseBootstrap editor-ui: %s\n", message.c_str());
#endif
}

constexpr size_t kMaxTabs = 64;
constexpr size_t kMaxTabText = 8 * 1024 * 1024;

void notify_tabs() {
    State& s = state();
    if (!s.callbacks.tabs_changed) return;
    static const std::vector<TabText> kEmpty;
    s.callbacks.tabs_changed(kEmpty, s.active);
}

Tab& active_tab() {
    State& s = state();
    if (s.tabs.empty()) AddTab(NextTabName(), "", true);
    s.active = std::clamp(s.active, 0, int(s.tabs.size()) - 1);
    return s.tabs[size_t(s.active)];
}

std::vector<TabFile> list_dir(const std::string& path) {
    State& s = state();
    if (s.callbacks.list_files) return s.callbacks.list_files(path);
    std::vector<TabFile> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(path, ec), end;
         it != end && !ec; it.increment(ec)) {
        TabFile f;
        f.name = it->path().filename().string();
        f.path = it->path().string();
        f.is_dir = it->is_directory(ec);
        f.size = f.is_dir ? 0 : it->file_size(ec);
        out.push_back(std::move(f));
        if (out.size() >= 4096) break;
    }
    std::sort(out.begin(), out.end(), [](const TabFile& a, const TabFile& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.name < b.name;
    });
    return out;
}

bool read_file(const std::string& path, std::string& out) {
    State& s = state();
    if (s.callbacks.read_file) return s.callbacks.read_file(path, out);
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    std::streamoff size = in.tellg();
    if (size < 0 || size > std::streamoff(kMaxTabText)) {
        ui_log("files: refusing oversize file " + path);
        return false;
    }
    in.seekg(0);
    out.clear();
    char buf[16384];
    while (in) {
        in.read(buf, sizeof(buf));
        std::streamsize got = in.gcount();
        if (got <= 0) break;
        out.append(buf, size_t(got));
        if (out.size() > kMaxTabText) {
            ui_log("files: refusing oversize file " + path);
            out.clear();
            return false;
        }
    }
    return true;
}

bool write_file(const std::string& path, const std::string& data) {
    State& s = state();
    if (s.callbacks.write_file) return s.callbacks.write_file(path, data);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << data;
    return bool(out);
}

float compute_unit(ImVec2 display, float density) {
    if (!std::isfinite(display.x) || !std::isfinite(display.y) ||
        display.x <= 0.0f || display.y <= 0.0f)
        return 0.0f;
    if (!std::isfinite(density) || density <= 0.0f) density = 1.0f;
    float raw = std::clamp(density, 0.75f, 8.0f);
    float max_dim = std::max(display.x, display.y);
    float min_dim = std::min(display.x, display.y);
    float fit = std::min({1.0f, max_dim / (raw * 800.0f), min_dim / (raw * 379.0f)});
    float g_density = raw * fit;
    int baked = 0;
    if (max_dim >= raw * 1200.0f && min_dim >= raw * 568.5f) baked = 2;
    else if (max_dim >= raw * 1000.0f && min_dim >= raw * 473.75f) baked = 1;
    const float scales[3] = {1.0f, 1.25f, 1.5f};
    int g_scale = baked;
    while (g_scale > 0 &&
           (g_density * scales[g_scale] * 800.0f > max_dim ||
            g_density * scales[g_scale] * 379.0f > min_dim))
        --g_scale;
    float unit = scales[g_scale] * g_density;
    return std::isfinite(unit) && unit > 0.0f ? unit : 0.0f;
}

float anim(const std::string& id, float target, float rate) {
    float& v = g_ctx->anims[id];
    if (!std::isfinite(target)) target = 0.0f;
    if (!std::isfinite(v)) v = target;
    float raw_dt = ImGui::GetIO().delta_time;
    float dt = std::isfinite(raw_dt) ? std::clamp(raw_dt, 0.0f, 0.1f) : 0.0f;
    v += (target - v) * (1.0f - std::exp(-rate * dt));
    if (std::fabs(target - v) < 0.001f) v = target;
    return v;
}

bool hit_clicked(const std::string& id, ImVec2 min, ImVec2 max) {
    return behavior(id, min, max);
}
bool hit_hovered(ImVec2 min, ImVec2 max) {
    return point_in(ImGui::GetIO().mouse_pos, min, max);
}

void drop_shadow(ImVec2 min, ImVec2 max, float r, float u, float alpha) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int i = 7; i >= 1; --i) {
        float e = float(i) * 3.2f * u;
        float af = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 0.0f;
        uint32_t a = uint32_t(af * 255.0f / float(i + 2));
        dl->add_rect_filled({min.x - e, min.y + 8.0f * u - e * 0.35f},
                            {max.x + e, max.y + 8.0f * u + e * 0.35f},
                            IM_COL32(0, 0, 0, a), r + e);
    }
}

void surface_panel(ImVec2 min, ImVec2 max, float r, float u) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    glass::record(min, max, r);
    drop_shadow(min, max, r, u, 0.5f);
    dl->add_rect_gradient(min, max, glass::panel_color(kPalette[25]),
                          glass::panel_color(kPalette[26]), r);
    dl->add_rect(min, max, IM_COL32(0, 0, 0, 153), r, 0.8333f * u);
    dl->add_rect_filled({min.x + r, min.y + 0.8333f * u},
                        {max.x - r, min.y + 1.6667f * u},
                        IM_COL32(255, 255, 255, 18));
}

void surface_track(ImVec2 min, ImVec2 max, float r, float u) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->add_rect_filled(min, max, kPalette[21], r);
    dl->add_rect_filled({min.x + r, min.y}, {max.x - r, min.y + 0.8333f * u},
                        IM_COL32(0, 0, 0, 107));
    dl->add_rect_filled({min.x + r, min.y + 0.8333f * u},
                        {max.x - r, min.y + 1.875f * u}, IM_COL32(0, 0, 0, 66));
    dl->add_rect_filled({min.x + r, max.y - 0.8333f * u},
                        {max.x - r, max.y}, IM_COL32(255, 255, 255, 13));
}

void surface_thumb(ImVec2 min, ImVec2 max, float r, float u, float glow) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (glow > 0.01f) {
        for (int i = 3; i >= 1; --i) {
            float e = float(i) * 1.7f * u;
            dl->add_rect_filled({min.x - e, min.y + 1.6667f * u - e * 0.3f},
                                {max.x + e, max.y + 1.6667f * u + e * 0.3f},
                                IM_COL32(0, 0, 0,
                                     uint32_t(40.0f * std::clamp(glow, 0.0f, 1.0f))),
                            r + e);
        }
    }
    dl->add_rect_gradient(min, max, kPalette[30], kPalette[31], r);
    dl->add_rect(min, max, IM_COL32(0, 0, 0, 217), r, 0.8333f * u);
    dl->add_rect_filled({min.x + r, min.y + 0.8333f * u},
                        {max.x - r, min.y + 1.6667f * u},
                        IM_COL32(255, 255, 255, 41));
}

void draw_icon(int icon, ImVec2 center, float size, ImU32 col, float u) {
    (void)u;
    icon_art::draw(ImGui::GetWindowDrawList(), icon, center, size, col);
}
void text_at(ImVec2 pos, ImU32 col, const std::string& text, float scale,
             ImFontFace face = ImFontFace::Sans) {
    ImGui::GetWindowDrawList()->add_text(pos, col, text, scale, face);
}
ImVec2 text_size(const std::string& text, float scale,
                 ImFontFace face = ImFontFace::Sans) {
    return {font_atlas::measure(face, text, scale),
            font_atlas::line_per_scale(face) * scale};
}

bool key_button(const std::string& id, ImVec2 min, ImVec2 max, const std::string& label,
                int kind, float u, int icon = -1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool hovered = hit_hovered(min, max);
    bool clicked = hit_clicked(id, min, max);
    bool held = g_ctx->active_id == id && ImGui::GetIO().mouse_down[0];
    float hov = anim(id + "/hov", hovered ? 1.0f : 0.0f, 24.0f);
    float press = anim(id + "/press", held ? 1.0f : 0.0f, 32.0f);
    struct Face { ImU32 top, bot, htop, hbot, ptop, pbot, base, text; };
    const Face faces[3] = {
        {IM_COL32(44,47,54,255), IM_COL32(28,30,35,255), IM_COL32(49,53,61,255),
         IM_COL32(31,34,39,255), IM_COL32(39,41,47,255), IM_COL32(25,27,31,255),
         IM_COL32(7,8,10,255), kPalette[1]},
        {IM_COL32(244,246,249,255), IM_COL32(201,206,214,255), IM_COL32(255,255,255,255),
         IM_COL32(221,226,234,255), IM_COL32(221,224,229,255), IM_COL32(181,186,194,255),
         IM_COL32(92,97,106,255), IM_COL32(12,13,16,255)},
        {IM_COL32(229,77,77,255), IM_COL32(184,45,49,255), IM_COL32(246,85,85,255),
         IM_COL32(204,50,55,255), IM_COL32(206,68,68,255), IM_COL32(165,40,44,255),
         IM_COL32(64,10,13,255), kPalette[1]},
    };
    const Face& f = faces[std::clamp(kind, 0, 2)];
    auto mix = [&](ImU32 a, ImU32 b, ImU32 c) {
        ImU32 ab = lerp_col(a, b, hov);
        return lerp_col(ab, c, press);
    };
    float r = 11.6667f * u;
    float drop = (1.0f - press) * 2.5f * u;
    dl->add_rect_filled({min.x, min.y + drop + 2.0f * u}, {max.x, max.y + drop + 2.0f * u},
                        IM_COL32(0, 0, 0, 110), r);
    dl->add_rect_filled({min.x, min.y + drop}, {max.x, max.y + drop}, f.base, r);
    ImVec2 cmin{min.x, min.y - drop * 0.4f};
    ImVec2 cmax{max.x, max.y - drop * 0.4f};
    dl->add_rect_gradient(cmin, cmax, mix(f.top, f.htop, f.ptop),
                          mix(f.bot, f.hbot, f.pbot), r);
    dl->add_rect(cmin, cmax, IM_COL32(0, 0, 0, 235), r, 0.8333f * u);
    dl->add_rect_filled({cmin.x + r, cmin.y + 0.8333f * u},
                        {cmax.x - r, cmin.y + 1.6667f * u},
                        IM_COL32(255, 255, 255, kind == 1 ? 204 : 38));
    float scale = ImGui::GetIO().font_scale * 0.95f;
    ImVec2 ts = text_size(label, scale, ImFontFace::SansSemi);
    float icon_size = icon >= 0 ? 13.3333f * u : 0.0f;
    float total_w = ts.x + (icon >= 0 ? icon_size + 6.6667f * u : 0.0f);
    float content_x = min.x + (max.x - min.x - total_w) * 0.5f;
    if (icon >= 0) {
        draw_icon(icon, {content_x + icon_size * 0.5f, (cmin.y + cmax.y) * 0.5f},
                  icon_size, f.text, u);
        content_x += icon_size + 6.6667f * u;
    }
    text_at({content_x, cmin.y + (cmax.y - cmin.y - ts.y) * 0.5f + 1.0f}, f.text,
            label, scale, ImFontFace::SansSemi);
    return clicked;
}

bool track_button(const std::string& id, ImVec2 min, ImVec2 max, int icon,
                  const std::string& label, float u, bool show_label) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool hovered = hit_hovered(min, max);
    bool clicked = hit_clicked(id, min, max);
    bool held = g_ctx->active_id == id && ImGui::GetIO().mouse_down[0];
    float hov = anim(id + "/hov", hovered ? 1.0f : 0.0f, 24.0f);
    float press = anim(id + "/press", held ? 1.0f : 0.0f, 32.0f);
    float inset = 2.5f * u + press * 0.8333f * u;
    ImVec2 tmin{min.x + inset, min.y + inset};
    ImVec2 tmax{max.x - inset, max.y - inset};
    if (hov > 0.01f || press > 0.01f || true) {
        dl->alpha_mul *= 0.55f + 0.45f * std::max(hov, press);
        surface_thumb(tmin, tmax, 7.5f * u, u, hov);
        dl->alpha_mul /= 0.55f + 0.45f * std::max(hov, press);
    }
    float scale = ImGui::GetIO().font_scale * 0.9f;
    float icon_size = 13.3333f * u;
    if (show_label && !label.empty()) {
        ImVec2 ts = text_size(label, scale, ImFontFace::SansSemi);
        float total = icon_size + 6.6667f * u + ts.x;
        float x = min.x + (max.x - min.x - total) * 0.5f;
        draw_icon(icon, {x + icon_size * 0.5f, (min.y + max.y) * 0.5f}, icon_size,
                  kPalette[2], u);
        text_at({x + icon_size + 6.6667f * u,
                 min.y + (max.y - min.y - ts.y) * 0.5f + 1.0f},
                hov > 0.5f ? kPalette[1] : kPalette[2], label, scale,
                ImFontFace::SansSemi);
    } else {
        draw_icon(icon, {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f}, icon_size,
                  kPalette[2], u);
    }
    return clicked;
}

void push_plain(const char* title, ImVec2 pos, ImVec2 size) {
    ImGuiContext::Window w;
    w.title = title;
    w.pos = pos;
    w.size = size;
    w.indent = 0.0f;
    w.cursor = pos;
    w.line_start = pos;
    g_ctx->windows.push_back(std::move(w));
    ImGui::GetWindowDrawList()->push_clip_rect(pos, pos + size);
}
void pop_plain() {
    ImGui::GetWindowDrawList()->pop_clip_rect();
    if (!g_ctx->windows.empty()) g_ctx->windows.pop_back();
}

void draw_toasts(ImVec2 display) {
    State& s = state();
    float u = s.unit;
    double now = ImGui::GetTime();
    std::vector<Toast> toasts;
    {
        std::lock_guard<std::mutex> lock(s.logs_mutex);
        std::erase_if(s.toasts, [&](const Toast& t) { return t.expires < now; });
        toasts = s.toasts;
    }
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    float scale = ImGui::GetIO().font_scale;
    float y = display.y - 18.0f * u;
    for (const Toast& t : toasts) {
        ImVec2 ts = text_size(t.message, scale);
        ImVec2 size{ts.x + 32.0f * u, 37.5f * u};
        ImVec2 pos{(display.x - size.x) * 0.5f, y - size.y};
        drop_shadow(pos, pos + size, 9.1667f * u, u, 0.7f);
        dl->add_rect_gradient(pos, pos + size, kPalette[28], kPalette[29], 9.1667f * u);
        dl->add_rect(pos, pos + size, IM_COL32(0, 0, 0, 230), 9.1667f * u, 0.8333f * u);
        dl->add_rect_filled({pos.x + 9.1667f * u, pos.y + 0.8333f * u},
                            {pos.x + size.x - 9.1667f * u, pos.y + 1.6667f * u},
                            IM_COL32(255, 255, 255, 23));
        text_at({pos.x + 16.0f * u, pos.y + (size.y - ts.y) * 0.5f + 1.0f},
                kPalette[1], t.message, scale);
        y = pos.y - 8.3333f * u;
    }
}

void draw_tabs_panel(ImVec2 min, ImVec2 max, float u) {
    State& s = state();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    surface_panel(min, max, 10.4167f * u, u);
    float pad = 12.5f * u;
    float scale = ImGui::GetIO().font_scale;
    text_at({min.x + pad, min.y + pad + 1.0f}, kPalette[1], "Tabs", scale,
            ImFontFace::SansSemi);
    ImVec2 add_min{max.x - pad - 23.3333f * u, min.y + pad - 2.0f * u};
    ImVec2 add_max{add_min.x + 23.3333f * u, add_min.y + 23.3333f * u};
    bool add_hov = hit_hovered(add_min, add_max);
    if (add_hov) surface_thumb(add_min, add_max, 7.5f * u, u, 1.0f);
    draw_icon(8, {(add_min.x + add_max.x) * 0.5f, (add_min.y + add_max.y) * 0.5f},
              13.3333f * u, kPalette[2], u);
    if (hit_clicked("tab.add", add_min, add_max)) AddTab(NextTabName(), "", true);
    float row_h = 27.0833f * u;
    float pitch = 35.4167f * u;
    float y = min.y + pad + 19.1667f * u + 8.3333f * u;
    int close_index = -1;
    dl->push_clip_rect({min.x + 5.0f * u, y - 4.0f * u},
                       {max.x - 5.0f * u, max.y - pad});
    for (int i = 0; i < int(s.tabs.size()); ++i) {
        if (y + row_h > max.y - pad + pitch) break;
        Tab& tab = s.tabs[size_t(i)];
        ImVec2 rmin{min.x + pad - 5.0f * u, y};
        ImVec2 rmax{max.x - pad + 5.0f * u, y + row_h};
        bool active = i == s.active;
        bool hov = hit_hovered(rmin, rmax);
        float a = anim("tab" + std::to_string(i), active ? 1.0f : hov ? 0.45f : 0.0f, 24.0f);
        if (a > 0.02f) {
            dl->alpha_mul *= a;
            surface_thumb(rmin, rmax, 7.5f * u, u, a);
            dl->alpha_mul /= a;
        }
        if (tab.dirty) {
            ImVec2 led{rmin.x + 10.0f * u, (rmin.y + rmax.y) * 0.5f};
            dl->add_circle_filled(led, 5.0f * u, IM_COL32(61, 220, 132, 46));
            dl->add_circle_filled(led, 2.9167f * u, kPalette[13]);
            dl->add_circle_filled({led.x - 0.8333f * u, led.y - 0.8333f * u},
                                  0.8333f * u, IM_COL32(255, 255, 255, 160));
        }
        std::string label = tab.file.name.substr(0, 128);
        float avail = rmax.x - rmin.x - 34.0f * u;
        while (!label.empty() && text_size(label, scale * 0.92f).x > avail)
            label.pop_back();
        text_at({rmin.x + 16.6667f * u,
                 rmin.y + (row_h - text_size(label, scale * 0.92f).y) * 0.5f + 1.0f},
                active ? kPalette[1] : kPalette[2], label, scale * 0.92f);
        ImVec2 cmin{rmax.x - 24.0f * u, rmin.y + 3.0f * u};
        ImVec2 cmax{rmax.x - 3.0f * u, rmax.y - 3.0f * u};
        bool chov = hit_hovered(cmin, cmax);
        draw_icon(2, {(cmin.x + cmax.x) * 0.5f, (cmin.y + cmax.y) * 0.5f}, 12.5f * u,
                  IM_COL32(163, 170, 181, chov ? 255 : 90), u);
        if (hit_clicked("tab.close" + std::to_string(i), cmin, cmax) && s.tabs.size() > 1)
            close_index = i;
        else if (hit_clicked("tab" + std::to_string(i), rmin, {cmin.x, rmax.y}))
            s.active = i;
        y += pitch;
    }
    dl->pop_clip_rect();
    if (close_index >= 0) {
        s.tabs.erase(s.tabs.begin() + close_index);
        s.active = std::clamp(s.active, 0, int(s.tabs.size()) - 1);
        notify_tabs();
    }
}

void draw_files_view(ImVec2 min, ImVec2 max, float u) {
    State& s = state();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pad = 12.5f * u;
    float scale = ImGui::GetIO().font_scale;
    if (!s.files_loaded) {
        if (s.files_path.empty()) s.files_path = s.workspace;
        s.files = list_dir(s.files_path);
        s.files_loaded = true;
        s.files_scroll = 0.0f;
        ui_log("files: listed " + std::to_string(s.files.size()) +
               " entries in " + s.files_path);
    }
    if (!std::isfinite(s.files_scroll) || s.files_scroll < 0.0f)
        s.files_scroll = 0.0f;
    std::string title = s.files_path == s.workspace ? "Workspace" : s.files_path;
    float header_y = min.y + pad;
    float title_x = min.x + pad;
    if (s.files_path != s.workspace) {
        ImVec2 umin{title_x, header_y};
        ImVec2 umax{umin.x + 37.5f * u, umin.y + 37.5f * u};
        surface_track(umin, umax, 10.0f * u, u);
        if (track_button("files.up", umin, umax, 15, "", u, false)) {
            std::filesystem::path pth(s.files_path);
            s.files_path = pth.parent_path().string();
            s.files_loaded = false;
        }
        title_x = umax.x + 10.4167f * u;
    }
    text_at({title_x, header_y + 8.0f * u}, kPalette[1], title, scale);
    ImVec2 cmin{max.x - pad - 110.0f * u, header_y};
    ImVec2 cmax{max.x - pad, header_y + 37.5f * u};
    surface_track(cmin, cmax, 10.0f * u, u);
    if (track_button("files.clear", cmin, cmax, 7, "Clear all", u, true)) {
        s.files_loaded = false;
    }
    float list_y = header_y + 37.5f * u + 8.3333f * u;
    float row_h = 27.0833f * u;
    float pitch = 31.25f * u;
    if (s.files.empty()) {
        text_at({min.x + pad, list_y + 6.0f * u}, kPalette[3],
                s.files_path == s.workspace ? "The workspace is empty"
                                            : "This folder is empty",
                scale);
        return;
    }
    dl->push_clip_rect({min.x + 5.0f * u, list_y}, {max.x - 5.0f * u, max.y - pad});
    float y = list_y - s.files_scroll;
    for (size_t i = 0; i < s.files.size(); ++i) {
        const TabFile& f = s.files[i];
        ImVec2 rmin{min.x + pad - 5.0f * u, y};
        ImVec2 rmax{max.x - pad + 5.0f * u, y + row_h};
        if (rmax.y > list_y && rmin.y < max.y - pad) {
            bool hov = hit_hovered(rmin, rmax);
            if (hov) dl->add_rect_filled(rmin, rmax, kPalette[23], 7.5f * u);
            draw_icon(f.is_dir ? 13 : 14, {rmin.x + 16.0f * u, (rmin.y + rmax.y) * 0.5f},
                      13.3333f * u, kPalette[2], u);
            text_at({rmin.x + 32.0f * u,
                     rmin.y + (row_h - text_size(f.name, scale * 0.92f).y) * 0.5f + 1.0f},
                    kPalette[1], f.name, scale * 0.92f);
            if (!f.is_dir) {
                std::string meta = std::to_string(f.size) + " B";
                text_at({rmax.x - 10.0f * u - text_size(meta, scale * 0.85f).x,
                         rmin.y + (row_h - text_size(meta, scale * 0.85f).y) * 0.5f + 1.0f},
                        kPalette[3], meta, scale * 0.85f);
            }
            if (hit_clicked("file" + std::to_string(i), rmin, rmax)) {
                if (f.is_dir) {
                    s.files_path = f.path;
                    s.files_loaded = false;
                } else {
                    std::string text;
                    if (read_file(f.path, text)) {
                        PushTab(f, text);
                        s.view = 0;
                    } else {
                        PushLog("files", "could not open " + f.name, LogLevel::Error);
                    }
                }
            }
        }
        y += pitch;
    }
    dl->pop_clip_rect();
    if (hit_hovered({min.x, list_y}, {max.x, max.y}))
        s.files_scroll = std::clamp(
            s.files_scroll - ImGui::GetIO().mouse_wheel * 42.0f * u, 0.0f,
            std::max(0.0f, float(s.files.size()) * pitch - (max.y - pad - list_y)));
}

void draw_logs_view(ImVec2 min, ImVec2 max, float u) {
    State& s = state();
    s.search_buf[sizeof(s.search_buf) - 1] = '\0';
    s.log_filter = std::clamp(s.log_filter, 0, 3);
    if (!std::isfinite(s.console_scroll) || s.console_scroll < 0.0f)
        s.console_scroll = 0.0f;
    if (max.x - min.x < 40.0f * u || max.y - min.y < 40.0f * u) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pad = 8.3333f * u;
    float scale = ImGui::GetIO().font_scale;
    float header_h = 22.9167f * u;
    float content_w = max.x - min.x - pad * 2.0f;
    float seg_w = std::min(200.0f * u, content_w * 0.45f);
    ImVec2 smin{min.x + pad, min.y + pad};
    ImVec2 smax{max.x - pad - seg_w - 5.8333f * u, smin.y + header_h + 8.0f * u};
    surface_track(smin, smax, 7.5f * u, u);
    draw_icon(9, {smin.x + 13.3333f * u, (smin.y + smax.y) * 0.5f}, 10.8333f * u,
              kPalette[3], u);
    push_plain("##search", smin, smax - smin);
    ImGui::SetCursorScreenPos({smin.x + 6.0f * u, smin.y + 2.0f * u});
    if (s.search_buf[0] == '\0')
        text_at({smin.x + 23.3333f * u, smin.y + 7.0f * u}, kPalette[3], "Search...",
                scale * 0.9f);
    ImGui::InputText("##logsearch", s.search_buf, sizeof(s.search_buf), false);
    pop_plain();
    s.log_search = s.search_buf;
    const char* segs[4] = {"All", "Prints", "Warns", "Errors"};
    ImVec2 gmin{smax.x + 5.8333f * u, smin.y};
    ImVec2 gmax{max.x - pad, smax.y};
    surface_track(gmin, gmax, 7.5f * u, u);
    float seg_each = (gmax.x - gmin.x - 5.0f * u) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        ImVec2 bmin{gmin.x + 2.5f * u + seg_each * float(i), gmin.y + 2.5f * u};
        ImVec2 bmax{bmin.x + seg_each, gmax.y - 2.5f * u};
        if (s.log_filter == i) surface_thumb(bmin, bmax, 5.4167f * u, u, 0.6f);
        ImU32 led = i == 1 ? kPalette[12] : i == 2 ? kPalette[11] : i == 3 ? kPalette[10]
                                                                            : kPalette[13];
        dl->add_circle_filled({bmin.x + 9.0f * u, (bmin.y + bmax.y) * 0.5f},
                              2.9167f * u, led);
        ImVec2 ts = text_size(segs[i], scale * 0.8f);
        text_at({bmin.x + 16.0f * u, bmin.y + (bmax.y - bmin.y - ts.y) * 0.5f + 1.0f},
                s.log_filter == i ? kPalette[1] : kPalette[2], segs[i], scale * 0.8f);
        if (hit_clicked("logseg" + std::to_string(i), bmin, bmax)) s.log_filter = i;
    }
    float list_y = smax.y + 5.0f * u;
    dl->push_clip_rect({min.x + pad, list_y}, {max.x - pad, max.y - pad});
    float y = list_y - s.console_scroll;
    float row_h = 19.1667f * u;
    std::vector<LogEntry> logs;
    {
        std::lock_guard<std::mutex> lock(s.logs_mutex);
        logs = s.logs;
    }
    for (const LogEntry& e : logs) {
        bool show = s.log_filter == 0 ||
                    (s.log_filter == 1 && (e.level == LogLevel::Output || e.level == LogLevel::Info)) ||
                    (s.log_filter == 2 && e.level == LogLevel::Warn) ||
                    (s.log_filter == 3 && e.level == LogLevel::Error);
        if (!s.log_search.empty() &&
            e.message.find(s.log_search) == std::string::npos &&
            e.tag.find(s.log_search) == std::string::npos)
            show = false;
        if (!show) continue;
        if (y + row_h > list_y && y < max.y - pad) {
            ImU32 col = e.level == LogLevel::Error ? kPalette[10]
                        : e.level == LogLevel::Warn ? kPalette[11]
                        : e.level == LogLevel::Output ? kPalette[13] : kPalette[12];
            dl->add_circle_filled({min.x + pad + 6.0f * u, y + row_h * 0.5f},
                                  2.9167f * u, col);
            float tx = min.x + pad + 16.0f * u;
            if (!e.time.empty()) {
                text_at({tx, y + 2.0f * u}, kPalette[3], e.time, scale * 0.85f,
                        ImFontFace::Mono);
                tx += text_size(e.time, scale * 0.85f, ImFontFace::Mono).x + 8.0f * u;
            }
            std::string line = e.tag.empty() ? e.message : "[" + e.tag + "] " + e.message;
            text_at({tx, y + 2.0f * u}, kPalette[1], line, scale * 0.9f, ImFontFace::Mono);
        }
        y += row_h;
    }
    dl->pop_clip_rect();
    if (hit_hovered({min.x, list_y}, {max.x, max.y}))
        s.console_scroll = std::clamp(
            s.console_scroll - ImGui::GetIO().mouse_wheel * 42.0f * u, 0.0f,
            std::max(0.0f, y + s.console_scroll - (max.y - pad)));
}

void draw_editor_view(ImVec2 min, ImVec2 max, float u) {
    State& s = state();
    float pad = 12.5f * u;
    ImVec2 code_min{min.x + pad, min.y + pad};
    ImVec2 code_max{max.x - pad, max.y - pad - 37.5f * u - 8.3333f * u};
    surface_track(code_min, code_max, 10.8333f * u, u);
    Tab& tab = active_tab();
    uint64_t before = tab.editor.Version();
    push_plain("##code", code_min, code_max - code_min);
    ImGui::SetCursorScreenPos(code_min);
    tab.editor.Draw("##editor", code_max - code_min);
    pop_plain();
    if (tab.editor.Version() != before) {
        tab.dirty = true;
        notify_tabs();
    }
    float row_y = max.y - pad - 37.5f * u;
    float row_h = 37.5f * u;
    float avail = max.x - min.x - pad * 2.0f;
    float exec_w = 90.4167f * u;
    float gap = 10.4167f * u;
    const float mins[4] = {102.0833f, 70.8333f, 86.25f, 69.1667f};
    float track_w = 0.0f;
    for (float m : mins) track_w += m * u;
    track_w += (1.6667f * 2.0f + 2.5f * 4.0f) * u;
    bool labels = exec_w + gap * 2.0f + track_w <= avail;
    if (!labels) {
        exec_w = std::min(exec_w, avail * 0.3f);
        track_w = avail - exec_w - gap * 2.0f;
    }
    float x = min.x + pad;
    if (key_button("ed.execute", {x, row_y}, {x + exec_w, row_y + row_h}, "Execute", 1, u, 3))
        RunActive();
    x += exec_w + gap;
    const char* labels4[4] = {"Run copied", "Paste", "Rename", "Clear"};
    const int icons4[4] = {4, 5, 6, 7};
    float track_each = labels ? 0.0f : track_w * 0.5f;
    for (int track = 0; track < 2; ++track) {
        float tw = labels ? (mins[track * 2] + mins[track * 2 + 1] + 1.6667f + 10.0f) * u
                          : track_each;
        ImVec2 tmin{x, row_y};
        ImVec2 tmax{x + tw, row_y + row_h};
        surface_track(tmin, tmax, 10.0f * u, u);
        float bx = tmin.x + 2.5f * u;
        for (int b = 0; b < 2; ++b) {
            int idx = track * 2 + b;
            float bw = labels ? mins[idx] * u
                              : (tw - 5.0f * u - 1.6667f * u) * 0.5f;
            ImVec2 bmin{bx, row_y};
            ImVec2 bmax{bx + bw, row_y + row_h};
            if (track_button(std::string("ed.") + labels4[idx], bmin, bmax, icons4[idx],
                             labels4[idx], u, labels)) {
                if (idx == 0) {
                    s.clipboard_wait_run = true;
                    s.clipboard_wait_paste = false;
                    if (s.callbacks.get_clipboard) s.callbacks.get_clipboard();
                } else if (idx == 1) {
                    RequestClipboard(ClipWait::Paste);
                } else if (idx == 2) {
                    s.rename_open = true;
                    std::snprintf(s.rename_buf, sizeof(s.rename_buf), "%s",
                                  tab.file.name.c_str());
                } else {
                    LuauEditor::Clear();
                }
            }
            bx += bw + 1.6667f * u;
        }
        x += tw + gap;
    }
}

void draw_rename_modal(ImVec2 display, float u) {
    State& s = state();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    s.rename_buf[sizeof(s.rename_buf) - 1] = '\0';
    dl->add_rect_filled({0, 0}, display, kPalette[22]);
    ImVec2 size{std::clamp(std::min(display.x - 40.0f * u, 340.0f * u), 0.0f,
                           std::max(0.0f, display.x)),
                std::min(150.0f * u, std::max(0.0f, display.y))};
    if (size.x < 80.0f * u || size.y < 80.0f * u) return;
    ImVec2 pos{(display.x - size.x) * 0.5f, (display.y - size.y) * 0.5f};
    drop_shadow(pos, pos + size, 9.1667f * u, u, 0.7f);
    dl->add_rect_gradient(pos, pos + size, kPalette[28], kPalette[29], 9.1667f * u);
    dl->add_rect(pos, pos + size, IM_COL32(0, 0, 0, 230), 9.1667f * u, 0.8333f * u);
    float scale = ImGui::GetIO().font_scale;
    text_at({pos.x + 16.0f * u, pos.y + 14.0f * u}, kPalette[1], "Rename tab", scale,
            ImFontFace::SansSemi);
    ImVec2 imin{pos.x + 16.0f * u, pos.y + 44.0f * u};
    ImVec2 imax{pos.x + size.x - 16.0f * u, imin.y + 37.5f * u};
    surface_track(imin, imax, 7.5f * u, u);
    push_plain("##rename", imin, imax - imin);
    ImGui::SetCursorScreenPos({imin.x + 6.0f * u, imin.y + 2.0f * u});
    ImGui::InputText("##renameinput", s.rename_buf, sizeof(s.rename_buf), false);
    pop_plain();
    float bw = std::max(0.0f, (size.x - 32.0f * u - 6.6667f * u) * 0.5f);
    float by = pos.y + size.y - 16.0f * u - 37.5f * u;
    if (key_button("rename.cancel", {pos.x + 16.0f * u, by},
                   {pos.x + 16.0f * u + bw, by + 37.5f * u}, "Cancel", 0, u))
        s.rename_open = false;
    if (key_button("rename.ok", {pos.x + 16.0f * u + bw + 6.6667f * u, by},
                   {pos.x + size.x - 16.0f * u, by + 37.5f * u}, "OK", 1, u)) {
        if (s.rename_buf[0] != '\0') {
            active_tab().file.name = s.rename_buf;
            notify_tabs();
        }
        s.rename_open = false;
    }
}

void draw_panel(ImVec2 display, float u) {
    State& s = state();
    if (s.view < 0 || s.view > 2) s.view = 0;
    bool landscape = display.x >= display.y;
    float inset = 10.0f * u;
    ImVec2 avail{std::max(0.0f, display.x - inset * 2.0f),
                 std::max(0.0f, display.y - inset * 2.0f)};
    ImVec2 desired = landscape ? ImVec2{752.0833f * u, 354.5833f * u}
                               : ImVec2{416.6667f * u, 752.0833f * u};
    ImVec2 panel_size{std::min(desired.x, avail.x), std::min(desired.y, avail.y)};
    ImVec2 panel{std::floor((display.x - panel_size.x) * 0.5f),
                 std::floor((display.y - panel_size.y) * 0.5f)};
    ImVec2 panel_max = panel + panel_size;
    float tabs_size = glass::tabs_strip_size(landscape, panel_size.x, panel_size.y, u);
    bool editor_view = s.view == 0;
    ImVec2 main_min, main_max, tabs_min, tabs_max;
    if (landscape) {
        float tabs_w = editor_view ? tabs_size : 0.0f;
        main_min = {panel.x + 60.4167f * u, panel.y};
        main_max = {panel_max.x - (editor_view ? tabs_w + 16.6667f * u : 0.0f), panel_max.y};
        tabs_min = {panel_max.x - tabs_w, panel.y};
        tabs_max = panel_max;
    } else {
        float tabs_h = editor_view ? tabs_size : 0.0f;
        main_min = {panel.x, panel.y + 56.25f * u};
        main_max = {panel_max.x, panel_max.y - (editor_view ? tabs_h + 12.5f * u : 0.0f)};
        tabs_min = {panel.x, panel_max.y - tabs_h};
        tabs_max = panel_max;
    }
    if (panel_size.x < 120.0f * u || panel_size.y < 80.0f * u) return;
    main_max.x = std::max(main_max.x, main_min.x);
    main_max.y = std::max(main_max.y, main_min.y);
    surface_panel(main_min, main_max, 10.4167f * u, u);
    if (s.view == 0) draw_editor_view(main_min, main_max, u);
    else if (s.view == 1) draw_logs_view(main_min, main_max, u);
    else draw_files_view(main_min, main_max, u);
    if (editor_view && tabs_max.x > tabs_min.x && tabs_max.y > tabs_min.y)
        draw_tabs_panel(tabs_min, tabs_max, u);
    float rail_thick = 43.75f * u;
    float rail_len = std::min(landscape ? panel_size.y : panel_size.x, 162.5f * u);
    ImVec2 rail_min, rail_max;
    if (landscape) {
        rail_min = {panel.x, panel.y + (panel_size.y - rail_len) * 0.5f};
        rail_max = {panel.x + rail_thick, rail_min.y + rail_len};
    } else {
        rail_min = {panel.x + (panel_size.x - rail_len) * 0.5f, panel.y};
        rail_max = {rail_min.x + rail_len, panel.y + rail_thick};
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    glass::record(rail_min, rail_max, 12.5f * u);
    drop_shadow(rail_min, rail_max, 12.5f * u, u, 0.5f);
    dl->add_rect_gradient(rail_min, rail_max, glass::panel_color(kPalette[25]),
                          glass::panel_color(kPalette[26]), 12.5f * u);
    dl->add_rect(rail_min, rail_max, IM_COL32(0, 0, 0, 153), 12.5f * u, 0.8333f * u);
    const int icons[4] = {0, 1, 13, 2};
    const char* ids[4] = {"rail.editor", "rail.logs", "rail.files", "rail.close"};
    float item = 35.4167f * u;
    float pitch = 39.5833f * u;
    float start = (rail_len - (pitch * 3.0f + item)) * 0.5f;
    for (int i = 0; i < 4; ++i) {
        ImVec2 imin, imax;
        if (landscape) {
            imin = {rail_min.x + (rail_thick - item) * 0.5f, rail_min.y + start + pitch * float(i)};
        } else {
            imin = {rail_min.x + start + pitch * float(i), rail_min.y + (rail_thick - item) * 0.5f};
        }
        imax = imin + ImVec2{item, item};
        bool selected = i < 3 && s.view == i;
        bool hov = hit_hovered(imin, imax);
        float a = anim(ids[i], selected ? 1.0f : hov ? 0.6f : 0.0f, 24.0f);
        if (a > 0.02f) {
            dl->alpha_mul *= a * 0.85f;
            surface_thumb(imin, imax, 9.1667f * u, u, a);
            dl->alpha_mul /= a * 0.85f;
        }
        uint32_t alpha = i == 3 ? 128 : 204;
        draw_icon(icons[i], {(imin.x + imax.x) * 0.5f, (imin.y + imax.y) * 0.5f},
                  18.3333f * u, IM_COL32(242, 244, 247, alpha), u);
        if (hit_clicked(ids[i], imin, imax)) {
            if (i == 3) s.editor_open = false;
            else {
                s.view = i;
                if (i == 2) s.files_loaded = false;
            }
        }
    }
    if (s.rename_open) draw_rename_modal(display, u);
}

std::string overlay_path() {
    State& s = state();
    if (s.workspace.empty()) return {};
    std::filesystem::path ws(s.workspace);
    std::filesystem::path internals = ws.parent_path() / "Internals";
    std::error_code ec;
    if (std::filesystem::is_directory(internals, ec))
        return (internals / "overlay.txt").string();
    return (ws / "overlay.txt").string();
}

void load_toggle() {
    State& s = state();
    if (s.toggle_loaded) return;
    double now = ImGui::GetTime();
    if (!std::isfinite(now)) now = 0.0;
    if (s.toggle_retry_at > now && s.toggle_retry_at <= now + 2.0) return;
    s.toggle_retry_at = now + 1.0;
    std::string path = overlay_path();
    if (path.empty()) {
        if (!s.toggle_load_logged) {
            s.toggle_load_logged = true;
            ui_log("toggle: no workspace yet; using default position, "
                   "will retry after grant");
        }
        return;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (!s.toggle_load_logged) {
            s.toggle_load_logged = true;
            ui_log("toggle: overlay.txt not readable at " + path +
                   "; using default position, will retry after grant");
        }
        return;
    }
    s.toggle_loaded = true;
    char buf[256] = {};
    in.read(buf, sizeof(buf) - 1);
    char token[32] = {};
    float x = 0.0f, y = 0.0f;
    if (std::sscanf(buf, "%31s %f %f", token, &x, &y) == 3 &&
        std::strcmp(token, "open") == 0 && std::isfinite(x) &&
        std::isfinite(y) && x >= 0.0f && x <= 1.0f && y >= 0.0f &&
        y <= 1.0f) {
        s.toggle_nx = x;
        s.toggle_ny = y;
        ui_log("toggle: restored position from " + path);
    } else {
        ui_log("toggle: overlay.txt invalid at " + path +
               "; using default position");
    }
}

void save_toggle() {
    State& s = state();
    std::string path = overlay_path();
    if (path.empty() || !std::isfinite(s.toggle_nx) ||
        !std::isfinite(s.toggle_ny))
        return;
    std::error_code ec;
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            ui_log("toggle: cannot write " + tmp);
            return;
        }
        out << "open " << std::clamp(s.toggle_nx, 0.0f, 1.0f) << ' '
            << std::clamp(s.toggle_ny, 0.0f, 1.0f) << '\n';
        if (!out) return;
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) ui_log("toggle: rename to " + path + " failed");
}

void draw_toggle(ImVec2 display, float u) {
    State& s = state();
    load_toggle();
    ImGuiIO& io = ImGui::GetIO();
    if (!std::isfinite(s.toggle_nx)) s.toggle_nx = 0.0f;
    if (!std::isfinite(s.toggle_ny)) s.toggle_ny = 0.0f;
    s.toggle_nx = std::clamp(s.toggle_nx, 0.0f, 1.0f);
    s.toggle_ny = std::clamp(s.toggle_ny, 0.0f, 1.0f);
    if (s.toggle_down && !io.mouse_down[0] && !io.mouse_released[0]) {
        s.toggle_down = false;
        s.toggle_dragging = false;
    }
    float r = 25.0f * u;
    ImVec2 lo{30.0f * u, 30.0f * u};
    ImVec2 hi{display.x - 30.0f * u, display.y - 30.0f * u};
    if (hi.x < lo.x) hi.x = lo.x;
    if (hi.y < lo.y) hi.y = lo.y;
    ImVec2 center{std::clamp(s.toggle_nx * display.x, lo.x, hi.x),
                  std::clamp(s.toggle_ny * display.y, lo.y, hi.y)};
    if (s.toggle_down && io.mouse_down[0]) {
        ImVec2 delta = io.mouse_pos - s.toggle_last;
        float dist = std::hypot(io.mouse_pos.x - s.toggle_down_pos.x,
                                io.mouse_pos.y - s.toggle_down_pos.y);
        if (dist >= 8.0f * u) s.toggle_dragging = true;
        if (s.toggle_dragging) {
            center.x = std::clamp(center.x + delta.x, lo.x, hi.x);
            center.y = std::clamp(center.y + delta.y, lo.y, hi.y);
        }
    }
    s.toggle_last = io.mouse_pos;
    ImVec2 min{center.x - r, center.y - r};
    ImVec2 max{center.x + r, center.y + r};
    bool hovered = hit_hovered(min, max);
    if (hovered) io.want_capture_mouse = true;
    if (hovered && io.mouse_clicked[0]) {
        s.toggle_down = true;
        s.toggle_dragging = false;
        s.toggle_down_pos = io.mouse_pos;
        s.toggle_last = io.mouse_pos;
        g_ctx->active_id = "open";
    }
    bool released = s.toggle_down && io.mouse_released[0];
    bool was_dragging = s.toggle_dragging;
    if (released) {
        s.toggle_down = false;
        s.toggle_dragging = false;
    }
    s.toggle_nx = display.x > 0 ? center.x / display.x : 0.0f;
    s.toggle_ny = display.y > 0 ? center.y / display.y : 0.0f;
    if (std::fabs(center.x - lo.x) < 0.5f) s.toggle_nx = 0.0f;
    if (std::fabs(center.x - hi.x) < 0.5f) s.toggle_nx = 1.0f;
    if (std::fabs(center.y - lo.y) < 0.5f) s.toggle_ny = 0.0f;
    if (std::fabs(center.y - hi.y) < 0.5f) s.toggle_ny = 1.0f;
    s.toggle_center = center;
    if (released && was_dragging) save_toggle();
    if (released && !was_dragging && hovered) {
        s.editor_open = true;
        s.open_time = ImGui::GetTime();
        ui_log("toggle: opening editor, tabs=" +
               std::to_string(s.tabs.size()) +
               " view=" + std::to_string(s.view));
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float hov = anim("open/hov", hovered ? 1.0f : 0.0f, 24.0f);
    float press = anim("open/press",
                       (s.toggle_down && !s.toggle_dragging) ? 1.0f : 0.0f, 32.0f);
    ImVec2 dc{std::floor(center.x), std::floor(center.y)};
    glass::record({dc.x - r, dc.y - r}, {dc.x + r, dc.y + r}, r);
    drop_shadow({dc.x - r, dc.y - r}, {dc.x + r, dc.y + r}, r, u, 0.5f);
    dl->add_rect_gradient({dc.x - r, dc.y - r}, {dc.x + r, dc.y + r},
                          lerp_col(IM_COL32(44,47,54,242), IM_COL32(49,53,61,242), hov),
                          lerp_col(IM_COL32(28,30,35,242), IM_COL32(31,34,39,242), hov), r);
    dl->add_rect({dc.x - r, dc.y - r}, {dc.x + r, dc.y + r},
                 IM_COL32(0, 0, 0, 235), r, 0.8333f * u);
    dl->add_rect_filled({dc.x - r * 0.55f, dc.y - r + 0.8333f * u},
                        {dc.x + r * 0.55f, dc.y - r + 1.6667f * u},
                        IM_COL32(255, 255, 255, 38));
    ImVec2 logo_center{dc.x, dc.y + press * 0.8333f * u};
    icon_art::draw(dl, 0, logo_center, 25.8333f * u, IM_COL32(95, 178, 255, 140),
                   2.5f * u);
    icon_art::draw(dl, 0, logo_center, 25.8333f * u, kPalette[1]);
}

}

void AppInit(const char* workspace_path, const AppCallbacks& callbacks) {
    State& s = state();
    ++s.init_count;
    s.workspace = workspace_path ? workspace_path : "";
    s.files_path = s.workspace;
    s.callbacks = callbacks;
    s.editor_open = false;
    s.view = 0;
    s.rename_open = false;
    s.rename_buf[0] = '\0';
    s.search_buf[0] = '\0';
    s.log_search.clear();
    s.log_filter = 0;
    s.files.clear();
    s.files_loaded = false;
    s.files_scroll = 0.0f;
    s.console_scroll = 0.0f;
    s.clipboard_wait_paste = false;
    s.clipboard_wait_run = false;
    s.toggle_loaded = false;
    s.toggle_retry_at = 0.0;
    s.toggle_load_logged = false;
    s.toggle_down = false;
    s.toggle_dragging = false;
    s.toggle_center = {-1, -1};
    s.open_time = -10.0;
    if (s.tabs.empty()) AddTab(NextTabName(), "-- Eclipse\n", true);
    else s.active = std::clamp(s.active, 0, int(s.tabs.size()) - 1);
    ui_log("init #" + std::to_string(s.init_count) + " workspace=" +
           (s.workspace.empty() ? std::string("<none>") : s.workspace) +
           " tabs=" + std::to_string(s.tabs.size()) +
           " active=" + std::to_string(s.active));
}

void AppSetEditorOpen(bool open) {
    State& s = state();
    s.editor_open = open;
    if (open) s.open_time = -10.0;
}
bool AppEditorOpen() { return state().editor_open; }

void AppFrame() {
    State& s = state();
    glass::begin_frame();
    ImVec2 display = ImGui::GetIO().display_size;
    if (!std::isfinite(display.x) || !std::isfinite(display.y) ||
        display.x < 64.0f || display.y < 64.0f)
        return;
    float density = ImGui::GetIO().density;
    if (!std::isfinite(density) || density <= 0.0f) density = 1.0f;
    s.unit = compute_unit(display, density);
    if (!std::isfinite(s.unit) || s.unit < 0.1f) return;
    ImGui::GetIO().font_scale = s.unit * 0.62f * s.settings.font_scale;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!s.editor_open) {
        dl->alpha_mul = 1.0f;
        draw_toggle(display, s.unit);
        draw_toasts(display);
        return;
    }
    double now = ImGui::GetTime();
    if (!std::isfinite(s.open_time) || !std::isfinite(now) ||
        s.open_time > now)
        s.open_time = std::isfinite(now) ? now - 1.0 : -10.0;
    double t = std::clamp((now - s.open_time) / 0.2, 0.0, 1.0);
    if (!std::isfinite(t)) t = 1.0;
    dl->alpha_mul = float(1.0 - (1.0 - t) * (1.0 - t));
    draw_panel(display, s.unit);
    dl->alpha_mul = 1.0f;
    draw_toasts(display);
}

bool AppToggleRect(ImVec2& min, ImVec2& max) {
    State& s = state();
    if (s.editor_open || s.toggle_center.x < 0) return false;
    float r = 25.0f * s.unit;
    min = {s.toggle_center.x - r, s.toggle_center.y - r};
    max = {s.toggle_center.x + r, s.toggle_center.y + r};
    return true;
}

void AppShutdown() {
    State& s = state();
    s.tabs.clear();
    s.active = 0;
    {
        std::lock_guard<std::mutex> lock(s.logs_mutex);
        s.logs.clear();
        s.toasts.clear();
    }
    s.editor_open = false;
    s.view = 0;
    s.rename_open = false;
    s.files.clear();
    s.files_loaded = false;
    s.toggle_down = false;
    s.toggle_dragging = false;
    s.toggle_loaded = false;
    s.toggle_retry_at = 0.0;
    s.toggle_load_logged = false;
    s.toggle_center = {-1, -1};
}

void PushLog(const char* tag, const std::string& message, LogLevel level) {
    State& s = state();
    char tbuf[16] = {};
    std::time_t now_t = std::time(nullptr);
    std::tm tm_buf{};
    if (localtime_r(&now_t, &tm_buf))
        std::strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_buf);
    std::string capped_tag = tag ? std::string(tag).substr(0, 64) : "";
    std::string capped = message.substr(0, 4096);
    std::lock_guard<std::mutex> lock(s.logs_mutex);
    s.logs.push_back({capped_tag, capped, tbuf, level});
    if (s.logs.size() > 500) s.logs.erase(s.logs.begin(), s.logs.begin() + 100);
}

void PushToast(const std::string& message, const char*) {
    State& s = state();
    std::lock_guard<std::mutex> lock(s.logs_mutex);
    if (s.toasts.size() >= 32) s.toasts.erase(s.toasts.begin());
    s.toasts.push_back({message.substr(0, 512), ImGui::GetTime() + 3.0});
}

void AddTab(const std::string& name, const std::string& text, bool activate) {
    State& s = state();
    if (s.tabs.size() >= kMaxTabs) {
        static int cap_logs = 0;
        if (cap_logs++ < 3) ui_log("tabs: cap reached, not adding " + name);
        return;
    }
    Tab tab;
    tab.file.name = name.empty() ? NextTabName() : name.substr(0, 512);
    tab.file.text = text.substr(0, kMaxTabText);
    tab.editor.Replace(tab.file.text);
    s.tabs.push_back(std::move(tab));
    if (activate) s.active = int(s.tabs.size()) - 1;
    notify_tabs();
}

void OnClipboard(const std::string& text) {
    State& s = state();
    bool run = s.clipboard_wait_run;
    s.clipboard_wait_run = false;
    s.clipboard_wait_paste = false;
    if (text.empty()) {
        PushLog("execute", "clipboard empty", LogLevel::Warn);
        return;
    }
    if (run) RunCode(text, "copied");
    else active_tab().editor.Type(text);
}

std::vector<TabText> AppGetTabs(int* count_out) {
    State& s = state();
    std::vector<TabText> out;
    for (Tab& tab : s.tabs) {
        tab.file.text = tab.editor.Text();
        out.push_back(tab.file);
    }
    if (count_out) *count_out = int(out.size());
    return out;
}

void AppRestoreTabs(const std::vector<TabText>& tabs, int active) {
    State& s = state();
    s.tabs.clear();
    s.rename_open = false;
    for (const TabText& t : tabs) {
        if (s.tabs.size() >= kMaxTabs) break;
        Tab tab;
        tab.file = t;
        if (tab.file.name.empty())
            tab.file.name =
                "script" + std::to_string(s.tabs.size() + 1) + ".lua";
        tab.file.name = tab.file.name.substr(0, 512);
        tab.file.path = tab.file.path.substr(0, 4096);
        tab.file.text = tab.file.text.substr(0, kMaxTabText);
        tab.editor.Replace(tab.file.text);
        s.tabs.push_back(std::move(tab));
    }
    if (s.tabs.empty()) AddTab(NextTabName(), "", true);
    s.active = std::clamp(active, 0, int(s.tabs.size()) - 1);
    ui_log("tabs: restored " + std::to_string(s.tabs.size()) +
           " active=" + std::to_string(s.active));
}

void PushTab(const TabFile& file, const std::string& text) {
    State& s = state();
    for (int i = 0; i < int(s.tabs.size()); ++i) {
        if (!file.path.empty() && s.tabs[size_t(i)].file.path == file.path) {
            s.active = i;
            return;
        }
    }
    size_t before = s.tabs.size();
    AddTab(file.name, text, true);
    if (s.tabs.size() == before) return;
    s.tabs.back().file.path = file.path;
    notify_tabs();
}

int ActiveTab() {
    State& s = state();
    if (s.tabs.empty()) return 0;
    return std::clamp(s.active, 0, int(s.tabs.size()) - 1);
}

std::string NextTabName() {
    State& s = state();
    for (int n = 1;; ++n) {
        std::string name = "script" + std::to_string(n) + ".lua";
        bool taken = false;
        for (const Tab& t : s.tabs) taken = taken || t.file.name == name;
        if (!taken) return name;
    }
}

void RunActive() {
    Tab& tab = active_tab();
    RunCode(tab.editor.Text(), tab.file.name);
}

void RunCode(const std::string& source, const std::string& name) {
    State& s = state();
    if (s.callbacks.run_code) s.callbacks.run_code(name, source);
    else PushLog("execute", "no runner attached", LogLevel::Error);
}

void RequestClipboard(ClipWait wait) {
    State& s = state();
    if (wait == ClipWait::Paste) {
        s.clipboard_wait_paste = true;
        s.clipboard_wait_run = false;
        if (s.callbacks.get_clipboard) s.callbacks.get_clipboard();
    } else if (wait == ClipWait::Copy && s.callbacks.set_clipboard) {
        s.callbacks.set_clipboard(active_tab().editor.Text());
    }
}

std::string ChildPath(const std::string& parent, const std::string& child) {
    if (parent.empty()) return child;
    if (parent.back() == '/') return parent + child;
    return parent + "/" + child;
}

bool AppWantTextInput() { return ImGui::GetIO().want_text_input; }

}

namespace ui::LuauEditor {
namespace {

bool is_keyword(std::string_view w) {
    static const char* words[] = {"and", "break", "do", "else", "elseif", "end", "false",
                                  "for", "function", "goto", "if", "in", "local", "nil",
                                  "not", "or", "repeat", "return", "then", "true", "until",
                                  "while", "continue", "type", "export"};
    for (const char* k : words) if (w == k) return true;
    return false;
}

ImU32 token_color(std::string_view line, size_t& i, bool highlight) {
    if (!highlight) {
        i = line.size();
        return kPalette[1];
    }
    char c = line[i];
    if (c == '-' && i + 1 < line.size() && line[i + 1] == '-') {
        bool directive = i + 2 < line.size() && line[i + 2] == '!';
        i = line.size();
        return directive ? kPalette[20] : kPalette[19];
    }
    if (c == '"' || c == '\'') {
        size_t j = i + 1;
        while (j < line.size() && line[j] != c) { if (line[j] == '\\') ++j; ++j; }
        i = std::min(line.size(), j + 1);
        return kPalette[17];
    }
    if (std::isdigit(uint8_t(c))) {
        size_t j = i;
        while (j < line.size() && (std::isalnum(uint8_t(line[j])) || line[j] == '.')) ++j;
        i = j;
        return kPalette[18];
    }
    if (std::isalpha(uint8_t(c)) || c == '_') {
        size_t j = i;
        while (j < line.size() && (std::isalnum(uint8_t(line[j])) || line[j] == '_')) ++j;
        std::string_view word = line.substr(i, j - i);
        i = j;
        if (is_keyword(word)) return kPalette[15];
        if (j < line.size() && line[j] == '(') return kPalette[16];
        return kPalette[14];
    }
    ++i;
    return kPalette[19];
}

}

Widget::Widget() = default;

std::string Widget::Text() const { return text_; }

void Widget::Replace(std::string_view text) {
    text_ = text.substr(0, kMaxTabText);
    ++version_;
    cursor_ = std::min(cursor_, text_.size());
}

void Widget::SetCursor(size_t pos) { cursor_ = std::min(pos, text_.size()); }

void Widget::Type(const std::string& text) {
    if (text.empty() || text_.size() >= kMaxTabText) return;
    std::string_view insert(text.data(),
                            std::min(text.size(), kMaxTabText - text_.size()));
    text_.insert(cursor_, insert);
    cursor_ += insert.size();
    ++version_;
}

void Widget::NewLine() {
    size_t line_start = text_.rfind('\n', cursor_ == 0 ? 0 : cursor_ - 1);
    line_start = line_start == std::string::npos ? 0 : line_start + 1;
    std::string indent;
    while (indent.size() < 256 && line_start + indent.size() < text_.size() &&
           (text_[line_start + indent.size()] == ' ' || text_[line_start + indent.size()] == '\t')) {
        indent += text_[line_start + indent.size()];
    }
    std::string before = text_.substr(line_start, cursor_ - line_start);
    auto ends_with = [&](const char* suffix) {
        size_t n = std::strlen(suffix);
        return before.size() >= n && before.compare(before.size() - n, n, suffix) == 0;
    };
    if (ends_with("then") || ends_with("do") || ends_with("{") || ends_with("("))
        indent += std::string(size_t(state().settings.tab_width), ' ');
    Type("\n" + indent);
}

void Widget::Backspace() {
    if (cursor_ == 0) return;
    size_t n = cursor_ - 1;
    while (n > 0 && (uint8_t(text_[n]) & 0xc0) == 0x80) --n;
    text_.erase(n, cursor_ - n);
    cursor_ = n;
    ++version_;
}

void Widget::Draw(const char* id, ImVec2 size) {
    float scale = ImGui::GetIO().font_scale;
    if (!std::isfinite(scale) || scale <= 0.0f || !std::isfinite(size.x) ||
        !std::isfinite(size.y) || size.x <= 0.0f || size.y <= 0.0f)
        return;
    cursor_ = std::min(cursor_, text_.size());
    if (!std::isfinite(scroll_x_) || scroll_x_ < 0.0f) scroll_x_ = 0.0f;
    if (!std::isfinite(scroll_y_) || scroll_y_ < 0.0f) scroll_y_ = 0.0f;
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 max = pos + size;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool hovered = ImGui::GetMousePos().x >= pos.x && ImGui::GetMousePos().x < max.x &&
                   ImGui::GetMousePos().y >= pos.y && ImGui::GetMousePos().y < max.y;
    std::string wid = std::string("editor:") + (id ? id : "");
    if (hovered) {
        ImGui::GetIO().want_capture_mouse = true;
        scroll_y_ = std::max(0.0f, scroll_y_ - ImGui::GetIO().mouse_wheel * 54 * scale);
        scroll_x_ = std::max(0.0f, scroll_x_ - ImGui::GetIO().mouse_wheel_h * 54 * scale);
        if (ImGui::IsMouseClicked(0)) g_ctx->focus_id = wid;
    }
    if (ImGui::IsMouseClicked(0) && !hovered && g_ctx->focus_id == wid)
        g_ctx->focus_id.clear();
    bool focused = g_ctx->focus_id == wid;
    if (focused) {
        ImGui::GetIO().want_capture_keyboard = true;
        ImGui::GetIO().want_text_input = true;
        for (int key : g_ctx->key_events) {
            if (key == 11) Backspace();
            else if (key == 8) NewLine();
            else if (key == 9) Type(std::string(size_t(state().settings.tab_width), ' '));
            else if (key == 10 && cursor_ < text_.size()) { text_.erase(cursor_, 1); ++version_; }
            else if (key == 0 && cursor_ > 0) --cursor_;
            else if (key == 1 && cursor_ < text_.size()) ++cursor_;
            else if (key == 2 || key == 3) {
                size_t line_start = text_.rfind('\n', cursor_ == 0 ? 0 : cursor_ - 1);
                line_start = line_start == std::string::npos ? 0 : line_start + 1;
                size_t col = cursor_ - line_start;
                if (key == 2 && line_start > 0) {
                    size_t prev_end = line_start - 1;
                    size_t prev_start = text_.rfind('\n', prev_end == 0 ? 0 : prev_end - 1);
                    prev_start = prev_start == std::string::npos ? 0 : prev_start + 1;
                    cursor_ = std::min(prev_start + col, prev_end);
                } else if (key == 3) {
                    size_t next = text_.find('\n', cursor_);
                    if (next != std::string::npos) {
                        size_t next_end = text_.find('\n', next + 1);
                        if (next_end == std::string::npos) next_end = text_.size();
                        cursor_ = std::min(next + 1 + col, next_end);
                    }
                }
            }
        }
        if (!g_ctx->text_input.empty()) {
            std::string filtered;
            for (char c : g_ctx->text_input) {
                if (c == '\n') continue;
                if (uint8_t(c) >= 32 || uint8_t(c) >= 0x80) filtered += c;
            }
            if (!filtered.empty()) Type(filtered);
        }
        g_ctx->text_input.clear();
        g_ctx->key_events.clear();
    }
    float line_h = std::max(1.0f, std::floor(15.0f * state().unit));
    float char_w = std::max(0.01f, font_atlas::mono_cell_per_scale() * scale);
    int digits = 1;
    for (size_t n = text_.size(); n >= 10; n /= 10) ++digits;
    float gutter = state().settings.line_numbers
                       ? std::max(25.0f * state().unit,
                                  float(digits) * char_w + 10.4167f * state().unit)
                       : 10.4167f * state().unit;
    if (line_cache_version_ != version_) {
        line_cache_version_ = version_;
        line_starts_.clear();
        line_starts_.push_back(0);
        for (size_t i = 0; i < text_.size(); ++i)
            if (text_[i] == '\n') line_starts_.push_back(i + 1);
    }
    const std::vector<size_t>& starts = line_starts_;
    auto line_view = [&](size_t i) {
        size_t begin = starts[i];
        size_t end = i + 1 < starts.size() ? starts[i + 1] - 1 : text_.size();
        return std::string_view(text_.data() + begin, end - begin);
    };
    const size_t line_count = starts.size();
    if (hovered && ImGui::IsMouseClicked(0)) {
        int line = int((ImGui::GetMousePos().y - pos.y - 2.0f + scroll_y_) / line_h);
        int col = int((ImGui::GetMousePos().x - pos.x - gutter + scroll_x_) / char_w + 0.5f);
        line = std::clamp(line, 0, int(line_count) - 1);
        cursor_ = starts[size_t(line)] +
                  std::min(size_t(std::max(0, col)), line_view(size_t(line)).size());
    }
    size_t cursor_line = size_t(std::upper_bound(starts.begin(), starts.end(),
                                                 cursor_) -
                                starts.begin()) - 1;
    size_t cursor_col = cursor_ - starts[cursor_line];
    float cursor_y = pos.y + 2.0f + float(cursor_line) * line_h - scroll_y_;
    if (cursor_y < pos.y + 4) scroll_y_ = float(cursor_line) * line_h;
    if (cursor_y > max.y - line_h - 8 * scale)
        scroll_y_ = float(cursor_line) * line_h - (size.y - line_h - 16 * scale);
    scroll_y_ = std::clamp(scroll_y_, 0.0f,
                           std::max(0.0f, float(line_count) * line_h - size.y + 24 * scale));
    dl->push_clip_rect(pos, max);
    int first = std::clamp(int(scroll_y_ / line_h) - 1, 0,
                           std::max(0, int(line_count) - 1));
    int last = std::min(int(line_count) - 1,
                        first + int(size.y / line_h) + 3);
    for (int i = first; i <= last; ++i) {
        float y = pos.y + 2.0f + float(i) * line_h - scroll_y_;
        if (size_t(i) == cursor_line && focused)
            dl->add_rect_filled({pos.x + gutter - 4 * scale, y - 2},
                                {max.x - 4 * scale, y + line_h - 2},
                                IM_COL32(255, 255, 255, 8));
        if (state().settings.line_numbers) {
            std::string num = std::to_string(i + 1);
            float nx = pos.x + gutter - 12 * scale -
                       ImGui::CalcTextSize(num, 0.9f, ImFontFace::Mono).x;
            dl->add_text({nx, y}, kPalette[3], num, scale * 0.9f, ImFontFace::Mono);
        }
        std::string_view line = line_view(size_t(i));
        size_t col = 0;
        while (col < line.size()) {
            if (pos.x + gutter + float(col) * char_w - scroll_x_ >= max.x)
                break;
            if (line[col] == ' ' || line[col] == '\t') { ++col; continue; }
            size_t token_start = col;
            ImU32 color = token_color(line, col, state().settings.syntax_highlight);
            std::string_view token = line.substr(token_start, col - token_start);
            float tx = pos.x + gutter + float(token_start) * char_w - scroll_x_;
            if (tx < max.x) {
                size_t visible = size_t((max.x - tx) / char_w) + 2;
                dl->add_text({tx, y}, color, token.substr(0, visible), scale,
                             ImFontFace::Mono);
            }
        }
    }
    if (focused && std::fmod(ImGui::GetTime(), 1.0) < 0.55) {
        float cx = pos.x + gutter + float(cursor_col) * char_w - scroll_x_;
        float cy = pos.y + 2.0f + float(cursor_line) * line_h - scroll_y_;
        dl->add_rect_filled({cx, cy - 1}, {cx + 0.8333f * state().unit, cy + line_h - 3},
                            kPalette[7]);
    }
    float content_h = float(line_count) * line_h + 16 * scale;
    if (content_h > size.y) {
        float thumb_h = std::max(28 * scale, size.y * size.y / content_h);
        float thumb_y = pos.y + (size.y - thumb_h) * (scroll_y_ / (content_h - size.y));
        dl->add_rect_filled({max.x - 5.0f * state().unit, thumb_y},
                            {max.x - 5.0f * state().unit + 3.3333f * state().unit,
                             thumb_y + thumb_h},
                            IM_COL32(255, 255, 255, 20), 1.6667f * state().unit);
    }
    dl->pop_clip_rect();
    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(size);
}

void Clear() {
    State& s = state();
    s.undo_text = active_tab().editor.Text();
    active_tab().editor.Replace("");
    active_tab().dirty = true;
}

void UndoLast() {
    State& s = state();
    if (!s.undo_text.empty()) active_tab().editor.Replace(s.undo_text);
}

}

#include <dlfcn.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window.h>
#define VK_USE_PLATFORM_ANDROID_KHR
#endif
#include <vulkan/vulkan.h>

namespace r744::ui::vulkan {
namespace {

const uint32_t kVertSpv[] = {
0x07230203u,0x00010000u,0x000d000au,0x0000002eu,0x00000000u,0x00020011u,0x00000001u,0x0006000bu,
0x00000001u,0x4c534c47u,0x6474732eu,0x3035342eu,0x00000000u,0x0003000eu,0x00000000u,0x00000001u,
0x000b000fu,0x00000000u,0x00000004u,0x6e69616du,0x00000000u,0x00000009u,0x0000000bu,0x0000000fu,
0x00000011u,0x00000018u,0x0000001bu,0x00040047u,0x00000009u,0x0000001eu,0x00000000u,0x00040047u,
0x0000000bu,0x0000001eu,0x00000001u,0x00040047u,0x0000000fu,0x0000001eu,0x00000001u,0x00040047u,
0x00000011u,0x0000001eu,0x00000002u,0x00050048u,0x00000016u,0x00000000u,0x0000000bu,0x00000000u,
0x00050048u,0x00000016u,0x00000001u,0x0000000bu,0x00000001u,0x00050048u,0x00000016u,0x00000002u,
0x0000000bu,0x00000003u,0x00050048u,0x00000016u,0x00000003u,0x0000000bu,0x00000004u,0x00030047u,
0x00000016u,0x00000002u,0x00040047u,0x0000001bu,0x0000001eu,0x00000000u,0x00050048u,0x0000001du,
0x00000000u,0x00000023u,0x00000000u,0x00050048u,0x0000001du,0x00000001u,0x00000023u,0x00000008u,
0x00030047u,0x0000001du,0x00000002u,0x00020013u,0x00000002u,0x00030021u,0x00000003u,0x00000002u,
0x00030016u,0x00000006u,0x00000020u,0x00040017u,0x00000007u,0x00000006u,0x00000002u,0x00040020u,
0x00000008u,0x00000003u,0x00000007u,0x0004003bu,0x00000008u,0x00000009u,0x00000003u,0x00040020u,
0x0000000au,0x00000001u,0x00000007u,0x0004003bu,0x0000000au,0x0000000bu,0x00000001u,0x00040017u,
0x0000000du,0x00000006u,0x00000004u,0x00040020u,0x0000000eu,0x00000003u,0x0000000du,0x0004003bu,
0x0000000eu,0x0000000fu,0x00000003u,0x00040020u,0x00000010u,0x00000001u,0x0000000du,0x0004003bu,
0x00000010u,0x00000011u,0x00000001u,0x00040015u,0x00000013u,0x00000020u,0x00000000u,0x0004002bu,
0x00000013u,0x00000014u,0x00000001u,0x0004001cu,0x00000015u,0x00000006u,0x00000014u,0x0006001eu,
0x00000016u,0x0000000du,0x00000006u,0x00000015u,0x00000015u,0x00040020u,0x00000017u,0x00000003u,
0x00000016u,0x0004003bu,0x00000017u,0x00000018u,0x00000003u,0x00040015u,0x00000019u,0x00000020u,
0x00000001u,0x0004002bu,0x00000019u,0x0000001au,0x00000000u,0x0004003bu,0x0000000au,0x0000001bu,
0x00000001u,0x0004001eu,0x0000001du,0x00000007u,0x00000007u,0x00040020u,0x0000001eu,0x00000009u,
0x0000001du,0x0004003bu,0x0000001eu,0x0000001fu,0x00000009u,0x00040020u,0x00000020u,0x00000009u,
0x00000007u,0x0004002bu,0x00000019u,0x00000024u,0x00000001u,0x0004002bu,0x00000006u,0x00000028u,
0x00000000u,0x0004002bu,0x00000006u,0x00000029u,0x3f800000u,0x00050036u,0x00000002u,0x00000004u,
0x00000000u,0x00000003u,0x000200f8u,0x00000005u,0x0004003du,0x00000007u,0x0000000cu,0x0000000bu,
0x0003003eu,0x00000009u,0x0000000cu,0x0004003du,0x0000000du,0x00000012u,0x00000011u,0x0003003eu,
0x0000000fu,0x00000012u,0x0004003du,0x00000007u,0x0000001cu,0x0000001bu,0x00050041u,0x00000020u,
0x00000021u,0x0000001fu,0x0000001au,0x0004003du,0x00000007u,0x00000022u,0x00000021u,0x00050041u,
0x00000020u,0x00000025u,0x0000001fu,0x00000024u,0x0004003du,0x00000007u,0x00000026u,0x00000025u,
0x0008000cu,0x00000007u,0x00000027u,0x00000001u,0x00000032u,0x0000001cu,0x00000022u,0x00000026u,
0x00050051u,0x00000006u,0x0000002au,0x00000027u,0x00000000u,0x00050051u,0x00000006u,0x0000002bu,
0x00000027u,0x00000001u,0x00070050u,0x0000000du,0x0000002cu,0x0000002au,0x0000002bu,0x00000028u,
0x00000029u,0x00050041u,0x0000000eu,0x0000002du,0x00000018u,0x0000001au,0x0003003eu,0x0000002du,
0x0000002cu,0x000100fdu,0x00010038u
};
const uint32_t kFragSpv[] = {
0x07230203u,0x00010000u,0x000d000au,0x00000018u,0x00000000u,0x00020011u,0x00000001u,0x0006000bu,
0x00000001u,0x4c534c47u,0x6474732eu,0x3035342eu,0x00000000u,0x0003000eu,0x00000000u,0x00000001u,
0x0008000fu,0x00000004u,0x00000004u,0x6e69616du,0x00000000u,0x00000009u,0x0000000bu,0x00000014u,
0x00030010u,0x00000004u,0x00000007u,0x00040047u,0x00000009u,0x0000001eu,0x00000000u,0x00040047u,
0x0000000bu,0x0000001eu,0x00000001u,0x00040047u,0x00000010u,0x00000022u,0x00000000u,0x00040047u,
0x00000010u,0x00000021u,0x00000000u,0x00040047u,0x00000014u,0x0000001eu,0x00000000u,0x00020013u,
0x00000002u,0x00030021u,0x00000003u,0x00000002u,0x00030016u,0x00000006u,0x00000020u,0x00040017u,
0x00000007u,0x00000006u,0x00000004u,0x00040020u,0x00000008u,0x00000003u,0x00000007u,0x0004003bu,
0x00000008u,0x00000009u,0x00000003u,0x00040020u,0x0000000au,0x00000001u,0x00000007u,0x0004003bu,
0x0000000au,0x0000000bu,0x00000001u,0x00090019u,0x0000000du,0x00000006u,0x00000001u,0x00000000u,
0x00000000u,0x00000000u,0x00000001u,0x00000000u,0x0003001bu,0x0000000eu,0x0000000du,0x00040020u,
0x0000000fu,0x00000000u,0x0000000eu,0x0004003bu,0x0000000fu,0x00000010u,0x00000000u,0x00040017u,
0x00000012u,0x00000006u,0x00000002u,0x00040020u,0x00000013u,0x00000001u,0x00000012u,0x0004003bu,
0x00000013u,0x00000014u,0x00000001u,0x00050036u,0x00000002u,0x00000004u,0x00000000u,0x00000003u,
0x000200f8u,0x00000005u,0x0004003du,0x00000007u,0x0000000cu,0x0000000bu,0x0004003du,0x0000000eu,
0x00000011u,0x00000010u,0x0004003du,0x00000012u,0x00000015u,0x00000014u,0x00050057u,0x00000007u,
0x00000016u,0x00000011u,0x00000015u,0x00050085u,0x00000007u,0x00000017u,0x0000000cu,0x00000016u,
0x0003003eu,0x00000009u,0x00000017u,0x000100fdu,0x00010038u
};

bool validate_shader_interface(std::string& error) {
    struct Expect {
        const uint32_t* words;
        size_t count;
        const char* name;
        std::pair<uint32_t, uint32_t> locations[5];
        size_t location_count;
    };
    const Expect expects[] = {
        {kVertSpv, sizeof(kVertSpv) / 4, "vertex",
         {{9, 0}, {11, 1}, {15, 1}, {17, 2}, {27, 0}}, 5},
        {kFragSpv, sizeof(kFragSpv) / 4, "fragment",
         {{9, 0}, {11, 1}, {20, 0}, {0, 0}, {0, 0}}, 3},
    };
    for (const Expect& ex : expects) {
        if (ex.count < 5 || ex.words[0] != 0x07230203u) {
            error = std::string(ex.name) + " shader module has bad SPIR-V header";
            return false;
        }
        bool seen[5] = {};
        bool sampler_set = false, sampler_binding = false;
        for (size_t i = 5; i < ex.count;) {
            uint32_t wc = ex.words[i] >> 16;
            uint32_t op = ex.words[i] & 0xffffu;
            if (wc == 0 || i + wc > ex.count) {
                error = std::string(ex.name) + " shader module is truncated";
                return false;
            }
            if (op == 71 && wc >= 4) {
                uint32_t id = ex.words[i + 1];
                uint32_t decoration = ex.words[i + 2];
                uint32_t value = ex.words[i + 3];
                if (decoration == 29) {
                    error = std::string(ex.name) +
                            " shader uses Stream decoration instead of Location";
                    return false;
                }
                if (decoration == 30) {
                    bool matched = false;
                    for (size_t k = 0; k < ex.location_count; ++k) {
                        if (ex.locations[k].first == id &&
                            ex.locations[k].second == value) {
                            seen[k] = true;
                            matched = true;
                        }
                    }
                    if (!matched) {
                        error = std::string(ex.name) + " shader has unexpected Location " +
                                std::to_string(value) + " on id " + std::to_string(id);
                        return false;
                    }
                }
                if (decoration == 34 && id == 16 && value == 0) sampler_set = true;
                if (decoration == 33 && id == 16 && value == 0) sampler_binding = true;
            }
            i += wc;
        }
        for (size_t k = 0; k < ex.location_count; ++k) {
            if (!seen[k]) {
                error = std::string(ex.name) + " shader is missing Location " +
                        std::to_string(ex.locations[k].second) + " on id " +
                        std::to_string(ex.locations[k].first);
                return false;
            }
        }
        if (std::string(ex.name) == "fragment" && (!sampler_set || !sampler_binding)) {
            error = "fragment shader sampler is not set0/binding0";
            return false;
        }
    }
    return true;
}

struct Functions {
    void* lib = nullptr;
    bool loaded = false;
#define VK_FN(name) PFN_##name name = nullptr;
    VK_FN(vkCreateInstance) VK_FN(vkDestroyInstance) VK_FN(vkEnumeratePhysicalDevices)
    VK_FN(vkGetPhysicalDeviceQueueFamilyProperties) VK_FN(vkGetPhysicalDeviceSurfaceSupportKHR)
    VK_FN(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) VK_FN(vkGetPhysicalDeviceSurfaceFormatsKHR)
    VK_FN(vkGetPhysicalDeviceSurfacePresentModesKHR) VK_FN(vkGetPhysicalDeviceMemoryProperties)
    VK_FN(vkCreateDevice) VK_FN(vkDestroyDevice) VK_FN(vkGetDeviceQueue)
    VK_FN(vkDestroySurfaceKHR) VK_FN(vkCreateSwapchainKHR) VK_FN(vkDestroySwapchainKHR)
    VK_FN(vkGetSwapchainImagesKHR) VK_FN(vkCreateImageView) VK_FN(vkDestroyImageView)
    VK_FN(vkCreateRenderPass) VK_FN(vkDestroyRenderPass) VK_FN(vkCreateFramebuffer)
    VK_FN(vkDestroyFramebuffer) VK_FN(vkCreateCommandPool) VK_FN(vkDestroyCommandPool)
    VK_FN(vkAllocateCommandBuffers) VK_FN(vkFreeCommandBuffers) VK_FN(vkBeginCommandBuffer)
    VK_FN(vkEndCommandBuffer) VK_FN(vkResetCommandBuffer) VK_FN(vkCmdBeginRenderPass)
    VK_FN(vkCmdEndRenderPass) VK_FN(vkCmdBindPipeline) VK_FN(vkCmdBindVertexBuffers)
    VK_FN(vkCmdBindIndexBuffer) VK_FN(vkCmdBindDescriptorSets) VK_FN(vkCmdDrawIndexed)
    VK_FN(vkCmdSetViewport) VK_FN(vkCmdSetScissor) VK_FN(vkCmdPushConstants)
    VK_FN(vkCmdCopyBufferToImage) VK_FN(vkCmdPipelineBarrier)
    VK_FN(vkCreateSemaphore) VK_FN(vkDestroySemaphore) VK_FN(vkCreateFence)
    VK_FN(vkDestroyFence) VK_FN(vkWaitForFences) VK_FN(vkResetFences)
    VK_FN(vkAcquireNextImageKHR) VK_FN(vkQueueSubmit) VK_FN(vkQueuePresentKHR)
    VK_FN(vkQueueWaitIdle) VK_FN(vkDeviceWaitIdle)
    VK_FN(vkCreateBuffer) VK_FN(vkDestroyBuffer) VK_FN(vkGetBufferMemoryRequirements)
    VK_FN(vkAllocateMemory) VK_FN(vkFreeMemory) VK_FN(vkBindBufferMemory)
    VK_FN(vkMapMemory) VK_FN(vkUnmapMemory)
    VK_FN(vkCreateImage) VK_FN(vkDestroyImage) VK_FN(vkGetImageMemoryRequirements)
    VK_FN(vkBindImageMemory) VK_FN(vkCreateSampler) VK_FN(vkDestroySampler)
    VK_FN(vkCreateDescriptorSetLayout) VK_FN(vkDestroyDescriptorSetLayout)
    VK_FN(vkCreateDescriptorPool) VK_FN(vkDestroyDescriptorPool)
    VK_FN(vkAllocateDescriptorSets) VK_FN(vkUpdateDescriptorSets)
    VK_FN(vkCreatePipelineLayout) VK_FN(vkDestroyPipelineLayout)
    VK_FN(vkCreateGraphicsPipelines) VK_FN(vkDestroyPipeline)
    VK_FN(vkCreateShaderModule) VK_FN(vkDestroyShaderModule)
    VK_FN(vkGetPhysicalDeviceProperties) VK_FN(vkGetPhysicalDeviceFormatProperties)
#ifdef __ANDROID__
    VK_FN(vkCreateAndroidSurfaceKHR)
#endif
#undef VK_FN
    bool load(std::string& error) {
        if (loaded) return true;
        if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) { error = "libvulkan.so unavailable"; return false; }
        auto sym = [&](const char* name) { return dlsym(lib, name); };
#define VK_LOAD(name) name = reinterpret_cast<PFN_##name>(sym(#name)); if (!name) { error = std::string("missing ") + #name; return false; }
        VK_LOAD(vkCreateInstance) VK_LOAD(vkDestroyInstance) VK_LOAD(vkEnumeratePhysicalDevices)
        VK_LOAD(vkGetPhysicalDeviceQueueFamilyProperties) VK_LOAD(vkGetPhysicalDeviceSurfaceSupportKHR)
        VK_LOAD(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) VK_LOAD(vkGetPhysicalDeviceSurfaceFormatsKHR)
        VK_LOAD(vkGetPhysicalDeviceSurfacePresentModesKHR) VK_LOAD(vkGetPhysicalDeviceMemoryProperties)
        VK_LOAD(vkCreateDevice) VK_LOAD(vkDestroyDevice) VK_LOAD(vkGetDeviceQueue)
        VK_LOAD(vkDestroySurfaceKHR) VK_LOAD(vkCreateSwapchainKHR) VK_LOAD(vkDestroySwapchainKHR)
        VK_LOAD(vkGetSwapchainImagesKHR) VK_LOAD(vkCreateImageView) VK_LOAD(vkDestroyImageView)
        VK_LOAD(vkCreateRenderPass) VK_LOAD(vkDestroyRenderPass) VK_LOAD(vkCreateFramebuffer)
        VK_LOAD(vkDestroyFramebuffer) VK_LOAD(vkCreateCommandPool) VK_LOAD(vkDestroyCommandPool)
        VK_LOAD(vkAllocateCommandBuffers) VK_LOAD(vkFreeCommandBuffers) VK_LOAD(vkBeginCommandBuffer)
        VK_LOAD(vkEndCommandBuffer) VK_LOAD(vkResetCommandBuffer) VK_LOAD(vkCmdBeginRenderPass)
        VK_LOAD(vkCmdEndRenderPass) VK_LOAD(vkCmdBindPipeline) VK_LOAD(vkCmdBindVertexBuffers)
        VK_LOAD(vkCmdBindIndexBuffer) VK_LOAD(vkCmdBindDescriptorSets) VK_LOAD(vkCmdDrawIndexed)
        VK_LOAD(vkCmdSetViewport) VK_LOAD(vkCmdSetScissor) VK_LOAD(vkCmdPushConstants)
        VK_LOAD(vkCmdCopyBufferToImage) VK_LOAD(vkCmdPipelineBarrier)
        VK_LOAD(vkCreateSemaphore) VK_LOAD(vkDestroySemaphore) VK_LOAD(vkCreateFence)
        VK_LOAD(vkDestroyFence) VK_LOAD(vkWaitForFences) VK_LOAD(vkResetFences)
        VK_LOAD(vkAcquireNextImageKHR) VK_LOAD(vkQueueSubmit) VK_LOAD(vkQueuePresentKHR)
        VK_LOAD(vkQueueWaitIdle) VK_LOAD(vkDeviceWaitIdle)
        VK_LOAD(vkCreateBuffer) VK_LOAD(vkDestroyBuffer) VK_LOAD(vkGetBufferMemoryRequirements)
        VK_LOAD(vkAllocateMemory) VK_LOAD(vkFreeMemory) VK_LOAD(vkBindBufferMemory)
        VK_LOAD(vkMapMemory) VK_LOAD(vkUnmapMemory)
        VK_LOAD(vkCreateImage) VK_LOAD(vkDestroyImage) VK_LOAD(vkGetImageMemoryRequirements)
        VK_LOAD(vkBindImageMemory) VK_LOAD(vkCreateSampler) VK_LOAD(vkDestroySampler)
        VK_LOAD(vkCreateDescriptorSetLayout) VK_LOAD(vkDestroyDescriptorSetLayout)
        VK_LOAD(vkCreateDescriptorPool) VK_LOAD(vkDestroyDescriptorPool)
        VK_LOAD(vkAllocateDescriptorSets) VK_LOAD(vkUpdateDescriptorSets)
        VK_LOAD(vkCreatePipelineLayout) VK_LOAD(vkDestroyPipelineLayout)
        VK_LOAD(vkCreateGraphicsPipelines) VK_LOAD(vkDestroyPipeline)
        VK_LOAD(vkCreateShaderModule) VK_LOAD(vkDestroyShaderModule)
        VK_LOAD(vkGetPhysicalDeviceProperties) VK_LOAD(vkGetPhysicalDeviceFormatProperties)
#ifdef __ANDROID__
        VK_LOAD(vkCreateAndroidSurfaceKHR)
#endif
#undef VK_LOAD
        loaded = true;
        return true;
    }
};

}

void vk_log(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "EclipseBootstrap", "vulkan: %s", buf);
#else
    std::fprintf(stderr, "EclipseBootstrap vulkan: %s\n", buf);
#endif
}

namespace {

std::string g_breadcrumb_path = "/storage/emulated/0/Eclipse/crash.txt";
std::mutex g_breadcrumb_mutex;

}

void set_breadcrumb_workspace(const std::string& workspace) {
    if (workspace.empty()) return;
    std::filesystem::path root(workspace);
    if (root.filename() == "Scripts") root = root.parent_path();
    std::lock_guard<std::mutex> lock(g_breadcrumb_mutex);
    g_breadcrumb_path = (root / "crash.txt").string();
}

void breadcrumb(const char* step) {
    try {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(g_breadcrumb_mutex);
            path = g_breadcrumb_path;
        }
        const std::string paths[] = {
            path,
            "/storage/emulated/0/Android/data/com.roblox.client/files/crash.txt",
            "/storage/emulated/0/Eclipse/crash.txt",
        };
        std::string done[3];
        int done_count = 0;
        for (const std::string& p : paths) {
            bool dup = false;
            for (int i = 0; i < done_count; ++i) dup = dup || done[i] == p;
            if (dup) continue;
            done[done_count++] = p;
            std::error_code ec;
            std::filesystem::path parent = std::filesystem::path(p).parent_path();
            std::filesystem::create_directories(parent, ec);
            if (FILE* f = std::fopen(p.c_str(), "a")) {
                std::fprintf(f, "%lld %s\n",
                             (long long)std::time(nullptr), step);
                std::fflush(f);
#ifdef __ANDROID__
                ::fsync(::fileno(f));
#endif
                std::fclose(f);
#ifdef __ANDROID__
                int dir = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY);
                if (dir >= 0) {
                    ::fsync(dir);
                    ::close(dir);
                }
#endif
            }
        }
    } catch (...) {
    }
    vk_log("step %s", step);
}

namespace {

bool check(VkResult r, const char* what, std::string& error) {
    if (r == VK_SUCCESS) return true;
    error = failure(what, int(r));
    vk_log("%s", error.c_str());
    return false;
}

}

std::string failure(const char* what, int result) {
    return std::string(what) + " failed (VkResult " + std::to_string(result) + ")";
}

struct Renderer::Impl {
    Functions fn;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent{0, 0};
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    static constexpr int kFrames = 2;
    VkCommandBuffer cmds[kFrames] = {};
    VkSemaphore image_ready[kFrames] = {};
    std::vector<VkSemaphore> render_done;
    VkFence fences[kFrames] = {};
    int frame_index = 0;
    int fence_timeouts = 0;
    int acquire_timeouts = 0;
    int extent_mismatch_frames = 0;
    int suboptimal_frames = 0;
    std::chrono::steady_clock::time_point last_chain_create{};
    int rapid_chain_creates = 0;
    VkDescriptorSetLayout desc_layout = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkDescriptorSet desc_set = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkImage font_image = VK_NULL_HANDLE;
    VkDeviceMemory font_memory = VK_NULL_HANDLE;
    VkImageView font_view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    bool font_ready = false;
    int font_width = 0;
    int font_height = 0;
    VkCommandBuffer upload_cmd = VK_NULL_HANDLE;
    VkFence upload_fence = VK_NULL_HANDLE;
    VkFormat render_pass_format = VK_FORMAT_UNDEFINED;
    uint32_t max_image_dim = 4096;
    uint32_t max_framebuffer_width = 4096;
    uint32_t max_framebuffer_height = 4096;
    uint32_t max_viewport_width = 4096;
    uint32_t max_viewport_height = 4096;
    int pipeline_failures = 0;
    VkBuffer vtx_buffer[kFrames] = {};
    VkDeviceMemory vtx_memory[kFrames] = {};
    VkDeviceSize vtx_capacity[kFrames] = {};
    VkBuffer idx_buffer[kFrames] = {};
    VkDeviceMemory idx_memory[kFrames] = {};
    VkDeviceSize idx_capacity[kFrames] = {};
    int want_width = 0;
    int want_height = 0;
    bool recreate = true;
    VkSurfaceTransformFlagBitsKHR pre_transform =
        VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags props) {
        VkPhysicalDeviceMemoryProperties mp{};
        fn.vkGetPhysicalDeviceMemoryProperties(physical, &mp);
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props) return i;
        }
        return UINT32_MAX;
    }

    bool make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buf,
                     VkDeviceMemory& mem, std::string& error) {
        buf = VK_NULL_HANDLE;
        mem = VK_NULL_HANDLE;
        if (!device) { error = "make_buffer without device"; return false; }
        if (size == 0) size = 16;
        if (size > VkDeviceSize(256) * 1024 * 1024) {
            error = "buffer request too large: " + std::to_string(size);
            vk_log("%s", error.c_str());
            return false;
        }
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        ci.size = size;
        ci.usage = usage;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (!check(fn.vkCreateBuffer(device, &ci, nullptr, &buf), "vkCreateBuffer", error))
            return false;
        if (!buf) { error = "vkCreateBuffer returned success with null handle"; vk_log("%s", error.c_str()); return false; }
        VkMemoryRequirements req{};
        fn.vkGetBufferMemoryRequirements(device, buf, &req);
        if (req.size == 0) {
            error = "vkGetBufferMemoryRequirements returned zero size";
            vk_log("%s", error.c_str());
            fn.vkDestroyBuffer(device, buf, nullptr);
            buf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX) {
            error = "no host-visible coherent memory type for buffer";
            vk_log("%s (bits=0x%x)", error.c_str(), req.memoryTypeBits);
            fn.vkDestroyBuffer(device, buf, nullptr);
            buf = VK_NULL_HANDLE;
            return false;
        }
        if (!check(fn.vkAllocateMemory(device, &ai, nullptr, &mem), "vkAllocateMemory", error) ||
            !mem ||
            !check(fn.vkBindBufferMemory(device, buf, mem, 0), "vkBindBufferMemory", error)) {
            if (error.empty()) error = "vkAllocateMemory returned success with null handle";
            if (mem) fn.vkFreeMemory(device, mem, nullptr);
            fn.vkDestroyBuffer(device, buf, nullptr);
            buf = VK_NULL_HANDLE;
            mem = VK_NULL_HANDLE;
            return false;
        }
        return true;
    }

    void destroy_chain() {
        if (!device) {
            framebuffers.clear();
            views.clear();
            images.clear();
            render_done.clear();
            swapchain = VK_NULL_HANDLE;
            return;
        }
        for (VkFramebuffer f : framebuffers)
            if (f) fn.vkDestroyFramebuffer(device, f, nullptr);
        framebuffers.clear();
        for (VkImageView v : views)
            if (v) fn.vkDestroyImageView(device, v, nullptr);
        views.clear();
        images.clear();
        for (VkSemaphore s : render_done)
            if (s) fn.vkDestroySemaphore(device, s, nullptr);
        render_done.clear();
        if (swapchain) fn.vkDestroySwapchainKHR(device, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }

    void note_suboptimal(const char* where) {
        ++suboptimal_frames;
        if (suboptimal_frames == 1 || suboptimal_frames % 300 == 0)
            vk_log("%s VK_SUBOPTIMAL_KHR x%d extent=%ux%u "
                   "preTransform=0x%x; accepting",
                   where, suboptimal_frames, extent.width, extent.height,
                   unsigned(pre_transform));
        if (suboptimal_frames % 60 != 0) return;
        VkSurfaceCapabilitiesKHR caps{};
        if (physical && surface &&
            fn.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface,
                                                        &caps) == VK_SUCCESS &&
            caps.currentExtent.width != UINT32_MAX &&
            caps.currentExtent.width > 0 && caps.currentExtent.height > 0 &&
            (caps.currentExtent.width != extent.width ||
             caps.currentExtent.height != extent.height)) {
            vk_log("suboptimal with real extent change %ux%u -> %ux%u; "
                   "recreating",
                   extent.width, extent.height, caps.currentExtent.width,
                   caps.currentExtent.height);
            recreate = true;
        }
    }

    bool create_chain(std::string& error) {
        recreate = true;
        if (!device || !surface || !physical) {
            error = "create_chain without device/surface";
            vk_log("%s", error.c_str());
            return false;
        }
        fn.vkDeviceWaitIdle(device);
        destroy_chain();
        VkSurfaceCapabilitiesKHR caps{};
        if (!check(fn.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps),
                   "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", error)) return false;
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
            error = "surface does not support color attachment usage";
            vk_log("%s (usage=0x%x)", error.c_str(), caps.supportedUsageFlags);
            return false;
        }
        VkSurfaceTransformFlagBitsKHR caps_transform = caps.currentTransform;
        if (!caps_transform || !(caps.supportedTransforms & caps_transform)) {
            if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
                caps_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
            } else {
                error = "surface reports no usable pre-transform";
                vk_log("%s (current=0x%x supported=0x%x)", error.c_str(),
                       unsigned(caps.currentTransform),
                       unsigned(caps.supportedTransforms));
                return false;
            }
        }
        const bool transposed =
            caps_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
            caps_transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
        const bool want_known = want_width > 0 && want_height > 0;
        const bool try_identity =
            transposed && want_known &&
            (caps.supportedTransforms &
             VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) &&
            uint32_t(want_width) <= max_image_dim &&
            uint32_t(want_height) <= max_image_dim &&
            uint32_t(want_width) <= max_framebuffer_width &&
            uint32_t(want_height) <= max_framebuffer_height &&
            uint32_t(want_width) <= max_viewport_width &&
            uint32_t(want_height) <= max_viewport_height;
        VkExtent2D caps_extent = caps.currentExtent;
        if (caps_extent.width == UINT32_MAX) {
            auto clamp_extent = [](int want, uint32_t lo, uint32_t hi) {
                if (hi == 0) return uint32_t(0);
                if (lo > hi) lo = hi;
                return uint32_t(std::clamp(want, int(lo), int(hi)));
            };
            caps_extent.width = clamp_extent(
                transposed ? want_height : want_width,
                caps.minImageExtent.width, caps.maxImageExtent.width);
            caps_extent.height = clamp_extent(
                transposed ? want_width : want_height,
                caps.minImageExtent.height, caps.maxImageExtent.height);
        }
        extent = try_identity
                     ? VkExtent2D{uint32_t(want_width), uint32_t(want_height)}
                     : caps_extent;
        VkSurfaceTransformFlagBitsKHR chosen_transform =
            try_identity ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                         : caps_transform;
        if (extent.width == 0 || extent.height == 0) {
            error = "surface has zero extent";
            vk_log("%s (caps min=%ux%u max=%ux%u want=%dx%d)", error.c_str(),
                   caps.minImageExtent.width, caps.minImageExtent.height,
                   caps.maxImageExtent.width, caps.maxImageExtent.height,
                   want_width, want_height);
            return false;
        }
        if (extent.width > max_image_dim || extent.height > max_image_dim ||
            extent.width > max_framebuffer_width ||
            extent.height > max_framebuffer_height ||
            extent.width > max_viewport_width ||
            extent.height > max_viewport_height) {
            error = "surface extent exceeds device limit";
            vk_log("%s (%ux%u, maxImage2D=%u maxFramebuffer=%ux%u)", error.c_str(),
                   extent.width, extent.height, max_image_dim,
                   max_framebuffer_width, max_framebuffer_height);
            return false;
        }
        uint32_t fmt_count = 0;
        if (!check(fn.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &fmt_count, nullptr),
                   "vkGetPhysicalDeviceSurfaceFormatsKHR(count)", error)) return false;
        std::vector<VkSurfaceFormatKHR> formats(fmt_count);
        if (fmt_count &&
            !check(fn.vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &fmt_count, formats.data()),
                   "vkGetPhysicalDeviceSurfaceFormatsKHR", error)) return false;
        formats.resize(fmt_count);
        if (formats.empty()) { error = "surface reports no formats"; vk_log("%s", error.c_str()); return false; }
        VkSurfaceFormatKHR chosen = formats[0];
        if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED)
            chosen = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        for (const auto& f : formats) {
            if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
                f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = f; break; }
        }
        if (chosen.format == VK_FORMAT_UNDEFINED)
            chosen = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        format = chosen.format;
        if (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_R8G8B8A8_UNORM) {
            VkFormatProperties fp{};
            fn.vkGetPhysicalDeviceFormatProperties(physical, format, &fp);
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                              VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
            if ((fp.optimalTilingFeatures & need) != need) {
                error = "surface format does not support blended color attachment";
                vk_log("%s (format=%d optimal=0x%x)", error.c_str(), int(format),
                       fp.optimalTilingFeatures);
                return false;
            }
        }
        uint32_t mode_count = 0;
        if (!check(fn.vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &mode_count, nullptr),
                   "vkGetPhysicalDeviceSurfacePresentModesKHR(count)", error)) return false;
        std::vector<VkPresentModeKHR> modes(mode_count);
        if (mode_count &&
            !check(fn.vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &mode_count, modes.data()),
                   "vkGetPhysicalDeviceSurfacePresentModesKHR", error)) return false;
        modes.resize(mode_count);
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        if (caps.maxImageArrayLayers < 1 ||
            (caps.maxImageCount > 0 && caps.maxImageCount < caps.minImageCount) ||
            (caps.maxImageExtent.width > 0 &&
             (caps_extent.width > caps.maxImageExtent.width ||
              caps_extent.height > caps.maxImageExtent.height ||
              caps_extent.width < caps.minImageExtent.width ||
              caps_extent.height < caps.minImageExtent.height))) {
            error = "surface capabilities are inconsistent";
            vk_log("%s (extent=%ux%u min=%ux%u max=%ux%u images=%u..%u layers=%u)",
                   error.c_str(), caps_extent.width, caps_extent.height,
                   caps.minImageExtent.width, caps.minImageExtent.height,
                   caps.maxImageExtent.width, caps.maxImageExtent.height,
                   caps.minImageCount, caps.maxImageCount,
                   caps.maxImageArrayLayers);
            return false;
        }
        uint32_t count = caps.minImageCount;
        if (caps.maxImageCount > 0) count = std::min(count, caps.maxImageCount);
        count = std::max(count, caps.minImageCount);
        if (!caps.supportedCompositeAlpha) {
            error = "surface reports no supported composite alpha";
            vk_log("%s", error.c_str());
            return false;
        }
        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        for (VkCompositeAlphaFlagBitsKHR cand :
             {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
              VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & cand) { alpha = cand; break; }
        }
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface = surface;
        ci.minImageCount = count;
        ci.imageFormat = format;
        ci.imageColorSpace = chosen.colorSpace;
        ci.imageExtent = extent;
        ci.imageArrayLayers = 1;
        ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform = chosen_transform;
        ci.compositeAlpha = alpha;
        ci.presentMode = mode;
        ci.clipped = VK_TRUE;
        breadcrumb(("vkCreateSwapchainKHR extent=" +
                    std::to_string(extent.width) + "x" +
                    std::to_string(extent.height) + " transform=0x" +
                    std::to_string(unsigned(chosen_transform)) +
                    " caps=" + std::to_string(caps_extent.width) + "x" +
                    std::to_string(caps_extent.height) + "/0x" +
                    std::to_string(unsigned(caps_transform)) + " want=" +
                    std::to_string(want_width) + "x" +
                    std::to_string(want_height))
                       .c_str());
        swapchain = VK_NULL_HANDLE;
        VkResult created_chain =
            fn.vkCreateSwapchainKHR(device, &ci, nullptr, &swapchain);
        if ((created_chain != VK_SUCCESS || !swapchain) && try_identity) {
            vk_log("identity swapchain %ux%u rejected (VkResult %d); "
                   "falling back to caps %ux%u transform=0x%x",
                   extent.width, extent.height, int(created_chain),
                   caps_extent.width, caps_extent.height,
                   unsigned(caps_transform));
            if (swapchain) fn.vkDestroySwapchainKHR(device, swapchain, nullptr);
            swapchain = VK_NULL_HANDLE;
            extent = caps_extent;
            chosen_transform = caps_transform;
            ci.imageExtent = extent;
            ci.preTransform = chosen_transform;
            created_chain =
                fn.vkCreateSwapchainKHR(device, &ci, nullptr, &swapchain);
        }
        if (!check(created_chain, "vkCreateSwapchainKHR", error))
            return false;
        if (!swapchain) { error = "vkCreateSwapchainKHR returned success with null handle"; vk_log("%s", error.c_str()); return false; }
        pre_transform = chosen_transform;
        uint32_t img_count = 0;
        if (!check(fn.vkGetSwapchainImagesKHR(device, swapchain, &img_count, nullptr),
                   "vkGetSwapchainImagesKHR(count)", error)) return false;
        images.assign(img_count, VK_NULL_HANDLE);
        if (img_count &&
            !check(fn.vkGetSwapchainImagesKHR(device, swapchain, &img_count, images.data()),
                   "vkGetSwapchainImagesKHR", error)) return false;
        images.resize(img_count);
        if (images.empty() ||
            std::any_of(images.begin(), images.end(),
                        [](VkImage img) { return img == VK_NULL_HANDLE; })) {
            error = "swapchain has no images";
            vk_log("%s", error.c_str());
            return false;
        }
        if (render_pass && render_pass_format != format) {
            vk_log("surface format changed %d -> %d, rebuilding render pass/pipeline",
                   int(render_pass_format), int(format));
            if (pipeline) fn.vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = VK_NULL_HANDLE;
            fn.vkDestroyRenderPass(device, render_pass, nullptr);
            render_pass = VK_NULL_HANDLE;
            render_pass_format = VK_FORMAT_UNDEFINED;
        }
        if (!render_pass) { breadcrumb("create_render_pass"); if (!create_render_pass(error)) return false; }
        if (!pipeline) { breadcrumb("create_pipeline"); if (!create_pipeline(error)) return false; }
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (VkImage img : images) {
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = img;
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = format;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view = VK_NULL_HANDLE;
            if (!check(fn.vkCreateImageView(device, &vi, nullptr, &view), "vkCreateImageView", error) ||
                !view) {
                if (error.empty()) error = "vkCreateImageView returned success with null handle";
                return false;
            }
            views.push_back(view);
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fi.renderPass = render_pass;
            fi.attachmentCount = 1;
            fi.pAttachments = &views.back();
            fi.width = extent.width;
            fi.height = extent.height;
            fi.layers = 1;
            VkFramebuffer fb = VK_NULL_HANDLE;
            if (!check(fn.vkCreateFramebuffer(device, &fi, nullptr, &fb), "vkCreateFramebuffer", error) ||
                !fb) {
                if (error.empty()) error = "vkCreateFramebuffer returned success with null handle";
                return false;
            }
            framebuffers.push_back(fb);
            VkSemaphore done = VK_NULL_HANDLE;
            if (!check(fn.vkCreateSemaphore(device, &sem, nullptr, &done), "vkCreateSemaphore", error) ||
                !done) {
                if (error.empty()) error = "vkCreateSemaphore returned success with null handle";
                return false;
            }
            render_done.push_back(done);
        }
        {
            VkSemaphoreCreateInfo sem_ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkFenceCreateInfo fen_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fen_ci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            for (int i = 0; i < kFrames; ++i) {
                if (image_ready[i]) fn.vkDestroySemaphore(device, image_ready[i], nullptr);
                image_ready[i] = VK_NULL_HANDLE;
                if (fences[i]) fn.vkDestroyFence(device, fences[i], nullptr);
                fences[i] = VK_NULL_HANDLE;
                if (!check(fn.vkCreateSemaphore(device, &sem_ci, nullptr, &image_ready[i]),
                           "vkCreateSemaphore(reset)", error) || !image_ready[i] ||
                    !check(fn.vkCreateFence(device, &fen_ci, nullptr, &fences[i]),
                           "vkCreateFence(reset)", error) || !fences[i]) {
                    if (error.empty()) error = "sync object creation returned null handle";
                    return false;
                }
            }
            frame_index = 0;
        }
        recreate = false;
        acquire_timeouts = 0;
        extent_mismatch_frames = 0;
        last_chain_create = std::chrono::steady_clock::now();
        vk_log("swapchain %ux%u format=%d images=%zu mode=%d alpha=0x%x "
               "transform=0x%x want=%dx%d",
               extent.width, extent.height, int(format), images.size(), int(mode),
               unsigned(alpha), unsigned(pre_transform), want_width,
               want_height);
        return true;
    }

    bool create_render_pass(std::string& error) {
        VkAttachmentDescription att{};
        att.format = format;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        ci.attachmentCount = 1;
        ci.pAttachments = &att;
        ci.subpassCount = 1;
        ci.pSubpasses = &sub;
        ci.dependencyCount = 1;
        ci.pDependencies = &dep;
        VkRenderPass created = VK_NULL_HANDLE;
        if (!check(fn.vkCreateRenderPass(device, &ci, nullptr, &created),
                   "vkCreateRenderPass", error) || !created) {
            if (error.empty()) error = "vkCreateRenderPass returned success with null handle";
            return false;
        }
        render_pass = created;
        render_pass_format = format;
        return true;
    }

    VkShaderModule shader(const uint32_t* code, size_t words, std::string& error) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = words * 4;
        ci.pCode = code;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (!check(fn.vkCreateShaderModule(device, &ci, nullptr, &mod), "vkCreateShaderModule", error))
            return VK_NULL_HANDLE;
        return mod;
    }

    bool create_pipeline(std::string& error) {
        if (pipeline_failures >= 3) {
            error = "pipeline creation disabled after repeated failures; "
                    "skipping editor rendering";
            return false;
        }
        if (!create_pipeline_inner(error)) {
            ++pipeline_failures;
            vk_log("create_pipeline failed (%d/3): %s", pipeline_failures,
                   error.c_str());
            return false;
        }
        pipeline_failures = 0;
        return true;
    }

    bool create_pipeline_inner(std::string& error) {
        if (!device || !render_pass || render_pass_format == VK_FORMAT_UNDEFINED ||
            render_pass_format != format || extent.width == 0 || extent.height == 0) {
            error = "create_pipeline without live device/render pass/extent";
            vk_log("%s", error.c_str());
            return false;
        }
        if (!validate_shader_interface(error)) {
            vk_log("shader interface validation failed: %s", error.c_str());
            return false;
        }
        if (!desc_layout) {
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = 0;
            binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            binding.descriptorCount = 1;
            binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
            VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = 1;
            li.pBindings = &binding;
            VkDescriptorSetLayout created = VK_NULL_HANDLE;
            if (!check(fn.vkCreateDescriptorSetLayout(device, &li, nullptr, &created),
                       "vkCreateDescriptorSetLayout", error) || !created) {
                if (error.empty()) error = "vkCreateDescriptorSetLayout returned null handle";
                return false;
            }
            desc_layout = created;
        }
        if (!desc_pool) {
            VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = 1;
            pi.poolSizeCount = 1;
            pi.pPoolSizes = &pool_size;
            VkDescriptorPool created = VK_NULL_HANDLE;
            if (!check(fn.vkCreateDescriptorPool(device, &pi, nullptr, &created),
                       "vkCreateDescriptorPool", error) || !created) {
                if (error.empty()) error = "vkCreateDescriptorPool returned null handle";
                return false;
            }
            desc_pool = created;
        }
        if (!desc_set) {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorPool = desc_pool;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &desc_layout;
            VkDescriptorSet created = VK_NULL_HANDLE;
            if (!check(fn.vkAllocateDescriptorSets(device, &ai, &created),
                       "vkAllocateDescriptorSets", error) || !created) {
                if (error.empty()) error = "vkAllocateDescriptorSets returned null handle";
                return false;
            }
            desc_set = created;
        }
        if (!pipe_layout) {
            VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
            VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pli.setLayoutCount = 1;
            pli.pSetLayouts = &desc_layout;
            pli.pushConstantRangeCount = 1;
            pli.pPushConstantRanges = &push;
            VkPipelineLayout created = VK_NULL_HANDLE;
            if (!check(fn.vkCreatePipelineLayout(device, &pli, nullptr, &created),
                       "vkCreatePipelineLayout", error) || !created) {
                if (error.empty()) error = "vkCreatePipelineLayout returned null handle";
                return false;
            }
            pipe_layout = created;
        }
        breadcrumb("vkCreateShaderModule vert");
        VkShaderModule vert = shader(kVertSpv, sizeof(kVertSpv) / 4, error);
        breadcrumb("vkCreateShaderModule frag");
        VkShaderModule frag = vert ? shader(kFragSpv, sizeof(kFragSpv) / 4, error)
                                   : VK_NULL_HANDLE;
        if (!vert || !frag) {
            if (vert) fn.vkDestroyShaderModule(device, vert, nullptr);
            if (frag) fn.vkDestroyShaderModule(device, frag, nullptr);
            return false;
        }
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";
        VkVertexInputBindingDescription bind{0, sizeof(ImDrawVert), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[3]{};
        attrs[0] = {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, pos)};
        attrs[1] = {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, uv)};
        attrs[2] = {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ImDrawVert, col)};
        VkPipelineVertexInputStateCreateInfo vin{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vin.vertexBindingDescriptionCount = 1;
        vin.pVertexBindingDescriptions = &bind;
        vin.vertexAttributeDescriptionCount = 3;
        vin.pVertexAttributeDescriptions = attrs;
        VkPipelineInputAssemblyStateCreateInfo ia{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, extent};
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.pViewports = &viewport;
        vp.scissorCount = 1;
        vp.pScissors = &scissor;
        VkPipelineRasterizationStateCreateInfo rs{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        ms.sampleShadingEnable = VK_FALSE;
        ms.minSampleShading = 1.0f;
        ms.alphaToCoverageEnable = VK_FALSE;
        ms.alphaToOneEnable = VK_FALSE;
        static const VkSampleMask sample_mask = 0xFFFFFFFFu;
        ms.pSampleMask = &sample_mask;
        VkPipelineDepthStencilStateCreateInfo depth{
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = VK_FALSE;
        depth.depthWriteEnable = VK_FALSE;
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        depth.depthBoundsTestEnable = VK_FALSE;
        depth.stencilTestEnable = VK_FALSE;
        depth.front.failOp = VK_STENCIL_OP_KEEP;
        depth.front.passOp = VK_STENCIL_OP_KEEP;
        depth.front.depthFailOp = VK_STENCIL_OP_KEEP;
        depth.front.compareOp = VK_COMPARE_OP_ALWAYS;
        depth.front.compareMask = 0xffu;
        depth.front.writeMask = 0xffu;
        depth.front.reference = 0;
        depth.back = depth.front;
        depth.minDepthBounds = 0.0f;
        depth.maxDepthBounds = 1.0f;
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vin;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pTessellationState = nullptr;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &depth;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &ds;
        ci.layout = pipe_layout;
        ci.renderPass = render_pass;
        ci.subpass = 0;
        ci.basePipelineIndex = -1;
        if (!vert || !frag || !pipe_layout || !desc_layout || !desc_set ||
            !render_pass) {
            error = "pipeline creation aborted: null handle in create info";
            vk_log("%s (vert=%p frag=%p layout=%p desc_layout=%p desc_set=%p "
                   "render_pass=%p)", error.c_str(), (void*)vert, (void*)frag,
                   (void*)pipe_layout, (void*)desc_layout, (void*)desc_set,
                   (void*)render_pass);
            fn.vkDestroyShaderModule(device, vert, nullptr);
            fn.vkDestroyShaderModule(device, frag, nullptr);
            return false;
        }
        VkPipeline created = VK_NULL_HANDLE;
        r744::crash::refresh_maps();
        breadcrumb("vkCreateGraphicsPipelines");
        bool ok = check(fn.vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr,
                                                     &created),
                        "vkCreateGraphicsPipelines", error);
        fn.vkDestroyShaderModule(device, vert, nullptr);
        fn.vkDestroyShaderModule(device, frag, nullptr);
        if (ok && !created) {
            error = "vkCreateGraphicsPipelines returned success with null handle";
            vk_log("%s", error.c_str());
            ok = false;
        }
        if (ok) {
            if (pipeline) fn.vkDestroyPipeline(device, pipeline, nullptr);
            pipeline = created;
        }
        return ok;
    }

    bool ensure_buffer(VkDeviceSize need, VkBufferUsageFlags usage, VkBuffer& buf,
                       VkDeviceMemory& mem, VkDeviceSize& capacity, std::string& error) {
        if (capacity >= need && buf && mem) return true;
        if (need > VkDeviceSize(128) * 1024 * 1024) {
            error = "draw buffer request too large: " + std::to_string(need);
            vk_log("%s", error.c_str());
            return false;
        }
        fn.vkDeviceWaitIdle(device);
        if (buf) fn.vkDestroyBuffer(device, buf, nullptr);
        if (mem) fn.vkFreeMemory(device, mem, nullptr);
        buf = VK_NULL_HANDLE;
        mem = VK_NULL_HANDLE;
        VkDeviceSize grown = std::max<VkDeviceSize>(capacity * 2, 256 * 1024);
        while (grown < need) grown *= 2;
        if (!make_buffer(grown, usage, buf, mem, error)) {
            capacity = 0;
            return false;
        }
        capacity = grown;
        vk_log("draw buffer grown to %llu bytes (need %llu)",
               (unsigned long long)grown, (unsigned long long)need);
        return true;
    }
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}
Renderer::~Renderer() { destroy(); }
bool Renderer::ready() const {
    return impl_->device != VK_NULL_HANDLE && impl_->swapchain &&
           impl_->pipeline != VK_NULL_HANDLE && impl_->render_pass &&
           impl_->pipe_layout && impl_->queue;
}
int Renderer::width() const { return int(impl_->extent.width); }
int Renderer::height() const { return int(impl_->extent.height); }
void Renderer::resize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    bool changed = width != impl_->want_width || height != impl_->want_height;
    impl_->want_width = width;
    impl_->want_height = height;
    const bool transposed =
        impl_->pre_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
        impl_->pre_transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    const uint32_t logical_w =
        transposed ? impl_->extent.height : impl_->extent.width;
    const uint32_t logical_h =
        transposed ? impl_->extent.width : impl_->extent.height;
    (void)changed;
    if (impl_->device && impl_->swapchain &&
        (uint32_t(width) != logical_w || uint32_t(height) != logical_h))
        impl_->recreate = true;
}

bool Renderer::create(ANativeWindow* window, std::string& error) {
    Impl& im = *impl_;
    if (im.device || im.instance) {
        vk_log("create called on live renderer; destroying previous device first");
        destroy();
    }
#ifdef __ANDROID__
    if (!window) { error = "null ANativeWindow"; vk_log("%s", error.c_str()); return false; }
#endif
    if (!im.fn.load(error)) { vk_log("%s", error.c_str()); return false; }
    auto fail = [&]() {
        std::string kept = error;
        destroy();
        error = kept;
        return false;
    };
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Eclipse";
    app.apiVersion = VK_API_VERSION_1_0;
    const char* extensions[] = {"VK_KHR_surface", "VK_KHR_android_surface"};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = extensions;
    breadcrumb("vkCreateInstance");
    if (!check(im.fn.vkCreateInstance(&ici, nullptr, &im.instance), "vkCreateInstance", error) ||
        !im.instance) {
        if (error.empty()) error = "vkCreateInstance returned success with null handle";
        return fail();
    }
#ifdef __ANDROID__
    VkAndroidSurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    sci.window = window;
    breadcrumb("vkCreateAndroidSurfaceKHR");
    if (!check(im.fn.vkCreateAndroidSurfaceKHR(im.instance, &sci, nullptr, &im.surface),
               "vkCreateAndroidSurfaceKHR", error) || !im.surface) {
        if (error.empty()) error = "vkCreateAndroidSurfaceKHR returned null handle";
        return fail();
    }
#else
    (void)window;
    error = "Android surface requires __ANDROID__";
    return fail();
#endif
    breadcrumb("vkEnumeratePhysicalDevices");
    uint32_t dev_count = 0;
    if (!check(im.fn.vkEnumeratePhysicalDevices(im.instance, &dev_count, nullptr),
               "vkEnumeratePhysicalDevices(count)", error)) return fail();
    std::vector<VkPhysicalDevice> devices(dev_count, VK_NULL_HANDLE);
    if (dev_count &&
        !check(im.fn.vkEnumeratePhysicalDevices(im.instance, &dev_count, devices.data()),
               "vkEnumeratePhysicalDevices", error)) return fail();
    devices.resize(dev_count);
    for (VkPhysicalDevice dev : devices) {
        if (!dev) continue;
        uint32_t q_count = 0;
        im.fn.vkGetPhysicalDeviceQueueFamilyProperties(dev, &q_count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(q_count);
        if (q_count)
            im.fn.vkGetPhysicalDeviceQueueFamilyProperties(dev, &q_count, queues.data());
        queues.resize(q_count);
        for (uint32_t i = 0; i < q_count; ++i) {
            VkBool32 present = VK_FALSE;
            im.fn.vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, im.surface, &present);
            if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                im.physical = dev;
                im.queue_family = i;
                break;
            }
        }
        if (im.physical) break;
    }
    if (!im.physical) { error = "no Vulkan graphics+present queue"; vk_log("%s", error.c_str()); return fail(); }
    VkPhysicalDeviceProperties props{};
    im.fn.vkGetPhysicalDeviceProperties(im.physical, &props);
    if (props.limits.maxImageDimension2D > 0)
        im.max_image_dim = props.limits.maxImageDimension2D;
    if (props.limits.maxFramebufferWidth > 0)
        im.max_framebuffer_width = props.limits.maxFramebufferWidth;
    if (props.limits.maxFramebufferHeight > 0)
        im.max_framebuffer_height = props.limits.maxFramebufferHeight;
    if (props.limits.maxViewportDimensions[0] > 0)
        im.max_viewport_width = props.limits.maxViewportDimensions[0];
    if (props.limits.maxViewportDimensions[1] > 0)
        im.max_viewport_height = props.limits.maxViewportDimensions[1];
    vk_log("device '%s' api=%u.%u.%u driver=0x%x vendor=0x%x maxImage2D=%u "
           "maxPushConstants=%u maxFramebuffer=%ux%u",
           props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
           VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
           props.driverVersion, props.vendorID, props.limits.maxImageDimension2D,
           props.limits.maxPushConstantsSize, props.limits.maxFramebufferWidth,
           props.limits.maxFramebufferHeight);
    if (props.limits.maxPushConstantsSize < 16) {
        error = "device push constant limit below 16 bytes";
        vk_log("%s", error.c_str());
        return fail();
    }
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = im.queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    const char* dev_ext[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_ext;
    breadcrumb("vkCreateDevice");
    if (!check(im.fn.vkCreateDevice(im.physical, &dci, nullptr, &im.device), "vkCreateDevice",
               error) || !im.device) {
        if (error.empty()) error = "vkCreateDevice returned success with null handle";
        return fail();
    }
    im.queue = VK_NULL_HANDLE;
    im.fn.vkGetDeviceQueue(im.device, im.queue_family, 0, &im.queue);
    if (!im.queue) { error = "vkGetDeviceQueue returned null queue"; vk_log("%s", error.c_str()); return fail(); }
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = im.queue_family;
    if (!check(im.fn.vkCreateCommandPool(im.device, &pci, nullptr, &im.pool),
               "vkCreateCommandPool", error) || !im.pool) {
        if (error.empty()) error = "vkCreateCommandPool returned null handle";
        return fail();
    }
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = im.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = Impl::kFrames;
    if (!check(im.fn.vkAllocateCommandBuffers(im.device, &cai, im.cmds),
               "vkAllocateCommandBuffers", error) || !im.cmds[0] || !im.cmds[1]) {
        if (error.empty()) error = "vkAllocateCommandBuffers returned null handle";
        return fail();
    }
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fen{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fen.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int i = 0; i < Impl::kFrames; ++i) {
        if (!check(im.fn.vkCreateSemaphore(im.device, &sem, nullptr, &im.image_ready[i]),
                   "vkCreateSemaphore", error) || !im.image_ready[i]) {
            if (error.empty()) error = "vkCreateSemaphore returned null handle";
            return fail();
        }
        if (!check(im.fn.vkCreateFence(im.device, &fen, nullptr, &im.fences[i]), "vkCreateFence",
                   error) || !im.fences[i]) {
            if (error.empty()) error = "vkCreateFence returned null handle";
            return fail();
        }
    }
    breadcrumb("create_chain");
    if (!im.create_chain(error)) return fail();
    vk_log("renderer created %ux%u", im.extent.width, im.extent.height);
    return true;
}

bool Renderer::upload_texture(const TextureUpload& upload, std::string& error) {
    Impl& im = *impl_;
    if (!im.device || !im.desc_set || !im.queue || !im.physical) { error = "renderer not created"; vk_log("%s", error.c_str()); return false; }
    if (!upload.pixels || upload.width <= 0 || upload.height <= 0 ||
        uint32_t(upload.width) > im.max_image_dim ||
        uint32_t(upload.height) > im.max_image_dim) {
        error = "invalid texture upload " + std::to_string(upload.width) + "x" +
                std::to_string(upload.height) + " (max " +
                std::to_string(im.max_image_dim) + ")";
        vk_log("%s", error.c_str());
        return false;
    }
    VkFormatProperties fmt_props{};
    im.fn.vkGetPhysicalDeviceFormatProperties(im.physical, VK_FORMAT_R8G8B8A8_UNORM,
                                              &fmt_props);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                      VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    if ((fmt_props.optimalTilingFeatures & need) != need) {
        error = "R8G8B8A8_UNORM not sampleable on this device";
        vk_log("%s (optimal=0x%x)", error.c_str(), fmt_props.optimalTilingFeatures);
        return false;
    }
    VkDeviceSize bytes = VkDeviceSize(upload.width) * VkDeviceSize(upload.height) * 4;
    if (bytes > VkDeviceSize(64) * 1024 * 1024) {
        error = "texture upload too large: " + std::to_string(bytes);
        vk_log("%s", error.c_str());
        return false;
    }
    const bool reuse = im.font_ready && im.font_image && im.font_view &&
                       im.sampler && im.font_width == upload.width &&
                       im.font_height == upload.height;
    bool copy_submitted = false;
    if (!reuse) {
        im.fn.vkDeviceWaitIdle(im.device);
        im.font_ready = false;
        if (im.font_view) im.fn.vkDestroyImageView(im.device, im.font_view, nullptr);
        if (im.font_image) im.fn.vkDestroyImage(im.device, im.font_image, nullptr);
        if (im.font_memory) im.fn.vkFreeMemory(im.device, im.font_memory, nullptr);
        if (im.sampler) im.fn.vkDestroySampler(im.device, im.sampler, nullptr);
        im.font_view = VK_NULL_HANDLE;
        im.font_image = VK_NULL_HANDLE;
        im.font_memory = VK_NULL_HANDLE;
        im.sampler = VK_NULL_HANDLE;
        im.font_width = im.font_height = 0;
    }
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem = VK_NULL_HANDLE;
    auto cleanup_staging = [&]() {
        if (staging) im.fn.vkDestroyBuffer(im.device, staging, nullptr);
        if (staging_mem) im.fn.vkFreeMemory(im.device, staging_mem, nullptr);
        staging = VK_NULL_HANDLE;
        staging_mem = VK_NULL_HANDLE;
    };
    auto fail = [&]() {
        cleanup_staging();
        if (reuse && !copy_submitted) return false;
        if (copy_submitted) im.fn.vkDeviceWaitIdle(im.device);
        if (im.font_view) im.fn.vkDestroyImageView(im.device, im.font_view, nullptr);
        if (im.font_image) im.fn.vkDestroyImage(im.device, im.font_image, nullptr);
        if (im.font_memory) im.fn.vkFreeMemory(im.device, im.font_memory, nullptr);
        if (im.sampler) im.fn.vkDestroySampler(im.device, im.sampler, nullptr);
        im.font_view = VK_NULL_HANDLE;
        im.font_image = VK_NULL_HANDLE;
        im.font_memory = VK_NULL_HANDLE;
        im.sampler = VK_NULL_HANDLE;
        im.font_width = im.font_height = 0;
        im.font_ready = false;
        return false;
    };
    if (!im.make_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, staging, staging_mem, error))
        return fail();
    void* mapped = nullptr;
    if (!check(im.fn.vkMapMemory(im.device, staging_mem, 0, bytes, 0, &mapped),
               "vkMapMemory(staging)", error) || !mapped) {
        if (error.empty()) error = "vkMapMemory(staging) returned null";
        return fail();
    }
    std::memcpy(mapped, upload.pixels, size_t(bytes));
    im.fn.vkUnmapMemory(im.device, staging_mem);
    if (!reuse) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = {uint32_t(upload.width), uint32_t(upload.height), 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check(im.fn.vkCreateImage(im.device, &ici, nullptr, &im.font_image), "vkCreateImage",
               error) || !im.font_image) {
        if (error.empty()) error = "vkCreateImage returned success with null handle";
        return fail();
    }
    VkMemoryRequirements req{};
    im.fn.vkGetImageMemoryRequirements(im.device, im.font_image, &req);
    if (req.size == 0) {
        error = "vkGetImageMemoryRequirements returned zero size";
        vk_log("%s", error.c_str());
        return fail();
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = im.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX)
        ai.memoryTypeIndex = im.memory_type(req.memoryTypeBits, 0);
    if (ai.memoryTypeIndex == UINT32_MAX) {
        error = "no memory type for font image";
        vk_log("%s (bits=0x%x)", error.c_str(), req.memoryTypeBits);
        return fail();
    }
    if (!check(im.fn.vkAllocateMemory(im.device, &ai, nullptr, &im.font_memory),
               "vkAllocateMemory(font)", error) || !im.font_memory ||
        !check(im.fn.vkBindImageMemory(im.device, im.font_image, im.font_memory, 0),
               "vkBindImageMemory(font)", error)) {
        if (error.empty()) error = "vkAllocateMemory(font) returned null handle";
        return fail();
    }
    }
    if (!im.upload_cmd) {
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = im.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        if (!im.pool ||
            !check(im.fn.vkAllocateCommandBuffers(im.device, &cai, &im.upload_cmd),
                   "vkAllocateCommandBuffers(upload)", error) ||
            !im.upload_cmd) {
            if (error.empty()) error = "no command buffer for upload";
            return fail();
        }
    }
    if (!im.upload_fence) {
        VkFenceCreateInfo fen{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fen.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (!check(im.fn.vkCreateFence(im.device, &fen, nullptr, &im.upload_fence),
                   "vkCreateFence(upload)", error) || !im.upload_fence) {
            if (error.empty()) error = "no fence for upload";
            return fail();
        }
    }
    if (im.fn.vkWaitForFences(im.device, 1, &im.upload_fence, VK_TRUE,
                              500ull * 1000 * 1000) != VK_SUCCESS) {
        error = "upload fence wait timed out";
        vk_log("%s", error.c_str());
        return fail();
    }
    VkCommandBuffer cmd = im.upload_cmd;
    if (!check(im.fn.vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer(upload)", error))
        return fail();
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(im.fn.vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer(upload)", error))
        return fail();
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout = reuse ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                              : VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = im.font_image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.srcAccessMask = reuse ? VK_ACCESS_SHADER_READ_BIT : 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    im.fn.vkCmdPipelineBarrier(
        cmd,
        reuse ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
              : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
        &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {uint32_t(upload.width), uint32_t(upload.height), 1};
    im.fn.vkCmdCopyBufferToImage(cmd, staging, im.font_image,
                                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    im.fn.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                               nullptr, 1, &barrier);
    if (!check(im.fn.vkEndCommandBuffer(cmd), "vkEndCommandBuffer(upload)", error))
        return fail();
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    if (!check(im.fn.vkResetFences(im.device, 1, &im.upload_fence),
               "vkResetFences(upload)", error))
        return fail();
    copy_submitted = true;
    if (!check(im.fn.vkQueueSubmit(im.queue, 1, &submit, im.upload_fence),
               "vkQueueSubmit(upload)", error))
        return fail();
    if (im.fn.vkWaitForFences(im.device, 1, &im.upload_fence, VK_TRUE,
                              500ull * 1000 * 1000) != VK_SUCCESS) {
        error = "upload copy timed out";
        vk_log("%s", error.c_str());
        return fail();
    }
    cleanup_staging();
    if (reuse) {
        im.font_ready = true;
        return true;
    }
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.font_image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (!check(im.fn.vkCreateImageView(im.device, &vi, nullptr, &im.font_view),
               "vkCreateImageView(font)", error) || !im.font_view) {
        if (error.empty()) error = "vkCreateImageView(font) returned null handle";
        return fail();
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.anisotropyEnable = VK_FALSE;
    si.compareEnable = VK_FALSE;
    si.minLod = 0.0f;
    si.maxLod = 0.0f;
    si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    si.unnormalizedCoordinates = VK_FALSE;
    if (!check(im.fn.vkCreateSampler(im.device, &si, nullptr, &im.sampler), "vkCreateSampler",
               error) || !im.sampler) {
        if (error.empty()) error = "vkCreateSampler returned null handle";
        return fail();
    }
    VkDescriptorImageInfo info{im.sampler, im.font_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = im.desc_set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &info;
    im.fn.vkUpdateDescriptorSets(im.device, 1, &write, 0, nullptr);
    im.font_width = upload.width;
    im.font_height = upload.height;
    im.font_ready = true;
    vk_log("atlas uploaded %dx%d (%llu bytes)", upload.width, upload.height,
           (unsigned long long)bytes);
    return true;
}

bool Renderer::render(const ImDrawData& draw_data, std::string& error) {
    Impl& im = *impl_;
    if (!im.device || !draw_data.valid || !draw_data.draw_list) {
        error = "renderer not ready";
        return false;
    }
    if (im.recreate) {
        if (im.swapchain &&
            im.last_chain_create.time_since_epoch().count() != 0) {
            const auto since = std::chrono::steady_clock::now() -
                               im.last_chain_create;
            const auto backoff = std::chrono::milliseconds(
                250 << std::min(im.rapid_chain_creates, 2));
            if (since < backoff) return true;
            im.rapid_chain_creates =
                since < std::chrono::seconds(2) ? im.rapid_chain_creates + 1 : 0;
        }
        if (!im.create_chain(error)) return false;
    }
    if (!im.swapchain || !im.pipeline || !im.render_pass || !im.pipe_layout ||
        !im.queue || im.framebuffers.empty() ||
        im.framebuffers.size() != im.images.size() ||
        im.render_done.size() != im.images.size() ||
        im.views.size() != im.images.size() ||
        std::any_of(im.framebuffers.begin(), im.framebuffers.end(),
                    [](VkFramebuffer fb) { return fb == VK_NULL_HANDLE; }) ||
        std::any_of(im.render_done.begin(), im.render_done.end(),
                    [](VkSemaphore sem) { return sem == VK_NULL_HANDLE; }) ||
        im.extent.width == 0 || im.extent.height == 0) {
        error = "renderer incomplete after create_chain";
        vk_log("%s", error.c_str());
        im.recreate = true;
        return false;
    }
    if (!im.font_ready || !im.desc_set) {
        error = "font atlas not uploaded";
        vk_log("%s", error.c_str());
        return false;
    }
    {
        const bool transposed =
            im.pre_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
            im.pre_transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
        const uint32_t logical_w =
            transposed ? im.extent.height : im.extent.width;
        const uint32_t logical_h =
            transposed ? im.extent.width : im.extent.height;
        if (im.want_width > 0 && im.want_height > 0 &&
            (uint32_t(im.want_width) != logical_w ||
             uint32_t(im.want_height) != logical_h)) {
            if (++im.extent_mismatch_frames == 1 ||
                im.extent_mismatch_frames % 30 == 0) {
                VkSurfaceCapabilitiesKHR caps{};
                if (im.physical && im.surface &&
                    im.fn.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                        im.physical, im.surface, &caps) == VK_SUCCESS &&
                    caps.currentExtent.width != UINT32_MAX &&
                    caps.currentExtent.width > 0 &&
                    caps.currentExtent.height > 0 &&
                    (caps.currentExtent.width != im.extent.width ||
                     caps.currentExtent.height != im.extent.height)) {
                    vk_log("stale swapchain extent %ux%u, surface now "
                           "%ux%u (want %dx%d); recreating",
                           im.extent.width, im.extent.height,
                           caps.currentExtent.width,
                           caps.currentExtent.height, im.want_width,
                           im.want_height);
                    im.extent_mismatch_frames = 0;
                    im.recreate = true;
                    return im.create_chain(error);
                }
            }
        } else {
            im.extent_mismatch_frames = 0;
        }
    }
    int f = im.frame_index;
    if (!im.fences[f] || !im.image_ready[f] || !im.cmds[f]) {
        error = "frame slot sync objects missing; recreating swapchain";
        vk_log("%s (slot %d)", error.c_str(), f);
        im.recreate = true;
        return false;
    }
    VkResult waited = im.fn.vkWaitForFences(im.device, 1, &im.fences[f], VK_TRUE,
                                            100ull * 1000 * 1000);
    if (waited == VK_TIMEOUT) {
        if (++im.fence_timeouts == 1 || im.fence_timeouts % 20 == 0)
            vk_log("fence wait timed out x%d (frame %d); skipping frame",
                   im.fence_timeouts, f);
        return true;
    }
    im.fence_timeouts = 0;
    if (!check(waited, "vkWaitForFences", error)) return false;
    const ImDrawList& dl = *draw_data.draw_list;
    for (uint32_t index : dl.idx_buffer) {
        if (index >= dl.vtx_buffer.size()) {
            error = "draw index out of range; skipping frame";
            vk_log("%s (index=%u verts=%zu)", error.c_str(), index,
                   dl.vtx_buffer.size());
            return false;
        }
    }
    VkDeviceSize vtx_bytes = std::max<VkDeviceSize>(dl.vtx_buffer.size() * sizeof(ImDrawVert), 16);
    VkDeviceSize idx_bytes = std::max<VkDeviceSize>(dl.idx_buffer.size() * sizeof(uint32_t), 16);
    if (!im.ensure_buffer(vtx_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, im.vtx_buffer[f],
                          im.vtx_memory[f], im.vtx_capacity[f], error)) return false;
    if (!im.ensure_buffer(idx_bytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, im.idx_buffer[f],
                          im.idx_memory[f], im.idx_capacity[f], error)) return false;
    void* mapped = nullptr;
    if (!check(im.fn.vkMapMemory(im.device, im.vtx_memory[f], 0, vtx_bytes, 0, &mapped),
               "vkMapMemory(vtx)", error) || !mapped) {
        if (error.empty()) error = "vkMapMemory(vtx) returned null";
        return false;
    }
    float disp_x = std::isfinite(draw_data.display_size.x) && draw_data.display_size.x > 0
                       ? draw_data.display_size.x : float(im.extent.width);
    float disp_y = std::isfinite(draw_data.display_size.y) && draw_data.display_size.y > 0
                       ? draw_data.display_size.y : float(im.extent.height);
    const bool transposed =
        im.pre_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ||
        im.pre_transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    float logical_w = im.want_width > 0 ? float(im.want_width)
                        : transposed ? float(im.extent.height)
                                     : float(im.extent.width);
    float logical_h = im.want_height > 0 ? float(im.want_height)
                        : transposed ? float(im.extent.width)
                                     : float(im.extent.height);
    if (!(logical_w > 0.0f) || !std::isfinite(logical_w)) logical_w = disp_x;
    if (!(logical_h > 0.0f) || !std::isfinite(logical_h)) logical_h = disp_y;
    auto to_buffer = [&](ImVec2 pos) -> ImVec2 {
        float sx = pos.x / logical_w;
        float sy = pos.y / logical_h;
        float u = sx, v = sy;
        switch (im.pre_transform) {
            case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
                u = sy; v = 1.0f - sx; break;
            case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
                u = 1.0f - sy; v = sx; break;
            case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
                u = 1.0f - sx; v = 1.0f - sy; break;
            case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_BIT_KHR:
                u = 1.0f - sx; v = sy; break;
            default:
                break;
        }
        return {u * float(im.extent.width), v * float(im.extent.height)};
    };
    if (!dl.vtx_buffer.empty()) {
        if (im.pre_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
            std::memcpy(mapped, dl.vtx_buffer.data(),
                        dl.vtx_buffer.size() * sizeof(ImDrawVert));
        } else {
            ImDrawVert* dst = static_cast<ImDrawVert*>(mapped);
            for (size_t i = 0; i < dl.vtx_buffer.size(); ++i) {
                dst[i] = dl.vtx_buffer[i];
                dst[i].pos = to_buffer(dl.vtx_buffer[i].pos);
            }
        }
    }
    im.fn.vkUnmapMemory(im.device, im.vtx_memory[f]);
    mapped = nullptr;
    if (!check(im.fn.vkMapMemory(im.device, im.idx_memory[f], 0, idx_bytes, 0, &mapped),
               "vkMapMemory(idx)", error) || !mapped) {
        if (error.empty()) error = "vkMapMemory(idx) returned null";
        return false;
    }
    if (!dl.idx_buffer.empty())
        std::memcpy(mapped, dl.idx_buffer.data(), dl.idx_buffer.size() * sizeof(uint32_t));
    im.fn.vkUnmapMemory(im.device, im.idx_memory[f]);

    uint32_t image_index = 0;
    VkResult acquired = im.fn.vkAcquireNextImageKHR(im.device, im.swapchain,
                                                    100ull * 1000 * 1000,
                                                    im.image_ready[f], VK_NULL_HANDLE,
                                                    &image_index);
    if (acquired == VK_TIMEOUT || acquired == VK_NOT_READY) {
        if (++im.acquire_timeouts >= 20) {
            im.acquire_timeouts = 0;
            error = "vkAcquireNextImageKHR timed out repeatedly; "
                    "recreating swapchain";
            vk_log("%s", error.c_str());
            im.recreate = true;
            return false;
        }
        return true;
    }
    im.acquire_timeouts = 0;
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        im.recreate = true;
        return true;
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
        return check(acquired, "vkAcquireNextImageKHR", error);
    if (acquired == VK_SUBOPTIMAL_KHR) im.note_suboptimal("acquire");
    if (image_index >= im.framebuffers.size() || image_index >= im.render_done.size()) {
        error = "acquired image index out of range: " + std::to_string(image_index);
        vk_log("%s (framebuffers=%zu)", error.c_str(), im.framebuffers.size());
        im.recreate = true;
        return false;
    }
    VkCommandBuffer cmd = im.cmds[f];
    auto fail_acquired = [&]() {
        im.recreate = true;
        return false;
    };
    if (!check(im.fn.vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer", error))
        return fail_acquired();
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (!check(im.fn.vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer", error))
        return fail_acquired();
    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = im.render_pass;
    rp.framebuffer = im.framebuffers[image_index];
    rp.renderArea = {{0, 0}, im.extent};
    rp.clearValueCount = 1;
    rp.pClearValues = &clear;
    im.fn.vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
    float view_w = float(im.extent.width);
    float view_h = float(im.extent.height);
    if (im.pre_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        view_w = std::clamp(view_w * disp_x / logical_w, 1.0f, view_w);
        view_h = std::clamp(view_h * disp_y / logical_h, 1.0f, view_h);
    }
    VkViewport viewport{0, 0, view_w, view_h, 0, 1};
    im.fn.vkCmdSetViewport(cmd, 0, 1, &viewport);
    im.fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, im.pipeline);
    im.fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, im.pipe_layout, 0, 1,
                                  &im.desc_set, 0, nullptr);
    VkDeviceSize offset = 0;
    im.fn.vkCmdBindVertexBuffers(cmd, 0, 1, &im.vtx_buffer[f], &offset);
    im.fn.vkCmdBindIndexBuffer(cmd, im.idx_buffer[f], 0, VK_INDEX_TYPE_UINT32);
    float scale_x = float(im.extent.width) / logical_w;
    float scale_y = float(im.extent.height) / logical_h;
    float push[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
    if (im.pre_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        push[0] = 2.0f / std::max(1.0f, disp_x);
        push[1] = 2.0f / std::max(1.0f, disp_y);
    } else {
        push[0] = 2.0f / std::max(1.0f, float(im.extent.width));
        push[1] = 2.0f / std::max(1.0f, float(im.extent.height));
    }
    im.fn.vkCmdPushConstants(cmd, im.pipe_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), push);
    int skipped = 0;
    for (const ImDrawCmd& c : dl.cmd_buffer) {
        if (c.elem_count == 0) continue;
        if (uint64_t(c.idx_offset) + c.elem_count > dl.idx_buffer.size() ||
            c.vtx_offset > dl.vtx_buffer.size() ||
            !std::isfinite(c.clip_rect.x) || !std::isfinite(c.clip_rect.y) ||
            !std::isfinite(c.clip_rect.z) || !std::isfinite(c.clip_rect.w)) {
            ++skipped;
            continue;
        }
        ImVec2 clip_min, clip_max;
        if (im.pre_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
            clip_min = {c.clip_rect.x * scale_x, c.clip_rect.y * scale_y};
            clip_max = {c.clip_rect.z * scale_x, c.clip_rect.w * scale_y};
        } else {
            ImVec2 a = to_buffer({c.clip_rect.x, c.clip_rect.y});
            ImVec2 b = to_buffer({c.clip_rect.z, c.clip_rect.w});
            clip_min = {std::min(a.x, b.x), std::min(a.y, b.y)};
            clip_max = {std::max(a.x, b.x), std::max(a.y, b.y)};
        }
        int32_t cx = int32_t(std::clamp(clip_min.x, 0.0f, float(im.extent.width)));
        int32_t cy = int32_t(std::clamp(clip_min.y, 0.0f, float(im.extent.height)));
        int32_t cx2 = int32_t(std::clamp(clip_max.x, 0.0f, float(im.extent.width)));
        int32_t cy2 = int32_t(std::clamp(clip_max.y, 0.0f, float(im.extent.height)));
        int32_t cw = cx2 - cx;
        int32_t ch = cy2 - cy;
        if (cw <= 0 || ch <= 0) continue;
        VkRect2D scissor{{cx, cy}, {uint32_t(cw), uint32_t(ch)}};
        im.fn.vkCmdSetScissor(cmd, 0, 1, &scissor);
        im.fn.vkCmdDrawIndexed(cmd, c.elem_count, 1, c.idx_offset, int32_t(c.vtx_offset), 0);
    }
    if (skipped) vk_log("skipped %d invalid draw commands", skipped);
    im.fn.vkCmdEndRenderPass(cmd);
    if (!check(im.fn.vkEndCommandBuffer(cmd), "vkEndCommandBuffer", error))
        return fail_acquired();
    if (!check(im.fn.vkResetFences(im.device, 1, &im.fences[f]), "vkResetFences", error))
        return fail_acquired();
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &im.image_ready[f];
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &im.render_done[image_index];
    if (!check(im.fn.vkQueueSubmit(im.queue, 1, &submit, im.fences[f]), "vkQueueSubmit", error))
        return fail_acquired();
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &im.render_done[image_index];
    present.swapchainCount = 1;
    present.pSwapchains = &im.swapchain;
    present.pImageIndices = &image_index;
    VkResult presented = im.fn.vkQueuePresentKHR(im.queue, &present);
    im.frame_index = (f + 1) % Impl::kFrames;
    if (presented == VK_ERROR_OUT_OF_DATE_KHR) {
        im.recreate = true;
        return true;
    }
    if (presented == VK_SUBOPTIMAL_KHR) {
        im.note_suboptimal("present");
        return true;
    }
    im.rapid_chain_creates = 0;
    if (!check(presented, "vkQueuePresentKHR", error)) {
        im.recreate = true;
        return false;
    }
    return true;
}

void Renderer::destroy() {
    Impl& im = *impl_;
    if (!im.device && !im.instance && !im.surface) return;
    vk_log("destroying renderer (device=%p instance=%p)",
           (void*)im.device, (void*)im.instance);
    if (im.device) {
        vk_log("destroy: vkDeviceWaitIdle begin");
        if (im.fn.vkDeviceWaitIdle) im.fn.vkDeviceWaitIdle(im.device);
        vk_log("destroy: vkDeviceWaitIdle done");
        im.destroy_chain();
        if (im.pipeline) im.fn.vkDestroyPipeline(im.device, im.pipeline, nullptr);
        if (im.pipe_layout) im.fn.vkDestroyPipelineLayout(im.device, im.pipe_layout, nullptr);
        if (im.desc_pool) im.fn.vkDestroyDescriptorPool(im.device, im.desc_pool, nullptr);
        if (im.desc_layout) im.fn.vkDestroyDescriptorSetLayout(im.device, im.desc_layout, nullptr);
        if (im.render_pass) im.fn.vkDestroyRenderPass(im.device, im.render_pass, nullptr);
        if (im.font_view) im.fn.vkDestroyImageView(im.device, im.font_view, nullptr);
        if (im.font_image) im.fn.vkDestroyImage(im.device, im.font_image, nullptr);
        if (im.font_memory) im.fn.vkFreeMemory(im.device, im.font_memory, nullptr);
        if (im.sampler) im.fn.vkDestroySampler(im.device, im.sampler, nullptr);
        for (int i = 0; i < Impl::kFrames; ++i) {
            if (im.vtx_buffer[i]) im.fn.vkDestroyBuffer(im.device, im.vtx_buffer[i], nullptr);
            if (im.vtx_memory[i]) im.fn.vkFreeMemory(im.device, im.vtx_memory[i], nullptr);
            if (im.idx_buffer[i]) im.fn.vkDestroyBuffer(im.device, im.idx_buffer[i], nullptr);
            if (im.idx_memory[i]) im.fn.vkFreeMemory(im.device, im.idx_memory[i], nullptr);
            if (im.image_ready[i]) im.fn.vkDestroySemaphore(im.device, im.image_ready[i], nullptr);
            if (im.fences[i]) im.fn.vkDestroyFence(im.device, im.fences[i], nullptr);
        }
        if (im.upload_fence) im.fn.vkDestroyFence(im.device, im.upload_fence, nullptr);
        if (im.pool) im.fn.vkDestroyCommandPool(im.device, im.pool, nullptr);
        if (im.fn.vkDestroyDevice) im.fn.vkDestroyDevice(im.device, nullptr);
    }
    if (im.surface && im.instance && im.fn.vkDestroySurfaceKHR)
        im.fn.vkDestroySurfaceKHR(im.instance, im.surface, nullptr);
    if (im.instance && im.fn.vkDestroyInstance)
        im.fn.vkDestroyInstance(im.instance, nullptr);
    im.instance = VK_NULL_HANDLE;
    im.surface = VK_NULL_HANDLE;
    im.physical = VK_NULL_HANDLE;
    im.device = VK_NULL_HANDLE;
    im.queue = VK_NULL_HANDLE;
    im.queue_family = 0;
    im.swapchain = VK_NULL_HANDLE;
    im.format = VK_FORMAT_B8G8R8A8_UNORM;
    im.extent = {0, 0};
    im.images.clear();
    im.views.clear();
    im.framebuffers.clear();
    im.render_done.clear();
    im.render_pass = VK_NULL_HANDLE;
    im.render_pass_format = VK_FORMAT_UNDEFINED;
    im.pool = VK_NULL_HANDLE;
    for (int i = 0; i < Impl::kFrames; ++i) {
        im.cmds[i] = VK_NULL_HANDLE;
        im.image_ready[i] = VK_NULL_HANDLE;
        im.fences[i] = VK_NULL_HANDLE;
        im.vtx_buffer[i] = VK_NULL_HANDLE;
        im.vtx_memory[i] = VK_NULL_HANDLE;
        im.vtx_capacity[i] = 0;
        im.idx_buffer[i] = VK_NULL_HANDLE;
        im.idx_memory[i] = VK_NULL_HANDLE;
        im.idx_capacity[i] = 0;
    }
    im.frame_index = 0;
    im.fence_timeouts = 0;
    im.acquire_timeouts = 0;
    im.extent_mismatch_frames = 0;
    im.suboptimal_frames = 0;
    im.last_chain_create = {};
    im.rapid_chain_creates = 0;
    im.desc_layout = VK_NULL_HANDLE;
    im.desc_pool = VK_NULL_HANDLE;
    im.desc_set = VK_NULL_HANDLE;
    im.pipe_layout = VK_NULL_HANDLE;
    im.pipeline = VK_NULL_HANDLE;
    im.font_image = VK_NULL_HANDLE;
    im.font_memory = VK_NULL_HANDLE;
    im.font_view = VK_NULL_HANDLE;
    im.sampler = VK_NULL_HANDLE;
    im.font_ready = false;
    im.font_width = im.font_height = 0;
    im.upload_cmd = VK_NULL_HANDLE;
    im.upload_fence = VK_NULL_HANDLE;
    im.recreate = true;
    im.pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
}

}

namespace r744::ui::render {

struct EditorRender::Impl {
    vulkan::Renderer renderer;
    ImGuiContext* ctx = nullptr;
    ::ui::AppCallbacks callbacks;
    int width = 0;
    int height = 0;
    int inset = 0;
    float density = 1.0f;
    int safe[4] = {0, 0, 0, 0};
    bool blur = false;
    bool font_uploaded = false;
    size_t composing_len = 0;
    std::string clipboard;
    ANativeWindow* window = nullptr;
    std::string workspace;
    bool app_inited = false;
    int create_attempts = 0;
};

EditorRender::EditorRender() : impl_(std::make_unique<Impl>()) {}
EditorRender::~EditorRender() { surface_destroy(); }

namespace {

template <typename ImplT>
bool try_create(ImplT& im, std::string& error) {
    ++im.create_attempts;
    if (im.width <= 0 || im.height <= 0) {
        error = "surface_create with invalid size " + std::to_string(im.width) +
                "x" + std::to_string(im.height);
        if (im.create_attempts == 1 || im.create_attempts % 20 == 0)
            vulkan::vk_log("%s (attempt %d, deferring to frame retry)",
                           error.c_str(), im.create_attempts);
        return false;
    }
    if (!im.window) {
        error = "surface_create with null window";
        vulkan::vk_log("%s", error.c_str());
        return false;
    }
    if (!im.ctx) im.ctx = ImGui::CreateContext();
    if (!im.ctx) {
        error = "ImGui context creation failed";
        vulkan::vk_log("%s", error.c_str());
        return false;
    }
    ImGui::SetCurrentContext(im.ctx);
    if (!im.app_inited) {
        ::ui::AppInit(im.workspace.c_str(), im.callbacks);
        im.app_inited = true;
    }
    vulkan::set_breadcrumb_workspace(im.workspace);
    vulkan::breadcrumb("renderer_create");
    im.renderer.resize(im.width, im.height);
    if (!im.renderer.create(im.window, error)) {
        if (im.create_attempts > 1)
            vulkan::vk_log("renderer create retry %d failed: %s",
                           im.create_attempts, error.c_str());
        return false;
    }
    im.renderer.resize(im.width, im.height);
    ImFontAtlas* atlas = ImGui::GetIO().fonts;
    const size_t atlas_bytes = size_t(ImFontAtlas::kWidth) * ImFontAtlas::kHeight * 4;
    if (!atlas || atlas->pixels.size() != atlas_bytes) {
        error = "font atlas bake failed: " +
                std::to_string(atlas ? atlas->pixels.size() : 0) + " of " +
                std::to_string(atlas_bytes) + " bytes";
        vulkan::vk_log("%s", error.c_str());
        im.renderer.destroy();
        return false;
    }
    vulkan::breadcrumb("upload_texture atlas");
    vulkan::TextureUpload upload{atlas->pixels.data(), ImFontAtlas::kWidth,
                                 ImFontAtlas::kHeight};
    if (!im.renderer.upload_texture(upload, error)) {
        im.renderer.destroy();
        return false;
    }
    atlas->dirty = false;
    im.font_uploaded = true;
    if (im.create_attempts > 1)
        vulkan::vk_log("renderer recovered on create attempt %d",
                       im.create_attempts);
    im.create_attempts = 0;
    return true;
}

}

bool EditorRender::surface_create(ANativeWindow* window, int width, int height, float density,
                                  const char* workspace_path, const ::ui::AppCallbacks& callbacks,
                                  std::string& error) {
    Impl& im = *impl_;
    if (im.renderer.ready() || im.font_uploaded) {
        vulkan::vk_log("surface_create on live editor; destroying previous renderer");
        im.renderer.destroy();
        im.font_uploaded = false;
    }
    im.window = window;
    im.workspace = workspace_path ? workspace_path : "";
    im.callbacks = callbacks;
    im.app_inited = false;
    im.create_attempts = 0;
    if (width > 0) im.width = std::min(width, 16384);
    if (height > 0) im.height = std::min(height, 16384);
    if (std::isfinite(density) && density > 0)
        im.density = std::clamp(density, 0.25f, 16.0f);
    return try_create(im, error);
}

void EditorRender::surface_destroy() {
    Impl& im = *impl_;
    im.window = nullptr;
    im.app_inited = false;
    im.create_attempts = 0;
    im.renderer.destroy();
    im.font_uploaded = false;
    if (im.ctx) {
        ImGui::DestroyContext(im.ctx);
        im.ctx = nullptr;
    }
}

void EditorRender::viewport(int width, int height, int inset, float density) {
    Impl& im = *impl_;
    if (width > 0) im.width = std::min(width, 16384);
    if (height > 0) im.height = std::min(height, 16384);
    im.inset = std::clamp(inset, 0, 16384);
    if (std::isfinite(density) && density > 0)
        im.density = std::clamp(density, 0.25f, 16.0f);
    im.renderer.resize(im.width, im.height);
}

void EditorRender::safe_area(int left, int top, int right, int bottom) {
    impl_->safe[0] = std::clamp(left, -16384, 16384);
    impl_->safe[1] = std::clamp(top, -16384, 16384);
    impl_->safe[2] = std::clamp(right, -16384, 16384);
    impl_->safe[3] = std::clamp(bottom, -16384, 16384);
}

bool EditorRender::frame(std::string& error) {
    Impl& im = *impl_;
    if (im.window && (!im.ctx || !im.renderer.ready() || !im.font_uploaded)) {
        if (!try_create(im, error)) return false;
    }
    if (!im.ctx) { error = "editor not created"; return false; }
    ImGui::SetCurrentContext(im.ctx);
    ImGuiIO& io = ImGui::GetIO();
    (void)im.inset;
    io.display_size = {float(std::max(1, im.width)), float(std::max(1, im.height))};
    io.density = im.density > 0 ? im.density : 1.0f;
    if (!io.fonts) { error = "font atlas unavailable"; return false; }
    if (io.fonts->dirty) {
        const size_t atlas_bytes = size_t(ImFontAtlas::kWidth) * ImFontAtlas::kHeight * 4;
        if (io.fonts->pixels.size() != atlas_bytes) {
            error = "font atlas size mismatch on re-upload";
            vulkan::vk_log("%s", error.c_str());
            return false;
        }
        vulkan::TextureUpload upload{io.fonts->pixels.data(), ImFontAtlas::kWidth,
                                     ImFontAtlas::kHeight};
        if (!im.renderer.upload_texture(upload, error)) return false;
        io.fonts->dirty = false;
        im.font_uploaded = true;
    }
    ImGui::NewFrame();
    ::ui::AppFrame();
    ImGui::Render();
    return im.renderer.render(*ImGui::GetDrawData(), error);
}

bool EditorRender::pointer(int action, float x, float y, int source) {
    (void)source;
    if (!impl_->ctx || !std::isfinite(x) || !std::isfinite(y)) return false;
    x = std::clamp(x, -16384.0f, 16384.0f);
    y = std::clamp(y, -16384.0f, 16384.0f);
    ImGui::SetCurrentContext(impl_->ctx);
    if (action == 0 && !::ui::AppEditorOpen()) {
        ImVec2 tmin, tmax;
        if (!::ui::AppToggleRect(tmin, tmax) || x < tmin.x || y < tmin.y ||
            x >= tmax.x || y >= tmax.y)
            return false;
    }
    switch (action) {
        case 0:
            ImGui::AddMousePosEvent(x, y);
            ImGui::AddMouseButtonEvent(0, true);
            return true;
        case 1:
        case 4:
            ImGui::AddMousePosEvent(x, y);
            return true;
        case 2:
            ImGui::AddMousePosEvent(x, y);
            ImGui::AddMouseButtonEvent(0, false);
            return true;
        case 3:
            ImGui::AddMouseButtonEvent(0, false);
            return true;
        case 5:
            ImGui::AddMousePosEvent(-1.0f, -1.0f);
            return true;
        default:
            return false;
    }
}

void EditorRender::scroll(float x, float y) {
    if (!impl_->ctx || !std::isfinite(x) || !std::isfinite(y)) return;
    x = std::clamp(x, -1000.0f, 1000.0f);
    y = std::clamp(y, -1000.0f, 1000.0f);
    ImGui::SetCurrentContext(impl_->ctx);
    ImGui::AddMouseWheelEvent(x, y);
}

void EditorRender::key(int keycode, bool down, int modifiers) {
    (void)modifiers;
    if (!impl_->ctx || keycode < 0) return;
    ImGui::SetCurrentContext(impl_->ctx);
    ImGui::AddKeyEvent(keycode, down);
}

bool EditorRender::text_input(int edit_code, std::string_view text, int count) {
    Impl& im = *impl_;
    if (!im.ctx) return false;
    count = std::clamp(count, 0, 100000);
    if (text.size() > 1024 * 1024) text = text.substr(0, 1024 * 1024);
    ImGui::SetCurrentContext(im.ctx);
    switch (edit_code) {
        case 1:
        case 2: {
            if (im.composing_len > 0) {
                for (size_t i = 0; i < im.composing_len; ++i) ImGui::AddKeyEvent(11, true);
                im.composing_len = 0;
            }
            ImGui::AddInputCharactersUTF8(text);
            if (edit_code == 1) im.composing_len = text.size();
            return true;
        }
        case 3:
            im.composing_len = 0;
            return true;
        case 4:
            ::ui::OnClipboard(std::string(text));
            return true;
        case 5:
            for (int i = 0; i < count; ++i) ImGui::AddKeyEvent(11, true);
            return true;
        case 6:
            for (int i = 0; i < count; ++i) ImGui::AddKeyEvent(10, true);
            return true;
        case 7:
            return true;
        case 8:
            ::ui::LuauEditor::UndoLast();
            return true;
        case 9:
            return true;
        case 10:
        case 11: {
            std::vector<::ui::TabText> tabs = ::ui::AppGetTabs(nullptr);
            int active = ::ui::ActiveTab();
            if (active >= 0 && active < int(tabs.size())) {
                im.clipboard = tabs[size_t(active)].text;
                if (im.callbacks.set_clipboard) im.callbacks.set_clipboard(im.clipboard);
            }
            if (edit_code == 11) ::ui::LuauEditor::Clear();
            return true;
        }
        default:
            return false;
    }
}

void EditorRender::action(int action_code) {
    Impl& im = *impl_;
    if (!im.ctx) return;
    ImGui::SetCurrentContext(im.ctx);
    switch (action_code) {
        case 1:
            if (g_ctx) { g_ctx->active_id.clear(); g_ctx->focus_id.clear(); }
            break;
        case 2:
            ::ui::RunActive();
            break;
        case 5:
            ImGui::AddMouseButtonEvent(0, false);
            if (g_ctx) g_ctx->key_events.clear();
            break;
        case 6:
            surface_destroy();
            break;
        default:
            break;
    }
}

void EditorRender::blur_active(bool active) {
    impl_->blur = active;
    ::ui::glass::set_backdrop_active(active);
}

std::vector<std::array<float, 5>> EditorRender::blur_rects() const {
    return ::ui::glass::flat_rects();
}

InputState EditorRender::input_state() const {
    InputState out;
    if (!impl_->ctx) return out;
    ImGui::SetCurrentContext(impl_->ctx);
    const ImGuiIO& io = ImGui::GetIO();
    if (!::ui::AppEditorOpen()) return out;
    out.want_mouse = io.want_capture_mouse;
    out.want_keyboard = io.want_capture_keyboard;
    out.want_text_input = io.want_text_input;
    return out;
}

std::string EditorRender::clipboard_text() const { return impl_->clipboard; }

}
// decompiled by kame_v1
