// selftest_rtgi_dolly.cpp —— `rtgi-dolly` 纯度量层（`rtgi_dolly_metric.{h,cpp}`）的闭式自检。
//
// 全部闭式、不读图、不启引擎（判据：算子坏了读数也是假的，先钉算子）。入口 `checkRtgiDollyAll`
// 挂在 `testRtgiGridWeak` 体内（`cmdSelftest` 已正好 120 代码行，再加一条 `testXxx(c);` 就出界；
// 先例 = `checkRtgiMotionAll` / `checkGiAbAll`，理由全文 → `selftest.h` 声明处）。
//
// ## 断言与立命点（逐条可红；「读数好看」不在其中——本量具只出数，这里钉的是**数算得对**）
//   ① 常数图：spatialNoise 恰 0；`rtgiSummarize` 的六个统计量全 0 且 n 对；**空序列与全 NaN
//      都给全 NaN + n=0**（不是 0——「没样本」被粉饰成「统计量 0」= 表里一片 0.0000 像结论）。
//   ② 单帧跳变：`{0,3,0}` 的 mean/absMean/stddev/p50/p99/max 全部闭式（stddev 取**总体**口径，
//      p50/p99 取 `percentileOf` 的 `p·n` 下标口径——两边都必须与 rtgi-motion 同一把尺）。
//      另钉「mean 会假装没变化」：`{−2, +2}` 的 mean 恰 0 而 absMean = 2（往返差 Δ(b) 正负都
//      有意义，只看 mean 会让「一半变亮一半变暗」读成「完全没变」）。
//   ③ 线性 dolly 趋势：meanLuma 每行 +10 的序列 ⟹ 相邻差恒 10、Δ(a) 恒 2、滞后比恒 0.5
//      （闭式，不用容差）。这条钉的是「Δ(a) 与 lag/signal 的分子分母没有各自漂」。
//   ④ A/A 全等：两张同图 ⟹ 相邻差恰 0、滞后比恰 0（**且 signal 为 0 时 ratio 是 NaN 不是 0**：
//      分母不足必须出声，否则「两档看起来一样」会被读成「零滞后」）。
//   ⑤ 位姿阶梯：前向单位化；`position == target` 抛；**position 与 target 同步平移** ⟹
//      视线向量逐位不变（这就是「只平移不转」的机器形态，G1 的口径由它供）；fov 透传；
//      往返阶梯**镜像等于自身**；同一档位两次调用 `rtgiDollyPose` 的结果**逐位**相同
//      （用 `==` 不用容差 —— 往返差 Δ(b) 的立命点就是这一条，累加式位移会在这里红）。
//   ⑥ 时序表：锚点严格递增、间隔恰 = spacing、`writeBy = anchor − lead`；四条非法输入各一条抛
//      （间隔小于 lead+2 的那条最重要：它放行「锚点必然被吃掉 ⟹ 只能后移」的默认参数）。
//   ⑦ 像移换算：fov 90°/720p/depth 1 的焦距恰 360px（闭式）；深度加倍像移减半；depth ≤ 0 抛。
//      它不进判据，但它是报告里唯一被当成量级解释的数字——算错会让人把 0.002 世界单位读成
//      「几乎没动」。
//   ⑧ 历史在场性三态：分开时贴静态端 = Alive、贴大跳端 = Cut、中间 = Indeterminate；
//      两端没分开 = Indeterminate（**不绿**）；`static = 0` 的平坦图必须靠**绝对**地板兜住
//      （只用相对判据会让 0.5 的抖动被 100% 比值判成「分开了」）；NaN 输入 = Indeterminate。
//   ⑨ 第 15 枚配置门（`rtgi.nrd_external`）：无 deliveryConfigDir 开门被拒；开门后未注释的
//      `nrd_external = true` 恰好 1 行（>1 = Lua 后者覆盖前者 = 注入静默失效，先例 = 相机注入
//      那条回归测试）；门关 = 那一行仍是出厂值。
//   ⑩ 挂号：CLI 有 rtgi-dolly，且**默认值过 `rtgiDollySchedule` 的守卫**（stride ≥ dwell + 2）。
//      这不是形式主义：默认参数抛 = 用户第一次敲 `just imgqa rtgi-dolly` 就撞墙，而 -h 上
//      写的默认值与代码里的前置条件分家是这类事故的标准成因。
//
// ## 为什么样本图用「整数字节」
// 断言全部落在**恰值**上（0 / 2 / 3 / 10 / 360），不用 1e-12 容差：本层输入是字节域 luma
// （double 装的整数值），加减比较都精确可逆；引入容差反而给「口径差一点」留缝（同
// `selftest_rtgi_motion.cpp` 头注的同一课）。
#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "rtgi_dolly_metric.h"
#include "rtgi_motion_metric.h"
#include "temporal_residual.h"  // BistroCam（位姿阶梯的输入）

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

/// 常数 luma 图。
cv::Mat constLuma(int w, int h, double v)
{
    return cv::Mat(h, w, CV_64FC1, cv::Scalar(v));
}

/// 读一份文本文件（⑨ 的 runtime.lua 回读）。
std::string readAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("selftest：读不到 " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

/**
 * 未注释的 `key = …` 行（⑨ 的判据本体）。
 *
 * 为什么不是「全文 find」：交付 runtime.lua 的注释里到处写着别枚键的旧值示例，裸 find 会把
 * 「改注释」读成「改真键」。为什么不是照抄 `selftest_rtgi_motion.cpp` 的 `blockText`：那枚是
 * **按表定位 + 花括号配对**，本条要问的是「这一枚键在整份文件里有几条未注释的真键」——问的
 * 东西不同，不是同一算子的第二份副本（rtgi 表内同名键的块定位已由 rtgi-motion 的 ⑧ 钉住）。
 */
std::vector<std::string> uncommentedLines(const std::string& text, const std::string& key)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 2, "--") == 0)
            continue;
        if (line.compare(first, key.size(), key) == 0)
            out.push_back(line.substr(first));
    }
    return out;
}

/// 生成一份交付 profile 并回读 runtime.lua（⑨；tmp 目录固定名，重复跑覆盖）。
std::string genRuntime(const std::string& tmp, bool nrdExternal)
{
    std::error_code ec;
    fs::remove_all(tmp, ec);
    ProfileOpts o;
    o.deliveryConfigDir = projectRoot() + "/configs";
    if (nrdExternal) {
        o.overrideRtgiRestir = true;
        o.overrideRtgiNrdShape = true;
        o.overrideRtgiNrdExternal = true;
    }
    makeProfile(tmp, o);
    return readAll(fs::path(tmp) / "runtime.lua");
}

/// 位姿差向量的模（⑤ 钉「视线向量不变」用）。
double length3(const std::array<double, 3>& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

}  // namespace

// 下面按「问的东西」切六个 check（缝与断言编号一一对应，红了直接知道是哪族口径；
// 合成一个函数会撞 120 代码行 / 认知 15 两条线，而拆的理由本来就是问的东西不同）。

/// ①② 零点、刻度与统计口径。
void checkDollyZeroScaleAndSummary(Checker& c)
{
    // ── ① 常数图 ─────────────────────────────────────────────────────────────────
    {
        const cv::Mat k = constLuma(32, 24, 77.0);
        const double n = rtgiSpatialNoise(k);
        c.chk("rtgi-dolly·常数图 spN 恰 0（相邻差全零，均值必须恰 0 不是 1e-17）", n == 0.0,
            std::to_string(n));
        const RtgiSummary s = rtgiSummarize({ 0.0, 0.0, 0.0 });
        c.chk("rtgi-dolly·常数统计：六个统计量全 0 且 n=3（不是 empty()）",
            s.n == 3 && !s.empty() && s.mean == 0.0 && s.absMean == 0.0 && s.stddev == 0.0
                && s.p50 == 0.0 && s.p99 == 0.0 && s.max == 0.0);
        const RtgiSummary e = rtgiSummarize({});
        c.chk("rtgi-dolly·空序列 → 全 NaN + n=0（**不是** 0：「没样本」被当成「统计量 0」= 表里"
              "一片 0.0000 像结论）",
            e.empty() && std::isnan(e.mean) && std::isnan(e.absMean) && std::isnan(e.stddev)
                && std::isnan(e.p50) && std::isnan(e.p99) && std::isnan(e.max));
        const RtgiSummary allNan = rtgiSummarize(
            { std::nan(""), std::nan("") });
        c.chk("rtgi-dolly·全 NaN → 同空集（NaN 不参与任何统计，也不把统计量弄成 NaN）",
            allNan.empty() && std::isnan(allNan.max));
    }

    // ── ② 单帧跳变 ───────────────────────────────────────────────────────────────
    {
        const cv::Mat a = constLuma(24, 16, 10.0);
        const cv::Mat b = constLuma(24, 16, 13.0);
        c.chk("rtgi-dolly·整体 +3 LSB → 相邻差恰 3（分子 = |Δ| 之和、分母 = 全帧像素）",
            rtgiTemporalResidual(a, b) == 3.0);
        const RtgiSummary s = rtgiSummarize({ 0.0, 3.0, 0.0 });
        c.chk("rtgi-dolly·{0,3,0} 的 mean/absMean/max 闭式 = 1/1/3",
            s.mean == 1.0 && s.absMean == 1.0 && s.max == 3.0 && s.n == 3);
        c.chk("rtgi-dolly·{0,3,0} 的 stddev = √2（**总体**口径，除 n 不除 n−1；写成样本口径会差"
              "1.22 倍，而两台仪器的「离散度」看着可比）",
            std::abs(s.stddev - std::sqrt(2.0)) < 1e-12, std::to_string(s.stddev));
        c.chk("rtgi-dolly·{0,3,0} 的 p50/p99 = 0/3（下标口径 = `percentileOf` 的 p·n，与"
              "rtgi-motion 同一把尺；改成插值口径 p50 会变 1.5）",
            s.p50 == 0.0 && s.p99 == 3.0,
            "p50=" + std::to_string(s.p50) + " p99=" + std::to_string(s.p99));
        const RtgiSummary mix = rtgiSummarize({ 1.0, std::nan(""), 3.0 });
        c.chk("rtgi-dolly·NaN 被剔除后才统计（n=2、mean=2、max=3；NaN 混进去整列变 nan）",
            mix.n == 2 && mix.mean == 2.0 && mix.max == 3.0);
        const RtgiSummary cancel = rtgiSummarize({ -2.0, 2.0 });
        c.chk("rtgi-dolly·{−2,+2} 的 mean 恰 0 而 absMean = 2（往返差 Δ(b) 只看 mean 会把"
              "「一半亮一半暗」读成「完全没变」——absMean 与 std 因此必须同表打印）",
            cancel.mean == 0.0 && cancel.absMean == 2.0 && cancel.stddev == 2.0);
    }
}

/// ③④ 线性趋势与 A/A 全等（Δ(a) / lag/signal 的分子分母两头钉）。
void checkDollyRampAndLag(Checker& c)
{
    // ── ③ 线性 dolly 趋势（闭式：每行 meanLuma +10）───────────────────────────────
    {
        std::vector<cv::Mat> dyn, ref;
        for (int k = 0; k < 5; ++k) {
            dyn.push_back(constLuma(16, 12, 100.0 + 10.0 * static_cast<double>(k)));
            ref.push_back(constLuma(16, 12, 100.0 + 10.0 * static_cast<double>(k) - 2.0));
        }
        std::vector<double> adj;
        for (size_t k = 1; k < dyn.size(); ++k)
            adj.push_back(rtgiTemporalResidual(dyn[k], dyn[k - 1]));
        const RtgiSummary as = rtgiSummarize(adj);
        c.chk("rtgi-dolly·线性趋势的相邻差恒 10（mean=max=10、std=0：常数与趋势分不开就是量错）",
            as.n == 4 && as.mean == 10.0 && as.max == 10.0 && as.stddev == 0.0);
        std::vector<double> delta;
        for (size_t k = 0; k < dyn.size(); ++k)
            delta.push_back(rtgiMeanLuma(dyn[k]) - rtgiMeanLuma(ref[k]));
        const RtgiSummary ds = rtgiSummarize(delta);
        c.chk("rtgi-dolly·Δ(a) = 动态 − 同档参考，恒 2（分子是差、不是绝对电平；参考取的是同档"
              "位 −2 ⟹ 每一档都该是 2）",
            ds.mean == 2.0 && ds.max == 2.0 && ds.stddev == 0.0, std::to_string(ds.mean));
        std::vector<double> ratio;
        for (size_t k = 1; k < dyn.size(); ++k)
            ratio.push_back(rtgiLagStat(dyn[k], ref[k], ref[k - 1]).ratio);
        const RtgiSummary rs = rtgiSummarize(ratio);
        c.chk("rtgi-dolly·滞后比 = lag/signal = 2/10 = 0.2 恒成立（本行比同档参考差 2 = ③ 的"
              "Δ(a)，相邻两档参考之间差 10 = 一档的静态台阶；比值读的是「离收敛态有几档远」，"
              "与绝对 LSB 是两回事，别互相替）",
            rs.n == 4 && rs.mean == 0.2 && rs.stddev == 0.0, std::to_string(rs.mean));
    }

    // ── ④ A/A 全等 + 分母不足出声 ─────────────────────────────────────────────────
    {
        const cv::Mat k = constLuma(16, 12, 90.0);
        const cv::Mat up = constLuma(16, 12, 94.0);
        const RtgiLagStat aa = rtgiLagStat(k, k, k);
        c.chk("rtgi-dolly·A/A 全等 → lag 恰 0", aa.lag == 0.0, std::to_string(aa.lag));
        c.chk("rtgi-dolly·两档参考看起来一样（signal = 0）时 ratio 是 **NaN** 不是 0"
              "（除以零 = 把噪声放大成读数；粉饰成 0 = 「零滞后」的假结论）",
            aa.signal == 0.0 && std::isnan(aa.ratio));
        const RtgiLagStat st = rtgiLagStat(up, k, up);
        c.chk("rtgi-dolly·lag=4 / signal=4 → ratio 恰 1（本行离收敛态「整整一远」）",
            st.lag == 4.0 && st.signal == 4.0 && st.ratio == 1.0);
        const RtgiLagStat floorEdge = rtgiLagStat(up, k, constLuma(16, 12, 90.05));
        c.chk("rtgi-dolly·signal ≤ 下限（0.05 LSB，PNG 上都显不出来）→ ratio NaN 而 lag/signal"
              " 两列照样出数",
            std::isnan(floorEdge.ratio) && floorEdge.lag == 4.0 && floorEdge.signal > 0.0);
        c.chk("rtgi-dolly·尺寸不齐 → 抛（逐像素差没有定义，不能静默出数）",
            throwsStd([&] { (void)rtgiLagStat(k, constLuma(8, 6, 1.0), k); }));
        // 2026-11-16 给本算子加了 `mask` 参数（`regions --labels --motion dolly` 要逐区域的
        // 滞后比）。加参数的那句「既有调用点没传 ⟹ 读数不变」不许只是说法：满掩膜与不传掩膜
        // 必须逐位相同，尺寸不符必须抛。
        cv::Mat allOn = cv::Mat::zeros(12, 16, CV_8UC1);
        allOn.setTo(255);
        const RtgiLagStat masked = rtgiLagStat(up, k, constLuma(16, 12, 80.0), 0.05, allOn);
        const RtgiLagStat plain = rtgiLagStat(up, k, constLuma(16, 12, 80.0));
        c.chk("rtgi-dolly·掩膜参数：满掩膜与不传掩膜的 lag/signal/ratio 逐位相同（默认空 = 旧行为"
              "⟹ 没传掩膜的既有调用点读数不变）",
            masked.lag == plain.lag && masked.signal == plain.signal && masked.ratio == plain.ratio,
            std::to_string(masked.signal) + "/" + std::to_string(plain.signal));
        c.chk("rtgi-dolly·掩膜尺寸与图不符 = 抛（分子分母会各自切一块像素而两个数照样好看）",
            throwsStd([&] { (void)rtgiLagStat(up, k, k, 0.05, cv::Mat::zeros(6, 8, CV_8UC1)); }));
    }
}

/// ⑤ 位姿阶梯：只平移不转 + 往返逐位相同。
void checkDollyLadder(Checker& c)
{
    const BistroCam base{ "t", { 1.0, 2.0, 3.0 }, { 4.0, 2.0, -1.0 }, 47.0 };
    const std::array<double, 3> f = rtgiDollyForward(base);
    c.chk("rtgi-dolly·前向是单位向量（闭式：|target−position| = 5 ⟹ f = (0.6,0,−0.8)）",
        std::abs(length3(f) - 1.0) < 1e-15 && std::abs(f[0] - 0.6) < 1e-15
            && std::abs(f[1]) < 1e-15 && std::abs(f[2] + 0.8) < 1e-15,
        std::to_string(f[0]) + "," + std::to_string(f[1]) + "," + std::to_string(f[2]));
    c.chk("rtgi-dolly·position == target → 抛（前向退化时 dolly 轴无从定义，静默给零向量会让"
          "相机一动不动而表照样好看）",
        throwsStd([] { (void)rtgiDollyForward(BistroCam{ "x", { 1.0, 0.0, 0.0 },
            { 1.0, 0.0, 0.0 }, 45.0 }); }));

    const RtgiDollyPose p = rtgiDollyPose(base, 0.5);
    const std::array<double, 3> before
        = { base.target[0] - base.position[0], base.target[1] - base.position[1],
              base.target[2] - base.position[2] };
    const std::array<double, 3> after
        = { p.target[0] - p.position[0], p.target[1] - p.position[1], p.target[2] - p.position[2] };
    c.chk("rtgi-dolly·position 与 target **同步**平移 ⟹ 视线向量逐位不变（这就是「只平移不转」"
          "的机器形态；target 不跟平移 = 变成绕目标转 = 旋转，G1 的前提由本条供）",
        std::abs(after[0] - before[0]) < 1e-15 && std::abs(after[1] - before[1]) < 1e-15
            && std::abs(after[2] - before[2]) < 1e-15);
    c.chk("rtgi-dolly·fov 逐字透传 base.fov（工具不另定一枚 45 = 第二份真相）", p.fov == 47.0);
    c.chk("rtgi-dolly·distance = 0 时位姿与 base 逐位相同（恒等档；非恒等 = 起点被偷偷挪了）",
        rtgiDollyPose(base, 0.0).position[0] == base.position[0]
            && rtgiDollyPose(base, 0.0).target[2] == base.target[2]);
    c.chk("rtgi-dolly·位移非有限数 → 抛（NaN 进不了 RPC 报文，也别指望引擎报 400）",
        throwsStd([&] { (void)rtgiDollyPose(base, std::nan("")); }));

    // 往返的立命点：同一档位两腿的位姿**逐位**相同。用 == 不用容差——位移若是 `d += step`
    // 累加出来的，两腿的浮点序不同，这里就会红（而真实读数里那格伪差小到没人怀疑）。
    const double step = 0.001 + 1.0e-7;  // 故意取一个累加会掉精度的数
    bool bitwiseSame = true;
    for (int i = 0; i <= 7; ++i) {
        const RtgiDollyPose a = rtgiDollyPose(base, rtgiDollyDistance(i, step));
        const RtgiDollyPose b = rtgiDollyPose(base, rtgiDollyDistance(i, step));
        for (int j = 0; j < 3; ++j)
            if (a.position[j] != b.position[j] || a.target[j] != b.target[j])
                bitwiseSame = false;
    }
    c.chk("rtgi-dolly·同档位两次求位姿**逐位**相同（位移由下标乘出来，不是累加 ⟹ 往返差 Δ(b)"
          "里没有机器 epsilon 的伪差）",
        bitwiseSame);
    c.chk("rtgi-dolly·distance(i) 恰 = i·step 且 distance(0) 恰 0（闭式）",
        rtgiDollyDistance(0, step) == 0.0 && rtgiDollyDistance(3, step) == 3.0 * step);
    c.chk("rtgi-dolly·负下标 → 抛（阶梯由 0 起，负下标 = 编排 bug，不是「往回退」）",
        throwsStd([&] { (void)rtgiDollyDistance(-1, step); }));
    c.chk("rtgi-dolly·step 非有限 → 抛",
        throwsStd([&] { (void)rtgiDollyDistance(1, std::nan("")); }));

    const std::vector<int> rt = rtgiDollyLadder(3, true);
    bool mirror = rt.size() == 7;
    for (size_t k = 0; k < rt.size(); ++k)
        if (rt[k] != rt[rt.size() - 1 - k])
            mirror = false;
    c.chk("rtgi-dolly·往返阶梯 [0,1,2,3,2,1,0]：长度 2hops+1、**镜像等于自身**、相邻差恒 ±1"
          "（hops 与 0 都不重复采；重复采会在 Δ(b) 里造出一对恒零的伪样本）",
        mirror && rt == std::vector<int>{ 0, 1, 2, 3, 2, 1, 0 });
    c.chk("rtgi-dolly·单向阶梯 = [0,1,2,3]（长度 hops+1）",
        rtgiDollyLadder(3, false) == std::vector<int>({ 0, 1, 2, 3 }));
    c.chk("rtgi-dolly·hops = 0 → 抛（相机一步都不走 = 本命令没有被测对象）",
        throwsStd([] { (void)rtgiDollyLadder(0, true); }));
}

/// ⑥ 时序表：锚点是帧号的纯函数。
// ── truck 轴（读回通路批 / 工具洞 4）：左右横移的机位算子 ────────────────────────────
//
// 为什么必须单独一组：`regions --motion truck` 与 dolly **共用**阶梯、位移、锚点表、出表，
// 唯一分岔就是这一枚单位向量。它错一根轴 ⟹ 表上三列（lag / DCR / 火点）照样出数，而量的
// 是「上下飘」而不是「左右移动」——这类错只有闭式几何能挡。
void checkTruckAxis(Checker& c)
{
    // 合成机位：f = normalize((3,0,-4)) = (0.6, 0, -0.8)；up = (0,1,0)
    //   ⟹ right = cross(f, up) = (-fz, 0, fx) = (0.8, 0, 0.6)（闭式，不是「跑出来看着像」）
    const BistroCam base { "t2", { 1.0, 2.0, 3.0 }, { 4.0, 2.0, -1.0 }, 47.0 };
    const auto r = rtgiDollyRight(base);
    c.chk("truck：right = cross(forward, worldUp) 的闭式 (0.8, 0, 0.6)",
        std::abs(r[0] - 0.8) < 1e-12 && std::abs(r[1]) < 1e-12 && std::abs(r[2] - 0.6) < 1e-12,
        "(" + std::to_string(r[0]) + ", " + std::to_string(r[1]) + ", " + std::to_string(r[2]) + ")");
    const auto f = rtgiDollyForward(base);
    const double dotRU = r[0] * kRtgiMotionUp[0] + r[1] * kRtgiMotionUp[1] + r[2] * kRtgiMotionUp[2];
    const double dotRF = r[0] * f[0] + r[1] * f[1] + r[2] * f[2];
    const double norm = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    c.chk("truck：right 是**单位**向量且 ⟂ forward、⟂ worldUp（不是单位 = 步长被缩；不垂直 = 混进推拉）",
        std::abs(norm - 1.0) < 1e-12 && std::abs(dotRF) < 1e-12 && std::abs(dotRU) < 1e-12);
    // 横移 2.5 单位：position 与 target **同步**平移同一个向量
    const RtgiDollyPose p25 = rtgiTranslatePose(base, 2.5, RtgiMotionAxis::Right);
    c.chk("truck：位移 2.5 ⟹ position=(3.0,2.0,4.5)、target=(6.0,2.0,0.5)（闭式）",
        std::abs(p25.position[0] - 3.0) < 1e-12 && std::abs(p25.position[2] - 4.5) < 1e-12
            && std::abs(p25.target[0] - 6.0) < 1e-12 && std::abs(p25.target[2] - 0.5) < 1e-12,
        "(" + std::to_string(p25.position[0]) + ", " + std::to_string(p25.position[1]) + ", "
            + std::to_string(p25.position[2]) + ")");
    c.chk("truck：fov 逐字透传 47（工具不自带一枚 45 = 第二份真相）", p25.fov == 47.0);
    // 朝向不变（= `rtgi-dolly` 守卫 G1 那条事实的闭式版）：target − position 与基座**逐位**相同
    const bool aimSame = p25.target[0] - p25.position[0] == base.target[0] - base.position[0]
        && p25.target[1] - p25.position[1] == base.target[1] - base.position[1]
        && p25.target[2] - p25.position[2] == base.target[2] - base.position[2];
    c.chk("truck：target − position **逐位**不变（纯平移，没有任何旋转混进来）", aimSame);
    // 往返两腿在同一档上逐位相同（`i × step` 的性质对两条腿都成立）
    const RtgiDollyPose a = rtgiTranslatePose(base, rtgiDollyDistance(7, 0.25), RtgiMotionAxis::Right);
    const RtgiDollyPose b = rtgiTranslatePose(base, rtgiDollyDistance(7, 0.25), RtgiMotionAxis::Right);
    c.chk("truck：同一档位两次求值逐位相同（往返「同位姿对比」的前提）",
        a.position == b.position && a.target == b.target);
    // 退化：正俯仰（视线 ∥ worldUp）⟹ 屏幕右方向不唯一。dolly 不受这条影响，所以两条一起钉。
    const BistroCam down { "noseedown", { 0.0, 0.0, 0.0 }, { 0.0, 5.0, 0.0 }, 45.0 };
    c.chk("truck（反向）：视线 ∥ worldUp = 抛并点名机位（硬给一个数会静默沿随机轴飘）",
        throwsStd([&] { (void)rtgiDollyRight(down); }));
    c.chk("truck（反向）：同一个退化机位上 dolly **照算**（两条腿的退化条件不同，别一起拒）",
        !throwsStd([&] { (void)rtgiTranslatePose(down, 1.0, RtgiMotionAxis::Forward); }));
    c.chk("轴名文案一份（表头与 rows.json 同源；truck 那句不许在另一处被写成「推拉」）",
        std::string(rtgiMotionAxisName(RtgiMotionAxis::Right)).find("truck") != std::string::npos
            && std::string(rtgiMotionAxisName(RtgiMotionAxis::Forward)).find("dolly")
                != std::string::npos);
}

void checkDollySchedule(Checker& c)
{
    const std::vector<int> ladder = rtgiDollyLadder(2, true);  // {0,1,2,1,0}
    const RtgiDollyTiming t = rtgiDollySchedule(100, ladder, 4, 24);
    bool ok = t.pose == ladder && t.anchor.size() == 5 && t.writeBy.size() == 5;
    bool mono = true;
    for (size_t k = 0; k < t.anchor.size(); ++k) {
        if (t.anchor[k] != 100u + 24u * static_cast<uint32_t>(k))
            mono = false;
        if (t.writeBy[k] != t.anchor[k] - 4u)
            mono = false;
        if (k > 0 && t.anchor[k] <= t.anchor[k - 1])
            mono = false;
    }
    c.chk("rtgi-dolly·锚点表 = startFrame + k·stride（帧号纯函数，不是「写完睡一会儿」）；"
          "writeBy = anchor − lead；严格递增",
        ok && mono);
    c.chk("rtgi-dolly·同一组输入两次建表逐位相同（两臂共用同一张表是跨臂对比的前提）",
        rtgiDollySchedule(100, ladder, 4, 24).anchor == t.anchor);
    c.chk("rtgi-dolly·空档位表 → 抛（「没有行可采」≠「采到 0 行」）",
        throwsStd([] { (void)rtgiDollySchedule(100, {}, 4, 24); }));
    c.chk("rtgi-dolly·lead = 0 → 抛（写完当帧就采，写入必然还没落到帧边界 ⟹ 采到的是上一档）",
        throwsStd([] { (void)rtgiDollySchedule(100, { 0, 1 }, 0, 8); }));
    c.chk("rtgi-dolly·stride < lead + 2 → 抛（锚点必然被吃掉，届时只能后移 = 帧号跨进程不复现）",
        throwsStd([] { (void)rtgiDollySchedule(100, { 0, 1 }, 6, 7); }));
    c.chk("rtgi-dolly·startFrame ≤ lead → 抛（第一行还没等够就采）",
        throwsStd([] { (void)rtgiDollySchedule(3, { 0, 1 }, 4, 24); }));
}

/// ⑦ 像移换算（报告里的量级说明）。
void checkDollyHopPixels(Checker& c)
{
    c.chk("rtgi-dolly·像移闭式锚：fov 90° / 720p / depth 1 / 位移 1 ⟹ 焦距恰 360px ⟹ 360 px",
        std::abs(rtgiHopPixels(1.0, 1.0, 720.0, 90.0) - 360.0) < 1e-9,
        std::to_string(rtgiHopPixels(1.0, 1.0, 720.0, 90.0)));
    c.chk("rtgi-dolly·深度减半 ⟹ 像移加倍（∝ 1/depth：这就是「同一步长在近处更明显」）",
        std::abs(rtgiHopPixels(1.0, 0.5, 720.0, 90.0) - 720.0) < 1e-9);
    c.chk("rtgi-dolly·位移取绝对值（进场/出场同一步长给同一个像移，符号不进量级说明）",
        rtgiHopPixels(-0.5, 1.0, 720.0, 90.0) == rtgiHopPixels(0.5, 1.0, 720.0, 90.0));
    c.chk("rtgi-dolly·depth ≤ 0 → 抛（目标在相机后方时「移动多少像素」没有定义）",
        throwsStd([] { (void)rtgiHopPixels(1.0, 0.0, 720.0, 90.0); }));
    c.chk("rtgi-dolly·fov ≥ 180° 或画幅 ≤ 0 → 抛（tan 越界会给负数或 NaN 的「量级」）",
        throwsStd([] { (void)rtgiHopPixels(1.0, 1.0, 720.0, 180.0); })
            && throwsStd([] { (void)rtgiHopPixels(1.0, 1.0, 0.0, 90.0); }));
}

/// ⑧ 历史在场性三态（G6 的判据本体）。
void checkDollyHistoryState(Checker& c)
{
    c.chk("历史·贴静态端 = Alive（static 1 / cut 6 / dolly 1.5；lo = 1 + 0.25·5 = 2.25）",
        rtgiHistoryState(1.0, 1.5, 6.0) == RtgiHistoryState::Alive);
    c.chk("历史·贴大跳端 = Cut（dolly 5.5 ≥ hi = 1 + 0.75·5 = 4.75）",
        rtgiHistoryState(1.0, 5.5, 6.0) == RtgiHistoryState::Cut);
    c.chk("历史·中间地带 = Indeterminate（dolly 3.0 落在死区里；硬判成任一态都是冒充结论）",
        rtgiHistoryState(1.0, 3.0, 6.0) == RtgiHistoryState::Indeterminate);
    c.chk("历史·两端没分开 → Indeterminate（static 1 / cut 1.2：head 0.2 既不到 2×静态端也不到"
          " 1 LSB ⟹ 说 PASS 是撒谎）",
        rtgiHistoryState(1.0, 1.1, 1.2) == RtgiHistoryState::Indeterminate);
    c.chk("历史·cut < static（标定端反而更平）→ Indeterminate（探针反了也是「没分开」）",
        rtgiHistoryState(2.0, 2.0, 0.5) == RtgiHistoryState::Indeterminate);
    c.chk("历史·静态端恰 0（全平图）时靠**绝对**地板兜住：cut 0.5 不够（判不了），cut 2 才够",
        rtgiHistoryState(0.0, 0.4, 0.5) == RtgiHistoryState::Indeterminate
            && rtgiHistoryState(0.0, 0.1, 2.0) == RtgiHistoryState::Alive);
    c.chk("历史·任一端 NaN（参考腿没采 / 探针腿没跑）→ Indeterminate（**不是** Alive：缺数不是"
          "「一切正常」）",
        rtgiHistoryState(std::nan(""), 1.0, 6.0) == RtgiHistoryState::Indeterminate
            && rtgiHistoryState(1.0, 1.0, std::nan("")) == RtgiHistoryState::Indeterminate);
    c.chk("历史·负数输入 → Indeterminate（spN 不可能为负，出现 = 上游算错，不能拿它判态）",
        rtgiHistoryState(-1.0, 0.0, 6.0) == RtgiHistoryState::Indeterminate);
    c.chk("历史·三态的名字都非空且互不相同（G6 直接把名字打给用户，空串 = 一行看不懂的报告）",
        std::string(rtgiHistoryStateName(RtgiHistoryState::Alive))
            != std::string(rtgiHistoryStateName(RtgiHistoryState::Cut))
            && *rtgiHistoryStateName(RtgiHistoryState::Indeterminate) != '\0');
}

/// ⑨⑩ 第 15 枚配置门与挂号（写盘与 CLI 面，与上面「字节进、数字出」的断言不是一类东西）。
void checkDollyConfigGateAndRegistration(Checker& c)
{
    const std::string tmp = "/tmp/imgqa_selftest_rtgi_dolly";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    ProfileOpts o;
    o.overrideRtgiNrdExternal = true;  // 无 deliveryConfigDir：合成路径没有 rtgi 块可改
    c.chk("NRD 门：没有 deliveryConfigDir 时开门被拒（合成 profile 无实现 = 静默不生效，开着门"
          "量「真 NRD 尾的运动态」= 在自研尾的图上出 NRD 的数）",
        throwsStd([&] { makeProfile(tmp + "_synth", o); }));

    const std::string on = genRuntime(tmp + "_on", true);
    const auto onLines = uncommentedLines(on, "nrd_external");
    c.chk("NRD 门：开门后未注释的 `nrd_external = true` 恰好 1 行（>1 = Lua 表构造器后者覆盖"
          "前者 = 注入静默失效，与相机注入那次同一机制）",
        onLines.size() == 1 && onLines[0].find("= true") != std::string::npos,
        onLines.empty() ? "无" : onLines[0]);
    const std::string off = genRuntime(tmp + "_off", false);
    const auto offLines = uncommentedLines(off, "nrd_external");
    c.chk("NRD 门：门关 = 那一行仍是出厂值（不写死哪一值，只问「门关路径没碰过它」；出厂翻"
          "真值时这条不会假红）",
        offLines.size() == 1 && offLines[0] == uncommentedLines(
            readAll(fs::path(projectRoot()) / "configs" / "runtime.lua"), "nrd_external")[0]);

    const SubcommandSpec* spec = findSubcommand("rtgi-dolly");
    c.chk("挂号：CLI 注册表里有 rtgi-dolly", spec != nullptr);
    if (spec != nullptr) {
        const std::vector<std::string> noargs;
        const Args empty(noargs, *spec);
        c.chk("挂号：--camera 默认 doorframe（用户报障机位 = 本命令的立命场景）",
            empty.get("--camera") == "doorframe", empty.get("--camera"));
        c.chk("挂号：--step 默认 0.002 世界单位/跳（激励本体，漂了 = 换口径）",
            std::abs(empty.number("--step") - 0.002) < 1e-12, empty.get("--step"));
        c.chk("挂号：--dwell 默认 8 帧（= kPostMarginFrames，见采集 TU 的 409 教训）、--stride"
              " 默认 32 帧、--frames 默认 8 跳",
            empty.integer("--dwell") == 8 && empty.integer("--stride") == 32
                && empty.integer("--frames") == 8,
            empty.get("--dwell") + "/" + empty.get("--stride") + "/" + empty.get("--frames"));
        c.chk("挂号：--warm 默认 256、--ref-warm 默认 48、--probe 默认 -1.0、--edge-pct 默认"
              " 0.90（后三枚决定静态参考腿与 G6 的两端）",
            empty.integer("--warm") == 256 && empty.integer("--ref-warm") == 48
                && std::abs(empty.number("--probe") + 1.0) < 1e-12
                && std::abs(empty.number("--edge-pct") - 0.90) < 1e-12);
        // 默认值必须过纯函数自己的守卫，否则「第一次敲 just imgqa rtgi-dolly 就抛」而 -h 上写的
        // 全是看起来合理的默认值——CLI 面与前置条件对账只有这一条能抓。
        const bool defaultsFit
            = static_cast<uint32_t>(empty.integer("--stride"))
                >= static_cast<uint32_t>(empty.integer("--dwell")) + 2u;
        c.chk("挂号：默认 --stride ≥ 默认 --dwell + 2（默认参数必须过 `rtgiDollySchedule` 的"
              "守卫——否则默认命令当场抛，而 -h 看不出问题）",
            defaultsFit);
        c.chk("挂号：--config-b 默认空 = A/A 自检模式（缺省必须是「B 不存在」而不是某个目录）",
            empty.get("--config-b").empty(), empty.get("--config-b"));
    }
    fs::remove_all(tmp, ec);
}

void checkRtgiDollyAll(Checker& c)
{
    checkDollyZeroScaleAndSummary(c);
    checkDollyRampAndLag(c);
    checkDollyLadder(c);
    checkTruckAxis(c);
    checkDollySchedule(c);
    checkDollyHopPixels(c);
    checkDollyHistoryState(c);
    checkDollyConfigGateAndRegistration(c);
}

}  // namespace RGL::imgqa
