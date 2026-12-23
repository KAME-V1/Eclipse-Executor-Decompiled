#include "editor_glass.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace ui::glass {
namespace {

constexpr std::size_t kMaxRects = 16;
std::mutex g_rects_mutex;
std::vector<GlassRect> g_rects;
std::atomic<bool> g_backdrop_active{false};

bool finite_rect(const GlassRect& rect) {
    constexpr float kMaxCoord = 16384.0f;
    return std::isfinite(rect.min_x) && std::isfinite(rect.min_y) &&
           std::isfinite(rect.max_x) && std::isfinite(rect.max_y) &&
           std::fabs(rect.min_x) <= kMaxCoord &&
           std::fabs(rect.min_y) <= kMaxCoord &&
           std::fabs(rect.max_x) <= kMaxCoord &&
           std::fabs(rect.max_y) <= kMaxCoord &&
           rect.max_x - rect.min_x >= 1.0f && rect.max_y - rect.min_y >= 1.0f;
}

bool inside_rounded(const GlassRect& rect, float x, float y) {
    if (x < rect.min_x || x >= rect.max_x || y < rect.min_y || y >= rect.max_y)
        return false;
    float r = std::min({rect.corner_radius, (rect.max_x - rect.min_x) * 0.5f,
                        (rect.max_y - rect.min_y) * 0.5f});
    if (r <= 0.0f) return true;
    float cx = std::clamp(x, rect.min_x + r, rect.max_x - r);
    float cy = std::clamp(y, rect.min_y + r, rect.max_y - r);
    float dx = x - cx;
    float dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

void box_blur_pass(const std::vector<uint8_t>& src, std::vector<uint8_t>& dst, int width,
                   int height, int half, bool horizontal, int min_x, int min_y, int max_x,
                   int max_y) {
    dst = src;
    if (half <= 0) return;
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            int sum[3] = {0, 0, 0};
            int count = 0;
            for (int k = -half; k <= half; ++k) {
                int sx = horizontal ? std::clamp(x + k, 0, width - 1) : x;
                int sy = horizontal ? y : std::clamp(y + k, 0, height - 1);
                const uint8_t* px = &src[(size_t(sy) * width + sx) * 4];
                for (int c = 0; c < 3; ++c) sum[c] += px[c];
                ++count;
            }
            uint8_t* out = &dst[(size_t(y) * width + x) * 4];
            for (int c = 0; c < 3; ++c) out[c] = uint8_t(sum[c] / count);
            out[3] = 255;
        }
    }
}

}

void begin_frame() {
    std::lock_guard<std::mutex> lock(g_rects_mutex);
    g_rects.clear();
}

void record(ImVec2 min, ImVec2 max, float corner_radius) {
    GlassRect rect{min.x, min.y, max.x, max.y,
                   std::isfinite(corner_radius) ? std::max(0.0f, corner_radius) : 0.0f};
    if (!finite_rect(rect)) return;
    rect.corner_radius = std::min(
        rect.corner_radius,
        std::min(rect.max_x - rect.min_x, rect.max_y - rect.min_y) * 0.5f);
    std::lock_guard<std::mutex> lock(g_rects_mutex);
    if (g_rects.size() >= kMaxRects) return;
    for (const GlassRect& existing : g_rects) {
        if (existing.min_x == rect.min_x && existing.min_y == rect.min_y &&
            existing.max_x == rect.max_x && existing.max_y == rect.max_y)
            return;
    }
    g_rects.push_back(rect);
}

std::vector<GlassRect> rects() {
    std::lock_guard<std::mutex> lock(g_rects_mutex);
    return g_rects;
}

std::vector<std::array<float, 5>> flat_rects() {
    std::vector<GlassRect> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_rects_mutex);
        snapshot = g_rects;
    }
    std::vector<std::array<float, 5>> out;
    out.reserve(std::min(snapshot.size(), kMaxRects));
    for (const GlassRect& rect : snapshot) {
        if (out.size() >= kMaxRects) break;
        if (!finite_rect(rect)) continue;
        out.push_back({rect.min_x, rect.min_y, rect.max_x, rect.max_y,
                       std::isfinite(rect.corner_radius)
                           ? std::clamp(rect.corner_radius, 0.0f, 512.0f)
                           : 0.0f});
    }
    return out;
}

void set_backdrop_active(bool active) { g_backdrop_active.store(active); }
bool backdrop_active() { return g_backdrop_active.load(); }

ImU32 panel_color(ImU32 color) {
    if (!g_backdrop_active.load()) return color;
    uint32_t alpha = uint32_t(std::lround(float(color >> 24) * 0.9f));
    return (color & 0x00ffffffu) | (alpha << 24);
}

float tabs_strip_size(bool landscape, float panel_width, float panel_height, float unit) {
    if (!std::isfinite(unit) || unit <= 0.0f) return 0.0f;
    if (landscape) {
        if (!std::isfinite(panel_width) || panel_width <= 0.0f) return 0.0f;
        float size = 0.34f * (panel_width - 77.0833f * unit);
        float strip = std::clamp(size, 125.0f * unit, 184.1667f * unit);
        return std::clamp(strip, 0.0f, panel_width * 0.5f);
    }
    if (!std::isfinite(panel_height) || panel_height <= 0.0f) return 0.0f;
    float size = 0.3f * (panel_height - 68.75f * unit);
    float strip = std::clamp(size, 0.0f, 184.1667f * unit);
    return std::clamp(strip, 0.0f, panel_height * 0.5f);
}

void blur_background(uint8_t* rgba, int width, int height, float radius_px) {
    if (!rgba || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        int64_t(width) * height > 16 * 1024 * 1024 ||
        !std::isfinite(radius_px) || radius_px <= 0.0f)
        return;
    std::vector<GlassRect> rects;
    {
        std::lock_guard<std::mutex> lock(g_rects_mutex);
        rects = g_rects;
    }
    if (rects.empty()) return;
    int half = std::clamp(int(std::lround(radius_px * 0.5f)), 1, 64);
    std::vector<uint8_t> src(rgba, rgba + size_t(width) * height * 4);
    std::vector<uint8_t> tmp;
    int min_x = width - 1;
    int min_y = height - 1;
    int max_x = 0;
    int max_y = 0;
    for (const GlassRect& rect : rects) {
        min_x = std::min(min_x, int(std::floor(rect.min_x)));
        min_y = std::min(min_y, int(std::floor(rect.min_y)));
        max_x = std::max(max_x, int(std::ceil(rect.max_x)) - 1);
        max_y = std::max(max_y, int(std::ceil(rect.max_y)) - 1);
    }
    int margin = half * 3;
    min_x = std::clamp(min_x - margin, 0, width - 1);
    min_y = std::clamp(min_y - margin, 0, height - 1);
    max_x = std::clamp(max_x + margin, 0, width - 1);
    max_y = std::clamp(max_y + margin, 0, height - 1);
    for (int pass = 0; pass < 3; ++pass) {
        box_blur_pass(src, tmp, width, height, half, true, min_x, min_y, max_x, max_y);
        box_blur_pass(tmp, src, width, height, half, false, min_x, min_y, max_x, max_y);
    }
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            bool inside = false;
            for (const GlassRect& rect : rects) {
                if (inside_rounded(rect, x + 0.5f, y + 0.5f)) {
                    inside = true;
                    break;
                }
            }
            if (!inside) continue;
            size_t offset = (size_t(y) * width + x) * 4;
            std::memcpy(rgba + offset, src.data() + offset, 3);
        }
    }
}

}
