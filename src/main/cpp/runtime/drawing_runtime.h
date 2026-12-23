#pragma once

#include "editor_render.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace r744::drawing {

enum class Kind : int {
    Line = 0,
    Square,
    Circle,
    Triangle,
    Text,
    Image,
    Quad,
};

std::optional<Kind> kind_from_name(std::string_view name);
const char* kind_name(Kind kind);

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

struct Object {
    uint64_t id = 0;
    uint64_t owner = 0;
    Kind kind = Kind::Line;
    bool visible = false;
    bool alive = true;
    float zindex = 0.0f;
    float transparency = 1.0f;
    Color color{};
    float thickness = 1.0f;
    bool filled = false;
    float rounding = 0.0f;

    ImVec2 from{0.0f, 0.0f};
    ImVec2 to{0.0f, 0.0f};
    ImVec2 position{0.0f, 0.0f};
    ImVec2 size{0.0f, 0.0f};
    ImVec2 point_a{0.0f, 0.0f};
    ImVec2 point_b{0.0f, 0.0f};
    ImVec2 point_c{0.0f, 0.0f};
    ImVec2 point_d{0.0f, 0.0f};

    float radius = 0.0f;
    int num_sides = 0;

    std::string text;
    float text_size = 13.0f;
    int font = 0;
    bool center = false;
    bool outline = false;
    Color outline_color{0.0f, 0.0f, 0.0f, 1.0f};

    std::string data;
    ImTextureID texture_id = 0;
    ImVec2 uv_min{0.0f, 0.0f};
    ImVec2 uv_max{1.0f, 1.0f};
};

using PropertyValue =
    std::variant<std::monostate, bool, double, std::string, ImVec2, Color>;

bool set_property(Object& object, std::string_view name,
                  const PropertyValue& value);
std::optional<PropertyValue> get_property(const Object& object,
                                          std::string_view name);
std::vector<std::string_view> property_names(Kind kind);

struct ViewTransform {
    float scale = 1.0f;
    ImVec2 offset{0.0f, 0.0f};

    ImVec2 point(ImVec2 p) const {
        return {offset.x + p.x * scale, offset.y + p.y * scale};
    }
    float length(float v) const { return v * scale; }

    static ViewTransform letterbox(ImVec2 viewport, ImVec2 display);
};

struct ResolvedImage {
    ImTextureID texture_id = 0;
    ImVec2 uv_min{0.0f, 0.0f};
    ImVec2 uv_max{1.0f, 1.0f};
};

using ImageResolver =
    std::function<std::optional<ResolvedImage>(const Object& object)>;

ImVec2 measure_text(int font, float size, std::string_view text);
const char* font_name(int font);
constexpr int kFontCount = 4;

void draw_object(ImDrawList& draw_list, const Object& object,
                 const ViewTransform& transform,
                 const ImageResolver& images = {});

class Registry {
public:
    Registry();
    ~Registry();

    std::shared_ptr<Object> create(Kind kind, uint64_t owner = 0);
    std::shared_ptr<Object> create(std::string_view class_name,
                                   uint64_t owner = 0);
    std::shared_ptr<Object> find(uint64_t id) const;
    bool exists(uint64_t id) const;
    bool remove(uint64_t id);
    void clear(uint64_t owner);
    void clear_all();
    std::size_t size() const;

    bool set_property(uint64_t id, std::string_view name,
                      const PropertyValue& value);
    std::optional<PropertyValue> get_property(uint64_t id,
                                              std::string_view name) const;

    std::vector<Object> snapshot() const;
    void render(ImDrawList& draw_list, const ViewTransform& transform,
                const ImageResolver& images = {}) const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

Registry& registry();

void set_viewport(float width, float height);
ImVec2 viewport();
void render_drawing(ImDrawList& draw_list, ImVec2 display_size,
                    const ImageResolver& images = {});

}
