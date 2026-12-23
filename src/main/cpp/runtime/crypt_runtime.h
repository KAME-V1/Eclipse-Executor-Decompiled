#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace r744::crypt_runtime {

enum class Base64Variant { Standard, UrlSafe };

struct Base64Options {
    Base64Variant variant = Base64Variant::Standard;
    bool padding = true;
};

std::string base64_encode(std::string_view data, Base64Options options = {});
bool base64_decode(std::string_view data, std::string& out,
                   std::string& error, Base64Options options = {});
std::size_t base64_encoded_size(std::size_t size, bool padding = true);
bool base64_encode_to(std::string_view data, char* out, std::size_t capacity,
                      std::size_t& written, Base64Options options = {});
bool base64_decode_to(std::string_view data, char* out, std::size_t capacity,
                      std::size_t& written, std::string& error,
                      Base64Options options = {});

std::string base64url_encode(std::string_view data, bool padding = false);
bool base64url_decode(std::string_view data, std::string& out,
                      std::string& error);

std::string hex_encode(std::span<const uint8_t> data, bool upper = false);
std::string hex_encode(std::string_view data, bool upper = false);
bool hex_decode(std::string_view text, std::string& out, std::string& error);

struct UrlOptions {
    bool plus_for_space = false;
    bool plus_as_space = true;
};

std::string url_encode(std::string_view data, UrlOptions options = {});
bool url_decode(std::string_view data, std::string& out, std::string& error,
                UrlOptions options = {});

enum class Cipher { Aes, Rc4, Xor };
enum class CipherMode { Ecb, Cbc, Cfb, Ofb, Ctr, Gcm, Stream };
enum class Padding { Pkcs7, None };

struct CipherSpec {
    Cipher cipher = Cipher::Aes;
    CipherMode mode = CipherMode::Cbc;
    Padding padding = Padding::Pkcs7;
    std::size_t key_bits = 0;
};

bool parse_cipher_spec(std::string_view text, CipherSpec& spec,
                       std::string& error);
const char* to_string(CipherSpec spec);

bool custom_encrypt(std::string_view data, std::string_view key,
                    std::string_view iv, std::string_view spec_text,
                    std::string& out, std::string& error);
bool custom_decrypt(std::string_view data, std::string_view key,
                    std::string_view iv, std::string_view spec_text,
                    std::string& out, std::string& error);
bool custom_encrypt(std::string_view data, std::string_view key,
                    std::string_view iv, CipherSpec spec, std::string& out,
                    std::string& error);
bool custom_decrypt(std::string_view data, std::string_view key,
                    std::string_view iv, CipherSpec spec, std::string& out,
                    std::string& error);

bool custom_encrypt_b64(std::string_view data, std::string_view key,
                        std::string_view iv, std::string_view spec_text,
                        std::string& out, std::string& iv_out,
                        std::string& error);
bool custom_decrypt_b64(std::string_view data, std::string_view key,
                        std::string_view iv, std::string_view spec_text,
                        std::string& out, std::string& error);

}
