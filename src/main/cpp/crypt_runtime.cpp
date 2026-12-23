#include "crypt_runtime.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <random>

namespace r744::crypt_runtime {
namespace {

bool fail(std::string& error, const char* message) {
    error = message;
    return false;
}

const char* alphabet(Base64Variant variant) {
    return variant == Base64Variant::UrlSafe
               ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
               : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}

int base64_value(char c, Base64Variant variant) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (variant == Base64Variant::UrlSafe) {
        if (c == '-') return 62;
        if (c == '_') return 63;
    } else {
        if (c == '+') return 62;
        if (c == '/') return 63;
    }
    return -1;
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string upper_alnum(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out += c;
    }
    return out;
}

bool erase_once(std::string& text, std::string_view token) {
    std::size_t pos = text.find(token);
    if (pos == std::string::npos) return false;
    text.erase(pos, token.size());
    return true;
}

struct Aes {
    std::array<uint8_t, 256> sbox{};
    std::array<uint8_t, 256> inv_sbox{};
    std::array<uint8_t, 240> round_key{};
    int rounds = 0;

    static uint8_t gf_mul(uint8_t a, uint8_t b) {
        uint8_t result = 0;
        while (b) {
            if (b & 1) result ^= a;
            a = static_cast<uint8_t>((a << 1) ^ ((a & 0x80) ? 0x1b : 0));
            b >>= 1;
        }
        return result;
    }

    bool init(std::string_view key) {
        if (key.size() != 16 && key.size() != 24 && key.size() != 32)
            return false;
        for (int i = 0; i < 256; ++i) {
            uint8_t inverse = 0;
            if (i != 0) {
                uint8_t value = 1;
                for (int e = 0; e < 254; ++e)
                    value = gf_mul(value, static_cast<uint8_t>(i));
                inverse = value;
            }
            uint8_t s = inverse;
            s ^= static_cast<uint8_t>((inverse << 1) | (inverse >> 7));
            s ^= static_cast<uint8_t>((inverse << 2) | (inverse >> 6));
            s ^= static_cast<uint8_t>((inverse << 3) | (inverse >> 5));
            s ^= static_cast<uint8_t>((inverse << 4) | (inverse >> 4));
            s ^= 0x63;
            sbox[static_cast<std::size_t>(i)] = s;
            inv_sbox[s] = static_cast<uint8_t>(i);
        }
        int nk = static_cast<int>(key.size()) / 4;
        rounds = nk + 6;
        std::memcpy(round_key.data(), key.data(), key.size());
        uint8_t rcon = 1;
        for (int i = nk; i < 4 * (rounds + 1); ++i) {
            uint8_t temp[4];
            std::memcpy(temp, round_key.data() + 4 * (i - 1), 4);
            if (i % nk == 0) {
                uint8_t t = temp[0];
                temp[0] = static_cast<uint8_t>(sbox[temp[1]] ^ rcon);
                temp[1] = sbox[temp[2]];
                temp[2] = sbox[temp[3]];
                temp[3] = sbox[t];
                rcon = gf_mul(rcon, 2);
            } else if (nk > 6 && i % nk == 4) {
                for (uint8_t& b : temp) b = sbox[b];
            }
            for (int j = 0; j < 4; ++j)
                round_key[static_cast<std::size_t>(4 * i + j)] =
                    round_key[static_cast<std::size_t>(4 * (i - nk) + j)] ^
                    temp[j];
        }
        return true;
    }

    void add_round_key(uint8_t state[16], int round) const {
        for (int i = 0; i < 16; ++i)
            state[i] ^= round_key[static_cast<std::size_t>(16 * round + i)];
    }

    static void shift_rows(uint8_t s[16], bool inverse) {
        uint8_t copy[16];
        std::memcpy(copy, s, 16);
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col) {
                int from = inverse ? (col - row + 4) % 4 : (col + row) % 4;
                s[4 * col + row] = copy[4 * from + row];
            }
    }

    void mix_columns(uint8_t s[16], bool inverse) const {
        for (int col = 0; col < 4; ++col) {
            uint8_t* a = s + 4 * col;
            uint8_t b[4];
            if (!inverse) {
                b[0] = gf_mul(a[0], 2) ^ gf_mul(a[1], 3) ^ a[2] ^ a[3];
                b[1] = a[0] ^ gf_mul(a[1], 2) ^ gf_mul(a[2], 3) ^ a[3];
                b[2] = a[0] ^ a[1] ^ gf_mul(a[2], 2) ^ gf_mul(a[3], 3);
                b[3] = gf_mul(a[0], 3) ^ a[1] ^ a[2] ^ gf_mul(a[3], 2);
            } else {
                b[0] = gf_mul(a[0], 14) ^ gf_mul(a[1], 11) ^
                       gf_mul(a[2], 13) ^ gf_mul(a[3], 9);
                b[1] = gf_mul(a[0], 9) ^ gf_mul(a[1], 14) ^
                       gf_mul(a[2], 11) ^ gf_mul(a[3], 13);
                b[2] = gf_mul(a[0], 13) ^ gf_mul(a[1], 9) ^
                       gf_mul(a[2], 14) ^ gf_mul(a[3], 11);
                b[3] = gf_mul(a[0], 11) ^ gf_mul(a[1], 13) ^
                       gf_mul(a[2], 9) ^ gf_mul(a[3], 14);
            }
            std::memcpy(a, b, 4);
        }
    }

    void encrypt_block(const uint8_t in[16], uint8_t out[16]) const {
        uint8_t s[16];
        std::memcpy(s, in, 16);
        add_round_key(s, 0);
        for (int round = 1; round < rounds; ++round) {
            for (uint8_t& b : s) b = sbox[b];
            shift_rows(s, false);
            mix_columns(s, false);
            add_round_key(s, round);
        }
        for (uint8_t& b : s) b = sbox[b];
        shift_rows(s, false);
        add_round_key(s, rounds);
        std::memcpy(out, s, 16);
    }

    void decrypt_block(const uint8_t in[16], uint8_t out[16]) const {
        uint8_t s[16];
        std::memcpy(s, in, 16);
        add_round_key(s, rounds);
        for (int round = rounds - 1; round >= 1; --round) {
            shift_rows(s, true);
            for (uint8_t& b : s) b = inv_sbox[b];
            add_round_key(s, round);
            mix_columns(s, true);
        }
        shift_rows(s, true);
        for (uint8_t& b : s) b = inv_sbox[b];
        add_round_key(s, 0);
        std::memcpy(out, s, 16);
    }
};

using Block = std::array<uint8_t, 16>;

Block ghash_mul(const Block& x, const Block& y) {
    Block z{};
    Block v = y;
    for (int i = 0; i < 128; ++i) {
        if ((x[static_cast<std::size_t>(i / 8)] >> (7 - i % 8)) & 1)
            for (int j = 0; j < 16; ++j)
                z[static_cast<std::size_t>(j)] ^= v[static_cast<std::size_t>(j)];
        bool lsb = (v[15] & 1) != 0;
        for (int j = 15; j > 0; --j)
            v[static_cast<std::size_t>(j)] = static_cast<uint8_t>(
                (v[static_cast<std::size_t>(j)] >> 1) |
                ((v[static_cast<std::size_t>(j - 1)] & 1) << 7));
        v[0] >>= 1;
        if (lsb) v[0] ^= 0xe1;
    }
    return z;
}

Block ghash(const Block& h, std::string_view data, bool append_lengths,
            uint64_t aad_bits = 0) {
    Block y{};
    std::size_t off = 0;
    while (off < data.size()) {
        std::size_t chunk = std::min<std::size_t>(16, data.size() - off);
        for (std::size_t i = 0; i < chunk; ++i)
            y[i] ^= static_cast<uint8_t>(data[off + i]);
        y = ghash_mul(y, h);
        off += chunk;
    }
    if (append_lengths) {
        uint64_t data_bits = static_cast<uint64_t>(data.size()) * 8;
        for (int i = 0; i < 8; ++i) {
            y[static_cast<std::size_t>(i)] ^=
                static_cast<uint8_t>(aad_bits >> (56 - 8 * i));
            y[static_cast<std::size_t>(8 + i)] ^=
                static_cast<uint8_t>(data_bits >> (56 - 8 * i));
        }
        y = ghash_mul(y, h);
    }
    return y;
}

void inc32(Block& counter) {
    for (int i = 15; i >= 12; --i)
        if (++counter[static_cast<std::size_t>(i)] != 0) break;
}

bool aes_crypt(bool encrypt, std::string_view data, std::string_view key,
               std::string_view iv, CipherSpec spec, std::string& out,
               std::string& error) {
    Aes aes;
    if (!aes.init(key))
        return fail(error, "AES key must be 16, 24 or 32 bytes");
    if (spec.key_bits != 0 && key.size() * 8 != spec.key_bits)
        return fail(error, "AES key size does not match cipher spec");
    bool block_mode = spec.mode == CipherMode::Ecb ||
                      spec.mode == CipherMode::Cbc;
    if (spec.mode != CipherMode::Ecb && spec.mode != CipherMode::Gcm &&
        iv.size() < 16)
        return fail(error, "AES requires at least 16 IV bytes");
    if (spec.mode == CipherMode::Gcm && iv.empty())
        return fail(error, "AES-GCM requires an IV");

    if (spec.mode == CipherMode::Gcm) {
        std::string_view cipher_text = data;
        Block given_tag{};
        if (!encrypt) {
            if (data.size() < 16)
                return fail(error, "AES-GCM ciphertext is missing its tag");
            cipher_text = data.substr(0, data.size() - 16);
            std::memcpy(given_tag.data(), data.data() + data.size() - 16, 16);
        }
        Block zero{};
        Block h{};
        aes.encrypt_block(zero.data(), h.data());
        Block j0{};
        if (iv.size() == 12) {
            std::memcpy(j0.data(), iv.data(), 12);
            j0[15] = 1;
        } else {
            j0 = ghash(h, iv, true);
        }
        Block counter = j0;
        out.clear();
        for (std::size_t off = 0; off < cipher_text.size(); off += 16) {
            inc32(counter);
            Block keystream{};
            aes.encrypt_block(counter.data(), keystream.data());
            std::size_t chunk =
                std::min<std::size_t>(16, cipher_text.size() - off);
            for (std::size_t i = 0; i < chunk; ++i)
                out.push_back(static_cast<char>(
                    static_cast<uint8_t>(cipher_text[off + i]) ^
                    keystream[i]));
        }
        std::string_view authenticated = encrypt ? std::string_view(out)
                                                 : cipher_text;
        Block s = ghash(h, authenticated, true);
        Block mask{};
        aes.encrypt_block(j0.data(), mask.data());
        Block tag{};
        for (int i = 0; i < 16; ++i)
            tag[static_cast<std::size_t>(i)] =
                s[static_cast<std::size_t>(i)] ^
                mask[static_cast<std::size_t>(i)];
        if (encrypt) {
            out.append(reinterpret_cast<const char*>(tag.data()), 16);
        } else {
            uint8_t diff = 0;
            for (int i = 0; i < 16; ++i)
                diff |= static_cast<uint8_t>(
                    tag[static_cast<std::size_t>(i)] ^
                    given_tag[static_cast<std::size_t>(i)]);
            if (diff != 0) {
                out.clear();
                return fail(error, "AES-GCM authentication failed");
            }
        }
        error.clear();
        return true;
    }

    std::string input(data);
    if (encrypt && block_mode && spec.padding == Padding::Pkcs7) {
        std::size_t pad = 16 - input.size() % 16;
        input.append(pad, static_cast<char>(pad));
    }
    if (block_mode && input.size() % 16 != 0)
        return fail(error, spec.mode == CipherMode::Cbc
                               ? "invalid AES-CBC ciphertext length"
                               : "invalid AES-ECB ciphertext length");
    Block state{};
    if (spec.mode != CipherMode::Ecb)
        std::memcpy(state.data(), iv.data(), 16);
    out.clear();
    for (std::size_t off = 0; off < input.size(); off += 16) {
        std::size_t chunk = std::min<std::size_t>(16, input.size() - off);
        Block block{};
        Block result{};
        std::memcpy(block.data(), input.data() + off, chunk);
        if (spec.mode == CipherMode::Ecb) {
            if (encrypt)
                aes.encrypt_block(block.data(), result.data());
            else
                aes.decrypt_block(block.data(), result.data());
        } else if (spec.mode == CipherMode::Cbc) {
            if (encrypt) {
                for (int i = 0; i < 16; ++i)
                    block[static_cast<std::size_t>(i)] ^=
                        state[static_cast<std::size_t>(i)];
                aes.encrypt_block(block.data(), result.data());
                state = result;
            } else {
                aes.decrypt_block(block.data(), result.data());
                for (int i = 0; i < 16; ++i)
                    result[static_cast<std::size_t>(i)] ^=
                        state[static_cast<std::size_t>(i)];
                state = block;
            }
        } else {
            Block keystream{};
            aes.encrypt_block(state.data(), keystream.data());
            for (std::size_t i = 0; i < chunk; ++i)
                result[i] = block[i] ^ keystream[i];
            if (spec.mode == CipherMode::Cfb) {
                if (chunk == 16) state = encrypt ? result : block;
            } else if (spec.mode == CipherMode::Ofb) {
                state = keystream;
            } else {
                for (int i = 15; i >= 0; --i)
                    if (++state[static_cast<std::size_t>(i)] != 0) break;
            }
        }
        out.append(reinterpret_cast<const char*>(result.data()), chunk);
    }
    if (!encrypt && block_mode && spec.padding == Padding::Pkcs7) {
        if (out.empty()) return fail(error, "invalid PKCS7 padding");
        uint8_t pad = static_cast<uint8_t>(out.back());
        if (pad == 0 || pad > 16 || pad > out.size())
            return fail(error, "invalid PKCS7 padding");
        for (std::size_t i = out.size() - pad; i < out.size(); ++i)
            if (static_cast<uint8_t>(out[i]) != pad)
                return fail(error, "invalid PKCS7 padding");
        out.resize(out.size() - pad);
    }
    error.clear();
    return true;
}

bool rc4_crypt(std::string_view data, std::string_view key, std::string& out,
               std::string& error) {
    if (key.empty() || key.size() > 256)
        return fail(error, "RC4 key must be 1 to 256 bytes");
    std::array<uint8_t, 256> s{};
    for (int i = 0; i < 256; ++i) s[static_cast<std::size_t>(i)] =
        static_cast<uint8_t>(i);
    int j = 0;
    for (int i = 0; i < 256; ++i) {
        j = (j + s[static_cast<std::size_t>(i)] +
             static_cast<uint8_t>(key[static_cast<std::size_t>(i) % key.size()])) &
            0xff;
        std::swap(s[static_cast<std::size_t>(i)],
                  s[static_cast<std::size_t>(j)]);
    }
    out.clear();
    int a = 0;
    int b = 0;
    for (char c : data) {
        a = (a + 1) & 0xff;
        b = (b + s[static_cast<std::size_t>(a)]) & 0xff;
        std::swap(s[static_cast<std::size_t>(a)],
                  s[static_cast<std::size_t>(b)]);
        uint8_t stream = s[static_cast<std::size_t>(
            (s[static_cast<std::size_t>(a)] + s[static_cast<std::size_t>(b)]) &
            0xff)];
        out.push_back(static_cast<char>(static_cast<uint8_t>(c) ^ stream));
    }
    error.clear();
    return true;
}

bool decode_b64_any(std::string_view data, std::string& out) {
    std::string error;
    if (base64_decode(data, out, error)) return true;
    return base64url_decode(data, out, error);
}

bool key_size_valid(CipherSpec spec, std::size_t size) {
    if (spec.cipher == Cipher::Aes) {
        if (spec.key_bits != 0) return size * 8 == spec.key_bits;
        return size == 16 || size == 24 || size == 32;
    }
    if (spec.cipher == Cipher::Rc4) return size >= 1 && size <= 256;
    return size >= 1;
}

std::string random_bytes(std::size_t count) {
    std::random_device device;
    std::string out;
    while (out.size() < count) {
        uint32_t value = device();
        for (int i = 0; i < 4 && out.size() < count; ++i)
            out.push_back(static_cast<char>(value >> (8 * i)));
    }
    return out;
}

}

std::size_t base64_encoded_size(std::size_t size, bool padding) {
    std::size_t full = (size + 2) / 3 * 4;
    if (padding || size % 3 == 0) return full;
    return full - (3 - size % 3);
}

std::string base64_encode(std::string_view data, Base64Options options) {
    const char* table = alphabet(options.variant);
    std::string out;
    out.reserve(base64_encoded_size(data.size(), options.padding));
    std::size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t v = (uint32_t(static_cast<uint8_t>(data[i])) << 16) |
                     (uint32_t(static_cast<uint8_t>(data[i + 1])) << 8) |
                     static_cast<uint8_t>(data[i + 2]);
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += table[(v >> 6) & 63];
        out += table[v & 63];
        i += 3;
    }
    if (i < data.size()) {
        uint32_t v = uint32_t(static_cast<uint8_t>(data[i])) << 16;
        bool two = i + 1 < data.size();
        if (two) v |= uint32_t(static_cast<uint8_t>(data[i + 1])) << 8;
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        if (two) {
            out += table[(v >> 6) & 63];
            if (options.padding) out += '=';
        } else if (options.padding) {
            out += "==";
        }
    }
    return out;
}

bool base64_decode(std::string_view data, std::string& out,
                   std::string& error, Base64Options options) {
    std::string clean;
    clean.reserve(data.size());
    for (char c : data) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        clean += c;
    }
    std::size_t padding = 0;
    while (!clean.empty() && clean.back() == '=') {
        clean.pop_back();
        ++padding;
    }
    if (padding > 2 || clean.find('=') != std::string::npos)
        return fail(error, "invalid base64 padding");
    if (clean.size() % 4 == 1)
        return fail(error, "invalid base64 length");
    if (padding == 1 && clean.size() % 4 != 3)
        return fail(error, "invalid base64 padding");
    if (padding == 2 && clean.size() % 4 != 2)
        return fail(error, "invalid base64 padding");
    std::string result;
    result.reserve(clean.size() * 3 / 4 + 3);
    uint32_t acc = 0;
    int bits = 0;
    for (std::size_t i = 0; i < clean.size(); ++i) {
        int value = base64_value(clean[i], options.variant);
        if (value < 0) return fail(error, "invalid base64 input");
        if (i + 1 == clean.size() && clean.size() % 4 == 2 &&
            (value & 0x0f) != 0)
            return fail(error, "invalid base64 trailing bits");
        if (i + 1 == clean.size() && clean.size() % 4 == 3 &&
            (value & 0x03) != 0)
            return fail(error, "invalid base64 trailing bits");
        acc = (acc << 6) | static_cast<uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            result.push_back(static_cast<char>((acc >> bits) & 0xff));
        }
    }
    out = std::move(result);
    error.clear();
    return true;
}

bool base64_encode_to(std::string_view data, char* out, std::size_t capacity,
                      std::size_t& written, Base64Options options) {
    std::string encoded = base64_encode(data, options);
    written = encoded.size();
    if (capacity < encoded.size() || (out == nullptr && !encoded.empty()))
        return false;
    if (!encoded.empty()) std::memcpy(out, encoded.data(), encoded.size());
    return true;
}

bool base64_decode_to(std::string_view data, char* out, std::size_t capacity,
                      std::size_t& written, std::string& error,
                      Base64Options options) {
    std::string decoded;
    if (!base64_decode(data, decoded, error, options)) return false;
    written = decoded.size();
    if (capacity < decoded.size() || (out == nullptr && !decoded.empty()))
        return fail(error, "base64 output buffer too small");
    if (!decoded.empty()) std::memcpy(out, decoded.data(), decoded.size());
    return true;
}

std::string base64url_encode(std::string_view data, bool padding) {
    return base64_encode(data, {Base64Variant::UrlSafe, padding});
}

bool base64url_decode(std::string_view data, std::string& out,
                      std::string& error) {
    return base64_decode(data, out, error, {Base64Variant::UrlSafe, false});
}

std::string hex_encode(std::span<const uint8_t> data, bool upper) {
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

std::string hex_encode(std::string_view data, bool upper) {
    return hex_encode(
        std::span<const uint8_t>(
            reinterpret_cast<const uint8_t*>(data.data()), data.size()),
        upper);
}

bool hex_decode(std::string_view text, std::string& out, std::string& error) {
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        clean += c;
    }
    if (clean.size() >= 2 && clean[0] == '0' &&
        (clean[1] == 'x' || clean[1] == 'X'))
        clean.erase(0, 2);
    if (clean.size() % 2 != 0)
        return fail(error, "hex input must have an even length");
    std::string result;
    result.reserve(clean.size() / 2);
    for (std::size_t i = 0; i < clean.size(); i += 2) {
        int hi = hex_value(clean[i]);
        int lo = hex_value(clean[i + 1]);
        if (hi < 0 || lo < 0) return fail(error, "invalid hex input");
        result.push_back(static_cast<char>((hi << 4) | lo));
    }
    out = std::move(result);
    error.clear();
    return true;
}

std::string url_encode(std::string_view data, UrlOptions options) {
    const char* digits = "0123456789ABCDEF";
    std::string out;
    for (char ch : data) {
        uint8_t c = static_cast<uint8_t>(ch);
        bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                          c == '_' || c == '~';
        if (unreserved) {
            out += ch;
        } else if (c == ' ' && options.plus_for_space) {
            out += '+';
        } else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }
    return out;
}

bool url_decode(std::string_view data, std::string& out, std::string& error,
                UrlOptions options) {
    std::string result;
    result.reserve(data.size());
    for (std::size_t i = 0; i < data.size(); ++i) {
        char c = data[i];
        if (c == '%') {
            if (i + 2 >= data.size())
                return fail(error, "invalid percent encoding");
            int hi = hex_value(data[i + 1]);
            int lo = hex_value(data[i + 2]);
            if (hi < 0 || lo < 0)
                return fail(error, "invalid percent encoding");
            result.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else if (c == '+' && options.plus_as_space) {
            result += ' ';
        } else {
            result += c;
        }
    }
    out = std::move(result);
    error.clear();
    return true;
}

bool parse_cipher_spec(std::string_view text, CipherSpec& spec,
                       std::string& error) {
    std::string name = upper_alnum(text);
    if (name.empty()) return fail(error, "missing cipher spec");
    CipherSpec parsed;
    if (erase_once(name, "NOPADDING")) parsed.padding = Padding::None;
    erase_once(name, "PKCS7PADDING");
    erase_once(name, "PKCS5PADDING");
    erase_once(name, "PKCS7");
    erase_once(name, "PKCS5");
    if (name == "RC4" || name == "ARCFOUR") {
        parsed.cipher = Cipher::Rc4;
        parsed.mode = CipherMode::Stream;
        parsed.padding = Padding::None;
        spec = parsed;
        error.clear();
        return true;
    }
    if (name == "XOR") {
        parsed.cipher = Cipher::Xor;
        parsed.mode = CipherMode::Stream;
        parsed.padding = Padding::None;
        spec = parsed;
        error.clear();
        return true;
    }
    if (name.find("CFB128") == std::string::npos &&
        (name.find("CFB8") != std::string::npos ||
         name.find("CFB1") != std::string::npos))
        return fail(error, "only AES-CFB128 is supported");
    struct ModeName {
        const char* text;
        CipherMode mode;
    };
    const ModeName modes[] = {{"CFB128", CipherMode::Cfb},
                              {"ECB", CipherMode::Ecb},
                              {"CBC", CipherMode::Cbc},
                              {"CFB", CipherMode::Cfb},
                              {"OFB", CipherMode::Ofb},
                              {"CTR", CipherMode::Ctr},
                              {"GCM", CipherMode::Gcm}};
    bool found_mode = false;
    for (const ModeName& entry : modes) {
        if (erase_once(name, entry.text)) {
            parsed.mode = entry.mode;
            found_mode = true;
            break;
        }
    }
    if (!found_mode) return fail(error, "unsupported cipher spec");
    for (std::size_t bits : {128, 192, 256}) {
        if (erase_once(name, std::to_string(bits))) {
            parsed.key_bits = bits;
            break;
        }
    }
    erase_once(name, "AES");
    if (!name.empty()) return fail(error, "unsupported cipher spec");
    if (parsed.mode != CipherMode::Ecb && parsed.mode != CipherMode::Cbc)
        parsed.padding = Padding::None;
    spec = parsed;
    error.clear();
    return true;
}

const char* to_string(CipherSpec spec) {
    if (spec.cipher == Cipher::Rc4) return "RC4";
    if (spec.cipher == Cipher::Xor) return "XOR";
    switch (spec.mode) {
        case CipherMode::Ecb: return "AES-ECB";
        case CipherMode::Cbc: return "AES-CBC";
        case CipherMode::Cfb: return "AES-CFB";
        case CipherMode::Ofb: return "AES-OFB";
        case CipherMode::Ctr: return "AES-CTR";
        case CipherMode::Gcm: return "AES-GCM";
        case CipherMode::Stream: return "AES";
    }
    return "AES";
}

bool custom_encrypt(std::string_view data, std::string_view key,
                    std::string_view iv, CipherSpec spec, std::string& out,
                    std::string& error) {
    if (spec.cipher == Cipher::Aes)
        return aes_crypt(true, data, key, iv, spec, out, error);
    if (spec.cipher == Cipher::Rc4) return rc4_crypt(data, key, out, error);
    if (key.empty()) return fail(error, "XOR key must not be empty");
    out.clear();
    for (std::size_t i = 0; i < data.size(); ++i)
        out.push_back(static_cast<char>(static_cast<uint8_t>(data[i]) ^
                                        static_cast<uint8_t>(key[i % key.size()])));
    error.clear();
    return true;
}

bool custom_decrypt(std::string_view data, std::string_view key,
                    std::string_view iv, CipherSpec spec, std::string& out,
                    std::string& error) {
    if (spec.cipher == Cipher::Aes)
        return aes_crypt(false, data, key, iv, spec, out, error);
    return custom_encrypt(data, key, iv, spec, out, error);
}

bool custom_encrypt(std::string_view data, std::string_view key,
                    std::string_view iv, std::string_view spec_text,
                    std::string& out, std::string& error) {
    CipherSpec spec;
    if (!parse_cipher_spec(spec_text, spec, error)) return false;
    return custom_encrypt(data, key, iv, spec, out, error);
}

bool custom_decrypt(std::string_view data, std::string_view key,
                    std::string_view iv, std::string_view spec_text,
                    std::string& out, std::string& error) {
    CipherSpec spec;
    if (!parse_cipher_spec(spec_text, spec, error)) return false;
    return custom_decrypt(data, key, iv, spec, out, error);
}

namespace {

bool resolve_key_iv(CipherSpec spec, std::string_view key_text,
                    std::string_view iv_text, bool generate_iv,
                    std::string& key, std::string& iv, std::string& error) {
    std::string decoded;
    if (decode_b64_any(key_text, decoded) &&
        key_size_valid(spec, decoded.size()))
        key = decoded;
    else if (key_size_valid(spec, key_text.size()))
        key = std::string(key_text);
    else
        return fail(error, "invalid key for cipher spec");
    if (!iv_text.empty()) {
        if (decode_b64_any(iv_text, decoded) && !decoded.empty() &&
            (spec.cipher != Cipher::Aes || spec.mode == CipherMode::Gcm ||
             decoded.size() >= 16 || iv_text.size() < 16))
            iv = decoded;
        else
            iv = std::string(iv_text);
    } else if (generate_iv && spec.cipher == Cipher::Aes &&
               spec.mode != CipherMode::Ecb) {
        iv = random_bytes(spec.mode == CipherMode::Gcm ? 12 : 16);
    }
    error.clear();
    return true;
}

}

bool custom_encrypt_b64(std::string_view data, std::string_view key_text,
                        std::string_view iv_text, std::string_view spec_text,
                        std::string& out, std::string& iv_out,
                        std::string& error) {
    CipherSpec spec;
    if (!parse_cipher_spec(spec_text, spec, error)) return false;
    std::string key;
    std::string iv;
    if (!resolve_key_iv(spec, key_text, iv_text, true, key, iv, error))
        return false;
    std::string raw;
    if (!custom_encrypt(data, key, iv, spec, raw, error)) return false;
    out = base64_encode(raw);
    iv_out = base64_encode(iv);
    error.clear();
    return true;
}

bool custom_decrypt_b64(std::string_view data, std::string_view key_text,
                        std::string_view iv_text, std::string_view spec_text,
                        std::string& out, std::string& error) {
    CipherSpec spec;
    if (!parse_cipher_spec(spec_text, spec, error)) return false;
    std::string key;
    std::string iv;
    if (!resolve_key_iv(spec, key_text, iv_text, false, key, iv, error))
        return false;
    std::string raw;
    if (!decode_b64_any(data, raw))
        return fail(error, "invalid base64 ciphertext");
    return custom_decrypt(raw, key, iv, spec, out, error);
}

}
