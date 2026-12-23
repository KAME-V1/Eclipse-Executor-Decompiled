#pragma once

#ifdef ECLIPSE_STATIC_CURL
#include <curl/curl.h>
#endif

namespace r744 {

#ifdef ECLIPSE_STATIC_CURL

template <typename Api>
inline bool bind_static_curl(Api& api) {
    api.global_init = reinterpret_cast<decltype(api.global_init)>(&curl_global_init);
    api.easy_init = reinterpret_cast<decltype(api.easy_init)>(&curl_easy_init);
    api.easy_setopt = reinterpret_cast<decltype(api.easy_setopt)>(&curl_easy_setopt);
    api.easy_perform = reinterpret_cast<decltype(api.easy_perform)>(&curl_easy_perform);
    api.easy_getinfo = reinterpret_cast<decltype(api.easy_getinfo)>(&curl_easy_getinfo);
    api.easy_reset = reinterpret_cast<decltype(api.easy_reset)>(&curl_easy_reset);
    api.easy_cleanup = reinterpret_cast<decltype(api.easy_cleanup)>(&curl_easy_cleanup);
    api.easy_strerror = reinterpret_cast<decltype(api.easy_strerror)>(&curl_easy_strerror);
    api.slist_append = reinterpret_cast<decltype(api.slist_append)>(&curl_slist_append);
    api.slist_free_all = reinterpret_cast<decltype(api.slist_free_all)>(&curl_slist_free_all);
    api.handle = reinterpret_cast<void*>(&curl_global_init);
    return true;
}

inline const char* static_curl_version() {
    return curl_version();
}

#else

template <typename Api>
inline bool bind_static_curl(Api&) {
    return false;
}

inline const char* static_curl_version() {
    return "";
}

#endif

}
