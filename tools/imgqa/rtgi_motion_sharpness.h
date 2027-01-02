#ifndef KDX_IMGQA_RTGI_MOTION_SHARPNESS_H
#define KDX_IMGQA_RTGI_MOTION_SHARPNESS_H
// rtgi_motion_sharpness.h —— `imgqa rtgi-motion` 的**边宽列**（10–90% 上升宽度）：
// 采样窗口口径 + 逐帧剖面度量 + 两臂配对。无引擎、无 IO、不打印（打印在
// `rtgi_motion_sharpness.cpp`，入口声明在 `rtgi_motion.h`）。
//
// ## 为什么这是一条缝（职责边界，不是「哪个文件有空位」）
// `rtgi_motion_metric.*` 装的是**字节域 luma 上的帧序列统计**（均值亮度 / 空间噪声 / 时域残差 /
// 边缘带 / A-B 对比 / 尖峰突出度）——那一层的答案对象是「这一臂的帧序列稳不稳」。本层答的是
// 另一个问题：「**这条边还有几个像素宽**」，它的输入不是整帧而是**一个固定窗口**，它的失败
// 形态不是「空带」而是五类剖面级不可测。把两层放一个文件里，改采样窗口的那次 diff 会淹掉
// 改帧统计的那次 —— 而这两件事的改动原因从来不同轴。
// 触发点也如实写在这里（`--only style` 现算的代码行数）：`rtgi_motion_metric.cpp` 现 320，本层
// 238 ⟹ 合起来 558 已越过工具侧 500 代码行上限。
//
// ## 这一列存在的理由（用户口径，写死在这里免得下一轮又只报尖峰）
// 尖峰突出度奖励「相邻帧差小」，而**把画面糊掉**同样能做到 —— 只报尖峰，「改动变好了」可以被
// 「去噪更狠」伪造。边宽是那根反方向的秤砣：它只认「跨过一条真实边缘时电平要走过几个像素」。
// 🔴 **两列必须并排读**：单独看任何一列都能骗人（只看尖峰 → 糊；只看边宽 → 利但闪）。
//
// ## 数据源 = 8-bit PNG 字节域（不是线性 raw）——为什么这轮只能退到这条
// 理想答案是线性域 raw：`/readback` 那条通路（`kdx/frame/debug/debug_rpc_readback.cppm` +
// `FrameCapturer` 的 raw 槽）确实认 `rgba16_sfloat`，float 域没有削顶、没有 tonemap。但两件事
// 把它挡在本轮之外：
//  ① **名单是引擎侧常量**：`/readback` 只回读 `kRawReadbackCandidates`
//     （`kdx/base/core/raw_image.cppm`：ao / gbuffer_position / gbuffer_normal），端点注释明写
//     「只接受白名单里的 debug 附件名追加在末尾」（manifest 的**顺序**是 J1 判据）。
//     `rtgi_diffuse_full` 不在名单里 ⟹ 要它就得改引擎。
//  ② **raw 通路没有连拍**：`/readback` 一次请求 = 一帧结算，且与 `/shotburst` 抢同一个回读槽
//     （三者互斥、在途 409）。本量具的可复现性全押在绝对帧锚的连拍上（债-89），逐帧发
//     `/readback` 等于换一条采集时序去对一张锚点表。
// 补齐这条通路 = 改 RPC 协议 + 采集层（引擎侧），本轮边界是「只做工具」。
// ⟹ 走 PNG，并且**必须**带量化端点守卫：`EdgeRiseWidthSpec::guardQuantization`，平台中位数
// 贴 0（压黑）或贴 254（削顶）的剖面一律不可测。本轮实机读数支持这条守卫不是摆设：默认臂在
// `rtgi_diffuse_full` 上 削顶 13–15%、压黑 44–77%（逐帧，见 result.txt 的亮度分布行），
// 那种剖面上的 10–90% 分母已经是截出来的假值。
// ⚠ 口径边界（读跨臂对比时记住）：10%/90% 两个电平定义在**字节 luma 域**（本命令全篇的
// 比较域），不是线性光域。sRGB 编码是单调的 ⟹ 过零的**先后次序**不变，但**宽度值**会变
// （线性斜坡的例子：线性域宽度 = 0.8·W，字节域 = 0.777·W，差 3%）。同一列跨臂可比（两臂走
// 同一条编码），跨到线性域文献里的 10–90 数字则不可比。
//
// ## 采样窗口为什么**写死在代码里而不给 flag**
// 两臂比的是同一条边的过渡宽度，窗口就是这把尺子的刻度——能给 flag 调 = 能调到某一臂好看
// （先例 = `readback.h`「无 flag 是设计：配置目录、输出目录、帧号、阈值都是量具的组成部分，
// 能调 = 能调绿」）。窗口数值进表头回显与 `-h` 文本各一次，且有 `rtgiMotionSharpGeometryText()`
// 作为唯一出处 + 一条 selftest 把 `-h` 文本与常量对账，所以「魔数藏在代码里」在这里不成立。
#include <cstddef>
#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

#include "edge_profile_metric.h"
#include "rtgi_motion_metric.h"  // kRtgiMotionNaN（「无定义」的唯一记号，不开第二个）

namespace Knodax::imgqa {

/**
 * 边宽列的采样窗口（像素；在 1280×720 的采集面上标定）。
 *
 * 几何：被采的那条边是**竖直**长边 ⟹ 剖面沿 x（**垂直于边**），沿边方向（y）取若干行、
 * 每 `linesPerProfile` 行平均成一条剖面。🔴 绝不在剖面轴上平滑——那等于把被测量（过渡宽度）
 * 自己摊开（`shadow_edge_metric.h` 里 `vOffsets` 那条「沿 v 平均无偏，沿 s 平滑会把缘本身摊宽」
 * 的同一课）。这里平均的是**平行子线**（沿边方向），与那条纪律同侧。
 *
 * 边是哪条：交付机位（`configs/camera.lua` 的 position (1.1,0.75,1.05) → target
 * (0.14,0.12,0.02)）下，画面中央那栋双坡顶建筑**正立面与侧墙之间的转角竖直长边**——本轮在
 * 实机采集面上按「两侧平台中位数都落在 (0,254) 以内 + 过渡高 ≥ 12 LSB + 沿 y 连续 ≥250 行」
 * 三条筛出来的候选里唯一同时满足「长、直、两臂都可测」的一条（门洞/窗框的竖直缘都在这条线的
 * 同侧，但都更短、或一侧贴在削顶平台上）。
 * ⚠ 任务书原文写「用固定屏幕列，沿列取垂直剖面」；对**竖直**边而言沿列扫描是**平行于边**，
 * 结构上扫不到过渡（会全部落进「无梯度 / 平台窗退化」）。这里按几何把它读成「剖面垂直于边
 * （沿 x）+ 沿边方向（沿 y）平均压噪声」，其余口径（固定屏幕坐标、不随帧漂）逐字照办。
 */
struct RtgiMotionSharpWindow {
    int colCenter = 712;       ///< 边所在屏幕列（窗口中轴，回显与归因都用它）
    int halfCols = 18;         ///< 剖面半窗（样本数 = 2·halfCols + 1 = 37）
    int rowBegin = 320;        ///< 沿边方向第一行
    int rowEnd = 600;          ///< 沿边方向末行（不含）
    int linesPerProfile = 8;   ///< 每条剖面 = 沿边平均这么多行（(600−320)/8 = 35 条/帧）
};

/// 窗口标定时用的采集面尺寸。别的尺寸（半分辨率那几级 = 640×360）**不自动缩放**：缩放 = 用
/// 同一个名字（「边宽 px」）装两个刻度，跨臂/跨级读数会静默失去可比性。尺寸不符 ⟹
/// `rtgiMotionSharpSeries` **抛**（调用侧打成一行「本采集面不适用」），不出一个换了刻度的数。
inline constexpr int kRtgiMotionSharpDesignWidth = 1280;
inline constexpr int kRtgiMotionSharpDesignHeight = 720;

/// 边宽列的算子口径 = `EdgeRiseWidthSpec` 的默认值。起名字是为了让「改默认 = 改判据」在 diff
/// 里看得见，而不是散在各调用点的 `EdgeRiseWidthSpec{}` 里（那会把口径变成隐式的第二份）。
inline constexpr EdgeRiseWidthSpec kRtgiMotionRiseSpec {};

/// 失败分类的数组长度（`failureCounts` 的下标 = `EdgeRiseWidthFailure` 的枚举值）。
inline constexpr std::size_t kRtgiMotionSharpFailureKinds
    = static_cast<std::size_t>(EdgeRiseWidthFailure::kCount);

/// 一帧的边宽读数：逐条剖面各量各的，`widths[i]` 按**剖面序号**对齐（两臂配对就按这个下标配）；
/// 不可测的那条留 NaN（**不补 0**——「没测到」与「宽度为 0」是两件事，补 0 会把糊的报成利的）。
/// `meanPx` 在无一条可测时 = NaN（打印层出「—」）；失败按类别计数（可归因）。
struct RtgiMotionSharpFrame {
    std::vector<double> widths;             ///< 逐条剖面宽度；不可测 = NaN（下标 = 剖面序号）
    std::vector<int64_t> failureCounts;     ///< 按 `EdgeRiseWidthFailure` 计数（长度 = kinds）
    double meanPx = kRtgiMotionNaN;         ///< 可测宽度的均值（无一条可测 = NaN）
    int64_t measuredPx = 0;                 ///< 可测条数（总条数 = widths.size()）
    [[nodiscard]] bool empty() const { return widths.empty(); }
};

/// 一臂的边宽序列（逐帧 + 跨帧汇总）。
struct RtgiMotionSharpSeries {
    std::vector<RtgiMotionSharpFrame> frames;
    double crossMean = kRtgiMotionNaN;  ///< 逐帧均值的再平均（表里「跨帧平均」那一格）
    double crossP50 = kRtgiMotionNaN;   ///< 逐帧均值的中位数
    double crossP95 = kRtgiMotionNaN;   ///< 逐帧均值的 p95
    int64_t profiles = 0;               ///< 全 burst 剖面总数
    int64_t measuredPx = 0;             ///< 其中可测条数
    std::vector<int64_t> failureCounts; ///< 全 burst 按类别合计（长度 = kinds）
};

/**
 * 一臂的边宽序列（`lumas[k]` = 字节域 luma，CV_64FC1）。三格**抛**，其余不抛：
 * 帧序列为空（`/shotburst` 没交回图）、尺寸 ≠ 标定的 1280×720（窗口刻度不适用）、
 * 窗口越出画面（机位或采集面漂了）——三者都是「这批数根本没有」，不是「边糊」。
 * 单条剖面测不到**不抛**：那是这条边的性质，进 `failureCounts`，条数本身是交付物。
 */
[[nodiscard]] RtgiMotionSharpSeries rtgiMotionSharpSeries(
    const std::vector<cv::Mat>& lumas, const EdgeRiseWidthSpec& spec = kRtgiMotionRiseSpec,
    const RtgiMotionSharpWindow& win = {});

/**
 * 两臂边宽的**配对**读数（同一窗口、同一帧号、同一条剖面序号一一配对）。
 *
 * 🔴 为什么不能各报各的中位数再比：两臂的**可测集合不一样**——更糊的那一臂有更多剖面撞上
 * 「过渡过浅 / 过零点不唯一」而被剔除，它的中位数只从活下来的那批里取。于是「谁更糊」掺着
 * 幸存者偏差，甚至可以**反向**（本轮实跑见过反向读数，归因就在这）。配对只统计
 * 「两臂都可测」的剖面，Δ = B − A 才是同一条边上的差；两臂各自的可测/不可测条数照样打印，
 * 那两列计数就是给读者看偏差用的，不被配对藏起来。
 */
struct RtgiMotionSharpPair {
    int64_t both = 0;      ///< 两臂都可测的剖面数（Δ 的分母；0 = Δ 无从求值，三格 NaN）
    int64_t onlyA = 0;     ///< 只 A 可测（B 不可测）的条数
    int64_t onlyB = 0;     ///< 只 B 可测的条数（这两格非零 = 幸存者偏差的规模）
    double meanDelta = kRtgiMotionNaN;   ///< Δ(B−A) 均值（>0 = B 更糊）
    double p50Delta = kRtgiMotionNaN;    ///< Δ 的中位数
    double p95AbsDelta = kRtgiMotionNaN; ///< |Δ| 的 p95（幅度；不带正负号掩护）

    /// 对齐口径：帧与剖面**都按 min 取前缀**。两臂跑的是同一个窗口、同一次 burst，条数天然相等；
    /// 不等只可能来自采集侧不对称（某臂的某面没采到），那种情况下多出来的读数**不参与**配对，
    /// 但仍在逐帧表里各自打出来（配对表只答「同一条边上谁更糊」，不答「谁少了几帧」）。
};
[[nodiscard]] RtgiMotionSharpPair rtgiMotionSharpPair(
    const RtgiMotionSharpSeries& a, const RtgiMotionSharpSeries& b);

/// 一帧内可测剖面的宽度中位数（表里没有单独打印它，但它是 A/A 阳性锚的读数量：同一张图
/// 自己比自己，这条必须逐位相等）。空 = NaN。
[[nodiscard]] double rtgiMotionSharpFrameP50(const RtgiMotionSharpFrame& f);

}  // namespace Knodax::imgqa
#endif  // KDX_IMGQA_RTGI_MOTION_SHARPNESS_H
