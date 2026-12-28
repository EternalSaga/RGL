#ifndef KDX_IMGQA_GI_GT_BISTRO_H
#define KDX_IMGQA_GI_GT_BISTRO_H
// gi_gt_bistro.h —— `imgqa gi-gt` 的 **bistro 段**：GPU 逐像素直接 GT。
//
// ## 与 proc 段的分工
// proc 段的直接臂是**工具侧闭式积分**（`gi_gt_direct.cpp`），只对 `facts.fullyModeled`
// 生效。bistro 是 glb 场景，闭式侧没有模型 ⟹ 直接辐照度由引擎 `RtGtPixel::run` 在 GPU 上
// 逐像素算好（`POST /gt-direct`），工具读 `rt_gt_pixel_direct.bin`。
// 两段的三路口径逐字相同：
//   · estimator      = E_rt      vs E_gt_SH9    （交付 GI vs GT 总传输的 SH9 场）
//   · representation = E_gt_SH9  vs E_direct    （GT 表示误差：SH9 截断 + 探针网格空间插值）
//   · total          = E_rt      vs E_direct    （真 L1）
//
// ## 🔴 读数边界（必须随读数一起读）
// bistro 探针网格的 y 上界 = 1.1626，而场景立面高于它：高于 1.16 的部分在采样时 clamp 到
// 顶层探针。**这是读数的一部分，不是 bug**——本仪器量的是「交付 GI 在这张网格上的逐像素
// 误差」，网格画在哪里本来就是量具的一部分。`representation/total` 因此含**垂直放置**的
// 贡献，不是纯 SH9 截断。
//
// ## 判据（report-only，无画质阈值）
//   J1 `gi-gt-bistro-inputs`      —— readback 容器自洽 / 四份 cells 探针数一致 / 格点 1e-5 /
//                                    direct 头+尺寸与 readback 一致 / payload 有限且非负。
//   J2 `gi-gt-bistro-both-alive`  —— bake / GT / direct 三件都有空间变化（亮度 p95−p5 ≥ 0.1），
//                                    可比像素 ≥ 90%。
// 前置（缺文件 / RPC 非 200 / 头坏 / 尺寸不符）一律抛 rc=3，不出分布读数。
// **额外前置（direct 完成度守卫）**：direct 亮度均值必须与 bake/GT 同量级（比值 ∈ [0.2,5]）。
// 这是 "dispatch 未写完" 的形态识别，不是画质阈值；坏文件实测 direct mean 0.0078 vs
// bake/GT 1.6（≈1/200），正常读数 ≈1.2。理由与阈值 → 上面的量具常数注释。
//
// ## 分层
//  · `gi_gt_pixel_direct_io.cpp` = 落盘文件的头解析 + payload 守卫（纯函数，selftest 直打）；
//  · 本文件 = bistro 段的采集生命周期 + 三路统计 + 打印 + J1/J2。
#include "gi_gt.h"
#include "gi_gt_direct.h"  // GiGtPairAccumulator / GiGtPairStats
#include "gi_gt_probe_direct.h"  // 同探针臂（bistro 的纯 SH9 截断；2a）
#include "rtgi_hits.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

// ── 量具常数（改动 = 改判据）────────────────────────────────────────────────
inline constexpr const char* kGiGtBistroConfigDir = "qa/configs/gi_gt_bistro";
inline constexpr const char* kGiGtBistroOutRoot = "gi_gt_bistro";
inline constexpr const char* kGiGtBistroReadbackDir = "gi_gt_bistro/readback";
/// 直接 GT 落盘文件（相对引擎 CWD = build/kdx；文件名唯一出处 = kdx/rt_gt_pixel_math.cppm）。
inline constexpr const char* kGiGtBistroDirectRel = "gt_pixel_direct/rt_gt_pixel_direct.bin";

/// **direct 完成度守卫**（前置，不是画质阈值）：direct 的亮度均值必须与 bake/GT 同量级。
/// 正常读数 direct/bake、direct/GT 中位约 1.0–1.2；dispatch 未写完/坏文件的实测形态是
/// direct mean 0.0078 vs bake/GT 1.6（≈1/200）。[0.2, 5] 是**量级门**：正常 1.2 有 4× 余量，
/// 坏形态 1/200 被 0.2 的下界拦住；它不判断 GI 精度，只识别"这次 dispatch 没写完"。
inline constexpr double kGiGtDirectMeanRatioLo = 0.2;
inline constexpr double kGiGtDirectMeanRatioHi = 5.0;

/// bistro 段的一次运行结果（打印与判据都只读它）。
struct GiGtBistroRun {
    ReadbackBundle bundle;
    ReadbackFrameSize render;
    std::array<double, 3> renderOrigin{};
    std::vector<ReadbackManifestEntry> entries;
    std::vector<ReadbackLayer> layers;
    uint32_t frame = 0;
    uint32_t directWidth = 0;
    uint32_t directHeight = 0;
    uint32_t directPixels = 0;
    uint64_t directPayloadBytes = 0;
    uint64_t totalPixels = 0;
    uint64_t comparable = 0;
    uint64_t skipped = 0;
    uint64_t skippedFloor = 0;
    uint64_t skippedNonFinite = 0;
    size_t probesBytes = 0;
    size_t cellsBytes[4] = {0, 0, 0, 0};
    size_t directFileBytes = 0;
    ProbeGrid grid;
    uint32_t raysHigh = 0;
    GiGtPairStats estimator;       ///< E_rt vs E_gt_SH9
    GiGtPairStats representation;  ///< E_gt_SH9 vs E_direct
    GiGtPairStats total;           ///< E_rt vs E_direct
    GiGtProbeArm probe;            ///< 同探针臂（bistro 的纯 SH9 截断；2a，同一次引擎会话的产物）
    /// 表面探针臂（表面位置上的纯 SH9 截断；阶段 3 判据，同一次引擎会话的产物；
    /// 输入 = 表面 direct × 表面 cells × 表面 probes 三方互推，统计与体探针臂同一把尺子）。
    GiGtSurfaceProbeArm surfaceProbe;
    double bakeLumaP5 = 0.0;
    double bakeLumaP95 = 0.0;
    double gtLumaP5 = 0.0;
    double gtLumaP95 = 0.0;
    double directLumaP5 = 0.0;
    double directLumaP95 = 0.0;
    double directMean = 0.0;  ///< 三路亮度均值（完成度守卫的输入，也是报告行）
    double bakeMean = 0.0;
    double gtMean = 0.0;
    double readbackMs = 0.0;
    double gtDirectMs = 0.0;
    double statsMs = 0.0;
    bool j1Ok = false;
    std::string j1Why;
    bool j2Ok = false;
    std::string j2Why;
};

/// 跑 bistro 段：删陈旧产物 → Engine → `/readback` → `/gt-direct` → 读盘 → J1 → 三路统计。
/// 前置失败一律抛（rc=3）；J1 红也在出分布读数之前抛（与 proc 段同一条纪律）。
[[nodiscard]] GiGtBistroRun measureGiGtBistro(const ProbeGrid& grid, uint32_t raysHigh);

/// 打印 bistro 段（报告行；与 proc 段同格式）。
void printGiGtBistro(const GiGtBistroRun& run);

/// 两条判据（J1 / J2）。
[[nodiscard]] std::vector<Verdict> judgeGiGtBistro(const GiGtBistroRun& run);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_GT_BISTRO_H
