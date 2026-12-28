#pragma once
//
// `imgqa ssim` 的**口径层**（2026-11-17，用户裁决「门关逐位锚降级为相似度」那一刀的算子）。
// 与 `diff_block_metric.h` / `region_metric.h` 同一条缝：**判据的算子必须能被合成靶闭式自检**
// ——本层不读盘、不启引擎，输入 = 内存里的单通道浮点亮度图，selftest 用合成形状把每条性质钉死
// （实机数字只能证明「与上次一样」，这里钉的是「算的就是它声称的那个式子」）。
//
// ## 这台仪器为什么存在（历史记录，别删）
//
// 本仓原来的红线是「截图回归的比对算子固定为**逐位相同**」（`imgqa refuse` 里 `ssim` 条目的
// 2026-10-03 原文）。2026-11-17 实测把它打掉了一半：**门关（legacy 尾）档同一构建、同一落帧
// 连采 6 次（落帧都是 256），`raw_rtgi_diffuse.bin` 与 `raw_rtgi_diffuse_full.bin` **各出 4 种**
// 哈希、`raw_rtgi_fixed.bin` 2 种**；另外三次独立进程（`/tmp/opencode/gateoff_chk_{1,2,3}`）里
// 两跑逐位相同、第三跑 `.bin` 与 PNG 都不同（HEAD
// 构建自己就复现，与被测改动无关；读数台账 → `/tmp/opencode/varm_run/log/gateoff_determinism.txt`），
// 而**同批次 8-bit PNG 可视化两两的 SSIM = 1.0000000000 / 0.9999999938** ⟹ 漂移只在浮点末位。
// ⟹ 用户 2026-11-17 拍板：「这玩意大概率不用再遵守了，单纯这点，用 SSIM 保证相似度」，
//    并判断根因是 RTGI 引入的时域信息（未定因，另记债）。
// 所以本算子的**适用范围**只有一条：「门关档不许改变画面」这类**相似度**判据。它**不**取代
// 区域归因（`attribution` / `probe` / `switch` / 区域表）——那些回答的是「哪块错、错在亮度还是
// 几何」，SSIM 把整幅当一个样本，回答不了（`judge.cpp` 的 `ssim` 条目仍登记在案，只是范围改准）。
//
// ## 四条不显然的口径（每条都有对应的自检）
//
//   1. **恒等必须逐位 = 1.0**，不是「≈1」。地板判据读的就是「两跑是不是同一张图」这句话，
//      写成 `≥ 0.999999` 等于把地板自己变成可调的。实现因此要求：两侧用**同一表达式形状**
//      计算（对称），且均值走「先求和再除」——一串恰为 1.0 的数，和是精确的，商也精确。
//   2. **边界 = 零权，不用 reflect**。`filter2D(BORDER_REFLECT_1010)` 会把边界像素重复计入窗口，
//      而「有效权重和」也被同一次卷积放大 ⟹ 边界那圈的归一化是错的（错在哪看不出来，因为
//      它仍然落在 [0,1]）。本层对分子分母都走 `BORDER_CONSTANT` + 0，权重按**图内有效像素**
//      重归一，于是截断窗口与掩膜像素走同一条路。
//   3. **方差用标准式 E[x²]−E[x]²，且不钳位**。钳 `va/vb` 而不钳 `vab`（协方差合法为负）会让
//      恒等输入的分子分母**不再逐位相等**——实测带掩膜时给出 0.99999999999995381 而不是 1.0，
//      于是"同配置两跑"这条地板只要哪天加掩膜就静默变红。代价是逐格值可能给到 1+1e-15，
//      如实留着（这也是 scikit-image / 原文积分图实现的行为）；**别顺手加 `cv::max(·, 0)`**。
//   4. **除数必须守**：窗内有效权重和 `wsum` 也是卷积出来的，全为正的核同样能算出 0 与**负数**
//      （实测 4×4 掩膜那档 1725 格为负、最小 −2.6e-16）⟹ 直接 `X / wsum` 会在远处造出
//      ±inf/NaN，再顺着下一个 11×11 的窗毒回**合格格**（症状：恒等图读出 NaN，而
//      `countNonZero` 一类的计数看起来完全正常）。做法见 `windowWeights` 的 `wsafe`。
//   5. **HDR 的 L 必须落盘**。SSIM 的 C1/C2 = (K·L)² 里的 L 在有界图上取 1.0（PNG 解码后的
//      线性亮度）就够；`.bin` 是线性辐亮度、上限不存在（天空 L~400），L 取两图并集的 p99.9
//      并**写进 JSON**——不落盘的话「SSIM=0.9998」这句话不可复现，而这条判据的全部价值就在
//      可复现。⚠ 域不同的两张图**不该**互比（PNG 的 luma 是显示域、`.bin` 是线性域），
//      仪器层因此要求两侧同域并把域写进 JSON，跨域要显式 `--allow-domain-mismatch`。
//
// ## 无效格的纪律（与 `region_metric` / `raw_view` 同一条）
//
// 非有限（NaN/±Inf）的格子**不进** SSIM：它把整窗污染成一个既不是 0 也不是 1 的数。本层把它
// 记进 `invalidPx` 并从权重里剔除；**剔除后有效窗不足半数**的格子也不进均值（`thinWindowPx`）。
// 全图无效 ⟹ `ssim` = NaN 并且仪器层抛——「量不出」不是 1.0，也不是 0.0（0.0 会被读成「完全
// 不像」，1.0 会被读成「完全一样」，两者都是谎）。
#include <cstdint>
#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// SSIM 窗宽（像素）。11×11 = 原文（Wang et al. 2004）与 scikit-image 的默认档。
inline constexpr int kSsimWindowSize = 11;
/// 高斯 σ（像素）。1.5 = 同两处默认（11×11 与 σ=1.5 是配对的一档，单独改一个 = 换判据）。
inline constexpr double kSsimSigma = 1.5;
/// C1 = (K1·L)²，K1 = 0.01（原文常数，不做成 flag：可调 = 可被调绿）。
inline constexpr double kSsimK1 = 0.01;
/// C2 = (K2·L)²，K2 = 0.03（同上）。
inline constexpr double kSsimK2 = 0.03;
/// 某一格的窗口里有效像素权重占比低于此值 ⟹ 该格不进均值（贴边 + 大面积无效时窗口几乎没样本，
/// 算出来的数是噪声）。0.5 = 「至少半个窗」；比这更薄的窗本层不出数，只在 `thinWindowPx` 计数。
inline constexpr double kSsimMinWindowWeight = 0.5;

/// 一次 SSIM 的全部读数（仪器层直接序列化，**不在打印侧现算任何数**）。
struct SsimStat {
    double ssim = 0.0;          ///< 全图 SSIM（有效格上的加权均值；无有效格 = NaN）
    int width = 0;             ///< 比较用的公共尺寸（对齐后）
    int height = 0;
    double dynamicRange = 0.0;  ///< 进 C1/C2 的 L（落盘理由见文件头第 3 条）
    int64_t pixels = 0;         ///< 参与均值的格子数
    int64_t invalidPx = 0;      ///< 两图任一侧非有限的像素数（剔除）
    int64_t thinWindowPx = 0;   ///< 窗内有效权重 < kSsimMinWindowWeight 的像素数（剔除）
    double mapP01 = 0.0;        ///< 逐格 SSIM 分布的 p01（最不像的那几格有多不像）
    double mapP50 = 0.0;
    /// 最差 8×8 块的位置与均值（**只是定位**，不是归因：SSIM 说不出错在亮度还是几何）。
    /// 没有一块凑够半数有效格时 = NaN 且坐标 −1（**不是** 0：0.0 会被读成「这块完全不像」）。
    int worstX = 0, worstY = 0, worstSize = 0;
    double worstBlock = 0.0;
};

/**
 * 归一化一维高斯核（长度 = size，奇数；σ = sigma）。返回 CV_64FC1，**和恰为 1**。
 * size 偶数或 < 1、σ ≤ 0 ⟹ 抛（这些形态算出来仍是合法矩阵，所以只能在参数上挡）。
 */
[[nodiscard]] cv::Mat ssimGaussianKernel1d(int size, double sigma);

/** 二维高斯窗（`ssimGaussianKernel1d` 的外积，size×size，和恰为 1）。 */
[[nodiscard]] cv::Mat ssimGaussianWindow(int size, double sigma);

/// 最近邻对齐到 `to`（只给 `--align nearest` 这条路用；尺寸已相同则**原样返回**，不复制）。
[[nodiscard]] cv::Mat ssimAlignNearest(const cv::Mat& src, cv::Size to);

/**
 * 核心：两幅同尺寸 `CV_64FC1` 亮度图 → SSIM 读数。
 * @param valid  可空；非空 = `CV_8UC1` 的 0/1 有效掩膜（同尺寸），0 的格子不进任何一项
 * @param range  SSIM 的 L（> 0；调用方负责选：有界图取 1.0，HDR 取并集 p99.9）
 * 前提守卫（错位输入 = 最贵的假绿）：尺寸/类型不符、`range` 非正 ⟹ **抛**，不出数。
 * 逐格 SSIM 图只在内部用于分布与最差块定位（不外传，避免有人拿它当「影响域」用——
 * 那是 `switch` 的活）。
 */
[[nodiscard]] SsimStat ssimStat(const cv::Mat& a, const cv::Mat& b, const cv::Mat& valid,
    double range);

}  // namespace Knodax::imgqa
