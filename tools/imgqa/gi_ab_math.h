#ifndef KDX_IMGQA_GI_AB_MATH_H
#define KDX_IMGQA_GI_AB_MATH_H
// gi_ab_math.h —— 2AFC 盲选仪的**纯算子层**（不碰引擎、不读盘、不碰 OpenCV ⟹ selftest 直接打）。
//
// ## 这条缝为什么存在
// 出题端（`gi_ab.cpp`）与算分端（`gi_ab_score.cpp`）共用四件事：随机化、并排几何、置信区间、
// 精确 p 值。两台仪器各抄一份 = 两个会各自漂的「同一个数」，而 2AFC 的全部交付就是这几个数
// （AGENTS 哲学第 1 条）。本层红了，两条命令一起红——这是**想要**的耦合。
//
// ## 红线一：随机性必须是可复现的（不许 `std::random_device` / 时间种子）
// 2AFC 的答案键（`key.json`）与配对图必须**同一次随机化**的产物；而人答完之后（可能几天后、
// 另一台机器上）算分时要用同一份键复核。种子写死 ⟹ 同一份代码 + 同一份机位数复现同一序列。
// 洗牌的**平衡**（恰好 6 左）也是量具的一部分：12 次里若随机给出 2 左 10 右，「猜右」这个
// 不需要眼睛的策略就能拿 10/12，命中率与分辨力脱钩。
//
// ## 红线二：报告口径 = 「命中率 + 95% CI」，**没有**通过/不通过阈值
// 判据由人来答，工具只出题和算数。任何「h ≥ 9 即绿」都是把人的判断偷换成工具的判断，
// 且那条线没人推过。参照线（10/12、12/12 的 CI 下界）由**同一个函数现算**后打印，
// 不抄字面量——抄了就是一条会漂的副本。
//
// ## 两个区间都给，各自标清（这不是"多给一个数"，是两个不同的问题）
// · `giAbWilson` = **Wilson score 区间**（任务单钦定的报告口径；n=12 的小样本表现远好于
//   Wald，且在 h=n 时不给退化的 [1,1]）。
// · `giAbExactOneSidedLower` = 精确单侧检验的**对偶下界**（满足 `P(X ≥ h | n, lo) = 0.05`）。
//   h=n 时它有闭式 `0.05^(1/n)`（12/12 → 0.779076…），也就是任务单参照的那个数；
//   Wilson 在同一格给 0.7575——**两个数都对，问的不是同一件事**（前者是精确检验的临界 p，
//   后者是得分区间的 95% 下端）。只印一个必然被读成"另一个算错了"，故两个都印并写明口径。
//
// ## 精确 p 值的定义（写死，别换成近似）
// `giAbExactBinomialP(h, n) = P(X ≥ h | n, 1/2) = Σ_{k=h}^{n} C(n,k) / 2^n`，**整数**算子
// （H0: p=0.5 = 「瞎猜也能对」）。⚠ 它是**含 h 的上尾**，所以 h = n/2 时**不是** 0.5 而是
// 2510/4096 = 0.6128——离散分布的必然（`P(X ≥ 6) = P(X ≤ 6)`，两边都含 6 那一格）。
// 拿它当「p=0.5 的刻度」会得出「6/12 显著优于瞎猜」的反面结论，故自检把 6/12 钉成精确分数。
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Knodax::imgqa {

/// 左右随机化用的**写死**种子（红线一）。改它 = 换一次随机化 = 重出整套配对图。
inline constexpr uint64_t kGiAbSeed = 0x5EED2A6CULL;

/// 并排图中间的纯黑缝宽（像素）。两侧必须完全对等：缝在正中、无标签、无水印。
inline constexpr int kGiAbSeamPx = 4;

/// 95% 双侧正态分位（Wilson 用）。取 16 位有效数字，末位以下对本量具无影响。
inline constexpr double kGiAbZ95 = 1.9599639845400545;

/// 精确单侧下界的置信水平（与 Wilson 的 95% 同口径，两个数才可比）。
inline constexpr double kGiAbConfidence = 0.95;

/**
 * 64 位线性同余（Knuth MMIX 参数：乘 6364136223846793005、增 1442695040888963407）。
 *
 * 🔴 `below()` 取的是**高 32 位**而不是 `state % bound`：LCG 的低比特周期只有 2^k（第 0 位
 * 周期 2、第 1 位周期 4……），拿低位取模 = 洗牌序列带着肉眼看不出的短周期结构，而「恰好 6 左」
 * 这条平衡判据**照样绿**——它抓不到「左位分布不均匀」。高位是本参数组质量最好的一段。
 * 高 32 位对 ≤ 12 的界取模的偏置 ≈ 12/2^32，比配对图上一颗像素还小十个量级，不做拒绝采样。
 */
class GiAbLcg {
public:
    explicit GiAbLcg(uint64_t seed) : state_(seed) {}
    /// 推进一步并返回新的 64 位状态（自检钉住「固定种子 → 已知序列」用它）。
    uint64_t next();
    /// [0, bound) 上的均匀整数（bound = 0 → 抛：静默返回 0 会让洗牌变成恒等）。
    uint32_t below(uint32_t bound);

private:
    uint64_t state_ = 0;
};

/// 把 `count` 枚布尔洗成**恰好** `leftTrue` 枚 true（Fisher–Yates 吃 `GiAbLcg`）。
/// 返回 `out[i] = true` ⟺ 第 i 对的 GT 在左。`leftTrue > count` = 抛（无解不是"少给几个"）。
[[nodiscard]] std::vector<bool> giAbBalancedLeft(uint64_t seed, uint32_t count, uint32_t leftTrue);

/// Wilson score 区间（95%，`kGiAbZ95`）。`total <= 0` 或 `hits > total` = 抛。
[[nodiscard]] std::array<double, 2> giAbWilson(double hits, double total);

/// 精确单侧二项检验的 p 值 = `P(X ≥ hits | total, 1/2)`，**整数**分子 + 2^n 分母。
/// `total > 60` = 抛（2^61 起 uint64 装不下，"还是那个数"就只剩注释在说了）。
[[nodiscard]] double giAbExactBinomialP(double hits, double total);

/// 精确单侧检验的对偶下界：满足 `P(X ≥ hits | total, lo) = 1 - kGiAbConfidence` 的 `lo`。
/// 上尾对 p 单调不减 ⟹ 唯一根，二分求到 1e-15 量级。`hits = 0` → 0.0（零信息时"下界是 0"
/// 是唯一诚实的答案）；`hits = total` 时闭式 `= 0.05^(1/total)`（自检钉这两个端点）。
[[nodiscard]] double giAbExactOneSidedLower(double hits, double total);

/// 并排画布宽度 = 左 + 缝 + 右（两侧同宽，缝只在中间）。
[[nodiscard]] int giAbPairCanvasWidth(int sideWidth);

/**
 * 解析 `answers.txt`：一行一对 `"<序号> <L|R>"`（大小写不敏感、空行跳过）。
 *
 * 成功时 `sides[i]` = 'L' 或 'R'（第 i 对，0 基）。任何一条不成立返回 false 并把**点名**
 * 原因写进 `why`：非法字母 / 序号越界 / 一行不是两段 / 重复作答 / 缺对。
 * 🔴 缺对与重复都必须点名**哪几对**——「少一行」如果被静默当成「那对没答」继续算分，
 * 分母就悄悄变了，而 12 与 11 的 CI 差别足以把结论挪一格。
 */
[[nodiscard]] bool parseGiAbAnswers(const std::string& text, uint32_t count,
    std::vector<char>& sides, std::string& why);

/// 命中判据：GT 在左（`gtOnLeft`）时，答 'L' 才算命中。纯函数，自检直接打。
[[nodiscard]] bool giAbAnswerHits(bool gtOnLeft, char answer);

/**
 * 按**终端显示列宽**补空格（CJK 字符占 2 列，UTF-8 里占 3 字节）。
 *
 * 为什么不能用 `printf("%-13s")`：`%-Ns` 数的是**字节**，中文表头「真值(GT 在)」是 11 个显示列
 * 但 17 个字节，于是表头与数据行必然错开——而这两张表是整台仪器唯一给人读的东西，错位会让人
 * 把「命中」列看成「真值」列（2AFC 的报告读错列，比没有报告更糟）。
 * 判定「是不是宽字符」用 Unicode 的 CJK/全角区段（含中文标点与假名），其余按 1 列算。
 */
[[nodiscard]] std::string giAbPadCells(const std::string& text, int cells);

}  // namespace Knodax::imgqa

#endif  // KDX_IMGQA_GI_AB_MATH_H
