// region_metric.cpp —— 按区域的 DCR / 块标准差 / 火点三族算子（为什么在这一层、极性、绝对刻度、
// 变异红线 → 同名 .h）。本文件只做算术：不读盘、不解析容器、不启引擎、不设判界。
//
// 🔴 每个函数体旁边标了它抄的是参考实现的哪一处。改这些公式之前先去读那两处，改完必须重跑
// 「与 Python 对拍」（口径对账的口径 → `region_metric.h` 头注），只跑自检不算。
#include "region_metric.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

/// 「这一层的输入坏了」的文案统一从这里出：点名是哪个入参、什么形态（尺寸/类型），
/// 而不是笼统一句 invalid argument——调用方拿到的栈通常已经离开 imgqa 的图加载代码了。
[[noreturn]] void badInput(const char* who, const std::string& why)
{
    throw std::invalid_argument(std::string("region_metric::") + who + ": " + why);
}

/// 单通道浮点图守卫（`CV_32FC1` = 本层契约里的 luma，`CV_64FC1` = 层内中间量）。其余一律抛：
/// 三通道图喂进来「也能算」的形态是取第 0 通道 = 静默拿 B 当亮度，那种错不会自己响。
void requireSingleFloat(const cv::Mat& m, const char* who, const char* what)
{
    if (m.empty())
        badInput(who, std::string(what) + " 是空图");
    if (m.channels() != 1)
        badInput(who, std::string(what) + " 必须是单通道（收到 " + std::to_string(m.channels())
                + " 通道：本层不替调用方挑通道，挑哪个就是另一个口径）");
    if (m.depth() != CV_32F && m.depth() != CV_64F)
        badInput(who, std::string(what) + " 必须是 CV_32FC1 / CV_64FC1（收到 depth "
                + std::to_string(m.depth()) + "：字节域要先到线性域才能进本层，见头注「域」）");
}

/// 掩膜守卫：只许 `CV_8UC1`，或**空**（= 全屏，见 `maskedIndices`）。
void validateMask(const cv::Mat& mask, const char* who)
{
    if (mask.empty())
        return;
    if (mask.channels() != 1 || mask.depth() != CV_8U)
        badInput(who, "mask 必须是 CV_8UC1（或空 = 全屏）");
}

/// 掩膜尺寸必须与主图逐位相同（**不做隐式 resize**：resize 一把掩膜 = 换了一套区域口径，
/// 而两边的读数长得一模一样）。
void requireSameSize(const cv::Mat& ref, const cv::Mat& mask, const char* who)
{
    if (mask.rows != ref.rows || mask.cols != ref.cols)
        badInput(who, "mask 尺寸 " + std::to_string(mask.cols) + "x" + std::to_string(mask.rows)
                + " 与图 " + std::to_string(ref.cols) + "x" + std::to_string(ref.rows)
                + " 不符：逐像素掩膜没有定义");
}

/// 掩膜 → 样本下标（行优先，与参考实现 `[i for i, m in enumerate(mask) if m]` 同一个序）。
/// 空掩膜 = 全屏（detail.py 的调用侧传的就是全屏 keep；本层把「空 = 全选」定成契约，
/// 免得每个调用方各自造一张 92 万字的 255 图）。逐行走 `ptr(y)` ⟹ ROI 出来的掩膜也能吃。
std::vector<size_t> maskedIndices(const cv::Mat& mask, size_t total)
{
    std::vector<size_t> idx;
    idx.reserve(total / 4);
    if (mask.empty()) {
        idx.resize(total);
        for (size_t i = 0; i < total; ++i)
            idx[i] = i;
        return idx;
    }
    size_t base = 0;
    for (int y = 0; y < mask.rows; ++y) {
        const uint8_t* row = mask.ptr<uint8_t>(y);
        for (int x = 0; x < mask.cols; ++x, ++base) {
            if (row[x] != 0)
                idx.push_back(base);
        }
    }
    return idx;
}

/// 参考实现用 `math.fsum`（精确求和）。这里用 `long double` 累加：单次舍入 1e-19 量级，
/// 在 92 万样本上远小于 1e-6 的对拍预算（`double` 朴素求和在同一批样本上是 1e-13 量级，
/// 也够，但 `band²` 是「一堆正小数相加」，多留一位不心疼）。
double sumLike(const double* vals, const std::vector<size_t>& idx)
{
    long double acc = 0.0L;
    for (const size_t i : idx)
        acc += static_cast<long double>(vals[i]);
    return static_cast<double>(acc);
}

double sumSquaresLike(const double* a, const double* b, const std::vector<size_t>& idx)
{
    long double acc = 0.0L;
    for (const size_t i : idx) {
        const long double d = static_cast<long double>(a[i]) - static_cast<long double>(b[i]);
        acc += d * d;
    }
    return static_cast<double>(acc);
}

/// NaN 一律排到最后：`std::sort` 裸比 NaN 不是合法严格弱序（越界是实打实的 UB），
/// 而「分位取到 NaN」比「分位取到最大有限值」更糟——前者在表里是空白，后者至少还是个读数。
void sortForPercentile(std::vector<double>& v)
{
    std::sort(v.begin(), v.end(), [](double a, double b) {
        if (std::isnan(a))
            return false;
        if (std::isnan(b))
            return true;
        return a < b;
    });
}

/// `analyze.py: pct` 的**逐字**移植（`min(len-1, max(0, int(round(q*(len-1)))))`）。
/// `nearbyint` = 默认舍入模式（FE_TONEAREST = 四舍六入五成双）= Python 的 `round`。
/// ⚠ 与本仓 `temporal_residual.h` 的 `percentileOf`（`floor(p·n)`）**不是同一把尺**，
/// 理由与两处差一个名次的具体后果 → 头注「坑 2」。
double pctRef(std::vector<double>& unsorted, double q)
{
    if (unsorted.empty())
        return kNaN;
    sortForPercentile(unsorted);
    const double scaled = q * static_cast<double>(unsorted.size() - 1);
    long long i = static_cast<long long>(std::nearbyint(scaled));
    i = std::max(0LL, std::min(static_cast<long long>(unsorted.size() - 1), i));
    return unsorted[static_cast<size_t>(i)];
}

/// 一条线（行或列）的前缀和盒均值。加数序列与参考实现**逐字同序**：
/// `row[:1]*r + row + row[-1:]*r`（= 夹紧边框），`out[x] = (pre[x+win] − pre[x]) / win`。
/// 同序 ⟹ 与 Python 的 double 逐位相同；换 `cv::blur` 会把累加序交给 SIMD，对拍就退化成
/// 「差不多对」——那正是 AGENTS 哲学第 1 条点名的形态。
void boxPass1d(const double* src, double* dst, int n, int stride, int r)
{
    const int win = 2 * r + 1;
    std::vector<double> pre(static_cast<size_t>(n + 2 * r + 1), 0.0);
    double acc = 0.0;
    for (int k = 0; k < r; ++k) {  // 左端夹紧：重复第一个
        acc += *src;
        pre[static_cast<size_t>(k + 1)] = acc;
    }
    for (int k = 0; k < n; ++k) {
        acc += src[static_cast<size_t>(k) * static_cast<size_t>(stride)];
        pre[static_cast<size_t>(r + k + 1)] = acc;
    }
    const double last = src[static_cast<size_t>(n - 1) * static_cast<size_t>(stride)];
    for (int k = 0; k < r; ++k) {  // 右端夹紧：重复最后一个
        acc += last;
        pre[static_cast<size_t>(r + n + k + 1)] = acc;
    }
    const double inv = 1.0 / static_cast<double>(win);
    for (int x = 0; x < n; ++x)
        dst[static_cast<size_t>(x) * static_cast<size_t>(stride)]
            = (pre[static_cast<size_t>(x + win)] - pre[static_cast<size_t>(x)]) * inv;
}

/// `detail.py: smooth_r` 的一遍 = 先横后竖（`box_v(box_h(...))` 的顺序照抄：换序 = 换累加序）。
/// 横向先算完整张到 `tmp`，再按列读 `tmp` 写回 `io`——列方向的前缀和依赖同行所有像素，
/// 两半之间没有共享缓冲的余地。`io` 必须连续（由 `toDouble` 保证）。
void boxPass(cv::Mat& io, int radius)
{
    cv::Mat tmp(io.size(), CV_64F);
    for (int y = 0; y < io.rows; ++y)
        boxPass1d(io.ptr<double>(y), tmp.ptr<double>(y), io.cols, 1, radius);
    for (int x = 0; x < io.cols; ++x)
        boxPass1d(tmp.ptr<double>(0) + x, io.ptr<double>(0) + x, io.rows, io.cols, radius);
}

/// 一个样本进火点累加器：非有限 = **剔除并计数**（不当 0，见 `fireflyMetric` 头注），
/// 有限 = 进分位样本 + 过四档阈值。拆出来让 `fireflyMetric` 只剩「遍历 + 收尾统计」两件事
/// （合成一个函数时认知复杂度 26 > 15 顶到工具侧护栏；这条缝本身也真实：阈值档与遍历无关）。
void fireflyAccumulate(FireflyResult& r, std::vector<double>& finite, double v)
{
    if (!std::isfinite(v)) {
        ++r.nonFinite;  // 把 NaN 当 0 = 「这张图没有火点」的假绿
        return;
    }
    finite.push_back(v);
    r.over1 += v > 1.0 ? 1 : 0;
    r.over2 += v > 2.0 ? 1 : 0;
    r.over4 += v > 4.0 ? 1 : 0;
    r.overTop += v > kFireflyTop ? 1 : 0;
}

/// 输入 → `CV_64FC1` **连续**副本（本层内部一律 double，理由 → `boxSmooth` 头注）。
cv::Mat toDouble(const cv::Mat& m, const char* who, const char* what)
{
    requireSingleFloat(m, who, what);
    cv::Mat out;
    if (m.depth() == CV_64F)
        m.copyTo(out);        // copyTo 出来的目标是连续的（ROI 传进来也被这一刀拉直）
    else
        m.convertTo(out, CV_64F);  // 32F → 64F 是精确扩展，不引入误差
    return out;
}

/// 一列数求均值（块 std 的 mean 用；`analyze.py: block_std` 的 `fsum(out)/len(out)` 同口径）。
double meanOf(const std::vector<double>& v)
{
    long double acc = 0.0L;
    for (const double x : v)
        acc += static_cast<long double>(x);
    return static_cast<double>(acc / static_cast<long double>(v.size()));
}

/// 一块 `block×block` 里落在掩膜内的像素数（区域覆盖门的分子）。空掩膜 = 整块都算。
/// 拆出来不是为了省行数：覆盖门与块内统计的**改动原因**从来不同（前者随「区域怎么定义」变，
/// 后者随「标准差按哪些像素算」变），合在一个函数里时认知复杂度也会顶到护栏。
int maskedPixelsInBlock(const cv::Mat& mask, int by, int bx, int block)
{
    if (mask.empty())
        return block * block;
    int covered = 0;
    for (int j = 0; j < block; ++j) {
        const uint8_t* mrow = mask.ptr<uint8_t>(by + j) + bx;
        for (int i = 0; i < block; ++i)
            covered += mrow[i] != 0 ? 1 : 0;
    }
    return covered;
}

/// 一块的总体标准差（除以 n，不是 n−1）。**两遍**：先求均值再求离差平方和——单遍
/// `E[x²]−E[x]²` 在「DC 远大于起伏」的图上是相消减法，会把细节吃掉（本层量的就是细节）。
/// 口径 = `analyze.py: block_std` 的块内算法（那里是 `fsum`，这里是 `long double` 累加）。
double blockStdOfBlock(const cv::Mat& d, int by, int bx, int block)
{
    const int n = block * block;
    long double sum = 0.0L;
    for (int j = 0; j < block; ++j) {
        const double* row = d.ptr<double>(by + j) + bx;
        for (int i = 0; i < block; ++i)
            sum += static_cast<long double>(row[i]);
    }
    const double mean = static_cast<double>(sum / static_cast<long double>(n));
    long double var = 0.0L;
    for (int j = 0; j < block; ++j) {
        const double* row = d.ptr<double>(by + j) + bx;
        for (int i = 0; i < block; ++i) {
            const long double dv = static_cast<long double>(row[i]) - static_cast<long double>(mean);
            var += dv * dv;
        }
    }
    return std::sqrt(static_cast<double>(var / static_cast<long double>(n)));
}

}  // namespace

cv::Mat median3Despike(const cv::Mat& luma)
{
    constexpr const char* kWho = "median3Despike";
    const cv::Mat src = toDouble(luma, kWho, "luma");
    cv::Mat out;
    src.copyTo(out);  // `out = list(luma)`：先整张打底（边框那一圈就靠它原样保留）
    if (src.rows < 3 || src.cols < 3)
        return out;  // 参考实现的 `range(1, h-1)` 在这种尺寸上就是空循环 = 原样返回
    // 逐字照 `analyze.py: median3`：`out = list(luma)` 打底，只重写内部一圈（**边框原样保留**）。
    // 🔴 **读 `src` 写 `out` 两份缓冲**，不许原地：参考实现的邻居取自未过滤的 `luma`，原地做
    // 就成「上面几行已经滤过」的滑动中值 —— 实测这条差别在 1280×720 全屏上值 **2.4% 的 DCR_rms**
    // （0.18768 vs 0.19229，对拍当场红）。
    // 取第 5 小（下标 4）= 参考实现的 `sorted(...)[4]`（中值只认第几个，不认同值之间的先后）。
    double nb[9];
    for (int y = 1; y < src.rows - 1; ++y) {
        const double* up = src.ptr<double>(y - 1);
        const double* md = src.ptr<double>(y);
        const double* dn = src.ptr<double>(y + 1);
        double* dst = out.ptr<double>(y);
        for (int x = 1; x < src.cols - 1; ++x) {
            nb[0] = up[x - 1]; nb[1] = up[x]; nb[2] = up[x + 1];
            nb[3] = md[x - 1]; nb[4] = md[x]; nb[5] = md[x + 1];
            nb[6] = dn[x - 1]; nb[7] = dn[x]; nb[8] = dn[x + 1];
            std::nth_element(nb, nb + 4, nb + 9);
            dst[x] = nb[4];
        }
    }
    return out;
}

cv::Mat despike2x2(const cv::Mat& src)
{
    constexpr const char* kWho = "despike2x2";
    const cv::Mat d = toDouble(src, kWho, "src");
    cv::Mat out(d.size(), CV_64F);
    // 逐字照 `detail.py: despike_2x2`：`(p(x,y)+p(x1,y)+p(x,y1)+p(x1,y1)) * 0.25`，
    // x1/y1 = 夹紧的下一个下标；**边框也算**（与 `median3` 的「边框原样」不对称——参考实现
    // 就是这样，照抄不改；改成对称 = 换口径，与它已落盘的表和锚点全部不可比）。
    for (int y = 0; y < d.rows; ++y) {
        const int y1 = std::min(d.rows - 1, y + 1);
        const double* r0 = d.ptr<double>(y);
        const double* r1 = d.ptr<double>(y1);
        double* dst = out.ptr<double>(y);
        for (int x = 0; x < d.cols; ++x) {
            const int x1 = std::min(d.cols - 1, x + 1);
            dst[x] = (r0[x] + r0[x1] + r1[x] + r1[x1]) * 0.25;
        }
    }
    return out;
}

cv::Mat despiked(const cv::Mat& luma, DespikeStage stage)
{
    switch (stage) {
    case DespikeStage::None:
        return toDouble(luma, "despiked", "luma");
    case DespikeStage::Median3:
        return median3Despike(luma);
    case DespikeStage::Median3Then2x2:
        return despike2x2(median3Despike(luma));
    }
    // 不写 default：新加档位时 -Wswitch 直接点名这一行（穷尽 switch 不写 default → AGENTS 第 4 条）
    badInput("despiked", "未知的 DespikeStage 档位");
}

cv::Mat boxSmooth(const cv::Mat& src, int radius, int passes)
{
    constexpr const char* kWho = "boxSmooth";
    cv::Mat cur = toDouble(src, kWho, "src");
    if (radius <= 0 || passes <= 0)
        return cur;  // `smooth_r` 的直通档（频响标定的参考也走这一份实现）
    for (int p = 0; p < passes; ++p)
        boxPass(cur, radius);
    return cur;
}

/// 带通两端 + 掩膜 → `DcrResult`。**这就是原来 `dcrOnDespiked` 里滤波之后的那半截**（逐字同序：
/// `maskedIndices` 的序、`sumLike`/`sumSquaresLike` 的 `long double` 累加、ratios 的构造序、
/// `pctRef` 的分位口径全部不动）。老入口与新场路径共用它 ⟹ 两条调用面之间没有第二个口径。
DcrResult dcrAggregate(
    const cv::Mat& lo, const cv::Mat& hi, double darkFloor, const cv::Mat& mask, const char* who)
{
    validateMask(mask, who);
    if (!mask.empty())
        requireSameSize(lo, mask, who);
    const std::vector<size_t> idx = maskedIndices(mask, lo.total());
    DcrResult r;
    r.rms = r.med = kNaN;
    r.maskPx = static_cast<int64_t>(idx.size());
    if (r.maskPx < kRegionMinPx)
        return r;  // 🔴 不给 0 当读数（见头注：0 会被读成「这个区域零细节」这个结论）

    const double* plo = lo.ptr<double>(0);
    const double* phi = hi.ptr<double>(0);
    // 分母先算：`floor = δ·|meanDC|`（**相对**地板），`rms` 的分母再 `+ EPS`（头注「坑 1」）。
    const double meanDc = sumLike(phi, idx) / static_cast<double>(idx.size());
    const double absMeanDc = std::fabs(meanDc);
    const double floorAbs = darkFloor * absMeanDc;
    const double sq = sumSquaresLike(plo, phi, idx);
    std::vector<double> ratios;
    ratios.reserve(idx.size());
    for (const size_t i : idx) {
        const double band = std::fabs(plo[i] - phi[i]);
        ratios.push_back(band / std::max(std::fabs(phi[i]), floorAbs));
    }
    r.rms = std::sqrt(sq / static_cast<double>(idx.size())) / (absMeanDc + kDcrEps);
    r.med = pctRef(ratios, 0.50);  // `detail.py: detail` 的 `DCR_med = pct(ratios, 0.50)`
    return r;
}

/// DCR 参数的合法性（原 `dcrOnDespiked` 里的三条守卫，**文案逐字保留**；搬到场创建这一步的
/// 理由是：场建一次、区域用 N 次，参数坏了要在建场时就响，而不是第一个区域才响）。
void requireDcrParams(const char* who, const DcrParams& p)
{
    if (p.rSmall <= 0 || p.rBig <= 0 || p.passes <= 0)
        badInput(who, "半径与遍数必须 > 0（rSmall=" + std::to_string(p.rSmall)
                + " rBig=" + std::to_string(p.rBig) + " passes=" + std::to_string(p.passes)
                + "）：直通档不是带通（`smooth_r` 的 r≤0 只给频响标定当参照），拿它出读数 = 假数");
    if (p.rSmall > p.rBig)
        badInput(who, "rSmall 必须 ≤ rBig（收到 " + std::to_string(p.rSmall) + " > "
                + std::to_string(p.rBig) + "）：带通反号会让 band 变负，rms 仍为正 = 无声的错");
    if (p.darkFloor < 0.0)
        badInput(who, "darkFloor 必须 ≥ 0（收到 " + std::to_string(p.darkFloor)
                + "）：负值等于**静默关掉地板**（max 永远取 |hi|）⟹ 暗区那片变成除以 ≈0，"
                  "比值溢出成 inf 被下游当「极大细节」");
}

DcrField makeDcrField(const cv::Mat& despiked, const DcrParams& p)
{
    constexpr const char* kWho = "dcrOnDespiked";
    requireDcrParams(kWho, p);
    cv::Mat d = toDouble(despiked, kWho, "d");
    DcrField f;
    f.lo = boxSmooth(d, p.rSmall, p.passes);
    f.hi = boxSmooth(std::move(d), p.rBig, p.passes);
    f.params = p;
    return f;
}

DcrField makeDcrFieldFromLuma(const cv::Mat& luma, const DcrParams& p, DespikeStage stage)
{
    return makeDcrField(despiked(luma, stage), p);
}

DcrResult dcrFromField(const DcrField& f, const cv::Mat& mask)
{
    return dcrAggregate(f.lo, f.hi, f.params.darkFloor, mask, "dcrFromField");
}

BlockStdField makeBlockStdField(const cv::Mat& luma, int block)
{
    constexpr const char* kWho = "blockStdMetric";
    const cv::Mat d = toDouble(luma, kWho, "luma");
    if (block <= 0)
        badInput(kWho, "block 必须 > 0");
    BlockStdField f;
    f.block = block;
    f.px = d.size();
    // 块网格照 `analyze.py: block_std` 的 `range(0, h-bs+1, bs)`：右/下不足一块**丢掉**，不补边。
    const int rows = d.rows / block;
    const int cols = d.cols / block;
    f.grid = cv::Mat(rows, cols, CV_64FC1);
    for (int r = 0; r < rows; ++r) {
        double* dst = f.grid.ptr<double>(r);
        for (int c = 0; c < cols; ++c)
            dst[c] = blockStdOfBlock(d, r * block, c * block, block);
    }
    return f;
}

BlockStdResult blockStdFromField(const BlockStdField& f, const cv::Mat& mask)
{
    constexpr const char* kWho = "blockStdMetric";
    validateMask(mask, kWho);
    if (!mask.empty() && (mask.rows != f.px.height || mask.cols != f.px.width))
        badInput(kWho, "mask 尺寸 " + std::to_string(mask.cols) + "x" + std::to_string(mask.rows)
                + " 与图 " + std::to_string(f.px.width) + "x" + std::to_string(f.px.height)
                + " 不符：逐像素掩膜没有定义");
    BlockStdResult r;
    r.mean = r.p99 = r.max = kNaN;
    std::vector<double> stds;
    const int need = f.block * f.block;  // 「≥50% 在掩膜内」= 覆盖数*2 ≥ 块面积（整数比，不碰浮点）
    for (int row = 0; row < f.grid.rows; ++row) {
        const double* gridRow = f.grid.ptr<double>(row);
        const int by = row * f.block;
        for (int col = 0; col < f.grid.cols; ++col) {
            const int bx = col * f.block;
            if (maskedPixelsInBlock(mask, by, bx, f.block) * 2 < need)
                continue;  // 掩膜外的块不进低频噪声列（否则「区域很干净」会被边缘带读脏）
            // 统计口径 = **整块** bs×bs 个像素（参考实现的块里没有掩膜；掩膜只决定计不计入这块）
            stds.push_back(gridRow[col]);
        }
    }
    if (stds.empty())
        return r;  // blocks = 0：区域太小 ⟹ 三个统计量保持 NaN（**不是 0**，见结构体注释）
    r.blocks = static_cast<int64_t>(stds.size());
    r.mean = meanOf(stds);
    r.p99 = pctRef(stds, 0.99);
    sortForPercentile(stds);
    r.max = stds.back();  // `analyze.py: block_std` 的 `s[-1]`
    return r;
}

cv::Mat toLuma64(const cv::Mat& luma) { return toDouble(luma, "toLuma64", "luma"); }

FireflyResult fireflyOnLuma64(const cv::Mat& luma64, const cv::Mat& mask)
{
    constexpr const char* kWho = "fireflyMetric";
    const cv::Mat d = luma64;  // 已经是 `toLuma64` 的连续 double 副本（不再拷贝）
    validateMask(mask, kWho);
    if (!mask.empty())
        requireSameSize(d, mask, kWho);
    FireflyResult r;
    r.p999 = r.max = kNaN;
    std::vector<double> finite;
    finite.reserve(d.total());
    const bool full = mask.empty();
    for (int y = 0; y < d.rows; ++y) {
        const double* row = d.ptr<double>(y);
        const uint8_t* mrow = full ? nullptr : mask.ptr<uint8_t>(y);
        for (int x = 0; x < d.cols; ++x) {
            if (!full && mrow[x] == 0)
                continue;
            fireflyAccumulate(r, finite, row[x]);
        }
    }
    r.samples = static_cast<int64_t>(finite.size());
    if (r.samples == 0)
        return r;  // 计数仍是实数 0（它们本来就是计数），只有统计量保持 NaN
    r.p999 = pctRef(finite, 0.999);  // `analyze.py: stats` 的 `p99_9`（同一把 `pct`）
    sortForPercentile(finite);
    r.max = finite.back();
    return r;
}

DcrResult dcrOnDespiked(const cv::Mat& d, const cv::Mat& mask, const DcrParams& p)
{
    // 🔴 薄壳，不是第二条实现：建场 + 聚合一次 = 原来那一个函数的两步（顺序也是先滤波后聚合）。
    return dcrFromField(makeDcrField(d, p), mask);
}

DcrResult dcrMetric(const cv::Mat& luma, const cv::Mat& mask, const DcrParams& p,
    DespikeStage stage)
{
    return dcrFromField(makeDcrFieldFromLuma(luma, p, stage), mask);
}

BlockStdResult blockStdMetric(const cv::Mat& luma, const cv::Mat& mask, int block)
{
    return blockStdFromField(makeBlockStdField(luma, block), mask);
}

FireflyResult fireflyMetric(const cv::Mat& luma, const cv::Mat& mask)
{
    return fireflyOnLuma64(toLuma64(luma), mask);
}

}  // namespace Knodax::imgqa
