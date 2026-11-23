#ifndef RGL_IMGQA_GI_GT_H
#define RGL_IMGQA_GI_GT_H
// gi_gt.h —— `imgqa gi-gt`（**逐像素辐照度域 L1**：渲染器消费的 GI 网格 vs GT 总传输）的跨 TU 面。
//
// ## 这台仪器判什么（债-175 的 L1 常驻化，report-only）
//
// 同一帧 `POST /readback` 取 `gbuffer_position` / `gbuffer_normal`（渲染相对空间 + oct 法线）；
// 对每个像素：位置加回 `manifest.renderOrigin` 得绝对坐标 → 在探针网格上三线性取 8 枚探针的
// **27 个 SH9 系数**（先插值系数，再按**该像素法线**求辐照度——这就是渲染器的硬件三线性同式）
// → 四份场逐一求值：
//   · `bake total`  = `rtgi_grid_cells_r{4R}.bin`（**渲染器真正消费的高档网格**，含天空）；
//   · `bake surface`= `rtgi_grid_cells_surface_r{4R}.bin`（只含命中面，阳性对照的一侧）；
//   · `GT total`    = `rt_gt_cells.bin`（GT 总传输 = 天空 + 命中面）；
//   · `GT bounce`   = `rt_gt_bounce_cells.bin`（GT 命中面）。
// 主读数 = `bake total vs GT total`（交付形态的环境光 vs 参考）；阳性对照 = `bake surface vs
// GT bounce`（同一条命中面路径的两个实现，应 ≈0）；天空份额 = `|GT total − GT bounce| / GT total`。
//
// ## 为什么不是 SSAO（最重要的那句）
//
// `rtgi.enabled` 出厂开时，`light.frag` 把 **IBL 漫反射整项移除**（`diffuseWeight = 0`），
// 环境光 = GI 探针网格（自债-172 起**含带遮挡的天空**）。SSAO 在该路径上**按设计不生效**
// （`rtgi.slang::rtgiDiffuse` 注释、GT 文档 §3.2）。所以交付环境光的验收对象是 **GI vs GT**，
// 不是 SSAO vs GT。`ao-gt` 量的是 GI 关路径的 SSAO，两台仪器不要混读。
//
// ## 归一化（两套都报，缺一不可）
//
//  · `relRms`：逐像素×通道 `|ΔE| / max(|E_gt|, 1e-6)` 的 RMS——与 `rtgi-grid` 的 L1 行
//    （`rtgi_grid_l1.cpp::reportGtL1`）同口径，**可直接对照**（那边逐探针×10 法向，这边逐像素）。
//  · `globalRms`：`sqrt(ΣΔE² / ΣE_gt²)`——全局尺度，抗近零像素放大；与 `rtgiFitBandGain`
//    的归一化同精神。天空辐照度在朝下法向上接近 0，逐样本相对会把绝对差放大成上万个百分比。
//
// ## 判据（只有输入/阳性锚点，没有画质阈值）
//
//   J1 `gi-gt-inputs`      —— 四份 cells 在场、`probeCount` 一致、尺寸 = probes×108、探针格点与
//                             配置一致（1e-5）、readback 三容器自洽。
//   J2 `gi-gt-both-alive`  —— bake total 与 GT total 的辐照度**都有变化**（各自亮度 p95−p5 >
//                             0.1），可比像素 ≥ 90%。**J2 红时下面的 L1 不许被读成「GI 精度」**。
//
// ## bistro 段（`gi_gt_bistro.cpp`；GPU 逐像素直接 GT）
//
// proc 的闭式直接臂只对 `fullyModeled` 场景可用。bistro 是 glb 场景，**无 flag 的同一次
// `gi-gt` 在 proc 段之后**（Engine 已 /quit）另起 bistro 冻结配置的引擎：`POST /readback`
// 取同帧像素几何 → `POST /gt-direct` 让引擎 `RtGtPixel` 在 GPU 上逐像素算直接辐照度 →
// 读 `gt_pixel_direct/rt_gt_pixel_direct.bin` → 用**同一套**三线性取样 + `rtgiIrradianceAt`
// 出 estimator / representation / total。判据 `gi-gt-bistro-inputs` / `-both-alive` 与 proc
// 同形。🔴 读数边界：探针网格 y≤1.16，高于它的立面 clamp 到顶层——这是读数的一部分，
// representation/total 含垂直放置，不是纯 SH9 截断。
//
// 🔴 **report-only：债-175 的验收百分比仍待 owner 拍板，本仪器不设阈值**。分布行是交付本身。
//
// ## 三路分解（债-175 第 ① 步 L1；直接积分 GT 臂住 `gi_gt_direct.cpp`）
//
// 上面四份场都是 SH9；直接臂**不走 SH**，按同一个物理模型逐像素直接积分：
//   E_sky = Σ visible(P,d)·contrib·max(0,N·d)；E_bounce = Σ hit(P,d)·(4π/R)·ρ(slot)·max(0,N·d)。
// 于是同一批可比像素给出三路（口径与上面的 relRms/globalRms 逐字相同）：
//   · `estimator`      = E_rt      vs E_gt_SH9    （现状，逐位不变）；
//   · `representation` = E_gt_SH9  vs E_gt_direct （GT 表示误差：SH9 截断 + 探针网格插值）；
//   · `total`          = E_rt      vs E_gt_direct （真 L1）。
// 🔴 `representation == 0` 是**接线故障**（直接臂退化成了 SH9 求值），直接臂当场抛；它不是
// 画质阈值。范围门：直接臂需要闭式几何（`facts.fullyModeled == true`）；bistro 的 glb 闭式侧
// 无模型 ⟹ 明确打印“本臂跳过，需要 GPU 逐像素路径（第二阶段）”，estimator 臂照常可用。
//
// ## 分层的缝（照 ao_gt 的拆法）
//
//   · `gi_gt_metric.cpp` = **纯判据层**：逐像素三线性取样、四场辐照度求值、两套归一化、分位数、
//     阳性对照、天空份额、per-band、覆盖守卫、J1/J2 的纯函数本体。不碰引擎/磁盘，selftest 用
//     合成字段直打。
//   · `gi_gt_direct.cpp` = **直接积分臂**：采样表/方向表读盘 + 逐像素闭式可见性 + 三路统计。
//     失效形态与 SH 层不同（可见性判据 / 缝隙带 / 颜色表下标 vs 插值/卷积），故另立 TU。
//   · `gi_gt.cpp` = **仪器层**：冻结配置自检 + 起跑前删除陈旧产物 + Engine + `/readback` +
//     读 4 份 cells + 调 metric + 调直接臂 + 打印 + 台账。
//
// 采样的网格寻址（三线性/oct 解码）**不在这里**：唯一实现在中性层 `grid_sample.h`，与 `ao-gt`
// 共用。**无 flag 是设计**：配置目录、输出目录、阈值都是量具的组成部分，能调 = 能调绿。
#include "grid_sample.h"
#include "imgqa.h"
#include "readback.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace RGL::imgqa {

// ── 量具常数（改动 = 改判据；阈值理由 = tools/imgqa/data/judgments.lua）────────────────
/// 冻结配置目录（`qa/configs/ao_gt` 的副本；差异 = `scene.lua` 的 `ao.strength = 0.0`）。
inline constexpr const char* kGiGtConfigDir = "qa/configs/gi_gt";
/// 仪器输出根（相对引擎 CWD = build/rgl）。每次起跑前整棵删除。
inline constexpr const char* kGiGtOutRoot = "gi_gt";
/// `/readback` 的输出子目录（在 kGiGtOutRoot 下）。
inline constexpr const char* kGiGtReadbackDir = "gi_gt/readback";

/// 探针坐标产物（格点对账的输入；烘焙与 GT 的天空项同布局，用烘焙那份）。
inline constexpr const char* kGiGtProbesName = "rtgi_grid_probes.bin";
/// 直接 GT 臂的输入（起跑前一并删除）：GT 天空采样表 / GT 探针坐标。
/// 文件名唯一出处 = rgl/rt_gt_dump.cppm::dumpGtSkyOutputs。
inline constexpr const char* kGiGtGtSkySamplesName = "rt_gt_sky_samples.bin";
inline constexpr const char* kGiGtGtSkyProbesName = "rt_gt_sky_probes.bin";
/// GT 总传输 / GT 命中面（文件名唯一出处 = rgl/rt_gt_dump.cppm::dumpGtBounceOutputs）。
inline constexpr const char* kGiGtGtTotalName = "rt_gt_cells.bin";
inline constexpr const char* kGiGtGtBounceName = "rt_gt_bounce_cells.bin";
/// GT 天空两臂（起跑前一并删除；本仪器的读数不直接消费它们，但同一次 run 会落盘）。
inline constexpr const char* kGiGtGtSkyName = "rt_gt_sky_cells.bin";
inline constexpr const char* kGiGtGtUnoccName = "rt_gt_sky_cells_unocc.bin";

/// `RtgiProbeGridCell` 的独立闭式：27 个 float（9 系数 × RGB），四份场同布局。
inline constexpr uint32_t kGiGtCellFloats = 27;
inline constexpr uint32_t kGiGtCellBytes = kGiGtCellFloats * 4u;
inline constexpr uint32_t kGiGtProbeBytes = 3u * 4u;

/// 相对误差的分母地板（辐照度恒非负；地板只挡「某通道恰好为 0」的除零）。
inline constexpr double kGiGtRelFloor = 1e-6;
/// 探针格点对账容差（米）：公式漂了是米级差，1e-5 只盖 float32 收窄。
/// @parallel_group imgqa_ao_gi_instruments —— 与 `ao_gt.h` 的 `kAoGtLatticeTol` 刻意平行：同一物理约定
/// 的两份副本，两台仪器不互相 import（各自的格点公式也各自独立）。
inline constexpr double kGiGtLatticeTol = 1e-5;

/// J2：单侧辐照度亮度 p95 − p5 的下限（场必须有变化，否则「比较」退化成常数）。
inline constexpr double kGiGtSpreadFloor = 0.1;
/// J2：可比像素占全图的比例下限。
inline constexpr double kGiGtComparableFloor = 0.90;

/// 四份场视图（指针由调用方保证长度 = probes·27；本层不持有）。
struct GiGtFieldView {
    const float* bakeTotal = nullptr;
    const float* bakeSurface = nullptr;
    const float* gtTotal = nullptr;
    const float* gtBounce = nullptr;
    uint32_t probes = 0;
    ProbeGrid grid;
};

/// 一次逐像素采样的跳过原因（非零 = 该像素不进分布）。
enum class GiGtSkip : uint8_t {
    None = 0,
    GtFloor,   ///< `GT total` 辐照度的 RGB 均值 ≤ kGiGtRelFloor（法线朝下 / 天空极暗）
    NonFinite, ///< 位置 / 法线 / 任一辐照度出现 NaN/Inf，或输入视图不完整
};

/// 一个像素的四个辐照度读数 + 两份 total 的 per-band 分解（[带][通道]）。
struct GiGtPixelSample {
    double eRt[3] = {};      ///< bake total（渲染器消费形态）
    double eGt[3] = {};      ///< GT total
    double eSurf[3] = {};    ///< bake surface（阳性对照一侧）
    double eBounce[3] = {};  ///< GT bounce（阳性对照另一侧）
    double bandRt[3][3] = {};
    double bandGt[3][3] = {};
};

/// 逐像素采样：三线性取 4 份场的 27 系数 → 按该像素法线求辐照度。失败时写 skip 并返回零值。
[[nodiscard]] GiGtPixelSample giGtSamplePixel(const GiGtFieldView& field, const double p[3],
    const double n[3], GiGtSkip& skip);

/// 从 G-buffer 层读一个像素的世界位置（+renderOrigin）与 oct 法线。越界/尺寸不符 = false。
/// estimator 与直接积分臂**共用这一份解码**：两份各读一次会让「同一像素」在两条臂里落在
/// 不同的世界点上，而两边的读数看起来仍然合理。
[[nodiscard]] bool giGtReadPixel(const ReadbackLayer& pos, const ReadbackLayer& nor,
    const double renderOrigin[3], uint64_t i, double p[3], double n[3]);

/// 流式累加器（仪器逐像素喂；selftest 用合成样本直打）。分位数需要逐像素标量，故留三个向量。
struct GiGtAccumulator {
    uint64_t totalPixels = 0;
    uint64_t comparable = 0;
    uint64_t skipped = 0;
    double sumRelSq = 0.0;       ///< Σ_pix,ch rel²
    double sumDeltaSq = 0.0;     ///< Σ_pix,ch ΔE²
    double sumGtSq = 0.0;        ///< Σ_pix,ch E_gt²
    double sumAbs = 0.0;         ///< Σ_pix,ch |ΔE|
    double chRelSq[3] = {};      ///< 逐通道 Σ rel²
    double surfRelSq = 0.0;      ///< 阳性对照：Σ rel²
    double surfDeltaSq = 0.0;    ///< 阳性对照：Σ ΔE²
    double surfGtSq = 0.0;       ///< 阳性对照：Σ E_bounce²
    double skyRelSq = 0.0;       ///< 天空份额：Σ (|GT total − GT bounce| / max(|GT total|,floor))²
    double bandDeltaSq[3] = {};  ///< per-band Σ ΔE²
    double bandGtSq[3] = {};     ///< per-band Σ E_gt²
    std::vector<double> pixelRel;      ///< 逐像素 rel（通道 RMS）
    std::vector<double> pixelSurfRel;  ///< 阳性对照的逐像素 rel
    std::vector<double> rtLuma;        ///< bake total 的逐像素 RGB 均值（J2 的分布）
    std::vector<double> gtLuma;        ///< GT total 的逐像素 RGB 均值
};

/// 喂一个可比像素（调用方保证 skip == None）。`totalPixels` 由仪器先设。
void giGtAccumulate(GiGtAccumulator& acc, const GiGtPixelSample& sample);

/// 一次比较的全部读数（仪器只打印它，不再自己算）。
struct GiGtStats {
    uint64_t totalPixels = 0;
    uint64_t comparable = 0;
    uint64_t skipped = 0;
    double relRms = 0.0;
    double globalRms = 0.0;
    double absMean = 0.0;
    double relP50 = 0.0;
    double relP95 = 0.0;
    double relMax = 0.0;
    double chRelRms[3] = {};
    double surfRelRms = 0.0;
    double surfGlobalRms = 0.0;
    double surfRelP95 = 0.0;
    double surfRelMax = 0.0;
    double skyFractionRms = 0.0;
    double bakeLumaP5 = 0.0;
    double bakeLumaP95 = 0.0;
    double gtLumaP5 = 0.0;
    double gtLumaP95 = 0.0;
    double bakeLumaMean = 0.0;
    double gtLumaMean = 0.0;
    double bandRelRms[3] = {};
};

/// 结算累加器；可比像素为 0 = 抛（不许把「没有分布」读成 0）。
[[nodiscard]] GiGtStats giGtFinish(GiGtAccumulator& acc);

/// J2 的纯函数本体（阳性锚点；不涉及画质）。
/// @parallel_group imgqa_ao_gi_instruments —— 与 `ao_gt.h::aoGtBothAlive` 刻意平行：同一条 J2 骨架、
/// 不同的场与阈值；两台仪器量不同物理量（文件头「两台仪器不要混读」），合并会把判据绑在一起。
[[nodiscard]] bool giGtBothAlive(const GiGtStats& stats, uint64_t totalPixels, std::string& why);

/// J1 的纯函数本体（输入 = 已读入的字节 + 已解析的容器）。
/// 检查：四份 cells 尺寸互推且 = probes×108 / probes 与配置 res 乘积一致 / 格点与配置一致
/// （1e-5）/ readback 三容器自洽（复用 `checkReadbackContainer`）/ renderOrigin 有限。
[[nodiscard]] bool checkGiGtInputs(std::span<const uint8_t> probesBytes,
    std::span<const uint8_t> bakeTotalBytes, std::span<const uint8_t> bakeSurfaceBytes,
    std::span<const uint8_t> gtTotalBytes, std::span<const uint8_t> gtBounceBytes,
    const ProbeGrid& grid, const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render,
    const double renderOrigin[3], std::string& why);

/// 格点阵对账（公式与 rtgi_bake 落盘同式：含两端点；容差 1e-5 只盖 float32 收窄）。
/// J1 本体与**同探针 direct 臂**（`gi_gt_probe_direct.cpp`）共用这一份——格点公式抄第二份 =
/// 两台仪器各自漂（AGENTS 哲学第 1 条）。
[[nodiscard]] bool giGtCheckLattice(std::span<const uint8_t> probesBytes, const ProbeGrid& grid,
    std::string& why);

}  // namespace RGL::imgqa

#endif  // RGL_IMGQA_GI_GT_H
