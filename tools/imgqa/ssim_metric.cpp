// `imgqa ssim` 的口径层实现（判据本体与三条不显然的口径 → `ssim_metric.h` 文件头）。
//
// 本文件**只做算术**：不读盘、不解析容器、不碰引擎、不打印。为什么值得单独一层（与
// `diff_block_metric.h` 同一条理由）：SSIM 是一个「任何实现都能算出一个 [0,1] 的数」的算子，
// 而 [0,1] 恰好是它危险的地方——窗宽当半径、分母少一项、边界反射、NaN 顺着卷积传染，全都
// 仍然落在 [0,1]、全都仍然「看起来像相似度」。能被合成靶闭式钉住的只有这一层。
#include "ssim_metric.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace Knodax::imgqa {
namespace {

/// 无效格（两图任一侧非有限 / 掩膜 0 / 窗太薄）的逐格 SSIM 填这个数，后面按掩膜剔除。
/// 取 NaN 而不是 0：0 = 「完全不像」，被没剥掩膜的打印侧当读数就是假红。
constexpr double kInvalidSsim = std::numeric_limits<double>::quiet_NaN();

/**
 * 把任意「非 0 = 有效」的 8UC1 掩膜归一成 OpenCV 位运算约定的 **0/255**。
 * 🔴 这条不是洁癖，是实测炸出来的：`cv::Mat::ones(..., CV_8UC1)` 给 **1**，而 `cv::compare`
 *    给 **255**；两者一 `bitwise_and` 就得到 0/1，再 `bitwise_not` 变成 254/255 —— **全非零**
 *    ⟹ `setTo(NaN, 掩膜)` 把整幅逐格图刷成 NaN。症状 = 恒等输入也读出 NaN，而且 countNonZero
 *    看起来完全正常（它数的是非零），最难查。掩膜只按「真值」用（copyTo/setTo 的 mask 参数）
 *    时这个坑不会响，一旦进位运算就必须统一约定。
 */
[[nodiscard]] cv::Mat asBitMask(const cv::Mat& m)
{
    cv::Mat out;
    cv::compare(m, 0, out, cv::CMP_NE);  // 0/1 与 0/255 两种写法都吃，出统一 0/255
    return out;
}
/// 最差块定位的块边长（像素）。只用于定位（真归因是 `switch` / `attribution` 的活）。
constexpr int kSsimWorstBlockSize = 8;

/// 高斯核与图都按 `BORDER_CONSTANT` + 0 卷（口径理由 → 头文件第 2 条）。
[[nodiscard]] cv::Mat convolveZeroBorder(const cv::Mat& src, const cv::Mat& kernel)
{
    cv::Mat dst;
    cv::filter2D(src, dst, CV_64F, kernel, {-1, -1}, 0.0, cv::BORDER_CONSTANT);
    return dst;
}

/// `src * mask`（mask 是 0/1 的 CV_8UC1）→ CV_64FC1。
[[nodiscard]] cv::Mat maskedCopy(const cv::Mat& src, const cv::Mat& mask)
{
    cv::Mat out = cv::Mat::zeros(src.size(), CV_64F);
    src.copyTo(out, mask);
    return out;
}

/**
 * 把 src 的非有限格清成 0 并返回「两侧都有限」的新掩膜（`ok` 就地收窄）。
 * 🔴 为什么必须先清 0：`filter2D` 不认识「无效」，一个 NaN 会顺着 11×11 的窗毒掉一片格子，
 *    而那片格子里其余像素明明是可比的——症状 = 一个坏像素让整张图的 SSIM 掉到 0.7。
 */
void zeroNonFinite(const cv::Mat& src, cv::Mat& dst, cv::Mat& ok)
{
    dst = cv::Mat::zeros(src.size(), CV_64F);
    for (int y = 0; y < src.rows; ++y) {
        const double* srow = src.ptr<double>(y);
        double* drow = dst.ptr<double>(y);
        uchar* orow = ok.ptr<uchar>(y);
        for (int x = 0; x < src.cols; ++x) {
            if (!orow[x])
                continue;
            if (std::isfinite(srow[x]))
                drow[x] = srow[x];
            else
                orow[x] = 0;  // 非有限 ⟹ 从有效掩膜里退场（值留 0，不进任何一项）
        }
    }
}

/**
 * 有效掩膜 → (合格格 `usable`, 安全除数 `wsafe`)。这一整块是一条口径，三件事绑在一起才成立：
 *   · `wsum` = 窗内有效权重和（与图统计走同一种边界 = 常数 0）；
 *   · `usable` = 权重和 ≥ 半数 **且** 本格有效（贴边角与大面积无效区的共同守卫）；
 *   · `wsafe` = 非合格格的除数换成 1.0（见调用处的 🔴 注释：wsum 会为 0 甚至负数）。
 * 拆出来也让 `ssimStat` 的复杂度回到红线内（认知复杂度 17 > 15），而不是靠少写两行。
 */
void windowWeights(const cv::Mat& ok, const cv::Mat& win, cv::Mat& usable, cv::Mat& wsafe,
    int64_t& thinWindowPx, int64_t validAll)
{
    const cv::Mat okD = maskedCopy(cv::Mat::ones(ok.size(), CV_64F), ok);
    const cv::Mat wsum = convolveZeroBorder(okD, win);
    cv::Mat above;
    cv::compare(wsum, kSsimMinWindowWeight * cv::sum(win)[0], above, cv::CMP_GE);
    cv::bitwise_and(above, ok, usable);
    thinWindowPx = validAll - cv::countNonZero(usable);
    cv::Mat notUsable;
    cv::bitwise_not(usable, notUsable);
    wsafe = wsum.clone();
    wsafe.setTo(1.0, notUsable);
}

/// 分位数（`values` 就地排序；空集 = NaN，**不是** 0）。
[[nodiscard]] double quantileInplace(std::vector<double>& values, double q)
{
    if (values.empty())
        return std::numeric_limits<double>::quiet_NaN();
    std::sort(values.begin(), values.end());
    const auto idx = static_cast<size_t>(q * static_cast<double>(values.size() - 1));
    return values[idx];
}

/**
 * 逐格 SSIM 图。两条不可让的实现要求（都在 `ssim_metric.h` 头注释里）：
 *   · 方差 / 协方差用**标准式** E[x²]−E[x]²（与原文的积分图实现、scikit-image 同形——这台仪器
 *     的判据是「和标准实现算的是同一个数」，不自创口径）。⚠ 已知性质：两图近乎相同时该项会灾难性
 *     抵消成 ±eps，于是逐格值可能给出 1+1e-15。**不钳位**：原方案钳了 `va/vb` 却没钳 `vab`
 *     （协方差合法地为负），恒等输入的分子分母因此**不再逐位相等**，实测带掩膜时给出
 *     0.99999999999995381 而不是 1.0 ⟹ 地板判据只要哪天加掩膜就静默变红。
 *     换残差形式 E[(x−μ)²] 也不行：窗内残差必须用**本格**均值，而卷积一个预先算好的残差场用的是
 *     邻居的均值，那是另一个量（实测把模糊靶从 0.916 推到 0.846 = 算子被换掉了）。
 *   · 分子与分母**成对、同形状**写：a ≡ b 时 muA≡muB、va≡vb≡vab 逐位相等，两棵
 *     `add(add(p,q), 常数)` 树同形同输入 ⟹ 结果逐位相等 ⟹ 商恰为 1.0（掩膜与否都一样）。
 *     自检钉的是 `== 1.0`，不是「≥ 0.999999」。
 * 🔴 逐元素乘一律走 `mul`：OpenCV 里 `MatExpr * MatExpr` 是**矩阵乘**（实测就炸在 gemm 断言），
 *    而它长得和「两因子相乘」一模一样——正是本层注释警告的那类歧义。
 */
[[nodiscard]] cv::Mat ssimMap(const cv::Mat& aClean, const cv::Mat& bClean, const cv::Mat& ok,
    const cv::Mat& win, const cv::Mat& wsafe, const cv::Mat& usable, double c1, double c2)
{
    const cv::Mat wa = maskedCopy(aClean, ok), wb = maskedCopy(bClean, ok);
    const cv::Mat muA = convolveZeroBorder(wa, win) / wsafe;
    const cv::Mat muB = convolveZeroBorder(wb, win) / wsafe;
    const cv::Mat va = convolveZeroBorder(wa.mul(aClean), win) / wsafe - muA.mul(muA);
    const cv::Mat vb = convolveZeroBorder(wb.mul(bClean), win) / wsafe - muB.mul(muB);
    const cv::Mat vab = convolveZeroBorder(wa.mul(bClean), win) / wsafe - muA.mul(muB);

    const cv::Mat mab = muA.mul(muB), maa = muA.mul(muA), mbb = muB.mul(muB);
    const cv::Mat lum = mab + mab + c1;  // 亮度项分子
    const cv::Mat con = vab + vab + c2;  // 结构 / 对比项分子
    const cv::Mat lumRef = maa + mbb + c1;
    const cv::Mat conRef = va + vb + c2;
    cv::Mat map;
    cv::divide(lum.mul(con), lumRef.mul(conRef), map, 1.0, CV_64F);
    // usable 此刻是 0/255（compare 与 0/255 掩膜的 and），故 not 之后仍是 0/255，setTo 只刷真正
    // 无效的格子（约定若漂成 0/1，这里会把**有效格**一起刷掉 → 全图 NaN）。
    cv::Mat unusable;
    cv::bitwise_not(usable, unusable);
    map.setTo(kInvalidSsim, unusable);
    return map;
}

/// 合格格上的逐格读数（进均值与分位数的样本）。
[[nodiscard]] std::vector<double> usableSamples(const cv::Mat& map, const cv::Mat& usable)
{
    std::vector<double> samples;
    samples.reserve(static_cast<size_t>(cv::countNonZero(usable)));
    for (int y = 0; y < map.rows; ++y) {
        const uchar* urow = usable.ptr<uchar>(y);
        const double* mrow = map.ptr<double>(y);
        for (int x = 0; x < map.cols; ++x)
            if (urow[x])
                samples.push_back(mrow[x]);
    }
    return samples;
}

/// 最差 `kSsimWorstBlockSize`² 块（按块内有效格的均值取最小）。走积分图：1280×720 有 14400
/// 个块，每块各调一次 `cv::mean` 就是 14400 次 ROI 构造，纯付带宽。
void worstBlock(const cv::Mat& map, const cv::Mat& usable, SsimStat& st)
{
    cv::Mat filled;  // 有效格记 1（块内均值的分母）；usable 是 0/255，**必须同时缩放**
    usable.convertTo(filled, CV_64F, 1.0 / 255.0);
    cv::Mat values = cv::Mat::zeros(map.size(), CV_64F);
    map.copyTo(values, usable);  // 无效格留 0：分母由 filled 的积分给，0 不污染均值
    cv::Mat sum, cnt;
    cv::integral(values, sum, CV_64F);
    cv::integral(filled, cnt, CV_64F);
    const int b = kSsimWorstBlockSize;
    double best = std::numeric_limits<double>::quiet_NaN();
    bool any = false;  // 「一块都不合格」必须留 NaN，不能回落到 struct 默认的 0.0
    for (int y = 0; y + b <= map.rows; y += b) {
        for (int x = 0; x + b <= map.cols; x += b) {
            const double area = cnt.at<double>(y + b, x + b) - cnt.at<double>(y, x + b)
                - cnt.at<double>(y + b, x) + cnt.at<double>(y, x);
            if (area < 0.5 * static_cast<double>(b * b))
                continue;  // 有效格不足半块：这块的均值不是读数
            const double s = sum.at<double>(y + b, x + b) - sum.at<double>(y, x + b)
                - sum.at<double>(y + b, x) + sum.at<double>(y, x);
            const double mean = s / area;
            if (!any || mean < best) {
                any = true;
                best = mean;
                st.worstX = x;
                st.worstY = y;
                st.worstSize = b;
                st.worstBlock = mean;
            }
        }
    }
    if (!any) {  // 有效格凑不出半块 ⟹ 定位**读不出**（0.0 会被读成「这块完全不像」= 假红）
        st.worstBlock = std::numeric_limits<double>::quiet_NaN();
        st.worstX = st.worstY = st.worstSize = -1;
    }
}

}  // namespace

cv::Mat ssimGaussianKernel1d(int size, double sigma)
{
    if (size < 1 || size % 2 == 0)
        throw std::invalid_argument("ssimGaussianKernel1d：size 必须是正奇数（窗宽不是半径）");
    if (!(sigma > 0.0) || !std::isfinite(sigma))
        throw std::invalid_argument("ssimGaussianKernel1d：sigma 必须是有限正数");
    cv::Mat k(1, size, CV_64F);
    double sum = 0.0;
    const int half = size / 2;
    for (int i = 0; i < size; ++i) {
        const double x = static_cast<double>(i - half);
        const double v = std::exp(-(x * x) / (2.0 * sigma * sigma));
        k.at<double>(0, i) = v;
        sum += v;
    }
    if (!(sum > 0.0))
        throw std::runtime_error("ssimGaussianKernel1d：核权重和为 0（σ 小到下溢，判据已失效）");
    k /= sum;
    return k;
}

cv::Mat ssimGaussianWindow(int size, double sigma)
{
    const cv::Mat k1 = ssimGaussianKernel1d(size, sigma);
    // 外积显式写（不走 `cv::Mat::operator*` 的 gemm 路径：1×N 的行矩阵在 reshape 后仍被 gemm
    // 按尺寸断言拒过一次，实测在这里换循环更省事，也少一层「矩阵乘语义」的读解负担）。
    cv::Mat w(size, size, CV_64F);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            w.at<double>(y, x) = k1.at<double>(0, y) * k1.at<double>(0, x);
    return w;
}

cv::Mat ssimAlignNearest(const cv::Mat& src, cv::Size to)
{
    if (to.width <= 0 || to.height <= 0)
        throw std::invalid_argument("ssimAlignNearest：目标尺寸必须为正");
    if (src.size() == to)
        return src;  // 同尺寸**原样返回**：仪器层据此区分「没对齐」与「对齐过」两种 JSON 记录
    cv::Mat out;
    cv::resize(src, out, to, 0.0, 0.0, cv::INTER_NEAREST);
    return out;
}

SsimStat ssimStat(const cv::Mat& a, const cv::Mat& b, const cv::Mat& valid, double range)
{
    if (a.empty() || a.type() != CV_64FC1 || b.type() != CV_64FC1)
        throw std::invalid_argument("ssimStat：两侧必须是非空 CV_64FC1 单通道亮度图");
    if (a.size() != b.size())
        throw std::invalid_argument("ssimStat：两侧尺寸不符（要跨 extent 比请先显式对齐）");
    if (!(range > 0.0) || !std::isfinite(range))
        throw std::invalid_argument("ssimStat：动态范围 L 必须是有限正数（C1/C2 全靠它）");
    if (!valid.empty() && (valid.type() != CV_8UC1 || valid.size() != a.size()))
        throw std::invalid_argument("ssimStat：掩膜必须是同尺寸 CV_8UC1（空 = 全屏有效）");

    SsimStat st;
    st.width = a.cols;
    st.height = a.rows;
    st.dynamicRange = range;

    // 归一在**入口**做（而不是每个位运算处各补一次）：本函数里 ok / usable / unusable 三个掩膜
    // 之间会互相 and/not，约定不一致就会像 asBitMask 注释里那样整幅刷成 NaN。调用方给 0/1 还是
    // 0/255 都吃（掩膜来源可能是 compare，也可能是别处存出来的 8UC1）。
    cv::Mat ok = asBitMask(valid.empty() ? cv::Mat::ones(a.size(), CV_8UC1) : valid);
    cv::Mat aClean, bClean;
    zeroNonFinite(a, aClean, ok);
    zeroNonFinite(b, bClean, ok);
    const int64_t validAll = cv::countNonZero(ok);
    st.invalidPx = static_cast<int64_t>(a.total()) - validAll;

    const cv::Mat win = ssimGaussianWindow(kSsimWindowSize, kSsimSigma);
    cv::Mat usable, wsafe;
    windowWeights(ok, win, usable, wsafe, st.thinWindowPx, validAll);
    const cv::Mat map = ssimMap(aClean, bClean, ok, win, wsafe, usable,
        (kSsimK1 * range) * (kSsimK1 * range), (kSsimK2 * range) * (kSsimK2 * range));

    // 参与均值 = 合格格上的逐格 SSIM（无效格已被填成 NaN，这里靠 `usable` 二次挡住，双保险）。
    const std::vector<double> samples = usableSamples(map, usable);
    st.pixels = static_cast<int64_t>(samples.size());
    if (samples.empty()) {
        // 一格都不进 ⟹ 三个读数 + 定位**全部**「无定义」，坐标也置 −1：留着默认 0 会让
        // `--json` 里出现 "worstBlock": null 旁边跟着 @(0,0) 的假位置。
        st.ssim = st.mapP01 = st.mapP50 = st.worstBlock
            = std::numeric_limits<double>::quiet_NaN();
        st.worstX = st.worstY = st.worstSize = -1;
        return st;
    }
    // 「先求和再除」（头文件第 1 条）：一串恰为 1.0 的数，和是精确的、商也精确。
    double sum = 0.0;
    for (const double v : samples)
        sum += v;
    st.ssim = sum / static_cast<double>(samples.size());
    std::vector<double> sorted = samples;  // 分位数要就地排序，别把调用方的样本改掉
    st.mapP01 = quantileInplace(sorted, 0.01);
    st.mapP50 = quantileInplace(sorted, 0.50);
    worstBlock(map, usable, st);
    return st;
}

}  // namespace Knodax::imgqa
