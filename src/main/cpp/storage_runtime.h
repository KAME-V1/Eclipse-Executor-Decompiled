#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace r744::storage {

inline constexpr std::size_t kMaxFileBytes = 64u * 1024u * 1024u;
inline constexpr std::size_t kMaxDocumentBytes = 16u * 1024u * 1024u;
inline constexpr std::size_t kMaxListEntries = 10000;
inline constexpr std::size_t kMaxPathBytes = 4096;
inline constexpr std::size_t kMaxCustomAssets = 1024;
inline constexpr std::size_t kDefaultQueueCapacity = 64;

inline constexpr int kOpMessageBox = 11;
inline constexpr int kOpOpenFileDialog = 14;
inline constexpr int kOpOpenFilesDialog = 15;
inline constexpr int kOpOpenFolderDialog = 16;
inline constexpr int kOpSaveFileDialog = 17;
inline constexpr int kOpDocumentName = 18;
inline constexpr int kOpDocumentIsFile = 19;
inline constexpr int kOpDocumentIsFolder = 20;
inline constexpr int kOpDocumentDelete = 21;
inline constexpr int kOpDocumentRead = 22;
inline constexpr int kOpDocumentWrite = 23;
inline constexpr int kOpDocumentAppend = 24;
inline constexpr int kOpDocumentList = 25;
inline constexpr int kOpDocumentMakeFolder = 26;

bool normalize_relative(std::string_view path, std::string& out,
                        std::string& error, bool allow_root = false);
bool dangerous_extension(std::string_view path);

struct Entry {
    std::string relative_path;
    std::string name;
    bool folder = false;
    uint64_t size = 0;
};

enum class Kind { Missing, File, Folder, Other };

struct ResolvedPath {
    std::string relative;
    std::string absolute;
};

class Workspace {
public:
    Workspace();
    ~Workspace();

    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;

    bool configure(std::string_view root, std::string& error);
    bool configured() const;
    std::string root() const;

    bool resolve(std::string_view path, ResolvedPath& out, std::string& error,
                 bool allow_root = false) const;
    bool read(std::string_view path, std::string& out, std::string& error) const;
    bool write(std::string_view path, std::string_view data, bool append,
               std::string& error) const;
    bool list(std::string_view path, std::vector<Entry>& out, std::string& error,
              bool recursive = false) const;
    bool kind(std::string_view path, Kind& out, std::string& error) const;
    bool is_file(std::string_view path) const;
    bool is_folder(std::string_view path) const;
    bool make_folder(std::string_view path, std::string& error) const;
    bool remove_file(std::string_view path, std::string& error) const;
    bool remove_folder(std::string_view path, std::string& error) const;
    bool rename(std::string_view from, std::string_view to,
                std::string& error) const;
    bool file_size(std::string_view path, uint64_t& out, std::string& error) const;

    bool custom_asset(std::string_view path, std::string& url,
                      std::string& error);
    bool resolve_custom_asset(std::string_view url, std::string& absolute_path,
                              std::string& error) const;
    std::size_t custom_asset_count() const;
    void clear_custom_assets();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

std::shared_ptr<Workspace> shared_workspace();
Workspace& workspace();
bool configure_workspace(std::string_view root, std::string& error);

struct FileResult {
    bool ok = false;
    std::string data;
    std::string chunkname;
    std::vector<Entry> entries;
    std::string error;
};

class FileService {
public:
    explicit FileService(std::shared_ptr<Workspace> workspace,
                         unsigned workers = 1,
                         std::size_t queue_capacity = kDefaultQueueCapacity);
    ~FileService();

    FileService(const FileService&) = delete;
    FileService& operator=(const FileService&) = delete;

    std::future<FileResult> read_async(std::string path);
    std::future<FileResult> write_async(std::string path, std::string data,
                                        bool append = false);
    std::future<FileResult> append_async(std::string path, std::string data);
    std::future<FileResult> load_async(std::string path);
    std::future<FileResult> list_async(std::string path, bool recursive = false);
    std::future<FileResult> submit(std::function<FileResult()> work);

    std::size_t queued() const;
    void shutdown();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

FileService& file_service();

struct UiReply {
    int status = 2;
    std::string payload;
};

using UiSend = std::function<bool(int op, std::string_view content,
                                  std::string_view heading, int flags,
                                  uint64_t token, UiReply& immediate,
                                  std::string& error)>;
using UiCancel = std::function<void(uint64_t token)>;

enum class DialogKind {
    OpenFile = kOpOpenFileDialog,
    OpenFiles = kOpOpenFilesDialog,
    OpenFolder = kOpOpenFolderDialog,
    SaveFile = kOpSaveFileDialog,
};

struct DialogOptions {
    std::string title;
    std::string default_path;
    std::string suggested_name;
    std::string default_extension;
    std::vector<std::string> extension_filter;
    std::string content;
};

struct DialogItem {
    std::string uri;
    std::string name;
    bool folder = false;
};

struct DialogResult {
    bool ok = false;
    bool cancelled = false;
    std::vector<DialogItem> items;
    std::string error;
};

struct MessageBoxResult {
    bool ok = false;
    int choice = 0;
    std::string error;
};

struct DocumentResult {
    bool ok = false;
    std::string data;
    std::vector<DialogItem> items;
    std::string error;
};

class DialogService {
public:
    DialogService();
    ~DialogService();

    DialogService(const DialogService&) = delete;
    DialogService& operator=(const DialogService&) = delete;

    void set_transport(UiSend send, UiCancel cancel);
    bool transport_ready() const;

    std::future<DialogResult> dialog_async(DialogKind kind, DialogOptions options);
    std::future<DialogResult> open_file_async(DialogOptions options = {});
    std::future<DialogResult> open_files_async(DialogOptions options = {});
    std::future<DialogResult> open_folder_async(DialogOptions options = {});
    std::future<DialogResult> save_file_async(DialogOptions options = {});
    std::future<MessageBoxResult> messagebox_async(std::string text,
                                                   std::string caption,
                                                   int flags);

    DialogResult dialog(DialogKind kind, DialogOptions options,
                        std::chrono::milliseconds timeout = std::chrono::milliseconds(0));
    MessageBoxResult messagebox(std::string text, std::string caption, int flags,
                                std::chrono::milliseconds timeout = std::chrono::milliseconds(0));

    std::future<DocumentResult> document_async(int op, std::string uri,
                                               std::string content = {},
                                               int flags = 0);
    std::future<DocumentResult> document_name_async(std::string uri);
    std::future<DocumentResult> document_read_async(std::string uri);
    std::future<DocumentResult> document_write_async(std::string uri,
                                                     std::string data,
                                                     bool append = false);
    std::future<DocumentResult> document_list_async(std::string uri,
                                                    bool recursive = false);
    std::future<DocumentResult> document_delete_async(std::string uri);
    std::future<DocumentResult> document_make_folder_async(std::string uri,
                                                           std::string name);

    bool deliver_reply(uint64_t token, std::string_view payload);
    bool cancel(uint64_t token);
    std::size_t pending() const;
    void shutdown(std::string_view error = "dialog service is shutting down");

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;

    std::future<DialogResult> dialog_async(DialogKind kind, DialogOptions options,
                                           uint64_t& token);
    std::future<MessageBoxResult> messagebox_async(std::string text,
                                                   std::string caption, int flags,
                                                   uint64_t& token);
};

DialogService& dialog_service();

std::string dialog_options_json(const DialogOptions& options, std::string& error);
bool parse_dialog_items(std::string_view json, bool multiple,
                        std::vector<DialogItem>& out, std::string& error);

}
