#pragma once

#include "editor_render.h"

#include <array>
#include <cstdint>
#include <vector>

namespace ui::glass {

struct GlassRect {
    float min_x = 0.0f;
    float min_y = 0.0f;
    float max_x = 0.0f;
    float max_y = 0.0f;
    float corner_radius = 0.0f;
};

void begin_frame();
void record(ImVec2 min, ImVec2 max, float corner_radius);
std::vector<GlassRect> rects();
std::vector<std::array<float, 5>> flat_rects();

void set_backdrop_active(bool active);
bool backdrop_active();
ImU32 panel_color(ImU32 color);

float tabs_strip_size(bool landscape, float panel_width, float panel_height, float unit);

void blur_background(uint8_t* rgba, int width, int height, float radius_px);

}
