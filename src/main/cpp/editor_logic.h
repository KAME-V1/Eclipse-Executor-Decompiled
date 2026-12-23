#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace r744::ui::logic {

inline constexpr size_t kMaxInputBytes = 1024 * 1024;
inline constexpr size_t kMaxTabs = 64;
inline constexpr size_t kMaxLogEntries = 500;
inline constexpr size_t kMaxToasts = 6;

enum class Pointer : int {
    Down = 0,
    Move = 1,
    Up = 2,
    Cancel = 3,
    Hover = 4,
    HoverExit = 5,
};

enum class PointerSource : int {
    Touch = 0,
    Hover = 1,
};

enum class Edit : int {
    Commit = 0,
    Composing = 1,
    DeleteBefore = 2,
    DeleteAfter = 3,
    Paste = 4,
};

enum class EditorAction : int {
    None = 0,
    Blur = 1,
    Run = 2,
    Save = 3,
    Clear = 4,
    FocusLost = 5,
    Detach = 6,
};

enum class Key : int {
    None = -1,
    Left = 0,
    Right = 1,
    Up = 2,
    Down = 3,
    Home = 4,
    End = 5,
    PageUp = 6,
    PageDown = 7,
    Enter = 8,
    Tab = 9,
    Delete = 10,
    Backspace = 11,
    Escape = 12,
    SelectAll = 13,
    Copy = 14,
    Cut = 15,
    Paste = 16,
    Undo = 17,
    Redo = 18,
    WordLeft = 19,
    WordRight = 20,
    DeleteWordBefore = 21,
    DeleteWordAfter = 22,
    DuplicateLine = 23,
    MoveLineUp = 24,
    MoveLineDown = 25,
    ToggleComment = 26,
    Find = 27,
    Slash = 28,
    Back = 29,
};

enum class LogLevel : int {
    Info = 0,
    Warn = 1,
    Error = 2,
    Output = 3,
};

enum class ClipWait : int {
    None = 0,
    Paste = 1,
    Copy = 2,
};

struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(Point p) const {
        return p.x >= x && p.y >= y && p.x < right() && p.y < bottom();
    }
};

std::string trim(std::string_view text);
std::string lower(std::string_view text);
bool starts_with(std::string_view text, std::string_view prefix);
bool ends_with(std::string_view text, std::string_view suffix);
size_t utf8_prev(std::string_view text, size_t pos);
size_t utf8_next(std::string_view text, size_t pos);
size_t utf8_count(std::string_view text);
std::string size_text(uint64_t bytes, bool binary = true);
std::string child_path(std::string_view parent, std::string_view child);
std::string parent_path(std::string_view path);
std::string file_name(std::string_view path);
std::string file_stem(std::string_view path);
std::string file_extension(std::string_view path);
bool is_within(std::string_view root, std::string_view path);
std::string sanitize_file_name(std::string_view name, std::string_view fallback);
bool is_script_file(std::string_view name);
float clampf(float value, float lo, float hi);
float fit_scale(Point display, Point design = {1280.0f, 720.0f});
float ease_out_cubic(float t);
float ellipsis_width(std::string_view text, float max_width,
                     const std::function<float(std::string_view)>& measure,
                     std::string& out);
std::vector<std::string> wrap_text(std::string_view text, float max_width,
                                   const std::function<float(std::string_view)>& measure);

class Animator {
public:
    float anim(uint32_t id, float target, float speed, float dt);
    float value(uint32_t id, float fallback = 0.0f) const;
    void set(uint32_t id, float value);
    void clear();

private:
    std::unordered_map<uint32_t, float> values_;
};

struct ScrollState {
    float offset = 0.0f;
    float velocity = 0.0f;
    float content = 0.0f;
    float viewport = 0.0f;
    float max_offset() const;
    void drag(float delta);
    void wheel(float delta);
    void fling(float velocity);
    void update(float dt);
    void clamp();
    Rect thumb(Rect track, float min_thumb) const;
};

enum class TokenKind : int {
    Plain = 0,
    Keyword,
    Builtin,
    Identifier,
    Number,
    String,
    Comment,
    Operator,
    Punctuation,
};

struct Token {
    TokenKind kind = TokenKind::Plain;
    size_t start = 0;
    size_t length = 0;
};

bool is_luau_keyword(std::string_view word);
bool is_luau_builtin(std::string_view word);
std::optional<size_t> long_bracket_open(std::string_view text, size_t pos,
                                        size_t& level);
std::optional<size_t> long_bracket_close(std::string_view text, size_t pos,
                                         size_t level);
std::vector<Token> tokenize_luau(std::string_view text);
std::string read_word(std::string_view text, size_t pos, size_t& end);

class TextBuffer {
public:
    TextBuffer() = default;
    explicit TextBuffer(std::string_view text) { replace(text); }

    const std::string& text() const { return text_; }
    size_t cursor() const { return cursor_; }
    size_t anchor() const { return anchor_; }
    bool has_selection() const { return cursor_ != anchor_; }
    std::pair<size_t, size_t> selection() const;
    std::string selected_text() const;
    bool dirty() const { return dirty_; }
    void mark_clean() { dirty_ = false; }
    void mark_dirty() { dirty_ = true; }
    int tab_width() const { return tab_width_; }
    void set_tab_width(int width);

    void replace(std::string_view text);
    void clear();
    bool type(std::string_view text);
    bool insert_at(size_t pos, std::string_view text);
    bool erase_range(size_t begin, size_t end);
    bool backspace();
    bool delete_forward();
    bool delete_word_before();
    bool delete_word_after();
    bool new_line();
    bool indent_selection(bool outdent);
    bool duplicate_line();
    bool move_line(bool down);
    bool toggle_comment();
    bool replace_composing(std::string_view text);
    void finish_composing();

    void set_cursor(size_t pos, bool extend = false);
    void select_all();
    void move_left(bool extend = false);
    void move_right(bool extend = false);
    void move_up(bool extend = false);
    void move_down(bool extend = false);
    void move_word_left(bool extend = false);
    void move_word_right(bool extend = false);
    void move_home(bool extend = false);
    void move_end(bool extend = false);
    void move_page(bool down, int lines, bool extend = false);
    void move_to_line_col(size_t line, size_t col, bool extend = false);

    size_t line_count() const;
    size_t line_start(size_t pos) const;
    size_t line_end(size_t pos) const;
    std::pair<size_t, size_t> line_col(size_t pos) const;
    size_t offset_of(size_t line, size_t col) const;
    std::string line_text(size_t line) const;
    std::vector<std::string_view> lines() const;

    bool undo();
    bool redo();
    bool can_undo() const { return !undo_.empty(); }
    bool can_redo() const { return !redo_.empty(); }
    void clear_history();

    std::optional<size_t> find(std::string_view needle, size_t from,
                               bool case_sensitive = true) const;
    int replace_all(std::string_view needle, std::string_view replacement,
                    bool case_sensitive = true);

private:
    struct EditRecord {
        size_t pos = 0;
        std::string removed;
        std::string inserted;
        size_t cursor_before = 0;
        size_t anchor_before = 0;
        size_t cursor_after = 0;
        size_t anchor_after = 0;
    };
    bool apply(size_t pos, size_t remove_len, std::string_view insert,
               bool coalesce = false);
    void push_undo(EditRecord record, bool coalesce);

    std::string text_;
    size_t cursor_ = 0;
    size_t anchor_ = 0;
    size_t goal_col_ = 0;
    bool has_goal_col_ = false;
    bool dirty_ = false;
    int tab_width_ = 4;
    std::optional<std::pair<size_t, size_t>> composing_;
    std::vector<EditRecord> undo_;
    std::vector<EditRecord> redo_;
};

struct TabSnapshot {
    std::string name;
    std::string path;
    std::string text;
    bool dirty = false;
};

struct Tab {
    std::string name;
    std::string path;
    TextBuffer buffer;
    bool dirty() const { return buffer.dirty(); }
    TabSnapshot snapshot() const;
};

class TabSet {
public:
    TabSet();
    size_t size() const { return tabs_.size(); }
    int active_index() const { return active_; }
    Tab& active();
    const Tab& active() const;
    Tab* at(int index);
    const Tab* at(int index) const;
    const std::vector<Tab>& tabs() const { return tabs_; }

    int add(std::string name, std::string_view text, bool activate = true,
            std::string path = {});
    int open_file(std::string name, std::string path, std::string_view text);
    bool close(int index);
    bool activate(int index);
    bool next(bool wrap = true);
    bool previous(bool wrap = true);
    bool move(int from, int to);
    bool rename(int index, std::string name);
    int find_by_path(std::string_view path) const;
    int find_by_name(std::string_view name) const;
    std::string next_tab_name() const;
    bool any_dirty() const;
    std::vector<TabSnapshot> snapshots() const;
    void restore(const std::vector<TabSnapshot>& snapshots, int active);
    std::vector<std::string> tab_order() const;
    void apply_tab_order(const std::vector<std::string>& order);

private:
    void ensure_one();
    std::vector<Tab> tabs_;
    int active_ = 0;
};

struct LogEntry {
    std::string tag;
    std::string message;
    LogLevel level = LogLevel::Info;
    double time = 0.0;
};

class LogRing {
public:
    explicit LogRing(size_t capacity = kMaxLogEntries) : capacity_(capacity) {}
    void push(std::string tag, std::string message, LogLevel level, double now);
    void clear() { entries_.clear(); }
    size_t size() const { return entries_.size(); }
    const std::deque<LogEntry>& entries() const { return entries_; }
    std::vector<LogEntry> tail(size_t count) const;
    size_t count_level(LogLevel level) const;

private:
    size_t capacity_;
    std::deque<LogEntry> entries_;
};

struct Toast {
    std::string message;
    std::string icon;
    double created = 0.0;
    double expires = 0.0;
    float alpha(double now) const;
};

class ToastQueue {
public:
    void push(std::string message, std::string icon, double now,
              double lifetime = 3.0);
    void update(double now);
    void clear() { toasts_.clear(); }
    const std::vector<Toast>& toasts() const { return toasts_; }

private:
    std::vector<Toast> toasts_;
};

struct RunRefusal {
    bool refused = false;
    std::string reason;
};

class RunGate {
public:
    RunRefusal request_run(std::string_view source);
    void finish() { running_.store(false); }
    bool running() const { return running_.load(); }
    uint64_t runs() const { return runs_.load(); }

private:
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> runs_{0};
};

struct WorkspaceEntry {
    std::string name;
    std::string path;
    bool is_dir = false;
    uint64_t size = 0;
    bool is_script = false;
};

struct WorkspaceView {
    std::string path;
    std::vector<WorkspaceEntry> entries;
    std::string error;
    uint64_t generation = 0;
    bool ready = false;
};

std::vector<WorkspaceEntry> list_workspace(std::string_view path,
                                           std::string& error);
void sort_workspace_entries(std::vector<WorkspaceEntry>& entries);
std::vector<WorkspaceEntry> filter_entries(
    const std::vector<WorkspaceEntry>& entries, std::string_view query,
    bool scripts_only);

class WorkspaceBrowser {
public:
    WorkspaceBrowser() = default;
    ~WorkspaceBrowser();
    WorkspaceBrowser(const WorkspaceBrowser&) = delete;
    WorkspaceBrowser& operator=(const WorkspaceBrowser&) = delete;

    void set_root(std::string root);
    const std::string& root() const { return root_; }
    uint64_t request(std::string path);
    WorkspaceView view() const;
    bool busy() const { return busy_.load(); }
    void stop();

private:
    void run();
    std::string root_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<std::pair<uint64_t, std::string>> pending_;
    WorkspaceView view_;
    std::atomic<bool> busy_{false};
    uint64_t generation_ = 0;
    bool stopping_ = false;
    bool started_ = false;
};

struct SaveItem {
    int tab_index = -1;
    std::string name;
    std::string path;
    std::string text;
};

std::vector<SaveItem> plan_saves(const TabSet& tabs, std::string_view workspace,
                                 bool dirty_only = true);
std::string tab_failure(std::string_view name, std::string_view error);
std::string tab_file_name(std::string_view path);

struct Settings {
    float font_scale = 1.0f;
    float opacity = 0.96f;
    int tab_width = 4;
    bool line_numbers = true;
    bool syntax_highlight = true;
    bool show_console = true;
    bool show_files = false;
    void clamp();
};

std::string serialize_point(Point point);
bool parse_point(std::string_view text, Point& out);
std::string serialize_tab_order(const std::vector<std::string>& order,
                                int active);
bool parse_tab_order(std::string_view text, std::vector<std::string>& order,
                     int& active);
std::string serialize_tabs(const std::vector<TabSnapshot>& tabs, int active);
bool parse_tabs(std::string_view text, std::vector<TabSnapshot>& tabs,
                int& active);
std::string serialize_settings(const Settings& settings);
bool parse_settings(std::string_view text, Settings& settings);

struct Event {
    enum class Kind : int {
        Pointer,
        Scroll,
        Key,
        Edit,
        Action,
        Viewport,
        Clipboard,
        Run,
        Wake,
    };
    Kind kind = Kind::Wake;
    Pointer pointer = Pointer::Hover;
    PointerSource source = PointerSource::Touch;
    float x = 0.0f;
    float y = 0.0f;
    Key key = Key::None;
    bool down = false;
    int modifiers = 0;
    Edit edit = Edit::Commit;
    int count = 0;
    EditorAction action = EditorAction::None;
    int width = 0;
    int height = 0;
    float density = 1.0f;
    std::string text;

    static Event pointer_event(Pointer pointer, float x, float y,
                               PointerSource source);
    static Event scroll_event(float x, float y);
    static Event key_event(Key key, bool down, int modifiers);
    static Event edit_event(Edit edit, std::string text, int count);
    static Event action_event(EditorAction action);
    static Event viewport_event(int width, int height, float density);
    static Event clipboard_event(std::string text);
    static Event run_event(std::string source);
};

class EventQueue {
public:
    void push(Event event);
    std::vector<Event> drain(size_t max_events = 256);
    std::optional<Event> wait_pop(int timeout_ms);
    size_t size() const;
    void clear();
    void close();
    bool closed() const;

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Event> queue_;
    bool closed_ = false;
};

struct ClipboardState {
    ClipWait wait = ClipWait::None;
    std::string text;
    void request(ClipWait next) { wait = next; }
    ClipWait take_wait() {
        ClipWait current = wait;
        wait = ClipWait::None;
        return current;
    }
};

struct EditorState {
    TabSet tabs;
    LogRing logs;
    ToastQueue toasts;
    RunGate run_gate;
    Settings settings;
    ClipboardState clipboard;
    Animator animator;
    std::string workspace;
    bool show_settings = false;
    bool show_files = false;
    std::string files_path;

    void push_log(std::string tag, std::string message, LogLevel level,
                  double now);
    void push_toast(std::string message, double now, std::string icon = {});
    RunRefusal run_active(std::string& source_out, std::string& name_out);
    bool apply_key(Key key, bool extend, std::string* clipboard_out);
    bool apply_edit(Edit edit, std::string_view text, int count);
};

}
