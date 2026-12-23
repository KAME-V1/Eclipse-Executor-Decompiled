#include "drawing_runtime.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace r744::drawing {
namespace {

constexpr float kPi = 3.14159265358979323846f;

bool finite(float v) { return std::isfinite(v); }
bool finite(ImVec2 v) { return finite(v.x) && finite(v.y); }

float clamp01(float v) {
    if (!finite(v)) return 0.0f;
    return std::clamp(v, 0.0f, 1.0f);
}

ImU32 pack(Color color, float transparency) {
    auto channel = [](float v) {
        return int(std::round(clamp01(v) * 255.0f));
    };
    float alpha = clamp01(color.a) * clamp01(transparency);
    return IM_COL32(channel(color.r), channel(color.g), channel(color.b),
                    int(std::round(alpha * 255.0f)));
}

void emit_triangle(ImDrawList& dl, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col) {
    if (!finite(a) || !finite(b) || !finite(c)) return;
    if (dl.vtx_buffer.size() > 0xfffffff0u ||
        dl.idx_buffer.size() > 0xfffffff0u)
        return;
    ImVec4 clip = dl.current_clip();
    bool merge = false;
    if (!dl.cmd_buffer.empty()) {
        const ImDrawCmd& last = dl.cmd_buffer.back();
        merge = last.texture_id == dl.texture_id &&
                last.clip_rect.x == clip.x && last.clip_rect.y == clip.y &&
                last.clip_rect.z == clip.z && last.clip_rect.w == clip.w &&
                last.idx_offset + last.elem_count == dl.idx_buffer.size();
    }
    if (!merge) {
        ImDrawCmd cmd;
        cmd.clip_rect = clip;
        cmd.texture_id = dl.texture_id;
        cmd.idx_offset = uint32_t(dl.idx_buffer.size());
        dl.cmd_buffer.push_back(cmd);
    }
    uint32_t base = uint32_t(dl.vtx_buffer.size());
    ImVec2 uv = ImFontAtlas::white_uv();
    dl.vtx_buffer.push_back({a, uv, col});
    dl.vtx_buffer.push_back({b, uv, col});
    dl.vtx_buffer.push_back({c, uv, col});
    dl.idx_buffer.insert(dl.idx_buffer.end(), {base, base + 1, base + 2});
    dl.cmd_buffer.back().elem_count += 3;
}

void filled_convex(ImDrawList& dl, const ImVec2* points, std::size_t count,
                   ImU32 col) {
    if (count < 3) return;
    for (std::size_t i = 1; i + 1 < count; ++i)
        emit_triangle(dl, points[0], points[i], points[i + 1], col);
}

void outline_closed(ImDrawList& dl, const ImVec2* points, std::size_t count,
                    ImU32 col, float thickness) {
    if (count < 2) return;
    for (std::size_t i = 0; i < count; ++i) {
        ImVec2 a = points[i];
        ImVec2 b = points[(i + 1) % count];
        dl.add_line(a, b, col, thickness);
        if (thickness > 1.0f)
            dl.add_circle_filled(a, thickness * 0.5f, col);
    }
}

std::vector<ImVec2> ngon(ImVec2 center, float radius, int sides) {
    std::vector<ImVec2> points;
    points.reserve(std::size_t(sides));
    for (int i = 0; i < sides; ++i) {
        float angle = float(i) / float(sides) * 2.0f * kPi - kPi * 0.5f;
        points.push_back({center.x + std::cos(angle) * radius,
                          center.y + std::sin(angle) * radius});
    }
    return points;
}

int circle_segments(float radius, int num_sides) {
    if (num_sides >= 3) return std::min(num_sides, 512);
    if (!finite(radius) || radius >= 256.0f) return 128;
    if (radius <= 24.0f) return 12;
    int segments = int(std::ceil(radius * 0.5f));
    return std::clamp(segments, 12, 128);
}

float text_scale(float size) {
    if (!finite(size) || size <= 0.0f) size = 13.0f;
    size = std::min(size, 512.0f);
    return size / 18.0f;
}

}

std::optional<Kind> kind_from_name(std::string_view name) {
    if (name == "Line") return Kind::Line;
    if (name == "Square") return Kind::Square;
    if (name == "Circle") return Kind::Circle;
    if (name == "Triangle") return Kind::Triangle;
    if (name == "Text") return Kind::Text;
    if (name == "Image") return Kind::Image;
    if (name == "Quad") return Kind::Quad;
    return std::nullopt;
}

const char* kind_name(Kind kind) {
    switch (kind) {
        case Kind::Line: return "Line";
        case Kind::Square: return "Square";
        case Kind::Circle: return "Circle";
        case Kind::Triangle: return "Triangle";
        case Kind::Text: return "Text";
        case Kind::Image: return "Image";
        case Kind::Quad: return "Quad";
    }
    return "Line";
}

const char* font_name(int font) {
    switch (font) {
        case 0: return "UI";
        case 1: return "System";
        case 2: return "Plex";
        case 3: return "Monospace";
        default: return "UI";
    }
}

ImVec2 measure_text(int font, float size, std::string_view text) {
    (void)font;
    float scale = text_scale(size);
    if (text.size() > 65536) text = text.substr(0, 65536);
    float widest = 0.0f;
    float width = 0.0f;
    int lines = 1;
    for (char c : text) {
        if (c == '\n') {
            widest = std::max(widest, width);
            width = 0.0f;
            ++lines;
        } else if (c == '\t') {
            width += 36.0f * scale;
        } else if (c != '\r') {
            width += 9.0f * scale;
        }
    }
    widest = std::max(widest, width);
    if (text.empty()) return {0.0f, 18.0f * scale};
    return {widest, float(lines) * 18.0f * scale};
}

ViewTransform ViewTransform::letterbox(ImVec2 viewport, ImVec2 display) {
    ViewTransform transform;
    if (!finite(viewport) || !finite(display) || viewport.x <= 0.0f ||
        viewport.y <= 0.0f || display.x <= 0.0f || display.y <= 0.0f)
        return transform;
    transform.scale =
        std::min(display.x / viewport.x, display.y / viewport.y);
    if (!finite(transform.scale) || transform.scale <= 0.0f)
        return ViewTransform{};
    transform.scale = std::min(transform.scale, 1024.0f);
    transform.offset = {(display.x - viewport.x * transform.scale) * 0.5f,
                        (display.y - viewport.y * transform.scale) * 0.5f};
    return transform;
}

void draw_object(ImDrawList& dl, const Object& object,
                 const ViewTransform& transform,
                 const ImageResolver& images) {
    if (!object.alive || !object.visible) return;
    if (!finite(transform.scale) || transform.scale <= 0.0f) return;

    ImU32 col = pack(object.color, object.transparency);
    if ((col >> 24) == 0 && object.kind != Kind::Image) return;
    float thickness =
        std::max(0.0f, transform.length(finite(object.thickness)
                                            ? object.thickness
                                            : 1.0f));
    if (!finite(thickness)) thickness = 0.0f;
    thickness = std::min(thickness, 4096.0f);

    switch (object.kind) {
        case Kind::Line: {
            if (!finite(object.from) || !finite(object.to)) return;
            if (thickness <= 0.0f) return;
            dl.add_line(transform.point(object.from),
                        transform.point(object.to), col, thickness);
            return;
        }
        case Kind::Square: {
            if (!finite(object.position) || !finite(object.size)) return;
            ImVec2 min = transform.point(object.position);
            ImVec2 max = transform.point(object.position + object.size);
            if (max.x < min.x) std::swap(min.x, max.x);
            if (max.y < min.y) std::swap(min.y, max.y);
            float rounding = std::max(0.0f, transform.length(
                                               finite(object.rounding)
                                                   ? object.rounding
                                                   : 0.0f));
            if (!finite(rounding)) rounding = 0.0f;
            rounding = std::min(rounding, 8192.0f);
            if (object.filled) {
                dl.add_rect_filled(min, max, col, rounding);
            } else if (thickness > 0.0f) {
                dl.add_rect(min, max, col, rounding, thickness);
            }
            return;
        }
        case Kind::Circle: {
            if (!finite(object.position) || !finite(object.radius) ||
                object.radius <= 0.0f)
                return;
            ImVec2 center = transform.point(object.position);
            float radius = transform.length(object.radius);
            if (!finite(center) || !finite(radius) || radius <= 0.0f)
                return;
            radius = std::min(radius, 65536.0f);
            int sides = circle_segments(radius, object.num_sides);
            std::vector<ImVec2> points = ngon(center, radius, sides);
            if (object.filled) {
                filled_convex(dl, points.data(), points.size(), col);
            } else if (thickness > 0.0f) {
                outline_closed(dl, points.data(), points.size(), col,
                               thickness);
            }
            return;
        }
        case Kind::Triangle: {
            ImVec2 points[3] = {transform.point(object.point_a),
                                transform.point(object.point_b),
                                transform.point(object.point_c)};
            if (!finite(points[0]) || !finite(points[1]) ||
                !finite(points[2]))
                return;
            if (object.filled) {
                filled_convex(dl, points, 3, col);
            } else if (thickness > 0.0f) {
                outline_closed(dl, points, 3, col, thickness);
            }
            return;
        }
        case Kind::Quad: {
            ImVec2 points[4] = {transform.point(object.point_a),
                                transform.point(object.point_b),
                                transform.point(object.point_c),
                                transform.point(object.point_d)};
            for (ImVec2 p : points)
                if (!finite(p)) return;
            if (object.filled) {
                filled_convex(dl, points, 4, col);
            } else if (thickness > 0.0f) {
                outline_closed(dl, points, 4, col, thickness);
            }
            return;
        }
        case Kind::Text: {
            if (object.text.empty() || !finite(object.position)) return;
            float scale = text_scale(object.text_size) * transform.scale;
            if (!finite(scale) || scale <= 0.0f) return;
            scale = std::min(scale, 1024.0f);
            ImVec2 pos = transform.point(object.position);
            if (object.center) {
                ImVec2 measured = measure_text(object.font, object.text_size,
                                               object.text);
                pos.x -= measured.x * transform.scale * 0.5f;
            }
            if (object.outline) {
                ImU32 outline_col =
                    pack(object.outline_color, object.transparency);
                float step = std::max(1.0f, transform.scale);
                const ImVec2 offsets[4] = {{-step, 0.0f},
                                           {step, 0.0f},
                                           {0.0f, -step},
                                           {0.0f, step}};
                for (ImVec2 offset : offsets)
                    dl.add_text(pos + offset, outline_col, object.text, scale);
            }
            dl.add_text(pos, col, object.text, scale);
            return;
        }
        case Kind::Image: {
            if (!finite(object.position) || !finite(object.size)) return;
            ImVec2 min = transform.point(object.position);
            ImVec2 max = transform.point(object.position + object.size);
            if (max.x < min.x) std::swap(min.x, max.x);
            if (max.y < min.y) std::swap(min.y, max.y);
            if (max.x <= min.x || max.y <= min.y) return;

            std::optional<ResolvedImage> resolved;
            if (images) resolved = images(object);
            if (!resolved && object.texture_id != 0) {
                resolved = ResolvedImage{object.texture_id, object.uv_min,
                                         object.uv_max};
            }
            if (!resolved || resolved->texture_id == 0) {
                if (thickness > 0.0f)
                    dl.add_rect(min, max, col, 0.0f,
                                std::max(1.0f, thickness));
                return;
            }
            ImTextureID previous = dl.texture_id;
            dl.texture_id = resolved->texture_id;
            dl.add_image_quad(min, max, resolved->uv_min, resolved->uv_max,
                              col);
            dl.texture_id = previous;
            return;
        }
    }
}

bool set_property(Object& object, std::string_view name,
                  const PropertyValue& value) {
    auto as_bool = [&](bool& out) {
        if (const bool* v = std::get_if<bool>(&value)) {
            out = *v;
            return true;
        }
        return false;
    };
    auto as_number = [&](float& out) {
        if (const double* v = std::get_if<double>(&value)) {
            if (!std::isfinite(*v)) return false;
            float converted = float(*v);
            if (!std::isfinite(converted)) return false;
            out = converted;
            return true;
        }
        return false;
    };
    auto as_vec2 = [&](ImVec2& out) {
        if (const ImVec2* v = std::get_if<ImVec2>(&value)) {
            if (!finite(*v)) return false;
            out = *v;
            return true;
        }
        return false;
    };
    auto as_color = [&](Color& out) {
        if (const Color* v = std::get_if<Color>(&value)) {
            if (!finite(v->r) || !finite(v->g) || !finite(v->b) ||
                !finite(v->a))
                return false;
            out = *v;
            return true;
        }
        return false;
    };
    auto as_string = [&](std::string& out, std::size_t max_size) {
        if (const std::string* v = std::get_if<std::string>(&value)) {
            if (v->size() > max_size) return false;
            out = *v;
            return true;
        }
        return false;
    };

    if (name == "Visible") return as_bool(object.visible);
    if (name == "Transparency") return as_number(object.transparency);
    if (name == "ZIndex") return as_number(object.zindex);
    if (name == "Color") return as_color(object.color);
    if (name == "Thickness") return as_number(object.thickness);
    if (name == "Filled") return as_bool(object.filled);
    if (name == "Rounding") return as_number(object.rounding);
    if (name == "From") return as_vec2(object.from);
    if (name == "To") return as_vec2(object.to);
    if (name == "Position") return as_vec2(object.position);
    if (name == "Radius") return as_number(object.radius);
    if (name == "PointA") return as_vec2(object.point_a);
    if (name == "PointB") return as_vec2(object.point_b);
    if (name == "PointC") return as_vec2(object.point_c);
    if (name == "PointD") return as_vec2(object.point_d);
    if (name == "Text") return as_string(object.text, 65536);
    if (name == "Center") return as_bool(object.center);
    if (name == "Outline") return as_bool(object.outline);
    if (name == "OutlineColor") return as_color(object.outline_color);
    if (name == "Data") return as_string(object.data, 16u << 20);
    if (name == "Size") {
        if (object.kind == Kind::Text) return as_number(object.text_size);
        return as_vec2(object.size);
    }
    if (name == "NumSides") {
        float sides = 0.0f;
        if (!as_number(sides)) return false;
        if (sides < 0.0f || sides > 512.0f ||
            std::floor(sides) != sides)
            return false;
        object.num_sides = int(sides);
        return true;
    }
    if (name == "Font") {
        float font = 0.0f;
        if (!as_number(font)) return false;
        if (font < 0.0f || font >= float(kFontCount) ||
            std::floor(font) != font)
            return false;
        object.font = int(font);
        return true;
    }
    return false;
}

std::optional<PropertyValue> get_property(const Object& object,
                                          std::string_view name) {
    if (name == "ClassName") return PropertyValue{std::string(kind_name(object.kind))};
    if (name == "Visible") return PropertyValue{object.visible};
    if (name == "Transparency") return PropertyValue{double(object.transparency)};
    if (name == "ZIndex") return PropertyValue{double(object.zindex)};
    if (name == "Color") return PropertyValue{object.color};
    if (name == "Thickness") return PropertyValue{double(object.thickness)};
    if (name == "Filled") return PropertyValue{object.filled};
    if (name == "Rounding") return PropertyValue{double(object.rounding)};
    if (name == "From") return PropertyValue{object.from};
    if (name == "To") return PropertyValue{object.to};
    if (name == "Position") return PropertyValue{object.position};
    if (name == "Radius") return PropertyValue{double(object.radius)};
    if (name == "NumSides") return PropertyValue{double(object.num_sides)};
    if (name == "PointA") return PropertyValue{object.point_a};
    if (name == "PointB") return PropertyValue{object.point_b};
    if (name == "PointC") return PropertyValue{object.point_c};
    if (name == "PointD") return PropertyValue{object.point_d};
    if (name == "Text") return PropertyValue{object.text};
    if (name == "Font") return PropertyValue{double(object.font)};
    if (name == "Center") return PropertyValue{object.center};
    if (name == "Outline") return PropertyValue{object.outline};
    if (name == "OutlineColor") return PropertyValue{object.outline_color};
    if (name == "Data") return PropertyValue{object.data};
    if (name == "Size") {
        if (object.kind == Kind::Text)
            return PropertyValue{double(object.text_size)};
        return PropertyValue{object.size};
    }
    if (name == "TextBounds" && object.kind == Kind::Text) {
        return PropertyValue{
            measure_text(object.font, object.text_size, object.text)};
    }
    return std::nullopt;
}

std::vector<std::string_view> property_names(Kind kind) {
    std::vector<std::string_view> names = {
        "ClassName", "Visible", "Transparency", "ZIndex", "Color"};
    switch (kind) {
        case Kind::Line:
            names.insert(names.end(), {"Thickness", "From", "To"});
            break;
        case Kind::Square:
            names.insert(names.end(),
                         {"Thickness", "Filled", "Position", "Size", "Rounding"});
            break;
        case Kind::Circle:
            names.insert(names.end(), {"Thickness", "Filled", "Position",
                                       "Radius", "NumSides"});
            break;
        case Kind::Triangle:
            names.insert(names.end(),
                         {"Thickness", "Filled", "PointA", "PointB", "PointC"});
            break;
        case Kind::Quad:
            names.insert(names.end(), {"Thickness", "Filled", "PointA",
                                       "PointB", "PointC", "PointD"});
            break;
        case Kind::Text:
            names.insert(names.end(),
                         {"Text", "Size", "Font", "Position", "Center",
                          "Outline", "OutlineColor", "TextBounds"});
            break;
        case Kind::Image:
            names.insert(names.end(),
                         {"Data", "Position", "Size", "Rounding"});
            break;
    }
    return names;
}

struct Registry::Impl {
    mutable std::mutex mutex;
    std::unordered_map<uint64_t, std::shared_ptr<Object>> objects;
    uint64_t next_id = 1;
};

Registry::Registry() : impl_(std::make_shared<Impl>()) {}
Registry::~Registry() = default;

std::shared_ptr<Object> Registry::create(Kind kind, uint64_t owner) {
    auto object = std::make_shared<Object>();
    object->kind = kind;
    object->owner = owner;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->objects.size() >= 65536) return nullptr;
    do {
        object->id = impl_->next_id++;
        if (!impl_->next_id) impl_->next_id = 1;
    } while (!object->id || impl_->objects.count(object->id));
    impl_->objects.emplace(object->id, object);
    return object;
}

std::shared_ptr<Object> Registry::create(std::string_view class_name,
                                         uint64_t owner) {
    std::optional<Kind> kind = kind_from_name(class_name);
    if (!kind) return nullptr;
    return create(*kind, owner);
}

std::shared_ptr<Object> Registry::find(uint64_t id) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->objects.find(id);
    return it == impl_->objects.end() ? nullptr : it->second;
}

bool Registry::exists(uint64_t id) const { return find(id) != nullptr; }

bool Registry::remove(uint64_t id) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto it = impl_->objects.find(id);
    if (it == impl_->objects.end()) return false;
    it->second->alive = false;
    it->second->visible = false;
    impl_->objects.erase(it);
    return true;
}

void Registry::clear(uint64_t owner) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::erase_if(impl_->objects, [&](const auto& entry) {
        if (entry.second->owner != owner) return false;
        entry.second->alive = false;
        entry.second->visible = false;
        return true;
    });
}

void Registry::clear_all() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (auto& entry : impl_->objects) {
        entry.second->alive = false;
        entry.second->visible = false;
    }
    impl_->objects.clear();
}

std::size_t Registry::size() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->objects.size();
}

bool Registry::set_property(uint64_t id, std::string_view name,
                            const PropertyValue& value) {
    std::shared_ptr<Object> object = find(id);
    if (!object) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return drawing::set_property(*object, name, value);
}

std::optional<PropertyValue> Registry::get_property(
    uint64_t id, std::string_view name) const {
    std::shared_ptr<Object> object = find(id);
    if (!object) return std::nullopt;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return drawing::get_property(*object, name);
}

std::vector<Object> Registry::snapshot() const {
    std::vector<Object> frame;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        frame.reserve(impl_->objects.size());
        for (const auto& entry : impl_->objects) {
            const Object& object = *entry.second;
            if (object.alive && object.visible) frame.push_back(object);
        }
    }
    std::sort(frame.begin(), frame.end(),
              [](const Object& a, const Object& b) {
                  float za = finite(a.zindex) ? a.zindex : 0.0f;
                  float zb = finite(b.zindex) ? b.zindex : 0.0f;
                  if (za != zb) return za < zb;
                  return a.id < b.id;
              });
    return frame;
}

void Registry::render(ImDrawList& draw_list,
                      const ViewTransform& transform,
                      const ImageResolver& images) const {
    for (const Object& object : snapshot())
        draw_object(draw_list, object, transform, images);
}

Registry& registry() {
    static Registry instance;
    return instance;
}

namespace {
std::mutex& viewport_mutex() {
    static std::mutex mutex;
    return mutex;
}
ImVec2& viewport_value() {
    static ImVec2 value{0.0f, 0.0f};
    return value;
}
}

void set_viewport(float width, float height) {
    if (!finite(width) || !finite(height) || width <= 0.0f || height <= 0.0f)
        return;
    width = std::min(width, 65536.0f);
    height = std::min(height, 65536.0f);
    std::lock_guard<std::mutex> lock(viewport_mutex());
    viewport_value() = {width, height};
}

ImVec2 viewport() {
    std::lock_guard<std::mutex> lock(viewport_mutex());
    return viewport_value();
}

void render_drawing(ImDrawList& draw_list, ImVec2 display_size,
                    const ImageResolver& images) {
    ViewTransform transform =
        ViewTransform::letterbox(viewport(), display_size);
    draw_list.push_clip_rect({0.0f, 0.0f}, display_size);
    registry().render(draw_list, transform, images);
    draw_list.pop_clip_rect();
}

}
