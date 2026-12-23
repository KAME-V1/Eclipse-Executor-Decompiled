#include "executor_library.h"

#include "executor_proto.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <unistd.h>

namespace r744::executor {
namespace detail {
namespace {

uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
uint64_t rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

std::string bytes_of(std::span<const uint8_t> data) {
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

std::vector<uint8_t> pad_md(std::string_view data, bool big_endian, int length_bytes) {
    std::vector<uint8_t> msg(data.begin(), data.end());
    uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    msg.push_back(0x80);
    while ((msg.size() % 64) != static_cast<std::size_t>(64 - length_bytes))
        msg.push_back(0);
    for (int i = 0; i < length_bytes; ++i) {
        int shift = big_endian ? (length_bytes - 1 - i) * 8 : i * 8;
        msg.push_back(static_cast<uint8_t>(bits >> shift));
    }
    return msg;
}

std::string md5(std::string_view data) {
    static const uint32_t k[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
    static const int s[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;
    auto msg = pad_md(data, false, 8);
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        uint32_t m[16];
        for (int i = 0; i < 16; ++i)
            m[i] = msg[off + 4 * i] | (msg[off + 4 * i + 1] << 8) |
                   (msg[off + 4 * i + 2] << 16) | (uint32_t(msg[off + 4 * i + 3]) << 24);
        uint32_t a = a0, b = b0, c = c0, d = d0;
        for (int i = 0; i < 64; ++i) {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t tmp = d;
            d = c;
            c = b;
            b = b + rotl32(a + f + k[i] + m[g], s[i]);
            a = tmp;
        }
        a0 += a; b0 += b; c0 += c; d0 += d;
    }
    std::array<uint8_t, 16> out{};
    uint32_t h[4] = {a0, b0, c0, d0};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = static_cast<uint8_t>(h[i] >> (8 * j));
    return bytes_of(out);
}

std::string sha1(std::string_view data) {
    uint32_t h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    auto msg = pad_md(data, true, 8);
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(msg[off + 4 * i]) << 24) | (msg[off + 4 * i + 1] << 16) |
                   (msg[off + 4 * i + 2] << 8) | msg[off + 4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
            else { f = b ^ c ^ d; k = 0xca62c1d6; }
            uint32_t tmp = rotl32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl32(b, 30); b = a; a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::array<uint8_t, 20> out{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = static_cast<uint8_t>(h[i] >> (24 - 8 * j));
    return bytes_of(out);
}

std::string sha256_family(std::string_view data, bool is224) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t h[8];
    if (is224) {
        uint32_t init[8] = {0xc1059ed8,0x367cd507,0x3070dd17,0xf70e5939,
                            0xffc00b31,0x68581511,0x64f98fa7,0xbefa4fa4};
        std::memcpy(h, init, sizeof(h));
    } else {
        uint32_t init[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                            0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
        std::memcpy(h, init, sizeof(h));
    }
    auto msg = pad_md(data, true, 8);
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(msg[off + 4 * i]) << 24) | (msg[off + 4 * i + 1] << 16) |
                   (msg[off + 4 * i + 2] << 8) | msg[off + 4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t s1 = rotr32(e,6) ^ rotr32(e,11) ^ rotr32(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            uint32_t s0 = rotr32(a,2) ^ rotr32(a,13) ^ rotr32(a,22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = s0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
    }
    std::size_t out_len = is224 ? 28 : 32;
    std::string out;
    for (int i = 0; i < 8 && out.size() < out_len; ++i)
        for (int j = 0; j < 4 && out.size() < out_len; ++j)
            out.push_back(static_cast<char>(h[i] >> (24 - 8 * j)));
    return out;
}

std::string sha512_family(std::string_view data, bool is384) {
    static const uint64_t k[80] = {
        0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,
        0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
        0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,
        0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
        0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
        0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
        0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,
        0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
        0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,
        0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
        0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,
        0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
        0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,
        0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
        0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
        0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
        0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,
        0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
        0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,
        0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL};
    uint64_t h[8];
    if (is384) {
        uint64_t init[8] = {0xcbbb9d5dc1059ed8ULL,0x629a292a367cd507ULL,0x9159015a3070dd17ULL,
                            0x152fecd8f70e5939ULL,0x67332667ffc00b31ULL,0x8eb44a8768581511ULL,
                            0xdb0c2e0d64f98fa7ULL,0x47b5481dbefa4fa4ULL};
        std::memcpy(h, init, sizeof(h));
    } else {
        uint64_t init[8] = {0x6a09e667f3bcc908ULL,0xbb67ae8584caa73bULL,0x3c6ef372fe94f82bULL,
                            0xa54ff53a5f1d36f1ULL,0x510e527fade682d1ULL,0x9b05688c2b3e6c1fULL,
                            0x1f83d9abfb41bd6bULL,0x5be0cd19137e2179ULL};
        std::memcpy(h, init, sizeof(h));
    }
    std::vector<uint8_t> msg(data.begin(), data.end());
    uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
    msg.push_back(0x80);
    while ((msg.size() % 128) != 112) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(0);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>(bits >> (8 * i)));
    for (std::size_t off = 0; off < msg.size(); off += 128) {
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = 0;
            for (int j = 0; j < 8; ++j) w[i] = (w[i] << 8) | msg[off + 8 * i + j];
        }
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = rotr64(w[i-15],1) ^ rotr64(w[i-15],8) ^ (w[i-15] >> 7);
            uint64_t s1 = rotr64(w[i-2],19) ^ rotr64(w[i-2],61) ^ (w[i-2] >> 6);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint64_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 80; ++i) {
            uint64_t s1 = rotr64(e,14) ^ rotr64(e,18) ^ rotr64(e,41);
            uint64_t ch = (e & f) ^ (~e & g);
            uint64_t t1 = hh + s1 + ch + k[i] + w[i];
            uint64_t s0 = rotr64(a,28) ^ rotr64(a,34) ^ rotr64(a,39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t t2 = s0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
    }
    std::size_t out_len = is384 ? 48 : 64;
    std::string out;
    for (int i = 0; i < 8 && out.size() < out_len; ++i)
        for (int j = 0; j < 8 && out.size() < out_len; ++j)
            out.push_back(static_cast<char>(h[i] >> (56 - 8 * j)));
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}

std::string base64_encode(std::string_view data) {
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t v = (uint32_t(uint8_t(data[i])) << 16) |
                     (uint32_t(uint8_t(data[i + 1])) << 8) | uint8_t(data[i + 2]);
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += table[(v >> 6) & 63];
        out += table[v & 63];
        i += 3;
    }
    if (i < data.size()) {
        uint32_t v = uint32_t(uint8_t(data[i])) << 16;
        bool two = i + 1 < data.size();
        if (two) v |= uint32_t(uint8_t(data[i + 1])) << 8;
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += two ? table[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

bool base64_decode(std::string_view data, std::string& out) {
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.clear();
    uint32_t acc = 0;
    int bits = 0;
    for (char c : data) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        int v = value(c);
        if (v < 0) return false;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xff));
        }
    }
    return true;
}

std::string hex_encode(std::span<const uint8_t> data) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

bool hex_decode(std::string_view text, std::string& out) {
    if (text.size() % 2) return false;
    auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2) {
        int hi = value(text[i]), lo = value(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string digest(std::string_view algorithm, std::string_view data, bool& ok) {
    std::string algo = lower(algorithm);
    ok = true;
    if (algo == "md5") return md5(data);
    if (algo == "sha1") return sha1(data);
    if (algo == "sha224") return sha256_family(data, true);
    if (algo == "sha256") return sha256_family(data, false);
    if (algo == "sha384") return sha512_family(data, true);
    if (algo == "sha512") return sha512_family(data, false);
    ok = false;
    return "";
}

std::string hmac(std::string_view algorithm, std::string_view key,
                 std::string_view data, bool& ok) {
    std::string algo = lower(algorithm);
    std::size_t block = (algo == "sha384" || algo == "sha512") ? 128 : 64;
    std::string k(key);
    bool inner_ok = true;
    if (k.size() > block) k = digest(algo, k, inner_ok);
    if (!inner_ok) {
        ok = false;
        return "";
    }
    k.resize(block, '\0');
    std::string inner, outer;
    for (char c : k) {
        inner.push_back(static_cast<char>(uint8_t(c) ^ 0x36));
        outer.push_back(static_cast<char>(uint8_t(c) ^ 0x5c));
    }
    inner += data;
    std::string inner_hash = digest(algo, inner, inner_ok);
    if (!inner_ok) {
        ok = false;
        return "";
    }
    outer += inner_hash;
    return digest(algo, outer, ok);
}

std::string random_bytes(std::size_t count) {
    std::random_device device;
    std::string out;
    out.reserve(count);
    while (out.size() < count) {
        uint32_t v = device();
        for (int i = 0; i < 4 && out.size() < count; ++i)
            out.push_back(static_cast<char>(v >> (8 * i)));
    }
    return out;
}

std::string lz4_compress(std::string_view data) {
    std::string out;
    auto emit_length = [&](std::size_t len) {
        while (len >= 255) {
            out.push_back(static_cast<char>(255));
            len -= 255;
        }
        out.push_back(static_cast<char>(len));
    };
    if (data.size() < 13) {
        out.push_back(static_cast<char>(data.size() << 4));
        if (data.size() >= 15) emit_length(data.size() - 15);
        out += data;
        return out;
    }
    std::unordered_map<uint32_t, std::size_t> table;
    auto read32 = [&](std::size_t i) {
        uint32_t v;
        std::memcpy(&v, data.data() + i, 4);
        return v;
    };
    std::size_t anchor = 0, i = 0;
    while (i + 12 < data.size()) {
        uint32_t seq = read32(i);
        uint32_t hash = (seq * 2654435761u) >> 20;
        auto it = table.find(hash);
        std::size_t previous = it == table.end() ? i : it->second;
        table[hash] = i;
        if (it == table.end() || previous == i || i - previous > 65535 ||
            read32(previous) != seq) {
            ++i;
            continue;
        }
        std::size_t match = previous;
        std::size_t match_len = 4;
        while (i + match_len < data.size() - 5 &&
               data[match + match_len] == data[i + match_len])
            ++match_len;
        std::size_t literal_len = i - anchor;
        std::size_t token_pos = out.size();
        out.push_back(0);
        if (literal_len >= 15) {
            out[token_pos] = static_cast<char>(15 << 4);
            emit_length(literal_len - 15);
        } else {
            out[token_pos] = static_cast<char>(literal_len << 4);
        }
        out.append(data.substr(anchor, literal_len));
        uint16_t offset = static_cast<uint16_t>(i - match);
        out.push_back(static_cast<char>(offset & 0xff));
        out.push_back(static_cast<char>(offset >> 8));
        std::size_t ml = match_len - 4;
        if (ml >= 15) {
            out[token_pos] = static_cast<char>(out[token_pos] | 15);
            emit_length(ml - 15);
        } else {
            out[token_pos] = static_cast<char>(out[token_pos] | ml);
        }
        i += match_len;
        anchor = i;
    }
    std::size_t literal_len = data.size() - anchor;
    std::size_t token_pos = out.size();
    out.push_back(0);
    if (literal_len >= 15) {
        out[token_pos] = static_cast<char>(15 << 4);
        emit_length(literal_len - 15);
    } else {
        out[token_pos] = static_cast<char>(literal_len << 4);
    }
    out.append(data.substr(anchor, literal_len));
    return out;
}

bool lz4_decompress(std::string_view data, std::size_t expected_size, std::string& out) {
    out.clear();
    std::size_t i = 0;
    while (i < data.size()) {
        uint8_t token = static_cast<uint8_t>(data[i++]);
        std::size_t literal_len = token >> 4;
        if (literal_len == 15) {
            uint8_t extra;
            do {
                if (i >= data.size()) return false;
                extra = static_cast<uint8_t>(data[i++]);
                literal_len += extra;
            } while (extra == 255);
        }
        if (i + literal_len > data.size()) return false;
        out.append(data.substr(i, literal_len));
        i += literal_len;
        if (i >= data.size()) break;
        if (i + 2 > data.size()) return false;
        std::size_t offset = uint8_t(data[i]) | (uint8_t(data[i + 1]) << 8);
        i += 2;
        if (offset == 0 || offset > out.size()) return false;
        std::size_t match_len = token & 15;
        if (match_len == 15) {
            uint8_t extra;
            do {
                if (i >= data.size()) return false;
                extra = static_cast<uint8_t>(data[i++]);
                match_len += extra;
            } while (extra == 255);
        }
        match_len += 4;
        std::size_t start = out.size() - offset;
        for (std::size_t j = 0; j < match_len; ++j) out.push_back(out[start + j]);
        if (expected_size && out.size() > expected_size) return false;
    }
    return expected_size == 0 || out.size() == expected_size;
}

namespace {

struct Aes {
    uint8_t sbox[256];
    uint8_t inv_sbox[256];
    uint8_t round_key[240];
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
        if (key.size() != 16 && key.size() != 24 && key.size() != 32) return false;
        for (int i = 0; i < 256; ++i) {
            uint8_t inverse = 0;
            if (i != 0) {
                for (int j = 1; j < 256; ++j)
                    if (gf_mul(static_cast<uint8_t>(i), static_cast<uint8_t>(j)) == 1) {
                        inverse = static_cast<uint8_t>(j);
                        break;
                    }
            }
            uint8_t s = inverse;
            s ^= static_cast<uint8_t>((inverse << 1) | (inverse >> 7));
            s ^= static_cast<uint8_t>((inverse << 2) | (inverse >> 6));
            s ^= static_cast<uint8_t>((inverse << 3) | (inverse >> 5));
            s ^= static_cast<uint8_t>((inverse << 4) | (inverse >> 4));
            s ^= 0x63;
            sbox[i] = s;
            inv_sbox[s] = static_cast<uint8_t>(i);
        }
        int nk = static_cast<int>(key.size()) / 4;
        rounds = nk + 6;
        std::memcpy(round_key, key.data(), key.size());
        uint8_t rcon = 1;
        for (int i = nk; i < 4 * (rounds + 1); ++i) {
            uint8_t temp[4];
            std::memcpy(temp, round_key + 4 * (i - 1), 4);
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
                round_key[4 * i + j] = round_key[4 * (i - nk) + j] ^ temp[j];
        }
        return true;
    }

    void add_round_key(uint8_t state[16], int round) const {
        for (int i = 0; i < 16; ++i) state[i] ^= round_key[16 * round + i];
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
                b[0] = gf_mul(a[0],2) ^ gf_mul(a[1],3) ^ a[2] ^ a[3];
                b[1] = a[0] ^ gf_mul(a[1],2) ^ gf_mul(a[2],3) ^ a[3];
                b[2] = a[0] ^ a[1] ^ gf_mul(a[2],2) ^ gf_mul(a[3],3);
                b[3] = gf_mul(a[0],3) ^ a[1] ^ a[2] ^ gf_mul(a[3],2);
            } else {
                b[0] = gf_mul(a[0],14) ^ gf_mul(a[1],11) ^ gf_mul(a[2],13) ^ gf_mul(a[3],9);
                b[1] = gf_mul(a[0],9) ^ gf_mul(a[1],14) ^ gf_mul(a[2],11) ^ gf_mul(a[3],13);
                b[2] = gf_mul(a[0],13) ^ gf_mul(a[1],9) ^ gf_mul(a[2],14) ^ gf_mul(a[3],11);
                b[3] = gf_mul(a[0],11) ^ gf_mul(a[1],13) ^ gf_mul(a[2],9) ^ gf_mul(a[3],14);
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

}

bool aes_crypt(bool encrypt, std::string_view data, std::string_view key,
               std::string_view iv, std::string_view mode, std::string& out,
               std::string& error) {
    std::string m;
    for (char c : mode) m += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (m.empty()) m = "CBC";
    if (m != "CBC" && m != "ECB" && m != "CFB" && m != "OFB" && m != "CTR") {
        error = "unsupported AES mode: " + m;
        return false;
    }
    Aes aes;
    if (!aes.init(key)) {
        error = "AES key must be 16, 24 or 32 bytes";
        return false;
    }
    std::string input(data);
    bool padded = m == "CBC" || m == "ECB";
    if (encrypt && padded) {
        std::size_t pad = 16 - (input.size() % 16);
        input.append(pad, static_cast<char>(pad));
    }
    if (!encrypt && padded && (input.empty() || input.size() % 16 != 0)) {
        error = "ciphertext length is not a multiple of the block size";
        return false;
    }
    std::array<uint8_t, 16> state{};
    if (m != "ECB") {
        if (iv.size() != 16) {
            error = "AES IV must be 16 bytes";
            return false;
        }
        std::memcpy(state.data(), iv.data(), 16);
    }
    out.clear();
    for (std::size_t off = 0; off < input.size(); off += 16) {
        std::size_t chunk = std::min<std::size_t>(16, input.size() - off);
        uint8_t block[16] = {};
        uint8_t result[16] = {};
        std::memcpy(block, input.data() + off, chunk);
        if (m == "ECB") {
            if (encrypt) aes.encrypt_block(block, result);
            else aes.decrypt_block(block, result);
        } else if (m == "CBC") {
            if (encrypt) {
                for (int i = 0; i < 16; ++i) block[i] ^= state[i];
                aes.encrypt_block(block, result);
                std::memcpy(state.data(), result, 16);
            } else {
                aes.decrypt_block(block, result);
                for (int i = 0; i < 16; ++i) result[i] ^= state[i];
                std::memcpy(state.data(), block, 16);
            }
        } else {
            uint8_t keystream[16];
            aes.encrypt_block(state.data(), keystream);
            for (std::size_t i = 0; i < chunk; ++i)
                result[i] = block[i] ^ keystream[i];
            if (m == "CFB") {
                std::memcpy(state.data(), encrypt ? result : block, 16);
            } else if (m == "OFB") {
                std::memcpy(state.data(), keystream, 16);
            } else {
                for (int i = 15; i >= 0; --i)
                    if (++state[i] != 0) break;
            }
        }
        out.append(reinterpret_cast<char*>(result), chunk);
    }
    if (!encrypt && padded) {
        uint8_t pad = static_cast<uint8_t>(out.back());
        if (pad == 0 || pad > 16 || pad > out.size()) {
            error = "invalid PKCS7 padding";
            return false;
        }
        for (std::size_t i = out.size() - pad; i < out.size(); ++i)
            if (static_cast<uint8_t>(out[i]) != pad) {
                error = "invalid PKCS7 padding";
                return false;
            }
        out.resize(out.size() - pad);
    }
    error.clear();
    return true;
}

bool normalize_workspace_path(const std::string& root, std::string_view path,
                              std::string& out, std::string& error) {
    if (root.empty()) {
        error = "workspace is not configured";
        return false;
    }
    if (path.empty()) {
        error = "invalid workspace path";
        return false;
    }
    std::filesystem::path rel(path);
    if (rel.is_absolute()) {
        error = "invalid workspace path";
        return false;
    }
    std::filesystem::path joined = std::filesystem::path(root) / rel;
    std::error_code ec;
    std::filesystem::path root_canonical = std::filesystem::weakly_canonical(root, ec);
    std::filesystem::path canonical = std::filesystem::weakly_canonical(joined, ec);
    std::string root_text = root_canonical.string();
    std::string text = canonical.string();
    if (text != root_text &&
        text.rfind(root_text + "/", 0) != 0) {
        error = "link or access is not allowed";
        return false;
    }
    std::filesystem::path existing = canonical;
    while (!existing.empty() && !std::filesystem::exists(existing))
        existing = existing.parent_path();
    if (!existing.empty()) {
        std::filesystem::path real = std::filesystem::canonical(existing, ec);
        std::filesystem::path real_root = std::filesystem::canonical(root, ec);
        if (!ec) {
            std::string real_text = real.string();
            std::string real_root_text = real_root.string();
            if (real_text != real_root_text &&
                real_text.rfind(real_root_text + "/", 0) != 0) {
                error = "link or access is not allowed";
                return false;
            }
        }
    }
    out = text;
    error.clear();
    return true;
}

}
namespace {

Library g_library;

luau::BoundApi& api() { return *g_library.api; }

int fail(State* L, const std::string& message) {
    api().pushlstring(L, message.data(), message.size());
    return api().raise(L);
}

int unavailable(State* L) {
    std::size_t name_len = 0, reason_len = 0;
    const char* name = api().tolstring(L, luau::upvalue_index(1), &name_len);
    const char* reason = api().tolstring(L, luau::upvalue_index(2), &reason_len);
    std::string message(name ? name : "function", name ? name_len : 8);
    message += " is not available in this build";
    if (reason && reason_len) {
        message += ": ";
        message.append(reason, reason_len);
    }
    return fail(L, message);
}

std::string type_name(State* L, int index) {
    int type = api().type(L, index);
    if (api().type_name && type >= 0 && type <= luau::kTypeBuffer) {
        const char* name = api().type_name(L, type);
        if (name) return name;
    }
    switch (type) {
        case luau::kTypeNil: return "nil";
        case luau::kTypeBoolean: return "boolean";
        case luau::kTypeNumber: return "number";
        case luau::kTypeString: return "string";
        case luau::kTypeTable: return "table";
        case luau::kTypeFunction: return "function";
        case luau::kTypeUserdata: return "userdata";
        case luau::kTypeThread: return "thread";
        case luau::kTypeVector: return "vector";
        default: return "none";
    }
}

std::string check_string(State* L, int index, const char* what = "string") {
    if (api().type(L, index) != luau::kTypeString)
        fail(L, std::string("expected ") + what + ", got " + type_name(L, index));
    std::size_t len = 0;
    const char* text = api().tolstring(L, index, &len);
    return std::string(text ? text : "", text ? len : 0);
}

std::string opt_string(State* L, int index, const std::string& fallback) {
    int type = api().type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return fallback;
    return check_string(L, index);
}

double check_number(State* L, int index) {
    int is_number = 0;
    double value = api().tonumberx ? api().tonumberx(L, index, &is_number) : 0;
    if (!is_number)
        fail(L, "expected number, got " + type_name(L, index));
    return value;
}

double opt_number(State* L, int index, double fallback) {
    int type = api().type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return fallback;
    return check_number(L, index);
}

bool opt_bool(State* L, int index, bool fallback) {
    int type = api().type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return fallback;
    return api().toboolean && api().toboolean(L, index) != 0;
}

void push_string(State* L, std::string_view text) {
    api().pushlstring(L, text.data(), text.size());
}

void set_field(State* L, int index, const char* name) {
    api().setfield(L, index, name);
}

int field_index_after_push(int index) {
    if (index < 0 && index > luau::kRegistryIndex) return index - 1;
    return index;
}

void set_string_field(State* L, int index, const char* name, std::string_view value) {
    push_string(L, value);
    set_field(L, field_index_after_push(index), name);
}

void set_number_field(State* L, int index, const char* name, double value) {
    api().pushnumber(L, value);
    set_field(L, field_index_after_push(index), name);
}

void set_bool_field(State* L, int index, const char* name, bool value) {
    api().pushboolean(L, value ? 1 : 0);
    set_field(L, field_index_after_push(index), name);
}

void push_function(State* L, luau::CFunction fn, const char* name,
                   const char* reason = nullptr) {
    push_string(L, name);
    push_string(L, reason ? reason : "");
    api().pushcclosurek(L, fn, name, 2, nullptr);
}

int registry_ref(State* L, int index) {
    if (!api().ref) return -1;
    api().pushvalue(L, index);
    int ref = api().ref(L, -1);
    api().settop(L, -2);
    return ref;
}

void push_ref(State* L, int ref) {
    if (ref < 0 || !api().rawgeti) {
        if (api().pushnil) api().pushnil(L);
        return;
    }
    api().rawgeti(L, luau::kRegistryIndex, ref);
}

struct Object {
    std::string kind;
    std::shared_ptr<void> data;
    std::map<std::string, std::string> string_props;
    std::map<std::string, double> number_props;
    std::map<std::string, bool> bool_props;
    bool destroyed = false;
};

void object_destructor(State*, void* ptr) {
    static_cast<Object*>(ptr)->~Object();
}

bool has_object_metatable(State* L, int index);

Object* check_object(State* L, int index, const char* kind = nullptr) {
    if (api().type(L, index) != luau::kTypeUserdata || !api().touserdata ||
        !has_object_metatable(L, index))
        fail(L, std::string("expected userdata, got ") + type_name(L, index));
    auto* object = static_cast<Object*>(api().touserdata(L, index));
    if (!object || (kind && object->kind != kind))
        fail(L, std::string("expected ") + (kind ? kind : "object"));
    return object;
}

int object_index(State* L) {
    Object* object = check_object(L, 1);
    std::string key = check_string(L, 2);
    api().pushvalue(L, luau::upvalue_index(1));
    api().getfield(L, -1, key.c_str());
    if (api().type(L, -1) != luau::kTypeNil) return 1;
    api().settop(L, -2);
    auto sit = object->string_props.find(key);
    if (sit != object->string_props.end()) {
        push_string(L, sit->second);
        return 1;
    }
    auto nit = object->number_props.find(key);
    if (nit != object->number_props.end()) {
        api().pushnumber(L, nit->second);
        return 1;
    }
    auto bit = object->bool_props.find(key);
    if (bit != object->bool_props.end()) {
        api().pushboolean(L, bit->second ? 1 : 0);
        return 1;
    }
    api().pushnil(L);
    return 1;
}

int object_newindex(State* L) {
    Object* object = check_object(L, 1);
    std::string key = check_string(L, 2);
    int type = api().type(L, 3);
    object->string_props.erase(key);
    object->number_props.erase(key);
    object->bool_props.erase(key);
    if (type == luau::kTypeString) object->string_props[key] = check_string(L, 3);
    else if (type == luau::kTypeNumber) object->number_props[key] = check_number(L, 3);
    else if (type == luau::kTypeBoolean)
        object->bool_props[key] = api().toboolean(L, 3) != 0;
    else if (type != luau::kTypeNil) {
        int ref = registry_ref(L, 3);
        object->number_props["__ref_" + key] = ref;
    }
    if (object->kind == "DrawingObject" && g_library.host.host_call) {
        std::string error;
        g_library.host.host_call(L, "drawing.setproperty", error);
    }
    return 0;
}

int object_tostring(State* L) {
    Object* object = check_object(L, 1);
    push_string(L, object->kind);
    return 1;
}

std::map<std::string, std::vector<std::pair<std::string, luau::CFunction>>>&
object_methods() {
    static std::map<std::string, std::vector<std::pair<std::string, luau::CFunction>>> methods;
    return methods;
}

std::set<std::string>& object_kinds() {
    static std::set<std::string> kinds;
    return kinds;
}

void ensure_metatable(State* L, const std::string& kind) {
    object_kinds().insert(kind);
    std::string registry_key = "eclipse.metatable." + kind;
    api().getfield(L, luau::kRegistryIndex, registry_key.c_str());
    if (api().type(L, -1) == luau::kTypeTable) return;
    api().settop(L, -2);
    api().createtable(L, 0, 4);
    api().createtable(L, 0, 8);
    for (auto& [name, fn] : object_methods()[kind]) {
        push_function(L, fn, name.c_str());
        set_field(L, -2, name.c_str());
    }
    api().pushvalue(L, -1);
    push_string(L, "__index");
    push_string(L, "");
    api().pushcclosurek(L, object_index, "__index", 3, nullptr);
    api().remove(L, -2);
    set_field(L, -2, "__index");
    push_function(L, object_newindex, "__newindex");
    set_field(L, -2, "__newindex");
    push_function(L, object_tostring, "__tostring");
    set_field(L, -2, "__tostring");
    push_string(L, "The metatable is locked");
    set_field(L, -2, "__metatable");
    api().pushvalue(L, -1);
    set_field(L, luau::kRegistryIndex, registry_key.c_str());
}

bool has_object_metatable(State* L, int index) {
    if (!api().getmetatable || !api().rawequal || !api().getfield)
        return false;
    int target = index > 0 ? index : api().gettop(L) + index + 1;
    if (!api().getmetatable(L, target)) return false;
    bool same = false;
    for (const std::string& kind : object_kinds()) {
        std::string registry_key = "eclipse.metatable." + kind;
        api().getfield(L, luau::kRegistryIndex, registry_key.c_str());
        if (api().type(L, -1) == luau::kTypeTable &&
            api().rawequal(L, -1, -2) != 0)
            same = true;
        api().settop(L, -2);
        if (same) break;
    }
    api().settop(L, -2);
    return same;
}

Object* push_object(State* L, const std::string& kind, std::shared_ptr<void> data) {
    void* memory = nullptr;
    if (api().newuserdatadtor) memory = api().newuserdatadtor(L, sizeof(Object), object_destructor);
    else if (api().newuserdata) memory = api().newuserdata(L, sizeof(Object), 0);
    if (!memory) fail(L, "userdata allocation is not bound");
    auto* object = new (memory) Object();
    object->kind = kind;
    object->data = std::move(data);
    ensure_metatable(L, kind);
    api().setmetatable(L, -2);
    return object;
}

bool is_object(State* L, int index, const char* kind) {
    if (api().type(L, index) != luau::kTypeUserdata || !api().touserdata ||
        !has_object_metatable(L, index))
        return false;
    auto* object = static_cast<Object*>(api().touserdata(L, index));
    return object && object->kind == kind;
}

std::set<const void*>& executor_closures() {
    static std::set<const void*> closures;
    return closures;
}

std::map<std::string, int>& named_refs() {
    static std::map<std::string, int> refs;
    return refs;
}

std::vector<std::string>& teleport_queue() {
    static std::vector<std::string> queue;
    return queue;
}

std::map<std::string, int>& hook_records() {
    static std::map<std::string, int> records;
    return records;
}

std::string& namecall_method() {
    static std::string method;
    return method;
}

std::string workspace_path(State* L, std::string_view path) {
    std::string out, error;
    if (!detail::normalize_workspace_path(g_library.host.workspace_root, path, out, error))
        fail(L, error);
    return out;
}

std::string read_whole_file(State* L, const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) fail(L, "path does not exist: " + path);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

void write_whole_file(State* L, const std::string& path, std::string_view data,
                      bool append) {
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    std::error_code ec;
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream out(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!out) fail(L, "could not open file for writing: " + path);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) fail(L, "could not write file: " + path);
}

bool host_unavailable(State* L, const char* name) {
    return fail(L, std::string(name) + " is not available in this build: host service not wired");
}

int host_delegate(State* L, const char* name) {
    if (g_library.host.host_call) {
        std::string error;
        if (g_library.host.host_call(L, name, error)) return api().gettop(L);
        if (!error.empty()) return fail(L, error);
    }
    return host_unavailable(L, name);
}

}
namespace {

uint32_t check_u32(State* L, int index) {
    double value = check_number(L, index);
    return static_cast<uint32_t>(static_cast<int64_t>(value));
}

int push_u32(State* L, uint32_t value) {
    api().pushnumber(L, static_cast<double>(static_cast<int32_t>(value)));
    return 1;
}

int impl_badd(State* L) { return push_u32(L, check_u32(L,1) + check_u32(L,2)); }
int impl_bsub(State* L) { return push_u32(L, check_u32(L,1) - check_u32(L,2)); }
int impl_bmul(State* L) { return push_u32(L, check_u32(L,1) * check_u32(L,2)); }
int impl_bdiv(State* L) {
    uint32_t divisor = check_u32(L, 2);
    if (divisor == 0) return fail(L, "division by zero");
    return push_u32(L, check_u32(L,1) / divisor);
}
int impl_band(State* L) {
    uint32_t result = 0xffffffffu;
    for (int i = 1; i <= api().gettop(L); ++i) result &= check_u32(L, i);
    return push_u32(L, result);
}
int impl_bor(State* L) {
    uint32_t result = 0;
    for (int i = 1; i <= api().gettop(L); ++i) result |= check_u32(L, i);
    return push_u32(L, result);
}
int impl_bxor(State* L) {
    uint32_t result = 0;
    for (int i = 1; i <= api().gettop(L); ++i) result ^= check_u32(L, i);
    return push_u32(L, result);
}
int impl_bnot(State* L) { return push_u32(L, ~check_u32(L,1)); }
int impl_bswap(State* L) {
    uint32_t v = check_u32(L, 1);
    return push_u32(L, (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24));
}
int impl_rol(State* L) {
    uint32_t v = check_u32(L,1);
    int n = static_cast<int>(check_number(L,2)) & 31;
    return push_u32(L, n ? (v << n) | (v >> (32 - n)) : v);
}
int impl_ror(State* L) {
    uint32_t v = check_u32(L,1);
    int n = static_cast<int>(check_number(L,2)) & 31;
    return push_u32(L, n ? (v >> n) | (v << (32 - n)) : v);
}
int impl_lshift(State* L) {
    int n = static_cast<int>(check_number(L,2));
    if (n < 0) return push_u32(L, check_u32(L,1) >> std::min(-n, 31));
    return push_u32(L, n >= 32 ? 0 : check_u32(L,1) << n);
}
int impl_rshift(State* L) {
    int n = static_cast<int>(check_number(L,2));
    if (n < 0) return push_u32(L, check_u32(L,1) << std::min(-n, 31));
    return push_u32(L, n >= 32 ? 0 : check_u32(L,1) >> n);
}
int impl_arshift(State* L) {
    int32_t v = static_cast<int32_t>(check_u32(L,1));
    int n = std::clamp(static_cast<int>(check_number(L,2)), 0, 31);
    return push_u32(L, static_cast<uint32_t>(v >> n));
}
int impl_tobit(State* L) { return push_u32(L, check_u32(L,1)); }
int impl_tohex(State* L) {
    uint32_t v = check_u32(L, 1);
    int digits = static_cast<int>(opt_number(L, 2, 8));
    bool upper = digits < 0;
    digits = std::clamp(std::abs(digits), 1, 8);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), upper ? "%0*X" : "%0*x", digits, v);
    std::string text(buffer);
    if (static_cast<int>(text.size()) > digits)
        text = text.substr(text.size() - digits);
    push_string(L, text);
    return 1;
}

int impl_base64_encode(State* L) {
    push_string(L, detail::base64_encode(check_string(L, 1)));
    return 1;
}
int impl_base64_decode(State* L) {
    std::string out;
    if (!detail::base64_decode(check_string(L, 1), out))
        return fail(L, "invalid base64 input");
    push_string(L, out);
    return 1;
}

std::string hex_of(const std::string& raw) {
    return detail::hex_encode(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()));
}

int impl_hash(State* L) {
    std::string data = check_string(L, 1);
    std::string algo = opt_string(L, 2, "sha256");
    bool ok = false;
    std::string raw = detail::digest(algo, data, ok);
    if (!ok) return fail(L, "unsupported hash algorithm: " + algo);
    push_string(L, hex_of(raw));
    return 1;
}
int impl_hmac(State* L) {
    std::string data = check_string(L, 1);
    std::string key = check_string(L, 2);
    std::string algo = opt_string(L, 3, "sha256");
    bool ok = false;
    std::string raw = detail::hmac(algo, key, data, ok);
    if (!ok) return fail(L, "unsupported hash algorithm: " + algo);
    push_string(L, hex_of(raw));
    return 1;
}
int impl_generatebytes(State* L) {
    int count = static_cast<int>(check_number(L, 1));
    if (count < 0 || count > (1 << 20)) return fail(L, "invalid byte count");
    push_string(L, detail::base64_encode(detail::random_bytes(count)));
    return 1;
}
int impl_random(State* L) {
    int count = static_cast<int>(opt_number(L, 1, 16));
    if (count < 0 || count > (1 << 20)) return fail(L, "invalid byte count");
    push_string(L, detail::random_bytes(count));
    return 1;
}
int impl_generatekey(State* L) {
    push_string(L, detail::base64_encode(detail::random_bytes(32)));
    return 1;
}
int impl_encrypt(State* L) {
    std::string data = check_string(L, 1);
    std::string key_b64 = check_string(L, 2);
    std::string iv_b64 = opt_string(L, 3, "");
    std::string mode = opt_string(L, 4, "CBC");
    std::string key, iv;
    if (!detail::base64_decode(key_b64, key)) key = key_b64;
    if (!iv_b64.empty() && !detail::base64_decode(iv_b64, iv)) iv = iv_b64;
    if (iv.empty()) iv = detail::random_bytes(16);
    std::string out, error;
    if (!detail::aes_crypt(true, data, key, iv, mode, out, error))
        return fail(L, error);
    push_string(L, detail::base64_encode(out));
    push_string(L, detail::base64_encode(iv));
    return 2;
}
int impl_decrypt(State* L) {
    std::string data_b64 = check_string(L, 1);
    std::string key_b64 = check_string(L, 2);
    std::string iv_b64 = opt_string(L, 3, "");
    std::string mode = opt_string(L, 4, "CBC");
    std::string data, key, iv;
    if (!detail::base64_decode(data_b64, data)) return fail(L, "invalid base64 ciphertext");
    if (!detail::base64_decode(key_b64, key)) key = key_b64;
    if (!iv_b64.empty() && !detail::base64_decode(iv_b64, iv)) iv = iv_b64;
    std::string out, error;
    if (!detail::aes_crypt(false, data, key, iv, mode, out, error))
        return fail(L, error);
    push_string(L, out);
    return 1;
}
int impl_lz4compress(State* L) {
    push_string(L, detail::lz4_compress(check_string(L, 1)));
    return 1;
}
int impl_lz4decompress(State* L) {
    std::string data = check_string(L, 1);
    std::size_t size = static_cast<std::size_t>(opt_number(L, 2, 0));
    std::string out;
    if (!detail::lz4_decompress(data, size, out))
        return fail(L, "lz4 decompression failed");
    push_string(L, out);
    return 1;
}

int impl_readfile(State* L) {
    push_string(L, read_whole_file(L, workspace_path(L, check_string(L, 1))));
    return 1;
}
int impl_writefile(State* L) {
    write_whole_file(L, workspace_path(L, check_string(L, 1)), check_string(L, 2), false);
    return 0;
}
int impl_appendfile(State* L) {
    write_whole_file(L, workspace_path(L, check_string(L, 1)), check_string(L, 2), true);
    return 0;
}
int impl_isfile(State* L) {
    std::error_code ec;
    api().pushboolean(L, std::filesystem::is_regular_file(
                             workspace_path(L, check_string(L, 1)), ec) ? 1 : 0);
    return 1;
}
int impl_isfolder(State* L) {
    std::error_code ec;
    api().pushboolean(L, std::filesystem::is_directory(
                             workspace_path(L, check_string(L, 1)), ec) ? 1 : 0);
    return 1;
}
int impl_makefolder(State* L) {
    std::error_code ec;
    std::filesystem::create_directories(workspace_path(L, check_string(L, 1)), ec);
    if (ec) return fail(L, "could not create folder: " + ec.message());
    return 0;
}
int impl_delfile(State* L) {
    std::error_code ec;
    if (!std::filesystem::remove(workspace_path(L, check_string(L, 1)), ec))
        return fail(L, "path does not exist");
    return 0;
}
int impl_delfolder(State* L) {
    std::error_code ec;
    std::filesystem::remove_all(workspace_path(L, check_string(L, 1)), ec);
    if (ec) return fail(L, "could not delete folder: " + ec.message());
    return 0;
}
int impl_listfiles(State* L) {
    std::string path = workspace_path(L, check_string(L, 1));
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec))
        return fail(L, "path does not exist or is not a folder");
    api().createtable(L, 0, 0);
    int index = 1;
    std::string root = g_library.host.workspace_root;
    for (auto& entry : std::filesystem::directory_iterator(path, ec)) {
        std::string full = entry.path().string();
        std::string relative = full;
        std::filesystem::path rel =
            std::filesystem::relative(entry.path(), root, ec);
        if (!ec) relative = rel.string();
        push_string(L, relative);
        api().rawseti(L, -2, index++);
    }
    return 1;
}

int load_source_closure(State* L, const std::string& source,
                        const std::string& chunkname) {
    std::string error;
    if (!g_library.runtime || g_library.env_ref < 0) {
        api().pushnil(L);
        push_string(L, "executor library is not installed");
        return 2;
    }
    push_ref(L, g_library.env_ref);
    int env_index = api().gettop(L);
    bool ok = g_library.runtime->load_source(L, source, chunkname, env_index, error);
    if (!ok) {
        api().settop(L, env_index - 1);
        api().pushnil(L);
        push_string(L, error);
        return 2;
    }
    api().remove(L, env_index);
    return 1;
}

int impl_loadstring(State* L) {
    std::string source = check_string(L, 1);
    std::string chunkname = opt_string(L, 2, "=Eclipse");
    return load_source_closure(L, source, chunkname);
}
int impl_loadfile(State* L) {
    std::string path = check_string(L, 1);
    std::string source = read_whole_file(L, workspace_path(L, path));
    return load_source_closure(L, source, "@" + path);
}
int impl_dofile(State* L) {
    std::string path = check_string(L, 1);
    std::string source = read_whole_file(L, workspace_path(L, path));
    int loaded = load_source_closure(L, source, "@" + path);
    if (loaded != 1) {
        api().remove(L, -2);
        return api().raise(L);
    }
    int top = api().gettop(L);
    int status = api().pcall(L, 0, -1, 0);
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - top + 1;
}
int impl_getcustomasset(State* L) {
    std::string path = workspace_path(L, check_string(L, 1));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return fail(L, "path does not exist");
    if (g_library.host.host_call) {
        std::string error;
        if (g_library.host.host_call(L, "getcustomasset", error)) return 1;
    }
    push_string(L, "file://" + path);
    return 1;
}
int impl_readfileasync(State* L) { return impl_readfile(L); }
int impl_writefileasync(State* L) { return impl_writefile(L); }
int impl_appendfileasync(State* L) { return impl_appendfile(L); }
int impl_loadfileasync(State* L) { return impl_loadfile(L); }

int impl_getgenv(State* L) {
    push_ref(L, g_library.genv_ref);
    return 1;
}
int impl_getrenv(State* L) {
    api().pushvalue(L, luau::kGlobalsIndex);
    return 1;
}
int impl_getexecutorname(State* L) {
    push_string(L, "Eclipse");
    push_string(L, "1.0");
    return 2;
}
int impl_getexecutorversion(State* L) {
    push_string(L, "1.0");
    return 1;
}
int impl_get_hwid(State* L) {
    if (!g_library.host.hwid) return host_unavailable(L, "gethwid");
    push_string(L, g_library.host.hwid());
    return 1;
}
int impl_get_hidden_gui(State* L) {
    if (g_library.host.host_call) return host_delegate(L, "gethui");
    return host_unavailable(L, "gethui");
}
int impl_get_thread_identity(State* L) {
    api().pushnumber(L, g_library.runtime->thread_identity(L));
    return 1;
}
int impl_setidentity(State* L) {
    double value = check_number(L, 1);
    if (!(value >= 0 && value <= luau::kExecutorIdentity))
        return fail(L, "identity is out of range");
    int identity = static_cast<int>(value);
    int previous = g_library.runtime->thread_identity(L);
    g_library.runtime->set_thread_identity(L, identity);
    api().pushnumber(L, previous);
    return 1;
}
int impl_set_thread_identity(State* L) { return impl_setidentity(L); }
int impl_checkcaller(State* L) {
    api().pushboolean(L, g_library.runtime->owns_thread(L) ? 1 : 0);
    return 1;
}
int impl_is_our_thread(State* L) { return impl_checkcaller(L); }
int impl_get_process_identifier(State* L) {
    api().pushnumber(L, static_cast<double>(::getpid()));
    return 1;
}
int impl_queue_on_teleport(State* L) {
    teleport_queue().push_back(check_string(L, 1));
    return 0;
}
int impl_clear_queue_on_teleport(State* L) {
    (void)L;
    teleport_queue().clear();
    return 0;
}
int impl_getreg(State* L) {
    api().pushvalue(L, luau::kRegistryIndex);
    return 1;
}
int impl_getfenv(State* L) {
    if (!api().getfenv) return host_unavailable(L, "getfenv");
    int index = api().gettop(L) >= 1 ? 1 : 0;
    if (index == 0 || api().type(L, 1) == luau::kTypeNumber) {
        int level = index == 0 ? 1 : static_cast<int>(check_number(L, 1));
        luau::DebugInfo info;
        if (!api().getinfo || !api().getinfo(L, level + 1, "f", &info))
            return fail(L, "invalid level");
        index = -1;
    }
    api().getfenv(L, index);
    if (index == -1) api().remove(L, -2);
    return 1;
}
int impl_gettenv(State* L) {
    if (!api().getfenv || !api().pushthread) return host_unavailable(L, "gettenv");
    if (api().gettop(L) >= 1 && api().type(L, 1) == luau::kTypeThread)
        api().pushvalue(L, 1);
    else
        api().pushthread(L);
    api().getfenv(L, -1);
    api().remove(L, -2);
    return 1;
}
int impl_getmenv(State* L) {
    if (api().gettop(L) >= 1 &&
        (api().type(L, 1) == luau::kTypeFunction ||
         api().type(L, 1) == luau::kTypeThread))
        return impl_getfenv(L);
    return host_delegate(L, "getsenv");
}
int impl_comparefunction(State* L) {
    api().pushboolean(L, api().rawequal && api().rawequal(L, 1, 2) ? 1 : 0);
    return 1;
}
int impl_get_fps_cap(State* L) {
    if (!g_library.host.get_fps_cap) return host_unavailable(L, "getfpscap");
    api().pushnumber(L, g_library.host.get_fps_cap());
    return 1;
}
int impl_set_fps_cap(State* L) {
    if (!g_library.host.set_fps_cap) return host_unavailable(L, "setfpscap");
    int cap = static_cast<int>(check_number(L, 1));
    if (!g_library.host.set_fps_cap(cap)) return fail(L, "could not set fps cap");
    return 0;
}

int impl_getrawmetatable(State* L) {
    if (!api().getmetatable || !api().getmetatable(L, 1)) {
        api().pushnil(L);
        return 1;
    }
    return 1;
}
int impl_setrawmetatable(State* L) {
    api().pushvalue(L, 2);
    if (api().setmetatable) api().setmetatable(L, 1);
    api().pushvalue(L, 1);
    return 1;
}
int impl_setreadonly(State* L) {
    if (!api().setreadonly) return host_unavailable(L, "setreadonly");
    api().setreadonly(L, 1, opt_bool(L, 2, true) ? 1 : 0);
    return 0;
}
int impl_isreadonly(State* L) {
    if (!api().getreadonly) return host_unavailable(L, "isreadonly");
    api().pushboolean(L, api().getreadonly(L, 1) ? 1 : 0);
    return 1;
}
int impl_make_readonly(State* L) {
    if (!api().setreadonly) return host_unavailable(L, "make_readonly");
    api().setreadonly(L, 1, 1);
    return 0;
}
int impl_make_writable(State* L) {
    if (!api().setreadonly) return host_unavailable(L, "make_writable");
    api().setreadonly(L, 1, 0);
    return 0;
}
int impl_iswritable(State* L) {
    if (!api().getreadonly) return host_unavailable(L, "iswritable");
    api().pushboolean(L, api().getreadonly(L, 1) ? 0 : 1);
    return 1;
}
int impl_hasmetatable(State* L) {
    bool present = api().getmetatable && api().getmetatable(L, 1);
    if (present) api().settop(L, -2);
    api().pushboolean(L, present ? 1 : 0);
    return 1;
}
int impl_getmetafield(State* L) {
    std::string field = check_string(L, 2);
    if (!api().getmetatable || !api().getmetatable(L, 1)) {
        api().pushnil(L);
        return 1;
    }
    push_string(L, field);
    api().rawget(L, -2);
    api().remove(L, -2);
    return 1;
}
int impl_hasmetafield(State* L) {
    int result = impl_getmetafield(L);
    bool present = api().type(L, -1) != luau::kTypeNil;
    api().settop(L, -2);
    api().pushboolean(L, present ? 1 : 0);
    return result;
}

bool function_what(State* L, int index, std::string& what) {
    if (!api().getinfo) return false;
    api().pushvalue(L, index);
    luau::DebugInfo info;
    int ok = api().getinfo(L, -1, ">S", &info);  
    if (!ok || !info.what) return false;
    what = info.what;
    return true;
}

int impl_iscclosure(State* L) {
    std::string what;
    if (!function_what(L, 1, what)) return host_unavailable(L, "iscclosure");
    api().pushboolean(L, what == "C" ? 1 : 0);
    return 1;
}
int impl_islclosure(State* L) {
    std::string what;
    if (!function_what(L, 1, what)) return host_unavailable(L, "islclosure");
    api().pushboolean(L, what != "C" ? 1 : 0);
    return 1;
}
int impl_checkclosure(State* L) {
    std::string what;
    bool ours = false;
    if (api().touserdata) {
        api().pushvalue(L, 1);
        const void* ptr = api().touserdata(L, -1);
        api().settop(L, -2);
        ours = ptr && executor_closures().count(ptr);
    }
    if (!ours && function_what(L, 1, what)) ours = what == "C";
    api().pushboolean(L, ours ? 1 : 0);
    return 1;
}
int impl_iscustomcclosure(State* L) { return impl_checkclosure(L); }

int cclosure_trampoline(State* L) {
    api().pushvalue(L, luau::upvalue_index(1));
    int nargs = api().gettop(L) - 1;
    for (int i = 1; i <= nargs; ++i) api().pushvalue(L, i);
    int status = api().pcall(L, nargs, -1, 0);
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - nargs;
}

int impl_newcclosure(State* L) {
    if (api().type(L, 1) != luau::kTypeFunction)
        return fail(L, "expected function, got " + type_name(L, 1));
    api().pushvalue(L, 1);
    api().pushcclosurek(L, cclosure_trampoline, "newcclosure", 1, nullptr);
    return 1;
}
int impl_newlclosure(State* L) {
    if (api().type(L, 1) != luau::kTypeFunction)
        return fail(L, "expected function, got " + type_name(L, 1));
    int loaded = load_source_closure(
        L, "local f = ... return function(...) return f(...) end", "=newlclosure");
    if (loaded != 1) return loaded;
    api().pushvalue(L, 1);
    int status = api().pcall(L, 1, 1, 0);
    if (status != luau::kOk) return api().raise(L);
    return 1;
}
int impl_clonefunction(State* L) {
    std::string what;
    if (function_what(L, 1, what) && what != "C" && api().clonelclosure) {
        api().clonelclosure(L, 1);
        return 1;
    }
    return host_unavailable(L, "clonefunction");
}
int impl_replaceclosure(State* L) {
    std::string what;
    if (!function_what(L, 1, what) || what != "C")
        return fail(L, "hookfunction: closure replacement requires proto access "
                       "that is not bound in this build");
    int original = registry_ref(L, 1);
    int replacement = registry_ref(L, 2);
    std::string key = std::to_string(original);
    hook_records()[key] = replacement;
    push_ref(L, original);
    return 1;
}
int impl_restorefunc(State* L) {
    int ref = registry_ref(L, 1);
    auto it = hook_records().find(std::to_string(ref));
    if (it == hook_records().end()) return fail(L, "function is not hooked");
    hook_records().erase(it);
    api().pushboolean(L, 1);
    return 1;
}
int impl_gethook(State* L) {
    int ref = registry_ref(L, 1);
    auto it = hook_records().find(std::to_string(ref));
    if (it == hook_records().end()) {
        api().pushnil(L);
        return 1;
    }
    push_ref(L, it->second);
    return 1;
}
int impl_isfunctionhooked(State* L) {
    int ref = registry_ref(L, 1);
    api().pushboolean(L, hook_records().count(std::to_string(ref)) ? 1 : 0);
    return 1;
}
int impl_hookmetamethod(State* L) {
    std::string method = check_string(L, 2);
    if (!api().getmetatable || !api().getmetatable(L, 1))
        return fail(L, "object has no metatable");
    push_string(L, method);
    api().rawget(L, -2);
    int original = api().gettop(L);
    bool was_readonly = api().getreadonly && api().getreadonly(L, -2);
    if (was_readonly && api().setreadonly) api().setreadonly(L, -2, 0);
    api().pushvalue(L, 3);
    set_field(L, -3, method.c_str());
    if (was_readonly && api().setreadonly) api().setreadonly(L, -2, 1);
    api().remove(L, original - 1);
    return 1;
}
int impl_getnamecallmethod(State* L) {
    if (namecall_method().empty()) {
        api().pushnil(L);
        return 1;
    }
    push_string(L, namecall_method());
    return 1;
}
int impl_setnamecallmethod(State* L) {
    namecall_method() = check_string(L, 1);
    return 0;
}

int impl_dumpbytecode(State* L) {
    std::string source = check_string(L, 1);
    auto compiled = g_library.runtime->dump_bytecode(source);
    if (!compiled.ok()) return fail(L, compiled.error);
    push_string(L, compiled.bytecode);
    return 1;
}
int impl_runbytecode(State* L) {
    std::string bytecode = check_string(L, 1);
    if (!luau::looks_like_bytecode(bytecode))
        return fail(L, "runbytecode expects bytecode, not source");
    std::string error;
    push_ref(L, g_library.env_ref);
    int env_index = api().gettop(L);
    if (!g_library.runtime->load_bytecode(L, bytecode, "=Eclipse", env_index, error)) {
        api().settop(L, env_index - 1);
        return fail(L, error);
    }
    api().remove(L, env_index);
    int top = api().gettop(L);
    int status = api().pcall(L, 0, -1, 0);
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - top + 1;
}

int impl_getinfo(State* L) {
    if (!api().getinfo) return host_unavailable(L, "debug.getinfo");
    luau::DebugInfo info;
    int ok = 0;
    if (api().type(L, 1) == luau::kTypeFunction) {
        api().pushvalue(L, 1);
        ok = api().getinfo(L, -1, ">Slnu", &info);  
    } else {
        double level_value = check_number(L, 1);
        int level = level_value >= 0 && level_value <= 100000
                        ? static_cast<int>(level_value)
                        : -1;
        ok = level >= 0 && api().getinfo(L, level + 1, "Slnuf", &info);
        if (ok) api().settop(L, -2);
    }
    if (!ok) {
        api().pushnil(L);
        return 1;
    }
    api().createtable(L, 0, 8);
    set_string_field(L, -1, "source", info.source ? info.source : "");
    set_string_field(L, -1, "short_src", info.short_src);
    set_number_field(L, -1, "linedefined", info.linedefined);
    set_number_field(L, -1, "currentline", info.currentline);
    set_string_field(L, -1, "what", info.what ? info.what : "");
    set_string_field(L, -1, "name", info.name ? info.name : "");
    set_string_field(L, -1, "namewhat", info.namewhat ? info.namewhat : "");
    set_number_field(L, -1, "nups", info.nups);
    return 1;
}
int checked_level(State* L, int index, double fallback = -1) {
    double value = fallback >= 0 ? opt_number(L, index, fallback)
                                 : check_number(L, index);
    if (!(value >= 0 && value <= 100000)) return -1;
    return static_cast<int>(value);
}

int impl_info(State* L) {
    int level = checked_level(L, 1);
    std::string options = check_string(L, 2);
    if (!api().getinfo) return host_unavailable(L, "debug.info");
    luau::DebugInfo info;
    if (!api().getinfo(L, level + 1, "Slnuf", &info)) {
        api().pushnil(L);
        return 1;
    }
    bool want_function = options.find('f') != std::string::npos;
    if (!want_function) api().settop(L, -2);
    int results = 0;
    bool counted_function = false;
    for (char option : options) {
        switch (option) {
            case 's': push_string(L, info.source ? info.source : ""); ++results; break;
            case 'l': api().pushnumber(L, info.currentline); ++results; break;
            case 'n': push_string(L, info.name ? info.name : ""); ++results; break;
            case 'f':
                if (!counted_function) { ++results; counted_function = true; }
                break;
            case 'u': api().pushnumber(L, info.nups); ++results; break;
            default: break;
        }
    }
    return results;
}
int impl_traceback(State* L) {
    std::string message = opt_string(L, 1, "");
    int level = checked_level(L, 2, 1);
    if (level < 0) level = 1;
    std::string out = message;
    if (!out.empty()) out += "\n";
    out += "stack traceback:";
    if (api().getinfo) {
        for (int i = level + 1; i < level + 32; ++i) {
            luau::DebugInfo info;
            if (!api().getinfo(L, i, "Sln", &info)) break;
            out += "\n\t";
            out += info.short_src;
            out += ":";
            out += std::to_string(info.currentline);
            if (info.name) {
                out += " in function '";
                out += info.name;
                out += "'";
            }
        }
    }
    push_string(L, out);
    return 1;
}
int impl_isvalidlevel(State* L) {
    int level = checked_level(L, 1);
    luau::DebugInfo info;
    bool valid = api().getinfo && api().getinfo(L, level + 1, "S", &info);
    api().pushboolean(L, valid ? 1 : 0);
    return 1;
}
int impl_getregistry(State* L) { return impl_getreg(L); }
int impl_getupvalue(State* L) {
    if (!api().getupvalue) return host_unavailable(L, "debug.getupvalue");
    int index = static_cast<int>(check_number(L, 2));
    const char* name = api().getupvalue(L, 1, index);
    if (!name) {
        api().pushnil(L);
        return 1;
    }
    return 1;
}
int impl_getupvalues(State* L) {
    if (!api().getupvalue) return host_unavailable(L, "debug.getupvalues");
    api().createtable(L, 0, 0);
    for (int i = 1; i <= 255; ++i) {
        const char* name = api().getupvalue(L, 1, i);
        if (!name) break;
        api().rawseti(L, -2, i);
    }
    return 1;
}
int impl_setupvalue(State* L) {
    if (!api().setupvalue) return host_unavailable(L, "debug.setupvalue");
    int index = static_cast<int>(check_number(L, 2));
    api().pushvalue(L, 3);
    const char* name = api().setupvalue(L, 1, index);
    if (!name) {
        api().settop(L, -2);
        return fail(L, "invalid upvalue index");
    }
    api().pushboolean(L, 1);
    return 1;
}

}
namespace {

struct SignalState {
    struct Handler {
        int ref = -1;
        bool once = false;
        bool enabled = true;
        std::shared_ptr<SignalState> owner;
    };
    std::vector<std::shared_ptr<Handler>> handlers;
    std::vector<State*> waiters;
    bool destroyed = false;
};

using HandlerPtr = std::shared_ptr<SignalState::Handler>;

struct ConnectionData {
    HandlerPtr handler;
};

Object* check_signal(State* L, int index) { return check_object(L, index, "SignalObject"); }

std::shared_ptr<SignalState> signal_of(Object* object) {
    return std::static_pointer_cast<SignalState>(object->data);
}

int fire_signal_state(State* L, const std::shared_ptr<SignalState>& signal,
                      int first_arg, int nargs) {
    auto handlers = signal->handlers;
    for (auto& handler : handlers) {
        if (!handler->enabled || handler->ref < 0) continue;
        push_ref(L, handler->ref);
        for (int i = 0; i < nargs; ++i) api().pushvalue(L, first_arg + i);
        int status = api().pcall(L, nargs, 0, 0);
        if (status != luau::kOk) api().settop(L, -2);
        if (handler->once) handler->enabled = false;
    }
    auto waiters = signal->waiters;
    signal->waiters.clear();
    for (State* waiter : waiters) {
        if (!api().resume || !api().xmove) continue;
        for (int i = 0; i < nargs; ++i) api().pushvalue(L, first_arg + i);
        api().xmove(L, waiter, nargs);
        api().resume(waiter, L, nargs);
    }
    return 0;
}

int connect_signal(State* L, bool once) {
    Object* object = check_signal(L, 1);
    if (api().type(L, 2) != luau::kTypeFunction)
        return fail(L, "expected function, got " + type_name(L, 2));
    auto signal = signal_of(object);
    auto handler = std::make_shared<SignalState::Handler>();
    handler->ref = registry_ref(L, 2);
    handler->once = once;
    handler->owner = signal;
    signal->handlers.push_back(handler);
    auto data = std::make_shared<ConnectionData>();
    data->handler = handler;
    Object* connection = push_object(L, "Connection", data);
    connection->bool_props["Connected"] = true;
    return 1;
}

int impl_signal_new(State* L) {
    push_object(L, "SignalObject", std::make_shared<SignalState>());
    return 1;
}
int impl_signalobject_connect(State* L) { return connect_signal(L, false); }
int impl_signalobject_once(State* L) { return connect_signal(L, true); }
int impl_signalobject_fire(State* L) {
    Object* object = check_signal(L, 1);
    return fire_signal_state(L, signal_of(object), 2, api().gettop(L) - 1);
}
int impl_signalobject_wait(State* L) {
    Object* object = check_signal(L, 1);
    if (!api().yield || (api().isyieldable && !api().isyieldable(L)))
        return fail(L, "Signal:Wait cannot yield in this thread");
    signal_of(object)->waiters.push_back(L);
    return api().yield(L, 0);
}
int impl_signalobject_destroy(State* L) {
    Object* object = check_signal(L, 1);
    auto signal = signal_of(object);
    signal->handlers.clear();
    signal->waiters.clear();
    signal->destroyed = true;
    object->destroyed = true;
    return 0;
}

HandlerPtr connection_handler(State* L, int index) {
    Object* object = check_object(L, index, "Connection");
    auto data = std::static_pointer_cast<ConnectionData>(object->data);
    if (!data || !data->handler) fail(L, "invalid connection");
    return data->handler;
}
int impl_connection_disconnect(State* L) {
    Object* object = check_object(L, 1, "Connection");
    auto handler = connection_handler(L, 1);
    handler->enabled = false;
    object->bool_props["Connected"] = false;
    if (handler->owner) {
        auto& handlers = handler->owner->handlers;
        handlers.erase(std::remove(handlers.begin(), handlers.end(), handler),
                       handlers.end());
    }
    return 0;
}
int impl_connection_enable(State* L) {
    connection_handler(L, 1)->enabled = true;
    check_object(L, 1, "Connection")->bool_props["Connected"] = true;
    return 0;
}
int impl_connection_disable(State* L) {
    connection_handler(L, 1)->enabled = false;
    check_object(L, 1, "Connection")->bool_props["Connected"] = false;
    return 0;
}
int impl_connection_fire(State* L) {
    auto handler = connection_handler(L, 1);
    push_ref(L, handler->ref);
    int nargs = api().gettop(L) - 1;
    for (int i = 0; i < nargs; ++i) api().pushvalue(L, 2 + i);
    int status = api().pcall(L, nargs, 0, 0);
    if (status != luau::kOk) return api().raise(L);
    return 0;
}
int impl_connection_defer(State* L) { return impl_connection_fire(L); }

struct RegexData {
    std::string pattern;
    std::regex compiled;
};

std::shared_ptr<RegexData> regex_of(State* L, int index) {
    Object* object = check_object(L, index, "RegexObject");
    return std::static_pointer_cast<RegexData>(object->data);
}

void push_match(State* L, const std::string& text, const std::smatch& match) {
    api().createtable(L, static_cast<int>(match.size()), 4);
    set_string_field(L, -1, "Match", match.str());
    set_number_field(L, -1, "Index", static_cast<double>(match.position() + 1));
    set_number_field(L, -1, "Length", static_cast<double>(match.length()));
    for (std::size_t i = 0; i < match.size(); ++i) {
        push_string(L, match[i].str());
        api().rawseti(L, -2, static_cast<int>(i + 1));
    }
    (void)text;
}

int impl_regex_new(State* L) {
    std::string pattern = check_string(L, 1);
    std::string flags = opt_string(L, 2, "");
    auto options = std::regex_constants::ECMAScript;
    if (flags.find('i') != std::string::npos) options |= std::regex_constants::icase;
    if (flags.find('m') != std::string::npos) options |= std::regex_constants::multiline;
    auto data = std::make_shared<RegexData>();
    data->pattern = pattern;
    try {
        data->compiled = std::regex(pattern, options);
    } catch (const std::regex_error& error) {
        return fail(L, std::string("invalid regex: ") + error.what());
    }
    Object* object = push_object(L, "RegexObject", data);
    object->string_props["Pattern"] = pattern;
    return 1;
}
int impl_escape(State* L) {
    std::string text = check_string(L, 1);
    std::string out;
    for (char c : text) {
        if (std::strchr(".^$*+?()[]{}|\\", c)) out += '\\';
        out += c;
    }
    push_string(L, out);
    return 1;
}
int impl_regexobject_match(State* L) {
    auto data = regex_of(L, 1);
    std::string text = check_string(L, 2);
    std::smatch match;
    if (!std::regex_search(text, match, data->compiled)) {
        api().pushnil(L);
        return 1;
    }
    push_match(L, text, match);
    return 1;
}
int impl_regexobject_matchmany(State* L) {
    auto data = regex_of(L, 1);
    std::string text = check_string(L, 2);
    api().createtable(L, 0, 0);
    int index = 1;
    auto begin = std::sregex_iterator(text.begin(), text.end(), data->compiled);
    for (auto it = begin; it != std::sregex_iterator(); ++it) {
        push_match(L, text, *it);
        api().rawseti(L, -2, index++);
    }
    return 1;
}
int impl_regexobject_replace(State* L) {
    auto data = regex_of(L, 1);
    std::string text = check_string(L, 2);
    std::string replacement = check_string(L, 3);
    push_string(L, std::regex_replace(text, data->compiled, replacement));
    return 1;
}

std::vector<Object*>& drawing_objects() {
    static std::vector<Object*> objects;
    return objects;
}

int impl_drawing_new(State* L) {
    std::string class_name = check_string(L, 1);
    static const std::set<std::string> classes = {
        "Line", "Square", "Circle", "Triangle", "Text", "Image", "Quad"};
    if (!classes.count(class_name))
        return fail(L, "invalid Drawing class: " + class_name);
    Object* object = push_object(L, "DrawingObject", nullptr);
    object->string_props["ClassName"] = class_name;
    object->bool_props["Visible"] = false;
    object->number_props["Transparency"] = 1;
    object->number_props["ZIndex"] = 0;
    drawing_objects().push_back(object);
    return 1;
}
int impl_cleardrawcache(State* L) {
    for (Object* object : drawing_objects()) object->destroyed = true;
    drawing_objects().clear();
    (void)L;
    return 0;
}
int impl_drawingobject_remove(State* L) {
    Object* object = check_object(L, 1, "DrawingObject");
    object->destroyed = true;
    object->bool_props["Visible"] = false;
    auto& objects = drawing_objects();
    objects.erase(std::remove(objects.begin(), objects.end(), object), objects.end());
    return 0;
}
int impl_isrenderobj(State* L) {
    api().pushboolean(L, is_object(L, 1, "DrawingObject") ? 1 : 0);
    return 1;
}
int impl_getrenderproperty(State* L) {
    Object* object = check_object(L, 1, "DrawingObject");
    std::string property = check_string(L, 2);
    auto sit = object->string_props.find(property);
    if (sit != object->string_props.end()) { push_string(L, sit->second); return 1; }
    auto nit = object->number_props.find(property);
    if (nit != object->number_props.end()) { api().pushnumber(L, nit->second); return 1; }
    auto bit = object->bool_props.find(property);
    if (bit != object->bool_props.end()) {
        api().pushboolean(L, bit->second ? 1 : 0);
        return 1;
    }
    api().pushnil(L);
    return 1;
}
int impl_setrenderproperty(State* L) {
    Object* object = check_object(L, 1, "DrawingObject");
    std::string property = check_string(L, 2);
    int type = api().type(L, 3);
    if (type == luau::kTypeString) object->string_props[property] = check_string(L, 3);
    else if (type == luau::kTypeNumber) object->number_props[property] = check_number(L, 3);
    else if (type == luau::kTypeBoolean)
        object->bool_props[property] = api().toboolean(L, 3) != 0;
    else return fail(L, "unsupported render property type: " + type_name(L, 3));
    if (g_library.host.host_call) {
        std::string error;
        g_library.host.host_call(L, "drawing.setproperty", error);
    }
    return 0;
}

int push_http_response(State* L, const HttpResult& response) {
    api().createtable(L, 0, 5);
    set_bool_field(L, -1, "Success", response.status >= 200 && response.status < 300);
    set_number_field(L, -1, "StatusCode", static_cast<double>(response.status));
    set_string_field(L, -1, "StatusMessage", response.error);
    set_string_field(L, -1, "Body", response.body);
    api().createtable(L, 0, static_cast<int>(response.headers.size()));
    for (auto& [name, value] : response.headers)
        set_string_field(L, -1, name.c_str(), value);
    set_field(L, -2, "Headers");
    return 1;
}

HttpResult do_http(State* L, const std::string& method, const std::string& url,
                   const std::string& body,
                   const std::vector<std::pair<std::string, std::string>>& headers) {
    if (!g_library.host.http) fail(L, "request is not available in this build: host service not wired");
    return g_library.host.http(method, url, body, headers);
}

int impl_request(State* L) {
    if (api().type(L, 1) != luau::kTypeTable)
        return fail(L, "expected table, got " + type_name(L, 1));
    auto field_string = [&](const char* name, const std::string& fallback) {
        api().getfield(L, 1, name);
        std::string value = api().type(L, -1) == luau::kTypeString
                                ? check_string(L, -1) : fallback;
        api().settop(L, -2);
        return value;
    };
    std::string url = field_string("Url", "");
    if (url.empty()) url = field_string("url", "");
    if (url.empty()) return fail(L, "request table is missing Url");
    std::string method = field_string("Method", "GET");
    std::string body = field_string("Body", "");
    std::vector<std::pair<std::string, std::string>> headers;
    api().getfield(L, 1, "Headers");
    if (api().type(L, -1) == luau::kTypeTable && api().next) {
        api().pushnil(L);
        while (api().next(L, -2)) {
            if (api().type(L, -2) == luau::kTypeString &&
                api().type(L, -1) == luau::kTypeString)
                headers.emplace_back(check_string(L, -2), check_string(L, -1));
            api().settop(L, -2);
        }
    }
    api().settop(L, -2);
    return push_http_response(L, do_http(L, method, url, body, headers));
}
int impl_httpget(State* L) {
    std::string url = check_string(L, 1);
    HttpResult response = do_http(L, "GET", url, "", {});
    if (response.status < 200 || response.status >= 300)
        return fail(L, response.error.empty()
                           ? "HTTP request failed with status " +
                                 std::to_string(response.status)
                           : response.error);
    push_string(L, response.body);
    return 1;
}
int impl_httppost(State* L) {
    std::string url = check_string(L, 1);
    std::string body = check_string(L, 2);
    std::string content_type = opt_string(L, 3, "application/json");
    HttpResult response = do_http(L, "POST", url, body,
                                  {{"Content-Type", content_type}});
    if (response.status < 200 || response.status >= 300)
        return fail(L, response.error.empty()
                           ? "HTTP request failed with status " +
                                 std::to_string(response.status)
                           : response.error);
    push_string(L, response.body);
    return 1;
}

int console_write(State* L, const char* kind) {
    std::string text;
    for (int i = 1; i <= api().gettop(L); ++i) {
        if (i > 1) text += '\t';
        if (api().type(L, i) == luau::kTypeString) text += check_string(L, i);
        else if (api().type(L, i) == luau::kTypeNumber)
            text += std::to_string(check_number(L, i));
        else
            text += type_name(L, i);
    }
    if (g_library.host.console) g_library.host.console(kind, text);
    else std::fprintf(stderr, "[%s] %s\n", kind, text.c_str());
    return 0;
}
int impl_rconsoleprint(State* L) { return console_write(L, "print"); }
int impl_rconsoleinfo(State* L) { return console_write(L, "info"); }
int impl_rconsolewarn(State* L) { return console_write(L, "warn"); }
int impl_rconsoleerr(State* L) { return console_write(L, "err"); }
int impl_rconsoleclear(State* L) { return console_write(L, "clear"); }
int impl_rconsoledestroy(State* L) { return console_write(L, "destroy"); }
int impl_rconsolehide(State* L) { return console_write(L, "hide"); }
int impl_rconsoleshow(State* L) { return console_write(L, "show"); }
int impl_rconsolecreate(State* L) { return console_write(L, "create"); }
int impl_rconsolename(State* L) { return console_write(L, "name"); }
int impl_rconsoleinput(State* L) {
    if (!g_library.host.console_input) return host_unavailable(L, "rconsoleinput");
    std::string text;
    if (!g_library.host.console_input(text)) return fail(L, "console input cancelled");
    push_string(L, text);
    return 1;
}

int input_action(State* L, const char* action) {
    if (!g_library.host.input) return host_unavailable(L, action);
    double a = opt_number(L, 1, 0);
    double b = opt_number(L, 2, 0);
    if (!g_library.host.input(action, a, b))
        return fail(L, std::string("input injection failed: ") + action);
    return 0;
}
int impl_keypress(State* L) { return input_action(L, "keypress"); }
int impl_keyrelease(State* L) { return input_action(L, "keyrelease"); }
int impl_keyclick(State* L) { return input_action(L, "keyclick"); }
int impl_mouse1press(State* L) { return input_action(L, "mouse1press"); }
int impl_mouse1release(State* L) { return input_action(L, "mouse1release"); }
int impl_mouse1click(State* L) { return input_action(L, "mouse1click"); }
int impl_mouse2press(State* L) { return input_action(L, "mouse2press"); }
int impl_mouse2release(State* L) { return input_action(L, "mouse2release"); }
int impl_mouse2click(State* L) { return input_action(L, "mouse2click"); }
int impl_mousemoveabs(State* L) { return input_action(L, "mousemoveabs"); }
int impl_mousemoverel(State* L) { return input_action(L, "mousemoverel"); }
int impl_mousescroll(State* L) { return input_action(L, "mousescroll"); }
int impl_isrbxactive(State* L) {
    if (!g_library.host.window_active) return host_unavailable(L, "isrbxactive");
    api().pushboolean(L, g_library.host.window_active() ? 1 : 0);
    return 1;
}
int impl_isgameactive(State* L) { return impl_isrbxactive(L); }

int impl_setclipboard(State* L) {
    if (!g_library.host.set_clipboard) return host_unavailable(L, "setclipboard");
    if (!g_library.host.set_clipboard(check_string(L, 1)))
        return fail(L, "could not set clipboard");
    return 0;
}
int impl_getclipboard(State* L) {
    if (!g_library.host.get_clipboard) return host_unavailable(L, "getclipboard");
    std::string text;
    if (!g_library.host.get_clipboard(text)) return fail(L, "could not read clipboard");
    push_string(L, text);
    return 1;
}
int impl_messagebox(State* L) {
    if (!g_library.host.messagebox) return host_unavailable(L, "messagebox");
    std::string text = check_string(L, 1);
    std::string caption = opt_string(L, 2, "Eclipse");
    int flags = static_cast<int>(opt_number(L, 3, 0));
    api().pushnumber(L, g_library.host.messagebox(text, caption, flags));
    return 1;
}
int impl_require(State* L) {
    auto it = named_refs().find("roblox.require");
    if (it == named_refs().end() || it->second < 0)
        return host_delegate(L, "require");
    push_ref(L, it->second);
    int nargs = api().gettop(L) - 1;
    for (int i = 0; i < nargs; ++i) api().pushvalue(L, 1 + i);
    int status = api().pcall(L, nargs, -1, 0);
    if (status != luau::kOk) return api().raise(L);
    return api().gettop(L) - nargs;
}

std::map<void*, int>& instance_cache() {
    static std::map<void*, int> cache;
    return cache;
}
int impl_invalidate(State* L) {
    void* ptr = api().touserdata ? api().touserdata(L, 1) : nullptr;
    instance_cache().erase(ptr);
    return 0;
}
int impl_replace(State* L) {
    void* ptr = api().touserdata ? api().touserdata(L, 1) : nullptr;
    if (!ptr) return fail(L, "cache.replace expects an instance");
    instance_cache()[ptr] = registry_ref(L, 2);
    return 0;
}
int impl_iscached(State* L) {
    void* ptr = api().touserdata ? api().touserdata(L, 1) : nullptr;
    api().pushboolean(L, ptr && instance_cache().count(ptr) ? 1 : 0);
    return 1;
}
int impl_getinstancecache(State* L) {
    api().createtable(L, 0, static_cast<int>(instance_cache().size()));
    int index = 1;
    for (auto& [ptr, ref] : instance_cache()) {
        (void)ptr;
        push_ref(L, ref);
        api().rawseti(L, -2, index++);
    }
    return 1;
}
int impl_compareinstances(State* L) {
    void* a = api().touserdata ? api().touserdata(L, 1) : nullptr;
    void* b = api().touserdata ? api().touserdata(L, 2) : nullptr;
    bool same = (a && a == b) ||
                (api().rawequal && api().rawequal(L, 1, 2));
    api().pushboolean(L, same ? 1 : 0);
    return 1;
}

struct FileData {
    std::string path;
    bool folder = false;
};

std::shared_ptr<FileData> file_of(State* L, int index) {
    Object* object = check_object(L, index);
    if (object->kind != "FileItem" && object->kind != "FolderItem")
        fail(L, "expected FileItem or FolderItem");
    return std::static_pointer_cast<FileData>(object->data);
}

int push_file_item(State* L, const std::string& path) {
    auto data = std::make_shared<FileData>();
    data->path = path;
    std::error_code ec;
    data->folder = std::filesystem::is_directory(path, ec);
    Object* object = push_object(L, data->folder ? "FolderItem" : "FileItem", data);
    object->string_props["Path"] = path;
    object->string_props["Name"] = std::filesystem::path(path).filename().string();
    return 1;
}

int file_dialog(State* L, const char* kind, bool multiple) {
    if (!g_library.host.file_dialog) return host_unavailable(L, kind);
    std::vector<std::string> paths;
    if (!g_library.host.file_dialog(kind, paths)) {
        api().pushnil(L);
        return 1;
    }
    if (!multiple) {
        if (paths.empty()) {
            api().pushnil(L);
            return 1;
        }
        return push_file_item(L, paths[0]);
    }
    api().createtable(L, static_cast<int>(paths.size()), 0);
    int index = 1;
    for (auto& path : paths) {
        push_file_item(L, path);
        api().rawseti(L, -2, index++);
    }
    return 1;
}
int impl_openfiledialog(State* L) { return file_dialog(L, "openfiledialog", false); }
int impl_openfilesdialog(State* L) { return file_dialog(L, "openfilesdialog", true); }
int impl_openfolderdialog(State* L) { return file_dialog(L, "openfolderdialog", false); }
int impl_savefiledialog(State* L) { return file_dialog(L, "savefiledialog", false); }

int impl_fileitem_getname(State* L) {
    push_string(L, std::filesystem::path(file_of(L, 1)->path).filename().string());
    return 1;
}
int impl_fileitem_isfile(State* L) {
    std::error_code ec;
    api().pushboolean(L, std::filesystem::is_regular_file(file_of(L, 1)->path, ec) ? 1 : 0);
    return 1;
}
int impl_fileitem_isfolder(State* L) {
    std::error_code ec;
    api().pushboolean(L, std::filesystem::is_directory(file_of(L, 1)->path, ec) ? 1 : 0);
    return 1;
}
int impl_fileitem_delete(State* L) {
    std::error_code ec;
    std::filesystem::remove_all(file_of(L, 1)->path, ec);
    if (ec) return fail(L, "could not delete: " + ec.message());
    return 0;
}
int impl_fileitem_read(State* L) {
    push_string(L, read_whole_file(L, file_of(L, 1)->path));
    return 1;
}
int impl_fileitem_write(State* L) {
    write_whole_file(L, file_of(L, 1)->path, check_string(L, 2), false);
    return 0;
}
int impl_fileitem_append(State* L) {
    write_whole_file(L, file_of(L, 1)->path, check_string(L, 2), true);
    return 0;
}
int impl_folderitem_list(State* L) {
    std::string path = file_of(L, 1)->path;
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec))
        return fail(L, "path is not a folder");
    api().createtable(L, 0, 0);
    int index = 1;
    for (auto& entry : std::filesystem::directory_iterator(path, ec)) {
        push_file_item(L, entry.path().string());
        api().rawseti(L, -2, index++);
    }
    return 1;
}
int impl_folderitem_makefolder(State* L) {
    std::string name = check_string(L, 2);
    if (name.find('/') != std::string::npos || name == "..")
        return fail(L, "invalid folder name");
    std::filesystem::path target = std::filesystem::path(file_of(L, 1)->path) / name;
    std::error_code ec;
    std::filesystem::create_directories(target, ec);
    if (ec) return fail(L, "could not create folder: " + ec.message());
    return push_file_item(L, target.string());
}

struct WebSocketData {
    std::string url;
    bool closed = false;
};
int impl_connect(State* L) {
    std::string url = check_string(L, 1);
    if (!g_library.host.websocket_connect)
        return host_unavailable(L, "WebSocket.connect");
    std::string error;
    if (!g_library.host.websocket_connect(url, error))
        return fail(L, error.empty() ? "websocket connection failed" : error);
    auto data = std::make_shared<WebSocketData>();
    data->url = url;
    Object* object = push_object(L, "WebSocketObject", data);
    object->string_props["Url"] = url;
    return 1;
}
int impl_websocketobject_send(State* L) {
    Object* object = check_object(L, 1, "WebSocketObject");
    auto data = std::static_pointer_cast<WebSocketData>(object->data);
    if (data->closed) return fail(L, "websocket is closed");
    if (!g_library.host.websocket_send) return host_unavailable(L, "WebSocket.Send");
    if (!g_library.host.websocket_send(check_string(L, 2)))
        return fail(L, "websocket send failed");
    return 0;
}
int impl_websocketobject_close(State* L) {
    Object* object = check_object(L, 1, "WebSocketObject");
    auto data = std::static_pointer_cast<WebSocketData>(object->data);
    if (!data->closed && g_library.host.websocket_close) g_library.host.websocket_close();
    data->closed = true;
    return 0;
}

std::map<std::string, std::shared_ptr<SignalState>>& comm_channels() {
    static std::map<std::string, std::shared_ptr<SignalState>> channels;
    return channels;
}

int push_comm_channel(State* L, const std::string& name) {
    auto& channels = comm_channels();
    auto it = channels.find(name);
    if (it == channels.end())
        it = channels.emplace(name, std::make_shared<SignalState>()).first;
    Object* object = push_object(L, "CommChannel", it->second);
    object->string_props["Name"] = name;
    return 1;
}
int impl_create_comm_channel(State* L) {
    return push_comm_channel(L, check_string(L, 1));
}
int impl_get_comm_channel(State* L) {
    return push_comm_channel(L, check_string(L, 1));
}
int impl_register_comm_channel(State* L) {
    return push_comm_channel(L, check_string(L, 1));
}
int impl_commchannel_connect(State* L) {
    Object* object = check_object(L, 1, "CommChannel");
    if (api().type(L, 2) != luau::kTypeFunction)
        return fail(L, "expected function, got " + type_name(L, 2));
    auto signal = signal_of(object);
    auto handler = std::make_shared<SignalState::Handler>();
    handler->ref = registry_ref(L, 2);
    handler->owner = signal;
    signal->handlers.push_back(handler);
    auto data = std::make_shared<ConnectionData>();
    data->handler = handler;
    Object* connection = push_object(L, "Connection", data);
    connection->bool_props["Connected"] = true;
    return 1;
}
int impl_commchannel_once(State* L) {
    int result = impl_commchannel_connect(L);
    Object* object = check_object(L, -1, "Connection");
    auto data = std::static_pointer_cast<ConnectionData>(object->data);
    data->handler->once = true;
    return result;
}
int impl_commchannel_wait(State* L) {
    Object* object = check_object(L, 1, "CommChannel");
    if (!api().yield || (api().isyieldable && !api().isyieldable(L)))
        return fail(L, "CommChannel:Wait cannot yield in this thread");
    signal_of(object)->waiters.push_back(L);
    return api().yield(L, 0);
}
int impl_commchannel_disconnect(State* L) {
    Object* object = check_object(L, 1, "CommChannel");
    signal_of(object)->handlers.clear();
    return 0;
}

int impl_actorenv_getgenv(State* L) { return impl_getgenv(L); }
int impl_actorenv_loadstring(State* L) { return impl_loadstring(L); }

#define HOST_IMPL(name) \
    int impl_##name(State* L) { return host_delegate(L, #name); }

HOST_IMPL(get_actors)
HOST_IMPL(get_deleted_actors)
HOST_IMPL(get_actor_states)
HOST_IMPL(get_actor_threads)
HOST_IMPL(get_game_state)
HOST_IMPL(get_lua_state)
HOST_IMPL(get_actor_env)
HOST_IMPL(get_actor_scripts)
HOST_IMPL(get_actor_running_scripts)
HOST_IMPL(getactorloadedmodules)
HOST_IMPL(run_on_actor)
HOST_IMPL(run_on_actor_sync)
HOST_IMPL(run_on_thread)
HOST_IMPL(is_parallel)
HOST_IMPL(get_current_actor)
HOST_IMPL(actorenv_get_current_actor)
HOST_IMPL(actorenv_isparallel)
HOST_IMPL(actor_new)
HOST_IMPL(actorproxy_execute)
HOST_IMPL(actorproxy_getactors)
HOST_IMPL(getscripthash)
HOST_IMPL(cloneref)
HOST_IMPL(getinstancesbyclass)
HOST_IMPL(get_instances)
HOST_IMPL(get_nil_instances)
HOST_IMPL(get_scripts)
HOST_IMPL(get_modules)
HOST_IMPL(getloadedmodules)
HOST_IMPL(getrunningscripts)
HOST_IMPL(getcallingscript)
HOST_IMPL(getscriptclosure)
HOST_IMPL(getscriptfromthread)
HOST_IMPL(getscriptthread)
HOST_IMPL(dumpstring)
HOST_IMPL(get_callback_member)
HOST_IMPL(set_callback_member)
HOST_IMPL(get_hidden_prop)
HOST_IMPL(get_hidden_properties)
HOST_IMPL(set_hidden_prop)
HOST_IMPL(get_properties)
HOST_IMPL(is_scriptable)
HOST_IMPL(set_scriptable)
HOST_IMPL(fire_signal)
HOST_IMPL(fireclickdetector)
HOST_IMPL(fireproximityprompt)
HOST_IMPL(firetouchinterest)
HOST_IMPL(get_connection)
HOST_IMPL(get_signal_cons)
HOST_IMPL(get_signal_arguments)
HOST_IMPL(get_signal_arguments_info)
HOST_IMPL(get_signal_whitelist)
HOST_IMPL(replicate_signal)
HOST_IMPL(can_signal_replicate)
HOST_IMPL(saveinstance)
HOST_IMPL(getthreads)
HOST_IMPL(getallthreads)
HOST_IMPL(getrender_step_list)
HOST_IMPL(__getrendersteppedlist)

#undef HOST_IMPL

#define PROTO_IMPL(name, reason) \
    int impl_##name(State* L) { \
        (void)L; \
        return fail(L, std::string(#name) + \
                           " is not available in this build: " + reason); \
    }

PROTO_IMPL(disassemble, "proto disassembly is not bound")
PROTO_IMPL(getfunctionbytecode, "proto bytecode access is not bound")
PROTO_IMPL(getfunctionhash, "proto bytecode access is not bound")
PROTO_IMPL(hookproto, "proto replacement is not bound")
PROTO_IMPL(restoreproto, "proto replacement is not bound")
PROTO_IMPL(isprotohooked, "proto replacement is not bound")
PROTO_IMPL(getconstant, "proto constant access is not bound")
PROTO_IMPL(getconstants, "proto constant access is not bound")
PROTO_IMPL(setconstant, "proto constant access is not bound")
PROTO_IMPL(getproto, "proto access is not bound")
PROTO_IMPL(getprotos, "proto access is not bound")
PROTO_IMPL(getstack, "stack value access is not bound")
PROTO_IMPL(setstack, "stack value access is not bound")
PROTO_IMPL(setinfo, "proto info mutation is not bound")
PROTO_IMPL(setname, "proto name mutation is not bound")
PROTO_IMPL(getcallstack, "call stack value access is not bound")
PROTO_IMPL(getgc, "GC object enumeration is not bound")
PROTO_IMPL(filtergc, "GC object enumeration is not bound")

#undef PROTO_IMPL

}
namespace {

const std::map<std::string, luau::CFunction>& dispatch() {
    static const std::map<std::string, luau::CFunction> table = {
        {"__getrendersteppedlist", impl___getrendersteppedlist},
        {"actor_new", impl_actor_new},
        {"actorenv_get_current_actor", impl_actorenv_get_current_actor},
        {"actorenv_getgenv", impl_actorenv_getgenv},
        {"actorenv_isparallel", impl_actorenv_isparallel},
        {"actorenv_loadstring", impl_actorenv_loadstring},
        {"actorproxy_execute", impl_actorproxy_execute},
        {"actorproxy_getactors", impl_actorproxy_getactors},
        {"appendfile", impl_appendfile},
        {"appendfileasync", impl_appendfileasync},
        {"arshift", impl_arshift},
        {"badd", impl_badd},
        {"band", impl_band},
        {"base64_decode", impl_base64_decode},
        {"base64_encode", impl_base64_encode},
        {"bdiv", impl_bdiv},
        {"bmul", impl_bmul},
        {"bnot", impl_bnot},
        {"bor", impl_bor},
        {"bsub", impl_bsub},
        {"bswap", impl_bswap},
        {"bxor", impl_bxor},
        {"can_signal_replicate", impl_can_signal_replicate},
        {"checkcaller", impl_checkcaller},
        {"checkclosure", impl_checkclosure},
        {"clear_queue_on_teleport", impl_clear_queue_on_teleport},
        {"cleardrawcache", impl_cleardrawcache},
        {"clonefunction", impl_clonefunction},
        {"cloneref", impl_cloneref},
        {"commchannel_connect", impl_commchannel_connect},
        {"commchannel_disconnect", impl_commchannel_disconnect},
        {"commchannel_once", impl_commchannel_once},
        {"commchannel_wait", impl_commchannel_wait},
        {"comparefunction", impl_comparefunction},
        {"compareinstances", impl_compareinstances},
        {"connect", impl_connect},
        {"connection_defer", impl_connection_defer},
        {"connection_disable", impl_connection_disable},
        {"connection_disconnect", impl_connection_disconnect},
        {"connection_enable", impl_connection_enable},
        {"connection_fire", impl_connection_fire},
        {"create_comm_channel", impl_create_comm_channel},
        {"decrypt", impl_decrypt},
        {"delfile", impl_delfile},
        {"delfolder", impl_delfolder},
        {"disassemble", executor_proto::lua_disassemble},
        {"dofile", impl_dofile},
        {"drawing_new", impl_drawing_new},
        {"drawingobject_remove", impl_drawingobject_remove},
        {"dumpbytecode", impl_dumpbytecode},
        {"dumpstring", impl_dumpstring},
        {"encrypt", impl_encrypt},
        {"escape", impl_escape},
        {"fileitem_append", impl_fileitem_append},
        {"fileitem_delete", impl_fileitem_delete},
        {"fileitem_getname", impl_fileitem_getname},
        {"fileitem_isfile", impl_fileitem_isfile},
        {"fileitem_isfolder", impl_fileitem_isfolder},
        {"fileitem_read", impl_fileitem_read},
        {"fileitem_write", impl_fileitem_write},
        {"filtergc", executor_proto::lua_filtergc},
        {"fire_signal", impl_fire_signal},
        {"fireclickdetector", impl_fireclickdetector},
        {"fireproximityprompt", impl_fireproximityprompt},
        {"firetouchinterest", impl_firetouchinterest},
        {"folderitem_list", impl_folderitem_list},
        {"folderitem_makefolder", impl_folderitem_makefolder},
        {"generatebytes", impl_generatebytes},
        {"generatekey", impl_generatekey},
        {"get_actor_env", impl_get_actor_env},
        {"get_actor_running_scripts", impl_get_actor_running_scripts},
        {"get_actor_scripts", impl_get_actor_scripts},
        {"get_actor_states", impl_get_actor_states},
        {"get_actor_threads", impl_get_actor_threads},
        {"get_actors", impl_get_actors},
        {"get_callback_member", impl_get_callback_member},
        {"get_comm_channel", impl_get_comm_channel},
        {"get_connection", impl_get_connection},
        {"get_current_actor", impl_get_current_actor},
        {"get_deleted_actors", impl_get_deleted_actors},
        {"get_fps_cap", impl_get_fps_cap},
        {"get_game_state", impl_get_game_state},
        {"get_hidden_gui", impl_get_hidden_gui},
        {"get_hidden_prop", impl_get_hidden_prop},
        {"get_hidden_properties", impl_get_hidden_properties},
        {"get_hwid", impl_get_hwid},
        {"get_instances", impl_get_instances},
        {"get_lua_state", impl_get_lua_state},
        {"get_modules", impl_get_modules},
        {"get_nil_instances", impl_get_nil_instances},
        {"get_process_identifier", impl_get_process_identifier},
        {"get_properties", impl_get_properties},
        {"get_scripts", impl_get_scripts},
        {"get_signal_arguments", impl_get_signal_arguments},
        {"get_signal_arguments_info", impl_get_signal_arguments_info},
        {"get_signal_cons", impl_get_signal_cons},
        {"get_signal_whitelist", impl_get_signal_whitelist},
        {"get_thread_identity", impl_get_thread_identity},
        {"getactorloadedmodules", impl_getactorloadedmodules},
        {"getallthreads", impl_getallthreads},
        {"getcallingscript", impl_getcallingscript},
        {"getcallstack", impl_getcallstack},
        {"getclipboard", impl_getclipboard},
        {"getconstant", executor_proto::lua_proto_getconstant},
        {"getconstants", executor_proto::lua_proto_getconstants},
        {"getcustomasset", impl_getcustomasset},
        {"getexecutorname", impl_getexecutorname},
        {"getexecutorversion", impl_getexecutorversion},
        {"getfenv", impl_getfenv},
        {"getfunctionbytecode", executor_proto::lua_getfunctionbytecode},
        {"getfunctionhash", executor_proto::lua_getfunctionhash},
        {"getgc", executor_proto::lua_proto_getgc},
        {"getgenv", impl_getgenv},
        {"gethook", impl_gethook},
        {"getinfo", impl_getinfo},
        {"getinstancecache", impl_getinstancecache},
        {"getinstancesbyclass", impl_getinstancesbyclass},
        {"getloadedmodules", impl_getloadedmodules},
        {"getmenv", impl_getmenv},
        {"getmetafield", impl_getmetafield},
        {"getnamecallmethod", impl_getnamecallmethod},
        {"getproto", executor_proto::lua_proto_getproto},
        {"getprotos", executor_proto::lua_proto_getprotos},
        {"getrawmetatable", impl_getrawmetatable},
        {"getreg", impl_getreg},
        {"getregistry", impl_getregistry},
        {"getrender_step_list", impl_getrender_step_list},
        {"getrenderproperty", impl_getrenderproperty},
        {"getrenv", impl_getrenv},
        {"getrunningscripts", impl_getrunningscripts},
        {"getscriptclosure", impl_getscriptclosure},
        {"getscriptfromthread", impl_getscriptfromthread},
        {"getscripthash", impl_getscripthash},
        {"getscriptthread", impl_getscriptthread},
        {"getstack", executor_proto::lua_proto_getstack},
        {"gettenv", impl_gettenv},
        {"getthreads", impl_getthreads},
        {"getupvalue", impl_getupvalue},
        {"getupvalues", impl_getupvalues},
        {"hash", impl_hash},
        {"hasmetafield", impl_hasmetafield},
        {"hasmetatable", impl_hasmetatable},
        {"hmac", impl_hmac},
        {"hookmetamethod", impl_hookmetamethod},
        {"hookproto", executor_proto::lua_hookproto},
        {"httpget", impl_httpget},
        {"httppost", impl_httppost},
        {"info", impl_info},
        {"invalidate", impl_invalidate},
        {"is_our_thread", impl_is_our_thread},
        {"is_parallel", impl_is_parallel},
        {"is_scriptable", impl_is_scriptable},
        {"iscached", impl_iscached},
        {"iscclosure", impl_iscclosure},
        {"iscustomcclosure", impl_iscustomcclosure},
        {"isfile", impl_isfile},
        {"isfolder", impl_isfolder},
        {"isfunctionhooked", impl_isfunctionhooked},
        {"isgameactive", impl_isgameactive},
        {"islclosure", impl_islclosure},
        {"isprotohooked", executor_proto::lua_isprotohooked},
        {"isrbxactive", impl_isrbxactive},
        {"isreadonly", impl_isreadonly},
        {"isrenderobj", impl_isrenderobj},
        {"isvalidlevel", impl_isvalidlevel},
        {"iswritable", impl_iswritable},
        {"keyclick", impl_keyclick},
        {"keypress", impl_keypress},
        {"keyrelease", impl_keyrelease},
        {"listfiles", impl_listfiles},
        {"loadfile", impl_loadfile},
        {"loadfileasync", impl_loadfileasync},
        {"loadstring", impl_loadstring},
        {"lshift", impl_lshift},
        {"lz4compress", impl_lz4compress},
        {"lz4decompress", impl_lz4decompress},
        {"make_readonly", impl_make_readonly},
        {"make_writable", impl_make_writable},
        {"makefolder", impl_makefolder},
        {"messagebox", impl_messagebox},
        {"mouse1click", impl_mouse1click},
        {"mouse1press", impl_mouse1press},
        {"mouse1release", impl_mouse1release},
        {"mouse2click", impl_mouse2click},
        {"mouse2press", impl_mouse2press},
        {"mouse2release", impl_mouse2release},
        {"mousemoveabs", impl_mousemoveabs},
        {"mousemoverel", impl_mousemoverel},
        {"mousescroll", impl_mousescroll},
        {"newcclosure", impl_newcclosure},
        {"newlclosure", impl_newlclosure},
        {"openfiledialog", impl_openfiledialog},
        {"openfilesdialog", impl_openfilesdialog},
        {"openfolderdialog", impl_openfolderdialog},
        {"queue_on_teleport", impl_queue_on_teleport},
        {"random", impl_random},
        {"rconsoleclear", impl_rconsoleclear},
        {"rconsolecreate", impl_rconsolecreate},
        {"rconsoledestroy", impl_rconsoledestroy},
        {"rconsoleerr", impl_rconsoleerr},
        {"rconsolehide", impl_rconsolehide},
        {"rconsoleinfo", impl_rconsoleinfo},
        {"rconsoleinput", impl_rconsoleinput},
        {"rconsolename", impl_rconsolename},
        {"rconsoleprint", impl_rconsoleprint},
        {"rconsoleshow", impl_rconsoleshow},
        {"rconsolewarn", impl_rconsolewarn},
        {"readfile", impl_readfile},
        {"readfileasync", impl_readfileasync},
        {"regex_new", impl_regex_new},
        {"regexobject_match", impl_regexobject_match},
        {"regexobject_matchmany", impl_regexobject_matchmany},
        {"regexobject_replace", impl_regexobject_replace},
        {"register_comm_channel", impl_register_comm_channel},
        {"replace", impl_replace},
        {"replaceclosure", impl_replaceclosure},
        {"replicate_signal", impl_replicate_signal},
        {"request", impl_request},
        {"require", impl_require},
        {"restorefunc", impl_restorefunc},
        {"restoreproto", executor_proto::lua_restoreproto},
        {"rol", impl_rol},
        {"ror", impl_ror},
        {"rshift", impl_rshift},
        {"run_on_actor", impl_run_on_actor},
        {"run_on_actor_sync", impl_run_on_actor_sync},
        {"run_on_thread", impl_run_on_thread},
        {"runbytecode", impl_runbytecode},
        {"savefiledialog", impl_savefiledialog},
        {"saveinstance", impl_saveinstance},
        {"set_callback_member", impl_set_callback_member},
        {"set_fps_cap", impl_set_fps_cap},
        {"set_hidden_prop", impl_set_hidden_prop},
        {"set_scriptable", impl_set_scriptable},
        {"set_thread_identity", impl_set_thread_identity},
        {"setclipboard", impl_setclipboard},
        {"setconstant", executor_proto::lua_proto_setconstant},
        {"setidentity", impl_setidentity},
        {"setinfo", impl_setinfo},
        {"setname", impl_setname},
        {"setnamecallmethod", impl_setnamecallmethod},
        {"setrawmetatable", impl_setrawmetatable},
        {"setreadonly", impl_setreadonly},
        {"setrenderproperty", impl_setrenderproperty},
        {"setstack", impl_setstack},
        {"setupvalue", impl_setupvalue},
        {"signal_new", impl_signal_new},
        {"signalobject_connect", impl_signalobject_connect},
        {"signalobject_destroy", impl_signalobject_destroy},
        {"signalobject_fire", impl_signalobject_fire},
        {"signalobject_once", impl_signalobject_once},
        {"signalobject_wait", impl_signalobject_wait},
        {"tobit", impl_tobit},
        {"tohex", impl_tohex},
        {"traceback", impl_traceback},
        {"websocketobject_close", impl_websocketobject_close},
        {"websocketobject_send", impl_websocketobject_send},
        {"writefile", impl_writefile},
        {"writefileasync", impl_writefileasync},
    };
    return table;
}

constexpr Registration kRegistrations[] = {
    {"actors", "Actor.new(?)", "actor_new"},
    {"actors", "actorenv.get_current_actor", "actorenv_get_current_actor"},
    {"actors", "actorenv.getgenv", "actorenv_getgenv"},
    {"actors", "actorenv.getrenv", "actorenv_getgenv"},
    {"actors", "actorenv.isparallel", "actorenv_isparallel"},
    {"actors", "actorenv.loadstring", "actorenv_loadstring"},
    {"actors", "ActorProxy.Execute", "actorproxy_execute"},
    {"actors", "ActorProxy.GetActors", "actorproxy_getactors"},
    {"actors", "CommChannel.Connect", "commchannel_connect"},
    {"actors", "CommChannel.Disconnect", "commchannel_disconnect"},
    {"actors", "CommChannel.Once", "commchannel_once"},
    {"actors", "CommChannel.Wait", "commchannel_wait"},
    {"actors", "create_comm_channel", "create_comm_channel"},
    {"actors", "createcommchannel", "create_comm_channel"},
    {"actors", "get_actor_env", "get_actor_env"},
    {"actors", "get_actor_running_scripts", "get_actor_running_scripts"},
    {"actors", "get_actor_scripts", "get_actor_scripts"},
    {"actors", "get_actor_states", "get_actor_states"},
    {"actors", "get_actor_threads", "get_actor_threads"},
    {"actors", "get_actors", "get_actors"},
    {"actors", "get_comm_channel", "get_comm_channel"},
    {"actors", "get_deleted_actors", "get_deleted_actors"},
    {"actors", "get_game_state", "get_game_state"},
    {"actors", "get_lua_state", "get_lua_state"},
    {"actors", "getactorenv", "get_actor_env"},
    {"actors", "getactorloadedmodules", "getactorloadedmodules"},
    {"actors", "getactorrunningscripts", "get_actor_running_scripts"},
    {"actors", "getactors", "get_actors"},
    {"actors", "getactorscripts", "get_actor_scripts"},
    {"actors", "getactorstates", "get_actor_states"},
    {"actors", "getactorthreads", "get_actor_threads"},
    {"actors", "getcommchannel", "get_comm_channel"},
    {"actors", "getdeletedactors", "get_deleted_actors"},
    {"actors", "getgamestate", "get_game_state"},
    {"actors", "getluastate", "get_lua_state"},
    {"actors", "getscripthash", "getscripthash"},
    {"actors", "is_parallel", "is_parallel"},
    {"actors", "isparallel", "is_parallel"},
    {"actors", "register_comm_channel", "register_comm_channel"},
    {"actors", "run_on_actor", "run_on_actor"},
    {"actors", "run_on_actor_sync", "run_on_actor_sync"},
    {"actors", "run_on_thread", "run_on_thread"},
    {"actors", "runonactor", "run_on_actor"},
    {"actors", "runonthread", "run_on_thread"},
    {"bit", "bit.arshift", "arshift"},
    {"bit", "bit.badd", "badd"},
    {"bit", "bit.band", "band"},
    {"bit", "bit.bdiv", "bdiv"},
    {"bit", "bit.bmul", "bmul"},
    {"bit", "bit.bnot", "bnot"},
    {"bit", "bit.bor", "bor"},
    {"bit", "bit.bsub", "bsub"},
    {"bit", "bit.bswap", "bswap"},
    {"bit", "bit.bxor", "bxor"},
    {"bit", "bit.lshift", "lshift"},
    {"bit", "bit.rol", "rol"},
    {"bit", "bit.ror", "ror"},
    {"bit", "bit.rshift", "rshift"},
    {"bit", "bit.tobit", "tobit"},
    {"bit", "bit.tohex", "tohex"},
    {"cache", "cache.getinstancesbyclass", "getinstancesbyclass"},
    {"cache", "cache.invalidate", "invalidate"},
    {"cache", "cache.iscached", "iscached"},
    {"cache", "cache.replace", "replace"},
    {"cache", "cloneref", "cloneref"},
    {"cache", "clonereference", "cloneref"},
    {"cache", "compareinstances", "compareinstances"},
    {"cache", "getinstancecache", "getinstancecache"},
    {"cache", "getinstancesbyclass", "getinstancesbyclass"},
    {"closure", "checkclosure", "checkclosure"},
    {"closure", "clonefunction", "clonefunction"},
    {"closure", "disassemble", "disassemble"},
    {"closure", "dumpbytecode", "dumpbytecode"},
    {"closure", "getfunctionbytecode", "getfunctionbytecode"},
    {"closure", "iscclosure", "iscclosure"},
    {"closure", "iscustomcclosure", "iscustomcclosure"},
    {"closure", "isexecutorclosure", "checkclosure"},
    {"closure", "isexecutorfunction", "checkclosure"},
    {"closure", "islclosure", "islclosure"},
    {"closure", "isnewcclosure", "iscustomcclosure"},
    {"closure", "isourclosure", "checkclosure"},
    {"closure", "newcclosure", "newcclosure"},
    {"closure", "newlclosure", "newlclosure"},
    {"closure", "replaceclosure", "replaceclosure"},
    {"closure", "runbytecode", "runbytecode"},
    {"console", "rconsoleclear", "rconsoleclear"},
    {"console", "rconsolecreate", "rconsolecreate"},
    {"console", "rconsoledestroy", "rconsoledestroy"},
    {"console", "rconsoleerr", "rconsoleerr"},
    {"console", "rconsolehide", "rconsolehide"},
    {"console", "rconsoleinfo", "rconsoleinfo"},
    {"console", "rconsoleinput", "rconsoleinput"},
    {"console", "rconsolename", "rconsolename"},
    {"console", "rconsoleprint", "rconsoleprint"},
    {"console", "rconsoleshow", "rconsoleshow"},
    {"console", "rconsolewarn", "rconsolewarn"},
    {"crypt", "base64.base64_decode", "base64_decode"},
    {"crypt", "base64.base64_encode", "base64_encode"},
    {"crypt", "base64.base64decode", "base64_decode"},
    {"crypt", "base64.base64encode", "base64_encode"},
    {"crypt", "base64.decode", "base64_decode"},
    {"crypt", "base64.encode", "base64_encode"},
    {"crypt", "base64_decode", "base64_decode"},
    {"crypt", "base64_encode", "base64_encode"},
    {"crypt", "base64decode", "base64_decode"},
    {"crypt", "base64encode", "base64_encode"},
    {"crypt", "crypt.base64.base64_decode", "base64_decode"},
    {"crypt", "crypt.base64.base64_encode", "base64_encode"},
    {"crypt", "crypt.base64.base64decode", "base64_decode"},
    {"crypt", "crypt.base64.base64encode", "base64_encode"},
    {"crypt", "crypt.base64.decode", "base64_decode"},
    {"crypt", "crypt.base64.encode", "base64_encode"},
    {"crypt", "crypt.decrypt", "decrypt"},
    {"crypt", "crypt.encrypt", "encrypt"},
    {"crypt", "crypt.generatebytes", "generatebytes"},
    {"crypt", "crypt.generatekey", "generatekey"},
    {"crypt", "crypt.hash", "hash"},
    {"crypt", "crypt.hmac", "hmac"},
    {"crypt", "crypt.lz4compress", "lz4compress"},
    {"crypt", "crypt.lz4decompress", "lz4decompress"},
    {"crypt", "crypt.random", "random"},
    {"crypt", "getfunctionhash", "getfunctionhash"},
    {"crypt", "lz4compress", "lz4compress"},
    {"crypt", "lz4decompress", "lz4decompress"},
    {"debug", "debug.getcallstack", "getcallstack"},
    {"debug", "debug.getconstant", "getconstant"},
    {"debug", "debug.getconstants", "getconstants"},
    {"debug", "debug.getinfo", "getinfo"},
    {"debug", "debug.getproto", "getproto"},
    {"debug", "debug.getprotos", "getprotos"},
    {"debug", "debug.getregistry", "getregistry"},
    {"debug", "debug.getstack", "getstack"},
    {"debug", "debug.getupvalue", "getupvalue"},
    {"debug", "debug.getupvalues", "getupvalues"},
    {"debug", "debug.info", "info"},
    {"debug", "debug.isvalidlevel", "isvalidlevel"},
    {"debug", "debug.setconstant", "setconstant"},
    {"debug", "debug.setinfo", "setinfo"},
    {"debug", "debug.setstack", "setstack"},
    {"debug", "debug.setupvalue", "setupvalue"},
    {"debug", "debug.traceback", "traceback"},
    {"debug", "debug.validlevel", "isvalidlevel"},
    {"debug", "filtergc", "filtergc"},
    {"debug", "getconstant", "getconstant"},
    {"debug", "getconstants", "getconstants"},
    {"debug", "getgc", "getgc"},
    {"debug", "getinfo", "getinfo"},
    {"debug", "getproto", "getproto"},
    {"debug", "getprotos", "getprotos"},
    {"debug", "getstack", "getstack"},
    {"debug", "getupvalue", "getupvalue"},
    {"debug", "getupvalues", "getupvalues"},
    {"debug", "setconstant", "setconstant"},
    {"debug", "setinfo", "setinfo"},
    {"debug", "setname", "setname"},
    {"debug", "setstack", "setstack"},
    {"debug", "setupvalue", "setupvalue"},
    {"drawing", "__getrendersteppedlist", "__getrendersteppedlist"},
    {"drawing", "cleardrawcache", "cleardrawcache"},
    {"drawing", "Drawing.clear", "cleardrawcache"},
    {"drawing", "Drawing.new", "drawing_new"},
    {"drawing", "DrawingObject.Remove", "drawingobject_remove"},
    {"drawing", "getrender_step_list", "getrender_step_list"},
    {"drawing", "getrenderproperty", "getrenderproperty"},
    {"drawing", "getrendersteppedlist", "getrender_step_list"},
    {"drawing", "isrenderobj", "isrenderobj"},
    {"drawing", "setrenderproperty", "setrenderproperty"},
    {"env", "checkcaller", "checkcaller"},
    {"env", "clear_queue_on_teleport", "clear_queue_on_teleport"},
    {"env", "clear_teleport_queue", "clear_queue_on_teleport"},
    {"env", "clearqueueonteleport", "clear_queue_on_teleport"},
    {"env", "clearteleportqueue", "clear_queue_on_teleport"},
    {"env", "comparefunction", "comparefunction"},
    {"env", "comparefunctions", "comparefunction"},
    {"env", "get_current_actor", "get_current_actor"},
    {"env", "get_fps_cap", "get_fps_cap"},
    {"env", "get_hidden_gui", "get_hidden_gui"},
    {"env", "get_hidden_ui", "get_hidden_gui"},
    {"env", "get_hwid", "get_hwid"},
    {"env", "get_process_identifier", "get_process_identifier"},
    {"env", "get_thread_identity", "get_thread_identity"},
    {"env", "getallthreads", "getallthreads"},
    {"env", "getexecutorname", "getexecutorname"},
    {"env", "getexecutorversion", "getexecutorversion"},
    {"env", "getfenv", "getfenv"},
    {"env", "getfpscap", "get_fps_cap"},
    {"env", "getgenv", "getgenv"},
    {"env", "gethui", "get_hidden_gui"},
    {"env", "gethwid", "get_hwid"},
    {"env", "getidentity", "get_thread_identity"},
    {"env", "getmetafield", "getmetafield"},
    {"env", "getrawmetatable", "getrawmetatable"},
    {"env", "getreg", "getreg"},
    {"env", "getregistry", "getreg"},
    {"env", "getrenv", "getrenv"},
    {"env", "gettenv", "gettenv"},
    {"env", "getthreadcontext", "get_thread_identity"},
    {"env", "getthreadidentity", "get_thread_identity"},
    {"env", "getthreads", "getthreads"},
    {"env", "hasmetafield", "hasmetafield"},
    {"env", "hasmetatable", "hasmetatable"},
    {"env", "identifyexecutor", "getexecutorname"},
    {"env", "is_our_thread", "is_our_thread"},
    {"env", "isexecutorthread", "is_our_thread"},
    {"env", "isourthread", "is_our_thread"},
    {"env", "isreadonly", "isreadonly"},
    {"env", "iswritable", "iswritable"},
    {"env", "iswriteable", "iswritable"},
    {"env", "loadstring", "loadstring"},
    {"env", "make_readonly", "make_readonly"},
    {"env", "make_writable", "make_writable"},
    {"env", "make_writeable", "make_writable"},
    {"env", "makereadonly", "make_readonly"},
    {"env", "makewritable", "make_writable"},
    {"env", "makewriteable", "make_writable"},
    {"env", "queue_on_teleport", "queue_on_teleport"},
    {"env", "queueonteleport", "queue_on_teleport"},
    {"env", "queueteleport", "queue_on_teleport"},
    {"env", "set_fps_cap", "set_fps_cap"},
    {"env", "set_thread_identity", "set_thread_identity"},
    {"env", "setfpscap", "set_fps_cap"},
    {"env", "setidentity", "setidentity"},
    {"env", "setrawmetatable", "setrawmetatable"},
    {"env", "setreadonly", "setreadonly"},
    {"env", "setthreadcontext", "setidentity"},
    {"env", "setthreadidentity", "setidentity"},
    {"filesystem", "appendfile", "appendfile"},
    {"filesystem", "appendfileasync", "appendfileasync"},
    {"filesystem", "delfile", "delfile"},
    {"filesystem", "delfolder", "delfolder"},
    {"filesystem", "dofile", "dofile"},
    {"filesystem", "FileItem.Append", "fileitem_append"},
    {"filesystem", "FileItem.Delete", "fileitem_delete"},
    {"filesystem", "FileItem.GetName", "fileitem_getname"},
    {"filesystem", "FileItem.IsFile", "fileitem_isfile"},
    {"filesystem", "FileItem.IsFolder", "fileitem_isfolder"},
    {"filesystem", "FileItem.Read", "fileitem_read"},
    {"filesystem", "FileItem.Write", "fileitem_write"},
    {"filesystem", "FolderItem.List", "folderitem_list"},
    {"filesystem", "FolderItem.MakeFolder", "folderitem_makefolder"},
    {"filesystem", "getcustomasset", "getcustomasset"},
    {"filesystem", "isfile", "isfile"},
    {"filesystem", "isfolder", "isfolder"},
    {"filesystem", "listfiles", "listfiles"},
    {"filesystem", "loadfile", "loadfile"},
    {"filesystem", "loadfileasync", "loadfileasync"},
    {"filesystem", "makefolder", "makefolder"},
    {"filesystem", "openfiledialog", "openfiledialog"},
    {"filesystem", "openfilesdialog", "openfilesdialog"},
    {"filesystem", "openfolderdialog", "openfolderdialog"},
    {"filesystem", "readfile", "readfile"},
    {"filesystem", "readfileasync", "readfileasync"},
    {"filesystem", "savefiledialog", "savefiledialog"},
    {"filesystem", "writefile", "writefile"},
    {"filesystem", "writefileasync", "writefileasync"},
    {"hooks", "gethook", "gethook"},
    {"hooks", "getnamecallmethod", "getnamecallmethod"},
    {"hooks", "hookfunc", "replaceclosure"},
    {"hooks", "hookfunction", "replaceclosure"},
    {"hooks", "hookmetamethod", "hookmetamethod"},
    {"hooks", "hookproto", "hookproto"},
    {"hooks", "isfunctionhooked", "isfunctionhooked"},
    {"hooks", "isprotohooked", "isprotohooked"},
    {"hooks", "restorefunc", "restorefunc"},
    {"hooks", "restorefunction", "restorefunc"},
    {"hooks", "restoreproto", "restoreproto"},
    {"hooks", "setnamecallmethod", "setnamecallmethod"},
    {"http", "http.request", "request"},
    {"http", "http_request", "request"},
    {"http", "HttpGet", "httpget"},
    {"http", "httpget", "httpget"},
    {"http", "HttpPost", "httppost"},
    {"http", "request", "request"},
    {"input", "isgameactive", "isgameactive"},
    {"input", "isrbxactive", "isrbxactive"},
    {"input", "iswindowactive", "isrbxactive"},
    {"input", "keyclick", "keyclick"},
    {"input", "keypress", "keypress"},
    {"input", "keyrelease", "keyrelease"},
    {"input", "keytap", "keyclick"},
    {"input", "mouse1click", "mouse1click"},
    {"input", "mouse1press", "mouse1press"},
    {"input", "mouse1release", "mouse1release"},
    {"input", "mouse2click", "mouse2click"},
    {"input", "mouse2press", "mouse2press"},
    {"input", "mouse2release", "mouse2release"},
    {"input", "mousemoveabs", "mousemoveabs"},
    {"input", "mousemoverel", "mousemoverel"},
    {"input", "mousescroll", "mousescroll"},
    {"instance", "dumpstring", "dumpstring"},
    {"instance", "get_instances", "get_instances"},
    {"instance", "get_modules", "get_modules"},
    {"instance", "get_nil_instances", "get_nil_instances"},
    {"instance", "get_scripts", "get_scripts"},
    {"instance", "getcallingscript", "getcallingscript"},
    {"instance", "getinstances", "get_instances"},
    {"instance", "getloadedmodules", "getloadedmodules"},
    {"instance", "getmenv", "getmenv"},
    {"instance", "getmodules", "get_modules"},
    {"instance", "getnilinstances", "get_nil_instances"},
    {"instance", "getrunningscripts", "getrunningscripts"},
    {"instance", "getscriptbytecode", "dumpstring"},
    {"instance", "getscriptclosure", "getscriptclosure"},
    {"instance", "getscriptfromthread", "getscriptfromthread"},
    {"instance", "getscriptfunction", "getscriptclosure"},
    {"instance", "getscripts", "get_scripts"},
    {"instance", "getscriptthread", "getscriptthread"},
    {"instance", "getsenv", "getmenv"},
    {"misc", "getclipboard", "getclipboard"},
    {"misc", "messagebox", "messagebox"},
    {"misc", "require", "require"},
    {"misc", "saveinstance", "saveinstance"},
    {"misc", "setclipboard", "setclipboard"},
    {"misc", "setrbxclipboard", "setclipboard"},
    {"misc", "toclipboard", "setclipboard"},
    {"reflection", "get_callback_member", "get_callback_member"},
    {"reflection", "get_callback_value", "get_callback_member"},
    {"reflection", "get_hidden_prop", "get_hidden_prop"},
    {"reflection", "get_hidden_properties", "get_hidden_properties"},
    {"reflection", "get_hidden_property", "get_hidden_prop"},
    {"reflection", "get_properties", "get_properties"},
    {"reflection", "getcallbackmember", "get_callback_member"},
    {"reflection", "getcallbackvalue", "get_callback_member"},
    {"reflection", "gethiddenprop", "get_hidden_prop"},
    {"reflection", "gethiddenproperties", "get_hidden_properties"},
    {"reflection", "gethiddenproperty", "get_hidden_prop"},
    {"reflection", "getproperties", "get_properties"},
    {"reflection", "is_scriptable", "is_scriptable"},
    {"reflection", "isscriptable", "is_scriptable"},
    {"reflection", "set_callback_member", "set_callback_member"},
    {"reflection", "set_callback_value", "set_callback_member"},
    {"reflection", "set_hidden_prop", "set_hidden_prop"},
    {"reflection", "set_hidden_property", "set_hidden_prop"},
    {"reflection", "set_scriptable", "set_scriptable"},
    {"reflection", "setcallbackmember", "set_callback_member"},
    {"reflection", "setcallbackvalue", "set_callback_member"},
    {"reflection", "sethiddenprop", "set_hidden_prop"},
    {"reflection", "sethiddenproperty", "set_hidden_prop"},
    {"reflection", "setscriptable", "set_scriptable"},
    {"regex", "Regex.Escape", "escape"},
    {"regex", "Regex.new", "regex_new"},
    {"regex", "RegexObject.Match", "regexobject_match"},
    {"regex", "RegexObject.MatchMany", "regexobject_matchmany"},
    {"regex", "RegexObject.Replace", "regexobject_replace"},
    {"signal", "can_signal_replicate", "can_signal_replicate"},
    {"signal", "cansignalreplicate", "can_signal_replicate"},
    {"signal", "Connection.Defer", "connection_defer"},
    {"signal", "Connection.Disable", "connection_disable"},
    {"signal", "Connection.Disconnect", "connection_disconnect"},
    {"signal", "Connection.Enable", "connection_enable"},
    {"signal", "Connection.Fire", "connection_fire"},
    {"signal", "fire_signal", "fire_signal"},
    {"signal", "fireclickdetector", "fireclickdetector"},
    {"signal", "fireproximityprompt", "fireproximityprompt"},
    {"signal", "firesignal", "fire_signal"},
    {"signal", "firetouchinterest", "firetouchinterest"},
    {"signal", "get_connection", "get_connection"},
    {"signal", "get_signal_arguments", "get_signal_arguments"},
    {"signal", "get_signal_arguments_info", "get_signal_arguments_info"},
    {"signal", "get_signal_cons", "get_signal_cons"},
    {"signal", "get_signal_whitelist", "get_signal_whitelist"},
    {"signal", "getconnection", "get_connection"},
    {"signal", "getconnections", "get_signal_cons"},
    {"signal", "getsignalarguments", "get_signal_arguments"},
    {"signal", "getsignalargumentsinfo", "get_signal_arguments_info"},
    {"signal", "getsignalwhitelist", "get_signal_whitelist"},
    {"signal", "replicate_signal", "replicate_signal"},
    {"signal", "replicatesignal", "replicate_signal"},
    {"signal", "Signal.new", "signal_new"},
    {"signal", "SignalObject.Connect", "signalobject_connect"},
    {"signal", "SignalObject.Destroy", "signalobject_destroy"},
    {"signal", "SignalObject.DisconnectAll", "signalobject_destroy"},
    {"signal", "SignalObject.Fire", "signalobject_fire"},
    {"signal", "SignalObject.Once", "signalobject_once"},
    {"signal", "SignalObject.Wait", "signalobject_wait"},
    {"websocket", "WebSocket.connect", "connect"},
    {"websocket", "WebSocket.Connect", "connect"},
    {"websocket", "websocket.connect", "connect"},
    {"websocket", "websocket.Connect", "connect"},
    {"websocket", "WebSocketObject.Close", "websocketobject_close"},
    {"websocket", "WebSocketObject.close", "websocketobject_close"},
    {"websocket", "WebSocketObject.Send", "websocketobject_send"},
    {"websocket", "WebSocketObject.send", "websocketobject_send"},
};

bool is_object_method(const std::string& qualified) {
    static const char* prefixes[] = {
        "SignalObject.", "Connection.", "CommChannel.", "RegexObject.",
        "DrawingObject.", "WebSocketObject.", "FileItem.", "FolderItem.",
        "ActorProxy.",
    };
    for (const char* prefix : prefixes)
        if (qualified.rfind(prefix, 0) == 0) return true;
    return false;
}

std::string object_kind(const std::string& qualified) {
    return qualified.substr(0, qualified.find('.'));
}

std::string member_name(const std::string& qualified) {
    std::string member = qualified.substr(qualified.rfind('.') + 1);
    if (member.size() > 3 && member.substr(member.size() - 3) == "(?)")
        member.resize(member.size() - 3);
    return member;
}

}

Library& library() { return g_library; }

std::span<const Registration> registrations() { return kRegistrations; }

bool push_executor_environment(State* L, std::string& error) {
    if (!g_library.installed || g_library.env_ref < 0) {
        error = "executor library is not installed";
        return false;
    }
    push_ref(L, g_library.env_ref);
    if (api().type(L, -1) != luau::kTypeTable) {
        api().settop(L, -2);
        error = "executor environment reference is not a table";
        return false;
    }
    error.clear();
    return true;
}

bool install_executor_library(State* L, luau::Runtime& runtime, HostServices host,
                              std::string& error) {
    g_library.api = &runtime.api();
    g_library.runtime = &runtime;
    g_library.host = std::move(host);
    if (!api().stack_ready()) {
        error = "bound Luau stack API is incomplete: gettop/settop/pushcclosurek/"
                "setfield/rawgeti/rawseti/ref slots must be filled by the binder";
        return false;
    }

    api().getfield(L, luau::kGlobalsIndex, "require");
    if (api().type(L, -1) == luau::kTypeFunction)
        named_refs()["roblox.require"] = registry_ref(L, -1);
    api().settop(L, -2);

    api().createtable(L, 0, 320);
    int genv = api().gettop(L);
    api().createtable(L, 0, 1);
    api().pushvalue(L, luau::kGlobalsIndex);
    set_field(L, -2, "__index");
    api().setmetatable(L, genv);

    std::map<std::string, int> tables;
    auto make_table = [&](const std::string& name) {
        api().createtable(L, 0, 16);
        int index = api().gettop(L);
        tables[name] = index;
        return index;
    };
    int bit = make_table("bit");
    int base64 = make_table("base64");
    int crypt = make_table("crypt");
    int debug = make_table("debug");
    int cache = make_table("cache");
    int drawing = make_table("Drawing");
    int http = make_table("http");
    int websocket = make_table("WebSocket");
    int regex = make_table("Regex");
    int signal = make_table("Signal");
    int actor = make_table("Actor");
    int actorenv = make_table("actorenv");

    auto table_for = [&](const std::string& qualified) -> int {
        auto dot = qualified.find('.');
        if (dot == std::string::npos) return genv;
        std::string head = qualified.substr(0, dot);
        if (head == "bit") return bit;
        if (head == "base64") return base64;
        if (head == "crypt") {
            std::string rest = qualified.substr(dot + 1);
            return rest.rfind("base64.", 0) == 0 ? base64 : crypt;
        }
        if (head == "debug") return debug;
        if (head == "cache") return cache;
        if (head == "Drawing") return drawing;
        if (head == "http") return http;
        if (head == "WebSocket" || head == "websocket") return websocket;
        if (head == "Regex") return regex;
        if (head == "Signal") return signal;
        if (head == "Actor") return actor;
        if (head == "actorenv") return actorenv;
        return genv;
    };

    int installed = 0;
    for (const Registration& reg : kRegistrations) {
        std::string qualified = reg.qualified_name;
        auto it = dispatch().find(reg.impl_key);
        luau::CFunction fn = it != dispatch().end() ? it->second : unavailable;
        if (is_object_method(qualified)) {
            object_methods()[object_kind(qualified)].emplace_back(
                member_name(qualified), fn);
            ++installed;
            continue;
        }
        int target = table_for(qualified);
        push_function(L, fn, reg.qualified_name);
        set_field(L, target, member_name(qualified).c_str());
        ++installed;
    }
    if (installed != 383) {
        error = "executor registration count drifted from inventory";
        return false;
    }

    api().pushvalue(L, base64);
    set_field(L, crypt, "base64");

    api().createtable(L, 0, 4);
    set_number_field(L, -1, "UI", 0);
    set_number_field(L, -1, "System", 1);
    set_number_field(L, -1, "Plex", 2);
    set_number_field(L, -1, "Monospace", 3);
    set_field(L, drawing, "Fonts");

    auto publish = [&](int table, const char* name) {
        api().pushvalue(L, table);
        set_field(L, genv, name);
    };
    publish(bit, "bit");
    publish(base64, "base64");
    publish(crypt, "crypt");
    publish(debug, "debug");
    publish(cache, "cache");
    publish(cache, "supQ");
    publish(cache, "supq");
    publish(drawing, "Drawing");
    publish(http, "http");
    publish(websocket, "WebSocket");
    publish(websocket, "websocket");
    publish(regex, "Regex");
    publish(signal, "Signal");
    publish(signal, "VoltSignal");
    publish(signal, "PsmSignal");
    publish(signal, "RealSignal");
    publish(signal, "supQSignal");
    publish(actor, "Actor");

    api().pushvalue(L, actorenv);
    set_field(L, luau::kRegistryIndex, "eclipse.actorenv");

    g_library.genv_ref = registry_ref(L, genv);

    api().createtable(L, 0, 0);
    int env = api().gettop(L);
    api().createtable(L, 0, 1);
    api().pushvalue(L, genv);
    set_field(L, -2, "__index");
    api().setmetatable(L, env);
    g_library.env_ref = registry_ref(L, env);

    api().settop(L, genv - 1);
    g_library.installed = true;
    error.clear();
    return true;
}

}
// decompiled by kame_v1
