// rtgi_motion_metric.cpp —— `imgqa rtgi-motion` 的纯度量层（口径与拆缝理由 → `rtgi_motion_metric.h`）。
//
// 本文件不读文件、不启引擎、不打印（打印在 `rtgi_motion.cpp`）。三个复用点写死在这里，
// 任何一处「顺手自己算」都会造出第二份会漂的口径（AGENTS 哲学第 1 条）：
//   · 字节域 Rec.709 luma = `byteLuma`（`shadow_softness.cpp`，`imgqa.h` 声明）；
//   · 梯度本体 = `sobelAbsGrad`（`temporal_residual_metric.cpp`）；
//   · 分位下标 = `percentileOf`（同上；`p·n` 取整口径与 temporal-motion / temporal-residual
//     的分带**同一个函数**，两条判据的「边缘」才是同一个区域）。
#include "rtgi_motion_metric.h"

#include "imgqa.h"
#include "rtgi_dolly_metric.h"  // rtgiClipFractions（削顶/压黑共用那一份算子；本层不抄第二份）
#include "temporal_residual.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include <opencv2/imgproc.hpp>  // cv::threshold / cv::absdiff（changed 掩码从字节 luma 派生）

namespace RGL::imgqa {
namespace {

// `kNaN` = 头里那枚常量的别名（口径只在 `rtgi_motion_metric.h` 定义一次；本文件历史上有
// 二十来个使用点，全部改名的收益是 0，留别名而不开第二份值）。
constexpr double kNaN = kRtgiMotionNaN;

void assertLuma(const cv::Mat& m, const char* what)
{
    if (m.empty() || m.type() != CV_64FC1)
        throw std::runtime_error(std::string("rtgi-motion 度量层：") + what
            + " 必须是 CV_64FC1 非空图（字节域 luma 由 byteLuma 产出，别喂 BGR）");
}

void assertSameSize(const cv::Mat& a, const cv::Mat& b, const char* what)
{
    if (a.size() != b.size())
        throw std::runtime_error(std::string("rtgi-motion 度量层：") + what
            + " 两图尺寸不同 = 不是同一帧网格，逐像素差没有定义");
}

/// mask（CV_8UC1，空 = 全帧）转「可索引」形态：空掩码走全帧分支，非空按字节判零。
/// 尺寸一致性由调用侧保证（带 / changed 掩码都从同一张 luma 派生），本层不重复检查。
struct MaskView {
    cv::Mat m;       ///< 声明顺序 = 初始化顺序（-Wreorder-ctor：先 mask 后 all）
    bool all = true;
    explicit MaskView(const cv::Mat& mask) : m(mask), all(mask.empty())
    {
        if (!all && m.type() != CV_8UC1)
            throw std::runtime_error("rtgi-motion 度量层：mask 必须是 CV_8UC1 或空");
        // 尺寸一致性由调用侧保证（带 / changed 掩码都从同一张 luma 派生），本层不重复检查。
    }
    [[nodiscard]] bool on(int y, int x) const
    {
        return all || m.at<uchar>(y, x) != 0;
    }
};

}  // namespace

RtgiMotionBand rtgiEdgeBand(const cv::Mat& grad, double p)
{
    assertLuma(grad, "梯度图");
    if (!(p > 0.0 && p <= 1.0))
        throw std::runtime_error("rtgi-motion：边缘带分位 p 必须落在 (0, 1]（给了 "
            + std::to_string(p) + "）——p>1 是空带伪装成参数，p<=0 是整帧伪装成边缘带");
    RtgiMotionBand band;
    // 分位样本 = 全帧梯度升序（含 0——阈值按**全帧**分位取，与 temporal-motion 的
    // `--edge-pct` 同口径；带内再叠 grad>0 的条件见头注口径 ②）。
    std::vector<double> sorted;
    sorted.reserve(grad.total());
    for (int y = 0; y < grad.rows; ++y) {
        const double* row = grad.ptr<double>(y);
        sorted.insert(sorted.end(), row, row + grad.cols);
    }
    std::sort(sorted.begin(), sorted.end());
    band.thr = percentileOf(sorted, p);
    band.mask = cv::Mat(grad.rows, grad.cols, CV_8UC1, cv::Scalar(0));
    for (int y = 0; y < grad.rows; ++y) {
        const double* row = grad.ptr<double>(y);
        uchar* out = band.mask.ptr<uchar>(y);
        for (int x = 0; x < grad.cols; ++x)
            if (row[x] >= band.thr && row[x] > 0.0) {
                out[x] = 255;
                ++band.pixels;
            }
    }
    if (band.pixels == 0)
        band.thr = 0.0;  // 空带的阈值读数没有意义，归零让回显不出「thr=1e-18 带=0px」的怪话
    return band;
}

double rtgiMeanLuma(const cv::Mat& luma, const cv::Mat& mask)
{
    assertLuma(luma, "luma");
    const MaskView vm(mask);
    double sum = 0.0;
    int64_t n = 0;
    for (int y = 0; y < luma.rows; ++y) {
        const double* row = luma.ptr<double>(y);
        for (int x = 0; x < luma.cols; ++x)
            if (vm.on(y, x)) {
                sum += row[x];
                ++n;
            }
    }
    return n > 0 ? sum / static_cast<double>(n) : kNaN;
}

/// 单方向（水平或垂直）相邻对的 |Δluma| 累加：`dy/dx` = 配对偏移，mask 非空时要求**两端都在带内**。
/// 拆出本函数的触发点 = 样式护栏（两方向 + mask 判定挤一个函数认知 16 > 15），缝 = 一个方向
/// 一件事；两方向的和在这里合并（口径「合并均值」见声明处）。
void accumulateAdjAbsDiff(const cv::Mat& luma, const MaskView& vm, int dy, int dx, double& sum,
    int64_t& n)
{
    for (int y = 0; y + dy < luma.rows; ++y) {
        const double* row = luma.ptr<double>(y);
        const double* row2 = luma.ptr<double>(y + dy);
        for (int x = 0; x + dx < luma.cols; ++x)
            if (vm.on(y, x) && vm.on(y + dy, x + dx)) {
                sum += std::abs(row2[x + dx] - row[x]);
                ++n;
            }
    }
}

double rtgiSpatialNoise(const cv::Mat& luma, const cv::Mat& mask, int64_t* pairs)
{
    assertLuma(luma, "luma");
    const MaskView vm(mask);
    double sum = 0.0;
    int64_t n = 0;
    // 水平 + 垂直**合并**成一个均值（与去噪第一刀工装的 spatial_noise 同式：它也是把两个方向
    // 的 |Δ| 累进同一个 acc/cnt）。相邻对要求**两端都在带内**：跨带边的差吃的是
    // 「带内 vs 带外」的对比（边缘带里 = 边缘自身的跳变），会把「带内噪声」读成「边缘强度」。
    accumulateAdjAbsDiff(luma, vm, 0, 1, sum, n);
    accumulateAdjAbsDiff(luma, vm, 1, 0, sum, n);
    if (pairs)
        *pairs = n;
    return n > 0 ? sum / static_cast<double>(n) : kNaN;
}

double rtgiTemporalResidual(const cv::Mat& a, const cv::Mat& b, const cv::Mat& mask)
{
    assertLuma(a, "luma[k]");
    assertLuma(b, "luma[k-1]");
    assertSameSize(a, b, "相邻帧");
    const MaskView vm(mask);
    double sum = 0.0;
    int64_t n = 0;
    for (int y = 0; y < a.rows; ++y) {
        const double* ra = a.ptr<double>(y);
        const double* rb = b.ptr<double>(y);
        for (int x = 0; x < a.cols; ++x)
            if (vm.on(y, x)) {
                sum += std::abs(ra[x] - rb[x]);
                ++n;
            }
    }
    return n > 0 ? sum / static_cast<double>(n) : kNaN;
}

RtgiMotionSeries rtgiMotionSeriesStats(const std::vector<cv::Mat>& lumas, double edgePct)
{
    if (lumas.empty())
        throw std::runtime_error("rtgi-motion：帧序列为空 = /shotburst 没拿到图，不出数");
    for (const auto& m : lumas)
        assertSameSize(lumas.front(), m, "同臂相邻帧");

    RtgiMotionSeries s;
    s.full.reserve(lumas.size());
    s.edge.reserve(lumas.size());
    s.bands.reserve(lumas.size());
    for (size_t k = 0; k < lumas.size(); ++k) {
        const cv::Mat& cur = lumas[k];
        RtgiMotionBand band = rtgiEdgeBand(sobelAbsGrad(cur), edgePct);
        RtgiMotionFrameStat f{};
        f.pixels = static_cast<int64_t>(cur.total());  // 整帧恒非空（空图进不来，assertLuma 挡掉）
        f.meanLuma = rtgiMeanLuma(cur);
        f.spatialNoise = rtgiSpatialNoise(cur);
        f.temporalResidual = k > 0 ? rtgiTemporalResidual(cur, lumas[k - 1]) : kNaN;
        RtgiMotionFrameStat e{};
        if (!band.empty()) {
            e.meanLuma = rtgiMeanLuma(cur, band.mask);
            e.spatialNoise = rtgiSpatialNoise(cur, band.mask);
            e.temporalResidual
                = k > 0 ? rtgiTemporalResidual(cur, lumas[k - 1], band.mask) : kNaN;
            e.pixels = band.pixels;
        }
        else {
            // 空带 = 三个量**无定义**（NaN），`empty()` 是出声通道——留默认 0.0 会被读成
            // 「带内噪声为 0 = 很干净」，那是把「没样本」粉饰成「样本很好」（selftest 钉这条）。
            e.meanLuma = e.spatialNoise = e.temporalResidual = kNaN;
        }
        s.full.push_back(f);
        s.edge.push_back(e);
        s.bands.push_back(std::move(band));
    }
    return s;
}

RtgiMotionAbStat rtgiMotionAbPair(const cv::Mat& lumaA, const cv::Mat& lumaB,
    const cv::Mat& prevA, const cv::Mat& prevB)
{
    assertLuma(lumaA, "lumaA");
    assertLuma(lumaB, "lumaB");
    assertSameSize(lumaA, lumaB, "A/B 同帧号");
    RtgiMotionAbStat r;
    cv::Mat d, changed;
    cv::absdiff(lumaA, lumaB, d);
    cv::threshold(d, changed, kRtgiMotionChangedThr, 255.0, cv::THRESH_BINARY);
    changed.convertTo(changed, CV_8UC1);
    r.changedPixels = cv::countNonZero(changed);
    r.changedFraction = static_cast<double>(r.changedPixels) / static_cast<double>(d.total());
    std::vector<double> sorted;
    sorted.reserve(d.total());
    for (int y = 0; y < d.rows; ++y) {
        const double* row = d.ptr<double>(y);
        sorted.insert(sorted.end(), row, row + d.cols);
    }
    std::sort(sorted.begin(), sorted.end());
    double sum = 0.0;
    for (const double v : sorted)
        sum += v;
    r.meanD = sum / static_cast<double>(sorted.size());  // 真均值（percentile 不是均值的替身）
    r.p99D = percentileOf(sorted, 0.99);
    if (r.changedPixels > 0) {
        r.spatialNoiseA = rtgiSpatialNoise(lumaA, changed);
        r.spatialNoiseB = rtgiSpatialNoise(lumaB, changed);
        r.meanLumaA = rtgiMeanLuma(lumaA, changed);
        r.meanLumaB = rtgiMeanLuma(lumaB, changed);
        const bool havePrev = !prevA.empty() && !prevB.empty();
        r.temporalResidualA = havePrev ? rtgiTemporalResidual(lumaA, prevA, changed) : kNaN;
        r.temporalResidualB = havePrev ? rtgiTemporalResidual(lumaB, prevB, changed) : kNaN;
    }
    else {  // changed 空集（A/A 的期望形态）：六个条件统计量全 NaN，调用侧按 changedEmpty() 出「—」
        r.spatialNoiseA = r.spatialNoiseB = r.temporalResidualA = r.temporalResidualB
            = r.meanLumaA = r.meanLumaB = kNaN;
    }
    return r;
}

RtgiMotionDollyRate rtgiMotionDollyRate(const std::array<double, 3>& posPre,
    const std::array<double, 3>& posPost, const std::array<double, 3>& viewDir, long frames)
{
    // 头注已写：分母与视线两条退化路径一律 `valid = false` + 全 NaN，**不猜**一个速率。
    // 调用侧（G1）把它读成「无从求值」而不是「位移为 0」——后者与「frame_dolly 键没生效」
    // 是同一种误读，而这条守卫存在的唯一理由就是抓住那种形态。
    RtgiMotionDollyRate r;
    r.frames = frames;
    if (frames <= 0)
        return r;
    const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const double viewLen = std::sqrt(dot(viewDir, viewDir));
    if (!(viewLen > 1e-12))
        return r;
    const std::array<double, 3> disp{ posPost[0] - posPre[0], posPost[1] - posPre[1],
        posPost[2] - posPre[2] };
    r.distance = std::sqrt(dot(disp, disp));
    // 侧向残差走**叉积**而不是「先求模长再减去沿视线分量」：后者是两个几乎相等的数相减，
    // 而这条判据要的正是「残差远小于位移」（1e-3 相对量）——点积版的相对误差会淹没信号。
    const std::array<double, 3> cross{ disp[1] * viewDir[2] - disp[2] * viewDir[1],
        disp[2] * viewDir[0] - disp[0] * viewDir[2], disp[0] * viewDir[1] - disp[1] * viewDir[0] };
    const double along = dot(disp, viewDir) / viewLen;  // 带符号：与 viewDir 同向 = 推进
    const double off = std::sqrt(dot(cross, cross)) / viewLen;
    const double f = static_cast<double>(frames);
    r.valid = true;
    r.perFrame = r.distance / f;
    r.alongPerFrame = along / f;
    r.offPerFrame = off / f;
    return r;
}

double rtgiLumaRatio(const std::vector<cv::Mat>& lumasA, const std::vector<cv::Mat>& lumasB)
{
    if (lumasA.empty() || lumasB.empty())
        throw std::runtime_error("rtgi-motion：亮度比要两臂都非空（一臂没帧 = 采集坏了）");
    const auto totalMean = [](const std::vector<cv::Mat>& ls) {
        double sum = 0.0;
        int64_t n = 0;
        for (const auto& m : ls) {
            assertLuma(m, "luma");
            cv::Scalar s = cv::sum(m);
            sum += s[0];
            n += static_cast<int64_t>(m.total());
        }
        return sum / static_cast<double>(n);
    };
    const double a = totalMean(lumasA);
    const double b = totalMean(lumasB);
    return a > 0.0 ? b / a : kNaN;
}

RtgiLumaDistribution rtgiMotionLumaDistribution(const std::vector<cv::Mat>& lumas)
{
    if (lumas.empty())
        throw std::runtime_error("rtgi-motion：亮度分布要至少一帧（没采到图 ≠ 一帧全黑的分布）");
    RtgiLumaDistribution d;
    double mean = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    for (const auto& m : lumas) {
        assertLuma(m, "luma");
        // 逐帧排序取分位（**不**跨帧池化，口径与理由 → 声明处）。valuesInMask 空掩码 = 全图。
        std::vector<double> sorted = valuesInMask(m, {});
        std::sort(sorted.begin(), sorted.end());
        mean += cv::mean(m)[0];
        p50 += percentileOf(sorted, 0.50);
        p95 += percentileOf(sorted, 0.95);
        const auto clip = rtgiClipFractions(m);
        d.clipHi += clip.first;
        d.clipLo += clip.second;
        ++d.frames;
    }
    const double n = static_cast<double>(d.frames);
    d.mean = mean / n;
    d.p50 = p50 / n;
    d.p95 = p95 / n;
    d.clipHi /= n;
    d.clipLo /= n;
    return d;
}

RtgiSpikeProminence rtgiMotionSpikeProminence(const std::vector<double>& xs, const double factor)
{
    if (!(factor > 1.0))
        throw std::runtime_error("rtgi-motion：尖峰判据的 factor 必须 > 1（给了 "
            + std::to_string(factor) + "）——factor ≤ 1 时「尖峰」与「本底」是同一格，"
              "计数退化成样本数，那条读数就没有内容");
    RtgiSpikeProminence s;
    std::vector<double> v;
    v.reserve(xs.size());
    for (const double x : xs)
        if (!std::isnan(x))
            v.push_back(x);
    s.samples = static_cast<int64_t>(v.size());
    if (v.empty())
        return s;  // 全 NaN（首帧 + 空带帧）：四个读数留 NaN、spikes 留 −1 = 无从判
    std::sort(v.begin(), v.end());
    s.baseline = percentileOf(v, 0.50);
    s.peak = v.back();
    if (!s.defined())
        return s;  // 本底 ≤ 0（附件全黑 / 逐帧同值）：比值的分母没有定义，不编一个数出来
    s.prominence = s.peak / s.baseline;
    const double thr = factor * s.baseline;
    s.spikes = 0;
    for (const double x : v)
        if (x >= thr)
            ++s.spikes;
    return s;
}

RtgiWholeTurnHint rtgiWholeTurnFrame(double yawDegPerFrame, long targetFrame)
{
    if (!(yawDegPerFrame > 0.0))
        throw std::runtime_error(
            "rtgi-motion：整圈提示要正的每帧角（0 = 门不开，压根没有累计转角）");
    // 第几圈：k = target·每帧角 / 360，取最近整数（k = 0 时锚点会落到第 0 帧 = 连热身都没有，
    // 所以下限 1 圈）。帧号 = k·360/每帧角，四舍五入到整帧；残差 = 那一帧的累计转角离整圈多远。
    const double turns = static_cast<double>(targetFrame) * yawDegPerFrame / 360.0;
    long k = std::lround(turns);
    if (k < 1)
        k = 1;
    const long frame = std::lround(static_cast<double>(k) * 360.0 / yawDegPerFrame);
    const double swept = static_cast<double>(frame) * yawDegPerFrame;
    const double residual = std::abs(std::remainder(swept, 360.0));
    return {frame, residual};
}

}  // namespace RGL::imgqa
