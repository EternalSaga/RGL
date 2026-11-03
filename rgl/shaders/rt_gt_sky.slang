// rt_gt_sky.slang —— GT 参考路径追踪刀 6-B/C：**GT 探针**的 buffer 元素契约（可 import）。
//
// 【本文件存在 = R3 闸门 + 布局单一来源】
// `rt_gt_sky.trace.slang` 里三张 `StructuredBuffer<T>` 的元素类型 T 必须住**可 import** 的契约
// 单元：R3（`tools/check_shader_deps.py`）要求 StructuredBuffer 元素类型在反射生成契约集合内，
// 而入口单元里的类型被放行面刻意排除（导不进去 ⟹ R4 的 ArrayStride 探针结构性不可达）。
// 形态逐字照 `rtgi_probe.slang` / `rtgi_probe_grid.slang`：契约 struct 住这里 + schema 登记 +
// 两侧吃生成物（C++ 侧 = `rt_gt_sky_types_generated`）。
//
// 【为什么字段全是标量】
// 本仓全量 `-fvk-use-scalar-layout`；`float3` 的尺寸/对齐是编译器口径而不是契约声明，flag 一掉
// 布局静默漂。显式标量把 24B / 12B 写进声明本身，掉 flag 时 schema 交叉校验 [FAIL]。
//
// 【RtGtSkySample 的 contrib 含义（🔴 别把它当 radiance 再用一次归一化）】
// GT 的探针天空项用**确定性分层逆 CDF**采样（裁决 → `docs/rtgi_gt_参考路径追踪.md` §5d），
// 每枚探针共用同一张方向表。表里每条记录 = 方向 + **已加权**的辐亮度贡献
//
//     contrib = L(dir)·A_tot / (R·lum(dir))        // pdf = lum·Ω / A_tot，Ω 在 L/pdf 里抵消
//
// 其中 `A_tot = Σ_pixel lum·dΩ`、`R` = 每探针样本数、`lum` = 该像素三通道下界钳后的均值。
// raygen 在**射线 miss**（天空可见）时累加 `acc[l] += contrib·Y_l(dir)`；命中几何时该项作废
// （天空被挡）。**不许**再乘 `4π/R`：那个归一化属于均匀方向采样，而 pdf 已经折进 contrib
// ——两边都是"对的实现"，只有闭式对拍会红一个常数因子（§3 L0 末段那条口径的 IS 版）。
struct RtGtSkySample
{
    float dirX;      // @0  单位方向（与 projectRadianceSH9 / skyStratifiedSamples 同一空间）
    float dirY;      // @4
    float dirZ;      // @8
    float contribR;  // @12 已加权辐亮度（见文件头公式；GT 只累加，不再归一化）
    float contribG;  // @16
    float contribB;  // @20
};

/// 一枚探针的世界坐标（12B，**RT 原点空间**——与 TLAS/射线同一空间，债-164；落盘的 probeXyz
/// 由 C++ 边界另加回绝对空间给闭式侧）。
/// 坐标的唯一来源 = `rtgi_bake.cppm::gridProbePositions`（与烘焙同一份纯函数、同一份配置）。
struct RtGtSkyProbe
{
    float x;  // @0
    float y;  // @4
    float z;  // @8
};

/// 一条**均匀方向**（12B，单位向量）。命中面项（刀 6-C）吃 golden 序列生成的均匀方向表；
/// 它与天空采样表（`RtGtSkySample`，pdf ∝ 天空亮度）是**两个独立的源项估计量**——命中面
/// 项不能用天空的 pdf，否则"天空纯黑的方向密度为 0"会把那些方向上的面系统性漏掉。
struct RtGtDirection
{
    float x;  // @0
    float y;  // @4
    float z;  // @8
};

/// 逐像素**直接辐照度**（12B，3×float RGB）。GT 的逐像素 direct pass（`rt_gt_pixel.trace.slang`）
/// 输出元素：每像素 `E = 天空有效样本 + 命中面有效样本`（见该文件头）。与 27×float 的
/// `RtgiProbeGridCell` 刻意不同：这是**像素域**的一次性 GT，不经 SH9。
/// 🔴 本类型 = **落盘文件**的 payload 布局（`rt_gt_pixel_direct.bin` 3 float/像素，工具/A-B
/// 已消费，不许改）；GPU 侧 out buffer 用的是下面 16B 的 `RtGtPixelDirectRgba`，读回边界收窄。
struct RtGtPixelDirect
{
    float r;  // @0
    float g;  // @4
    float b;  // @8
};

/// 逐像素直接辐照度的 **GPU out buffer 元素**（16B，4×标量 float；第 4 分量恒 0）。
/// 与 12B 的 `RtGtPixelDirect`（落盘格式）刻意分开：屏幕空间纹理是 RGBA32F（16B/纹素块），
/// `vkCmdCopyBufferToImage` 要求 buffer 行按块大小紧排——12B 记录**结构上拷不进** RGBA32F，
/// 所以 GPU 侧按 16B 写、`Resources::copyToDirectGtImage` 直拷，落盘前才在 CPU 侧收窄回
/// 3 float（`rt_gt_pixel_math::narrowGtPixelDirect`）。两份布局都由本契约单元 + schema 反射
/// 生成物两侧同源钉死（掉 scalar layout 时 schema 交叉校验 [FAIL]）。
struct RtGtPixelDirectRgba
{
    float r;  // @0
    float g;  // @4
    float b;  // @8
    float a;  // @12 恒 0（RGBA32F 块大小填充，不参与任何光照）
};

/// 同探针**直接辐照度**的一对读数（24B，6×标量 float）。GT 的同探针 direct pass
/// （`rt_gt_probe_direct.trace.slang`）输出元素：每 (probe, normal) 对同时落**天空分量**与
/// **命中面分量**（总 E = 两者相加，消费方现算）——分量都留，工具才能把「天空子场的 SH9
/// 截断」与「总传输的 SH9 截断」分开读（proc 段同探针臂 `gi_gt_truncation.cpp` 同一条口径）。
/// 与 `RtGtPixelDirect`（3 float 只留总 E）刻意不同：像素域那份要配 readback 逐像素对齐，
/// 6 float 会把那份的 12B 记录撑大；探针域没有这个约束。
struct RtGtProbeDirect
{
    float skyR;     // @0  天空项 E_sky.r（miss 样本 contrib·max(0,N·d) 累加）
    float skyG;     // @4
    float skyB;     // @8
    float bounceR;  // @12 命中面项 E_bounce.r（hit 样本 (4π/R)·ρ·max(0,N·d) 累加）
    float bounceG;  // @16
    float bounceB;  // @20
};