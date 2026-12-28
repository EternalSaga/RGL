// half_bits.cpp —— `half_bits.h` 的实现（IEEE binary16 位模式 → float）。
// 本文件逐字搬自原 `raw_view.cpp` 的那一份（位模式重建那支，不是 `ldexp` 算术那支）：
// 搬移无损性 = 全 65536 位模式对拍（`selftest_region_geom.cpp`）逐位不变。
// 口径与「为什么这是一条缝」→ `half_bits.h` 头注；本文件只写「怎么算」。
#include "half_bits.h"

#include <bit>
#include <cstdint>

namespace Knodax::imgqa {

float halfBitsToFloat(uint16_t bits)
{
    const uint32_t sign = static_cast<uint32_t>(bits & 0x8000u) << 16;
    const uint32_t exp = (bits >> 10u) & 0x1Fu;
    const uint32_t man = bits & 0x3FFu;
    uint32_t out = 0;
    if (exp == 0u) {
        if (man == 0u)
            out = sign;  // ±0
        else {
            // 次正规 half = 2^-14 · (man/1024) = man · 2^-24。写成一整条除法（不是先 2^-14 再
            // ÷1024）：两个常数都是 2 的幂，两种写法逐位相同，但只有一条式子好对闭式锚
            // （`0x0001 → 2^-24`、`0x03FF → 1023·2^-24`）。
            // 🔴 第一版把常数写成 2^-14（漏掉 ÷1024），于是全部 2046 个次正规位模式被放大 1024
            // 倍——闭式锚与 OpenCV `convertFp16` 的全量对拍同时抓住它（见 selftest 的变异红线）。
            const float value = static_cast<float>(man) * (1.0f / 16777216.0f);
            out = sign | (std::bit_cast<uint32_t>(value) & 0x7FFFFFFFu);
        }
    } else if (exp == 31u) {
        out = sign | 0x7F800000u | (man << 13u);  // ±Inf（man==0）/ NaN（man!=0，保留尾数位）
    } else {
        out = sign | ((exp + 112u) << 23u) | (man << 13u);
    }
    return std::bit_cast<float>(out);
}

}  // namespace Knodax::imgqa
