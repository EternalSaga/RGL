#ifndef KDX_IMGQA_GI_GT_DIRECT_H
#define KDX_IMGQA_GI_GT_DIRECT_H
// gi_gt_direct.h —— `gi-gt` 的**直接辐照度 GT 臂**（债-175 第 ① 步 L1 的 NEW 半边）。
//
// ## 它算的东西（照债-175 原文，不改模型）
// 实时侧与 GT-SH9 侧都是「27 系数三线性插值 → 余弦卷积」（`gi_gt_metric.cpp`）。本臂不走 SH：
//
//   E_sky   = Σ_i  visible(P,d_i) ? contrib_i · max(0, N·d_i) : 0
//   E_bounce= Σ_j  hit(P,d_j)     ? (4π/R) · ρ(slot_j) · max(0, N·d_j) : 0
//   E_direct= E_sky + E_bounce
//
// 天空表 = `rt_gt_sky_samples.bin`（亮度 pdf 的重要性采样，contrib 已含 1/(R·pdf)）；命中面
// 方向 = 烘焙的 golden 均匀方向（`rtgi_grid_rays.bin` 的探针 0，所有探针共用）。两组方向**不混**：
// GT 模型本来就是两个源分开采样（`docs/rtgi_gt_参考路径追踪.md` §1），这里只把 SH 基 Y_l 换成
// 余弦核 max(0,N·d)。所以本臂和 SH 臂的差**只来自表示**（SH9 截断 + 探针网格插值），不来自物理模型。
//
// ## 三路分解（report-only；数字口径与现有 relRms/globalRms 逐字相同）
//   · estimator      = E_rt      vs E_gt_SH9   （现状，必须逐位不变）
//   · representation = E_gt_SH9  vs E_gt_direct（GT 表示误差：SH9 截断 + 网格三线性插值）
//   · total          = E_rt      vs E_gt_direct（真 L1）
//
// 🔴 `representation` 必须非零：SH9 不可能对任意场无截断误差。若它为 0，说明直接臂退化成了
// SH9 求值（臂接错了），本层**抛**——这是接线自检，不是画质阈值。
//
// ## 范围门
// 直接臂需要闭式几何（`facts.fullyModeled == true`）。bistro 的 glb 在闭式侧没有模型，
// `fullyModeled=false`，本层**明确返回跳过原因**，绝不静默跳过（原因由 `giGtDirectSkipReason`
// 给出，调用方必须打印）。此时 estimator 臂照常可用。
//
// ## 缝隙带（与 `rtgiGridGtSkyReference` 同一条纪律）
// 只落在理想球 vs 内接网格之间那圈（`cand.uncertain`）的样本**不进点值**：天空项记
// `gapSky`/`gapBound`，命中面项记 `gapBounce`。不猜、不静默丢。
//
// 分层：本头的纯函数部分（`giGtDirectAt` / `giGtClassifyDirect` / 三路统计）不碰引擎、不碰
// 磁盘，`imgqa selftest` 用合成样本直打；读盘/布局守卫住 `gi_gt_direct_io.cpp`（失效形态 =
// 读错文件/布局漂了），`giGtRunDirectArm` 只做采集编排 + 逐像素循环。
#include "gi_gt.h"
#include "rtgi_grid.h"
#include "rtgi_hits.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 直接积分的输入（纯数据；生命周期由调用方保证）。
struct GiGtDirectInput {
    const std::vector<RtgiGtSkySample>* skySamples = nullptr;  ///< 全探针共用的天空表
    const std::vector<RtgiRay>* bounceRays = nullptr;  ///< 只用方向（R 条，探针 0 的 golden）
    const std::vector<RtgiInstanceGeom>* geom = nullptr;  ///< 解析几何视图（唯一装配点）
    /// 命中面颜色表：下标 = 实例 slot（线性域 baseColor；= 数据档的 cr/cg/cb）。
    const std::vector<std::array<double, 3>>* slotColor = nullptr;
    double tMax = 0.0;  ///< 与 GT push 同值（camera.lua 的 far）
};

/// 一个像素的直接积分结果。
struct GiGtDirectSample {
    double eSky[3] = {};
    double eBounce[3] = {};
    double eDirect[3] = {};
    uint64_t skyEvaluated = 0;     ///< N·d > 0 的天空样本数（分母 = 缝隙带占比）
    uint64_t bounceEvaluated = 0;  ///< N·d > 0 的命中面方向数
    uint64_t gapSky = 0;           ///< 缝隙带天空样本（不进点值）
    uint64_t gapBounce = 0;        ///< 缝隙带命中面方向（不进点值）
    double gapBound[3] = {};       ///< 缝隙带只进可推导上界 Σ|contrib|·max(0,N·d)
};

/// 单像素直接积分。`p` = 像素世界位置（已在绝对空间），`n` = 单位法线。
/// 🔴 只在 N·d > 0 时做追交：N·d ≤ 0 的样本对辐照度贡献恒为 0，跳过它不改变点值
/// （缝隙带占比的分母因此定义为「余弦为正的样本」——打印时按同一口径读）。
[[nodiscard]] GiGtDirectSample giGtDirectAt(const GiGtDirectInput& input, const double p[3],
    const double n[3]);

/// 一条射线的可见性分类（天空/命中面共用同一次追交，两处取法不同，理由见下）。
enum class GiGtDirectVis : uint8_t { Miss = 0, Hit = 1, Gap = 2 };

/// 命中候选的取法：
///  · `AnyGuaranteed`：任何「网格必中」候选 ⇒ 挡住（天空项；与 `rtgiGridGtSkyReference` 同纪律，
///    比 `cands[0]` 更准：近处缝隙球后面还有确定的盒时，天空**仍然**被挡）；
///  · `Nearest`：只看 `cands[0]`，且必须非 uncertain（命中面项；模型只取最近一次弹射）。
enum class GiGtDirectPick : uint8_t { AnyGuaranteed = 0, Nearest = 1 };

/// 分类；命中时 `slot` = 取到的实例 slot（miss/gap 保持哨兵）。
[[nodiscard]] GiGtDirectVis giGtClassifyDirect(const RtgiExpected& exp, GiGtDirectPick pick,
    uint32_t& slot);

/// 一对场的分布读数（与 `GiGtStats` 的 relRms/globalRms/分位数逐字同口径）。
struct GiGtPairStats {
    uint64_t samples = 0;
    double relRms = 0.0;
    double globalRms = 0.0;
    double absMean = 0.0;
    double relP50 = 0.0;
    double relP95 = 0.0;
    double relMax = 0.0;
    double chRelRms[3] = {};
};

/// 流式累加器：`rel = |A−B| / max(|B|, 1e-6)`（B = 分母/GT 侧）。
struct GiGtPairAccumulator {
    uint64_t n = 0;
    double sumRelSq = 0.0;
    double sumDeltaSq = 0.0;
    double sumBSq = 0.0;
    double sumAbs = 0.0;
    double chRelSq[3] = {};
    std::vector<double> pixelRel;
};

/// 喂一对三通道读数（调用方保证有限）。
void giGtPairAccumulate(GiGtPairAccumulator& acc, const double a[3], const double b[3]);

/// 结算；样本为 0 = 抛（不许把「没有分布」读成 0）。
[[nodiscard]] GiGtPairStats giGtPairFinish(GiGtPairAccumulator& acc);

/// 分布行的唯一格式（三路与同位置截断臂共用；两行：relRms/globalRms/|ΔE| 均值 + 分位数/逐通道）。
void giGtPrintPairLine(const char* label, const char* relation, const GiGtPairStats& s);

/// 范围门：`fullyModeled == true` ⇒ 空串；否则 = 明确跳过原因（调用方必须打印）。
[[nodiscard]] std::string giGtDirectSkipReason(const RtgiSceneFacts& facts);

/// 直接臂的一次运行结果。
struct GiGtDirectArm {
    bool ran = false;
    std::string skipReason;  ///< 非空 = 范围门跳过（estimator 臂仍可用）
    GiGtPairStats representation;
    GiGtPairStats total;
    uint64_t comparable = 0;   ///< 与 estimator 同一条覆盖守卫下的像素数
    uint64_t skipped = 0;      ///< 直接臂自己的非有限/读盘跳过
    uint64_t skySamples = 0;   ///< rt_gt_sky_samples.bin 的记录数（R_sky）
    uint64_t bounceDirs = 0;   ///< rtgi_grid_rays.bin 每探针方向数（R = 4R）
    uint64_t skyEvaluated = 0; ///< Σ 余弦为正的天空样本数
    uint64_t bounceEvaluated = 0;
    uint64_t gapSky = 0;
    uint64_t gapBounce = 0;
    double gapBoundMax[3] = {};
    size_t skyBytes = 0;
    size_t rayBytes = 0;
    size_t gtProbeBytes = 0;
    bool probeDirCheckSkipped = false;  ///< 探针数 < 2（无法做 probe0 vs probe1 自检）
    double elapsedMs = 0.0;
};

/// 跑直接臂：读采样表/方向表 → 逐像素直接积分 → representation/total。
/// `fullyModeled=false` 时**不做任何事**，返回带 skipReason 的空结果。
[[nodiscard]] GiGtDirectArm giGtRunDirectArm(const GiGtFieldView& field,
    const RtgiSceneFacts& facts, const std::vector<ReadbackLayer>& layers,
    const double renderOrigin[3], std::span<const uint8_t> probesBytes, uint32_t raysHigh);

/// 打印直接臂（跳过原因 / 缝隙带 / 耗时）或三路分解（estimator 读数由调用方传入）。
void giGtPrintTriple(const GiGtStats& estimator, const GiGtDirectArm& arm);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_DIRECT_H
