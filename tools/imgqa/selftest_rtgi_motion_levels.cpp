// selftest_rtgi_motion_levels.cpp —— `rtgi-motion` 本轮新加的**两个读数算子**的闭式自检
// （被测层 = `rtgi_motion_metric.cpp` 里的 `rtgiMotionLumaDistribution` 与
// `rtgiMotionSpikeProminence`；缝与被测层一致，所以与 `selftest_rtgi_motion.cpp` 分文件：
// 后者已 413 代码行，本轮再塞 60+ 条断言就贴上 500 红线，而两段的被测算子、失效形态、
// 改动原因都不同轴）。
//
// 入口 `checkRtgiMotionLevelsAll` 挂在 `checkRtgiMotionAll` 体内（`cmdSelftest` 已正好 120
// 代码行上限；先例 = `checkRtgiDollyAll` / `checkRtgiGatesAll`）。全部闭式、不读图、不启引擎。
//
// ## 断言与立命点
//   ① 亮度分布的**刻度**：一张手算得出的四像素图（{0, 100, 200, 254}）把 mean / p50 / p95 /
//      削顶 / 压黑 五格全钉在闭式值上。为什么必须是这四格数：p50 与 p95 用的是同一个
//      `percentileOf` 的 `p·n` 下标口径，n=4 时 `floor(0.5·4)=2` 与 `floor(0.95·4)=3` 分别落在
//      第 3、第 4 个升序样本上 —— 换成「插值分位」或「max」这两种常见写错的形态，这两格立刻红。
//      削顶阈值取 ≥254（不是 ==255）、压黑取 ==0：两格各 0.25 钉死它。
//   ② 逐帧再对帧取均值的口径（**不是**池化）：两张不同的图 → 每格恰是两帧读数的算术平均。
//      这条钉的是「表里那句 `N 帧逐帧统计的均值`」与代码做的是同一件事。
//   ③ 尖峰突出度的**分母纪律**：本底（中位数）≤ 0 时 `prominence` 与 `spikes` 一律无定义
//      （NaN / −1）。反向用例 `{0,0,0,5}`：峰值 5 而本底 0 —— 若实现做 5/0 或假装本底=1，
//      会得出一条「突出度很高」的读数，而那张图其实是「附件整幅没内容」。
//   ④ 尖峰计数的两侧：`{1×9, 10}` → 本底 1、突出度 10、≥1.8× 本底的帧数**恰 1**（不是 9 ——
//      把阈值写成 `>` 峰值那格仍红，但写成 `x ≥ baseline` 会把平静帧全数进去）。
//      同值序列 `{4,4,4,4}` → 突出度恰 1.0、spikes 恰 0（「没有尖峰」与「无从判」是两件事）。
//   ⑤ NaN 剔除：首帧无前帧 / 空带帧都是 NaN，必须**先剔后统计**（不剔则中位数被 NaN 抢位，
//      突出度变 NaN，而表里那一格会与「无从判」长得一模一样）。
//   ⑥ 守卫式抛：空序列（没采到图 ≠ 一帧全黑的分布）；factor ≤ 1（`x ≥ 1×本底` 把每帧都算尖峰，
//      那条读数就没有内容 —— 参数伪装成口径必须挡）。
//
// ## 变异红线（哪个变异让我红）
//   · `rtgiMotionLumaDistribution` 改成跨帧池化（把 frames 累加成像素数）→ ② 红。
//   · p50/p95 换成插值分位或 `v.back()` → ① 红。
//   · 削顶阈值 ≥254 改成 ==255 / 压黑改成 ≤1 → ① 红。
//   · `rtgiMotionSpikeProminence` 去掉 `defined()` 判据（做 0÷0）→ ③ 红。
//   · 尖峰阈值 `x >= factor*baseline` 改成 `x >= baseline` 或 `x > peak` → ④ 红。
//   · NaN 不剔除（`v.push_back(x)` 无条件）→ ⑤ 红。
//   · factor 校验删掉 → ⑥ 红。
#include "selftest.h"

#include "rtgi_motion_metric.h"

#include <cmath>
#include <opencv2/core.hpp>

namespace Knodax::imgqa {
namespace {

/// 一行像素的 CV_64FC1 图（字节域 luma 就是 double 装的整数值 ⟹ 断言全落恰值）。
[[nodiscard]] cv::Mat rowLuma(const std::vector<double>& xs)
{
    cv::Mat m(1, static_cast<int>(xs.size()), CV_64FC1);
    for (size_t i = 0; i < xs.size(); ++i)
        m.at<double>(0, static_cast<int>(i)) = xs[i];
    return m;
}

/// ①② 亮度分布的刻度与「逐帧再对帧取均值」口径。
void checkLevelsLumaDistribution(Checker& c)
{
    // ── ① 四像素闭式图：升序就是 {0,100,200,254}，n=4 ⟹ p50 取 idx 2、p95 取 idx 3 ──
    {
        const cv::Mat one = rowLuma({254.0, 0.0, 200.0, 100.0});  // 故意乱序：算子自己排序
        const RtgiLumaDistribution d = rtgiMotionLumaDistribution({ one });
        c.chk("亮度分布·mean 恰 138.5（四格算术平均，与分位同一次遍历）",
            d.mean == 138.5, std::to_string(d.mean));
        c.chk("亮度分布·p50 恰 200 = 升序第 3 个样本（`percentileOf` 的 `p·n` 下标口径；"
              "插值分位会给出 150）",
            d.p50 == 200.0, std::to_string(d.p50));
        c.chk("亮度分布·p95 恰 254 = 升序第 4 个样本（不是「max」也不是「mean+2σ」）",
            d.p95 == 254.0, std::to_string(d.p95));
        c.chk("亮度分布·削顶占比恰 0.25（阈值 **≥254**：254 已在 sRGB 饱和段）",
            d.clipHi == 0.25, std::to_string(d.clipHi));
        c.chk("亮度分布·压黑占比恰 0.25（阈值 **==0**，不含 1：暗部量化另算）",
            d.clipLo == 0.25, std::to_string(d.clipLo));
        c.chk("亮度分布·frames 数 = 帧数（不是像素数——池化会把它读成 4）",
            d.frames == 1, std::to_string(d.frames));
    }
    // ── ② 逐帧算完再对帧取算术均值（口径本体，表头那句话的机器形态）────────────────
    {
        const cv::Mat a = rowLuma({0.0, 0.0, 0.0, 0.0});    // 全黑帧：p50=p95=0、压黑 1.0
        const cv::Mat b = rowLuma({100.0, 100.0, 100.0, 254.0});  // p50=100 p95=254 削顶 0.25
        const RtgiLumaDistribution d = rtgiMotionLumaDistribution({ a, b });
        // 手算：mean = (0 + 138.5)/2 = 69.25｜p50 = (0 + 100)/2 = 50｜p95 = (0 + 254)/2 = 127
        c.chk("亮度分布·两帧 ⟹ 每格 = 两帧读数的算术平均（不是把 8 个像素池化再取分位）",
            d.mean == 69.25 && d.p50 == 50.0 && d.p95 == 127.0,
            "mean=" + std::to_string(d.mean) + " p50=" + std::to_string(d.p50)
                + " p95=" + std::to_string(d.p95));
        c.chk("亮度分布·削顶/压黑同样按帧平均（全黑帧压黑 1.0 + 另一帧 0.0 ⟹ 恰 0.5）",
            d.clipLo == 0.5 && d.clipHi == 0.125,
            "lo=" + std::to_string(d.clipLo) + " hi=" + std::to_string(d.clipHi));
    }
    // ── ⑥ 空序列 = 抛（没采到图 ≠ 采到一张全黑的分布）──────────────────────────────
    c.chk("亮度分布·空序列 → 抛（`/shotburst` 没交回文件不能被读成「分布全零」）",
        throwsStd([&] { (void)rtgiMotionLumaDistribution({}); }));
}

/// ③④⑤⑥ 尖峰突出度：分母纪律 + 计数两侧 + NaN 剔除。
void checkLevelsSpikeProminence(Checker& c)
{
    // ── ④ 一条尖峰：本底 1、峰值 10、≥1.8× 本底的帧数恰 1 ──────────────────────────
    {
        const std::vector<double> xs(9, 1.0);
        std::vector<double> v = xs;
        v.push_back(10.0);
        const RtgiSpikeProminence p = rtgiMotionSpikeProminence(v);
        c.chk("尖峰·{1×9, 10} → 本底恰 1、峰值恰 10、max/median 恰 10",
            p.baseline == 1.0 && p.peak == 10.0 && p.prominence == 10.0,
            "base=" + std::to_string(p.baseline) + " max=" + std::to_string(p.peak));
        c.chk("尖峰·≥1.8× 本底的帧数**恰 1**（写成 `x ≥ baseline` 会把 9 帧平静帧全数进去，"
              "而那条读数正是「闪烁帧数」）",
            p.spikes == 1, std::to_string(p.spikes));
        c.chk("尖峰·samples = 10（样本数 = 参与统计的帧数，不是像素数）", p.samples == 10,
            std::to_string(p.samples));
    }
    // ── ④ 的另一边：同值序列 = 「没有尖峰」，不是「无从判」──────────────────────────
    {
        const RtgiSpikeProminence p = rtgiMotionSpikeProminence({ 4.0, 4.0, 4.0, 4.0 });
        c.chk("尖峰·全同值 → max/median 恰 1.0、spikes 恰 0、defined() 为真"
              "（「没有尖峰」与「无从判」两件事）",
            p.prominence == 1.0 && p.spikes == 0 && p.defined(),
            "prom=" + std::to_string(p.prominence) + " spikes=" + std::to_string(p.spikes));
    }
    // ── ③ 分母纪律：本底为 0 时不许编出比值 ─────────────────────────────────────────
    {
        const RtgiSpikeProminence p = rtgiMotionSpikeProminence({ 0.0, 0.0, 0.0, 5.0 });
        c.chk("尖峰·本底 0（附件整幅没内容 + 一处亮点）→ 比值 NaN 且 spikes = −1（无从判）；"
              "5/0 或假装本底=1 都会凭空造出一条「突出度很高」",
            std::isnan(p.prominence) && p.spikes == -1 && !p.defined(),
            "prom=" + std::to_string(p.prominence) + " spikes=" + std::to_string(p.spikes));
        c.chk("尖峰·本底 0 时 peak 仍然照实报（读得出「有一帧亮了」，只是比不了）",
            p.peak == 5.0 && p.samples == 4, std::to_string(p.peak));
    }
    // ── ⑤ NaN 先剔后统计（首帧无前帧 / 空带帧都是 NaN）──────────────────────────────
    {
        const double nan = kRtgiMotionNaN;
        const RtgiSpikeProminence p = rtgiMotionSpikeProminence({ nan, nan, 2.0, 4.0, 4.0 });
        c.chk("尖峰·NaN 先剔除后统计（不剔则中位数被 NaN 抢位 ⟹ 整格 NaN，与「无从判」同形）"
              "：升序 {2,4,4} → 本底 4、峰值 4、比值恰 1、尖峰 0",
            p.samples == 3 && p.baseline == 4.0 && p.prominence == 1.0 && p.spikes == 0,
            "n=" + std::to_string(p.samples) + " base=" + std::to_string(p.baseline)
                + " spikes=" + std::to_string(p.spikes));
        const RtgiSpikeProminence all = rtgiMotionSpikeProminence({ nan, nan });
        c.chk("尖峰·全 NaN（首帧 + 空带帧的合法形态）→ 四个读数全 NaN、spikes=−1、samples=0，"
              "不抛也不假装 0",
            all.samples == 0 && all.spikes == -1 && std::isnan(all.baseline)
                && std::isnan(all.peak));
    }
    // ── ⑥ factor ≤ 1 = 参数伪装成口径（每帧都会被判成尖峰）──────────────────────────
    c.chk("尖峰·factor ≤ 1 被拒（`x ≥ 1×本底` 把平静帧全数进去，那条读数就没有内容）",
        throwsStd([&] { (void)rtgiMotionSpikeProminence({ 1.0, 1.0 }, 1.0); }));
}

}  // namespace

void checkRtgiMotionLevelsAll(Checker& c)
{
    checkLevelsLumaDistribution(c);
    checkLevelsSpikeProminence(c);
}

}  // namespace Knodax::imgqa
