# Vendored static libcurl + mbedTLS (Android arm64-v8a)

Android has no public `libcurl.so`, so `http_client.cpp` cannot dlopen it
on-device. The original `libruntime744.so` statically linked libcurl with
the mbedTLS backend (`Curl_ssl_mbedtls`, mbedTLS 3.6.7); this directory
reproduces that.

## Contents

- libcurl **8.24.0** (latest stable, 2026-12-09), mbedTLS backend only
- mbedTLS **3.6.7** (same version as the original; 3.6.8 exists upstream)
- `lib/arm64-v8a/*.a` — static, PIC, Release, debug-stripped, built with
  NDK 26.3.11579264, `android-26` (project minSdk), `c++_static`
  - libcurl.a 1,825,410 B; libmbedtls.a 643,920 B; libmbedx509.a 142,220 B;
    libmbedcrypto.a 1,341,678 B; libeverest.a 2,576 B; libp256m.a 1,776 B
  - total archives 3,957,580 B; headers (`include/{curl,mbedtls,psa}`) 2.5 MB
- `CMakeLists.txt` — defines `eclipse_curl_static` (see usage in the file)
- `build.sh` — downloads the pinned tarballs, verifies SHA-256, rebuilds
  everything into this directory
- `test/` — smoke TU + CMake that links `http_client.cpp` against the
  vendored archives
- `LICENSE-curl.txt`, `LICENSE-mbedtls.txt`

Source tarballs (verified in `build.sh`):
- `curl-8.24.0.tar.xz` from curl.se, sha256
  `fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174`
- `mbedtls-3.6.7.tar.bz2` from GitHub Mbed-TLS releases, sha256
  `a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6`

## Build configuration

curl: protocols `http https ws wss` only (ftp/file/ldap/rtsp/dict/telnet/
tftp/pop3/imap/smtp/gopher/mqtt/ipfs disabled — `http_client` already
restricts to http,https), threaded resolver, IPv6, system zlib
(`Accept-Encoding` gzip/deflate), no nghttp2 (HTTP/1.1 only), no
brotli/zstd/libpsl/libidn2, no baked CA bundle/path.

TLS verification: `http_client` sets `CURLOPT_CAPATH` to the Android system
cacerts dir (`/apex/com.android.conscrypt/cacerts` or
`/system/etc/security/cacerts`); curl's mbedTLS backend reads it with
`mbedtls_x509_crt_parse_path`, so VERIFYPEER=1/VERIFYHOST=2 work on-device
with no bundled CA file. Note this re-parses the whole CA directory per
connection — same as the original design.

## Integration

`app/src/main/cpp/http_curl_static.h` binds `http_client.cpp`'s function
table directly to the static `curl_*` symbols when `ECLIPSE_STATIC_CURL`
is defined (the CMake target defines it). Without it, the dlopen path is
unchanged for host builds. The consumer still has to add `http_client.cpp`
to its sources, `add_subdirectory(.../third_party/curl)` and link
`eclipse_curl_static`; the fragment also passes `--exclude-libs` so
`curl_*`/`mbedtls_*` stay out of the `.so` dynamic symbol table.

Verified: `test/` builds with the NDK toolchain (arm64-v8a, android-26)
into a 2.0 MB PIE (1.4 MB stripped) whose only NEEDED libs are
libz/libdl/libm/libc — no libcurl. Not run on-device.
