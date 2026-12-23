#pragma once

#include "luau_runtime.h"

namespace r744 {

char* eclipse_luau_compile(const char* source, std::size_t size,
                           luau::CompileOptions* options,
                           std::size_t* out_size);

}
