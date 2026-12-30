// oracle_format.h —— FSR oracle 夹具的**落盘格式工具箱**（dev-only，纯 stdlib）。
//
// `KDXRAW01` 容器就是 `kdx/base/raw_image.cppm` 的 64 字节头契约（本夹具不链 kdx，
// 所以在这里实现同格式容器；字段布局逐字节对照该模块文件头注释）：
//   0  char[8] magic = "KDXRAW01"   8  u32 width   12 u32 height   16 u32 bpp
//   20 u32 formatTagLen (<24)       24 char[24] formatTag (NUL 结尾)
//   48 u64 payloadBytes             56 u64 reserved=0      64 payload（行紧凑 top-down）
// 为什么不在 third_party/fsr 里链 kdx：vendor 夹具是独立目标，不依赖 kdx modules 构建；
// 但格式必须与 imgqa 解析器（import raw_image）同一份契约，所以两边都只认这一张头。
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace fsroracle {

inline constexpr uint32_t kRawHeaderBytes = 64;

struct RawDiskHeader {
    char magic[8];
    uint32_t width;
    uint32_t height;
    uint32_t bytesPerPixel;
    uint32_t formatTagLen;
    char formatTag[24];
    uint64_t payloadBytes;
    uint64_t reserved;
};
static_assert(sizeof(RawDiskHeader) == kRawHeaderBytes, "KDXRAW01 头必须恰好 64 字节");

/// 编码容器（与 kdx/base/raw_image.cppm::encodeRawImage 同布局；未知 tag 由调用方保证支持）。
inline std::vector<uint8_t> encodeRawImage(uint32_t width, uint32_t height, const char* formatTag,
    uint32_t bpp, const uint8_t* payload)
{
    const size_t n = static_cast<size_t>(width) * height * bpp;
    std::vector<uint8_t> out(kRawHeaderBytes + n);
    RawDiskHeader h{};
    std::memcpy(h.magic, "KDXRAW01", 8);
    h.width = width;
    h.height = height;
    h.bytesPerPixel = bpp;
    const size_t tagLen = std::strlen(formatTag);
    h.formatTagLen = static_cast<uint32_t>(tagLen < 24 ? tagLen : 23);
    std::memcpy(h.formatTag, formatTag, h.formatTagLen);
    h.payloadBytes = n;
    std::memcpy(out.data(), &h, sizeof(h));
    if (n > 0)
        std::memcpy(out.data() + kRawHeaderBytes, payload, n);
    return out;
}

inline bool writeBytes(const std::string& path, const void* data, size_t size)
{
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t wrote = size ? std::fwrite(data, 1, size, f) : 0;
    std::fclose(f);
    return wrote == size;
}

inline bool writeText(const std::string& path, const std::string& text)
{
    return writeBytes(path, text.data(), text.size());
}

// ── SHA-256（stdlib-only；manifest 记录每个产物的 SHA 与输入 SHA）────────────────────
struct Sha256 {
    uint32_t h[8];
    uint64_t len = 0;
    uint8_t buf[64] = {};
    size_t fill = 0;

    Sha256()
    {
        static const uint32_t iv[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
        std::memcpy(h, iv, sizeof(h));
    }

    static uint32_t rotr(uint32_t v, int b) { return (v >> b) | (v << (32 - b)); }

    void block(const uint8_t* p)
    {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
            0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
            0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
            0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
            0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
            0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16)
                | (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const uint8_t* p, size_t n)
    {
        len += n;
        while (n) {
            const size_t take = n < 64 - fill ? n : 64 - fill;
            std::memcpy(buf + fill, p, take);
            fill += take; p += take; n -= take;
            if (fill == 64) { block(buf); fill = 0; }
        }
    }

    std::string hex()
    {
        const uint64_t bits = len * 8;
        const uint8_t pad = 0x80;
        update(&pad, 1);
        const uint8_t zero = 0;
        while (fill != 56) update(&zero, 1);
        uint8_t lb[8];
        for (int i = 0; i < 8; ++i) lb[i] = uint8_t(bits >> (56 - 8 * i));
        update(lb, 8);
        char out[65] = {};
        for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return out;
    }
};

inline std::string sha256Hex(const uint8_t* data, size_t size)
{
    Sha256 s;
    if (size) s.update(data, size);
    return s.hex();
}

inline std::string sha256Hex(const std::vector<uint8_t>& v)
{
    return sha256Hex(v.data(), v.size());
}

// ── 标量位模式 / half 编码 / JSON 小工具 ─────────────────────────────────────────────
inline std::string hex32(uint32_t bits)
{
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08x", bits);
    return b;
}

inline uint32_t floatBits(float f)
{
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

inline std::string floatBitsHex(float f) { return hex32(floatBits(f)); }

/// IEEE float32 → binary16 位模式（就近偶数；只服务确定性合成输入，不用半精度库）。
inline uint16_t floatToHalf(float f)
{
    uint32_t x = floatBits(f);
    const uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = int32_t((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t man = x & 0x7FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        man |= 0x800000u;
        const int shift = 14 - exp;
        uint32_t m = man >> shift;
        if ((man >> (shift - 1)) & 1u) ++m;
        return static_cast<uint16_t>(sign | m);
    }
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    uint32_t m = man >> 13;
    if (man & 0x1000u) ++m;
    if (m == 0x400u) { m = 0; ++exp; }
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    return static_cast<uint16_t>(sign | (uint32_t(exp) << 10) | m);
}

inline std::string jsonEscape(const std::string& s)
{
    std::string out;
    for (const char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += c; break;
        }
    }
    return out;
}

inline std::string jsonStr(const std::string& s) { return "\"" + jsonEscape(s) + "\""; }

/// wchar_t*（vendor 资源名/管道名是 ASCII）→ std::string，逐字节取低 8 位。
inline std::string wideToAscii(const wchar_t* w)
{
    std::string s;
    if (!w) return s;
    for (size_t i = 0; i < 128 && w[i]; ++i)
        s.push_back(static_cast<char>(w[i] & 0x7f));
    return s;
}

/// 富格式化一行数字（避免 std::ostringstream 在每个调用点重复 locale 依赖）。
inline std::string numFmt(double v)
{
    char b[64];
    std::snprintf(b, sizeof(b), "%.9g", v);
    return b;
}

}  // namespace fsroracle
