//
// sha256.cpp —— FIPS 180-4 SHA-256（用途与"这份实现怎么被证明没算错"→ `sha256.h` 头注）。
//
// 常数表出处（不是手抄，见下）：H0 = 前 8 枚素数**平方根**的小数部分前 32 位，
// K = 前 64 枚素数**立方根**的小数部分前 32 位。生成方式 = Python `decimal`（60 位精度）
// 离线算出后逐条贴进来，核对锚三枚：H0[0] = 0x6a09e667、K[0] = 0x428a2f98、
// K[63] = 0xc67178f2（与公开标准的表逐位相同）。为什么不直接把标准里那张表抄过来：
// 抄表的错法是**抄错一位而摘要仍然算得出来**，而按定义生成 + 已知答案自检这两条一起，
// 坏在"表"与坏在"实现"都会被 `sha256SelfTest()` 抓到。
//
#include "sha256.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

constexpr uint32_t kK[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr uint32_t kH0[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

constexpr uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

/// 已知答案表（FIPS 180-4 的样例 + 空串）。**消息与摘要成对**写：只写摘要的话，
/// "实现错了"与"期望抄错了"两种情况都会红，而红了之后无法判断该修哪一边。
struct Kat {
    const char* msg;
    const char* digest;
};
constexpr Kat kKats[] = {
    { "", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
    { "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
};

}  // namespace

Sha256::Sha256()
{
    // H 初值 = 前 8 枚素数平方根的小数部分前 32 位。**构造非平凡**（漏了它 = m_h 是不确定值，
    // 摘要"每次都能算出来但每次都不一样"）⟹ 它由 `sha256SelfTest()` 的两条已知答案钉住。
    std::copy(std::begin(kH0), std::end(kH0), m_h.begin());
}

void Sha256::compress(const uint8_t* block)
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        const uint8_t* p = block + 4 * i;
        w[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16)
            | (static_cast<uint32_t>(p[2]) << 8) | p[3];
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3];
    uint32_t e = m_h[4], f = m_h[5], g = m_h[6], h = m_h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + s1 + ch + kK[i] + w[i];
        const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    m_h[0] += a;
    m_h[1] += b;
    m_h[2] += c;
    m_h[3] += d;
    m_h[4] += e;
    m_h[5] += f;
    m_h[6] += g;
    m_h[7] += h;
}

void Sha256::update(const uint8_t* data, size_t len)
{
    m_len += len;
    while (len > 0) {
        const size_t take = std::min(len, 64 - m_bufLen);
        std::memcpy(m_buf.data() + m_bufLen, data, take);
        m_bufLen += take;
        data += take;
        len -= take;
        if (m_bufLen == 64) {
            compress(m_buf.data());
            m_bufLen = 0;
        }
    }
}

std::array<uint8_t, 32> Sha256::finish()
{
    // 总长度必须在**加填充之前**取（`update` 会把 m_len 一起推进去，之后取到的是填充后的长度）。
    const uint64_t bits = m_len * 8ull;
    const uint8_t kPad = 0x80;
    update(&kPad, 1);
    const uint8_t kZero = 0x00;
    while (m_bufLen != 56)
        update(&kZero, 1);
    uint8_t lenblk[8];
    for (int i = 0; i < 8; ++i)
        lenblk[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    update(lenblk, 8);
    std::array<uint8_t, 32> out{};
    for (size_t i = 0; i < 8; ++i) {
        out[4 * i] = static_cast<uint8_t>(m_h[i] >> 24);
        out[4 * i + 1] = static_cast<uint8_t>(m_h[i] >> 16);
        out[4 * i + 2] = static_cast<uint8_t>(m_h[i] >> 8);
        out[4 * i + 3] = static_cast<uint8_t>(m_h[i]);
    }
    return out;
}

namespace {

/// 32 字节摘要 → 64 位小写十六进制（`sha256Hex` 与 `sha256HexFile` 共用，两处各写一遍
/// 格式化的话，一处的 `%02X` 会让两份指纹不可比）。
[[nodiscard]] std::string toHex(const std::array<uint8_t, 32>& d)
{
    std::string out;
    out.reserve(64);
    for (const uint8_t byte : d) {
        char buf[3];
        std::snprintf(buf, sizeof buf, "%02x", byte);
        out += buf;
    }
    return out;
}

}  // namespace

std::string sha256Hex(const std::string& text)
{
    Sha256 h;
    h.update(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    return toHex(h.finish());
}

std::string sha256HexFile(const std::string& path, int64_t& bytesOut)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到要算指纹的文件（资产指纹不许缺）: " + path);
    Sha256 h;
    std::array<uint8_t, 1u << 20> block{};
    int64_t bytes = 0;
    for (;;) {
        in.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(block.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0)
            break;
        h.update(block.data(), static_cast<size_t>(got));
        bytes += got;
    }
    // `bad()` = 读途中出错（磁盘错 / 短读到不了 EOF 的另一种）。此时摘要对应的是**半份**文件，
    // 拿它进产物比没有指纹更坏：它看起来能对上，而只对得上那半份。
    if (in.bad())
        throw std::runtime_error("读文件中途失败，指纹不可信: " + path);
    bytesOut = bytes;
    return toHex(h.finish());
}

bool sha256SelfTest()
{
    for (const auto& kat : kKats)
        if (sha256Hex(kat.msg) != kat.digest)
            return false;
    return true;
}

}  // namespace Knodax::imgqa
