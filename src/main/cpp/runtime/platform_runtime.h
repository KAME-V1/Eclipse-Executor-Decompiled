#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace r744 {

inline constexpr std::size_t kMaxMemoryRanges = 0x100000;
inline constexpr std::size_t kMaxUiTextSize = 0x100000;
inline constexpr std::size_t kMaxUiDocumentSize = 0x1000000;
inline constexpr std::size_t kMaxUiHeadingSize = 0x2000;
inline constexpr std::size_t kMaxImageInputSize = 0x1000000;
inline constexpr int kMaxImageSide = 4096;
inline constexpr std::size_t kMaxImagePixels = 0x400000;
inline constexpr std::size_t kResidentImageBudget = 0x4000000;

struct MemoryRange {
    uintptr_t begin = 0;
    uintptr_t end = 0;

    bool empty() const { return begin >= end; }
    std::size_t size() const {
        return empty() ? 0 : static_cast<std::size_t>(end - begin);
    }
    bool operator==(const MemoryRange&) const = default;
};

class MemoryView {
public:
    MemoryView() = default;
    explicit MemoryView(std::vector<MemoryRange> ranges);

    bool assign(std::vector<MemoryRange> ranges, std::string& error);
    bool contains(uintptr_t address, std::size_t size) const;
    bool copy(uintptr_t address, void* output, std::size_t size) const;

    template <typename T>
    bool read(uintptr_t address, T& value) const {
        return copy(address, &value, sizeof(T));
    }

    const std::vector<MemoryRange>& ranges() const { return ranges_; }
    bool empty() const { return ranges_.empty(); }
    void clear();
    void set_refreshable(bool refreshable) { refreshable_ = refreshable; }
    bool refreshable() const { return refreshable_; }

private:
    std::vector<MemoryRange> ranges_;
    bool refreshable_ = false;
};

enum class MapsAccess : int { Readable = 0, Writable = 1 };

bool parse_maps_snapshot(std::string_view maps, MapsAccess access,
                         MemoryView& view, std::string& error);
bool capture_readable_memory(MemoryView& view, std::string& error);
bool capture_writable_memory(MemoryView& view, std::string& error);
std::shared_ptr<const MemoryView> capture_cached_readable_memory(bool writable);
void invalidate_cached_memory();

bool class_name(uintptr_t instance, std::string_view& name,
                std::string& storage, const MemoryView* view = nullptr);
bool under_core_container(uintptr_t instance, const MemoryView& view);

struct GameAncestry {
    std::string class_name;
    std::string parent_class_name;
    uintptr_t parent = 0;
    bool under_core = false;
    bool valid = false;
};

bool game_ancestry(uintptr_t instance, const MemoryView& view,
                   GameAncestry& ancestry);

void set_console_sink(std::function<void(std::string_view)> sink);
void console_line(std::string_view line);

bool is_equivalent(const std::filesystem::path& left,
                   const std::filesystem::path& right);
bool remove_emptied(const std::filesystem::path& path);
bool move_across_filesystems(const std::filesystem::path& from,
                             const std::filesystem::path& to,
                             std::error_code& error,
                             std::size_t max_bytes = 0);

namespace dialog_json {

enum class Shape : int { Single = 0, List = 1 };

struct Document {
    std::string name;
    std::string uri;
    bool folder = false;
    std::map<std::string, std::string> strings;
    std::map<std::string, bool> booleans;
};

struct Documents {
    bool ok = false;
    std::vector<Document> items;
    std::string error;
};

void append_string(std::string& output, std::string_view text);
Documents parse_documents(std::string_view json, Shape shape);

}

namespace platform {

namespace jni {

void set_process_vm(void* vm);
void* process_vm();
void* attach_env(bool& attached);
void detach_env(bool attached);

class ThreadAttachment {
public:
    ThreadAttachment();
    ~ThreadAttachment();
    ThreadAttachment(const ThreadAttachment&) = delete;
    ThreadAttachment& operator=(const ThreadAttachment&) = delete;

    void* env() const { return env_; }
    explicit operator bool() const { return env_ != nullptr; }

private:
    void* env_ = nullptr;
    bool attached_ = false;
};

class GlobalRef {
public:
    GlobalRef() = default;
    explicit GlobalRef(void* ref) : ref_(ref) {}
    ~GlobalRef();
    GlobalRef(const GlobalRef&) = delete;
    GlobalRef& operator=(const GlobalRef&) = delete;
    GlobalRef(GlobalRef&& other) noexcept;
    GlobalRef& operator=(GlobalRef&& other) noexcept;

    void* get() const { return ref_; }
    void* release();
    void reset(void* ref = nullptr);
    explicit operator bool() const { return ref_ != nullptr; }

private:
    void* ref_ = nullptr;
};

bool clear_exception(void* env);
bool read_byte_array(void* env, void* array, std::string& output,
                     std::size_t max_size);
void* make_byte_array(void* env, std::string_view bytes);
GlobalRef find_class(void* env, const char* name);

}

enum class UiCommand : int {
    MessageBox = 11,
    OpenFile = 14,
    OpenFiles = 15,
    OpenFolder = 16,
    SaveFile = 17,
    DocumentName = 18,
    DocumentIsFile = 19,
    DocumentIsFolder = 20,
    DocumentDelete = 21,
    DocumentRead = 22,
    DocumentWrite = 23,
    DocumentAppend = 24,
    DocumentList = 25,
    DocumentMakeFolder = 26,
    DeviceReply = 27,
    DeviceMaterial = 28,
    DeviceInfo = 29,
};

bool ui_command_is_async(UiCommand command);
bool ui_command_is_output(UiCommand command);
bool ui_command_is_console(UiCommand command);

struct UiReply {
    uint8_t status = 2;
    std::string payload;

    bool ok() const { return status == 0; }
    bool pending() const { return status == 1; }
};

struct UiReceiver {
    std::function<void(UiReply)> deliver;
};

using UiBackendCommand = std::function<UiReply(UiCommand, std::string_view,
                                               std::string_view, int,
                                               uint64_t token)>;

struct Backend {
    UiBackendCommand command;
    std::function<bool(std::string_view, std::string&)> clipboard_write;
    std::function<bool(std::string&, std::string&)> clipboard_read;
    std::function<bool(bool&, std::string&)> focused;
    std::function<void(uint64_t)> cancel;
    std::function<bool(std::string_view, std::vector<int32_t>&, std::string&)>
        decode_image;
    std::function<bool(char32_t, float, std::string&, std::string&)> draw_emoji;
};

void set_backend(Backend backend);
void set_ui_observer(
    std::function<void(UiCommand, std::string_view, int)> observer);
void set_console_host(
    std::function<UiReply(UiCommand, std::string_view, std::string_view, int)>
        host);

UiReply ui_command(UiCommand command, std::string_view first,
                   std::string_view second, int flags);
uint64_t ui_token(std::string_view text);
bool ui_claim(uint64_t token, const UiReceiver& receiver);
void ui_reply(uint64_t token, UiReply reply);
void ui_cancel(uint64_t token);
std::size_t ui_pending_count();
void ui_reset();

bool clipboard_write(std::string_view text, std::string& error);
bool clipboard_read(std::string& text, std::string& error);
bool ui_focused(bool& focused, std::string& error);

struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;
    std::size_t charged_bytes = 0;
};

bool decode_image(std::string_view bytes,
                  std::shared_ptr<const DecodedImage>& image,
                  std::string& error);
std::size_t resident_image_bytes();
void clear_resident_images();

bool draw_emoji(char32_t codepoint, float size_px, std::string& buffer,
                std::string& error);

}

namespace security {

struct Value {
    uintptr_t payload = 0;
    uint32_t extra = 0;
    int type = 0;
};

inline constexpr int kValueTypeUserdata = 8;

struct ClassFlags {
    std::string_view name;
    bool blacklisted = false;
    bool has_blocked_members = false;
    bool is_datamodel = false;
};

void set_instance_tag(uint8_t tag);
uint8_t instance_tag();
bool fast_userdata_flags(uintptr_t userdata, ClassFlags& flags,
                         const MemoryView* view = nullptr);
bool userdata_blacklisted(const Value& value,
                          const MemoryView* view = nullptr);
bool object_blacklisted(uintptr_t instance,
                        const MemoryView* view = nullptr);
void clear_class_cache();

void set_instance_class_resolver(
    std::function<bool(uintptr_t, std::string&)> resolver);

bool class_blacklisted(std::string_view name);
bool class_has_blocked_members(std::string_view name);
bool member_blocked(std::string_view class_name, std::string_view member);
bool cclosure_name_blocked(std::string_view name);
bool is_blocked_cdebugname(uintptr_t name_address,
                           const MemoryView* view = nullptr);

class CallbackTable {
public:
    CallbackTable() = default;
    explicit CallbackTable(std::vector<uintptr_t> entries)
        : entries_(std::move(entries)) {}

    void add(uintptr_t entry);
    bool contains(uintptr_t entry) const;
    std::size_t size() const { return entries_.size(); }
    void clear() { entries_.clear(); }

private:
    std::vector<uintptr_t> entries_;
};

void taint_closure(uintptr_t closure);
void taint_proto(uintptr_t proto);
void taint_thread(uintptr_t thread);
bool is_closure_tainted(uintptr_t closure);
bool is_proto_tainted(uintptr_t proto);
bool is_thread_tainted(uintptr_t thread);
bool has_taints();
void clear_taints();
int lookup_kind(std::string_view class_name, std::string_view member,
                uint64_t flags);

void set_dispatch_depth(int depth);
int dispatch_depth();
bool register_engine_bridge(uintptr_t bridge);
bool is_engine_bridge(uintptr_t bridge);
void clear_engine_bridges();

}

}
