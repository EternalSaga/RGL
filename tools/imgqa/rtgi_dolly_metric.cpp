// rtgi_dolly_metric.cpp —— `imgqa rtgi-dolly` 的纯度量层实现（口径与立命点 → 本文件同名头的头注）。
//
// 本文件**不许**出现引擎、文件 IO、`printf`：它只吃数字/图、吐数字。出现了就等于把
// 「selftest 能闭式直测」这条缝焊死（先例 = `rtgi_motion_metric.cpp` 的同一条纪律）。
#include "rtgi_dolly_metric.h"

#include "rtgi_motion_metric.h"  // 字节域 luma 上的三个统计算子（唯一出处，不抄第二份）
#include "temporal_residual.h"   // percentileOf / sobelAbsGrad / BistroCam

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double dot3(const std::array<double, 3>& a, const std::array<double, 3>& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/// `s` 按 `sep` 切段（不丢空段：空段就是形状错，必须让调用侧看见而不是被静默吞掉）。
std::vector<std::string> splitOn(const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    for (const char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        }
        else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

/// 一枚十进制数：整段必须被吃干净（`std::stod` 默认带尾垃圾也返回），且必须是有限数。
std::optional<double> parseNumber(const std::string& tok)
{
    const size_t b = tok.find_first_not_of(" \t");
    const size_t e = tok.find_last_not_of(" \t");
    if (b == std::string::npos)
        return std::nullopt;
    const std::string t = tok.substr(b, e - b + 1);
    try {
        size_t used = 0;
        const double v = std::stod(t, &used);
        if (used != t.size() || !std::isfinite(v))
            return std::nullopt;
        return v;
    }
    catch (const std::exception&) {
        return std::nullopt;
    }
}

std::optional<std::array<double, 3>> parseVec3(const std::string& field)
{
    const std::vector<std::string> parts = splitOn(field, ',');
    if (parts.size() != 3)
        return std::nullopt;
    std::array<double, 3> out{};
    for (size_t i = 0; i < 3; ++i) {
        const std::optional<double> v = parseNumber(parts[i]);
        if (!v)
            return std::nullopt;
        out[i] = *v;
    }
    return out;
}

}  // namespace

std::optional<RtgiDollyPose> rtgiDollyPoseFromSpec(std::string_view spec)
{
    const std::vector<std::string> fields = splitOn(std::string(spec), ';');
    if (fields.size() != 3)
        return std::nullopt;
    const std::optional<std::array<double, 3>> pos = parseVec3(fields[0]);
    const std::optional<std::array<double, 3>> tgt = parseVec3(fields[1]);
    const std::optional<double> fov = parseNumber(fields[2]);
    if (!pos || !tgt || !fov || !(*fov > 0.0))
        return std::nullopt;
    // position == target 在这里就拒：rtgiDollyForward 会抛，但错误消息要能点名是**规格串**的问题。
    if (*pos == *tgt)
        return std::nullopt;
    return RtgiDollyPose{ *pos, *tgt, *fov };
}

std::array<double, 3> rtgiDollyForward(const BistroCam& base)
{
    std::array<double, 3> f = { base.target[0] - base.position[0],
        base.target[1] - base.position[1], base.target[2] - base.position[2] };
    const double n = std::sqrt(dot3(f, f));
    if (!(n > 0.0))
        throw std::runtime_error(std::string("机位 ") + base.name
            + "：position == target，前向退化 ⟹ 无从定义 dolly 轴");
    for (double& v : f)
        v /= n;
    return f;
}

std::array<double, 3> rtgiDollyRight(const BistroCam& base)
{
    const std::array<double, 3> f = rtgiDollyForward(base);
    // cross(f, up)（不是 cross(up, f)：那给出屏幕**左**，两腿的位移符号会反，而阶梯看着仍对称）
    const std::array<double, 3> r = { f[1] * kRtgiMotionUp[2] - f[2] * kRtgiMotionUp[1],
        f[2] * kRtgiMotionUp[0] - f[0] * kRtgiMotionUp[2],
        f[0] * kRtgiMotionUp[1] - f[1] * kRtgiMotionUp[0] };
    const double n = std::sqrt(dot3(r, r));
    // 退化门用**相对**判据而不是绝对 eps：`cross` 的模 = sin(夹角)，视线与 up 的夹角接近 0/180°
    // 时才小；给一个 1e-9 会让「接近但还能算」的机位算出一条放大 1e9 的噪声轴。
    if (!(n > 1e-6))
        throw std::runtime_error(std::string("机位 ") + base.name
            + "：视线与世界 up 接近平行（正俯仰）⟹ 相机右向量退化，truck 轴无从定义。"
              "换 dolly 档，或先把机位俯仰改离 90°");
    std::array<double, 3> out = r;
    for (double& v : out)
        v /= n;
    return out;
}

RtgiDollyPose rtgiTranslatePose(const BistroCam& base, double distance, RtgiMotionAxis axis)
{
    if (!std::isfinite(distance))
        throw std::runtime_error("阶梯机位：位移不是有限数（NaN/Inf 进不了 RPC 报文）");
    const std::array<double, 3> axisVec
        = axis == RtgiMotionAxis::Forward ? rtgiDollyForward(base) : rtgiDollyRight(base);
    RtgiDollyPose p;
    p.fov = base.fov;  // 逐字透传：fov 不是本工具的旋钮，写死一枚 45 就是第二份真相
    for (int i = 0; i < 3; ++i) {
        const double d = distance * axisVec[i];
        p.position[i] = base.position[i] + d;
        p.target[i] = base.target[i] + d;
    }
    return p;
}

RtgiDollyPose rtgiDollyPose(const BistroCam& base, double distance)
{
    return rtgiTranslatePose(base, distance, RtgiMotionAxis::Forward);
}

const char* rtgiMotionAxisName(RtgiMotionAxis axis)
{
    return axis == RtgiMotionAxis::Forward ? "dolly（沿视线推拉）" : "truck（沿相机右向量横移）";
}

double rtgiDollyDistance(int i, double step)
{
    if (i < 0)
        throw std::runtime_error(
            "rtgi-dolly：档位下标为负（阶梯由 0 起，负下标 = 编排 bug，不是「往回退」）");
    if (!std::isfinite(step))
        throw std::runtime_error("rtgi-dolly：--step 不是有限数");
    // 🔴 乘、不加（理由 → 头注 ①）：往返两腿在同一下标上必须**逐位**同一。
    return static_cast<double>(i) * step;
}

std::vector<int> rtgiDollyLadder(int hops, bool roundtrip)
{
    if (hops < 1)
        throw std::runtime_error("rtgi-dolly：--frames 必须 ≥ 1（0 档 = 相机一步都不走 = 没有被测对象）");
    std::vector<int> seq;
    seq.reserve(static_cast<size_t>(roundtrip ? 2 * hops + 1 : hops + 1));
    for (int i = 0; i <= hops; ++i)
        seq.push_back(i);
    if (!roundtrip)
        return seq;
    for (int i = hops - 1; i >= 0; --i)  // 出场：hops−1..0（hops 与 0 都不重复采）
        seq.push_back(i);
    return seq;
}

RtgiDollyTiming rtgiDollySchedule(
    uint32_t startFrame, const std::vector<int>& ladder, uint32_t lead, uint32_t spacing)
{
    if (ladder.empty())
        throw std::runtime_error("rtgi-dolly·时序表：档位表为空（/shotburst 没有行可采 ≠ 采到 0 行）");
    if (lead < 1)
        throw std::runtime_error("rtgi-dolly·时序表：--dwell 必须 ≥ 1（0 = 写完机位当帧就采，"
                                 "写入必然还没落到帧边界，采到的是上一档的画面）");
    // lead + 2 的余量：写入落帧本身占 ≥1 帧，再加 ≥1 帧给 frameCount / shotburst 两次往返。
    // 少这一格就会让「引擎略快/略慢」直接决定采集落在第几帧 = 把彩票还给墙钟。
    if (spacing < lead + 2)
        throw std::runtime_error("rtgi-dolly·时序表：--stride 必须 ≥ --dwell + 2（间隔小于「写入"
                                 "落帧 + 两次 HTTP 往返」时锚点必然被吃掉，届时只能整段后移 = "
                                 "帧号跨进程不复现）");
    if (startFrame <= lead)
        throw std::runtime_error("rtgi-dolly·时序表：起始锚点 ≤ --dwell（第一行还没等够就采）");
    RtgiDollyTiming t;
    t.lead = lead;
    t.spacing = spacing;
    t.pose.reserve(ladder.size());
    t.anchor.reserve(ladder.size());
    t.writeBy.reserve(ladder.size());
    for (size_t k = 0; k < ladder.size(); ++k) {
        const uint32_t a = startFrame + static_cast<uint32_t>(k) * spacing;
        t.pose.push_back(ladder[k]);
        t.anchor.push_back(a);
        t.writeBy.push_back(a - lead);
    }
    return t;
}

double rtgiHopPixels(double dist, double depth, double heightPx, double fovDegrees)
{
    if (!(depth > 0.0))
        throw std::runtime_error(
            "rtgi-dolly：像移换算的深度 ≤ 0（目标在相机后方，「移动多少像素」没有定义）");
    if (!(heightPx > 0.0) || !(fovDegrees > 0.0) || fovDegrees >= 180.0)
        throw std::runtime_error("rtgi-dolly：像移换算的画幅/视场非法");
    const double focalPx = heightPx / (2.0 * std::tan(fovDegrees * 3.14159265358979323846 / 360.0));
    return std::abs(dist) * focalPx / depth;
}

RtgiSummary rtgiSummarize(const std::vector<double>& xs)
{
    std::vector<double> v;
    v.reserve(xs.size());
    for (const double x : xs)
        if (!std::isnan(x))
            v.push_back(x);
    RtgiSummary s;
    if (v.empty()) {
        s.mean = s.absMean = s.stddev = s.p50 = s.p99 = s.max = kNaN;
        return s;
    }
    double sum = 0.0, asum = 0.0;
    for (const double x : v) {
        sum += x;
        asum += std::abs(x);
    }
    const double n = static_cast<double>(v.size());
    s.mean = sum / n;
    s.absMean = asum / n;
    double var = 0.0;
    for (const double x : v)
        var += (x - s.mean) * (x - s.mean);
    s.stddev = std::sqrt(var / n);
    std::sort(v.begin(), v.end());
    s.p50 = percentileOf(v, 0.50);
    s.p99 = percentileOf(v, 0.99);
    s.max = v.back();
    s.n = static_cast<int64_t>(v.size());
    return s;
}

RtgiLagStat rtgiLagStat(const cv::Mat& dyn, const cv::Mat& refNow, const cv::Mat& refPrev,
    double signalFloor, const cv::Mat& mask)
{
    if (dyn.empty() || dyn.size() != refNow.size())
        throw std::runtime_error("rtgi-dolly·滞后：待测帧与同档静态参考尺寸不齐（逐像素差没有定义）");
    // `mask` 空 = 全屏 ⟹ 两个分子分母与加这个参数之前**逐位相同**（`rtgi-dolly` 的调用点全不传）。
    // 非空 = 分子与分母都只在这一批像素上求均值（`regions --labels --motion dolly` 的逐区域滞后比：
    // 掩膜不传下去的话，「这一片区域的滞后」就是「全屏滞后」的副本，而表里它顶着区域的名字）。
    if (!mask.empty() && mask.size() != dyn.size())
        throw std::runtime_error("rtgi-dolly·滞后：掩膜尺寸与图不符（分子分母会各自切一块像素）");
    RtgiLagStat st;
    st.lag = rtgiTemporalResidual(dyn, refNow, mask);
    st.signal = rtgiTemporalResidual(refPrev, refNow, mask);
    st.ratio = st.signal > signalFloor ? st.lag / st.signal : kNaN;
    return st;
}

std::pair<double, double> rtgiClipFractions(const cv::Mat& luma)
{
    if (luma.empty() || luma.type() != CV_64FC1)
        throw std::runtime_error("rtgi-dolly·削顶统计：输入必须是非空 CV_64FC1 的字节域 luma");
    int64_t hi = 0;
    int64_t lo = 0;
    for (int y = 0; y < luma.rows; ++y) {
        const double* row = luma.ptr<double>(y);
        for (int x = 0; x < luma.cols; ++x) {
            if (row[x] >= 254.0)
                ++hi;
            if (row[x] == 0.0)
                ++lo;
        }
    }
    const double n = static_cast<double>(luma.total());
    return { static_cast<double>(hi) / n, static_cast<double>(lo) / n };
}

const char* rtgiHistoryStateName(RtgiHistoryState s)
{
    switch (s) {  // 穷尽 switch 不写 default（AGENTS 哲学第 4 条）
    case RtgiHistoryState::Alive:
        return "历史在场";
    case RtgiHistoryState::Cut:
        return "**历史被切**（本步长下每帧都从头累积，读数是「历史被切」不是「运动中的时域链」）";
    case RtgiHistoryState::Indeterminate:
        return "无法判定（探针两端没分开，本批读数**不能**声称历史活着）";
    }
    return "无法判定（探针两端没分开，本批读数**不能**声称历史活着）";
}

RtgiHistoryState rtgiHistoryState(double spNStatic, double spNDolly, double spNCut)
{
    if (!std::isfinite(spNStatic) || !std::isfinite(spNDolly) || !std::isfinite(spNCut))
        return RtgiHistoryState::Indeterminate;
    if (spNStatic < 0.0 || spNDolly < 0.0 || spNCut < 0.0)
        return RtgiHistoryState::Indeterminate;
    const double head = spNCut - spNStatic;
    // 🔴 AND 不是 OR：只用相对判据时，spNStatic = 0（全平图）会让任何 head > 0 都算「分开了」，
    // 0.5 LSB 的抖动就被 100% 的比值判成可靠标定端 —— 那是拿除法冒充证据。
    const bool wide = head > kRtgiHistoryMinHeadFactor * spNStatic
        && head > kRtgiHistoryMinHeadAbs;
    if (!wide)
        return RtgiHistoryState::Indeterminate;
    const double lo = spNStatic + 0.25 * head;
    const double hi = spNStatic + 0.75 * head;
    if (spNDolly <= lo)
        return RtgiHistoryState::Alive;
    if (spNDolly >= hi)
        return RtgiHistoryState::Cut;
    return RtgiHistoryState::Indeterminate;
}

}  // namespace Knodax::imgqa
