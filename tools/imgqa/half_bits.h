#pragma once
// half_bits.h —— IEEE binary16 位模式 → float 的**全仓唯一实现**（实现 = `half_bits.cpp`）。
// 纯 `<cstdint>` + `<bit>`：不碰 OpenCV、不碰磁盘、不碰引擎，所以「不碰 OpenCV」的纯判据层
// （`rawdiff_metric.cpp`）也能吃它。
//
// ## 这条缝在哪（判据 = 输入输出类型 + 改动原因，不是「哪个文件有空位」）
//
// 同一个解码此前有**两份**：`raw_view.cpp`（位模式重建，NaN 保留尾数位）与
// `rawdiff_metric.cpp::rawdiffHalfBitsToFloat`（`ldexp` 算术，NaN 塌成 quiet_NaN）。穷举
// 65536 个位模式实测：非 NaN 的分歧 0 处，只有 2044 个 NaN 位模式给出不同的 NaN payload
// （两边都还是 NaN，`std::isfinite` 那条判据不受影响）。两份的**改动原因同一族**（half 的
// 位到底怎么解），读到的数除了 NaN payload 之外逐位相同 ⟹ 没有理由继续当两份真相养。
//
// ⚠ 为什么不叫 rawdiff 直接 `#include "raw_view.h"`：`raw_view.h` 吃 `ReadbackLayer`
//   （include `readback.h` → OpenCV），而 rawdiff 那层刻意与 OpenCV 解耦（头注写明「不碰引擎、
//   不碰磁盘、不碰 OpenCV」）。把解码器抽到比两边都低的这一层，才能共用而不把 OpenCV 拖进纯判据层。
//
// ## 三条承重口径（改这里 = 同时改两台量具；口径原文仍在 `raw_view.h` 文件头第 1 条）
//
//   1. **工具侧独立实现**：与 `capture_sink_pixel.cppm::convRgba16Half` 的编码侧、与
//      `struct.unpack('<e')` 的 Python 侧**同式不同源**。判据 = `selftest_region_geom.cpp`
//      里与 OpenCV `convertFp16` 的全 65536 位模式逐位对拍 + 六枚闭式锚。
//   2. **NaN 保留尾数位**（`exp == 31 && man != 0`）：抹成 quiet_NaN 会让「NaN 的尾数非零」
//      那条锚失效——与 OpenCV 的对拍拍不到它（两边都当 NaN），所以刻意分成两条断言。
//   3. **次正规按 `man · 2^-24` 精确还原**（`0x0001` / `0x03FF` 各有闭式锚）：吞成 0 会让
//      「这一片本来就没有反弹」与「反弹小到量不出来」在表里长得一样。
#include <cstdint>

namespace Knodax::imgqa {

/// IEEE binary16 → float。位模式 = 符号 1 | 指数 5（偏置 15）| 尾数 10；
/// `exp == 31` 是 Inf/NaN；`exp == 0` 走次正规。口径见文件头三条承重口径。
[[nodiscard]] float halfBitsToFloat(uint16_t bits);

}  // namespace Knodax::imgqa
