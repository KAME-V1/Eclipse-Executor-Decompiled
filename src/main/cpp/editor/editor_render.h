#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct ANativeWindow;

struct ImVec2 {
    float x = 0.0f;
    float y = 0.0f;
    constexpr ImVec2() = default;
    constexpr ImVec2(float x_, float y_) : x(x_), y(y_) {}
    ImVec2 operator+(ImVec2 o) const { return {x + o.x, y + o.y}; }
    ImVec2 operator-(ImVec2 o) const { return {x - o.x, y - o.y}; }
    ImVec2 operator*(float s) const { return {x * s, y * s}; }
};

struct ImVec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
    constexpr ImVec4() = default;
    constexpr ImVec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
};

using ImU32 = uint32_t;
using ImTextureID = uint64_t;

constexpr ImU32 IM_COL32(int r, int g, int b, int a) {
    return (ImU32(a) << 24) | (ImU32(b) << 16) | (ImU32(g) << 8) | ImU32(r);
}

struct ImDrawVert {
    ImVec2 pos;
    ImVec2 uv;
    ImU32 col = 0xffffffffu;
};

struct ImDrawCmd {
    ImVec4 clip_rect{0.0f, 0.0f, 0.0f, 0.0f};
    ImTextureID texture_id = 0;
    uint32_t vtx_offset = 0;
    uint32_t idx_offset = 0;
    uint32_t elem_count = 0;
};

enum class ImFontFace { Sans, SansSemi, Mono };

struct ImDrawList {
    std::vector<ImDrawVert> vtx_buffer;
    std::vector<uint32_t> idx_buffer;
    std::vector<ImDrawCmd> cmd_buffer;
    std::vector<ImVec4> clip_stack;
    ImTextureID texture_id = 0;

    void clear();
    void push_clip_rect(ImVec2 min, ImVec2 max);
    void pop_clip_rect();
    ImVec4 current_clip() const;
    float alpha_mul = 1.0f;
    void add_rect_filled(ImVec2 min, ImVec2 max, ImU32 col, float rounding = 0.0f);
    void add_rect_gradient(ImVec2 min, ImVec2 max, ImU32 top, ImU32 bottom,
                           float rounding = 0.0f);
    void add_rect(ImVec2 min, ImVec2 max, ImU32 col, float rounding = 0.0f,
                  float thickness = 1.0f);
    void add_line(ImVec2 a, ImVec2 b, ImU32 col, float thickness = 1.0f);
    void add_circle_filled(ImVec2 center, float radius, ImU32 col);
    void add_text(ImVec2 pos, ImU32 col, std::string_view text, float scale = 1.0f,
                  ImFontFace face = ImFontFace::Sans);
    void add_image_quad(ImVec2 min, ImVec2 max, ImVec2 uv_min, ImVec2 uv_max, ImU32 col);
};

struct ImDrawData {
    const ImDrawList* draw_list = nullptr;
    ImVec2 display_pos{0.0f, 0.0f};
    ImVec2 display_size{0.0f, 0.0f};
    bool valid = false;
};

struct ImFontAtlas {
    static constexpr int kWidth = 2048;
    static constexpr int kHeight = 1536;
    static constexpr int kFontHeight = 1024;
    std::vector<uint8_t> pixels;
    bool dirty = true;
    void build();
    static ImVec2 white_uv();
};

struct ImGuiIO {
    ImVec2 display_size{0.0f, 0.0f};
    float delta_time = 1.0f / 60.0f;
    float font_scale = 1.0f;
    float density = 1.0f;
    ImVec2 mouse_pos{-1.0f, -1.0f};
    bool mouse_down[3] = {false, false, false};
    bool mouse_clicked[3] = {false, false, false};
    bool mouse_released[3] = {false, false, false};
    float mouse_wheel = 0.0f;
    float mouse_wheel_h = 0.0f;
    bool want_capture_mouse = false;
    bool want_capture_keyboard = false;
    bool want_text_input = false;
    ImFontAtlas* fonts = nullptr;
    std::function<std::string()> get_clipboard;
    std::function<void(const std::string&)> set_clipboard;
};

struct ImGuiContext;

namespace ImGui {

ImGuiContext* CreateContext();
void DestroyContext(ImGuiContext* ctx);
ImGuiContext* GetCurrentContext();
void SetCurrentContext(ImGuiContext* ctx);
ImGuiIO& GetIO();
ImDrawList* GetWindowDrawList();
ImDrawList* GetForegroundDrawList();
ImDrawData* GetDrawData();
double GetTime();

void NewFrame();
void Render();
void EndFrame();

void SetNextWindowPos(ImVec2 pos);
void SetNextWindowSize(ImVec2 size);
bool Begin(const char* title, bool* open = nullptr);
void End();
bool BeginChild(const char* id, ImVec2 size);
void EndChild();

ImVec2 GetCursorScreenPos();
void SetCursorScreenPos(ImVec2 pos);
ImVec2 GetContentRegionAvail();
float GetFrameHeight();
void SameLine(float offset = 0.0f);
void Spacing();
void Separator();
void Dummy(ImVec2 size);

ImVec2 CalcTextSize(std::string_view text, float scale = 1.0f,
                    ImFontFace face = ImFontFace::Sans);
void TextUnformatted(std::string_view text);
void Text(const char* fmt, ...);
void TextWrapped(std::string_view text);
void TextColored(ImVec4 color, std::string_view text);
bool Button(const char* label, ImVec2 size = {0.0f, 0.0f});
bool Selectable(const char* label, bool selected, ImVec2 size = {0.0f, 0.0f});
bool Checkbox(const char* label, bool* value);
bool SliderFloat(const char* label, float* value, float min, float max);
bool SliderInt(const char* label, int* value, int min, int max);
bool InputText(const char* label, char* buf, size_t buf_size, bool password = false);
bool IsItemHovered();
bool IsItemActive();
bool IsMouseClicked(int button = 0);
bool IsMouseDown(int button = 0);
ImVec2 GetMousePos();

void PushID(const char* id);
void PushID(int id);
void PopID();

void AddMousePosEvent(float x, float y);
void AddMouseButtonEvent(int button, bool down);
void AddMouseWheelEvent(float wheel_x, float wheel_y);
void AddInputCharacter(char32_t c);
void AddInputCharactersUTF8(std::string_view text);
void AddKeyEvent(int android_keycode, bool down);

}

namespace ui {

enum class LogLevel : int { Info = 0, Warn = 1, Error = 2, Output = 3 };
enum class ClipWait : int { None = 0, Paste = 1, Copy = 2 };

struct TabText {
    std::string name;
    std::string text;
    std::string path;
};

struct TabFile {
    std::string name;
    std::string path;
    bool is_dir = false;
    uint64_t size = 0;
};

struct AppCallbacks {
    std::function<void(const std::string& name, const std::string& source)> run_code;
    std::function<std::vector<TabFile>(const std::string& path)> list_files;
    std::function<bool(const std::string& path, std::string& out)> read_file;
    std::function<bool(const std::string& path, const std::string& data)> write_file;
    std::function<std::string()> get_clipboard;
    std::function<void(const std::string&)> set_clipboard;
    std::function<void(const std::vector<TabText>& tabs, int active)> tabs_changed;
};

void AppInit(const char* workspace_path, const AppCallbacks& callbacks);
void AppFrame();
void AppSetEditorOpen(bool open);
bool AppEditorOpen();
void AppShutdown();
void PushLog(const char* tag, const std::string& message, LogLevel level);
void PushToast(const std::string& message, const char* icon = nullptr);
void AddTab(const std::string& name, const std::string& text, bool activate);
void OnClipboard(const std::string& text);
std::vector<TabText> AppGetTabs(int* count_out);
void AppRestoreTabs(const std::vector<TabText>& tabs, int active);
void PushTab(const TabFile& file, const std::string& text);
int ActiveTab();
std::string NextTabName();
void RunActive();
void RunCode(const std::string& source, const std::string& name);
void RequestClipboard(ClipWait wait);
std::string ChildPath(const std::string& parent, const std::string& child);
bool AppWantTextInput();
bool AppToggleRect(ImVec2& min, ImVec2& max);

namespace LuauEditor {

class Widget {
public:
    Widget();
    std::string Text() const;
    void Replace(std::string_view text);
    void Type(const std::string& text);
    void NewLine();
    void Backspace();
    void Draw(const char* id, ImVec2 size);
    void SetCursor(size_t pos);
    size_t Cursor() const { return cursor_; }
    uint64_t Version() const { return version_; }

private:
    std::string text_;
    uint64_t version_ = 0;
    std::vector<size_t> line_starts_;
    uint64_t line_cache_version_ = ~uint64_t(0);
    size_t cursor_ = 0;
    float scroll_y_ = 0.0f;
    float scroll_x_ = 0.0f;
};

void Clear();
void UndoLast();

}
}

namespace r744::ui::vulkan {

struct TextureUpload {
    const uint8_t* pixels = nullptr;
    int width = 0;
    int height = 0;
};

class Renderer {
public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool create(ANativeWindow* window, std::string& error);
    void destroy();
    void resize(int width, int height);
    bool upload_texture(const TextureUpload& upload, std::string& error);
    bool render(const ImDrawData& draw_data, std::string& error);
    bool ready() const;
    int width() const;
    int height() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string failure(const char* what, int result);
void vk_log(const char* fmt, ...);
void set_breadcrumb_workspace(const std::string& workspace);
void breadcrumb(const char* step);

}

namespace r744::ui::render {

struct InputState {
    bool want_mouse = false;
    bool want_keyboard = false;
    bool want_text_input = false;
};

class EditorRender {
public:
    EditorRender();
    ~EditorRender();
    EditorRender(const EditorRender&) = delete;
    EditorRender& operator=(const EditorRender&) = delete;

    bool surface_create(ANativeWindow* window, int width, int height, float density,
                        const char* workspace_path, const ::ui::AppCallbacks& callbacks,
                        std::string& error);
    void surface_destroy();
    void viewport(int width, int height, int inset, float density);
    void safe_area(int left, int top, int right, int bottom);
    bool frame(std::string& error);

    bool pointer(int action, float x, float y, int source);
    void scroll(float x, float y);
    void key(int android_keycode, bool down, int modifiers);
    bool text_input(int edit_code, std::string_view text, int composing);
    void action(int action_code);
    void blur_active(bool active);
    std::vector<std::array<float, 5>> blur_rects() const;
    InputState input_state() const;
    std::string clipboard_text() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
