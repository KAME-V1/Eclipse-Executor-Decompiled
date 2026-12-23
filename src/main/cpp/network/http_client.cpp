#include "http_client.h"

#include <unistd.h>

namespace r744::platform {

std::string system_ca_bundle() {
    for (const char* path : {"/apex/com.android.conscrypt/cacerts",
                             "/system/etc/security/cacerts"}) {
        if (access(path, R_OK) == 0) return path;
    }
    return "";
}

}
