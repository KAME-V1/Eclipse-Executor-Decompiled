#include "license.h"
#include <chrono>
#include <cstring>
#include <utility>
#include <vector>

namespace r744 {

std::string engine_username();

struct HttpRequest {
    std::string method, url, body, ca_info;
    std::vector<std::pair<std::string, std::string>> headers;
    int timeout_ms = 0;
};
struct HttpResponse { long status = 0; std::string body; };
HttpResponse perform_http(const HttpRequest&, const std::atomic<bool>&);
std::string http_body_error(const HttpResponse&);

namespace license {
namespace {

struct Json {
    static bool parse(std::string_view text, Json& out);
    bool is_object() const;
    int member(std::string_view key) const;
    bool string(int node, std::string& out) const;
    bool int64(int node, long& out) const;
};

std::string json_error_message(std::string_view body);
std::string sanitize_error(std::string_view s);

std::string_view trim(std::string_view s);
std::string json_escape(std::string_view s);

LicenseVerification fail(const char* error) { return {false, {}, error}; }

}

bool base64url_decode(std::string_view in, std::string& out) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '-') return 62;
        if (c == '_') return 63;
        return -1;
    };
    out.clear();
    uint32_t acc = 0; int bits = 0;
    for (char c : in) {
        int v = val(c);
        if (v < 0) return false;
        acc = (acc << 6) | uint32_t(v); bits += 6;
        if (bits >= 8) { bits -= 8; out += char((acc >> bits) & 0xff); }
    }
    return true;
}

LicenseVerification verify_license_jwt(std::string_view jwt_in,
                                       std::span<const uint8_t, 32> pubkey,
                                       std::string_view expected_hwid,
                                       long now) {
    std::string_view jwt = trim(jwt_in);
    if (jwt.empty() || jwt.size() > 16384) return fail("Invalid license token");
    bool all_zero = true;
    for (uint8_t b : pubkey) all_zero &= (b == 0);
    if (all_zero) return fail("License verification key is not configured");
    if (expected_hwid.empty()) return fail("Device identifier is unavailable");

    size_t d1 = jwt.find('.'), d2 = (d1 == std::string_view::npos)
                                        ? d1 : jwt.find('.', d1 + 1);
    if (d1 == std::string_view::npos || d2 == std::string_view::npos ||
        jwt.find('.', d2 + 1) != std::string_view::npos ||
        d1 == 0 || d2 == d1 + 1 || d2 + 1 == jwt.size())
        return fail("Invalid license token format");
    std::string_view p0 = jwt.substr(0, d1), p1 = jwt.substr(d1 + 1, d2 - d1 - 1),
                     p2 = jwt.substr(d2 + 1);

    std::string header, payload, sig;
    if (!base64url_decode(p0, header) || !base64url_decode(p1, payload) ||
        !base64url_decode(p2, sig))
        return fail("Malformed license token encoding");
    if (sig.size() != 64) return fail("Malformed license token encoding");

    Json hj;
    if (!Json::parse(header, hj) || !hj.is_object())
        return fail("Malformed license token header");
    std::string alg;
    if (!hj.string(hj.member("alg"), alg) || alg != "EdDSA")  
        return fail("Unsupported license token algorithm");

    std::string signing_input = std::string(p0) + "." + std::string(p1);
    if (!crypt::ed25519_verify(pubkey, signing_input,
                               std::span<const uint8_t, 64>(
                                   reinterpret_cast<const uint8_t*>(sig.data()), 64)))
        return fail("Invalid license token signature");

    Json pj;
    if (!Json::parse(payload, pj) || !pj.is_object())
        return fail("Malformed license token payload");

    LicenseClaims claims;
    if (!pj.string(pj.member("hwid"), claims.hwid) || claims.hwid.empty())
        return fail("License token is missing HWID");
    long exp = 0;
    if (!pj.int64(pj.member("exp"), exp))
        return fail("License token is missing expiration");
    claims.exp = exp;
    if (int n = pj.member("iat"); n >= 0) {  
        long iat = 0;
        if (!pj.int64(n, iat)) return fail("Malformed license token issued-at");
        claims.iat = iat;
    }
    if (int n = pj.member("username"); n >= 0) {  
        if (!pj.string(n, claims.username))
            return fail("Malformed license token username");
    }

    if (claims.hwid.size() != expected_hwid.size() ||
        std::memcmp(claims.hwid.data(), expected_hwid.data(), claims.hwid.size()) != 0)
        return fail("License HWID does not match this device");  

    long t = now > 0 ? now
                     : long(std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::system_clock::now().time_since_epoch()).count());
    if (t >= claims.exp) return fail("License key has expired");  
    return {true, claims, ""};
}

LicenseVerification verify_license_jwt(std::string_view jwt, std::string_view pubkey_hex,
                                       std::string_view expected_hwid, long now) {
    std::array<uint8_t, 32> pubkey{};
    if (!crypt::parse_hex_32(pubkey_hex, pubkey))
        return fail("License verification key is invalid");
    return verify_license_jwt(jwt, std::span<const uint8_t, 32>(pubkey), expected_hwid, now);
}

bool extract_jwt_from_response(std::string_view body_in, std::string& jwt, std::string& err) {
    std::string_view body = trim(body_in);
    if (body.empty()) { err = "Empty response from license server"; return false; }
    if (body.front() == '{') {
        if (body.size() > 65536) {  }
        Json j;
        if (Json::parse(body, j) && j.is_object()) {
            for (const char* k : {"token", "jwt", "access_token"}) {
                std::string v;
                if (j.string(j.member(k), v) && !v.empty()) { jwt = v; return true; }
            }
        }
        std::string e = json_error_message(body);
        err = e.empty() ? "License response did not contain a token" : e;
        return false;
    }
    if (body.front() == '"') {  
        Json j; std::string v;
        if (Json::parse(body, j) && j.string(0, v)) { jwt = v; return true; }
        err = "License response did not contain a token"; return false;  
    }
    jwt = std::string(body);
    return true;
}

LicenseActivation activate_license_key(const ActivateParams& params,
                                       const std::atomic<bool>& cancel) {
    std::string_view key = trim(params.key);
    if (key.empty()) return {false, {}, {}, "Enter your key to continue"};
    if (params.hwid.empty()) return {false, {}, {}, "Device identifier is unavailable"};

    std::array<uint8_t, 32> pubkey{};
    if (!crypt::parse_hex_32(params.verify_key_hex.empty() ? kEmbeddedPubkeyHex
                                                           : params.verify_key_hex, pubkey))
        return {false, {}, {}, "License verification key is invalid"};
    bool all_zero = true;
    for (uint8_t b : pubkey) all_zero &= (b == 0);
    if (all_zero) return {false, {}, {}, "License verification key is not configured"};

    HttpRequest req;
    req.method = "POST";
    req.url = params.endpoint.empty() ? "https://eclipse.download/api/license/activate"  
                                      : params.endpoint;
    req.timeout_ms = params.timeout_ms ? params.timeout_ms : 15000;
    req.ca_info = params.ca_info;
    req.body = "{\"key\":\"" + json_escape(key) + "\"}";
    req.headers = {
        {"Content-Type", "application/json"},
        {"Accept", "application/json, text/plain"},
        {"User-Agent", "Eclipse/1.0"},
        {"x-eclipse-hwid", params.hwid},  
        {"x-eclipse-username", params.username.empty() ? "unknown" : params.username},  
    };
    HttpResponse resp = perform_http(req, cancel);
    if (!http_body_error(resp).empty()) {
        std::string e = sanitize_error(json_error_message(resp.body));
        if (e.empty())
            e = "HTTP request failed with status " + std::to_string(resp.status);
        return {false, {}, {}, e};
    }
    std::string jwt, extract_err;
    extract_jwt_from_response(resp.body, jwt, extract_err);
    auto v = verify_license_jwt(jwt, std::span<const uint8_t, 32>(pubkey), params.hwid, 0);
    if (!v.ok) return {false, {}, {}, v.error};
    return {true, jwt, v.claims, ""};  
}

}

ui::LicenseGate make_license_gate() {
    ui::LicenseGate gate;

    gate.has_token = [] {
        return overlay_state::has_license_token();
    };

    gate.check_cached = []() -> ui::LicenseOutcome {
        std::string path = overlay_state::path_of("/license.jwt");
        std::string jwt;
        if (path.empty() || !overlay_state::read_whole(path, 16384, jwt) || jwt.empty())
            return {false, "", ""};  
        DeviceIdentifier dev = device_identifier();
        if (dev.hwid.empty()) return {false, dev.error, ""};
        auto v = license::verify_license_jwt(jwt, std::string_view(kEmbeddedPubkeyHex),
                                             dev.hwid, 0);
        if (!v.ok) {
            overlay_state::clear_license_token();
            return {false, v.error, ""};
        }
        return {true, "", v.claims.username};
    };

    gate.activate = [](std::string_view key,
                       const std::atomic<bool>& cancel) -> ui::LicenseOutcome {
        DeviceIdentifier dev = device_identifier();
        if (dev.hwid.empty()) return {false, dev.error, ""};
        license::ActivateParams p;
        p.key = std::string(key);
        p.hwid = dev.hwid;
        p.username = engine_username();
        p.endpoint = "";        
        p.verify_key_hex = "";  
        p.ca_info = "";         
        p.timeout_ms = 15000;
        auto r = license::activate_license_key(p, cancel);
        if (!r.ok) return {false, r.error, ""};
        std::string path = overlay_state::path_of("/license.jwt");
        if (r.jwt.size() <= 16384 && !path.empty())
            overlay_state::write_whole(path, r.jwt);
        return {true, "", r.claims.username};
    };

    gate.discord_url = [] {
        return std::string("https://discord.gg/eclipse-executor");
    };
    return gate;
}

}
