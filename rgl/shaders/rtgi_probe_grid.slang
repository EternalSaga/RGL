// rtgi_probe_grid.slang —— RTGI 批 2 刀 5：世界空间 SH9 辐照度探针网格的**元素契约**（可 import）。
//
// 【形态】逐字照 `rtgi_probe.slang` / `cull_tables.slang` 的先例：契约 struct 住可 import 的
// `.slang` + schema 登记 + 两侧吃反射生成物（R3 闸门要求 `StructuredBuffer<T>` 的元素类型在
// 反射契约集合内，入口单元里的类型被放行面刻意排除——完整理由 → rtgi_probe.slang 文件头）。
// 字段全标量、零 padding：`float3`/`float4` 的尺寸对齐是编译器口径而不是契约声明，
// scalar layout flag 一掉就静默漂（同先例文件的【为什么字段全是标量】段）。
//
// 【RtgiProbeGridCell 的 36-float 布局 = 落盘 .bin 的记录布局（两侧共同契约，逐字）】
// 每探针一条 cell：`c0r c0g c0b, c1r c1g c1b, …, c8r c8g c8b`（9 个系数 × rgb，系数主序）。
// 系数含义 = **radiance 投影** `c_l(p) = ∫_Ω L(ω)·Y_l(ω) dω`，`Y` = `sh9.slang` 的那一组基
// （决定 A：与 `scene.slang::irradianceSH` / `env_sh.cppm::shBasis` 同一约定；消费端做余弦卷积
// `E(N) = π·Y0·c0 + (2π/3)·Σ_l1 + (π/4)·Σ_l2`）。🔴 本刀**零消费者**——网格只烘不接。
// 落盘 = 本结构逐字节 dump（探针顺序 = rtgi_bake 接口的格点序；工具侧按 36×float32 读，
// 记录尺寸由反射生成物 static_assert + 文件长度互推，不写死）。
//
// 【3D 纹理的平面映射（决定 E 的存储侧）】运行时另存 9 枚 RGBA32F 3D 纹理（每系数一枚，
// texel.rgb = c_l.rgb、texel.a = 0）——纹理是消费侧容器，**cell 布局才是落盘契约**；
// GPU 侧先写 cell buffer、CPU 读回后按平面主序拷进纹理（映射表 = 本文件头，纹理 a 通道恒 0
// 是"未接消费者"的构造性证据）。
struct RtgiProbeGridCell
{
    float c0r;  // @0    DC 项（l=0，Y = 0.282095）
    float c0g;  // @4
    float c0b;  // @8
    float c1r;  // @12   l=1 三分量：Y = 0.48860251·{y,z,x}（🔴 y,z,x 序，不是 x,y,z）
    float c1g;  // @16
    float c1b;  // @20
    float c2r;  // @24
    float c2g;  // @28
    float c2b;  // @32
    float c3r;  // @36
    float c3g;  // @40
    float c3b;  // @44
    float c4r;  // @48   l=2 五项（c4..c8）：基见 sh9.slang::sh9Basis 的 l=4..8 分支
    float c4g;  // @52   （1.09254843·{xy,yz,xz} + 0.31539157·(3z²−1) + 0.54627422·(x²−y²)，此处不重抄）
    float c4b;  // @56
    float c5r;  // @60
    float c5g;  // @64
    float c5b;  // @68
    float c6r;  // @72
    float c6g;  // @76
    float c6b;  // @80
    float c7r;  // @84
    float c7g;  // @88
    float c7b;  // @92
    float c8r;  // @96
    float c8g;  // @100
    float c8b;  // @104
};                  // 108B = 27×float，4B 对齐零 padding

// 【RtgiProbeGridColor】instanceIndex（= objectSlot，决定 A 的稠密排布）→ 命中辐照度。
// 决定 C：命中亮度 = 被命中预设的 baseColor（每枚预设是常数发射面）——颜色由装配层从
// registry 的 MaterialRef → AssetTable::MaterialAsset::baseColor（**线性域**，glTF 契约）取，
// 与闭式侧读的 `rgl/data/procedural_presets.lua` 同一来源（引擎读 build 副本、工具读同一份
// 的源树本体，两份由 copy_if_different 同步——刀 4b-0 的既有口径）。pad 显式写 0：
// 未初始化字节进 dump = 判据读数的噪声底不可复现。
struct RtgiProbeGridColor
{
    float r;     // @0
    float g;     // @4
    float b;     // @8
    float pad;   // @12 恒 0
};               // 16B

// 【三条"标量记录也要进 schema"的契约（R4 stride-check 的口径，2026-10-28 实测撞线后写明）】
// `StructuredBuffer<uint>` / `<float4>` 这类标量/向量元素：R3 放行（无 C++ 对偶可漂），但
// R4（check_spirv_stride.py）**逐处使用**要求元素类型在契约集合内，且 R7 禁新
// ByteAddressBuffer ⟹ 本项目的合法形态只有"进 schema"。三条各 4/16B，字段含义：
//
//  · RtgiProbeGridHitRec：逐射线命中事实（0 = miss，k+1 = instanceIndex k；+1 编码让
//    "打了 0 号实例"与 miss 可分）。落盘 = rtgi_grid_hits.bin 的记录本体（两侧共同契约）。
//  · RtgiProbeGridCounter：命中计数（uint[2]：低档 R / 高档 4R 各一格；整数原子和与
//    次序无关 ⟹ 确定性不破）。
//  · RtgiProbeGridPlaneTexel：纹理平面暂存的一 texel（= 一个系数的 rgb + 恒 0 的 a；
//    平面主序映射见本文件头）。a 恒 0 = "未接消费者"的构造性证据。
struct RtgiProbeGridHitRec
{
    uint instPlusOne;  // @0
};                     // 4B

struct RtgiProbeGridCounter
{
    uint hits;  // @0
};              // 4B

struct RtgiProbeGridPlaneTexel
{
    float r;  // @0
    float g;  // @4
    float b;  // @8
    float a;  // @12 恒 0
};            // 16B
