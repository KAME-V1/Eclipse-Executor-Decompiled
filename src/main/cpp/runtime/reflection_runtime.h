#pragma once

#include "luau_runtime.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace r744::reflection {

struct Function {
    const char* name;
    const char* impl_key;
    luau::CFunction fn;
};

void bind(luau::BoundApi& api);
bool bound();
std::span<const Function> functions();
bool install(State* L, luau::BoundApi& api, int table_index, std::string& error);
bool handle_host_call(State* L, std::string_view impl_key, std::string& error);
void reset(State* L = nullptr);
std::size_t remembered_instances();

int getinstances(State* L);
int getnilinstances(State* L);
int getinstancesbyclass(State* L);
int cloneref(State* L);
int compareinstances(State* L);
int getinstancecache(State* L);
int cache_invalidate(State* L);
int cache_iscached(State* L);
int cache_replace(State* L);
int getproperties(State* L);
int gethiddenproperty(State* L);
int gethiddenproperties(State* L);
int sethiddenproperty(State* L);
int isscriptable(State* L);
int setscriptable(State* L);
int getcallbackvalue(State* L);
int setcallbackvalue(State* L);
int fireclickdetector(State* L);
int fireproximityprompt(State* L);
int firetouchinterest(State* L);

}
