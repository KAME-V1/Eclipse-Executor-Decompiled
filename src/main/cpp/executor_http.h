#pragma once

#include "luau_runtime.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace r744::executor_http {

struct Request {
    std::string url;
    std::string method = "GET";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    int timeout_ms = 15000;
    std::string ca_info;
};

struct Response {
    int status = 0;
    std::string status_message;
    std::string body;
    std::string error;
    std::vector<std::pair<std::string, std::string>> headers;
};

struct GameSession {
    uint64_t place_id = 0;
    std::string game_id;
    bool ok = false;
};

struct Context {
    luau::BoundApi* api = nullptr;
    std::function<std::string()> hwid;
    std::function<GameSession(State*, int)> game_session;
    std::function<Response(const Request&, const std::atomic<bool>&)> transport;
};

namespace request_fingerprint {
std::string url_host(std::string_view url);
std::string header_for(std::string_view url);
std::string user_agent_for(std::string_view url);
bool is_fingerprint_header(std::string_view name);
}

bool validate_http(const Request& request, std::string& error);
void add_script_headers(Request& request, std::string_view hwid);
void add_session_headers(const GameSession& session,
                         std::vector<std::pair<std::string, std::string>>& headers);
void add_game_headers(Request& request, const GameSession* session);

Response perform(const Request& request, const std::atomic<bool>& cancel);
std::string http_body_error(const Response& response);

bool http_cache_get(std::string_view key, std::string& body);
void http_cache_put(std::string_view key, std::string_view body);
void http_cache_clear();

int push_http_response(luau::BoundApi& api, State* L, const Response& response,
                       std::string_view work_error = "");
bool push_http_body(luau::BoundApi& api, State* L, const Response& response,
                    std::string_view work_error = "", std::string_view cache_key = "");

void install(Context context);
bool register_http_library(State* L, std::string& error);

int request(State* L);
int http_get(State* L);
int http_post(State* L);
int game_http_get(State* L);
int game_http_post(State* L);

}
