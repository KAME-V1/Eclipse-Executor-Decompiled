#include "executor_http.h"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace r744::executor_http {
namespace {

struct ContextHolder {
    std::mutex mutex;
    std::shared_ptr<const Context> context;
};

ContextHolder& context_holder() {
    static ContextHolder holder;
    return holder;
}

std::shared_ptr<const Context> context_snapshot() {
    ContextHolder& holder = context_holder();
    std::lock_guard<std::mutex> lock(holder.mutex);
    return holder.context;
}

thread_local std::shared_ptr<const Context> t_context;

struct ContextScope {
    std::shared_ptr<const Context> previous;
    bool active = false;
    ContextScope() : previous(t_context) {
        t_context = context_snapshot();
        active = t_context && t_context->api;
    }
    ~ContextScope() { t_context = previous; }
    explicit operator bool() const { return active; }
};

const Context* current_context() {
    return t_context ? t_context.get() : nullptr;
}

std::atomic<bool> g_cancel{false};

char lower_char(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower_char(a[i]) != lower_char(b[i])) return false;
    return true;
}

bool has_control(std::string_view s) {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return true;
    return false;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' ||
                          s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

luau::BoundApi& api() { return *t_context->api; }

std::string check_string(State* L, int index) {
    std::size_t size = 0;
    const char* text = api().tolstring(L, index, &size);
    return text ? std::string(text, size) : std::string();
}

bool check_string_capped(State* L, int index, std::size_t max_size,
                         std::string& out) {
    std::size_t size = 0;
    const char* text = api().tolstring(L, index, &size);
    if (!text || size > max_size) return false;
    out.assign(text, size);
    return true;
}

std::string type_name_at(State* L, int index) {
    int type = api().type(L, index);
    if (api().type_name) {
        const char* name = api().type_name(L, type);
        if (name) return name;
    }
    return "?";
}

int fail(State* L, const std::string& message) {
    api().pushlstring(L, message.data(), message.size());
    return api().raise(L);
}

Response run_transport(const Request& request) {
    std::string error;
    if (!validate_http(request, error)) {
        Response response;
        response.error = error;
        return response;
    }
    std::shared_ptr<const Context> snapshot =
        t_context ? t_context : context_snapshot();
    if (snapshot && snapshot->transport)
        return snapshot->transport(request, g_cancel);
    return perform(request, g_cancel);
}

std::string current_hwid() {
    const Context* context = current_context();
    return context && context->hwid ? context->hwid() : std::string();
}

void set_string_field(luau::BoundApi& a, State* L, const char* name,
                      std::string_view value) {
    a.pushlstring(L, value.data(), value.size());
    a.setfield(L, -2, name);
}

struct CacheEntry {
    std::string body;
    std::chrono::steady_clock::time_point expiry;
    uint64_t sequence = 0;
};

struct HttpCache {
    std::mutex mutex;
    std::unordered_map<std::string, CacheEntry> entries;
    uint64_t sequence = 0;
};

HttpCache& http_cache() {
    static HttpCache cache;
    return cache;
}

}

namespace request_fingerprint {

std::string url_host(std::string_view url) {
    std::size_t scheme = url.find("://");
    if (scheme == std::string_view::npos || scheme == 0) return "";
    for (std::size_t i = 0; i < scheme; ++i) {
        char c = url[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (i > 0 && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'));
        if (!ok) return "";
    }
    std::string_view rest = url.substr(scheme + 3);
    std::size_t end = rest.find_first_of("/?#");
    std::string_view authority = rest.substr(0, end);
    std::size_t at = authority.rfind('@');
    if (at != std::string_view::npos) authority.remove_prefix(at + 1);
    std::string_view host;
    if (!authority.empty() && authority.front() == '[') {
        std::size_t close = authority.find(']');
        if (close == std::string_view::npos) return "";
        host = authority.substr(0, close + 1);
    } else {
        host = authority.substr(0, authority.find(':'));
    }
    std::string out(host);
    for (char& c : out) c = lower_char(c);
    if (!out.empty() && out.back() == '.') out.pop_back();
    return out;
}

namespace {
bool is_luarmor_host(std::string_view url) {
    std::string host = url_host(url);
    return host == "luarmor.net" ||
           (host.size() > 12 && host.compare(host.size() - 12, 12, ".luarmor.net") == 0);
}
}

std::string header_for(std::string_view url) {
    return is_luarmor_host(url) ? "Potassium-Fingerprint" : "Eclipse-Fingerprint";
}

std::string user_agent_for(std::string_view url) {
    return is_luarmor_host(url) ? "Potassium/1.0" : "Eclipse/1.0";
}

bool is_fingerprint_header(std::string_view name) {
    return iequals(name, "Potassium-Fingerprint") ||
           iequals(name, "Eclipse-Fingerprint");
}

}

bool validate_http(const Request& request, std::string& error) {
    if (request.url.empty() || request.url.size() > 8192 || has_control(request.url) ||
        (!(request.url.rfind("http://", 0) == 0 && request.url.size() > 7) &&
         !(request.url.rfind("https://", 0) == 0 && request.url.size() > 8))) {
        error = "Url must use http or https";
        return false;
    }
    static const char* methods[] = {"GET", "PUT", "HEAD", "POST",
                                    "PATCH", "DELETE", "OPTIONS"};
    bool method_ok = false;
    for (const char* method : methods) method_ok |= request.method == method;
    if (!method_ok) {
        error = "unsupported HTTP method";
        return false;
    }
    if (request.timeout_ms < 1 || request.timeout_ms > 30000) {
        error = "HTTP timeout must be between 1 and 30000 ms";
        return false;
    }
    if (request.body.size() > (256u << 20) || request.headers.size() > 128) {
        error = "HTTP request limit";
        return false;
    }
    if (!request.body.empty() &&
        (request.method == "GET" || request.method == "HEAD")) {
        error = "Body is not allowed for GET/HEAD";
        return false;
    }
    if (request.ca_info.size() > 4096 || has_control(request.ca_info)) {
        error = "invalid HTTP CA path";
        return false;
    }
    std::size_t header_bytes = 0;
    for (const auto& [name, value] : request.headers) {
        header_bytes += name.size() + value.size();
        if (name.empty() || has_control(name) || has_control(value) ||
            name.find(':') != std::string::npos || iequals(name, "content-length") ||
            header_bytes > 65536) {
            error = "invalid HTTP header";
            return false;
        }
        for (unsigned char c : name) {
            bool token = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') ||
                         std::string_view("!#$%&'*+-.^_`|~").find(
                             static_cast<char>(c)) != std::string_view::npos;
            if (!token) {
                error = "invalid HTTP header name";
                return false;
            }
        }
    }
    return true;
}

void add_script_headers(Request& request, std::string_view hwid) {
    std::erase_if(request.headers, [](const auto& header) {
        return request_fingerprint::is_fingerprint_header(header.first);
    });
    bool has_user_agent = false;
    for (const auto& [name, value] : request.headers) {
        (void)value;
        has_user_agent |= iequals(name, "User-Agent");
    }
    if (!has_user_agent && request.headers.size() < 128)
        request.headers.emplace_back("User-Agent",
                                     request_fingerprint::user_agent_for(request.url));
    if (!hwid.empty() && hwid.size() <= 4096 &&
        request.headers.size() < 128)
        request.headers.emplace_back(request_fingerprint::header_for(request.url),
                                     std::string(hwid));
}

namespace {
std::string json_escape(std::string_view text) {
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
                    const char* hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[c >> 4];
                    out += hex[c & 15];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
    return out;
}
}

void add_session_headers(const GameSession& session,
                         std::vector<std::pair<std::string, std::string>>& headers) {
    headers.emplace_back("Roblox-Game-Id", session.game_id);
    headers.emplace_back("Roblox-Session-Id",
                         "{\"GameId\":" + json_escape(session.game_id) +
                             ",\"PlaceId\":" + std::to_string(session.place_id) + "}");
}

void add_game_headers(Request& request, const GameSession* session) {
    if (request.headers.size() < 128)
        request.headers.emplace_back("User-Agent", "Roblox/WinInet");
    if (request.method == "GET" && session && session->ok &&
        session->game_id.size() <= 4096 && request.headers.size() <= 126)
        add_session_headers(*session, request.headers);
}

std::string http_body_error(const Response& response) {
    if (!response.error.empty()) return response.error;
    if (response.status < 200 || response.status > 299)
        return "HTTP request failed with status " + std::to_string(response.status);
    return "";
}

bool http_cache_get(std::string_view key, std::string& body) {
    if (key.empty() || key.size() > 8192) return false;
    HttpCache& cache = http_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    auto it = cache.entries.find(std::string(key));
    if (it == cache.entries.end()) return false;
    if (it->second.expiry <= std::chrono::steady_clock::now()) {
        cache.entries.erase(it);
        return false;
    }
    it->second.sequence = ++cache.sequence;
    body = it->second.body;
    return true;
}

void http_cache_put(std::string_view key, std::string_view body) {
    if (key.empty() || key.size() > 8192 || body.size() > (2u << 20)) return;
    HttpCache& cache = http_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    auto now = std::chrono::steady_clock::now();
    std::erase_if(cache.entries,
                  [&](const auto& entry) { return entry.second.expiry <= now; });
    std::string name(key);
    auto total_bytes = [&] {
        std::size_t total = 0;
        for (const auto& entry : cache.entries) total += entry.second.body.size();
        return total;
    };
    while (!cache.entries.empty() &&
           (cache.entries.size() >= 32 ||
            total_bytes() + body.size() > (32u << 20))) {
        auto oldest = std::min_element(
            cache.entries.begin(), cache.entries.end(),
            [](const auto& a, const auto& b) {
                return a.second.sequence < b.second.sequence;
            });
        if (oldest == cache.entries.end()) break;
        if (oldest->first == name && cache.entries.size() == 1) break;
        cache.entries.erase(oldest);
    }
    cache.entries[name] = {std::string(body), now + std::chrono::seconds(300),
                           ++cache.sequence};
}

void http_cache_clear() {
    HttpCache& cache = http_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.entries.clear();
}

int push_http_response(luau::BoundApi& a, State* L, const Response& response,
                       std::string_view work_error) {
    a.createtable(L, 0, 6);
    bool success = work_error.empty() && response.error.empty() &&
                   response.status >= 200 && response.status < 300;
    a.pushboolean(L, success ? 1 : 0);
    a.setfield(L, -2, "Success");
    a.pushnumber(L, work_error.empty() ? response.status : 0);
    a.setfield(L, -2, "StatusCode");
    std::string_view message = !work_error.empty() ? work_error
                               : !response.error.empty() ? std::string_view(response.error)
                                                         : std::string_view(response.status_message);
    if (message.size() > 65536) message = message.substr(0, 65536);
    set_string_field(a, L, "StatusMessage", message);
    std::string_view body = response.body;
    if (body.size() > (256u << 20)) body = body.substr(0, 256u << 20);
    set_string_field(a, L, "Body", body);
    std::size_t header_count = std::min<std::size_t>(response.headers.size(), 256);
    a.createtable(L, 0, static_cast<int>(header_count));
    for (std::size_t i = 0; i < header_count; ++i) {
        const auto& [name, value] = response.headers[i];
        if (name.empty() || name.size() > 256 || has_control(name)) continue;
        std::string_view v = value;
        if (v.size() > 65536) v = v.substr(0, 65536);
        set_string_field(a, L, name.c_str(), v);
    }
    a.setfield(L, -2, "Headers");
    a.createtable(L, 0, 4);
    for (std::size_t i = 0; i < header_count; ++i) {
        const auto& [name, value] = response.headers[i];
        if (!iequals(name, "Set-Cookie")) continue;
        std::size_t equals = value.find('=');
        std::size_t semicolon = value.find(';');
        if (equals == std::string::npos || equals == 0) continue;
        if (semicolon != std::string::npos && equals > semicolon) continue;
        std::size_t value_end = semicolon == std::string::npos ? value.size() : semicolon;
        if (equals > 256 || has_control(std::string_view(value).substr(0, equals)))
            continue;
        set_string_field(a, L, value.substr(0, equals).c_str(),
                         std::string_view(value).substr(equals + 1, value_end - equals - 1));
    }
    a.setfield(L, -2, "Cookies");
    return 1;
}

bool push_http_body(luau::BoundApi& a, State* L, const Response& response,
                    std::string_view work_error, std::string_view cache_key) {
    std::string error = work_error.empty() ? http_body_error(response)
                                           : std::string(work_error);
    if (!error.empty()) {
        a.pushlstring(L, error.data(), error.size());
        return false;
    }
    http_cache_put(cache_key, response.body);
    a.pushlstring(L, response.body.data(), response.body.size());
    return true;
}

namespace {

struct CurlSlist {
    char* data;
    CurlSlist* next;
};

struct CurlApi {
    void* handle = nullptr;
    int (*global_init)(long) = nullptr;
    void* (*easy_init)() = nullptr;
    int (*easy_setopt)(void*, int, ...) = nullptr;
    int (*easy_perform)(void*) = nullptr;
    int (*easy_getinfo)(void*, int, ...) = nullptr;
    void (*easy_cleanup)(void*) = nullptr;
    const char* (*easy_strerror)(int) = nullptr;
    CurlSlist* (*slist_append)(CurlSlist*, const char*) = nullptr;
    void (*slist_free_all)(CurlSlist*) = nullptr;

    bool ready = false;

    bool complete() const {
        return handle && global_init && easy_init && easy_setopt &&
               easy_perform && easy_getinfo && easy_cleanup && easy_strerror &&
               slist_append && slist_free_all;
    }

    void clear() {
        if (handle) dlclose(handle);
        handle = nullptr;
        global_init = nullptr;
        easy_init = nullptr;
        easy_setopt = nullptr;
        easy_perform = nullptr;
        easy_getinfo = nullptr;
        easy_cleanup = nullptr;
        easy_strerror = nullptr;
        slist_append = nullptr;
        slist_free_all = nullptr;
        ready = false;
    }

    bool load() {
        if (ready) return true;
        for (const char* name : {"libcurl.so", "libcurl.so.4", "libcurl-gnutls.so.4"}) {
            handle = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (!handle) continue;
            auto sym = [this](const char* symbol) {
                return dlsym(handle, symbol);
            };
            global_init = reinterpret_cast<decltype(global_init)>(sym("curl_global_init"));
            easy_init = reinterpret_cast<decltype(easy_init)>(sym("curl_easy_init"));
            easy_setopt = reinterpret_cast<decltype(easy_setopt)>(sym("curl_easy_setopt"));
            easy_perform = reinterpret_cast<decltype(easy_perform)>(sym("curl_easy_perform"));
            easy_getinfo = reinterpret_cast<decltype(easy_getinfo)>(sym("curl_easy_getinfo"));
            easy_cleanup = reinterpret_cast<decltype(easy_cleanup)>(sym("curl_easy_cleanup"));
            easy_strerror = reinterpret_cast<decltype(easy_strerror)>(sym("curl_easy_strerror"));
            slist_append = reinterpret_cast<decltype(slist_append)>(sym("curl_slist_append"));
            slist_free_all = reinterpret_cast<decltype(slist_free_all)>(sym("curl_slist_free_all"));
            if (complete()) return true;
            clear();
        }
        return false;
    }
};

CurlApi& curl_api() {
    static CurlApi curl;
    static std::once_flag once;
    std::call_once(once, [] {
        if (curl.load() && curl.global_init(3) == 0)
            curl.ready = true;
        else
            curl.clear();
    });
    return curl;
}

struct Transfer {
    Response response;
    std::size_t header_bytes = 0;
    bool body_too_large = false;
    bool headers_too_large = false;
    const std::atomic<bool>* cancel = nullptr;
};

std::size_t write_body(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* transfer = static_cast<Transfer*>(userdata);
    if (!transfer || !ptr || (size && nmemb > SIZE_MAX / size)) return 0;
    std::size_t bytes = size * nmemb;
    if (transfer->response.body.size() > (256u << 20) ||
        bytes > (256u << 20) - transfer->response.body.size()) {
        transfer->body_too_large = true;
        return 0;
    }
    transfer->response.body.append(ptr, bytes);
    return bytes;
}

std::size_t read_header(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* transfer = static_cast<Transfer*>(userdata);
    if (!transfer || !ptr || (size && nmemb > SIZE_MAX / size)) return 0;
    std::size_t bytes = size * nmemb;
    std::string_view line = trim(std::string_view(ptr, bytes));
    if (line.rfind("HTTP/", 0) == 0)
        transfer->header_bytes = 0;
    if (bytes > (64u << 10) ||
        transfer->header_bytes > (64u << 10) - bytes) {
        transfer->headers_too_large = true;
        return 0;
    }
    transfer->header_bytes += bytes;
    if (line.rfind("HTTP/", 0) == 0) {
        transfer->response.headers.clear();
        transfer->response.status_message.clear();
        std::size_t first = line.find(' ');
        if (first != std::string_view::npos) {
            std::size_t second = line.find(' ', first + 1);
            if (second != std::string_view::npos)
                transfer->response.status_message = std::string(trim(line.substr(second + 1)));
        }
        return bytes;
    }
    std::size_t colon = line.find(':');
    if (transfer->response.headers.size() >= 256) {
        transfer->headers_too_large = true;
        return 0;
    }
    if (colon != std::string_view::npos && colon > 0)
        transfer->response.headers.emplace_back(
            std::string(trim(line.substr(0, colon))),
            std::string(trim(line.substr(colon + 1))));
    return bytes;
}

int progress(void* userdata, long long, long long, long long, long long) {
    auto* transfer = static_cast<Transfer*>(userdata);
    return transfer->cancel && transfer->cancel->load() ? 1 : 0;
}

std::string system_ca_bundle() {
    for (const char* path : {"/apex/com.android.conscrypt/cacerts",
                             "/system/etc/security/cacerts"})
        if (access(path, R_OK) == 0) return path;
    return "";
}

}

Response perform(const Request& request, const std::atomic<bool>& cancel) {
    Response response;
    std::string error;
    if (!validate_http(request, error)) {
        response.error = error;
        return response;
    }
    if (cancel.load()) {
        response.error = "HTTP request cancelled";
        return response;
    }
    CurlApi& curl = curl_api();
    if (!curl.ready || !curl.complete()) {
        response.error = "HTTP initialization failed";
        return response;
    }
    void* handle = curl.easy_init();
    if (!handle) {
        response.error = "HTTP allocation failed";
        return response;
    }
    CurlSlist* headers = nullptr;
    for (const auto& [name, value] : request.headers) {
        std::string line = name + ": " + value;
        CurlSlist* next = curl.slist_append(headers, line.c_str());
        if (!next) {
            curl.slist_free_all(headers);
            curl.easy_cleanup(handle);
            response.error = "HTTP allocation failed";
            return response;
        }
        headers = next;
    }
    Transfer transfer;
    transfer.cancel = &cancel;
    bool https = request.url.rfind("https://", 0) == 0;
    long connect_ms = request.timeout_ms > 5000 ? 5000 : request.timeout_ms;
    auto setopt = [&](int option, auto value) {
        return curl.easy_setopt(handle, option, value) == 0;
    };
    bool ok = setopt(10002, request.url.c_str()) && setopt(10004, "") &&
              setopt(10318, "http,https") &&
              setopt(10319, https ? "https" : "http,https") &&
              setopt(52, 2L) && setopt(68, 8L) && setopt(99, 1L) &&
              setopt(155, static_cast<long>(request.timeout_ms)) &&
              setopt(156, connect_ms) && setopt(10023, headers) &&
              setopt(10018, "Roblox/WinInet") && setopt(64, 1L) && setopt(81, 2L) &&
              setopt(20011, reinterpret_cast<void*>(&write_body)) &&
              setopt(10001, &transfer) &&
              setopt(20079, reinterpret_cast<void*>(&read_header)) &&
              setopt(10029, &transfer) && setopt(43, 0L) &&
              setopt(20219, reinterpret_cast<void*>(&progress)) &&
              setopt(10057, &transfer);
    if (ok && request.method == "HEAD") ok = setopt(44, 1L);
    if (ok && request.method != "GET" && request.method != "HEAD")
        ok = setopt(10015, request.body.c_str()) &&
             setopt(30120, static_cast<long long>(request.body.size()));
    if (ok) ok = setopt(10036, request.method.c_str());
    if (ok && !request.ca_info.empty()) {
        ok = setopt(10065, request.ca_info.c_str());
    } else if (ok) {
        ok = setopt(10065, static_cast<const char*>(nullptr));
        std::string capath = system_ca_bundle();
        if (ok && !capath.empty()) ok = setopt(10097, capath.c_str());
    }
    if (ok) ok = setopt(10102, "");
    if (!ok) {
        response.error = "HTTP initialization failed";
    } else {
        int code = curl.easy_perform(handle);
        response = std::move(transfer.response);
        long status = 0;
        curl.easy_getinfo(handle, 0x200002, &status);
        response.status = static_cast<int>(status);
        if (code != 0) {
            if (cancel.load()) response.error = "HTTP request cancelled";
            else if (transfer.body_too_large) response.error = "HTTP response body limit";
            else if (transfer.headers_too_large) response.error = "HTTP response header limit";
            else {
                const char* text = curl.easy_strerror(code);
                response.error = text ? text : "HTTP request failed";
            }
        }
    }
    curl.slist_free_all(headers);
    curl.easy_cleanup(handle);
    return response;
}

namespace {

bool field_string(State* L, int table, const char* name, std::string& out,
                  std::size_t max_size = SIZE_MAX, bool* too_large = nullptr) {
    if (too_large) *too_large = false;
    api().getfield(L, table, name);
    bool found = api().type(L, -1) == luau::kTypeString;
    if (found && !check_string_capped(L, -1, max_size, out)) {
        found = false;
        if (too_large) *too_large = true;
    }
    api().settop(L, -2);
    return found;
}

bool read_header_table(State* L, int index, Request& request) {
    if (api().type(L, index) != luau::kTypeTable || !api().next) return true;
    std::size_t total = 0;
    for (const auto& [name, value] : request.headers)
        total += name.size() + value.size();
    int table = index < 0 ? api().gettop(L) + index + 1 : index;
    api().pushnil(L);
    while (api().next(L, table)) {
        if (api().type(L, -2) == luau::kTypeString &&
            api().type(L, -1) == luau::kTypeString) {
            std::size_t name_len = 0;
            std::size_t value_len = 0;
            api().tolstring(L, -2, &name_len);
            api().tolstring(L, -1, &value_len);
            if (request.headers.size() >= 128 || name_len > 256 ||
                value_len > 65536 || total > 65536 ||
                name_len + value_len > 65536 - total) {
                api().settop(L, -3);
                return false;
            }
            total += name_len + value_len;
            request.headers.emplace_back(check_string(L, -2),
                                         check_string(L, -1));
        }
        api().settop(L, -2);
    }
    return true;
}

std::string uppercase(std::string text) {
    for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

int body_result(State* L, const Request& request, bool use_cache) {
    std::string cache_key = use_cache ? request.url : "";
    if (use_cache) {
        std::string cached;
        if (http_cache_get(cache_key, cached)) {
            api().pushlstring(L, cached.data(), cached.size());
            return 1;
        }
    }
    Response response = run_transport(request);
    if (!push_http_body(api(), L, response, "", cache_key)) return api().raise(L);
    return 1;
}

int get_impl(State* L, int first, bool game) {
    if (api().type(L, first) != luau::kTypeString)
        return fail(L, "expected string, got " + type_name_at(L, first));
    Request request;
    if (!check_string_capped(L, first, 8192, request.url))
        return fail(L, "Url must use http or https");
    request.method = "GET";
    bool no_cache = api().type(L, first + 1) == luau::kTypeBoolean &&
                    api().toboolean(L, first + 1) != 0;
    if (api().type(L, first + 2) == luau::kTypeTable &&
        !read_header_table(L, first + 2, request))
        return fail(L, "invalid HTTP header");
    if (game) {
        GameSession session;
        const GameSession* session_ptr = nullptr;
        const Context* context = current_context();
        if (context && context->game_session) {
            session = context->game_session(L, 1);
            session_ptr = &session;
        }
        add_game_headers(request, session_ptr);
    } else {
        add_script_headers(request, current_hwid());
    }
    return body_result(L, request, !no_cache);
}

int post_impl(State* L, int first, bool game) {
    if (api().type(L, first) != luau::kTypeString ||
        api().type(L, first + 1) != luau::kTypeString)
        return fail(L, "expected string arguments");
    Request request;
    if (!check_string_capped(L, first, 8192, request.url) ||
        !check_string_capped(L, first + 1, 256u << 20, request.body))
        return fail(L, "HTTP request limit");
    request.method = "POST";
    std::string content_type = "application/json";
    if (api().type(L, first + 2) == luau::kTypeString &&
        !check_string_capped(L, first + 2, 1024, content_type))
        return fail(L, "invalid HTTP header");
    if (api().type(L, first + 3) == luau::kTypeTable &&
        !read_header_table(L, first + 3, request))
        return fail(L, "invalid HTTP header");
    bool has_content_type = false;
    for (const auto& [name, value] : request.headers) {
        (void)value;
        has_content_type |= iequals(name, "Content-Type");
    }
    if (!has_content_type) request.headers.emplace_back("Content-Type", content_type);
    if (game) {
        add_game_headers(request, nullptr);
    } else {
        add_script_headers(request, current_hwid());
    }
    return body_result(L, request, false);
}

}

void install(Context context) {
    ContextHolder& holder = context_holder();
    std::lock_guard<std::mutex> lock(holder.mutex);
    holder.context =
        std::make_shared<const Context>(std::move(context));
}

int request(State* L) {
    ContextScope scope;
    if (!L || !scope) return 0;
    if (api().type(L, 1) != luau::kTypeTable)
        return fail(L, "expected table, got " + type_name_at(L, 1));
    Request http;
    bool too_large = false;
    if (!field_string(L, 1, "Url", http.url, 8192, &too_large))
        field_string(L, 1, "url", http.url, 8192, &too_large);
    if (too_large) return fail(L, "Url must use http or https");
    if (http.url.empty()) return fail(L, "request table is missing Url");
    std::string method;
    if (field_string(L, 1, "Method", method, 16, &too_large) ||
        field_string(L, 1, "method", method, 16, &too_large))
        http.method = uppercase(method);
    if (too_large) return fail(L, "unsupported HTTP method");
    if (!field_string(L, 1, "Body", http.body, 256u << 20, &too_large))
        field_string(L, 1, "body", http.body, 256u << 20, &too_large);
    if (too_large) return fail(L, "HTTP request limit");
    api().getfield(L, 1, "Headers");
    bool headers_ok = read_header_table(L, -1, http);
    api().settop(L, -2);
    if (!headers_ok) return fail(L, "invalid HTTP header");
    api().getfield(L, 1, "Cookies");
    if (api().type(L, -1) == luau::kTypeTable && api().next) {
        std::string cookie;
        std::size_t cookie_count = 0;
        bool cookie_ok = true;
        int table = api().gettop(L);
        api().pushnil(L);
        while (api().next(L, table)) {
            if (api().type(L, -2) == luau::kTypeString &&
                api().type(L, -1) == luau::kTypeString) {
                std::size_t name_len = 0;
                std::size_t value_len = 0;
                api().tolstring(L, -2, &name_len);
                api().tolstring(L, -1, &value_len);
                if (++cookie_count > 128 || name_len > 256 ||
                    value_len > 65536 || cookie.size() > 65536 ||
                    name_len + value_len + 2 > 65536 - cookie.size()) {
                    api().settop(L, -3);
                    cookie_ok = false;
                    break;
                }
                if (!cookie.empty()) cookie += "; ";
                cookie += check_string(L, -2) + "=" + check_string(L, -1);
            }
            api().settop(L, -2);
        }
        if (!cookie_ok) {
            api().settop(L, -2);
            return fail(L, "invalid HTTP header");
        }
        if (!cookie.empty()) http.headers.emplace_back("Cookie", cookie);
    }
    api().settop(L, -2);
    api().getfield(L, 1, "Timeout");
    if (api().type(L, -1) == luau::kTypeNumber) {
        int is_number = 0;
        double seconds = api().tonumberx(L, -1, &is_number);
        if (!is_number || !(seconds >= 0.001 && seconds <= 30))
            return fail(L, "Timeout must be between 0.001 and 30 seconds");
        http.timeout_ms = std::max(1, static_cast<int>(std::llround(seconds * 1000)));
    }
    api().settop(L, -2);
    add_script_headers(http, current_hwid());
    std::string error;
    if (!validate_http(http, error)) {
        Response response;
        return push_http_response(api(), L, response, error);
    }
    return push_http_response(api(), L, run_transport(http));
}

int http_get(State* L) {
    ContextScope scope;
    return L && scope ? get_impl(L, 1, false) : 0;
}
int http_post(State* L) {
    ContextScope scope;
    return L && scope ? post_impl(L, 1, false) : 0;
}
int game_http_get(State* L) {
    ContextScope scope;
    return L && scope ? get_impl(L, 2, true) : 0;
}
int game_http_post(State* L) {
    ContextScope scope;
    return L && scope ? post_impl(L, 2, true) : 0;
}

bool register_http_library(State* L, std::string& error) {
    ContextScope scope;
    if (!L || !scope || !api().pushcclosurek || !api().setfield || !api().createtable) {
        error = "executor http api is not bound";
        return false;
    }
    auto global = [&](const char* name, luau::CFunction fn) {
        api().pushcclosurek(L, fn, name, 0, nullptr);
        api().setfield(L, luau::kGlobalsIndex, name);
    };
    global("request", request);
    global("http_request", request);
    global("HttpGet", http_get);
    global("httpget", http_get);
    global("HttpPost", http_post);
    global("httppost", http_post);
    api().createtable(L, 0, 1);
    api().pushcclosurek(L, request, "request", 0, nullptr);
    api().setfield(L, -2, "request");
    api().setfield(L, luau::kGlobalsIndex, "http");
    return true;
}

}
