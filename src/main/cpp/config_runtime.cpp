#include "config_runtime.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <set>
#include <utility>

namespace r744::config {
namespace {

constexpr std::size_t kMaxInputBytes = 1024 * 1024;
constexpr int kMaxDepth = 32;

struct Value {
    enum class Type { Null, Bool, Int, Double, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    int64_t integer = 0;
    double number = 0.0;
    std::string string;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object;

    const Value* find(std::string_view key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& [name, value] : object)
            if (name == key) return &value;
        return nullptr;
    }
};

class Parser {
  public:
    explicit Parser(std::string_view input) : input_(input) {}

    bool parse(Value& out, std::string& error) {
        if (input_.size() > kMaxInputBytes) {
            error = "input exceeds 1 MiB limit";
            return false;
        }
        if (input_.substr(0, 3) == "\xef\xbb\xbf") pos_ = 3;
        skip_space();
        if (!parse_value(out, 0)) {
            error = error_ + " at byte " + std::to_string(pos_);
            return false;
        }
        skip_space();
        if (pos_ != input_.size()) {
            error = "trailing data at byte " + std::to_string(pos_);
            return false;
        }
        return true;
    }

  private:
    std::string_view input_;
    std::size_t pos_ = 0;
    std::string error_ = "invalid JSON";

    bool fail(const char* message) {
        error_ = message;
        return false;
    }

    char peek() const {
        return pos_ < input_.size() ? input_[pos_] : '\0';
    }

    void skip_space() {
        while (pos_ < input_.size() &&
               (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                input_[pos_] == '\n' || input_[pos_] == '\r'))
            ++pos_;
    }

    bool consume(std::string_view literal) {
        if (input_.substr(pos_, literal.size()) != literal) return false;
        pos_ += literal.size();
        return true;
    }

    bool parse_value(Value& out, int depth) {
        if (depth > kMaxDepth) return fail("nesting too deep");
        skip_space();
        switch (peek()) {
            case '{': return parse_object(out, depth);
            case '[': return parse_array(out, depth);
            case '"':
                out.type = Value::Type::String;
                return parse_string(out.string);
            case 't':
                if (!consume("true")) return fail("invalid literal");
                out.type = Value::Type::Bool;
                out.boolean = true;
                return true;
            case 'f':
                if (!consume("false")) return fail("invalid literal");
                out.type = Value::Type::Bool;
                out.boolean = false;
                return true;
            case 'n':
                if (!consume("null")) return fail("invalid literal");
                out.type = Value::Type::Null;
                return true;
            default:
                return parse_number(out);
        }
    }

    bool parse_object(Value& out, int depth) {
        out.type = Value::Type::Object;
        ++pos_;
        skip_space();
        if (peek() == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip_space();
            if (peek() != '"') return fail("expected object key");
            std::string key;
            if (!parse_string(key)) return false;
            if (out.find(key)) return fail("duplicate object key");
            skip_space();
            if (peek() != ':') return fail("expected ':' in object");
            ++pos_;
            Value value;
            if (!parse_value(value, depth + 1)) return false;
            out.object.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or '}' in object");
        }
    }

    bool parse_array(Value& out, int depth) {
        out.type = Value::Type::Array;
        ++pos_;
        skip_space();
        if (peek() == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            Value value;
            if (!parse_value(value, depth + 1)) return false;
            out.array.push_back(std::move(value));
            skip_space();
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or ']' in array");
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > input_.size()) return fail("truncated \\u escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            char c = input_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out += static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out += static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out += static_cast<uint32_t>(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        return true;
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xc0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xe0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (cp & 0x3f));
        }
    }

    bool parse_string(std::string& out) {
        ++pos_;
        out.clear();
        while (pos_ < input_.size()) {
            unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') {
                out += static_cast<char>(c);
                continue;
            }
            if (pos_ >= input_.size()) break;
            char esc = input_[pos_++];
            switch (esc) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!parse_hex4(cp)) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (input_.substr(pos_, 2) != "\\u")
                            return fail("lone high surrogate in string");
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parse_hex4(low)) return false;
                        if (low < 0xdc00 || low > 0xdfff)
                            return fail("invalid low surrogate in string");
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                        return fail("lone low surrogate in string");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("invalid string escape");
            }
        }
        return fail("unterminated string");
    }

    bool parse_number(Value& out) {
        std::size_t start = pos_;
        if (peek() == '-') ++pos_;
        if (peek() == '0') {
            ++pos_;
        } else if (std::isdigit(static_cast<unsigned char>(peek()))) {
            while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_;
        } else {
            return fail("invalid value");
        }
        bool integral = true;
        if (peek() == '.') {
            integral = false;
            ++pos_;
            if (!std::isdigit(static_cast<unsigned char>(peek())))
                return fail("invalid number fraction");
            while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_;
        }
        if (peek() == 'e' || peek() == 'E') {
            integral = false;
            ++pos_;
            if (peek() == '+' || peek() == '-') ++pos_;
            if (!std::isdigit(static_cast<unsigned char>(peek())))
                return fail("invalid number exponent");
            while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_;
        }
        std::string text(input_.substr(start, pos_ - start));
        try {
            if (integral) {
                std::size_t used = 0;
                long long value = std::stoll(text, &used);
                if (used != text.size()) return fail("invalid number");
                out.type = Value::Type::Int;
                out.integer = value;
                out.number = static_cast<double>(value);
            } else {
                out.type = Value::Type::Double;
                out.number = std::stod(text);
                if (!std::isfinite(out.number)) return fail("number out of range");
            }
        } catch (...) {
            return fail("number out of range");
        }
        return true;
    }
};

bool is_lower_hex(std::string_view text, std::size_t length) {
    if (text.size() != length) return false;
    return std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool is_identifier(std::string_view text) {
    if (text.empty()) return false;
    auto first = [](char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$';
    };
    if (!first(text.front())) return false;
    return std::all_of(text.begin() + 1, text.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
    });
}

bool is_dotted_name(std::string_view text, bool require_dot) {
    if (text.empty() || text.front() == '.' || text.back() == '.') return false;
    bool saw_dot = false;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t dot = text.find('.', start);
        std::string_view segment =
            text.substr(start, dot == std::string_view::npos
                                   ? std::string_view::npos
                                   : dot - start);
        if (!is_identifier(segment)) return false;
        if (dot == std::string_view::npos) break;
        saw_dot = true;
        start = dot + 1;
    }
    return !require_dot || saw_dot;
}

bool is_token(std::string_view text) {
    if (text.empty() || text.size() > 128) return false;
    return std::all_of(text.begin(), text.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '-' ||
               c == '_' || c == '.';
    });
}

bool is_basename_with_suffix(std::string_view text, std::string_view suffix) {
    if (text.size() <= suffix.size() ||
        text.substr(text.size() - suffix.size()) != suffix)
        return false;
    if (text.find('/') != std::string_view::npos ||
        text.find('\\') != std::string_view::npos ||
        text.find("..") != std::string_view::npos)
        return false;
    return is_token(text);
}

bool is_version(std::string_view text) {
    int segments = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t dot = text.find('.', start);
        std::string_view segment =
            text.substr(start, dot == std::string_view::npos
                                   ? std::string_view::npos
                                   : dot - start);
        if (segment.empty() || segment.size() > 9 ||
            !std::all_of(segment.begin(), segment.end(), [](char c) {
                return std::isdigit(static_cast<unsigned char>(c));
            }))
            return false;
        ++segments;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return segments >= 2 && segments <= 4;
}

struct Fields {
    const Value& root;
    std::string source;
    std::set<std::string> known;
    std::string error;

    bool fail(std::string message) {
        if (error.empty()) error = source + ": " + std::move(message);
        return false;
    }

    const Value* required(const char* key) {
        known.insert(key);
        const Value* value = root.find(key);
        if (!value) fail(std::string("missing required field \"") + key + "\"");
        return value;
    }

    const Value* optional(const char* key) {
        known.insert(key);
        return root.find(key);
    }

    bool string_field(const char* key, std::string& out, bool required_field) {
        const Value* value = required_field ? required(key) : optional(key);
        if (!value) return !required_field;
        if (value->type != Value::Type::String)
            return fail(std::string("field \"") + key + "\" must be a string");
        out = value->string;
        return true;
    }

    bool bool_field(const char* key, bool& out, bool required_field) {
        const Value* value = required_field ? required(key) : optional(key);
        if (!value) return !required_field;
        if (value->type != Value::Type::Bool)
            return fail(std::string("field \"") + key + "\" must be a boolean");
        out = value->boolean;
        return true;
    }

    bool int_field(const char* key, int64_t& out) {
        const Value* value = required(key);
        if (!value) return false;
        if (value->type != Value::Type::Int)
            return fail(std::string("field \"") + key + "\" must be an integer");
        out = value->integer;
        return true;
    }

    bool check(const char* key, bool valid, const char* expectation) {
        if (valid) return true;
        return fail(std::string("field \"") + key + "\" must be " + expectation);
    }

    std::vector<std::string> unknown() const {
        std::vector<std::string> out;
        for (const auto& [name, value] : root.object)
            if (!known.count(name)) out.push_back(name);
        return out;
    }
};

bool parse_root(std::string_view json, const char* source, Value& root,
                std::string& error) {
    if (json.empty()) {
        error = std::string(source) + ": empty input";
        return false;
    }
    Parser parser(json);
    if (!parser.parse(root, error)) {
        error = std::string(source) + ": " + error;
        return false;
    }
    if (root.type != Value::Type::Object) {
        error = std::string(source) + ": root must be a JSON object";
        return false;
    }
    return true;
}

bool parse_logging(const Value& value, LoggingConfig& out, std::string& error,
                   std::vector<std::string>& unknown) {
    if (value.type != Value::Type::Object) {
        error = "config.json: field \"logging\" must be an object";
        return false;
    }
    out.present = true;
    Fields fields{value, "config.json", {}, ""};
    bool ok = fields.string_field("configuration", out.configuration, false) &&
              fields.bool_field("debug", out.debug, false) &&
              fields.string_field("profile", out.profile, false);
    if (ok)
        ok = fields.check("logging.configuration", is_token(out.configuration),
                          "a non-empty token") &&
             fields.check("logging.profile", is_token(out.profile),
                          "a non-empty token");
    if (!ok) {
        error = fields.error;
        return false;
    }
    for (const std::string& name : fields.unknown())
        unknown.push_back("logging." + name);
    return true;
}

bool parse_hash_map(Fields& fields, const char* key,
                    std::map<std::string, std::string>& out) {
    const Value* value = fields.required(key);
    if (!value) return false;
    if (value->type != Value::Type::Object || value->object.empty())
        return fields.fail(std::string("field \"") + key +
                           "\" must be a non-empty object");
    for (const auto& [name, hash] : value->object) {
        if (!is_basename_with_suffix(name, ".apk"))
            return fields.fail(std::string("field \"") + key +
                               "\" keys must be .apk file names");
        if (hash.type != Value::Type::String ||
            !is_lower_hex(hash.string, 64))
            return fields.fail(std::string("field \"") + key + "." + name +
                               "\" must be a 64-character lowercase hex SHA-256");
        out[name] = hash.string;
    }
    return true;
}

std::string json_escape(std::string_view text) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += hex[c >> 4];
                    out += hex[c & 0xf];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
    return out;
}

std::string hash_map_json(const std::map<std::string, std::string>& map) {
    std::string out = "{";
    bool first = true;
    for (const auto& [name, hash] : map) {
        if (!first) out += ',';
        first = false;
        out += json_escape(name) + ":" + json_escape(hash);
    }
    out += '}';
    return out;
}

std::mutex g_mutex;
std::optional<Config> g_config;
std::optional<ClientProfile> g_profile;

}

const char* to_string(Mode mode) {
    switch (mode) {
        case Mode::Disabled: return "disabled";
        case Mode::Preflight: return "preflight";
        case Mode::Owned: return "owned";
        case Mode::Engine: return "engine";
    }
    return "disabled";
}

std::optional<Mode> mode_from_string(std::string_view name) {
    if (name == "disabled") return Mode::Disabled;
    if (name == "preflight") return Mode::Preflight;
    if (name == "owned") return Mode::Owned;
    if (name == "engine") return Mode::Engine;
    return std::nullopt;
}

ConfigResult parse_config(std::string_view json) {
    ConfigResult result;
    Value root;
    if (!parse_root(json, "config.json", root, result.error)) return result;

    Config& config = result.config;
    Fields fields{root, "config.json", {}, ""};
    std::string mode_name;
    bool ok = fields.string_field("run", config.run, true) &&
              fields.string_field("mode", mode_name, true) &&
              fields.bool_field("emulator_confirmed",
                                config.emulator_confirmed, true) &&
              fields.bool_field("runtime_allowed", config.runtime_allowed,
                                true) &&
              fields.bool_field("interactive", config.interactive, false) &&
              fields.bool_field("dev_executor", config.dev_executor, false) &&
              fields.string_field("game_orientation", config.game_orientation,
                                  false);
    if (ok) {
        std::optional<Mode> mode = mode_from_string(mode_name);
        ok = fields.check("run", is_lower_hex(config.run, 32),
                          "a 32-character lowercase hex string") &&
             fields.check("mode", mode.has_value(),
                          "one of disabled/preflight/owned/engine") &&
             fields.check("game_orientation",
                          is_token(config.game_orientation),
                          "a non-empty token");
        if (mode) config.mode = *mode;
    }
    const Value* logging = fields.optional("logging");
    if (ok && logging)
        ok = parse_logging(*logging, config.logging, fields.error,
                           config.unknown_fields);
    if (!ok) {
        result.error = fields.error;
        return result;
    }
    std::vector<std::string> unknown = fields.unknown();
    config.unknown_fields.insert(config.unknown_fields.end(), unknown.begin(),
                                 unknown.end());
    result.ok = true;
    return result;
}

ClientProfileResult parse_client_profile(std::string_view json) {
    ClientProfileResult result;
    Value root;
    if (!parse_root(json, "client-profile.json", root, result.error))
        return result;

    ClientProfile& profile = result.profile;
    Fields fields{root, "client-profile.json", {}, ""};
    bool ok =
        fields.string_field("version", profile.version, true) &&
        fields.int_field("version_code", profile.version_code) &&
        fields.int_field("minimum_android_api", profile.minimum_android_api) &&
        fields.string_field("package", profile.package, true) &&
        fields.string_field("abi", profile.abi, true) &&
        fields.string_field("native_profile_name",
                            profile.native_profile_name, true) &&
        fields.string_field("engine_library", profile.engine_library, true) &&
        fields.string_field("native_build_id", profile.native_build_id, true) &&
        fields.string_field("native_elf_sha256", profile.native_elf_sha256,
                            true) &&
        fields.string_field("compiler_vendor", profile.compiler_vendor, true) &&
        fields.string_field("main_activity", profile.main_activity, true) &&
        fields.string_field("session_owner_class",
                            profile.session_owner_class, true) &&
        fields.string_field("session_owner_factory",
                            profile.session_owner_factory, true) &&
        fields.string_field("session_controller_getter",
                            profile.session_controller_getter, true) &&
        fields.string_field("session_instance_field",
                            profile.session_instance_field, true) &&
        fields.string_field("session_cancel_exit",
                            profile.session_cancel_exit, true) &&
        fields.string_field("session_schedule_exit",
                            profile.session_schedule_exit, true) &&
        parse_hash_map(fields, "apk_input_sha256", profile.apk_input_sha256) &&
        parse_hash_map(fields, "split_apk_input_sha256",
                       profile.split_apk_input_sha256) &&
        fields.string_field("packaging", profile.packaging, true) &&
        fields.string_field("universal_apk", profile.universal_apk, true) &&
        fields.string_field("base_apk", profile.base_apk, true) &&
        fields.string_field("native_split_apk", profile.native_split_apk, true);
    if (ok) {
        ok = fields.check("version", is_version(profile.version),
                          "a dotted numeric version") &&
             fields.check("version_code", profile.version_code > 0,
                          "a positive integer") &&
             fields.check("minimum_android_api",
                          profile.minimum_android_api >= 1 &&
                              profile.minimum_android_api <= 100,
                          "an Android API level between 1 and 100") &&
             fields.check("package", is_dotted_name(profile.package, true),
                          "a dotted package name") &&
             fields.check("abi", is_token(profile.abi), "a non-empty token") &&
             fields.check("native_profile_name",
                          is_token(profile.native_profile_name),
                          "a non-empty token") &&
             fields.check("engine_library",
                          is_basename_with_suffix(profile.engine_library,
                                                  ".so"),
                          "a .so file name") &&
             fields.check("native_build_id",
                          is_lower_hex(profile.native_build_id, 40),
                          "a 40-character lowercase hex build id") &&
             fields.check("native_elf_sha256",
                          is_lower_hex(profile.native_elf_sha256, 64),
                          "a 64-character lowercase hex SHA-256") &&
             fields.check("compiler_vendor",
                          !profile.compiler_vendor.empty() &&
                              profile.compiler_vendor.front() != '/' &&
                              profile.compiler_vendor.find("..") ==
                                  std::string::npos,
                          "a relative vendor path") &&
             fields.check("main_activity",
                          is_dotted_name(profile.main_activity, true),
                          "a dotted class name") &&
             fields.check("session_owner_class",
                          is_dotted_name(profile.session_owner_class, false),
                          "a class name") &&
             fields.check("session_owner_factory",
                          is_identifier(profile.session_owner_factory),
                          "a Java method name") &&
             fields.check("session_controller_getter",
                          is_identifier(profile.session_controller_getter),
                          "a Java method name") &&
             fields.check("session_instance_field",
                          is_identifier(profile.session_instance_field),
                          "a Java field name") &&
             fields.check("session_cancel_exit",
                          is_identifier(profile.session_cancel_exit),
                          "a Java method name") &&
             fields.check("session_schedule_exit",
                          is_identifier(profile.session_schedule_exit),
                          "a Java method name") &&
             fields.check("packaging", profile.packaging == "split",
                          "\"split\"") &&
             fields.check("universal_apk",
                          is_basename_with_suffix(profile.universal_apk,
                                                  ".apk"),
                          "an .apk file name") &&
             fields.check("base_apk",
                          is_basename_with_suffix(profile.base_apk, ".apk"),
                          "an .apk file name") &&
             fields.check("native_split_apk",
                          is_basename_with_suffix(profile.native_split_apk,
                                                  ".apk"),
                          "an .apk file name");
    }
    if (!ok) {
        result.error = fields.error;
        return result;
    }
    profile.unknown_fields = fields.unknown();
    result.ok = true;
    return result;
}

std::optional<std::string> ClientProfile::setting(std::string_view key) const {
    if (key == "version") return version;
    if (key == "package") return package;
    if (key == "abi") return abi;
    if (key == "native_profile_name") return native_profile_name;
    if (key == "engine_library") return engine_library;
    if (key == "native_build_id") return native_build_id;
    if (key == "native_elf_sha256") return native_elf_sha256;
    if (key == "compiler_vendor") return compiler_vendor;
    if (key == "main_activity") return main_activity;
    if (key == "session_owner_class") return session_owner_class;
    if (key == "session_owner_factory") return session_owner_factory;
    if (key == "session_controller_getter") return session_controller_getter;
    if (key == "session_instance_field") return session_instance_field;
    if (key == "session_cancel_exit") return session_cancel_exit;
    if (key == "session_schedule_exit") return session_schedule_exit;
    if (key == "packaging") return packaging;
    if (key == "universal_apk") return universal_apk;
    if (key == "base_apk") return base_apk;
    if (key == "native_split_apk") return native_split_apk;
    return std::nullopt;
}

Validation validate(const Config& config, const ClientProfile& profile) {
    Validation validation;
    auto error = [&validation](std::string message) {
        validation.errors.push_back(std::move(message));
    };

    if (profile.abi != profile.native_profile_name)
        error("client-profile.json: abi and native_profile_name differ");
    std::string package_prefix = profile.package + ".";
    if (profile.main_activity.rfind(package_prefix, 0) != 0)
        error("client-profile.json: main_activity is outside package");
    if (profile.apk_input_sha256 != profile.split_apk_input_sha256)
        error("client-profile.json: apk_input_sha256 and "
              "split_apk_input_sha256 differ");
    for (const std::string& name : {profile.base_apk, profile.native_split_apk}) {
        if (!profile.apk_input_sha256.count(name))
            error("client-profile.json: no input hash for " + name);
    }
    if (profile.base_apk == profile.native_split_apk ||
        profile.base_apk == profile.universal_apk ||
        profile.native_split_apk == profile.universal_apk)
        error("client-profile.json: apk file names must be distinct");
    if (profile.native_split_apk.find("arm64") == std::string::npos &&
        profile.abi == "arm64-v8a")
        validation.warnings.push_back(
            "client-profile.json: native_split_apk does not name the arm64 "
            "split");

    if (config.mode == Mode::Engine && !config.emulator_confirmed)
        validation.warnings.push_back(
            "config.json: engine mode without emulator_confirmed; engine "
            "gate stays closed");
    if (config.mode == Mode::Engine && !config.interactive)
        validation.warnings.push_back(
            "config.json: engine mode without interactive; engine gate "
            "stays closed");
    if (config.dev_executor && !config.interactive)
        validation.warnings.push_back(
            "config.json: dev_executor is set but interactive is false");
    for (const std::string& name : config.unknown_fields)
        validation.warnings.push_back("config.json: unknown field \"" + name +
                                      "\" ignored");
    for (const std::string& name : profile.unknown_fields)
        validation.warnings.push_back("client-profile.json: unknown field \"" +
                                      name + "\" ignored");
    return validation;
}

bool matches_pinned_build(const ClientProfile& profile,
                          std::string_view expected_build_id) {
    return !expected_build_id.empty() &&
           profile.native_build_id == expected_build_id;
}

std::array<std::string, 4> configuration_fields(const Config& config) {
    return {config.run, to_string(config.mode),
            config.runtime_allowed ? "1" : "0",
            config.emulator_confirmed ? "1" : "0"};
}

std::string to_json(const Config& config) {
    std::string out = "{\"run\":" + json_escape(config.run) +
                      ",\"mode\":" + json_escape(to_string(config.mode)) +
                      ",\"emulator_confirmed\":" +
                      (config.emulator_confirmed ? "true" : "false") +
                      ",\"runtime_allowed\":" +
                      (config.runtime_allowed ? "true" : "false") +
                      ",\"interactive\":" +
                      (config.interactive ? "true" : "false") +
                      ",\"dev_executor\":" +
                      (config.dev_executor ? "true" : "false") +
                      ",\"game_orientation\":" +
                      json_escape(config.game_orientation);
    if (config.logging.present) {
        out += ",\"logging\":{\"configuration\":" +
               json_escape(config.logging.configuration) + ",\"debug\":" +
               (config.logging.debug ? "true" : "false") + ",\"profile\":" +
               json_escape(config.logging.profile) + "}";
    }
    out += '}';
    return out;
}

std::string to_json(const ClientProfile& profile) {
    return "{\"version\":" + json_escape(profile.version) +
           ",\"version_code\":" + std::to_string(profile.version_code) +
           ",\"minimum_android_api\":" +
           std::to_string(profile.minimum_android_api) +
           ",\"package\":" + json_escape(profile.package) +
           ",\"abi\":" + json_escape(profile.abi) +
           ",\"native_profile_name\":" +
           json_escape(profile.native_profile_name) +
           ",\"engine_library\":" + json_escape(profile.engine_library) +
           ",\"native_build_id\":" + json_escape(profile.native_build_id) +
           ",\"native_elf_sha256\":" + json_escape(profile.native_elf_sha256) +
           ",\"compiler_vendor\":" + json_escape(profile.compiler_vendor) +
           ",\"main_activity\":" + json_escape(profile.main_activity) +
           ",\"session_owner_class\":" +
           json_escape(profile.session_owner_class) +
           ",\"session_owner_factory\":" +
           json_escape(profile.session_owner_factory) +
           ",\"session_controller_getter\":" +
           json_escape(profile.session_controller_getter) +
           ",\"session_instance_field\":" +
           json_escape(profile.session_instance_field) +
           ",\"session_cancel_exit\":" +
           json_escape(profile.session_cancel_exit) +
           ",\"session_schedule_exit\":" +
           json_escape(profile.session_schedule_exit) +
           ",\"apk_input_sha256\":" + hash_map_json(profile.apk_input_sha256) +
           ",\"split_apk_input_sha256\":" +
           hash_map_json(profile.split_apk_input_sha256) +
           ",\"packaging\":" + json_escape(profile.packaging) +
           ",\"universal_apk\":" + json_escape(profile.universal_apk) +
           ",\"base_apk\":" + json_escape(profile.base_apk) +
           ",\"native_split_apk\":" + json_escape(profile.native_split_apk) +
           '}';
}

bool configure(std::string_view config_json, std::string_view profile_json,
               std::string& error) {
    ConfigResult config = parse_config(config_json);
    if (!config.ok) {
        error = config.error;
        return false;
    }
    ClientProfileResult profile = parse_client_profile(profile_json);
    if (!profile.ok) {
        error = profile.error;
        return false;
    }
    Validation validation = validate(config.config, profile.profile);
    if (!validation.ok()) {
        error = validation.errors.front();
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_config = std::move(config.config);
    g_profile = std::move(profile.profile);
    error.clear();
    return true;
}

bool configured() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_config.has_value() && g_profile.has_value();
}

std::optional<Config> current_config() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_config;
}

std::optional<ClientProfile> current_client_profile() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_profile;
}

void reset() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_config.reset();
    g_profile.reset();
}

}
