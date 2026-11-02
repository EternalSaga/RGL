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
// ## 分层的缝（照 readback 的拆法）
//
//   · `ao_gt_metric.cpp` = **纯判据层**：oct 解码、三线性权重、逐探针 AO 比值、逐像素
//     比较、分布统计、覆盖守卫、J1/J2 的纯函数本体。不碰引擎 / OpenCV / 磁盘，
//     `imgqa selftest` 用合成字段直接打。
//   · `ao_gt.cpp` = **仪器层**：冻结配置自检 + 起跑前删除陈旧产物 + Engine 会话 +
//     `/readback` + 读 GT bins + 调 metric + 打印 + 台账。
//
// ## 判据（阈值理由 → judgments_table_ao_gt.cpp）
//
//   J1 `ao-gt-inputs`      —— GT 三件在场且尺寸互推；探针格点与配置 AABB/res 一致（1e-5）；
//                             readback 三容器自洽（复用 readback 的 `checkReadbackContainer`）；
//                             manifest 的 renderOrigin 与 `/state` 相机/尺寸无矛盾。
//   J2 `ao-gt-both-alive`  —— 阳性锚点：SSAO AO **既有开也有遮挡**（max ≥ 192、min ≤ 64），
//                             GT AO 有变化（p95 − p5 ≥ 0.1），可比像素 ≥ 90%。
//                             **J2 红时下面的分布不许被读成"SSAO 精度"**。
//
// **无 flag 是设计**：配置目录、输出目录、阈值都是量具的组成部分，能调 = 能调绿。
#include "imgqa.h"
#include "readback.h"
#include "rtgi_hits.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

// ── 量具常数（改动 = 改判据；阈值理由 = judgments_table_ao_gt.cpp）────────────────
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

/// 探针网格（从 `RtgiGridParams` 收窄；AABB 是**绝对层**，与 `rt_gt_sky_probes.bin` 同源）。
struct AoGtGrid {
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
    uint32_t res[3] = {0, 0, 0};
};

/// 从配置事实收窄网格；`grid.present == false` / 任一维 res < 2 / AABB 退化 = 抛。
[[nodiscard]] AoGtGrid aoGtGridFrom(const RtgiGridParams& params);

/// 探针总数 = resX·resY·resZ（溢出用 64 位算，再收窄）。
[[nodiscard]] uint32_t aoGtProbeCount(const AoGtGrid& grid);

/// rg16_snorm 的 int16 → octahedral 解码（`scene.slang::octDecode` 的同式独立实现）。
/// @param out 单位法线（归一化后写回）
void aoGtOctDecode(int16_t x, int16_t y, double out[3]);

/// octahedral 解码的**浮点核**（int16 版本先收窄到 [-1,1] 再走它）。单独暴露是给 selftest
/// 做「编码→解码」的闭式互逆——走 int16 会混入 1/32767 量化，1e-6 的判据就不可证。
void aoGtOctDecodeD(const double e[2], double out[3]);

/// octahedral 编码（`deferred_geometry.frag.slang::octEncode` 的同式独立实现；selftest 用它
/// 做「编码→解码」闭式互逆，不启引擎）。
void aoGtOctEncode(const double n[3], double out[2]);

/// 三线性采样骨架：8 个角点下标 + 权重（顺序 = dx 快、dz 慢的二进制序）。
struct AoGtTrilinear {
    uint32_t idx[8][3] = {};
    double w[8] = {};
};

/// 像素绝对位置 → 8 角点下标/权重。t = clamp((P−aabbMin)/(aabbMax−aabbMin), 0, 1)；
/// f = t·(res−1)；i0 = floor(f)；角点 = clamp(i0 + {0,1}, 0, res−1)。
/// 越界位置按 clamp 落到边界节点（不做环绕、不做外推）。
[[nodiscard]] AoGtTrilinear aoGtTrilinearAt(const double p[3], const AoGtGrid& grid);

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
    AoGtGrid grid;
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

/// 排序序列上的百分位（q ∈ 0..100；口径 = `percentile100` 的截断下标，不插值）。
[[nodiscard]] double aoGtPercentile(std::vector<double> values, double q);

/// J2 的纯函数本体（阳性锚点；不涉及画质）。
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
    const AoGtGrid& grid, const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    const AoGtManifestView& manifest, const AoGtStateView& state, std::string& why);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_AO_GT_H
