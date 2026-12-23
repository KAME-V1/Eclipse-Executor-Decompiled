#pragma once
#include "overlay_state.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace r744 {

extern const char kEmbeddedPubkeyHex[];

namespace crypt {
bool ed25519_verify(std::span<const uint8_t, 32> pubkey,
                    std::string_view msg,
                    std::span<const uint8_t, 64> sig);

bool parse_hex_32(std::string_view hex, std::array<uint8_t, 32>& out);
}

namespace license {

struct LicenseClaims {
    std::string hwid;
    std::string username;
    int64_t iat = 0;
    int64_t exp = 0;
};
struct LicenseVerification {
    bool ok = false;
    LicenseClaims claims;
    std::string error;
};

struct ActivateParams {
    std::string key;
    std::string hwid;
    std::string username;
    std::string endpoint;
    std::string verify_key_hex;
    std::string ca_info;
    int timeout_ms = 15000;
};

struct LicenseActivation {
    bool ok = false;
    std::string jwt;
    LicenseClaims claims;
    std::string error;
};

bool base64url_decode(std::string_view in, std::string& out);

LicenseVerification verify_license_jwt(std::string_view jwt,
                                       std::span<const uint8_t, 32> pubkey,
                                       std::string_view expected_hwid,
                                       long now);
LicenseVerification verify_license_jwt(std::string_view jwt,
                                       std::string_view pubkey_hex,
                                       std::string_view expected_hwid,
                                       long now);

bool extract_jwt_from_response(std::string_view body, std::string& jwt, std::string& err);

LicenseActivation activate_license_key(const ActivateParams& params,
                                       const std::atomic<bool>& cancel);
}

namespace ui {
struct LicenseOutcome {
    bool ok = false;
    std::string error;
    std::string username;
};
struct LicenseGate {
    std::function<bool()> has_token;
    std::function<LicenseOutcome()> check_cached;
    std::function<LicenseOutcome(std::string_view, const std::atomic<bool>&)> activate;
    std::function<std::string()> discord_url;
};
}

ui::LicenseGate make_license_gate();

}
