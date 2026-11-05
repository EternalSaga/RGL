#pragma once
//
// rtgi_motion_metric.h —— `imgqa rtgi-motion` 的**纯度量层**（无引擎、无 IO、除 OpenCV 外无依赖）。
//
//   为什么拆这一刀（同 `shadow_kernel_metric.*` / `temporal_flicker_metric.*` 那条「口径 vs
//   仪器」的缝）：帧序列统计 / A/B 对比 / 边缘带这三族算子要能被**合成小图闭式自检**
//   （`selftest_rtgi_motion.cpp`，不启引擎）。留在采集 TU 的匿名 namespace 里，selftest 就
//   够不着它们，「量具自己要有自检」会退化成空话。跨 TU 的类型与口径常量唯一出处 = 本头。
//
//   ## 比较域 = **8-bit PNG 字节域**（口径写死，改域 = 改判据）
//
//   luma = Rec.709 权重直接吃字节（0.2126/0.7152/0.0722，**不做 sRGB 解码**），与
//   `build/rgl/rtgi_tools/rtgi_denoise_arm.py` 的 luma_bytes 同口径（那边是实时 RTGI 去噪
//   第一刀的一次性量具，机器本地产物不在仓库里，本头注是口径的现行出处；本命令是它的常驻化）。
//   luma 算子复用 `byteLuma`（`imgqa.h`，shadow-softness 立的同一口径），**不抄第二份**。
//   ⚠ 为什么不是线性域（`Frame::luma`）：本量具的读数量纲是 **LSB**（`d > 1 LSB`、p99 LSB），
//   而 LSB 是字节域的事件——线性域里 1 LSB 在暗部/亮部差 20 倍以上（`temporal_residual.h`
//   `lsbLinearAtLuma` 段记过同一课），阈值会悄悄变成「只量亮部」。
//   ⚠ 已知局限（随输出回显，不许忘）：字节域 = 交付链已把 HDR 压进 8bit，**削顶（255 堆积）
//   与暗部量化**都不可逆——贴在 0/255 上的像素其噪声与残差被系统性低估，读跨臂对比时先想这条。
//
//   ## 边缘带口径（与 `temporal_motion.cpp` 的 `--edge-pct` 同族，两处细节刻意不同，写在下面）
//
//   带 = 当前帧 `sobelAbsGrad(luma字节)` ≥ p 分位（p = `--edge-pct`，默认 0.90 = 梯度最高的
//   10%）。梯度算子复用 `sobelAbsGrad`（`temporal_residual.h`），分位取法复用 `percentileOf`
//   （同一支 `p·n` 下标口径），**不抄第二份**。
//   ① 与 temporal-motion 的差别 1：那边的带定在**超采样参考**上（「用被测量选区域」的教训），
//      本量具没有参考图（只出数、无 GT），带只能定在**当前帧自身**——这是「谁更平滑」类
//      **对比**读数的公共偏差来源，逐臂同式所以 A/B 可比，绝对读数因此只作形状不作分数。
//   ② 与 temporal-motion 的差别 2：本层额外要求 **grad > 0** 才算带内——常数图的 p 分位是 0，
//      「≥0」会把整幅平坦区算成边缘带（带内噪声 = 全图噪声，读数失去「边缘」含义）；
//      按构造排除后常数图的带 = **空带**，空带必须出声（见 `RtgiMotionBand`），不许 NaN。
//
//   ## 空带 / 无前帧的纪律（selftest 钉死）
//
//   「没有样本」与「样本的统计量是 0」是两件事：`temporalResidual` 在 k=0 无定义、边缘统计在
//   空带无定义——一律 **NaN + 计数 0**，由打印层显式出「—（空带）/ —（首帧）」，
//   绝不把 NaN 混进均值表（读者会把 nan 当成 0 或当成 bug，两种都致命）。
//
#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {

/// A/B `changed` 判据的字节阈值（LSB）：`d > 1` 才算「变了」。写死在此 = 口径单点；
/// 为什么不是 `d > 0`：交付链上相邻两帧的字节抖动里 `d == 1` 是常态（8bit 平局翻转），
/// 与 `temporal_residual.h` 半间差锚点「1 格是噪声地板、2 格才是机制」同一条理由。
inline constexpr double kRtgiMotionChangedThr = 1.0;

/// 边缘带（一帧的梯度分位带）。`pixels == 0` = **空带**：统计量全 NaN，调用侧必须出「空带」
/// 而不是把 NaN 当读数（`RtgiMotionBand::empty()` 是唯一的判空入口）。
struct RtgiMotionBand {
    cv::Mat mask;            ///< CV_8UC1，带内 255（空带 = 全 0 掩码）
    int64_t pixels = 0;      ///< 带内像素数
    double thr = 0.0;        ///< 实际用的梯度阈值（p 分位值；回显用，空带时为 0）
    [[nodiscard]] bool empty() const { return pixels == 0; }
};

/// 当前帧梯度 ≥ p 分位 且 > 0 的带（口径见头注「边缘带口径」）。
/// `grad` 必须 CV_64FC1；`p ∈ (0, 1]`（p=1.0 → 带只含最大梯度像素；越界抛）。
[[nodiscard]] RtgiMotionBand rtgiEdgeBand(const cv::Mat& grad, double p);

/// 单帧三量（字节域 luma，量纲 LSB 0..255）。`mask` 空 = 全帧；非空 = 只在该带上求值
/// （空掩码 = 直接返回全 NaN + pixels=0，**不抛**——空带是合法读数，由调用侧出声）。
struct RtgiMotionFrameStat {
    double meanLuma = 0.0;        ///< 帧均值亮度（mask 内）
    double spatialNoise = 0.0;    ///< 水平+垂直相邻像素 |Δluma| 均值（两方向**合并**均值）
    double temporalResidual = 0.0;///< |luma[k] − luma[k−1]| 均值；无 prev 时 = NaN
    int64_t pixels = 0;           ///< mask 内像素数（0 = 空带，三个量全 NaN）
    [[nodiscard]] bool empty() const { return pixels == 0; }
};

/// 帧均值亮度（mask 内；空掩码 = NaN）。
[[nodiscard]] double rtgiMeanLuma(const cv::Mat& luma, const cv::Mat& mask = {});

/// 空间噪声 = 水平 + 垂直相邻像素 |Δluma| 的**合并均值**（mask 非空 = 只数**两端都在带内**
/// 的相邻对；带碎到没有相邻对时返回 NaN + pairs=0，调用侧出声）。口径与去噪第一刀工装的
/// spatial_noise 同式（那边无 mask 分支；工装 = 机器本地 `build/rgl/rtgi_tools/`，非仓库资产）。
[[nodiscard]] double rtgiSpatialNoise(const cv::Mat& luma, const cv::Mat& mask = {},
    int64_t* pairs = nullptr);

/// 时域残差 = |a − b| 的均值（mask 内；a/b 同尺寸，不同即抛）。
[[nodiscard]] double rtgiTemporalResidual(const cv::Mat& a, const cv::Mat& b,
    const cv::Mat& mask = {});

/// 一臂 burst 的逐帧表（整帧 + 边缘带各一份）。`lumas[k]` = 第 k 帧字节域 luma（CV_64FC1，
/// 全部同尺寸；空序列 / 尺寸不齐 = 抛——「不足就抛，不出数」，同 `phaseSwingStat` 的纪律）。
/// 每帧的边缘带按**该帧自身**梯度算（口径 ① 的被迫之处，见头注）。
struct RtgiMotionSeries {
    std::vector<RtgiMotionFrameStat> full;  ///< 整帧（temporalResidual[0] = NaN）
    std::vector<RtgiMotionFrameStat> edge;  ///< 边缘带（空带帧 = 全 NaN + empty()）
    std::vector<RtgiMotionBand> bands;      ///< 逐帧带本体（回显 pixels/thr 用，与 edge 同序）
};
[[nodiscard]] RtgiMotionSeries rtgiMotionSeriesStats(const std::vector<cv::Mat>& lumas,
    double edgePct);

/// A/B 同帧号对比（`d = |lumaA − lumaB|`，字节域）。`changed` = `d > kRtgiMotionChangedThr`
/// 的像素集；changed 上的六量（spatialNoiseA/B、temporalResidualA/B、meanLumaA/B）在
/// `changedPixels == 0` 时全 NaN（A/A 逐位相同正是这个形态——它是**期望**，不是错误）。
/// 时域两量需要前一帧对（k=0 传空 = NaN）。
struct RtgiMotionAbStat {
    double meanD = 0.0;           ///< d 均值（全帧）
    double p99D = 0.0;            ///< d 的 p99（`percentileOf` 同一下标口径）
    double changedFraction = 0.0; ///< changed 像素占比（分母 = 全帧）
    int64_t changedPixels = 0;
    double spatialNoiseA = 0.0, spatialNoiseB = 0.0;
    double temporalResidualA = 0.0, temporalResidualB = 0.0;
    double meanLumaA = 0.0, meanLumaB = 0.0;
    [[nodiscard]] bool changedEmpty() const { return changedPixels == 0; }
};
[[nodiscard]] RtgiMotionAbStat rtgiMotionAbPair(const cv::Mat& lumaA, const cv::Mat& lumaB,
    const cv::Mat& prevA = {}, const cv::Mat& prevB = {});

/// 两臂亮度比 = mean(lumaB) / mean(lumaA)（全 burst 的字节 luma 总均值之比；抓偏亮/偏暗）。
/// A 均值为 0 = NaN（调用侧出「无亮度可比」，不做 0/0 → 1 的粉饰）。
[[nodiscard]] double rtgiLumaRatio(const std::vector<cv::Mat>& lumasA,
    const std::vector<cv::Mat>& lumasB);

/// **整圈对齐提示**（G6 的归因输出本体）：`frame_yaw` 是「基准 + 每帧角 × 帧号」的纯函数，
/// 而零 RPC 写入 ⟹ 基准 = 启动机位，到锚点帧已累计转了 `yawDegPerFrame × targetFrame` 度。
/// 交付机位是「站在世界里朝场景看」，累计转到背对场景时，GI 附件整幅没有表面覆盖 = 全黑
/// （实测：anchor 576、0.2°/帧 ⟹ 115°，meanLuma 恰 0）。正解不是改判据，是把锚点放到
/// **累计转角回到整圈**的帧上——那里朝向 = 启动朝向，而每帧激励不变。
/// @param yawDegPerFrame 每帧角（度/帧，> 0；0 或负 = 抛：门关时根本不需要这个提示）
/// @param targetFrame    希望落在它附近的绝对帧号（= 锚点 + burst/2）
/// @return `frame` = 累计转角最接近整圈的绝对帧号；`residualDeg` = 该帧累计转角与整圈的角差
///         （**折到 ±180 后取绝对值**，0 = 正好整圈；提示只在残差够小时有用，调用侧自己判）
struct RtgiWholeTurnHint {
    long frame = 0;
    double residualDeg = 0.0;
};
[[nodiscard]] RtgiWholeTurnHint rtgiWholeTurnFrame(double yawDegPerFrame, long targetFrame);

}  // namespace RGL::imgqa
