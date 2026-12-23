#include <jni.h>
#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#endif
#include "autoexec_runtime.h"
#include "config_runtime.h"
#include "crash_handler.h"
#include "host_services.h"
#include "overlay_state.h"
#include "platform_runtime.h"
#include "preflight.h"
#include "stubs.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

JavaVM* g_vm = nullptr;
jclass g_ui_class = nullptr;
jmethodID g_ui_command = nullptr;

std::mutex g_mu;
std::string g_workspace_root;
std::string g_legacy_root;
std::string g_crash_dir;
std::string g_last_submit_error = "executor is not accepting work";
bool g_assets_configured = false;

struct EditorState {
    int viewport_width = 0;
    int viewport_height = 0;
    int viewport_inset = 0;
    float density = 1.0f;
    float cutout_left = 0.0f;
    float cutout_top = 0.0f;
    int safe_area[4] = {0, 0, 0, 0};
    bool blur_active = false;
};
EditorState g_editor;

bool clear_exception(JNIEnv* env);
void jni_log(const std::string& message);

std::string from_jstring(JNIEnv* env, jstring value) {
    if (!env || !value) return "";
    jsize length = env->GetStringUTFLength(value);
    if (length < 0 || length > 1024 * 1024) {
        clear_exception(env);
        return "";
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) {
        clear_exception(env);
        return "";
    }
    std::string out(chars, static_cast<std::size_t>(length));
    env->ReleaseStringUTFChars(value, chars);
    if (out.find('\0') != std::string::npos ||
        out.find("\xc0\x80") != std::string::npos) {
        jni_log("from_jstring: embedded NUL rejected");
        return "";
    }
    return out;
}

std::string sanitize_modified_utf8(const std::string& value) {
    std::string out;
    out.reserve(std::min<std::size_t>(value.size(), 65536));
    std::size_t i = 0;
    while (i < value.size() && out.size() < 65536) {
        auto c = static_cast<unsigned char>(value[i]);
        if (c == 0) break;
        if (c < 0x80) {
            out += char(c);
            ++i;
            continue;
        }
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        if ((c & 0xe0) == 0xc0) {
            cp = c & 0x1f;
            extra = 1;
        } else if ((c & 0xf0) == 0xe0) {
            cp = c & 0x0f;
            extra = 2;
        } else if ((c & 0xf8) == 0xf0) {
            cp = c & 0x07;
            extra = 3;
        } else {
            out += '?';
            ++i;
            continue;
        }
        bool valid = i + extra < value.size();
        for (std::size_t j = 1; valid && j <= extra; ++j) {
            auto cc = static_cast<unsigned char>(value[i + j]);
            if ((cc & 0xc0) != 0x80) valid = false;
            else cp = (cp << 6) | (cc & 0x3f);
        }
        std::uint32_t minimum = extra == 1 ? 0x80 : extra == 2 ? 0x800 : 0x10000;
        if (!valid || cp < minimum || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff)) {
            out += '?';
            ++i;
            continue;
        }
        i += extra + 1;
        auto append3 = [&out](std::uint32_t unit) {
            out += char(0xe0 | (unit >> 12));
            out += char(0x80 | ((unit >> 6) & 0x3f));
            out += char(0x80 | (unit & 0x3f));
        };
        if (cp <= 0xffff) {
            if (extra == 1) {
                out += char(0xc0 | (cp >> 6));
                out += char(0x80 | (cp & 0x3f));
            } else {
                append3(cp);
            }
        } else {
            cp -= 0x10000;
            append3(0xd800 + (cp >> 10));
            append3(0xdc00 + (cp & 0x3ff));
        }
    }
    return out;
}

jstring to_jstring(JNIEnv* env, const std::string& value) {
    if (!env) return nullptr;
    std::string clean = sanitize_modified_utf8(value);
    jstring out = env->NewStringUTF(clean.c_str());
    if (!out) clear_exception(env);
    return out;
}

jbyteArray to_jbytes(JNIEnv* env, const std::string& value) {
    if (!env || value.size() > 64u * 1024 * 1024) {
        jni_log("to_jbytes: refusing oversize payload");
        return nullptr;
    }
    jbyteArray out = env->NewByteArray(static_cast<jsize>(value.size()));
    if (!out) {
        clear_exception(env);
        return nullptr;
    }
    if (!value.empty())
        env->SetByteArrayRegion(out, 0, static_cast<jsize>(value.size()),
                                reinterpret_cast<const jbyte*>(value.data()));
    clear_exception(env);
    return out;
}

bool clear_exception(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();
    return true;
}

void jni_log(const std::string& message) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "EclipseBootstrap", "jni: %s",
                        message.c_str());
#else
    (void)message;
#endif
}

template <typename Fn>
auto guard_jni(JNIEnv* env, const char* what, Fn&& fn)
    -> decltype(fn()) {
    try {
        auto result = fn();
        clear_exception(env);
        return result;
    } catch (const std::exception& e) {
        jni_log(std::string(what) + " exception: " + e.what());
    } catch (...) {
        jni_log(std::string(what) + " exception: unknown");
    }
    clear_exception(env);
    return decltype(fn()){};
}

template <typename Fn>
void guard_jni_void(JNIEnv* env, const char* what, Fn&& fn) {
    try {
        fn();
    } catch (const std::exception& e) {
        jni_log(std::string(what) + " exception: " + e.what());
    } catch (...) {
        jni_log(std::string(what) + " exception: unknown");
    }
    clear_exception(env);
}

bool read_asset(JNIEnv* env, jobject context, const std::string& name, std::string& out) {
    out.clear();
    if (!env || !context || name.empty() || name.size() > 512 ||
        name.front() == '/' || name.find("..") != std::string::npos ||
        name.find('\\') != std::string::npos ||
        name.find('\0') != std::string::npos)
        return false;
    jclass context_class = env->GetObjectClass(context);
    if (!context_class) return clear_exception(env), false;
    jmethodID get_assets =
        env->GetMethodID(context_class, "getAssets", "()Landroid/content/res/AssetManager;");
    env->DeleteLocalRef(context_class);
    if (!get_assets) return clear_exception(env), false;
    jobject assets = env->CallObjectMethod(context, get_assets);
    if (!assets) return clear_exception(env), false;
    jclass assets_class = env->GetObjectClass(assets);
    jmethodID open = assets_class
                         ? env->GetMethodID(assets_class, "open",
                                            "(Ljava/lang/String;)Ljava/io/InputStream;")
                         : nullptr;
    if (assets_class) env->DeleteLocalRef(assets_class);
    if (!open) {
        env->DeleteLocalRef(assets);
        return clear_exception(env), false;
    }
    jobject stream = nullptr;
    for (const std::string& candidate : {"Ausfuhrer/" + name, name}) {
        jstring path = to_jstring(env, candidate);
        stream = env->CallObjectMethod(assets, open, path);
        if (path) env->DeleteLocalRef(path);
        if (stream) break;
        clear_exception(env);
    }
    env->DeleteLocalRef(assets);
    if (!stream) return false;
    jclass stream_class = env->GetObjectClass(stream);
    jmethodID read = stream_class ? env->GetMethodID(stream_class, "read", "([B)I") : nullptr;
    jmethodID close = stream_class ? env->GetMethodID(stream_class, "close", "()V") : nullptr;
    if (stream_class) env->DeleteLocalRef(stream_class);
    bool ok = read != nullptr;
    if (ok) {
        jbyteArray buffer = env->NewByteArray(8192);
        if (!buffer) {
            clear_exception(env);
            ok = false;
        }
        while (buffer) {
            jint count = env->CallIntMethod(stream, read, buffer);
            if (clear_exception(env)) {
                ok = false;
                break;
            }
            if (count < 0) break;
            if (count == 0 || count > 8192) {
                ok = false;
                break;
            }
            if (static_cast<std::size_t>(count) >
                16u * 1024 * 1024 - out.size()) {
                ok = false;
                break;
            }
            std::size_t offset = out.size();
            out.resize(offset + static_cast<std::size_t>(count));
            env->GetByteArrayRegion(buffer, 0, count,
                                    reinterpret_cast<jbyte*>(out.data() + offset));
            if (clear_exception(env)) {
                ok = false;
                break;
            }
        }
        if (buffer) env->DeleteLocalRef(buffer);
    }
    clear_exception(env);
    if (close) env->CallVoidMethod(stream, close);
    clear_exception(env);
    env->DeleteLocalRef(stream);
    return ok;
}

bool json_string_field(const std::string& json, const char* key, std::string& out) {
    std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = json.find('"', pos);
    if (pos == std::string::npos) return false;
    out.clear();
    if (json.size() > 16u * 1024 * 1024) return false;
    for (std::size_t i = pos + 1; i < json.size(); ++i) {
        if (out.size() > 4096) return false;
        if (json[i] == '\\' && i + 1 < json.size()) {
            out += json[++i];
        } else if (json[i] == '"') {
            return true;
        } else {
            out += json[i];
        }
    }
    return false;
}

bool json_bool_field(const std::string& json, const char* key, bool& out) {
    std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (json.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

bool valid_script_name(const std::string& name) {
    if (name.empty() || name.size() > 64 || name.find("..") != std::string::npos) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-';
    });
}

}

namespace r744::platform {

bool ui_command(int op, std::string& reply, std::string& error) {
    reply.clear();
    error.clear();
    if (!g_vm || !g_ui_class || !g_ui_command) {
        error = "UI bridge is unavailable";
        return false;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
#ifdef __ANDROID__
        jint attach_result = g_vm->AttachCurrentThread(&env, nullptr);
#else
        jint attach_result =
            g_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
#endif
        if (attach_result != JNI_OK) {
            error = "UI bridge is unavailable";
            return false;
        }
        attached = true;
    }
    jbyteArray empty_a = env->NewByteArray(0);
    jbyteArray empty_b = env->NewByteArray(0);
    if (!empty_a || !empty_b) {
        clear_exception(env);
        if (empty_a) env->DeleteLocalRef(empty_a);
        if (empty_b) env->DeleteLocalRef(empty_b);
        if (attached) g_vm->DetachCurrentThread();
        error = "UI bridge is unavailable";
        return false;
    }
    auto result = static_cast<jbyteArray>(
        env->CallStaticObjectMethod(g_ui_class, g_ui_command, op, empty_a, empty_b, 0,
                                    static_cast<jlong>(0)));
    if (empty_a) env->DeleteLocalRef(empty_a);
    if (empty_b) env->DeleteLocalRef(empty_b);
    bool ok = false;
    if (result && !env->ExceptionCheck()) {
        jsize length = env->GetArrayLength(result);
        if (length >= 1 && length <= 16 * 1024 * 1024 + 1) {
            std::string payload(static_cast<std::size_t>(length - 1), '\0');
            if (length > 1)
                env->GetByteArrayRegion(result, 1, length - 1,
                                        reinterpret_cast<jbyte*>(payload.data()));
            jbyte status = 0;
            env->GetByteArrayRegion(result, 0, 1, &status);
            if (env->ExceptionCheck()) {
                clear_exception(env);
                if (result) env->DeleteLocalRef(result);
                if (attached) g_vm->DetachCurrentThread();
                error = "UI request failed";
                return false;
            }
            if (status == 0) {
                reply = payload;
                ok = true;
            } else {
                error = payload.empty() ? "UI request failed" : payload;
            }
        } else {
            error = "UI request failed";
        }
    } else {
        error = "UI request failed";
    }
    clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    if (attached) g_vm->DetachCurrentThread();
    return ok;
}

bool ui_send(int op, std::string_view content, std::string_view heading,
             int flags, uint64_t token, int& status, std::string& payload,
             std::string& error) {
    status = 2;
    payload.clear();
    error.clear();
    if (!g_vm || !g_ui_class || !g_ui_command) {
        error = "UI bridge is unavailable";
        payload = error;
        return false;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
#ifdef __ANDROID__
        jint attach_result = g_vm->AttachCurrentThread(&env, nullptr);
#else
        jint attach_result =
            g_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
#endif
        if (attach_result != JNI_OK) {
            error = "UI bridge is unavailable";
            payload = error;
            return false;
        }
        attached = true;
    }
    if (content.size() > 16u * 1024 * 1024 || heading.size() > 8192) {
        if (attached) g_vm->DetachCurrentThread();
        error = "UI request is too large";
        payload = error;
        return false;
    }
    jbyteArray content_bytes = to_jbytes(env, std::string(content));
    jbyteArray heading_bytes = to_jbytes(env, std::string(heading));
    if (!content_bytes || !heading_bytes) {
        clear_exception(env);
        if (content_bytes) env->DeleteLocalRef(content_bytes);
        if (heading_bytes) env->DeleteLocalRef(heading_bytes);
        if (attached) g_vm->DetachCurrentThread();
        error = "UI bridge is unavailable";
        payload = error;
        return false;
    }
    auto result = static_cast<jbyteArray>(env->CallStaticObjectMethod(
        g_ui_class, g_ui_command, op, content_bytes, heading_bytes, flags,
        static_cast<jlong>(token)));
    if (content_bytes) env->DeleteLocalRef(content_bytes);
    if (heading_bytes) env->DeleteLocalRef(heading_bytes);
    bool ok = false;
    if (result && !env->ExceptionCheck()) {
        jsize length = env->GetArrayLength(result);
        if (length >= 1 && length <= 16 * 1024 * 1024 + 1) {
            jbyte raw_status = 2;
            env->GetByteArrayRegion(result, 0, 1, &raw_status);
            status = raw_status;
            payload.assign(static_cast<std::size_t>(length - 1), '\0');
            if (length > 1)
                env->GetByteArrayRegion(result, 1, length - 1,
                                        reinterpret_cast<jbyte*>(payload.data()));
            ok = !env->ExceptionCheck();
            if (ok && status == 2) error = payload;
            if (!ok) payload.clear();
        }
    }
    clear_exception(env);
    if (result) env->DeleteLocalRef(result);
    if (attached) g_vm->DetachCurrentThread();
    if (!ok && error.empty()) {
        error = "UI request failed";
        payload = error;
    }
    return ok;
}

void ui_cancel_extended(uint64_t token) {
    if (!g_vm || !g_ui_class) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
#ifdef __ANDROID__
        jint attach_result = g_vm->AttachCurrentThread(&env, nullptr);
#else
        jint attach_result =
            g_vm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr);
#endif
        if (attach_result != JNI_OK) return;
        attached = true;
    }
    jmethodID cancel = env->GetStaticMethodID(g_ui_class, "cancel", "(J)V");
    if (cancel)
        env->CallStaticVoidMethod(g_ui_class, cancel, static_cast<jlong>(token));
    clear_exception(env);
    if (attached) g_vm->DetachCurrentThread();
}

}

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    if (!vm) return JNI_ERR;
    g_vm = vm;
    r744::platform::jni::set_process_vm(vm);
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK ||
        !env)
        return JNI_ERR;
    jclass ui_class = env->FindClass("org/dev/runtime744/NativeUserInterface");
    if (ui_class) {
        if (g_ui_class) env->DeleteGlobalRef(g_ui_class);
        g_ui_class = static_cast<jclass>(env->NewGlobalRef(ui_class));
        env->DeleteLocalRef(ui_class);
        if (g_ui_class)
            g_ui_command = env->GetStaticMethodID(g_ui_class, "command", "(I[B[BIJ)[B");
    }
    if (!g_ui_class || !g_ui_command)
        jni_log("JNI_OnLoad: NativeUserInterface.command unavailable");
    clear_exception(env);
    return JNI_VERSION_1_6;
}

JNIEXPORT jbyteArray JNICALL Java_org_dev_runtime744_NativeBridge_asset(JNIEnv* env, jclass,
                                                                        jobject context,
                                                                        jstring name) {
    return guard_jni(env, "asset", [&]() -> jbyteArray {
        std::string data;
        if (!read_asset(env, context, from_jstring(env, name), data))
            return nullptr;
        return to_jbytes(env, data);
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_cancel(JNIEnv* env, jclass,
                                                                       jlong token) {
    return guard_jni(env, "cancel", [&]() -> jboolean {
        r744::host::cancel_ui_request(static_cast<uint64_t>(token));
        return JNI_TRUE;
    });
}

JNIEXPORT jobjectArray JNICALL
Java_org_dev_runtime744_NativeBridge_configuration(JNIEnv* env, jclass, jobject context) {
    return guard_jni(env, "configuration", [&]() -> jobjectArray {
    std::string config;
    if (!read_asset(env, context, "config.json", config)) return nullptr;
    std::string profile;
    if (read_asset(env, context, "client-profile.json", profile) &&
        !profile.empty())
        r744::preflight::configure_assets(config, profile);
    std::string run;
    std::string mode;
    bool runtime_allowed = false;
    bool emulator_confirmed = false;
    if (!json_string_field(config, "run", run) || !json_string_field(config, "mode", mode) ||
        !json_bool_field(config, "runtime_allowed", runtime_allowed) ||
        !json_bool_field(config, "emulator_confirmed", emulator_confirmed))
        return nullptr;
    jclass string_class = env->FindClass("java/lang/String");
    if (!string_class) return clear_exception(env), nullptr;
    jobjectArray out = env->NewObjectArray(4, string_class, nullptr);
    env->DeleteLocalRef(string_class);
    if (!out) return clear_exception(env), nullptr;
    const std::string values[4] = {run, mode, runtime_allowed ? "1" : "0",
                                   emulator_confirmed ? "1" : "0"};
    for (int i = 0; i < 4; ++i) {
        jstring value = to_jstring(env, values[i]);
        if (value) env->SetObjectArrayElement(out, i, value);
        if (value) env->DeleteLocalRef(value);
        if (clear_exception(env)) {
            env->DeleteLocalRef(out);
            return nullptr;
        }
    }
    return out;
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_configureAssets(JNIEnv* env,
                                                                                jclass,
                                                                                jobject context) {
    return guard_jni(env, "configureAssets", [&]() -> jboolean {
    std::string config;
    std::string profile;
    bool ok = read_asset(env, context, "config.json", config) && !config.empty() &&
              read_asset(env, context, "client-profile.json", profile) && !profile.empty();
    if (ok) {
        r744::preflight::configure_assets(config, profile);
        std::string config_error;
        r744::config::configure(config, profile, config_error);
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_assets_configured = ok;
    return ok ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_configureWorkspace(
    JNIEnv* env, jclass, jstring root, jstring legacy_root) {
    return guard_jni(env, "configureWorkspace", [&]() -> jboolean {
        std::string root_path = from_jstring(env, root);
        if (root_path.empty()) {
            jni_log("configureWorkspace: empty root");
            return JNI_FALSE;
        }
        jni_log("configureWorkspace root=" + root_path);
        bool internals_ok = false;
        for (const char* dir :
             {"Autoexecute", "Crashes", "Internals", "Scripts", "Workspace"}) {
            std::error_code ec;
            std::filesystem::path path =
                std::filesystem::path(root_path) / dir;
            std::filesystem::create_directories(path, ec);
            std::error_code dir_ec;
            bool is_dir = std::filesystem::is_directory(path, dir_ec);
            if (!is_dir)
                jni_log(std::string("configureWorkspace: ") + dir +
                        " not a directory at " + path.string() +
                        " ec=" + std::to_string(ec.value()) +
                        " (grant revoked or a file is in the way)");
            if (std::string(dir) == "Internals") internals_ok = is_dir;
        }
        std::error_code ec;
        if (!std::filesystem::is_directory(root_path, ec) || !internals_ok)
            return JNI_FALSE;
        if (!r744::overlay_state::configure_storage(root_path + "/Internals")) {
            jni_log("configureWorkspace: configure_storage failed");
            return JNI_FALSE;
        }
        r744::set_workspace_root(root_path + "/Workspace");
        r744::preflight::configure_workspace(root_path, root_path + "/Crashes");
        r744::autoexec::configure_storage_root(root_path);
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_workspace_root = root_path;
            g_legacy_root = from_jstring(env, legacy_root);
        }
        r744::editor_bridge::enable(root_path);
        jni_log("configureWorkspace ready");
        return JNI_TRUE;
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_crashTest(JNIEnv*, jclass) {
    r744::crash::crash_test();
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_crashTestAvailable(JNIEnv* env,
                                                                                   jclass) {
    return guard_jni(env, "crashTestAvailable", [&]() -> jboolean {
        return r744::crash::crash_test_available() ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_editorAction(JNIEnv* env, jclass,
                                                                             jint action) {
    return guard_jni(env, "editorAction", [&]() -> jboolean {
        return r744::editor_bridge::action(action) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorBlurActive(JNIEnv* env, jclass,
                                                                             jboolean active) {
    guard_jni_void(env, "editorBlurActive",
                   [&] { r744::editor_bridge::blur_active(active == JNI_TRUE); });
}

JNIEXPORT jfloatArray JNICALL Java_org_dev_runtime744_NativeBridge_editorBlurRects(JNIEnv* env,
                                                                                   jclass) {
    return guard_jni(env, "editorBlurRects", [&]() -> jfloatArray {
    std::vector<float> rects;
    try {
        rects = r744::editor_bridge::blur_rects();
    } catch (...) {
        rects.clear();
    }
    if (rects.size() > 80) rects.resize(80);
    rects.resize(rects.size() - rects.size() % 5);
    for (std::size_t i = 0; i + 4 < rects.size();) {
        bool finite = true;
        for (std::size_t k = 0; k < 5; ++k) finite = finite && std::isfinite(rects[i + k]);
        if (finite && rects[i + 2] - rects[i] >= 1.0f && rects[i + 3] - rects[i + 1] >= 1.0f) {
            for (std::size_t k = 0; k < 4; ++k)
                rects[i + k] = std::clamp(rects[i + k], -16384.0f, 16384.0f);
            rects[i + 4] = std::clamp(rects[i + 4], 0.0f, 512.0f);
            i += 5;
        } else {
            rects.erase(rects.begin() + static_cast<std::ptrdiff_t>(i),
                        rects.begin() + static_cast<std::ptrdiff_t>(i + 5));
        }
    }
    jfloatArray out = env->NewFloatArray(static_cast<jsize>(rects.size()));
    if (!out) {
        clear_exception(env);
        return nullptr;
    }
    if (!rects.empty())
        env->SetFloatArrayRegion(out, 0, static_cast<jsize>(rects.size()), rects.data());
    clear_exception(env);
    return out;
    });
}

JNIEXPORT jbyteArray JNICALL Java_org_dev_runtime744_NativeBridge_editorClipboard(JNIEnv* env,
                                                                                  jclass) {
    return guard_jni(env, "editorClipboard", [&]() -> jbyteArray {
        return to_jbytes(env, r744::editor_bridge::clipboard());
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorCutout(JNIEnv* env, jclass, jfloat left,
                                                                         jfloat top) {
    guard_jni_void(env, "editorCutout", [&] {
        float l = std::isfinite(left) ? std::clamp(left, -16384.0f, 16384.0f) : 0.0f;
        float t = std::isfinite(top) ? std::clamp(top, -16384.0f, 16384.0f) : 0.0f;
        r744::editor_bridge::cutout(l, t);
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_editorInput(JNIEnv* env, jclass,
                                                                            jint edit,
                                                                            jbyteArray text,
                                                                            jint count) {
    return guard_jni(env, "editorInput", [&]() -> jboolean {
        std::string value;
        if (text) {
            jsize length = env->GetArrayLength(text);
            if (length < 0 || length > 4 * 1024 * 1024) {
                jni_log("editorInput: refusing length " +
                        std::to_string(length));
                clear_exception(env);
                return JNI_FALSE;
            }
            value.assign(static_cast<std::size_t>(length), '\0');
            if (length > 0)
                env->GetByteArrayRegion(text, 0, length,
                                        reinterpret_cast<jbyte*>(value.data()));
        }
        int clamped_count = std::clamp<jint>(count, 0, 100000);
        return r744::editor_bridge::input(edit, value, clamped_count)
                   ? JNI_TRUE
                   : JNI_FALSE;
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorKey(JNIEnv* env, jclass, jint keycode,
                                                                      jboolean down, jint modifiers) {
    guard_jni_void(env, "editorKey", [&] {
        r744::editor_bridge::key(keycode, down == JNI_TRUE, modifiers);
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_editorPointer(JNIEnv* env, jclass, jint action,
                                                                              jfloat x, jfloat y,
                                                                              jint source) {
    return guard_jni(env, "editorPointer", [&]() -> jboolean {
        if (!std::isfinite(x) || !std::isfinite(y)) return JNI_FALSE;
        float cx = std::clamp(x, -16384.0f, 16384.0f);
        float cy = std::clamp(y, -16384.0f, 16384.0f);
        return r744::editor_bridge::pointer(action, cx, cy, source)
                   ? JNI_TRUE
                   : JNI_FALSE;
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorSafeArea(JNIEnv* env, jclass, jint left,
                                                                           jint top, jint right,
                                                                           jint bottom) {
    guard_jni_void(env, "editorSafeArea", [&] {
        auto clamp_area = [](jint v) { return std::clamp<jint>(v, -16384, 16384); };
        r744::editor_bridge::safe_area(clamp_area(left), clamp_area(top),
                                       clamp_area(right), clamp_area(bottom));
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorScroll(JNIEnv* env, jclass, jfloat x,
                                                                         jfloat y) {
    guard_jni_void(env, "editorScroll", [&] {
        if (std::isfinite(x) && std::isfinite(y))
            r744::editor_bridge::scroll(std::clamp(x, -1000.0f, 1000.0f),
                                        std::clamp(y, -1000.0f, 1000.0f));
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorState(JNIEnv* env, jclass,
                                                                        jintArray state) {
    if (!state) return;
    guard_jni_void(env, "editorState", [&] {
        jsize length = env->GetArrayLength(state);
        if (length < 0) return;
        std::array<int, 13> values = r744::editor_bridge::state();
        jsize count = std::min<jsize>(length, static_cast<jsize>(values.size()));
        if (count > 0)
            env->SetIntArrayRegion(state, 0, count,
                                   reinterpret_cast<const jint*>(values.data()));
    });
}

JNIEXPORT jlong JNICALL Java_org_dev_runtime744_NativeBridge_editorSurfaceCreate(JNIEnv* env, jclass,
                                                                                 jobject surface) {
#ifdef __ANDROID__
    ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    if (!window) {
        jni_log("editorSurfaceCreate: null surface/window");
        clear_exception(env);
        return 0;
    }
    int window_width = std::clamp(ANativeWindow_getWidth(window), 0, 16384);
    int window_height = std::clamp(ANativeWindow_getHeight(window), 0, 16384);
    int width = window_width;
    int height = window_height;
    float density = 1.0f;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_editor.viewport_width > 0) width = g_editor.viewport_width;
        if (g_editor.viewport_height > 0) height = g_editor.viewport_height;
        density = g_editor.density;
    }
    if (!std::isfinite(density) || density <= 0) density = 1.0f;
    density = std::clamp(density, 0.25f, 16.0f);
    width = std::clamp(width, 0, 16384);
    height = std::clamp(height, 0, 16384);
    jni_log("editorSurfaceCreate window=" + std::to_string(window_width) +
            "x" + std::to_string(window_height) + " viewport=" +
            std::to_string(width) + "x" + std::to_string(height));
    int64_t handle = 0;
    try {
        handle = r744::editor_bridge::surface_create(window, width, height, density);
    } catch (const std::exception& e) {
        jni_log(std::string("editorSurfaceCreate exception: ") + e.what());
    } catch (...) {
        jni_log("editorSurfaceCreate exception: unknown");
    }
    clear_exception(env);
    if (!handle) ANativeWindow_release(window);
    return static_cast<jlong>(handle);
#else
    (void)env;
    (void)surface;
    return 0;
#endif
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorSurfaceDestroy(JNIEnv* env, jclass,
                                                                                 jlong handle) {
    guard_jni_void(env, "editorSurfaceDestroy",
                   [&] { r744::editor_bridge::surface_destroy(handle); });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeBridge_editorViewport(JNIEnv* env, jclass, jint width,
                                                                           jint height, jint inset,
                                                                           jfloat density) {
    guard_jni_void(env, "editorViewport", [&] {
        int w = std::clamp<jint>(width, 0, 16384);
        int h = std::clamp<jint>(height, 0, 16384);
        int i = std::clamp<jint>(inset, 0, 16384);
        float d = std::isfinite(density) && density > 0
                      ? std::clamp(density, 0.25f, 16.0f)
                      : 1.0f;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (w > 0) g_editor.viewport_width = w;
            if (h > 0) g_editor.viewport_height = h;
            g_editor.viewport_inset = i;
            g_editor.density = d;
        }
        r744::editor_bridge::viewport(w, h, i, d);
    });
}

JNIEXPORT jboolean JNICALL Java_org_dev_runtime744_NativeBridge_enableEditor(JNIEnv* env, jclass) {
    return guard_jni(env, "enableEditor", [&]() -> jboolean {
        std::string root;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            root = g_workspace_root;
        }
        return r744::editor_bridge::enable(root) ? JNI_TRUE : JNI_FALSE;
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_installCrashHandler(
    JNIEnv* env, jclass, jobject, jstring directory) {
    return guard_jni(env, "installCrashHandler", [&]() -> jstring {
        std::string path = from_jstring(env, directory);
        if (path.size() > 4096) path.clear();
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(path, ec);
            std::lock_guard<std::mutex> lock(g_mu);
            g_crash_dir = path;
        }
        return to_jstring(env, r744::crash::install(path).summary());
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_installEngine(JNIEnv* env, jclass,
                                                                             jboolean emulator) {
    return guard_jni(env, "installEngine", [&]() -> jstring {
        std::string error;
        bool ok = r744::install_engine(emulator == JNI_TRUE, error);
        if (error.size() > 4096) error.resize(4096);
        return to_jstring(env, std::string(ok ? "code=0; " : "code=1; ") + error);
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_jobState(JNIEnv* env, jclass,
                                                                        jstring status) {
    return guard_jni(env, "jobState", [&]() -> jstring {
        std::string state;
        if (!json_string_field(from_jstring(env, status), "state", state))
            return to_jstring(env, "");
        return to_jstring(env, state);
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_lastSubmitError(JNIEnv* env, jclass) {
    return guard_jni(env, "lastSubmitError", [&]() -> jstring {
        std::string error;
        {
            std::lock_guard<std::mutex> lock(g_mu);
            error = g_last_submit_error;
        }
        return to_jstring(env, error);
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_pause(JNIEnv* env, jclass) {
    return guard_jni(env, "pause", [&]() -> jstring {
        r744::set_engine_paused(true);
        return to_jstring(env, "code=0; Paused");
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_preflight(JNIEnv* env, jclass) {
    return guard_jni(env, "preflight", [&]() -> jstring {
        return to_jstring(env, r744::preflight::run().summary("preflight"));
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_probeOwnedVm(JNIEnv* env, jclass) {
    return guard_jni(env, "probeOwnedVm", [&]() -> jstring {
        return to_jstring(env, r744::preflight::probe_owned_vm().summary("owned-vm"));
    });
}

JNIEXPORT jbyteArray JNICALL Java_org_dev_runtime744_NativeBridge_scriptSource(JNIEnv* env, jclass,
                                                                               jstring name) {
    return guard_jni(env, "scriptSource", [&]() -> jbyteArray {
    std::string file_name = from_jstring(env, name);
    if (!valid_script_name(file_name)) return nullptr;
    std::string root;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        root = g_workspace_root;
    }
    if (root.empty()) return nullptr;
    std::filesystem::path path = std::filesystem::path(root) / "Scripts" / file_name;
    std::error_code ec;
    auto link_status = std::filesystem::symlink_status(path, ec);
    if (ec || link_status.type() != std::filesystem::file_type::regular ||
        std::filesystem::file_size(path, ec) > 8 * 1024 * 1024 || ec)
        return nullptr;
    std::string data;
    if (!r744::overlay_state::read_whole(path.string(), 8 * 1024 * 1024, data) || data.empty())
        return nullptr;
    return to_jbytes(env, data);
    });
}

JNIEXPORT jstring JNICALL Java_org_dev_runtime744_NativeBridge_status(JNIEnv* env, jclass,
                                                                      jlong ticket) {
    return guard_jni(env, "status", [&]() -> jstring {
        return to_jstring(env,
                          r744::job_status_json(static_cast<uint64_t>(ticket)));
    });
}

JNIEXPORT jlong JNICALL Java_org_dev_runtime744_NativeBridge_submit(JNIEnv* env, jclass,
                                                                     jbyteArray source) {
    return guard_jni(env, "submit", [&]() -> jlong {
    if (!source) {
        std::lock_guard<std::mutex> lock(g_mu);
        g_last_submit_error = "executor is not accepting work";
        return 0;
    }
    jsize length = env->GetArrayLength(source);
    if (length < 0 || length > 16 * 1024 * 1024) {
        clear_exception(env);
        std::lock_guard<std::mutex> lock(g_mu);
        g_last_submit_error = "script source is too large";
        return 0;
    }
    std::string text(static_cast<std::size_t>(length), '\0');
    if (length > 0)
        env->GetByteArrayRegion(source, 0, length, reinterpret_cast<jbyte*>(text.data()));
    if (clear_exception(env)) return 0;
    uint64_t ticket = 0;
    std::string error;
    if (!r744::submit_engine(text, ticket, error)) {
        if (error.size() > 4096) error.resize(4096);
        std::lock_guard<std::mutex> lock(g_mu);
        g_last_submit_error = error;
        return 0;
    }
    return static_cast<jlong>(ticket);
    });
}

JNIEXPORT void JNICALL Java_org_dev_runtime744_NativeUserInterface_reply(JNIEnv* env, jclass,
                                                                         jlong id,
                                                                         jbyteArray payload) {
    guard_jni_void(env, "reply", [&] {
        std::string raw_payload;
        if (payload) {
            jsize length = env->GetArrayLength(payload);
            if (length < 0 || length > 16 * 1024 * 1024 + 1) {
                clear_exception(env);
                raw_payload = std::string(1, char(2)) + "UI reply is too large";
            } else {
                raw_payload.assign(static_cast<std::size_t>(length), '\0');
                if (length > 0)
                    env->GetByteArrayRegion(
                        payload, 0, length,
                        reinterpret_cast<jbyte*>(raw_payload.data()));
                if (clear_exception(env))
                    raw_payload =
                        std::string(1, char(2)) + "UI reply failed";
            }
        }
        r744::host::deliver_ui_reply(static_cast<uint64_t>(id), raw_payload);
    });
}

}
