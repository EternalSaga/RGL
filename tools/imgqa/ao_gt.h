#ifndef RGL_IMGQA_AO_GT_H
#define RGL_IMGQA_AO_GT_H
// ao_gt.h —— `imgqa ao-gt`（逐像素 SSAO AO vs GT 天空可见度，report-only）的跨 TU 面。
//
// ## 这台仪器判什么
//
// `POST /readback` 同帧取 `ao`（r8_unorm）/ `gbuffer_position`（rgba32_sfloat，**渲染相对
// 空间**）/ `gbuffer_normal`（rg16_snorm oct）；同一进程启动期 GT（`rtgi.reference = true`
// 且 `rtgi.enabled = true`）把 `rt_gt_sky_cells.bin` / `rt_gt_sky_cells_unocc.bin` /
// `rt_gt_sky_probes.bin` 落到引擎 CWD。对每个像素：位置加回 `manifest.renderOrigin` 得绝对
// 坐标 → 在探针网格上三线性取 8 枚探针；每枚探针按**该像素法线**算
// `E_occ(N) / E_unocc(N)`（逐 RGB 通道比值后取均值、clamp [0,1]）→ 插值成像素 GT AO。
// 比较对象 = `ao` 附件字节 / 255 的 SSAO AO。
//
// ## 为什么是 report-only（本文件最重要的那句）
//
// SSAO 的 0.5 m 近场与 GT 的**全天空可见度**量的不是同一个物理量。冻结配置**故意**沿用
// proc_scene 的 GI 网格（探针在场景上方），于是"差异大"首先是**定义差**，不是 bug。本仪器
// 先只报分布（分位数 / 相关 / 分桶 / 全局增益残差），**不设画质阈值**——分布本身就是交付。
//
// 🔴 **本读数量的是 SSAO 的 AO 场本身，不是它在交付图里的贡献**：冻结配置必须
// `rtgi.enabled=true`（GT 天空/命中面被主门嵌套），而该路径下 `light.frag` 把 IBL 漫反射
// 整项移除（`diffuseWeight = 0`）、GI 项按设计不乘 SSAO ⟹ SSAO **不生效**（GT 文档 §3.2/
// §3.3；A/B 实测 `ao.strength` 0 vs 0.5 出厂图逐位相同）。要量交付路径的环境光，用
// `imgqa gi-gt`（GI vs GT），不是本仪器。
//
// ## 分层的缝（照 readback 的拆法）
//
//   · `ao_gt_metric.cpp` = **纯判据层**：oct 解码、三线性权重、逐探针 AO 比值、逐像素
//     比较、分布统计、覆盖守卫、J1/J2 的纯函数本体。不碰引擎 / OpenCV / 磁盘，
//     `imgqa selftest` 用合成字段直接打。
//   · `ao_gt.cpp` = **仪器层**：冻结配置自检 + 起跑前删除陈旧产物 + Engine 会话 +
//     `/readback` + 读 GT bins + 调 metric + 打印 + 台账。
//
// ## 判据（阈值理由 → tools/imgqa/data/judgments.lua）
//
//   J1 `ao-gt-inputs`      —— GT 三件在场且尺寸互推；探针格点与配置 AABB/res 一致（1e-5）；
//                             readback 三容器自洽（复用 readback 的 `checkReadbackContainer`）；
//                             manifest 的 renderOrigin 与 `/state` 相机/尺寸无矛盾。
//   J2 `ao-gt-both-alive`  —— 阳性锚点：SSAO AO **既有开也有遮挡**（max ≥ 192、min ≤ 64），
//                             GT AO 有变化（p95 − p5 ≥ 0.1），可比像素 ≥ 90%。
//                             **J2 红时下面的分布不许被读成"SSAO 精度"**。
//
// **无 flag 是设计**：配置目录、输出目录、阈值都是量具的组成部分，能调 = 能调绿。
#include "grid_sample.h"  // ProbeGrid / probeGridFrom / octDecode / trilinearAt（中性采样层）
#include "imgqa.h"
#include "readback.h"
#include "rtgi_hits.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

// ── 量具常数（改动 = 改判据；阈值理由 = tools/imgqa/data/judgments.lua）────────────────
/// 冻结配置目录（qa/configs/readback 的副本；与它的差异 = runtime.lua 的 RTGI 两枚门）。
inline constexpr const char* kAoGtConfigDir = "qa/configs/ao_gt";
/// 仪器输出根（相对引擎 CWD = build/rgl）。每次起跑前整棵删除。
inline constexpr const char* kAoGtOutRoot = "ao_gt";
/// `/readback` 的输出子目录（在 kAoGtOutRoot 下）。
inline constexpr const char* kAoGtReadbackDir = "ao_gt/readback";

/// GT 三件产物（文件名唯一出处 = rgl/rt_gt_dump.cppm::dumpGtSkyOutputs）。
inline constexpr const char* kAoGtCellsName = "rt_gt_sky_cells.bin";
inline constexpr const char* kAoGtUnoccName = "rt_gt_sky_cells_unocc.bin";
inline constexpr const char* kAoGtProbesName = "rt_gt_sky_probes.bin";

/// `RtgiProbeGridCell` 的独立闭式：27 个 float（9 系数 × RGB），与探针网格同布局。
inline constexpr uint32_t kAoGtCellFloats = 27;
inline constexpr uint32_t kAoGtCellBytes = kAoGtCellFloats * 4u;
inline constexpr uint32_t kAoGtProbeBytes = 3u * 4u;

/// 覆盖守卫：无遮挡辐照度的 RGB 均值 ≤ 它 ⟹ 比值无意义（法线朝下 / 天空极暗）。
inline constexpr double kAoGtUnoccMeanFloor = 1e-6;
/// 探针格点对账容差（米）：公式漂了是米级差，1e-5 只盖 float32 收窄。
/// @parallel_group imgqa_ao_gi_instruments —— 与 `gi_gt.h` 的 `kGiGtLatticeTol` 刻意平行：同一物理约定
/// 的两份副本，两台仪器不互相 import（各自的格点公式也各自独立）。
inline constexpr double kAoGtLatticeTol = 1e-5;

/// J2：SSAO AO 最大原始字节必须 ≥ 它（开放区 = 1.0 → 255；留 63 档余量）。
inline constexpr int kAoGtAoMaxFloor = 192;
/// J2：SSAO AO 最小原始字节必须 ≤ 它（接触区 < 0.5 的宽版本）。
inline constexpr int kAoGtAoMinCeiling = 64;
/// J2：GT AO 的 p95 − p5 下限（GT 场必须有变化，否则"比较"退化成常数）。
inline constexpr double kAoGtGtSpreadFloor = 0.1;
/// J2：可比像素占全图的比例下限。
inline constexpr double kAoGtComparableFloor = 0.90;

/// 报告分桶阈值（按 SSAO AO 小于它分桶；**只是报告口径，不是判据**）。
inline constexpr std::array<double, 4> kAoGtBucketThresholds{0.99, 0.95, 0.90, 0.50};

// ── 纯判据层（ao_gt_metric.cpp；selftest 用合成字段直打，不启引擎）────────────────
//
// 网格寻址（三线性 / oct 编解码 / 网格收窄）**不在这里**：那是 `ao-gt` 与 `gi-gt` 共用的中性
// 骨架，唯一一份实现在 `grid_sample.h`（迁移前后数值逐字不变）。本文件只声明 SSAO 特有的
// 「逐探针 AO 比值」与「分布统计」。

/// 一枚探针在法线 n 下的 GT AO = mean_ch clamp(E_occ_ch / E_unocc_ch, 0, 1)。
/// @param unoccMean 无遮挡辐照度的 RGB 均值（覆盖守卫的读数）
/// @return false = 该探针在此法线下不可用（E_unocc 均值 ≤ 地板 / 出现非有限值）
[[nodiscard]] bool aoGtProbeAo(const float occ[27], const float unocc[27], const double n[3],
    double& ao, double& unoccMean);

/// 一次逐像素采样的跳过原因（报告用；非零 = 该像素不进分布）。
enum class AoGtSkip : uint8_t {
    None = 0,
    UnoccFloor,  ///< 8 个角点里任一 E_unocc RGB 均值 ≤ kAoGtUnoccMeanFloor
    NonFinite,   ///< 位置 / 法线 / 辐照度出现 NaN/Inf
};

/// GT 场视图（指针由调用方保证长度 = probes·27；本层不持有）。
struct AoGtFieldView {
    const float* occ = nullptr;
    const float* unocc = nullptr;
    uint32_t probes = 0;
    ProbeGrid grid;
};

/// 逐像素 GT AO：三线性取 8 枚探针的 AO（**先算每枚探针的标量 AO，再插值**——不是先插值
/// SH 再相除；比值非线性，分母过零会炸）。
[[nodiscard]] AoGtSkip aoGtSamplePixel(const AoGtFieldView& field, const double p[3],
    const double n[3], double& ao);

/// 报告分桶：SSAO AO < threshold 的子集。
struct AoGtBucket {
    double threshold = 0.0;   ///< 该桶的 SSAO AO 上界（不含）
    uint64_t count = 0;       ///< 该桶像素数（可比像素里）
    double gtMean = 0.0;      ///< 该桶 GT AO 均值
    double ssaoMean = 0.0;    ///< 该桶 SSAO AO 均值
};

/// 一次比较的全部读数（instrument 只打印它，不再自己算）。
struct AoGtStats {
    uint64_t comparable = 0;      ///< 参与统计的像素数
    double ssaoMean = 0.0;
    double gtMean = 0.0;
    double gtP5 = 0.0;
    double gtP95 = 0.0;
    double diffMean = 0.0;        ///< SSAO − GT 的均值
    double diffP5 = 0.0;
    double diffP50 = 0.0;
    double diffP95 = 0.0;
    double absDiffMean = 0.0;
    double absDiffP95 = 0.0;
    double ssaoOcclusionMean = 0.0;  ///< 1 − SSAO AO 的均值
    double gtOcclusionMean = 0.0;    ///< 1 − GT AO 的均值
    double pearson = 0.0;            ///< 遮挡量（1−AO）上的 Pearson
    double spearman = 0.0;           ///< 遮挡量上的 Spearman（平均秩处理并列）
    double gain = 0.0;               ///< 过原点最小二乘：GT_occ ≈ gain·SSAO_occ
    double gainResidualRms = 0.0;    ///< 上面模型的残差 RMS（遮挡量单位）
    std::vector<AoGtBucket> buckets; ///< 顺序 = kAoGtBucketThresholds
};

/// 分布统计（输入 = 已配对的 SSAO / GT AO，只含可比像素）。空集/长度不符 = 抛。
[[nodiscard]] AoGtStats aoGtCompare(std::span<const double> ssao, std::span<const double> gt);

/// J2 的纯函数本体（阳性锚点；不涉及画质）。
/// @parallel_group imgqa_ao_gi_instruments —— 与 `gi_gt.h::giGtBothAlive` 刻意平行：同一条 J2 骨架、
/// 不同的场与阈值；两台仪器量不同物理量（文件头「两台仪器不要混读」），合并会把判据绑在一起。
[[nodiscard]] bool aoGtBothAlive(int ssaoMin, int ssaoMax, uint64_t totalPixels,
    const AoGtStats& stats, std::string& why);

/// manifest 的判据侧视图（只取 J1 要的字段）。
struct AoGtManifestView {
    double renderOrigin[3] = {0, 0, 0};
    double cameraPosition[3] = {0, 0, 0};
    double cameraTarget[3] = {0, 0, 0};
    double fovDegrees = 0.0;
};

/// `/state` 的判据侧视图（只取 J1 要的字段）。
struct AoGtStateView {
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;
    double cameraPosition[3] = {0, 0, 0};
    double cameraTarget[3] = {0, 0, 0};
    double fovDegrees = 0.0;
};

/// J1 的纯函数本体（输入 = 已读入的字节 + 已解析的 manifest/state）。
/// 检查：GT 三件尺寸互推 / probes == res 乘积 / 格点与配置一致（1e-5）/
/// readback 三容器自洽（复用 `checkReadbackContainer`）/ renderOrigin 有限且相机与 `/state`
/// 无矛盾。`why` 失败时写可归因说明（成功清空）。
[[nodiscard]] bool checkAoGtInputs(std::span<const uint8_t> probesBytes,
    std::span<const uint8_t> cellsBytes, std::span<const uint8_t> unoccBytes,
    const ProbeGrid& grid, const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    const AoGtManifestView& manifest, const AoGtStateView& state, std::string& why);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_AO_GT_H
