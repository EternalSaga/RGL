#ifndef KDX_IMGQA_GRID_SAMPLE_H
#define KDX_IMGQA_GRID_SAMPLE_H
// grid_sample.h —— 探针网格上的**中性采样骨架**（三线性寻址 + octahedral 编解码 + 网格收窄）。
//
// ## 为什么单独一层（这里就是那条缝）
// `ao-gt`（逐像素 SSAO vs GT 天空可见度）与 `gi-gt`（逐像素辐照度域 L1 vs GT 总传输）都要把
// 像素世界位置映射到同一张 `RtgiGridParams` 网格的 8 个角点，并对 G-buffer 法线做 octahedral
// 解码。这两件事是**纯函数**（不碰引擎、不碰磁盘、不碰 RPC）。它们此前住在
// `ao_gt_metric.cpp` 的匿名/公开面里，名字带 AoGt 但语义完全通用；第二台仪器再复制一份，就是
// 两份会各自漂的网格寻址，而漂了之后两台仪器的「逐像素」读数看着可比、其实地址不同
// （AGENTS 哲学第 1 条：单一来源不承重，访问路径必须消费那个来源）。
//
// ## 守恒契约（`ao-gt` 迁移前后逐字不变）
//  · 三线性权重顺序 = dx 快、dz 慢的二进制序；越界 clamp 到边界节点（不环绕、不外推）。
//  · oct 解码的 z<0 折叠乘子是 `(1−|n.yx|)·signNotZero(n.xy)`，**不是** `−signNotZero`。
//  · int16 版本先除以 32767（不是 32768）再走浮点核；1/32767 的量化另由 readback J2 钉住。
//
// 本层**不 import 引擎**：输入只有配置事实 `RtgiGridParams` 与像素/法线，输出只有下标、权重与
// 单位向量。`imgqa selftest` 用合成网格直打（`selftest_ao_gt.cpp` 的三线性四条仍钉这一份实现）。

#include "rtgi_hits.h"  // RtgiGridParams（网格参数的唯一来源）

#include <cstdint>

namespace Knodax::imgqa {

/// 探针网格（从 `RtgiGridParams` 收窄；AABB 是**绝对层**，与落盘的 probes.bin 同源）。
struct ProbeGrid {
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
    uint32_t res[3] = {0, 0, 0};
};

/// 从配置事实收窄网格；`grid.present == false` / 任一维 res < 2 / AABB 退化 = 抛。
[[nodiscard]] ProbeGrid probeGridFrom(const RtgiGridParams& params);

/// 探针总数 = resX·resY·resZ（溢出用 64 位算，再收窄）。
[[nodiscard]] uint32_t probeCount(const ProbeGrid& grid);

/// rg16_snorm 的 int16 → octahedral 解码（`scene.slang::octDecode` 的同式独立实现）。
/// @param out 单位法线（归一化后写回）
void octDecode(int16_t x, int16_t y, double out[3]);

/// octahedral 解码的**浮点核**（int16 版本先收窄到 [-1,1] 再走它）。单独暴露是给 selftest
/// 做「编码→解码」的闭式互逆——走 int16 会混入 1/32767 量化，1e-6 的判据就不可证。
void octDecodeD(const double e[2], double out[3]);

/// octahedral 编码（`deferred_geometry.frag.slang::octEncode` 的同式独立实现；selftest 用它
/// 做「编码→解码」闭式互逆，不启引擎）。
void octEncode(const double n[3], double out[2]);

/// 三线性采样骨架：8 个角点下标 + 权重（顺序 = dx 快、dz 慢的二进制序）。
struct TrilinearWeights {
    uint32_t idx[8][3] = {};
    double w[8] = {};
};

/// 像素绝对位置 → 8 角点下标/权重。t = clamp((P−aabbMin)/(aabbMax−aabbMin), 0, 1)；
/// g = clamp(t·res − 0.5, 0, res−1)；i0 = min(floor(g), res−2)；frac = g − i0；
/// 角点 = clamp(i0 + {0,1}, 0, res−1)。探针在格单元中心，越界按 clamp 落到边界节点。
[[nodiscard]] TrilinearWeights trilinearAt(const double p[3], const ProbeGrid& grid);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GRID_SAMPLE_H
