#pragma once
//
// region_metric.h —— **按区域**算「面内细节 / 低频噪声 / 火点」的纯度量层
// （无 IO、无引擎、除 OpenCV 外无依赖；风格照 `rtgi_dolly_metric.h` 那条「口径 vs 仪器」的缝）。
//
// ## 为什么开这一层（缝在职责边界上，不是「哪个文件有空位」）
//
// `temporal-tail` 这一族的判定对象是**去噪后的尾**：交付档只剩「略微模糊」，而模糊不住在边宽上
// （配对边宽三条臂都一样），住在**面内细节**里。「这块屏幕**该有多少微对比**」这件事此前只有一份
// 一次性 Python 脚手架能量（`/tmp/opencode/p2_detail/detail.py`），它有三条搬不进仓库的性质：
//   ① 只能全屏一个掩膜（判据要求「按区域」——湿滑面 / 白墙 / 影区各自的细节量不同，混在一起
//      平均 = 把「白墙糊了」和「湿面本来就平」读成同一个数）；
//   ② 每次在 /tmp 里重写一份（skill `kdx-diag` 点名的病）；
//   ③ 没有任何自检（Python 侧的五条自证写在脚本的 print 里，跑不过就静默出数）。
// 本层答的是一件与任何具体仪器无关的事：**给一张已有网格上的亮度图 + 一个几何掩膜，出三个数**。
// 输入/输出全是 `cv::Mat`，不读盘、不解析 `.bin`、不启引擎 ⟹ 下一轮的 `regions` 子命令、闭式
// 自检、以及将来任何一台按区域量细节的仪器都吃同一份实现。**改这里的原因永远是「口径变了」，
// 与「哪台仪器要出表」无关** —— 这就是这条缝成立的判据（两族改动的 diff 不互相淹）。
//
// ## 🔴 口径唯一来源 = 参考实现（逐字照搬，**本层禁止改进**）
//
// 抄的对象是**自己人先前写的一次性脚手架**（无第三方许可证问题），它的口径就是判据本体：
//   · 带通与相对对比：`/tmp/opencode/p2_detail/detail.py` 文件头「量具定义」第 2–3 条
//     + `smooth_r` / `box_h` / `box_v` / `despike_2x2` / `detail` 的函数体；
//   · 中值 / 块标准差 / 过顶常量：`/tmp/opencode/p0_raw/analyze.py` 的 `median3` /
//     `block_std` / `pct` / `TOP`。
// 两份都在 /tmp（会被清），所以**本文件是这套口径在仓库里的唯一承载**，函数体旁的出处注释
// 就是它的出生证明。对账读数（C++ vs Python 同图同掩膜）→ `git:docs/还债实测数据.md` 的相应小节
// 与本层自检 `selftest_regions.cpp`。
//
// ⚠ **两处「看着像改进、其实是抄错」的坑，已经踩在代码里，改之前先读懂**：
//   1. `DCR_rms` 的分母是 `|meanDC| + 1e-6`，**不是** `|meanDC|`（detail.py 的 `EPS`）：
//      纯黑面上 `meanDC = 0`，少这一项会把「无从归一」读成 `inf`，而 `inf` 在表里会被下游
//      当成「极大细节」而不是「这个数没定义」。
//   2. 分位下标 = `round(q·(n−1))`（`analyze.py: pct`，Python 的 `round` 是**银行家舍入**），
//      **不等于** 本仓 `percentileOf` 的 `floor(p·n)`。实测差异长这样（同一张图、把 `pctRef`
//      换成 `floor(p·n)` 之后与 Python 对拍）：`DCR_med`（n=921600）**恰好不动**（两种口径撞在
//      同一个名次上），而 `blockStd` 的 p99（只有 880 块）偏 **1.86%**、`firefly` 的 p999 偏
//      **2.8e-5** ⟹ 差别出现在**样本少的那一列**，不是中位数那一列。所以本层自带 `pctRef`：
//      不是不守「一个算子只许一份」，是**这两把尺子本来就不同刻度**（同一条理由见 `imgqa.h`
//      给 `percentile100` 写的那段）。把 `pctRef` 换成 `percentileOf` **不会**让本层自检变红
//      （实测 0 条红）——它是自检的已知盲区，只有对拍抓得住（→ `selftest_regions.cpp` 头注）。
//
// ## 域与网格（谁负责，谁不猜）
//
// · **域** = 线性辐亮度域的 Rec.709 luma（`.bin` 判据本体那条链算出来的），**不是** 8-bit 字节域。
//   本层不做任何色彩/编码转换，也不假设值在 [0,1]：`fireflyMetric` 的阈值 1/2/4/16 就是线性域的数。
// · **网格** = 调用方传进来的那张图**自己的**网格。半径按本图像素给，本层**不猜**全分辨率还是半
//   分辨率：detail.py 的两套档 = 全分辨率 `(1,4)`、半分辨率 `(1,2)`（自有 λ ×2 = 全分辨率当量
//   像素），**两列绝对值不可比**，跨表衔接必须先把半分辨率图重采样到全分辨率网格再重算。
//   ⟹ 「挑哪一档半径」是调用方（下一轮的 `regions`）的职责，本层只保证「给什么半径算什么」。
//
// ## 极性（读数往哪边走算「更好」；每条都有自检钉着）
//
//   · `dcrMetric`     **越大 = 面内细节越多**（越小 = 被抹平）。它不是「画质」：对噪声近似不敏感
//     （判据见 `selftest_regions.cpp` 第 2 条），所以「更清晰」与「更噪」分得开——前提是噪声列
//     同表在场。**单独一条 DCR 上升不构成「更好」**。
//   · `blockStdMetric` **越大 = 低频结构噪声/斑驳越多**（越小 = 越平）。⚠ 它的极性**不单独成立**：
//     抹过头也让它变小，而那是缺陷。它必须与 `dcrMetric` 并排读（「更平且细节没掉」才是改善，
//     「更平且细节也掉」是糊）——这就是 detail.py 把「每张表都必须带噪声列」写进注释的原因。
//   · `fireflyMetric` 全部字段**单调越坏**（0 = 本图无火点）。
//
// ## 绝对刻度（不靠「比上一版好看」也能定性；逐条在自检里有闭式或实测锚）
//
//   · `dcrMetric`：常数图 → **≈0 但不是逐位 0**（带通把直流整级湮灭；实测残差 `rms = 3.0e-15`、
//     `med = 0`——盒平滑走前缀和，常数累加 `win` 次再相减会留下 1e-17 量级的浮点残渣，而带通
//     吃的正是这种量级。参考实现同形，**别把它当 bug 去"修"**）。同一张图再糊一刀 → 严格变小。
//     实测量级（**全屏**掩膜、1280×720 交付档 `raw_rtgi_diffuse_full.bin`、`double` 输入的 luma、
//     去脉冲走交付档 `median3+2x2`；2026-11-16 与 Python 对拍同一张图跑出来的，非推算）：
//       全分辨率档 `(1,4)p2` → `DCR_rms = 0.18374`、`DCR_med = 0.040289`
//       伴生粗一档 `(2,4)p2` → `DCR_rms = 0.10941`、`DCR_med = 0.026303`
//       半分辨率档 `(1,2)p2` → `DCR_rms = 0.085665`、`DCR_med = 0.013642`（**这张图本就是全分辨率
//       网格**，所以最后一列是「拿错尺子」的样子，不是可用读数——它同时就是自检第 5 条的形状）
//     ⚠ 这些数**只在「全屏掩膜 + 本图网格 + 对应半径档 + 2 遍盒」这一组参数下成立**，换任何一格
//     都不可比（detail.py 的 `mask_sensitivity` 实测：掩膜膨胀 1px 就让同一个数动 31%）。
//   · 输入精度也是刻度的一部分（同上对拍，同一张图）：luma 以 `CV_64FC1` 进来 ⟹ 与 Python 的
//     最大相对误差 **4.8e-15**；以 `CV_32FC1`（引擎回读的实际精度）进来 ⟹ 涨到 **2.7e-7**
//     ——仍在 1e-6 预算内，但只剩 4 倍余量。⟹ 要拿本层做逐位对账时**喂 double 图**；
//     要判「这区域糊没糊」（读数差 5% 量级）时 float 完全够。
//   · `blockStdMetric`：加性零均值噪声幅度 σ → 块 std ≈ σ（32×32=1024 样本，估计的相对抖动
//     ≈ 1/√(2n) ≈ 2.2%，闭式）；常数图 → **恰 0**。
//   · `fireflyMetric`：单个幅度 A 的孤立亮像素 ⟹ `over1/over2/over4` 各按 A 的档数**恰** 0/1，
//     闭式；无脉冲合成图 → 四个计数全 0 且 max = 图的最大亮度。
//
// ## 变异红线（哪个变异让本层红；逐条实跑读数 → `selftest_regions.cpp`）
//
//   · 盒平滑的边缘处理从「夹紧」换成「零填」→ 已知模糊档的单调性与对拍同时红（夹紧是参考口径，
//     零填会把图外当黑，band 在图边造出假细节）；
//   · 盒平滑少跑一遍（`passes` 2→1）→ 与参考的对拍红（帐篷核 vs 单盒，通带不同）；
//   · 半径档从 `(1,4)` 换成半分辨率的 `(1,2)` 而调用方没换网格 → 跨网格那条自检红（读数
//     几乎不变 = 参数没生效的形态，正是这一条要抓的）；
//   · `darkFloor` 忘乘 `meanDC`（变成绝对地板）→ 暗区用例红：暗面上分母被放大 ⟹ `DCR_med` 被
//     压到接近 0，看起来「糊得理所当然」；
//   · `blockStd` 的 50% 覆盖门写成「块内任一像素在掩膜内」→ 边缘带用例红（掩膜外 31 行垃圾被
//     算进低频噪声列）；
//   · 空掩膜给 0 当读数（而不是 NaN + `maskPx = 0`）→ 第 4 条自检红（0 会被读成「零细节」的结论）。
//
#include <cstdint>
#include <limits>

#include <opencv2/core.hpp>

namespace Knodax::imgqa {

/// 引擎 PNG 那把尺子的顶 = `analyze.py: TOP`（与 `capture_sink:pixel` 的 `kRawVizTop` 同值）。
inline constexpr double kFireflyTop = 16.0;
/// `DCR_rms` 分母里的加法项 = `detail.py: EPS`（纯黑面的「无从归一」守卫，见头注坑 1）。
inline constexpr double kDcrEps = 1e-6;
/// 低于这个像素数的区域**不出数**（`median` 与 p99 在几十样本上是彩票：16 像素的区域的
/// `DCR_med` 在相邻两块 4×4 之间能差 3 倍，而表里那格照样是个像样的小数）。
/// 取值 = 一个 32×32 块的 1/16；判据形态见 `selftest_regions.cpp` 第 ④ 组（含「阈值下界成立」
/// 的反向用例：放大到恰 `kRegionMinPx` 就必须能出数）。
inline constexpr int64_t kRegionMinPx = 64;

/// 去脉冲那一级 = 参考实现的 `despiked(luma, stages)`，档位照 `detail.py: DESPIKE` 枚举。
/// 为什么做成参数而不是写死：detail.py 自己就并排跑「仅中值」与「中值+2×2」两档做敏感性检验
/// （`noise_pair` 的 `delta_median3_*` / `delta_median3+2x2_*` 两套列），写死就把这条检验做不了了。
enum class DespikeStage {
    None,            ///< 直通（只用来给自检当「去脉冲这一级到底吃掉多少」的对照）
    Median3,         ///< 3×3 中值（`analyze.py: median3`）：λ=3–4 的周期整周期湮灭
    Median3Then2x2,  ///< 中值 → 2×2 均值 = `detail.py: DESPIKE` 的**交付档**（把自有 λ=2 钉成恒等零）
};

/// `dcrMetric` 的口径参数（半径按**本图像素**；网格由调用方负责，见头注「域与网格」）。
struct DcrParams {
    int rSmall = 1;         ///< 带通下沿半径 r_s（`band = S(d,r_s) − S(d,r_b)`，> r_b）
    int rBig = 4;           ///< 带通上沿 / 归一分母的半径 r_b
    int passes = 2;         ///< 盒平滑跑几遍（2 = 帐篷核；`detail.py: PASSES`）
    double darkFloor = 0.02;  ///< 暗区地板 δ（相对 meanDC；`detail.py: DELTA`）
};

/// 细节保真度读数。**空 / 太小掩膜 → rms = med = NaN 且 maskPx 如实**（见 `dcrMetric` 头注）。
/// 🔴 默认值刻意是 NaN 而不是 0：**「还没算」与「算出来是 0」在表里必须长得不一样**
/// （`BlockStdResult` / `FireflyResult` 同一条，下面两个结构体的默认值也是 NaN）。
struct DcrResult {
    double rms = std::numeric_limits<double>::quiet_NaN();  ///< `sqrt(mean_mask band²) / (|mean_mask S(d,r_b)| + 1e-6)`
    double med = std::numeric_limits<double>::quiet_NaN();  ///< `median_mask |band| / max(|S(d,r_b)|, δ·|meanDC|)`（逐像素分母）
    int64_t maskPx = 0;    ///< 参与统计的像素数（0 = 掩膜空；上层据此判「不可判」）
    /// 「这个区域的样本数够不够出数」= `maskPx >= kRegionMinPx`。
    /// 🔴 **不是** `maskPx > 0`：区域太小（比如 4×4）时 `maskPx` 如实报 16 而出不了数，
    /// 写成 `> 0` 会让上层拿着一对 NaN 继续往下算（`BlockStdResult` / `FireflyResult` 的
    /// `measurable()` 没有这条：它们的样本集合就是块 / 有限像素，空集合已经等价于不可判）。
    [[nodiscard]] bool measurable() const { return maskPx >= kRegionMinPx; }
};

/// 低频结构噪声读数（32×32 块；只有覆盖够的块进统计）。`blocks = 0` ⟹ 三个统计量全 NaN。
struct BlockStdResult {
    double mean = std::numeric_limits<double>::quiet_NaN();  ///< 块内总体标准差的均值
    double p99 = std::numeric_limits<double>::quiet_NaN();   ///< 块 std 的 p99（下标口径 = `pctRef`，与参考实现同一把）
    double max = std::numeric_limits<double>::quiet_NaN();   ///< 块 std 的最大（最脏的那一块）
    int64_t blocks = 0;    ///< 计入的块数（0 = 区域太小 ⟹ 不可判，不是「噪声为 0」）
    [[nodiscard]] bool measurable() const { return blocks > 0; }
};

/// 火点读数（线性辐亮度域）。全部字段**单调越坏**；`samples = 0` ⟹ `p999 = max = NaN`。
struct FireflyResult {
    double p999 = std::numeric_limits<double>::quiet_NaN();  ///< 掩膜内有限样本的 p99.9（`analyze.py: stats` 的 `p99_9` 口径）
    double max = std::numeric_limits<double>::quiet_NaN();   ///< 掩膜内有限样本的最大
    int64_t over1 = 0;     ///< luma > 1 的像素数
    int64_t over2 = 0;     ///< luma > 2 的像素数
    int64_t over4 = 0;     ///< luma > 4 的像素数
    int64_t overTop = 0;   ///< luma > `kFireflyTop`（= 引擎 PNG 那把尺子的顶）的像素数
    int64_t nonFinite = 0; ///< 被剔除的 NaN/Inf 像素数（**剔除而不是当 0**，见 `fireflyMetric`）
    int64_t samples = 0;   ///< 参与统计的有限像素数
    [[nodiscard]] bool measurable() const { return samples > 0; }
};

/**
 * 3×3 中值（= `analyze.py: median3`，照抄）。**边界处理 = 边框一圈原样保留**：
 * 参考实现 `out = list(luma)` 后只重写 `1 ≤ y < h−1`、`1 ≤ x < w−1`，**不是**复制/夹紧边框。
 * 这条不是可有可无的细节：`cv::medianBlur(BORDER_REPLICATE)` 会把边框也算中值，于是图边一圈
 * 被拉平，而带通正好吃「局部起伏」——那一圈会变成 band 的系统性缺口（对拍红）。
 * 输入 `CV_32FC1` 或 `CV_64FC1`，输出 `CV_64FC1`（理由见 `boxSmooth` 头注）。尺寸 <3 ⟹ 原样返回。
 */
[[nodiscard]] cv::Mat median3Despike(const cv::Mat& luma);

/// 2×2 均值（= `detail.py: despike_2x2`，照抄）：**夹紧**边框（与 `median3` 的「原样保留」**不同**，
/// 参考实现就是这样两级不对称），把「本图自有 λ=2」钉成与内容无关的恒等零。输出 `CV_64FC1`。
[[nodiscard]] cv::Mat despike2x2(const cv::Mat& src);

/// 按 `stage` 串起上面两级（= `detail.py: despiked`）。输入 `CV_32FC1`/`CV_64FC1` → 输出 `CV_64FC1`。
[[nodiscard]] cv::Mat despiked(const cv::Mat& luma, DespikeStage stage);

/**
 * `S(d, r)` = 可分离盒式平滑跑 `passes` 遍（= `detail.py: smooth_r`，照抄）。
 * `r <= 0` 或 `passes <= 0` ⟹ 直通（参考实现的频响标定参考也走这一份实现）。
 * 边缘 = **夹紧**（`box_h` 的 `row[:1]*r + row + row[-1:]*r`，即不引入图外数据）。
 * 全程在 `double` 里累加，且**返回 `CV_64FC1`**：参考实现是 Python float（= double），在 `float`
 * 里中转一次会在被量的 band 上留下 ~7e-7 的相对误差——正好吃掉 1e-6 对拍预算的大半，
 * 于是「对拍绿」不再说明口径对上了。尺寸不符 / 非单通道浮点 = **抛**（不是回原图）。
 */
[[nodiscard]] cv::Mat boxSmooth(const cv::Mat& src, int radius, int passes);

/**
 * 细节保真度 `DCR`（口径 = 文件头 + `detail.py: detail`）。**不去脉冲**版：吃已经 `despiked` 过的
 * 图，自检与「同一张去脉冲图换半径档」的用例走这一条，避免重复算中值。
 * 极性与绝对刻度 → 文件头。`mask` 空 ⟹ 全屏；尺寸与 `d` 不符 ⟹ 抛。
 * 🔴 `maskPx < kRegionMinPx` ⟹ `rms = med = NaN` + `maskPx` **如实**返回（**绝不给 0 当读数**：
 * 0 会被读成「这个区域零细节」这个结论，而真相是「样本不够，无从判」）。
 */
[[nodiscard]] DcrResult dcrOnDespiked(const cv::Mat& d, const cv::Mat& mask, const DcrParams& p);

/// 便捷入口：`dcrOnDespiked(despiked(luma, stage), mask, p)`。默认档 = 参考实现的交付档
/// `DESPIKE = ("median3", "2x2")`（不是「只中值」——detail.py 的表与锚点全跑在默认档上）。
[[nodiscard]] DcrResult dcrMetric(const cv::Mat& luma, const cv::Mat& mask, const DcrParams& p,
    DespikeStage stage = DespikeStage::Median3Then2x2);

// ─────────────── 每帧一次的派生场（把全图滤波从区域循环里搬出来）───────────────
//
// 为什么要这一层（**不是**性能口味，是「同一张图的同一组滤波被重算多少遍」）：本层的三个算子
// 内部都要对**整张图**做中值去脉冲 + 两次可分离盒平滑（或整张图的块统计），而 `regions` 那两张表
// 是**逐区域**调它们的：静态 26 区域 × 3 阶梯 = 156 次全图滤波，动态 33 行 × 15 区域 = 495 次。
// 滤波结果与掩膜无关 ⟹ 那些重复是纯粹的浪费，而它同时是「口径有几份」的隐患（同一张图的带通
// 在场 N 份，只是碰巧逐位相同）。
//
// 🔴 所以这条缝的定义性约束：**下面每个 `*From*` 就是原算子去掉滤波之后的那半截**，
// 原来的公共入口（`dcrMetric` / `dcrOnDespiked` / `blockStdMetric` / `fireflyMetric`）现在是
// 「建场 + 聚合一次」的薄壳。**一条实现，两个调用面**——不许出现「另一条快路径」。
// 位级等价的判据不在这里写数字，在 `selftest_regions.cpp`（逐区域对拍老入口 vs 新场路径）
// 与两张表的 JSON 逐字节比对里。
//
// ⚠ 场**不存** `band`（只存 `lo`/`hi`）：`rms` 的分子在 `long double` 里做 `a−b` 再平方，
// 而 `double` 的 `a−b` 是**舍入过**的（Sterbenz 只覆盖相近的两个数）。先算成 `band` 图再平方
// 会在最后一位上分开，那不是「差不多」，那是换口径。
//
/// 一帧在给定 DCR 参数下的带通两端（**每帧每阶梯各一份**，区域只做掩膜内聚合）。
/// 两张图都是 `CV_64FC1`、连续、与输入同尺寸。
struct DcrField {
    cv::Mat lo;       ///< `S(d, rSmall)`（`boxSmooth` 的产物）
    cv::Mat hi;       ///< `S(d, rBig)` = 归一分母那一支
    DcrParams params; ///< 聚合时要的 `darkFloor`（半径/遍数已经吃进图里了）
};

/// 从**去脉冲后**的图建场（= `dcrOnDespiked` 里滤波那半截；参数非法在这里就抛，与原入口同一条
/// 守卫同一句文案 ⟹ 老用例照样红）。
[[nodiscard]] DcrField makeDcrField(const cv::Mat& despiked, const DcrParams& p);

/// 从原始 luma 建场（`despiked(luma, stage)` + `makeDcrField`）。
[[nodiscard]] DcrField makeDcrFieldFromLuma(
    const cv::Mat& luma, const DcrParams& p, DespikeStage stage = DespikeStage::Median3Then2x2);

/// 场 + 掩膜 → `DcrResult`（`dcrOnDespiked` 去掉滤波之后的那半截，逐字同序）。
[[nodiscard]] DcrResult dcrFromField(const DcrField& f, const cv::Mat& mask);

/// 一帧的 32×32（`block`×`block`）块标准差网格：**整张图**一次算完，与掩膜无关。
/// 网格只含**完整**块（右/下不足一块丢掉，`analyze.py: block_std` 的 `range(0, h−bs+1, bs)`），
/// 所以尺寸是 `floor(rows/block) × floor(cols/block)`；`px` 存原图尺寸，聚合时用它把掩膜
/// 与网格对上（覆盖门仍是「块内 ≥50% 像素在掩膜内」，逐块扫像素的口径不变）。
struct BlockStdField {
    cv::Mat grid;      ///< `CV_64FC1`，行优先的块 std
    int block = 32;    ///< 块边长（原图像素）
    cv::Size px { 0, 0 }; ///< 建场那张图的尺寸（覆盖门要用掩膜在同一位置扫一遍）
};

[[nodiscard]] BlockStdField makeBlockStdField(const cv::Mat& luma, int block = 32);

/// 场 + 掩膜 → `BlockStdResult`（覆盖门与 mean/p99/max 的口径与 `blockStdMetric` 同一条）。
[[nodiscard]] BlockStdResult blockStdFromField(const BlockStdField& f, const cv::Mat& mask);

/// luma 的 `CV_64FC1` 连续副本（= 三个算子各自开头那句 `toDouble`）。火点那一族只吃它，
/// 所以「每帧一次」在这里省掉的是**每区域一次 7 MB 的升精度拷贝**。
[[nodiscard]] cv::Mat toLuma64(const cv::Mat& luma);

/// `toLuma64` 的产物 + 掩膜 → `FireflyResult`（与 `fireflyMetric` 同一条遍历）。
[[nodiscard]] FireflyResult fireflyOnLuma64(const cv::Mat& luma64, const cv::Mat& mask);

/**
 * 低频结构噪声（= `analyze.py: block_std` + 本层的**区域**门）。块网格 = 32 步进的整块，
 * **右/下不足一块的直接丢掉**（照 `range(0, h-bs+1, bs)`，不补边）。
 * 区域门 = 「块内 ≥50% 像素落在 `mask` 内」才计入，而**标准差仍按整块 1024 像素算**（参考口径
 * 里没有掩膜，块内是全块统计；把统计也限制在掩膜内 = 换口径，跨表不可比）。
 * `blocks == 0` ⟹ mean/p99/max = NaN（不可判，见 `BlockStdResult`）。
 */
[[nodiscard]] BlockStdResult blockStdMetric(const cv::Mat& luma, const cv::Mat& mask, int block = 32);

/**
 * 火点列（阈值与分位口径 = `analyze.py: stats` / `TOP`，改成**只数掩膜内**）。
 * NaN/Inf = **剔除并计数**（`nonFinite`），不当 0：`load_bin` 那一步把非有限换成了 0 是为了统计
 * 不炸，而「这张图有没有 NaN」本身就是它要报的事——本层收到的是已经解码的图，只能自己数。
 * `samples == 0` ⟹ `p999 = max = NaN`（四个计数仍是实数 0：它们本来就是计数）。
 */
[[nodiscard]] FireflyResult fireflyMetric(const cv::Mat& luma, const cv::Mat& mask);

}  // namespace Knodax::imgqa
