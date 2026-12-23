#include "editor_logic.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

namespace r744::ui::logic {
namespace {

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
           c == '\v';
}

bool is_ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string_view strip_trailing_slashes(std::string_view path) {
    while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
    return path;
}

bool parse_float(std::string_view text, float& out) {
    std::string copy(text);
    char* end = nullptr;
    out = std::strtof(copy.c_str(), &end);
    return end != copy.c_str() && *end == '\0' && std::isfinite(out);
}

bool parse_int(std::string_view text, int& out) {
    auto result = std::from_chars(text.data(), text.data() + text.size(), out);
    return result.ec == std::errc() && result.ptr == text.data() + text.size();
}

bool parse_size(std::string_view text, size_t& out) {
    unsigned long long value = 0;
    auto result =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size())
        return false;
    out = static_cast<size_t>(value);
    return true;
}

std::vector<std::string_view> split_lines(std::string_view text) {
    std::vector<std::string_view> lines;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            std::string_view line = text.substr(start, i - start);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            lines.push_back(line);
            start = i + 1;
        }
    }
    return lines;
}

bool read_field(std::string_view text, size_t& pos, std::string& out) {
    size_t colon = text.find(':', pos);
    if (colon == std::string_view::npos) return false;
    size_t length = 0;
    if (!parse_size(text.substr(pos, colon - pos), length)) return false;
    size_t begin = colon + 1;
    if (begin > text.size() || length > text.size() - begin) return false;
    out.assign(text.substr(begin, length));
    pos = begin + length;
    if (pos < text.size() && text[pos] == '\n') ++pos;
    return true;
}

void write_field(std::string& out, std::string_view value) {
    out += std::to_string(value.size());
    out += ':';
    out += value;
    out += '\n';
}

}

std::string trim(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && is_space(text[begin])) ++begin;
    while (end > begin && is_space(text[end - 1])) --end;
    return std::string(text.substr(begin, end - begin));
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           text.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) ==
               0;
}

size_t utf8_prev(std::string_view text, size_t pos) {
    if (pos == 0) return 0;
    size_t i = std::min(pos, text.size()) - 1;
    while (i > 0 &&
           (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80)
        --i;
    return i;
}

size_t utf8_next(std::string_view text, size_t pos) {
    if (pos >= text.size()) return text.size();
    size_t i = pos + 1;
    while (i < text.size() &&
           (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80)
        ++i;
    return i;
}

size_t utf8_count(std::string_view text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size(); i = utf8_next(text, i)) ++count;
    return count;
}

std::string size_text(uint64_t bytes, bool binary) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    double step = binary ? 1024.0 : 1000.0;
    size_t unit = 0;
    while (value >= step && unit + 1 < 5) {
        value /= step;
        ++unit;
    }
    char buf[64];
    if (unit == 0)
        std::snprintf(buf, sizeof(buf), "%llu B",
                      static_cast<unsigned long long>(bytes));
    else if (value >= 100.0)
        std::snprintf(buf, sizeof(buf), "%.0f %s", value, units[unit]);
    else
        std::snprintf(buf, sizeof(buf), "%.1f %s", value, units[unit]);
    return buf;
}

std::string child_path(std::string_view parent, std::string_view child) {
    while (!child.empty() && child.front() == '/') child.remove_prefix(1);
    if (parent.empty()) return std::string(child);
    if (child.empty()) return std::string(strip_trailing_slashes(parent));
    std::string out(strip_trailing_slashes(parent));
    if (out.empty() || out.back() != '/') out += '/';
    out += child;
    return out;
}

std::string parent_path(std::string_view path) {
    path = strip_trailing_slashes(path);
    size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) return {};
    if (slash == 0) return "/";
    return std::string(path.substr(0, slash));
}

std::string file_name(std::string_view path) {
    path = strip_trailing_slashes(path);
    size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) return std::string(path);
    return std::string(path.substr(slash + 1));
}

std::string file_stem(std::string_view path) {
    std::string name = file_name(path);
    size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) return name;
    return name.substr(0, dot);
}

std::string file_extension(std::string_view path) {
    std::string name = file_name(path);
    size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot == 0) return {};
    return lower(std::string_view(name).substr(dot + 1));
}

bool is_within(std::string_view root, std::string_view path) {
    std::string clean_root(strip_trailing_slashes(root));
    std::string clean_path(strip_trailing_slashes(path));
    if (clean_root.empty()) return false;
    if (clean_path == clean_root) return true;
    return starts_with(clean_path, clean_root) &&
           clean_path.size() > clean_root.size() &&
           clean_path[clean_root.size()] == '/';
}

std::string sanitize_file_name(std::string_view name,
                               std::string_view fallback) {
    std::string base = file_name(trim(name));
    std::string out;
    for (char c : base) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' ||
            static_cast<unsigned char>(c) < 32)
            out += '_';
        else
            out += c;
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' '))
        out.erase(out.begin());
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();
    if (out.empty()) out = std::string(fallback);
    if (out.size() > 128) out.resize(128);
    return out;
}

bool is_script_file(std::string_view name) {
    std::string ext = file_extension(name);
    return ext == "lua" || ext == "luau" || ext == "txt";
}

float clampf(float value, float lo, float hi) {
    if (!std::isfinite(lo)) lo = 0.0f;
    if (!std::isfinite(hi) || hi < lo) hi = lo;
    if (!std::isfinite(value)) return lo;
    return std::clamp(value, lo, hi);
}

float fit_scale(Point display, Point design) {
    if (!std::isfinite(display.x) || !std::isfinite(display.y) ||
        !std::isfinite(design.x) || !std::isfinite(design.y) ||
        display.x <= 0.0f || display.y <= 0.0f || design.x <= 0.0f ||
        design.y <= 0.0f)
        return 1.0f;
    float scale = std::min(display.x / design.x, display.y / design.y);
    return clampf(scale, 0.55f, 2.25f);
}

float ease_out_cubic(float t) {
    t = clampf(t, 0.0f, 1.0f);
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

float ellipsis_width(std::string_view text, float max_width,
                     const std::function<float(std::string_view)>& measure,
                     std::string& out) {
    if (!std::isfinite(max_width) || max_width <= 0.0f) {
        out.clear();
        return 0.0f;
    }
    if (!measure || measure(text) <= max_width) {
        out = std::string(text);
        return measure ? measure(out) : 0.0f;
    }
    const std::string dots = "...";
    size_t keep = text.size();
    while (keep > 0) {
        keep = utf8_prev(text, keep);
        std::string candidate(text.substr(0, keep));
        candidate += dots;
        if (measure(candidate) <= max_width) {
            out = std::move(candidate);
            return measure(out);
        }
    }
    out = dots;
    return measure(out);
}

std::vector<std::string> wrap_text(
    std::string_view text, float max_width,
    const std::function<float(std::string_view)>& measure) {
    std::vector<std::string> out;
    if (!measure || max_width <= 0.0f) {
        out.emplace_back(text);
        return out;
    }
    for (std::string_view paragraph : split_lines(text)) {
        std::string line;
        size_t i = 0;
        while (i < paragraph.size()) {
            while (i < paragraph.size() && paragraph[i] == ' ') ++i;
            if (i >= paragraph.size()) break;
            size_t begin = i;
            while (i < paragraph.size() && paragraph[i] != ' ') ++i;
            std::string_view word = paragraph.substr(begin, i - begin);
            std::string candidate = line.empty()
                                        ? std::string(word)
                                        : line + " " + std::string(word);
            if (measure(candidate) <= max_width || line.empty()) {
                if (measure(candidate) > max_width && line.empty()) {
                    std::string piece;
                    for (size_t j = 0; j < word.size();) {
                        size_t next = utf8_next(word, j);
                        std::string trial = piece + std::string(
                                                        word.substr(j, next - j));
                        if (measure(trial) > max_width && !piece.empty()) {
                            out.push_back(piece);
                            piece.clear();
                        }
                        piece += word.substr(j, next - j);
                        j = next;
                    }
                    line = std::move(piece);
                } else {
                    line = std::move(candidate);
                }
            } else {
                out.push_back(line);
                line = std::string(word);
            }
        }
        out.push_back(line);
    }
    if (out.empty()) out.emplace_back();
    return out;
}

float Animator::anim(uint32_t id, float target, float speed, float dt) {
    auto it = values_.find(id);
    if (it == values_.end()) {
        values_[id] = target;
        return target;
    }
    float rate = 1.0f - std::exp(-std::max(0.0f, speed) *
                                  std::max(0.0f, dt));
    it->second += (target - it->second) * clampf(rate, 0.0f, 1.0f);
    if (std::abs(target - it->second) < 0.001f) it->second = target;
    return it->second;
}

float Animator::value(uint32_t id, float fallback) const {
    auto it = values_.find(id);
    return it == values_.end() ? fallback : it->second;
}

void Animator::set(uint32_t id, float value) { values_[id] = value; }
void Animator::clear() { values_.clear(); }

float ScrollState::max_offset() const {
    if (!std::isfinite(content) || !std::isfinite(viewport)) return 0.0f;
    return std::max(0.0f, content - viewport);
}

void ScrollState::clamp() {
    offset = clampf(offset, 0.0f, max_offset());
    if (offset <= 0.0f || offset >= max_offset()) velocity = 0.0f;
}

void ScrollState::drag(float delta) {
    offset -= delta;
    velocity = 0.0f;
    clamp();
}

void ScrollState::wheel(float delta) {
    offset -= delta;
    clamp();
}

void ScrollState::fling(float next_velocity) { velocity = next_velocity; }

void ScrollState::update(float dt) {
    if (velocity == 0.0f || dt <= 0.0f) return;
    offset += velocity * dt;
    velocity *= std::exp(-4.5f * dt);
    if (std::abs(velocity) < 4.0f) velocity = 0.0f;
    clamp();
}

Rect ScrollState::thumb(Rect track, float min_thumb) const {
    if (!std::isfinite(track.h) || track.h <= 0.0f ||
        !std::isfinite(content) || !std::isfinite(viewport) ||
        content <= viewport || content <= 0.0f)
        return track;
    float height = std::max(std::isfinite(min_thumb) ? min_thumb : 0.0f,
                            track.h * viewport / content);
    height = std::min(height, track.h);
    float travel = track.h - height;
    float ratio = max_offset() > 0.0f ? offset / max_offset() : 0.0f;
    return {track.x, track.y + travel * clampf(ratio, 0.0f, 1.0f), track.w,
            height};
}

bool is_luau_keyword(std::string_view word) {
    static const char* words[] = {
        "and", "break", "continue", "do", "else", "elseif", "end", "export",
        "false", "for", "function", "goto", "if", "in", "local", "nil",
        "not", "or", "repeat", "return", "then", "true", "type", "until",
        "while",
    };
    for (const char* keyword : words)
        if (word == keyword) return true;
    return false;
}

bool is_luau_builtin(std::string_view word) {
    static const char* words[] = {
        "game", "workspace", "script", "plugin", "shared", "_G", "_VERSION",
        "print", "warn", "error", "assert", "pcall", "xpcall", "select",
        "tostring", "tonumber", "type", "typeof", "pairs", "ipairs", "next",
        "rawget", "rawset", "rawequal", "setmetatable", "getmetatable",
        "require", "loadstring", "getgenv", "gethui", "identifyexecutor",
        "Instance", "Vector2", "Vector3", "CFrame", "Color3", "UDim",
        "UDim2", "BrickColor", "Enum", "Random", "DateTime", "task",
        "math", "string", "table", "bit32", "buffer", "coroutine", "debug",
        "utf8", "os", "tick", "time", "wait", "spawn", "delay",
    };
    for (const char* builtin : words)
        if (word == builtin) return true;
    return false;
}

std::optional<size_t> long_bracket_open(std::string_view text, size_t pos,
                                        size_t& level) {
    if (pos >= text.size() || text[pos] != '[') return std::nullopt;
    size_t i = pos + 1;
    level = 0;
    while (i < text.size() && text[i] == '=') {
        ++level;
        ++i;
    }
    if (i >= text.size() || text[i] != '[') return std::nullopt;
    return i + 1;
}

std::optional<size_t> long_bracket_close(std::string_view text, size_t pos,
                                         size_t level) {
    for (size_t i = pos; i < text.size(); ++i) {
        if (text[i] != ']') continue;
        size_t j = i + 1;
        size_t seen = 0;
        while (j < text.size() && text[j] == '=') {
            ++seen;
            ++j;
        }
        if (seen == level && j < text.size() && text[j] == ']') return j + 1;
    }
    return std::nullopt;
}

std::string read_word(std::string_view text, size_t pos, size_t& end) {
    end = pos;
    if (pos >= text.size() || !is_ident_start(text[pos])) return {};
    while (end < text.size() && is_ident_char(text[end])) ++end;
    return std::string(text.substr(pos, end - pos));
}

std::vector<Token> tokenize_luau(std::string_view text) {
    std::vector<Token> tokens;
    size_t i = 0;
    auto push = [&](TokenKind kind, size_t begin, size_t end) {
        if (end > begin) tokens.push_back({kind, begin, end - begin});
    };
    while (i < text.size()) {
        char c = text[i];
        size_t begin = i;
        if (is_space(c)) {
            while (i < text.size() && is_space(text[i])) ++i;
            push(TokenKind::Plain, begin, i);
            continue;
        }
        if (c == '-' && i + 1 < text.size() && text[i + 1] == '-') {
            size_t level = 0;
            auto open = long_bracket_open(text, i + 2, level);
            if (open) {
                auto close = long_bracket_close(text, *open, level);
                i = close ? *close : text.size();
            } else {
                while (i < text.size() && text[i] != '\n') ++i;
            }
            push(TokenKind::Comment, begin, i);
            continue;
        }
        if (c == '[') {
            size_t level = 0;
            auto open = long_bracket_open(text, i, level);
            if (open) {
                auto close = long_bracket_close(text, *open, level);
                i = close ? *close : text.size();
                push(TokenKind::String, begin, i);
                continue;
            }
        }
        if (c == '"' || c == '\'' || c == '`') {
            ++i;
            while (i < text.size()) {
                if (text[i] == '\\') {
                    i = std::min(text.size(), i + 2);
                    continue;
                }
                if (c == '`' && text[i] == '{') {
                    int depth = 1;
                    ++i;
                    while (i < text.size() && depth > 0) {
                        if (text[i] == '{') ++depth;
                        else if (text[i] == '}') --depth;
                        ++i;
                    }
                    continue;
                }
                if (text[i] == c) {
                    ++i;
                    break;
                }
                if (text[i] == '\n' && c != '`') break;
                ++i;
            }
            push(TokenKind::String, begin, i);
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1 < text.size() &&
             std::isdigit(static_cast<unsigned char>(text[i + 1])))) {
            if (c == '0' && i + 1 < text.size() &&
                (text[i + 1] == 'x' || text[i + 1] == 'X' ||
                 text[i + 1] == 'b' || text[i + 1] == 'B')) {
                i += 2;
                while (i < text.size() &&
                       (std::isxdigit(static_cast<unsigned char>(text[i])) ||
                        text[i] == '_'))
                    ++i;
            } else {
                bool dot = false;
                while (i < text.size()) {
                    char d = text[i];
                    if (std::isdigit(static_cast<unsigned char>(d)) ||
                        d == '_') {
                        ++i;
                    } else if (d == '.' && !dot &&
                               !(i + 1 < text.size() && text[i + 1] == '.')) {
                        dot = true;
                        ++i;
                    } else if (d == 'e' || d == 'E') {
                        ++i;
                        if (i < text.size() &&
                            (text[i] == '+' || text[i] == '-'))
                            ++i;
                    } else {
                        break;
                    }
                }
            }
            push(TokenKind::Number, begin, i);
            continue;
        }
        if (is_ident_start(c)) {
            size_t end = i;
            std::string word = read_word(text, i, end);
            i = end;
            TokenKind kind = TokenKind::Identifier;
            if (is_luau_keyword(word)) kind = TokenKind::Keyword;
            else if (is_luau_builtin(word)) kind = TokenKind::Builtin;
            push(kind, begin, i);
            continue;
        }
        static const char* operators[] = {
            "..=", "...", "//=", "==", "~=", "<=", ">=", "..", "//", "+=",
            "-=", "*=", "/=", "%=", "^=", "->", "::",
        };
        bool matched = false;
        for (const char* op : operators) {
            size_t length = std::char_traits<char>::length(op);
            if (text.compare(i, length, op) == 0) {
                i += length;
                push(TokenKind::Operator, begin, i);
                matched = true;
                break;
            }
        }
        if (matched) continue;
        ++i;
        bool punct = c == '(' || c == ')' || c == '{' || c == '}' ||
                     c == '[' || c == ']' || c == ',' || c == ';' ||
                     c == ':' || c == '.';
        push(punct ? TokenKind::Punctuation : TokenKind::Operator, begin, i);
    }
    return tokens;
}

std::pair<size_t, size_t> TextBuffer::selection() const {
    return {std::min(cursor_, anchor_), std::max(cursor_, anchor_)};
}

std::string TextBuffer::selected_text() const {
    auto [begin, end] = selection();
    return text_.substr(begin, end - begin);
}

void TextBuffer::set_tab_width(int width) {
    tab_width_ = std::clamp(width, 1, 16);
}

void TextBuffer::push_undo(EditRecord record, bool coalesce) {
    if (coalesce && !undo_.empty()) {
        EditRecord& last = undo_.back();
        bool typed = record.removed.empty() && last.removed.empty() &&
                     record.pos == last.pos + last.inserted.size() &&
                     record.inserted.find('\n') == std::string::npos &&
                     last.inserted.find('\n') == std::string::npos &&
                     last.inserted.size() < 64;
        bool erased = record.inserted.empty() && last.inserted.empty() &&
                      record.pos + record.removed.size() == last.pos &&
                      record.removed.find('\n') == std::string::npos &&
                      last.removed.find('\n') == std::string::npos;
        if (typed) {
            last.inserted += record.inserted;
            last.cursor_after = record.cursor_after;
            last.anchor_after = record.anchor_after;
            redo_.clear();
            return;
        }
        if (erased) {
            last.pos = record.pos;
            last.removed = record.removed + last.removed;
            last.cursor_after = record.cursor_after;
            last.anchor_after = record.anchor_after;
            redo_.clear();
            return;
        }
    }
    undo_.push_back(std::move(record));
    if (undo_.size() > 512) undo_.erase(undo_.begin(), undo_.begin() + 64);
    redo_.clear();
}

bool TextBuffer::apply(size_t pos, size_t remove_len, std::string_view insert,
                       bool coalesce) {
    pos = std::min(pos, text_.size());
    remove_len = std::min(remove_len, text_.size() - pos);
    if (remove_len == 0 && insert.empty()) return false;
    if (text_.size() - remove_len + insert.size() > kMaxInputBytes * 4)
        return false;
    EditRecord record;
    record.pos = pos;
    record.removed = text_.substr(pos, remove_len);
    record.inserted = std::string(insert);
    record.cursor_before = cursor_;
    record.anchor_before = anchor_;
    text_.replace(pos, remove_len, insert);
    cursor_ = pos + insert.size();
    anchor_ = cursor_;
    record.cursor_after = cursor_;
    record.anchor_after = anchor_;
    dirty_ = true;
    has_goal_col_ = false;
    composing_.reset();
    push_undo(std::move(record), coalesce);
    return true;
}

void TextBuffer::replace(std::string_view text) {
    text_ = std::string(text.substr(0, kMaxInputBytes * 4));
    cursor_ = std::min(cursor_, text_.size());
    anchor_ = cursor_;
    dirty_ = false;
    composing_.reset();
    clear_history();
}

void TextBuffer::clear() {
    if (text_.empty()) return;
    apply(0, text_.size(), {});
}

bool TextBuffer::type(std::string_view text) {
    if (text.empty()) return false;
    auto [begin, end] = selection();
    return apply(begin, end - begin, text, true);
}

bool TextBuffer::insert_at(size_t pos, std::string_view text) {
    return apply(pos, 0, text);
}

bool TextBuffer::erase_range(size_t begin, size_t end) {
    if (begin > end) std::swap(begin, end);
    return apply(begin, end - begin, {});
}

bool TextBuffer::backspace() {
    if (has_selection()) {
        auto [begin, end] = selection();
        return apply(begin, end - begin, {});
    }
    if (cursor_ == 0) return false;
    size_t begin = utf8_prev(text_, cursor_);
    return apply(begin, cursor_ - begin, {}, true);
}

bool TextBuffer::delete_forward() {
    if (has_selection()) {
        auto [begin, end] = selection();
        return apply(begin, end - begin, {});
    }
    if (cursor_ >= text_.size()) return false;
    size_t end = utf8_next(text_, cursor_);
    return apply(cursor_, end - cursor_, {});
}

bool TextBuffer::delete_word_before() {
    if (has_selection()) return backspace();
    if (cursor_ == 0) return false;
    size_t begin = cursor_;
    while (begin > 0 && is_space(text_[begin - 1]) && text_[begin - 1] != '\n')
        --begin;
    if (begin > 0 && is_ident_char(text_[begin - 1])) {
        while (begin > 0 && is_ident_char(text_[begin - 1])) --begin;
    } else if (begin > 0) {
        begin = utf8_prev(text_, begin);
    }
    return apply(begin, cursor_ - begin, {});
}

bool TextBuffer::delete_word_after() {
    if (has_selection()) return delete_forward();
    if (cursor_ >= text_.size()) return false;
    size_t end = cursor_;
    while (end < text_.size() && is_space(text_[end]) && text_[end] != '\n')
        ++end;
    if (end < text_.size() && is_ident_char(text_[end])) {
        while (end < text_.size() && is_ident_char(text_[end])) ++end;
    } else if (end < text_.size()) {
        end = utf8_next(text_, end);
    }
    return apply(cursor_, end - cursor_, {});
}

bool TextBuffer::new_line() {
    auto [begin, end] = selection();
    size_t start = line_start(begin);
    std::string indent;
    while (start + indent.size() < text_.size() &&
           (text_[start + indent.size()] == ' ' ||
            text_[start + indent.size()] == '\t'))
        indent += text_[start + indent.size()];
    std::string before = trim(std::string_view(text_).substr(start, begin - start));
    std::string after = trim(std::string_view(text_).substr(
        end, line_end(end) - end));
    auto ends_word = [&](std::string_view word) {
        if (!ends_with(before, word)) return false;
        size_t pos = before.size() - word.size();
        return pos == 0 || !is_ident_char(before[pos - 1]);
    };
    bool opens = ends_word("then") || ends_word("do") || ends_word("else") ||
                 ends_word("repeat") || ends_with(before, "{") ||
                 ends_with(before, "(") || ends_with(before, "[") ||
                 (ends_word("function") && before.find('(') == std::string::npos);
    if (!opens && before.find("function") != std::string::npos &&
        ends_with(before, ")"))
        opens = true;
    std::string extra;
    if (opens) extra = std::string(static_cast<size_t>(tab_width_), ' ');
    bool closes = starts_with(after, "end") || starts_with(after, "}") ||
                  starts_with(after, ")") || starts_with(after, "]") ||
                  starts_with(after, "else") || starts_with(after, "elseif") ||
                  starts_with(after, "until");
    if (opens && closes) {
        std::string insert = "\n" + indent + extra + "\n" + indent;
        bool ok = apply(begin, end - begin, insert);
        if (ok) {
            cursor_ = begin + 1 + indent.size() + extra.size();
            anchor_ = cursor_;
        }
        return ok;
    }
    return apply(begin, end - begin, "\n" + indent + extra);
}

bool TextBuffer::indent_selection(bool outdent) {
    auto [begin, end] = selection();
    size_t first = line_start(begin);
    size_t last = line_start(end > begin && end > 0 &&
                                     text_[end - 1] == '\n'
                                 ? end - 1
                                 : end);
    std::string block = text_.substr(first, line_end(last) - first);
    std::vector<std::string_view> block_lines = split_lines(block);
    std::string rebuilt;
    std::string pad(static_cast<size_t>(tab_width_), ' ');
    for (size_t i = 0; i < block_lines.size(); ++i) {
        if (i) rebuilt += '\n';
        std::string_view line = block_lines[i];
        if (outdent) {
            size_t remove = 0;
            if (!line.empty() && line[0] == '\t') remove = 1;
            else
                while (remove < line.size() &&
                       remove < static_cast<size_t>(tab_width_) &&
                       line[remove] == ' ')
                    ++remove;
            rebuilt += line.substr(remove);
        } else if (!line.empty()) {
            rebuilt += pad;
            rebuilt += line;
        }
    }
    size_t old_cursor = cursor_;
    size_t old_anchor = anchor_;
    bool ok = apply(first, block.size(), rebuilt);
    if (ok) {
        auto shift = [&](size_t pos) {
            if (pos <= first) return pos;
            long delta = static_cast<long>(rebuilt.size()) -
                         static_cast<long>(block.size());
            long next = static_cast<long>(pos) + delta;
            return static_cast<size_t>(std::max<long>(
                static_cast<long>(first), next));
        };
        cursor_ = std::min(shift(old_cursor), text_.size());
        anchor_ = std::min(shift(old_anchor), text_.size());
    }
    return ok;
}

bool TextBuffer::duplicate_line() {
    size_t start = line_start(cursor_);
    size_t end = line_end(cursor_);
    std::string line = text_.substr(start, end - start);
    size_t col = cursor_ - start;
    bool ok = apply(end, 0, "\n" + line);
    if (ok) {
        cursor_ = end + 1 + col;
        anchor_ = cursor_;
    }
    return ok;
}

bool TextBuffer::move_line(bool down) {
    size_t start = line_start(cursor_);
    size_t end = line_end(cursor_);
    size_t col = cursor_ - start;
    if (down) {
        if (end >= text_.size()) return false;
        size_t next_start = end + 1;
        size_t next_end = line_end(next_start);
        std::string current = text_.substr(start, end - start);
        std::string next = text_.substr(next_start, next_end - next_start);
        bool ok = apply(start, next_end - start, next + "\n" + current);
        if (ok) {
            cursor_ = start + next.size() + 1 + col;
            anchor_ = cursor_;
        }
        return ok;
    }
    if (start == 0) return false;
    size_t prev_end = start - 1;
    size_t prev_start = line_start(prev_end);
    std::string prev = text_.substr(prev_start, prev_end - prev_start);
    std::string current = text_.substr(start, end - start);
    bool ok = apply(prev_start, end - prev_start, current + "\n" + prev);
    if (ok) {
        cursor_ = prev_start + col;
        anchor_ = cursor_;
    }
    return ok;
}

bool TextBuffer::toggle_comment() {
    auto [begin, end] = selection();
    size_t first = line_start(begin);
    size_t last = line_start(end);
    std::string block = text_.substr(first, line_end(last) - first);
    std::vector<std::string_view> block_lines = split_lines(block);
    bool all_commented = true;
    for (std::string_view line : block_lines) {
        std::string stripped = trim(line);
        if (!stripped.empty() && !starts_with(stripped, "--"))
            all_commented = false;
    }
    std::string rebuilt;
    for (size_t i = 0; i < block_lines.size(); ++i) {
        if (i) rebuilt += '\n';
        std::string_view line = block_lines[i];
        size_t indent = 0;
        while (indent < line.size() &&
               (line[indent] == ' ' || line[indent] == '\t'))
            ++indent;
        if (trim(line).empty()) {
            rebuilt += line;
        } else if (all_commented) {
            size_t marker = line.find("--", indent);
            size_t remove_end = marker + 2;
            if (remove_end < line.size() && line[remove_end] == ' ')
                ++remove_end;
            rebuilt += line.substr(0, marker);
            rebuilt += line.substr(remove_end);
        } else {
            rebuilt += line.substr(0, indent);
            rebuilt += "-- ";
            rebuilt += line.substr(indent);
        }
    }
    return apply(first, block.size(), rebuilt);
}

bool TextBuffer::replace_composing(std::string_view text) {
    size_t begin = composing_ ? composing_->first : selection().first;
    size_t end = composing_ ? composing_->second : selection().second;
    bool ok = apply(begin, end - begin, text);
    if (ok) composing_ = std::pair{begin, begin + text.size()};
    return ok;
}

void TextBuffer::finish_composing() { composing_.reset(); }

void TextBuffer::set_cursor(size_t pos, bool extend) {
    cursor_ = std::min(pos, text_.size());
    if (!extend) anchor_ = cursor_;
    has_goal_col_ = false;
}

void TextBuffer::select_all() {
    anchor_ = 0;
    cursor_ = text_.size();
}

void TextBuffer::move_left(bool extend) {
    if (!extend && has_selection()) {
        set_cursor(selection().first);
        return;
    }
    set_cursor(utf8_prev(text_, cursor_), extend);
}

void TextBuffer::move_right(bool extend) {
    if (!extend && has_selection()) {
        set_cursor(selection().second);
        return;
    }
    set_cursor(utf8_next(text_, cursor_), extend);
}

void TextBuffer::move_up(bool extend) {
    size_t start = line_start(cursor_);
    if (start == 0) {
        set_cursor(0, extend);
        return;
    }
    if (!has_goal_col_) {
        goal_col_ = cursor_ - start;
        has_goal_col_ = true;
    }
    size_t prev_end = start - 1;
    size_t prev_start = line_start(prev_end);
    size_t target = std::min(prev_start + goal_col_, prev_end);
    cursor_ = target;
    if (!extend) anchor_ = cursor_;
}

void TextBuffer::move_down(bool extend) {
    size_t start = line_start(cursor_);
    size_t end = line_end(cursor_);
    if (end >= text_.size()) {
        set_cursor(text_.size(), extend);
        return;
    }
    if (!has_goal_col_) {
        goal_col_ = cursor_ - start;
        has_goal_col_ = true;
    }
    size_t next_start = end + 1;
    size_t next_end = line_end(next_start);
    cursor_ = std::min(next_start + goal_col_, next_end);
    if (!extend) anchor_ = cursor_;
}

void TextBuffer::move_word_left(bool extend) {
    size_t pos = cursor_;
    while (pos > 0 && is_space(text_[pos - 1])) --pos;
    if (pos > 0 && is_ident_char(text_[pos - 1])) {
        while (pos > 0 && is_ident_char(text_[pos - 1])) --pos;
    } else if (pos > 0) {
        pos = utf8_prev(text_, pos);
    }
    set_cursor(pos, extend);
}

void TextBuffer::move_word_right(bool extend) {
    size_t pos = cursor_;
    while (pos < text_.size() && is_space(text_[pos])) ++pos;
    if (pos < text_.size() && is_ident_char(text_[pos])) {
        while (pos < text_.size() && is_ident_char(text_[pos])) ++pos;
    } else if (pos < text_.size()) {
        pos = utf8_next(text_, pos);
    }
    set_cursor(pos, extend);
}

void TextBuffer::move_home(bool extend) {
    size_t start = line_start(cursor_);
    size_t first = start;
    while (first < text_.size() &&
           (text_[first] == ' ' || text_[first] == '\t'))
        ++first;
    set_cursor(cursor_ == first ? start : first, extend);
}

void TextBuffer::move_end(bool extend) {
    set_cursor(line_end(cursor_), extend);
}

void TextBuffer::move_page(bool down, int lines, bool extend) {
    for (int i = 0; i < std::max(1, lines); ++i) {
        if (down) move_down(extend);
        else move_up(extend);
    }
}

void TextBuffer::move_to_line_col(size_t line, size_t col, bool extend) {
    set_cursor(offset_of(line, col), extend);
}

size_t TextBuffer::line_count() const {
    return static_cast<size_t>(
               std::count(text_.begin(), text_.end(), '\n')) +
           1;
}

size_t TextBuffer::line_start(size_t pos) const {
    pos = std::min(pos, text_.size());
    if (pos == 0) return 0;
    size_t found = text_.rfind('\n', pos - 1);
    return found == std::string::npos ? 0 : found + 1;
}

size_t TextBuffer::line_end(size_t pos) const {
    size_t found = text_.find('\n', std::min(pos, text_.size()));
    return found == std::string::npos ? text_.size() : found;
}

std::pair<size_t, size_t> TextBuffer::line_col(size_t pos) const {
    pos = std::min(pos, text_.size());
    size_t line = static_cast<size_t>(
        std::count(text_.begin(), text_.begin() + static_cast<long>(pos),
                   '\n'));
    return {line, pos - line_start(pos)};
}

size_t TextBuffer::offset_of(size_t line, size_t col) const {
    size_t pos = 0;
    for (size_t i = 0; i < line; ++i) {
        size_t found = text_.find('\n', pos);
        if (found == std::string::npos) return text_.size();
        pos = found + 1;
    }
    return std::min(pos + col, line_end(pos));
}

std::string TextBuffer::line_text(size_t line) const {
    size_t start = offset_of(line, 0);
    return text_.substr(start, line_end(start) - start);
}

std::vector<std::string_view> TextBuffer::lines() const {
    return split_lines(text_);
}

bool TextBuffer::undo() {
    if (undo_.empty()) return false;
    EditRecord record = undo_.back();
    undo_.pop_back();
    text_.replace(record.pos, record.inserted.size(), record.removed);
    cursor_ = std::min(record.cursor_before, text_.size());
    anchor_ = std::min(record.anchor_before, text_.size());
    dirty_ = true;
    composing_.reset();
    redo_.push_back(std::move(record));
    return true;
}

bool TextBuffer::redo() {
    if (redo_.empty()) return false;
    EditRecord record = redo_.back();
    redo_.pop_back();
    text_.replace(record.pos, record.removed.size(), record.inserted);
    cursor_ = std::min(record.cursor_after, text_.size());
    anchor_ = std::min(record.anchor_after, text_.size());
    dirty_ = true;
    composing_.reset();
    undo_.push_back(std::move(record));
    return true;
}

void TextBuffer::clear_history() {
    undo_.clear();
    redo_.clear();
}

std::optional<size_t> TextBuffer::find(std::string_view needle, size_t from,
                                       bool case_sensitive) const {
    if (needle.empty() || from > text_.size()) return std::nullopt;
    if (case_sensitive) {
        size_t found = text_.find(needle, from);
        if (found == std::string::npos) return std::nullopt;
        return found;
    }
    std::string haystack = lower(std::string_view(text_).substr(from));
    size_t found = haystack.find(lower(needle));
    if (found == std::string::npos) return std::nullopt;
    return from + found;
}

int TextBuffer::replace_all(std::string_view needle,
                            std::string_view replacement,
                            bool case_sensitive) {
    if (needle.empty()) return 0;
    std::string rebuilt;
    size_t pos = 0;
    int count = 0;
    while (auto found = find(needle, pos, case_sensitive)) {
        rebuilt += text_.substr(pos, *found - pos);
        rebuilt += replacement;
        pos = *found + needle.size();
        ++count;
    }
    if (count == 0) return 0;
    rebuilt += text_.substr(pos);
    apply(0, text_.size(), rebuilt);
    return count;
}

TabSnapshot Tab::snapshot() const {
    return {name, path, buffer.text(), buffer.dirty()};
}

TabSet::TabSet() { ensure_one(); }

void TabSet::ensure_one() {
    if (!tabs_.empty()) return;
    Tab tab;
    tab.name = "script1.lua";
    tabs_.push_back(std::move(tab));
    active_ = 0;
}

Tab& TabSet::active() {
    ensure_one();
    active_ = std::clamp(active_, 0, static_cast<int>(tabs_.size()) - 1);
    return tabs_[static_cast<size_t>(active_)];
}

const Tab& TabSet::active() const {
    if (tabs_.empty()) {
        static const Tab empty;
        return empty;
    }
    int index = std::clamp(active_, 0, static_cast<int>(tabs_.size()) - 1);
    return tabs_[static_cast<size_t>(index)];
}

Tab* TabSet::at(int index) {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return nullptr;
    return &tabs_[static_cast<size_t>(index)];
}

const Tab* TabSet::at(int index) const {
    if (index < 0 || index >= static_cast<int>(tabs_.size())) return nullptr;
    return &tabs_[static_cast<size_t>(index)];
}

int TabSet::add(std::string name, std::string_view text, bool activate,
                std::string path) {
    if (tabs_.size() >= kMaxTabs) return -1;
    Tab tab;
    tab.name = name.empty() ? next_tab_name() : std::move(name);
    tab.path = std::move(path);
    tab.buffer.replace(text);
    tabs_.push_back(std::move(tab));
    int index = static_cast<int>(tabs_.size()) - 1;
    if (activate) active_ = index;
    return index;
}

int TabSet::open_file(std::string name, std::string path,
                      std::string_view text) {
    int existing = find_by_path(path);
    if (existing >= 0) {
        active_ = existing;
        return existing;
    }
    return add(std::move(name), text, true, std::move(path));
}

bool TabSet::close(int index) {
    if (!at(index)) return false;
    if (tabs_.size() == 1) {
        tabs_[0].buffer.replace("");
        tabs_[0].path.clear();
        tabs_[0].name = next_tab_name();
        active_ = 0;
        return true;
    }
    tabs_.erase(tabs_.begin() + index);
    if (active_ > index) --active_;
    active_ = std::clamp(active_, 0, static_cast<int>(tabs_.size()) - 1);
    return true;
}

bool TabSet::activate(int index) {
    if (!at(index)) return false;
    active_ = index;
    return true;
}

bool TabSet::next(bool wrap) {
    if (tabs_.size() < 2) return false;
    int next_index = active_ + 1;
    if (next_index >= static_cast<int>(tabs_.size())) {
        if (!wrap) return false;
        next_index = 0;
    }
    active_ = next_index;
    return true;
}

bool TabSet::previous(bool wrap) {
    if (tabs_.size() < 2) return false;
    int next_index = active_ - 1;
    if (next_index < 0) {
        if (!wrap) return false;
        next_index = static_cast<int>(tabs_.size()) - 1;
    }
    active_ = next_index;
    return true;
}

bool TabSet::move(int from, int to) {
    if (!at(from) || !at(to) || from == to) return false;
    Tab tab = std::move(tabs_[static_cast<size_t>(from)]);
    tabs_.erase(tabs_.begin() + from);
    tabs_.insert(tabs_.begin() + to, std::move(tab));
    if (active_ == from) active_ = to;
    else if (from < active_ && to >= active_) --active_;
    else if (from > active_ && to <= active_) ++active_;
    return true;
}

bool TabSet::rename(int index, std::string name) {
    Tab* tab = at(index);
    if (!tab || trim(name).empty()) return false;
    tab->name = sanitize_file_name(name, tab->name);
    return true;
}

int TabSet::find_by_path(std::string_view path) const {
    if (path.empty()) return -1;
    for (size_t i = 0; i < tabs_.size(); ++i)
        if (tabs_[i].path == path) return static_cast<int>(i);
    return -1;
}

int TabSet::find_by_name(std::string_view name) const {
    for (size_t i = 0; i < tabs_.size(); ++i)
        if (tabs_[i].name == name) return static_cast<int>(i);
    return -1;
}

std::string TabSet::next_tab_name() const {
    for (int n = 1;; ++n) {
        std::string name = "script" + std::to_string(n) + ".lua";
        if (find_by_name(name) < 0) return name;
    }
}

bool TabSet::any_dirty() const {
    for (const Tab& tab : tabs_)
        if (tab.dirty()) return true;
    return false;
}

std::vector<TabSnapshot> TabSet::snapshots() const {
    std::vector<TabSnapshot> out;
    for (const Tab& tab : tabs_) out.push_back(tab.snapshot());
    return out;
}

void TabSet::restore(const std::vector<TabSnapshot>& snapshots, int active) {
    tabs_.clear();
    for (const TabSnapshot& snapshot : snapshots) {
        if (tabs_.size() >= kMaxTabs) break;
        Tab tab;
        tab.name = snapshot.name.empty() ? next_tab_name() : snapshot.name;
        tab.path = snapshot.path;
        tab.buffer.replace(snapshot.text);
        if (snapshot.dirty) tab.buffer.mark_dirty();
        tabs_.push_back(std::move(tab));
    }
    ensure_one();
    active_ = std::clamp(active, 0, static_cast<int>(tabs_.size()) - 1);
}

std::vector<std::string> TabSet::tab_order() const {
    std::vector<std::string> order;
    for (const Tab& tab : tabs_)
        order.push_back(tab.path.empty() ? tab.name : tab.path);
    return order;
}

void TabSet::apply_tab_order(const std::vector<std::string>& order) {
    std::string active_key =
        active().path.empty() ? active().name : active().path;
    std::vector<Tab> sorted;
    std::vector<bool> used(tabs_.size(), false);
    for (const std::string& key : order) {
        for (size_t i = 0; i < tabs_.size(); ++i) {
            std::string tab_key =
                tabs_[i].path.empty() ? tabs_[i].name : tabs_[i].path;
            if (!used[i] && tab_key == key) {
                sorted.push_back(std::move(tabs_[i]));
                used[i] = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < tabs_.size(); ++i)
        if (!used[i]) sorted.push_back(std::move(tabs_[i]));
    tabs_ = std::move(sorted);
    ensure_one();
    active_ = 0;
    for (size_t i = 0; i < tabs_.size(); ++i) {
        std::string tab_key =
            tabs_[i].path.empty() ? tabs_[i].name : tabs_[i].path;
        if (tab_key == active_key) active_ = static_cast<int>(i);
    }
}

void LogRing::push(std::string tag, std::string message, LogLevel level,
                   double now) {
    if (capacity_ == 0) return;
    entries_.push_back({std::move(tag), std::move(message), level, now});
    while (entries_.size() > capacity_) entries_.pop_front();
}

std::vector<LogEntry> LogRing::tail(size_t count) const {
    size_t begin = entries_.size() > count ? entries_.size() - count : 0;
    return {entries_.begin() + static_cast<long>(begin), entries_.end()};
}

size_t LogRing::count_level(LogLevel level) const {
    size_t count = 0;
    for (const LogEntry& entry : entries_)
        if (entry.level == level) ++count;
    return count;
}

float Toast::alpha(double now) const {
    if (now < created) return 0.0f;
    double age = now - created;
    double remaining = expires - now;
    if (remaining <= 0.0) return 0.0f;
    float fade_in = clampf(static_cast<float>(age / 0.18), 0.0f, 1.0f);
    float fade_out = clampf(static_cast<float>(remaining / 0.35), 0.0f, 1.0f);
    return ease_out_cubic(std::min(fade_in, fade_out));
}

void ToastQueue::push(std::string message, std::string icon, double now,
                      double lifetime) {
    for (Toast& toast : toasts_) {
        if (toast.message == message) {
            toast.created = now;
            toast.expires = now + lifetime;
            toast.icon = std::move(icon);
            return;
        }
    }
    toasts_.push_back({std::move(message), std::move(icon), now,
                       now + std::max(0.5, lifetime)});
    while (toasts_.size() > kMaxToasts) toasts_.erase(toasts_.begin());
}

void ToastQueue::update(double now) {
    std::erase_if(toasts_,
                  [&](const Toast& toast) { return toast.expires <= now; });
}

RunRefusal RunGate::request_run(std::string_view source) {
    if (trim(source).empty()) return {true, "Nothing to execute"};
    if (source.size() > kMaxInputBytes)
        return {true, "Text limit: 1 MiB."};
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true))
        return {true, "Already executing"};
    runs_.fetch_add(1);
    return {};
}

void sort_workspace_entries(std::vector<WorkspaceEntry>& entries) {
    std::stable_sort(entries.begin(), entries.end(),
                     [](const WorkspaceEntry& a, const WorkspaceEntry& b) {
                         if (a.is_dir != b.is_dir) return a.is_dir;
                         std::string an = lower(a.name);
                         std::string bn = lower(b.name);
                         if (an != bn) return an < bn;
                         return a.name < b.name;
                     });
}

std::vector<WorkspaceEntry> list_workspace(std::string_view path,
                                           std::string& error) {
    std::vector<WorkspaceEntry> entries;
    error.clear();
    std::error_code ec;
    std::filesystem::path root{std::string(path)};
    if (!std::filesystem::is_directory(root, ec)) {
        error = "Folder unavailable";
        return entries;
    }
    for (std::filesystem::directory_iterator it(root, ec), end;
         it != end && !ec; it.increment(ec)) {
        WorkspaceEntry entry;
        entry.name = it->path().filename().string();
        if (entry.name.empty() || entry.name[0] == '.') continue;
        entry.path = it->path().string();
        entry.is_dir = it->is_directory(ec);
        entry.size = entry.is_dir ? 0 : it->file_size(ec);
        entry.is_script = !entry.is_dir && is_script_file(entry.name);
        entries.push_back(std::move(entry));
        if (entries.size() >= 4096) break;
    }
    sort_workspace_entries(entries);
    return entries;
}

std::vector<WorkspaceEntry> filter_entries(
    const std::vector<WorkspaceEntry>& entries, std::string_view query,
    bool scripts_only) {
    std::string needle = lower(trim(query));
    std::vector<WorkspaceEntry> out;
    for (const WorkspaceEntry& entry : entries) {
        if (scripts_only && !entry.is_dir && !entry.is_script) continue;
        if (!needle.empty() &&
            lower(entry.name).find(needle) == std::string::npos)
            continue;
        out.push_back(entry);
    }
    return out;
}

WorkspaceBrowser::~WorkspaceBrowser() { stop(); }

void WorkspaceBrowser::set_root(std::string root) {
    std::lock_guard lock(mutex_);
    root_ = std::move(root);
}

uint64_t WorkspaceBrowser::request(std::string path) {
    uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        if (!root_.empty() && !is_within(root_, path)) path = root_;
        generation = ++generation_;
        pending_ = std::pair{generation, std::move(path)};
        if (!started_) {
            stopping_ = false;
            started_ = true;
            thread_ = std::thread(&WorkspaceBrowser::run, this);
        }
    }
    cv_.notify_one();
    return generation;
}

WorkspaceView WorkspaceBrowser::view() const {
    std::lock_guard lock(mutex_);
    return view_;
}

void WorkspaceBrowser::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!started_) return;
        stopping_ = true;
        pending_.reset();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    started_ = false;
    busy_.store(false);
}

void WorkspaceBrowser::run() {
    for (;;) {
        std::pair<uint64_t, std::string> job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return stopping_ || pending_.has_value(); });
            if (stopping_) return;
            job = *pending_;
            pending_.reset();
        }
        busy_.store(true);
        WorkspaceView next;
        next.path = job.second;
        next.generation = job.first;
        next.entries = list_workspace(job.second, next.error);
        next.ready = true;
        busy_.store(false);
        std::lock_guard lock(mutex_);
        if (!stopping_ && job.first == generation_)
            view_ = std::move(next);
    }
}

std::vector<SaveItem> plan_saves(const TabSet& tabs,
                                 std::string_view workspace,
                                 bool dirty_only) {
    std::vector<SaveItem> items;
    std::vector<std::string> used_paths;
    for (size_t i = 0; i < tabs.tabs().size(); ++i) {
        const Tab& tab = tabs.tabs()[i];
        if (dirty_only && !tab.dirty()) continue;
        std::string name = sanitize_file_name(tab.name, "script.lua");
        if (file_extension(name).empty()) name += ".lua";
        std::string path = tab.path;
        if (path.empty()) path = child_path(workspace, name);
        if (std::find(used_paths.begin(), used_paths.end(), path) !=
            used_paths.end()) {
            std::string stem = file_stem(path);
            std::string ext = file_extension(path);
            std::string folder = parent_path(path);
            for (int n = 2;; ++n) {
                std::string candidate_name =
                    stem + " (" + std::to_string(n) + ")" +
                    (ext.empty() ? "" : "." + ext);
                path = child_path(folder, candidate_name);
                if (std::find(used_paths.begin(), used_paths.end(), path) ==
                    used_paths.end())
                    break;
            }
        }
        used_paths.push_back(path);
        items.push_back({static_cast<int>(i), name, path, tab.buffer.text()});
    }
    return items;
}

std::string tab_failure(std::string_view name, std::string_view error) {
    std::string message = "could not save ";
    message += name.empty() ? "tab" : std::string(name);
    if (!error.empty()) {
        message += ": ";
        message += error;
    }
    return message;
}

std::string tab_file_name(std::string_view path) {
    return sanitize_file_name(file_name(path), "script.lua");
}

void Settings::clamp() {
    font_scale = clampf(font_scale, 0.7f, 1.8f);
    opacity = clampf(opacity, 0.4f, 1.0f);
    tab_width = std::clamp(tab_width, 2, 8);
}

std::string serialize_point(Point point) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f %.3f\n", point.x, point.y);
    return buf;
}

bool parse_point(std::string_view text, Point& out) {
    std::string clean = trim(text);
    size_t space = clean.find(' ');
    if (space == std::string::npos) return false;
    Point parsed;
    if (!parse_float(std::string_view(clean).substr(0, space), parsed.x))
        return false;
    if (!parse_float(trim(std::string_view(clean).substr(space + 1)),
                     parsed.y))
        return false;
    out = parsed;
    return true;
}

std::string serialize_tab_order(const std::vector<std::string>& order,
                                int active) {
    std::string out = "offset-tab-order 1\n";
    out += std::to_string(active);
    out += '\n';
    for (const std::string& key : order) write_field(out, key);
    return out;
}

bool parse_tab_order(std::string_view text, std::vector<std::string>& order,
                     int& active) {
    std::vector<std::string_view> lines = split_lines(text);
    if (lines.size() < 2 || lines[0] != "offset-tab-order 1") return false;
    int parsed_active = 0;
    if (!parse_int(trim(lines[1]), parsed_active)) return false;
    size_t pos = 0;
    for (int i = 0; i < 2; ++i) {
        size_t newline = text.find('\n', pos);
        if (newline == std::string_view::npos) return false;
        pos = newline + 1;
    }
    std::vector<std::string> parsed;
    while (pos < text.size()) {
        std::string key;
        if (!read_field(text, pos, key)) return false;
        parsed.push_back(std::move(key));
        if (parsed.size() > kMaxTabs) return false;
    }
    order = std::move(parsed);
    active = parsed_active;
    return true;
}

std::string serialize_tabs(const std::vector<TabSnapshot>& tabs, int active) {
    std::string out = "offset-tabs 1\n";
    out += std::to_string(active);
    out += '\n';
    out += std::to_string(tabs.size());
    out += '\n';
    for (const TabSnapshot& tab : tabs) {
        write_field(out, tab.name);
        write_field(out, tab.path);
        write_field(out, tab.dirty ? "1" : "0");
        write_field(out, tab.text);
    }
    return out;
}

bool parse_tabs(std::string_view text, std::vector<TabSnapshot>& tabs,
                int& active) {
    size_t pos = 0;
    auto next_line = [&]() -> std::optional<std::string_view> {
        size_t newline = text.find('\n', pos);
        if (newline == std::string_view::npos) return std::nullopt;
        std::string_view line = text.substr(pos, newline - pos);
        pos = newline + 1;
        return line;
    };
    auto header = next_line();
    if (!header || *header != "offset-tabs 1") return false;
    auto active_line = next_line();
    auto count_line = next_line();
    int parsed_active = 0;
    size_t count = 0;
    if (!active_line || !count_line ||
        !parse_int(trim(*active_line), parsed_active) ||
        !parse_size(trim(*count_line), count) || count > kMaxTabs)
        return false;
    std::vector<TabSnapshot> parsed;
    for (size_t i = 0; i < count; ++i) {
        TabSnapshot tab;
        std::string dirty;
        if (!read_field(text, pos, tab.name) ||
            !read_field(text, pos, tab.path) ||
            !read_field(text, pos, dirty) ||
            !read_field(text, pos, tab.text))
            return false;
        tab.dirty = dirty == "1";
        parsed.push_back(std::move(tab));
    }
    tabs = std::move(parsed);
    active = parsed_active;
    return true;
}

std::string serialize_settings(const Settings& settings) {
    Settings clean = settings;
    clean.clamp();
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "font_scale=%.3f\nopacity=%.3f\ntab_width=%d\n"
                  "line_numbers=%d\nsyntax_highlight=%d\n"
                  "show_console=%d\nshow_files=%d\n",
                  clean.font_scale, clean.opacity, clean.tab_width,
                  clean.line_numbers ? 1 : 0,
                  clean.syntax_highlight ? 1 : 0,
                  clean.show_console ? 1 : 0, clean.show_files ? 1 : 0);
    return buf;
}

bool parse_settings(std::string_view text, Settings& settings) {
    Settings parsed = settings;
    bool any = false;
    for (std::string_view line : split_lines(text)) {
        size_t equal = line.find('=');
        if (equal == std::string_view::npos) continue;
        std::string key = trim(line.substr(0, equal));
        std::string value = trim(line.substr(equal + 1));
        float number = 0.0f;
        int integer = 0;
        if (key == "font_scale" && parse_float(value, number)) {
            parsed.font_scale = number;
            any = true;
        } else if (key == "opacity" && parse_float(value, number)) {
            parsed.opacity = number;
            any = true;
        } else if (key == "tab_width" && parse_int(value, integer)) {
            parsed.tab_width = integer;
            any = true;
        } else if (key == "line_numbers" && parse_int(value, integer)) {
            parsed.line_numbers = integer != 0;
            any = true;
        } else if (key == "syntax_highlight" && parse_int(value, integer)) {
            parsed.syntax_highlight = integer != 0;
            any = true;
        } else if (key == "show_console" && parse_int(value, integer)) {
            parsed.show_console = integer != 0;
            any = true;
        } else if (key == "show_files" && parse_int(value, integer)) {
            parsed.show_files = integer != 0;
            any = true;
        }
    }
    if (!any) return false;
    parsed.clamp();
    settings = parsed;
    return true;
}

Event Event::pointer_event(Pointer pointer, float x, float y,
                           PointerSource source) {
    Event event;
    event.kind = Kind::Pointer;
    event.pointer = pointer;
    event.x = x;
    event.y = y;
    event.source = source;
    return event;
}

Event Event::scroll_event(float x, float y) {
    Event event;
    event.kind = Kind::Scroll;
    event.x = x;
    event.y = y;
    return event;
}

Event Event::key_event(Key key, bool down, int modifiers) {
    Event event;
    event.kind = Kind::Key;
    event.key = key;
    event.down = down;
    event.modifiers = modifiers;
    return event;
}

Event Event::edit_event(Edit edit, std::string text, int count) {
    Event event;
    event.kind = Kind::Edit;
    event.edit = edit;
    event.text = std::move(text);
    event.count = count;
    return event;
}

Event Event::action_event(EditorAction action) {
    Event event;
    event.kind = Kind::Action;
    event.action = action;
    return event;
}

Event Event::viewport_event(int width, int height, float density) {
    Event event;
    event.kind = Kind::Viewport;
    event.width = width;
    event.height = height;
    event.density = density;
    return event;
}

Event Event::clipboard_event(std::string text) {
    Event event;
    event.kind = Kind::Clipboard;
    event.text = std::move(text);
    return event;
}

Event Event::run_event(std::string source) {
    Event event;
    event.kind = Kind::Run;
    event.text = std::move(source);
    return event;
}

void EventQueue::push(Event event) {
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        if (!queue_.empty()) {
            Event& last = queue_.back();
            bool coalesce_pointer =
                event.kind == Event::Kind::Pointer &&
                last.kind == Event::Kind::Pointer &&
                event.pointer == Pointer::Move &&
                last.pointer == Pointer::Move;
            bool coalesce_scroll = event.kind == Event::Kind::Scroll &&
                                   last.kind == Event::Kind::Scroll;
            bool coalesce_viewport =
                event.kind == Event::Kind::Viewport &&
                last.kind == Event::Kind::Viewport;
            if (coalesce_pointer || coalesce_viewport) {
                last = std::move(event);
                cv_.notify_one();
                return;
            }
            if (coalesce_scroll) {
                last.x += event.x;
                last.y += event.y;
                cv_.notify_one();
                return;
            }
        }
        if (queue_.size() >= 1024) queue_.pop_front();
        queue_.push_back(std::move(event));
    }
    cv_.notify_one();
}

std::vector<Event> EventQueue::drain(size_t max_events) {
    std::lock_guard lock(mutex_);
    std::vector<Event> out;
    while (!queue_.empty() && out.size() < max_events) {
        out.push_back(std::move(queue_.front()));
        queue_.pop_front();
    }
    return out;
}

std::optional<Event> EventQueue::wait_pop(int timeout_ms) {
    std::unique_lock lock(mutex_);
    bool ready = cv_.wait_for(
        lock, std::chrono::milliseconds(std::max(0, timeout_ms)),
        [&] { return closed_ || !queue_.empty(); });
    if (!ready || queue_.empty()) return std::nullopt;
    Event event = std::move(queue_.front());
    queue_.pop_front();
    return event;
}

size_t EventQueue::size() const {
    std::lock_guard lock(mutex_);
    return queue_.size();
}

void EventQueue::clear() {
    std::lock_guard lock(mutex_);
    queue_.clear();
}

void EventQueue::close() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
}

bool EventQueue::closed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}

void EditorState::push_log(std::string tag, std::string message,
                           LogLevel level, double now) {
    logs.push(std::move(tag), std::move(message), level, now);
}

void EditorState::push_toast(std::string message, double now,
                             std::string icon) {
    toasts.push(std::move(message), std::move(icon), now);
}

RunRefusal EditorState::run_active(std::string& source_out,
                                   std::string& name_out) {
    source_out = tabs.active().buffer.text();
    name_out = tabs.active().name;
    return run_gate.request_run(source_out);
}

bool EditorState::apply_key(Key key, bool extend,
                            std::string* clipboard_out) {
    TextBuffer& buffer = tabs.active().buffer;
    buffer.set_tab_width(settings.tab_width);
    switch (key) {
        case Key::Left: buffer.move_left(extend); return true;
        case Key::Right: buffer.move_right(extend); return true;
        case Key::Up: buffer.move_up(extend); return true;
        case Key::Down: buffer.move_down(extend); return true;
        case Key::Home: buffer.move_home(extend); return true;
        case Key::End: buffer.move_end(extend); return true;
        case Key::PageUp: buffer.move_page(false, 24, extend); return true;
        case Key::PageDown: buffer.move_page(true, 24, extend); return true;
        case Key::Enter: return buffer.new_line();
        case Key::Tab:
            if (buffer.has_selection()) return buffer.indent_selection(false);
            return buffer.type(
                std::string(static_cast<size_t>(settings.tab_width), ' '));
        case Key::Delete: return buffer.delete_forward();
        case Key::Backspace: return buffer.backspace();
        case Key::SelectAll: buffer.select_all(); return true;
        case Key::Copy:
            if (clipboard_out) *clipboard_out = buffer.selected_text();
            clipboard.text = buffer.selected_text();
            clipboard.request(ClipWait::Copy);
            return true;
        case Key::Cut:
            if (clipboard_out) *clipboard_out = buffer.selected_text();
            clipboard.text = buffer.selected_text();
            clipboard.request(ClipWait::Copy);
            return buffer.backspace();
        case Key::Paste:
            clipboard.request(ClipWait::Paste);
            return true;
        case Key::Undo: return buffer.undo();
        case Key::Redo: return buffer.redo();
        case Key::WordLeft: buffer.move_word_left(extend); return true;
        case Key::WordRight: buffer.move_word_right(extend); return true;
        case Key::DeleteWordBefore: return buffer.delete_word_before();
        case Key::DeleteWordAfter: return buffer.delete_word_after();
        case Key::DuplicateLine: return buffer.duplicate_line();
        case Key::MoveLineUp: return buffer.move_line(false);
        case Key::MoveLineDown: return buffer.move_line(true);
        case Key::ToggleComment: return buffer.toggle_comment();
        case Key::Slash: return buffer.type("/");
        default: return false;
    }
}

bool EditorState::apply_edit(Edit edit, std::string_view text, int count) {
    TextBuffer& buffer = tabs.active().buffer;
    if (text.size() > kMaxInputBytes) return false;
    switch (edit) {
        case Edit::Commit:
            buffer.finish_composing();
            return buffer.type(text);
        case Edit::Composing:
            return buffer.replace_composing(text);
        case Edit::DeleteBefore: {
            bool changed = false;
            for (int i = 0; i < std::max(1, count); ++i)
                changed = buffer.backspace() || changed;
            return changed;
        }
        case Edit::DeleteAfter: {
            bool changed = false;
            for (int i = 0; i < std::max(1, count); ++i)
                changed = buffer.delete_forward() || changed;
            return changed;
        }
        case Edit::Paste:
            buffer.finish_composing();
            return buffer.type(text);
    }
    return false;
}

}
