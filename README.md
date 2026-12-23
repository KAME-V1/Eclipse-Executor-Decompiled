# Eclipse

Decompiled by kame_v1.

I'm pretty sure this is the only executor that can let u join pc servers on mm2.

Fully decompiled: all 4 dex files decompiled to Java, the native `libruntime744.so` runtime decompiled function by function (2,247 / 2,247 functions), and the resources and AndroidManifest decoded. Only the Eclipse parts are kept here, cleaned up so the source is actually readable.

## Layout

- `src/main/java/org/dev/runtime744/` — the 13 Java classes (Bootstrap, EditorOverlay, DocumentFiles, ControlServer, NativeBridge, …)
- `src/main/cpp/` — native runtime source from `libruntime744.so`, grouped by system: `core/`, `runtime/`, `luau/`, `editor/`, `network/`, `roblox/`, `platform/`, `rust/`
- `src/main/AndroidManifest.xml`
- `src/main/assets/Ausfuhrer/` — config + client profile
- `third_party/` — luau, imgui, curl/mbedtls source it uses, with licenses

**Decompiled ≠ Source code**
