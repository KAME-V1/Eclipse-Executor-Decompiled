#pragma once

#include "editor_render.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace icon_art {

struct Layer {
    const char* path;
    float stroke;
};

struct Def {
    float view_w;
    float view_h;
    Layer layers[3];
};

inline const Def kIcons[16] = {
    {56.0f, 56.0f, {{"M21.7257 7.959C18.2785 9.0383 15.168 10.9885 12.6948 13.6212C10.2216 16.2539 8.46924 19.48 7.60715 22.9878C6.74507 26.4956 6.80238 30.1665 7.77355 33.6457C8.74471 37.1249 10.5969 40.2947 13.1511 42.8489C15.7053 45.4031 18.8751 47.2553 22.3543 48.2265C25.8335 49.1976 29.5044 49.2549 33.0122 48.3928C36.52 47.5308 39.7461 45.7784 42.3788 43.3052C45.0115 40.832 46.9617 37.7215 48.041 34.2743C46.3697 36.2349 44.3107 37.8282 41.9935 38.9541C39.6763 40.0801 37.1512 40.7141 34.577 40.8165C32.0028 40.9188 29.4353 40.4872 27.0361 39.5488C24.6368 38.6104 22.4578 37.1855 20.6361 35.3639C18.8145 33.5422 17.3896 31.3632 16.4512 28.9639C15.5128 26.5647 15.0812 23.9972 15.1835 21.423C15.2859 18.8488 15.92 16.3237 17.0459 14.0065C18.1718 11.6893 19.7651 9.6303 21.7257 7.959Z", 0.0f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {44.0f, 44.0f, {{"M11 7.33333H33C36.0376 7.33333 38.5 9.79577 38.5 12.8333V31.1667C38.5 34.2042 36.0376 36.6667 33 36.6667H11C7.96243 36.6667 5.5 34.2042 5.5 31.1667V12.8333C5.5 9.79577 7.96243 7.33333 11 7.33333Z", 3.6666701f}, {"M13.75 17.4167L19.25 22L13.75 26.5833M22.9167 27.5H30.25", 3.6666701f}, {nullptr, 0.0f}}},  
    {44.0f, 44.0f, {{"M11.9167 11.9167L32.0833 32.0833M32.0833 11.9167L11.9167 32.0833", 3.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M10.6667 7.46667V24.5333C10.6667 25.6 11.8667 26.2667 12.6667 25.6L26 17.0667C26.8 16.5333 26.8 15.3333 26 14.8L12.6667 6.26667C11.8667 5.73333 10.6667 6.4 10.6667 7.46667Z", 0.0f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M10 6H22C23.841 6 25.3333 7.49238 25.3333 9.33333V24.6667C25.3333 26.5076 23.841 28 22 28H10C8.15905 28 6.66667 26.5076 6.66667 24.6667V9.33333C6.66667 7.49238 8.15905 6 10 6Z", 2.6666701f}, {"M13.6 3.33333H18.4C19.2837 3.33333 20 4.04968 20 4.93333V7.06667C20 7.95032 19.2837 8.66667 18.4 8.66667H13.6C12.7163 8.66667 12 7.95032 12 7.06667V4.93333C12 4.04968 12.7163 3.33333 13.6 3.33333Z", 2.6666701f}, {"M14 14.6667V22.1333C14 22.5333 14.4 22.8 14.8 22.5333L20.4 18.8C20.6667 18.5333 20.6667 18.1333 20.4 17.8667L14.8 14.1333C14.4 13.8667 14 14.1333 14 14.6667Z", 0.0f}}},  
    {32.0f, 32.0f, {{"M10 6H22C23.841 6 25.3333 7.49238 25.3333 9.33333V24.6667C25.3333 26.5076 23.841 28 22 28H10C8.15905 28 6.66667 26.5076 6.66667 24.6667V9.33333C6.66667 7.49238 8.15905 6 10 6Z", 2.6666701f}, {"M13.6 3.33333H18.4C19.2837 3.33333 20 4.04968 20 4.93333V7.06667C20 7.95032 19.2837 8.66667 18.4 8.66667H13.6C12.7163 8.66667 12 7.95032 12 7.06667V4.93333C12 4.04968 12.7163 3.33333 13.6 3.33333Z", 2.6666701f}, {"M16 13.3333V22M19.6 18.4L16 22L12.4 18.4", 2.6666701f}}},  
    {32.0f, 32.0f, {{"M5.33333 26.6667H10.9333L25.7333 11.8667C26.2219 11.3682 26.4956 10.698 26.4956 10C26.4956 9.30199 26.2219 8.63181 25.7333 8.13333L23.8667 6.26667C23.3682 5.77806 22.698 5.50438 22 5.50438C21.302 5.50438 20.6318 5.77806 20.1333 6.26667L5.33333 21.0667V26.6667Z", 2.6666701f}, {"M18 8.66667L23.3333 14", 2.6666701f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M5.33333 9.33333H26.6667M12.6667 9.33333V6.66667C12.6667 6.31304 12.8071 5.97391 13.0572 5.72386C13.3072 5.47381 13.6464 5.33333 14 5.33333H18C18.3536 5.33333 18.6928 5.47381 18.9428 5.72386C19.1929 5.97391 19.3333 6.31304 19.3333 6.66667V9.33333M8.66667 9.33333L9.86667 25.4667C9.89983 25.7967 10.0548 26.1025 10.3014 26.3244C10.5479 26.5463 10.8683 26.6683 11.2 26.6667H20.8C21.1317 26.6683 21.4521 26.5463 21.6986 26.3244C21.9452 26.1025 22.1002 25.7967 22.1333 25.4667L23.3333 9.33333M13.3333 14.6667V21.3333M18.6667 14.6667V21.3333", 2.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M16 7.33333V24.6667M7.33333 16H24.6667", 2.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {26.0f, 26.0f, {{"M18.9583 11.9167C18.9583 15.8057 15.8057 18.9583 11.9167 18.9583C8.02766 18.9583 4.875 15.8057 4.875 11.9167C4.875 8.02766 8.02766 4.875 11.9167 4.875C15.8057 4.875 18.9583 8.02766 18.9583 11.9167Z", 2.1666701f}, {"M17.3333 17.3333L21.6667 21.6667", 2.1666701f}, {nullptr, 0.0f}}},  
    {30.0f, 30.0f, {{"M15 19.375C15 22.1364 12.7614 24.375 10 24.375C7.23858 24.375 5 22.1364 5 19.375C5 16.6136 7.23858 14.375 10 14.375C12.7614 14.375 15 16.6136 15 19.375Z", 2.5f}, {"M13.625 15.75L24.375 5M20.625 8.75L23.75 11.875M17.5 11.875L20 14.375", 2.5f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M26.6667 13.3333V5.33333H18.6667M26.6667 5.33333L15.3333 16.6667M24 19.3333V24C24 24.7072 23.719 25.3855 23.219 25.8856C22.7189 26.3857 22.0406 26.6667 21.3333 26.6667H8C7.29276 26.6667 6.61448 26.3857 6.11438 25.8856C5.61428 25.3855 5.33333 24.7072 5.33333 24V10.6667C5.33333 9.95942 5.61428 9.28115 6.11438 8.78105C6.61448 8.28095 7.29276 8 8 8H12.6667", 2.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {172.0f, 48.0f, {{"M4 27C40 27 70 31 88 25C104 19 104 5 94 7C84 9 84 31 100 35C118 39 140 27 162 27", 3.0f}, {"M152 19L163 27L152 35", 3.0f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M5.33333 10C5.33333 8.52724 6.52724 7.33333 8 7.33333H12.8L15.4667 10H24C25.4728 10 26.6667 11.1939 26.6667 12.6667V22.6667C26.6667 24.1394 25.4728 25.3333 24 25.3333H8C6.52724 25.3333 5.33333 24.1394 5.33333 22.6667V10Z", 2.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M18 4.66667H10C8.52724 4.66667 7.33333 5.86057 7.33333 7.33333V24.6667C7.33333 26.1394 8.52724 27.3333 10 27.3333H22C23.4728 27.3333 24.6667 26.1394 24.6667 24.6667V11.3333L18 4.66667Z", 2.6666701f}, {"M18 4.66667V11.3333H24.6667", 2.6666701f}, {nullptr, 0.0f}}},  
    {32.0f, 32.0f, {{"M19.3333 8L11.3333 16L19.3333 24", 2.6666701f}, {nullptr, 0.0f}, {nullptr, 0.0f}}},  
};

inline constexpr int kCount = 16;

namespace detail {

inline void log_once(std::atomic<bool>& flag, const char* what) {
    if (flag.exchange(true)) return;
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_WARN, "EclipseBootstrap", "icon: %s", what);
#else
    std::fprintf(stderr, "EclipseBootstrap icon: %s\n", what);
#endif
}

struct SubPath {
    std::vector<ImVec2> points;
    bool closed = false;
};

struct FlatLayer {
    std::vector<SubPath> subpaths;
    float stroke = 0.0f;
};

inline std::vector<SubPath> parse_path(const char* text) {
    std::vector<SubPath> out;
    if (!text) return out;
    const char* p = text;
    ImVec2 cur{0.0f, 0.0f};
    char cmd = 0;
    bool failed = false;
    auto skip = [&]() {
        while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\n') ++p;
    };
    auto number = [&](float& v) {
        skip();
        char* end = nullptr;
        v = std::strtof(p, &end);
        if (end == p || !std::isfinite(v)) {
            failed = true;
            return false;
        }
        p = end;
        return true;
    };
    auto point = [&](ImVec2& pt) {
        return number(pt.x) && number(pt.y);
    };
    while (*p) {
        skip();
        if (!*p) break;
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) {
            cmd = *p++;
            if (cmd == 'Z' || cmd == 'z') {
                if (!out.empty()) {
                    out.back().closed = true;
                    if (!out.back().points.empty()) cur = out.back().points.front();
                }
                continue;
            }
        }
        if (cmd == 'M') {
            if (!point(cur)) break;
            out.push_back(SubPath{{cur}, false});
            cmd = 'L';
        } else if (cmd == 'L') {
            if (!point(cur)) break;
            if (out.empty()) out.push_back(SubPath{{cur}, false});
            else out.back().points.push_back(cur);
        } else if (cmd == 'H') {
            if (!number(cur.x)) break;
            if (!out.empty()) out.back().points.push_back(cur);
        } else if (cmd == 'V') {
            if (!number(cur.y)) break;
            if (!out.empty()) out.back().points.push_back(cur);
        } else if (cmd == 'C') {
            ImVec2 c1, c2, end;
            if (!point(c1) || !point(c2) || !point(end)) break;
            if (out.empty()) out.push_back(SubPath{{cur}, false});
            constexpr int kSteps = 24;
            for (int i = 1; i <= kSteps; ++i) {
                float t = float(i) / float(kSteps);
                float s = 1.0f - t;
                float a = s * s * s;
                float b = 3.0f * s * s * t;
                float c = 3.0f * s * t * t;
                float d = t * t * t;
                out.back().points.push_back(
                    {a * cur.x + b * c1.x + c * c2.x + d * end.x,
                     a * cur.y + b * c1.y + c * c2.y + d * end.y});
            }
            cur = end;
        } else {
            break;
        }
        if (!out.empty() && out.back().points.size() > 8192) break;
    }
    if (failed) {
        static std::atomic<bool> logged{false};
        log_once(logged, "unparseable SVG path coordinate; icon truncated");
    }
    return out;
}

inline std::shared_ptr<const std::vector<FlatLayer>> flat_icon(int icon) {
    static std::mutex mutex;
    static std::map<int, std::shared_ptr<const std::vector<FlatLayer>>> cache;
    if (icon < 0 || icon >= kCount) {
        static std::atomic<bool> logged{false};
        log_once(logged, "flat_icon index out of range");
        static const auto empty =
            std::make_shared<const std::vector<FlatLayer>>();
        return empty;
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = cache.find(icon);
        if (it != cache.end()) return it->second;
    }
    auto layers = std::make_shared<std::vector<FlatLayer>>();
    for (const Layer& layer : kIcons[icon].layers) {
        if (!layer.path) continue;
        layers->push_back(FlatLayer{parse_path(layer.path), layer.stroke});
    }
    std::lock_guard<std::mutex> lock(mutex);
    return cache.emplace(icon, std::move(layers)).first->second;
}

inline float segment_distance2(ImVec2 p, ImVec2 a, ImVec2 b) {
    ImVec2 ab{b.x - a.x, b.y - a.y};
    float len2 = ab.x * ab.x + ab.y * ab.y;
    float t = len2 > 0.0f
                  ? std::clamp(((p.x - a.x) * ab.x + (p.y - a.y) * ab.y) / len2, 0.0f, 1.0f)
                  : 0.0f;
    float dx = p.x - (a.x + ab.x * t);
    float dy = p.y - (a.y + ab.y * t);
    return dx * dx + dy * dy;
}

struct Span {
    int16_t x;
    int16_t y;
    int16_t len;
    uint8_t alpha;
};

struct Raster {
    int width = 0;
    int height = 0;
    std::vector<Span> spans;
};

inline std::shared_ptr<const Raster> raster_icon(int icon, int content_w,
                                                  int content_h, int glow_px) {
    if (icon < 0 || icon >= kCount || content_w < 1 || content_h < 1 ||
        content_w > 512 || content_h > 512 || glow_px < 0 || glow_px > 64) {
        static std::atomic<bool> logged{false};
        log_once(logged, "raster_icon size out of range; icon skipped");
        static const auto empty = std::make_shared<const Raster>();
        return empty;
    }
    int width_px = content_w + glow_px * 2;
    int height_px = content_h + glow_px * 2;
    static std::mutex mutex;
    static std::map<uint64_t, std::shared_ptr<const Raster>> cache;
    uint64_t key = (uint64_t(uint32_t(icon)) << 48) |
                   (uint64_t(uint32_t(width_px)) << 32) |
                   (uint64_t(uint32_t(height_px)) << 16) | uint64_t(uint32_t(glow_px));
    {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    const Def& def = kIcons[icon];
    if (!(def.view_w > 0.0f) || !(def.view_h > 0.0f) ||
        !std::isfinite(def.view_w) || !std::isfinite(def.view_h)) {
        static const auto empty = std::make_shared<const Raster>();
        return empty;
    }
    std::shared_ptr<const std::vector<FlatLayer>> layers_ptr = flat_icon(icon);
    const std::vector<FlatLayer>& layers = *layers_ptr;
    float glow = float(glow_px) * def.view_w / float(std::max(1, content_w));
    constexpr int kSamples = 4;
    int sub_w = width_px * kSamples;
    int sub_h = height_px * kSamples;
    std::vector<uint8_t> mask(size_t(sub_w) * size_t(sub_h), 0);
    auto to_sub_x = [&](float vx) {
        return (vx * float(content_w) / def.view_w + float(glow_px)) * float(kSamples);
    };
    auto to_sub_y = [&](float vy) {
        return (vy * float(content_h) / def.view_h + float(glow_px)) * float(kSamples);
    };
    auto mark_near_segment = [&](ImVec2 a, ImVec2 b, float radius) {
        float rx = radius * float(content_w) / def.view_w * float(kSamples);
        float ry = radius * float(content_h) / def.view_h * float(kSamples);
        ImVec2 sa{to_sub_x(a.x), to_sub_y(a.y)};
        ImVec2 sb{to_sub_x(b.x), to_sub_y(b.y)};
        auto clamp_sub = [](float v, int hi) {
            return std::isfinite(v)
                       ? int(std::clamp(v, 0.0f, float(hi))) : 0;
        };
        int x0 = clamp_sub(std::floor(std::min(sa.x, sb.x) - rx), sub_w - 1);
        int x1 = clamp_sub(std::ceil(std::max(sa.x, sb.x) + rx), sub_w - 1);
        int y0 = clamp_sub(std::floor(std::min(sa.y, sb.y) - ry), sub_h - 1);
        int y1 = clamp_sub(std::ceil(std::max(sa.y, sb.y) + ry), sub_h - 1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                ImVec2 p{(float(x - glow_px * kSamples) + 0.5f) * def.view_w /
                             float(content_w * kSamples),
                         (float(y - glow_px * kSamples) + 0.5f) * def.view_h /
                             float(content_h * kSamples)};
                if (segment_distance2(p, a, b) <= radius * radius)
                    mask[size_t(y) * size_t(sub_w) + size_t(x)] = 1;
            }
        }
    };
    for (const FlatLayer& layer : layers) {
        if (layer.stroke > 0.0f || glow > 0.0f) {
            float radius = layer.stroke * 0.5f + glow;
            for (const SubPath& sub : layer.subpaths) {
                const std::vector<ImVec2>& pts = sub.points;
                if (pts.empty()) continue;
                size_t n = pts.size();
                size_t edges = sub.closed || layer.stroke == 0.0f ? n : n - 1;
                for (size_t i = 0; i < edges; ++i)
                    mark_near_segment(pts[i], pts[(i + 1) % n], radius);
            }
        }
        if (layer.stroke == 0.0f) {
            for (int y = 0; y < sub_h; ++y) {
                float vy = (float(y - glow_px * kSamples) + 0.5f) * def.view_h /
                           float(content_h * kSamples);
                std::vector<float> crossings;
                for (const SubPath& sub : layer.subpaths) {
                    const std::vector<ImVec2>& pts = sub.points;
                    if (pts.size() < 3) continue;
                    for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
                        ImVec2 a = pts[i];
                        ImVec2 b = pts[j];
                        if ((a.y > vy) != (b.y > vy))
                            crossings.push_back((b.x - a.x) * (vy - a.y) / (b.y - a.y) + a.x);
                    }
                }
                std::sort(crossings.begin(), crossings.end());
                for (size_t c = 0; c + 1 < crossings.size(); c += 2) {
                    float cx0 = to_sub_x(crossings[c]) - 0.5f;
                    float cx1 = to_sub_x(crossings[c + 1]) - 0.5f;
                    int x0 = std::isfinite(cx0)
                                 ? int(std::clamp(std::ceil(cx0), 0.0f,
                                                  float(sub_w - 1)))
                                 : 0;
                    int x1 = std::isfinite(cx1)
                                 ? int(std::clamp(std::floor(cx1), 0.0f,
                                                  float(sub_w - 1)))
                                 : -1;
                    for (int x = x0; x <= x1; ++x)
                        mask[size_t(y) * size_t(sub_w) + size_t(x)] = 1;
                }
            }
        }
    }
    Raster raster;
    raster.width = width_px;
    raster.height = height_px;
    for (int y = 0; y < height_px; ++y) {
        int run_x = -1;
        int run_alpha = -1;
        auto flush = [&](int end_x) {
            if (run_x >= 0 && run_alpha > 0)
                raster.spans.push_back(Span{int16_t(run_x), int16_t(y),
                                            int16_t(end_x - run_x), uint8_t(run_alpha)});
            run_x = -1;
            run_alpha = -1;
        };
        for (int x = 0; x < width_px; ++x) {
            int hits = 0;
            for (int sy = 0; sy < kSamples; ++sy)
                for (int sx = 0; sx < kSamples; ++sx)
                    hits += mask[size_t(y * kSamples + sy) * size_t(sub_w) +
                                 size_t(x * kSamples + sx)];
            int alpha = hits * 255 / (kSamples * kSamples);
            if (alpha != run_alpha) {
                flush(x);
                if (alpha > 0) {
                    run_x = x;
                    run_alpha = alpha;
                }
            }
        }
        flush(width_px);
    }
    auto shared = std::make_shared<const Raster>(std::move(raster));
    std::lock_guard<std::mutex> lock(mutex);
    if (cache.size() > 128) cache.clear();
    return cache.emplace(key, std::move(shared)).first->second;
}

}

inline void draw(ImDrawList* dl, int icon, ImVec2 center, float size, ImU32 col,
                 float glow_px = 0.0f) {
    if (!dl || icon < 0 || icon >= kCount || !std::isfinite(size) ||
        !std::isfinite(center.x) || !std::isfinite(center.y) ||
        !std::isfinite(glow_px) || size <= 0.0f) {
        static std::atomic<bool> logged{false};
        if (dl && icon >= 0 && icon < kCount)
            detail::log_once(logged, "draw called with non-finite geometry");
        return;
    }
    size = std::min(size, 512.0f);
    glow_px = std::clamp(glow_px, 0.0f, 64.0f);
    const Def& def = kIcons[icon];
    float height = size * def.view_h / def.view_w;
    if (!std::isfinite(height) || height <= 0.0f) return;
    int width_px = std::clamp(int(std::round(size)), 1, 512);
    int height_px = std::clamp(int(std::round(height)), 1, 512);
    int glow = std::clamp(int(std::round(glow_px)), 0, 64);
    std::shared_ptr<const detail::Raster> raster_ptr =
        detail::raster_icon(icon, width_px, height_px, glow);
    const detail::Raster& raster = *raster_ptr;
    ImVec2 origin{center.x - float(raster.width) * 0.5f,
                  center.y - float(raster.height) * 0.5f};
    uint32_t base_alpha = (col >> 24) & 0xffu;
    for (const detail::Span& span : raster.spans) {
        uint32_t alpha = base_alpha * uint32_t(span.alpha) / 255u;
        if (alpha == 0) continue;
        ImU32 c = (col & 0x00ffffffu) | (alpha << 24);
        dl->add_rect_filled({origin.x + float(span.x), origin.y + float(span.y)},
                            {origin.x + float(span.x + span.len),
                             origin.y + float(span.y) + 1.0f},
                            c);
    }
}

}
