#ifndef KDX_IMGQA_EDGE_PROFILE_METRIC_H
#define KDX_IMGQA_EDGE_PROFILE_METRIC_H
//
// edge_profile_metric.h —— 「一条剖面上的上升沿」的**共用数值层**（无图、无引擎、无 IO）。
//
// ## 这一层为什么存在（以及为什么不是「又一份口径」）
// 本仓已有两台仪器在同一条几何上算数：`shadow_edge_metric.*`（`shadow-edge-ruler`：影边的
// **世界位置** = 过渡中点的 s）与本轮加的 `edgeRiseWidth`（**过渡宽度** = 10–90% 两点的间距）。
// 语义不同（位置 vs 宽度），但把「最大梯度 → 走行定过渡区 → 平台中位数 → 阈值过零 →
// 亚像素插值」这套**数值本体**各写一遍，就是 AGENTS 哲学第 1 条点名的形态：两条访问路径
// 各吃一份副本，日后一边修了（例如过零判据的边界归属）另一边静默留着旧行为，而两台仪器的
// 读数都会被读成「同一个算子」。所以这里只放**判不了对错、只分对错**的数值本体；
// **归因文案留在各台仪器手里**——理由见下面第 ③ 条。
//
// ## 四件基元（与本文件四个自由函数一一对应）
//  ① `edgeTransitionSpan`：沿剖面取逐段梯度 g[i] = |v[i+1] − v[i]|（等距 ⟹ 差即梯度），
//     最大梯度处 k\* = argmax g（**首个**最大值：并列时取下标小的那个，与 shadow 那边逐字同，
//     换成 `>=` 会让并列梯度下的定位跳一格）→ 从 k\* 向两侧走，直到 g ≤ walkFraction·gmax。
//     常函数（gmax ≤ 0）= 返回 nullopt：本层不猜「这算不算失败」，那是调用方的判据。
//  ② `edgeMedianRange`：样本区间 [lo, hi) 的中位数（偶数取中间两样本均值）。中位数而不是
//     均值 = 抗平台内的过渡尾巴与个别污染样本（`selftest_edge.cpp` 的「平台中位数」那条钉的
//     就是这个：取 max 的弱化变异会把阈值搬走）。空区间 = nullopt。
//  ③ `edgeCrossings`：在样本下标闭区间 [lo..hi] 内扫阈值 thr 的**严格符号变化**
//     （`(a >= thr) != (b >= thr)` ⟹ 恰等于阈值的样本归入「已过零」侧）。返回**全部**括号段：
//     「0 个 / 多个」怎么处置是调用方的事（shadow 那边全窗扫 50% 并要求恰一个；边宽这边在
//     走廊内扫 10%/90% 并各要求恰一个），本层不做选择也不抛。
//     ⚠ 错误文案**故意不在这一层**：两台仪器的失败归因是它们各自的判据面
//     （`selftest_edge.cpp` 按「平台窗退化」「个 50% 过零点」这些子串逐条钉它的），
//     共用层若把自己的措辞强加给对方，等于用重构偷改判据。所以这里只回数值，
//     文案各自写 —— 这条是「抽出来共用而没有伤到它」的判据本体。
//  ④ `edgeCrossingX`：括号段内对阈值的线性插值（亚像素）；v1 == v0 的等值跨零（理论不可达）
//     给括号中点兜底，不做「取左端点」那种静默偏置。
//
// ## `edgeRiseWidth` 的口径（新算子；被 `rtgi-motion` 的边宽列消费）
// 剖面 → ① 定过渡区 → ② 过渡区两侧**剩余全部**样本各取中位数，按高低排成 low(0%) /
// high(100%) → 阈值取 low + 0.10·(high−low) 与 low + 0.90·(high−low) → ③ 在**走廊**
// （= 过渡区向两侧各外扩 `corridorPadSamples` 个样本）内找各恰一个过零 → ④ 亚像素位置
// → 宽度 = x(90%) − x(10%)，单位 = 剖面 x 的单位（屏幕剖面 = 像素）。
//
// 🔴 **为什么过零不在 0.5·gmax 的过渡区里扫，而在外扩过的走廊里扫**（与任务书那句话的
// 有意偏离，理由必须留在这里）：过渡区是「梯度 > 0.5·gmax」的核心，而高斯边的 10%/90% 点
// 在 ±1.2816σ、0.5·gmax 的边界在 ±1.1774σ（`exp(−z²/2) = 0.5` 的解是 z = 1.1774）——
// **过渡区结构性地比 10–90% 区间窄 9%**，在核心里扫两个阈值必然常常一个都扫不到。
// 实机侧也看得见这个形态：只在核心里扫时「10% 找不到过零」是第一号失败（σ≈2 px 的边就中）。
// 外扩量取 3 个样本 = 「走廊必须容得下 1.2816/1.1774 ≈ 1.09 倍的核心半宽」在一像素采样下
// 的最坏需求（核心半宽 ≤ 3 的边，外扩 1 格就够；给 3 格是为了不必按 σ 反算）。代价写清楚：
// 走廊放宽 ⟹ 平台噪声摆到阈值电平上时会多出过零 ⟹ 归「过零点不唯一」而不给数，
// 宁可不可测也不出被噪声搬走的宽度。
//
// ## 失败分类（五类 + 一种「坏剖面」；`message` 两两不同，可归因、可计数）
// 任务书要求的四类 = 平台窗退化 / 过渡过浅 / 过零点不唯一 / 触到量化端点。另两类：
//  · `kBadProfile`：样本太少、x 不严格升序、含非有限值 —— 坏输入不是「测不到」，混进四类里
//    会让「采集坏了」被读成「这条边太糊」（方向完全相反的结论）。
//  · `kNoGradient`：常函数（gmax ≤ 0）—— 与「过渡过浅」分开，因为浅**有**梯度、常**没有**，
//    前者的处置是抬下界、后者的处置是换窗口或查采集。
// 🔴 端点守卫在过浅守卫**之前**判：削顶时 high 被压到 255 附近，rise 看着很大而分母（平台差）
// 已经不可信；先判过浅会让削顶的剖面以「过渡够高」的身份蒙过去。
//
// ## 变异红线（哪个变异让我红 —— 全部由 `selftest_edge_profile.cpp` 钉死）
//  · ① 的 argmax 由 `>` 改 `>=` → 并列梯度下的过渡区定位红（两台仪器的定位一致性）。
//  · ② 的中位数改成均值/最大值 → 叠了起伏的平台红（与 selftest_edge 同一条，这里是共用层侧）。
//  · ③ 的严格符号变化写成 `>`（== 归未过零侧）→ 「恰等于阈值的样本」那条边界用例红。
//  · ④ 的插值退化成取整/取左端点 → 线性斜坡「宽度 = 0.8·W（<1e-12）」红（误差到 step 量级）。
//  · 端点守卫删掉或阈值挪到 255 → 削顶剖面必须不可测那条红（任务书钦定）。
//  · 走廊外扩挪到 0 → 高斯 σ=2 的边红（两个阈值都在核心外 = 上面那条偏离的机器形态）。
//  · 10%/90% 写反（或都取同一阈值）→ 宽度恰 0 那条反向用例红。
//  · 平台窗最少样本挪到 0 → 「平台窗退化必须抛/不可测」红。
//
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Knodax::imgqa {

/// 一条剖面样本：first = 沿扫描方向的坐标（本层不认识单位：米、像素都行；**必须严格升序**），
/// second = 电平（同样是调用方的单位；端点守卫按 `EdgeRiseWidthSpec` 里那两枚阈值判它）。
using EdgeProfileSample = std::pair<double, double>;
using EdgeProfile = std::vector<EdgeProfileSample>;

/// 过渡区（样本下标**闭**区间 [lo, hi]）：从最大梯度处向两侧走到 g ≤ walkFraction·gmax 为止。
/// 两侧平台的取数区间 = [0, lo) 与 (hi, n)（与 `shadow_edge_metric.cpp` 当年写法逐字同）。
struct EdgeTransitionSpan {
    std::size_t lo = 0;
    std::size_t hi = 0;
};

/// ① 过渡区定位。样本数 < 2 或常函数（gmax ≤ 0）= nullopt（**不抛**：怎么归因是调用方的事）。
[[nodiscard]] std::optional<EdgeTransitionSpan> edgeTransitionSpan(
    const EdgeProfile& prof, double walkFraction);

/// ② 区间 [lo, hi) 的中位数；空区间 = nullopt。
[[nodiscard]] std::optional<double> edgeMedianRange(
    const EdgeProfile& prof, std::size_t lo, std::size_t hi);

/// ③ 一次过零的括号段（相邻两个样本）。
struct EdgeCrossing {
    double x0 = 0.0, x1 = 0.0;  ///< 括号两端样本的 x
    double v0 = 0.0, v1 = 0.0;  ///< 对应电平
};

/// 在样本下标闭区间 [lo..hi] 内扫阈值 thr 的全部过零（严格符号变化；升序）。
/// 越界的 lo/hi 夹到 [0, n−1]；区间容不下一对样本 = 空表（不是失败，「几个算失败」归调用方）。
[[nodiscard]] std::vector<EdgeCrossing> edgeCrossings(
    const EdgeProfile& prof, double thr, std::size_t lo, std::size_t hi);

/// ④ 括号段内对阈值 thr 的亚像素线性插值（等值跨零给括号中点）。
[[nodiscard]] double edgeCrossingX(const EdgeCrossing& c, double thr);

/// `edgeRiseWidth` 的失败分类（顺序 = 判据顺序；`kNone` 排第一 ⟹ 计数表里它是「可测」列）。
enum class EdgeRiseWidthFailure {
    kNone,               ///< 测到了
    kBadProfile,         ///< 剖面本身坏（样本数 / x 升序 / 非有限值）——不是「边太糊」
    kNoGradient,         ///< 常函数：窗口里根本没有梯度
    kPlateauDegenerate,  ///< 平台窗退化：过渡区几乎占满窗口，0%/100% 电平量不出来
    kClipped,            ///< 触到量化端点：平台中位数贴 0 或 254 ⟹ 10–90% 的分母不可信
    kTooShallow,         ///< 过渡过浅：平台差低于下界，出数就是给噪声定位
    kAmbiguousCrossing,  ///< 过零点不唯一：走廊里 0 个或多个（第二枚边 / 噪声摆到阈值上）
    kCount               ///< 分类条数（数组长度用；不是分类）
};
/// 归因短名（两两不同；逐帧/逐臂的失败计数表按它分列）。
[[nodiscard]] const char* edgeRiseWidthFailureName(EdgeRiseWidthFailure f);

/// `edgeRiseWidth` 的口径参数。默认值 = `rtgi-motion` 边宽列的现行口径（字节域）；
/// **改任何一枚 = 改判据**，调用侧一般不该传第二份。
struct EdgeRiseWidthSpec {
    double walkFraction = 0.5;          ///< 过渡区走行阈值（同 `kEdgeWalkFraction` 的取值）
    std::size_t plateauMinSamples = 5;  ///< 单侧平台最少样本（同 `kEdgePlateauMinSamples`）
    /// 过渡高下界（与剖面同单位）。字节域取 **12 LSB**，推导与 `kEdgeTransitionMinH` 同一条、
    /// 只是省掉域换算：过零位置误差 δx ≈ W·δv/h（W = 过渡宽、δv = 平台/阈值估计误差），要求
    /// δx ≤ W/10 ⟹ h ≥ 10·δv。本算子就工作在**字节域**（`byteLuma` 的 Rec.709 加权和），
    /// 1 个量化台阶就是 1 LSB，故 δv = 1、下界 = 10；再 +2 给 sRGB 编码的低端压缩与
    /// 「中位数从 ≥5 个样本上取」的余量。实机对照：本轮选的采样边上平台差 ≈36 LSB（3× 裕量），
    /// 而字节噪声地板 ≈1 LSB ⟹ 12 这一格既挡得住「给噪声定位」，也挡不住真边。
    double minRise = 12.0;
    bool guardQuantization = true;      ///< 8-bit 端点守卫（线性 float 域调用侧置 false）
    double quantLo = 0.0;               ///< 下平台中位数 ≤ 此值 ⟹ 不可测（压黑）
    double quantHi = 254.0;             ///< 上平台中位数 ≥ 此值 ⟹ 不可测（削顶；= 254 也算触到）
    std::size_t corridorPadSamples = 3; ///< 过零搜索走廊 = 过渡区向两侧各外扩这么多样本
    double lowFrac = 0.10;              ///< 下分位（10%）
    double highFrac = 0.90;             ///< 上分位（90%）
};

/// 一次上升宽度测量。**默认构造 = 不可测**（没有「忘了赋值就当成 0 宽」这种形态）。
struct EdgeRiseWidth {
    EdgeRiseWidthFailure failure = EdgeRiseWidthFailure::kBadProfile;
    double width = 0.0;   ///< 仅 measured() 为真时有效（剖面 x 的单位）
    double low = 0.0;     ///< 下平台中位数（0%）
    double high = 0.0;    ///< 上平台中位数（100%）
    double xLow = 0.0;    ///< 10% 过零的亚像素位置
    double xHigh = 0.0;   ///< 90% 过零的亚像素位置
    std::string message;  ///< 不可测时的人类归因（四类两两不同；可测时为空）
    [[nodiscard]] bool measured() const { return failure == EdgeRiseWidthFailure::kNone; }
};

/**
 * 上升宽度主算子。**失败一律「回不可测」而不是抛**：一帧要量几十条剖面，
 * 一条边太糊 / 太吵 / 削顶是**合法读数**（它进失败计数表），不是采集事故；
 * 拿异常控制流既会把整表打断，也会把「不可测」与「读不出来」搅成一锅。
 * 反过来，绝**不**给 0：宽度 0 与「没测到」在读者眼里是同一种粉饰（本仓「没样本 ≠ 样本为 0」
 * 那条纪律的宽度版）。
 */
[[nodiscard]] EdgeRiseWidth edgeRiseWidth(const EdgeProfile& prof, const EdgeRiseWidthSpec& spec = {});

}  // namespace Knodax::imgqa
#endif  // KDX_IMGQA_EDGE_PROFILE_METRIC_H
