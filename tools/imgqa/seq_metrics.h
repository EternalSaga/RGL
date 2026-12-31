#ifndef KDX_IMGQA_SEQ_METRICS_H
#define KDX_IMGQA_SEQ_METRICS_H
// seq_metrics.h —— `imgqa seq-metrics` 的**纯度量层**跨 TU 面（dev-only，report-only）。
//
// ## 口径（docs/上采样可微训练_plan.md §3.2 / 阶段 1C）
//
// 全部空间/时域误差在**线性 HDR（tonemap 前）RGB 域**计算，单位 = scene_hdr 的线性辐亮度；
// alpha 不参与统计；分母 = 有效像素数（mask 非零且 warp 有效）× 3 通道。PSNR/SSIM 不作判据
// （登记在 tools/imgqa/data/judgments.lua，反模式同 judge.cpp）。
//
//   · 空间：`mae` = mean_{pixel,c} |pred−gt|；`l1PerPixel` = mean_{pixel} Σ_c |Δ|（= 3·mae）；
//     `l2` = sqrt(mean_{pixel,c} Δ²)；`maxAbs` = max |Δ|；`ulpMax` 只在 pred 与 gt **同标量
//     格式**时定义（有限同符号位模式整数差，+0/−0 等异号进 `ulpSignMismatch`），否则 n/a。
//   · 时域（对 t−1→t 帧对，参考论文 eq.3）：用**当前帧 un-jittered 基空间速度**（velocity
//     `.xy = prev−cur`，像素单位；`.z` = 有效位）把上一帧 warp 到当前帧网格（双线性），
//     ΔX_t = X_t − warp(X_{t−1})；`warpL1 = mean |Δpred − Δgt|`（时域 loss 项），
//     `gtChangeL1` / `predChangeL1` 是两侧变化幅度，`updateRatio = predChange/gtChange`
//     （冻结历史≈0，正确更新≈1），`frozenGhostShare` = `|Δpred| < 0.25|Δgt|` 像素上
//     GT 变化能量占比（冻结历史→1），`flickerExcessL1 = mean max(0, |Δpred| − |Δgt|)`
//     （预测比 GT 多出来的时域变化 = 闪烁/过更新）。
//   · disocclusion：当前帧像素的速度 `.z < 0.5` 或 warp 源点落在上一帧画面外（只按几何/
//     速度有效性，不用亮度阈值）；`disoccShare = disoccPixels / curMaskPixels`，
//     `disoccMae` = 该区域上 |pred−gt| 的空间 MAE（新露出区域必须靠当前帧对上 GT）。
//   · 天空/几何覆盖（§1C 补充）：主依据 = 已入库 `depth`（d32_sfloat），引擎天空深度约定
//     `depth >= 0.9999` = 天空（`kdx/shaders/velocity.frag.slang:79` 用 `depth < 0.9999`
//     判非天空；`kdx/shaders/contact_shadow_ss.frag.slang:153` 写明 0.9999 而非 ==1.0 的原因；多枚
//     shader 的 `kFarDepth = 0.9999` 同源）。阈值可由 CLI 传入，默认 0.9999。
//
// ## 这条缝（判据 = 输入/输出类型 + 改动原因）
//
// 本层不碰磁盘、不解析 manifest、不写 JSON、不读 CLI args：输入是已解码的 `SeqImage` /
// depth 向量，输出是纯读数结构。仪器层（`seq_metrics_cmd.cpp`）只做 manifest/容器读盘、
// 帧配对与出表/JSON；`imgqa selftest` 直接喂合成数组测本层（不启引擎、不读盘）后再用
// 小样例测仪器层的 fail-fast。改「误差怎么算 / warp 怎么采样」只动这里；改「读哪个
// 文件 / JSON 字段」只动仪器层。
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// 已解码的 RGBA 浮点图（行紧凑、top-down，4 通道交错；线性 HDR）。`raw` 仅 rgba16 填充
/// （ULP 按原始 half 位模式读；rgba32 直接从 float 位模式读，不另存一份）。
struct SeqImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::string formatTag;
    std::vector<float> rgba;
    std::vector<uint8_t> raw;
};

/// 逐帧空间误差读数（线性 HDR RGB；`pixels` = 有效像素数，分母 = pixels×3）。
struct SeqSpatialMetrics {
    int64_t pixels = 0;
    double mae = 0.0;          ///< mean_{pixel,c} |Δ|
    double l1PerPixel = 0.0;   ///< mean_{pixel} Σ_c |Δ|（= 3·mae）
    double l2 = 0.0;           ///< sqrt(mean_{pixel,c} Δ²)
    double maxAbs = 0.0;       ///< max |Δ|
    bool ulpDefinable = false; ///< 只有 pred/gt 同一浮点标量格式时可定义
    uint64_t ulpMax = 0;       ///< 同符号有限值位模式差最大值
    int64_t ulpSignMismatch = 0; ///< 异号（含 +0 vs −0）标量数，不进 ulpMax
};

/// 单帧对的时域读数（线性 HDR RGB；`pixels` = warp 有效像素数，分母 = pixels×3）。
struct SeqTemporalMetrics {
    int64_t pixels = 0;          ///< 有效 warp 像素（当前 mask 有效 ∧ 非 disocc）
    int64_t curMaskPixels = 0;   ///< 当前帧 mask 有效像素（disoccShare 分母）
    int64_t disoccPixels = 0;    ///< 速度无效 / 源点出界的像素数
    double disoccShare = 0.0;    ///< disoccPixels / curMaskPixels
    double gtChangeL1 = 0.0;     ///< mean_{pixel,c} |Δgt|
    double predChangeL1 = 0.0;   ///< mean_{pixel,c} |Δpred|
    double warpL1 = 0.0;         ///< mean_{pixel,c} |Δpred − Δgt|（eq.3 时域项）
    std::optional<double> updateRatio; ///< predChangeL1 / gtChangeL1；GT 无变化 = null
    double frozenGhostShare = 0.0;     ///< |Δpred| < 0.25|Δgt| 像素的 GT 变化能量占比
    double flickerExcessL1 = 0.0;      ///< mean_{pixel,c} max(0, |Δpred| − |Δgt|)
    std::optional<double> disoccMae;   ///< disocclusion 像素上 |pred−gt| 的空间 MAE
};

/// 深度覆盖率读数（在 depth 自身网格上；天空 = depth >= threshold）。
struct SeqCoverage {
    int64_t pixels = 0;
    int64_t skyPixels = 0;
    int64_t geometryPixels = 0;
    double skyFraction = 0.0;
    double geometryFraction = 0.0;
};

/// 解码 raw payload（rgba16_sfloat / rgba32_sfloat）→ `SeqImage`；尺寸不符 / 非有限 = 抛。
[[nodiscard]] SeqImage seqDecodeImage(std::span<const uint8_t> payload, uint32_t width,
    uint32_t height, const std::string& formatTag, const std::string& what);

/// 解码 d32_sfloat depth payload → float 向量；尺寸不符 / 非有限 = 抛。
[[nodiscard]] std::vector<float> seqDecodeDepth(std::span<const uint8_t> payload, uint32_t width,
    uint32_t height, const std::string& what);

/// 解码 r8_unorm mask payload → CV_8UC1（非零 = 有效）；尺寸不符 = 抛。
[[nodiscard]] cv::Mat seqDecodeMask(std::span<const uint8_t> payload, uint32_t width,
    uint32_t height, const std::string& what);

/// 空间误差（pred vs gt，可选 mask 非零 = 有效；空 mask = 全图）。尺寸/格式不符 = 抛。
[[nodiscard]] SeqSpatialMetrics seqSpatialMetrics(const SeqImage& pred, const SeqImage& gt,
    const cv::Mat& mask);

/// 单帧对时域读数：用 `velocity`（当前帧，单位 = velocity 网格像素，自动缩放到当前帧
/// 像素）把上一帧 warp 到当前帧网格；`.z < 0.5` 或源点出界 = disocclusion。
/// `maskPrev` 为空 = 全图；四双线性抽头任一权重非零且 mask=0 的像素跳过（不当作 disocc）。
[[nodiscard]] SeqTemporalMetrics seqTemporalMetrics(const SeqImage& predCur,
    const SeqImage& gtCur, const SeqImage& predPrev, const SeqImage& gtPrev,
    const SeqImage& velocity, const cv::Mat& maskCur, const cv::Mat& maskPrev);

/// 深度天空覆盖率（`depth >= skyThreshold` = 天空，其余 = 有效几何）；空输入/非有限 = 抛。
[[nodiscard]] SeqCoverage seqSkyCoverage(const std::vector<float>& depth, double skyThreshold);

/// 覆盖率筛选口径（report-only 标记；`skyFraction >= maxSkyFraction` 点名）。
[[nodiscard]] bool seqSkyFlagged(double skyFraction, double maxSkyFraction);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_SEQ_METRICS_H
