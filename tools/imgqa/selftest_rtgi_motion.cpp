// selftest_rtgi_motion.cpp —— `rtgi-motion` 纯度量层（`rtgi_motion_metric.{h,cpp}`）的闭式自检。
//
// 全部闭式、不读图、不启引擎（判据：算子坏了读数也是假的，先钉算子）。入口 `checkRtgiMotionAll`
// 挂在 `testRtgiGridWeak` 体内（`cmdSelftest` 已正好 120 代码行，再加一条 `testXxx(c);` 就出界；
// 先例 = `checkGiAbAll`，理由全文 → `selftest.h` 声明处）。
//
// ## 断言与立命点（逐条可红；「读数好看」不在其中——本量具只出数，这里钉的是**数算得对**）
//   ① 两帧完全相同 → temporalResidual 恰 0、A/B 的 d 恰 0（meanD/p99D/changedPixels 三个都是 0），
//      且 changed 空集上的六个条件统计量是 **NaN 不是 0**（「没样本」与「样本统计量是 0」两件事；
//      把 NaN 粉饰成 0 = A/A 表里「changed 上的噪声 = 0.0000」这种既空洞又像结论的读数）。
//   ② 一帧整体 +3 LSB → 逐像素 d ≡ 3：meanD = p99D = 3、changed 占比 = 100%；序列侧
//      temporalResidual = 3（两个方向共用一次构造，改错分母/分子立刻两头红）。
//   ③ 水平平移 3 px → spatialNoise > 0（边缘进了噪声本体），且**边缘带命中平移后的边**：
//      带掩码落在新边位置（x=43±1）、平坦区不在带里；A/B changed 恰为 3 列 × 高（平移的差就是
//      那 3 列——这条同时钉死「changed 阈值 = d>1」与「逐像素对位」两个口径）。
//   ④ 常数图 → spatialNoise 恰 0（相邻差全零，均值必须**恰** 0 不是 1e-17）。
//   ⑤ luma 权重：R/G/B 三枚单色字节 luma 之和 = 255·(0.2126+0.7152+0.0722) = 255×1（Rec.709
//      权重和 = 1 的机器形态），并钉 BGR 通道序（喂 (B=0,G=0,R=255) 必须读成 0.2126·255——
//      通道序反了 luma 会差 3 倍，而真实图像上看不出来）。
//   ⑥ 边缘带分位边界：p=1.0 → 带只含**最大梯度**像素（单亮斑图的中心）；常数图 → **空带**
//      （pixels=0 + empty()，带内统计量 NaN 但**由 empty() 出声**，不是让 NaN 混进表）；
//      p∉(0,1] 抛（p=0 是「整帧都是边缘带」的伪装，p>1 是「空带」的伪装）。
//   ⑦ 尺寸守卫：A/B 尺寸不同抛、序列内帧尺寸不齐抛（「逐像素差」的前提没了必须响）。
//   ⑧ 配置门（第 11/12 枚例外门）：无 deliveryConfigDir 开门被拒（合成路径无实现 = 静默不生效）；
//      开门写出的 runtime.lua 的 **rtgi 块内** enabled/realtime 真的换了值（块外同名键不许被牵连——
//      ssr 块也有一枚 `enabled`，按块定位错了就是改错门）；门关 = rtgi 块原封不动。
//   ⑨ 挂号：CLI 注册表里有 rtgi-motion，且五枚默认值 = 契约（yaw 默认 0.00349066 rad/帧 = 0.2°/帧
//      是激励本体，漂了 = 换口径，这条红得比任何画质结论都早）。
//   ⑪ 整圈锚点提示（`rtgiWholeTurnFrame`）：0.2°/帧 从帧 576 → 1800（残差恰 0）、k=0 抬到
//      1 圈、除不尽 360 时残差如实报（不粉饰成 0）、每帧角 ≤0 抛。G6 的归因行全靠它。
//   ⑩ 相机激励注入（交付 profile 的 camera.lua）：未注释 `frame_yaw` 恰好 1 行且值 = 注入值 ——
//      真机首跑就是被 G1「相机没动」抓住的（插行 vs 真键重复，Lua 后者覆盖前者），故这条是
//      **回归测试**而不是补装饰性断言；写法与失效机制 → `checkRtgiMotionCameraInject` 头注。
//
// ## 为什么样本图用「整数字节」
// 断言全部落在**恰值**上（0 / 3 / 3·H / 255），不用 1e-12 容差：本层输入是字节域 luma
// （double 装的整数值），加减比较都精确可逆；引入容差反而给「口径差一点」留缝（同
// `selftest_field_diff.cpp` 头注的同一课，那边因为样本本身不精确才退而用 1e-12）。

#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "rtgi_motion_metric.h"
#include "temporal_residual.h"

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

/// 竖直边缘图：x < edgeX 取 lo，其余取 hi（字节值都是整数，luma 精确）。
cv::Mat edgeLuma(int w, int h, int edgeX, double lo, double hi)
{
    cv::Mat m = constLuma(w, h, lo);
    for (int y = 0; y < h; ++y) {
        double* row = m.ptr<double>(y);
        for (int x = edgeX; x < w; ++x)
            row[x] = hi;
    }
    return m;
}

/// 单像素亮斑（5×5，中心 100 其余 0）：梯度最大值唯一落在中心附近。
cv::Mat blobLuma()
{
    cv::Mat m = constLuma(5, 5, 0.0);
    m.at<double>(2, 2) = 100.0;
    return m;
}

/// 读一份文本文件（⑧ 的 runtime.lua 回读）。
std::string readAll(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("selftest：读不到 " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

/// 抠出 `key = { ... }` 的块文本（花括号配对；与 Python 工装 block_span 同语义）。
/// ⑧ 必须**按块**断言：runtime.lua 里 ssr 块也有一枚 `enabled`，全文 find 会把「改错了块」
/// 读成「改对了」。
std::string blockText(const std::string& text, const std::string& key)
{
    const auto head = text.find(key + " = {");
    if (head == std::string::npos)
        return {};
    const auto open = text.find('{', head);
    int depth = 0;
    for (size_t i = open; i < text.size(); ++i) {
        if (text[i] == '{')
            ++depth;
        else if (text[i] == '}' && --depth == 0)
            return text.substr(open, i - open + 1);
    }
    return {};
}

/// 未注释的 `key = …` 行（Lua 表构造器**同名键后者覆盖前者** ⟹ 条数 >1 就是注入失效；
/// 注释里的示例行不参与，`subLuaLine` 本就不该碰它）。⑩ / ⑬ 两枚激励键共用一支笔
/// （各写一份「怎么数未注释行」= 以后只改一枚，而注入路径对两枚是同一段代码）。
std::vector<std::string> uncommentedKeyLines(const std::string& text, const std::string& key)
{
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 2, "--") == 0)
            continue;
        // 键边界：`frame_dolly` 不得吃掉 `frame_dolly_amplitude` 等长名前缀。
        if (line.compare(first, key.size(), key) == 0) {
            const auto after = line.find_first_not_of(" \t", first + key.size());
            if (after != std::string::npos && line[after] == '=')
                out.push_back(line.substr(first));
        }
    }
    return out;
}

/// 生成一份交付 profile 并回读 runtime.lua（⑧；tmp 目录固定名，重复跑覆盖）。
std::string genRuntime(const std::string& tmp, bool gateOpen, bool enabledValue)
{
    std::error_code ec;
    fs::remove_all(tmp, ec);
    ProfileOpts o;
    o.deliveryConfigDir = projectRoot() + "/configs";
    if (gateOpen) {
        o.overrideRtgiEnabled = true;
        o.rtgiEnabledValue = enabledValue;
        o.overrideRtgiRealtime = true;
        o.rtgiRealtimeValue = true;
    }
    makeProfile(tmp, o);
    return readAll(fs::path(tmp) / "runtime.lua");
}

}  // namespace

// 下面按「问的东西」切若干个 check（`checkRtgiMotionAll` 本体曾到 149 代码行 / 认知 18 撞护栏，
// 正解是按职责拆而不是压行数——缝与断言编号一一对应，红了直接知道是哪族口径）。

/// ①② 零点与刻度：两帧相同 → 残差/d 恰 0；整体 +3 LSB → 恰 3（分子分母两头钉）。
void checkRtgiMotionZeroAndScale(Checker& c)
{
    // ── ① 两帧完全相同 ────────────────────────────────────────────────────────────
    {
        const cv::Mat a = edgeLuma(64, 48, 30, 10.0, 200.0);
        const RtgiMotionSeries s = rtgiMotionSeriesStats({ a, a }, 0.9);
        c.chk("rtgi-motion·两帧相同 → temporalResidual 恰 0（k=1）",
            s.full[1].temporalResidual == 0.0, std::to_string(s.full[1].temporalResidual));
        c.chk("rtgi-motion·k=0 无前帧 → temporalResidual 是 NaN（不是 0！0 会被当成「稳」）",
            std::isnan(s.full[0].temporalResidual));
        const RtgiMotionAbStat d = rtgiMotionAbPair(a, a);
        c.chk("rtgi-motion·A/A → meanD 与 p99D 恰 0、changed 空集",
            d.meanD == 0.0 && d.p99D == 0.0 && d.changedPixels == 0 && d.changedEmpty());
        c.chk("rtgi-motion·changed 空集上的条件统计量是 NaN 且由 changedEmpty() 出声"
              "（粉饰成 0 = 「changed 上的噪声 0.0000」这种像结论的空洞读数）",
            std::isnan(d.spatialNoiseA) && std::isnan(d.spatialNoiseB)
                && std::isnan(d.temporalResidualA) && std::isnan(d.meanLumaA));
    }

    // ── ② 一帧整体 +3 LSB ─────────────────────────────────────────────────────────
    {
        const cv::Mat a = edgeLuma(64, 48, 30, 10.0, 200.0);
        cv::Mat b;
        a.convertTo(b, CV_64FC1);
        b += 3.0;
        const RtgiMotionAbStat d = rtgiMotionAbPair(a, b);
        c.chk("rtgi-motion·整体 +3 LSB → meanD 恰 3（分母 = 全帧像素，不是 changed 集）",
            d.meanD == 3.0, std::to_string(d.meanD));
        c.chk("rtgi-motion·整体 +3 LSB → p99D 恰 3 且 changed 占比 = 100%",
            d.p99D == 3.0 && d.changedFraction == 1.0 && d.changedPixels == 64 * 48,
            "mean=" + std::to_string(d.meanD) + " frac=" + std::to_string(d.changedFraction));
        const RtgiMotionSeries s = rtgiMotionSeriesStats({ a, b }, 0.9);
        c.chk("rtgi-motion·序列侧 temporalResidual 恰 3（与 A/B 的 d 同一次构造，两头钉同一个分子分母）",
            s.full[1].temporalResidual == 3.0, std::to_string(s.full[1].temporalResidual));
    }
}

/// ③④ 空间噪声本体：平移边进噪声、边缘带命中新边、changed 恰为平移列；常数图恰 0。
void checkRtgiMotionSpatial(Checker& c)
{
    // ── ③ 水平平移 3 px ──────────────────────────────────────────────────────────
    {
        const cv::Mat a = edgeLuma(64, 48, 40, 10.0, 200.0);
        const cv::Mat b = edgeLuma(64, 48, 43, 10.0, 200.0);  // 右移 3px
        const double noiseB = rtgiSpatialNoise(b);
        c.chk("rtgi-motion·平移后的图 spatialNoise > 0（边缘跳变进了相邻差本体）",
            noiseB > 0.0, std::to_string(noiseB));
        const RtgiMotionBand band = rtgiEdgeBand(sobelAbsGrad(b), 0.9);
        c.chk("rtgi-motion·边缘带命中平移后的边（新边 x=43 在带里，平坦区 x=10 不在）",
            band.mask.at<uchar>(24, 43) != 0 && band.mask.at<uchar>(24, 10) == 0
                && band.pixels > 0);
        const RtgiMotionAbStat d = rtgiMotionAbPair(a, b);
        c.chk("rtgi-motion·平移 3px 的 changed 恰为 3 列 × 高（钉 d>1 阈值与逐像素对位两个口径）",
            d.changedPixels == 3 * 48, "changed=" + std::to_string(d.changedPixels));
    }

    // ── ④ 常数图 ─────────────────────────────────────────────────────────────────
    {
        const cv::Mat k = constLuma(32, 24, 77.0);
        const double n = rtgiSpatialNoise(k);
        c.chk("rtgi-motion·常数图 spatialNoise 恰 0（相邻差全零，均值必须恰 0 不是 1e-17）",
            n == 0.0, std::to_string(n));
    }
}

/// ⑤ luma 权重（Rec.709 和 = 1）与 BGR 通道序。
void checkRtgiMotionLumaWeights(Checker& c)
{
    const auto mono = [](uchar b8, uchar g8, uchar r8) {
        cv::Mat m(1, 1, CV_8UC3, cv::Scalar(b8, g8, r8));
        return byteLuma(m).at<double>(0, 0);
    };
    const double lr = mono(0, 0, 255), lg = mono(0, 255, 0), lb = mono(255, 0, 0);
    c.chk("rtgi-motion·单色 luma 按 Rec.709 权重（R=255 → 0.2126·255；BGR 通道序反了会差 3 倍）",
        std::abs(lr - 0.2126 * 255.0) < 1e-9 && std::abs(lg - 0.7152 * 255.0) < 1e-9
            && std::abs(lb - 0.0722 * 255.0) < 1e-9,
        "r=" + std::to_string(lr) + " g=" + std::to_string(lg) + " b=" + std::to_string(lb));
    c.chk("rtgi-motion·Rec.709 权重和 = 1（三枚单色 luma 之和 = 255，白场不增不减亮度）",
        std::abs((lr + lg + lb) - 255.0) < 1e-9, std::to_string(lr + lg + lb));
}

/// ⑥⑦ 边缘带分位边界 / 空带出声 / 尺寸守卫。
void checkRtgiMotionBandsAndGuards(Checker& c)
{
    // ── ⑥ 边缘带分位边界与空带 ────────────────────────────────────────────────────
    {
        const cv::Mat blob = blobLuma();
        const cv::Mat g = sobelAbsGrad(blob);
        double gmax = 0.0;
        cv::minMaxLoc(g, nullptr, &gmax);
        const RtgiMotionBand top = rtgiEdgeBand(g, 1.0);
        bool onlyMax = top.pixels > 0;
        for (int y = 0; y < top.mask.rows && onlyMax; ++y)
            for (int x = 0; x < top.mask.cols; ++x)
                if (top.mask.at<uchar>(y, x) != 0 && g.at<double>(y, x) != gmax)
                    onlyMax = false;
        c.chk("rtgi-motion·p=1.0 的带只含最大梯度像素（分位取法的上边界）", onlyMax,
            "pixels=" + std::to_string(top.pixels));

        const RtgiMotionBand empty = rtgiEdgeBand(sobelAbsGrad(constLuma(16, 12, 42.0)), 0.9);
        c.chk("rtgi-motion·常数图 → 空带（pixels=0 + empty()；「≥0 分位」把整幅平坦区算成边缘带"
              "是必须挡掉的口径，见头注口径 ②）",
            empty.empty() && empty.pixels == 0);
        const RtgiMotionSeries s = rtgiMotionSeriesStats({ constLuma(16, 12, 42.0) }, 0.9);
        c.chk("rtgi-motion·空带帧：edge 统计量 NaN 但**由 empty() 出声**（NaN 不进表，打印层出「—」）",
            s.edge[0].empty() && std::isnan(s.edge[0].spatialNoise)
                && std::isnan(s.edge[0].meanLuma));
        c.chk("rtgi-motion·p=0 被拒（整帧伪装成边缘带）",
            throwsStd([&] { (void)rtgiEdgeBand(g, 0.0); }));
        c.chk("rtgi-motion·p>1 被拒（空带伪装成参数，必须走常数图那条真·空带出声）",
            throwsStd([&] { (void)rtgiEdgeBand(g, 1.5); }));
    }

    // ── ⑦ 尺寸守卫 ───────────────────────────────────────────────────────────────
    {
        const cv::Mat big = constLuma(32, 24, 10.0);
        const cv::Mat small = constLuma(16, 24, 10.0);
        c.chk("rtgi-motion·A/B 尺寸不同 → 抛（逐像素差没有定义，不能静默出数）",
            throwsStd([&] { (void)rtgiMotionAbPair(big, small); }));
        c.chk("rtgi-motion·序列内帧尺寸不齐 → 抛（相邻帧差会把「跨了两帧」当成「跨了一帧」）",
            throwsStd([&] { (void)rtgiMotionSeriesStats({ big, small }, 0.9); }));
        c.chk("rtgi-motion·空序列 → 抛（/shotburst 没拿到图 ≠ 一帧没变的图）",
            throwsStd([&] { (void)rtgiMotionSeriesStats({}, 0.9); }));
    }

}

//! ⑧ 第 11/12 枚例外门：单独成函数 —— 它要**写文件**（拷交付配置 + 生成 profile），与上面
//! 那些「字节进、数字出」的断言不是一类东西；混在一起时本文件连撞两次 500 行上限。
void checkRtgiMotionConfigGate(Checker& c)
{
    // ── ⑧ 第 11/12 枚例外门（rtgi.enabled / rtgi.realtime）───────────────────────
    {
        const std::string tmp = "/tmp/imgqa_selftest_rtgi_motion";
        ProfileOpts o;
        o.overrideRtgiEnabled = true;  // 无 deliveryConfigDir：合成路径没有 rtgi 块可改
        c.chk("rtgi 门：没有 deliveryConfigDir 时开门被拒（合成 profile 无实现 = 静默不生效，"
              "开着门量「实时链」= 在门关态上下结论）",
            throwsStd([&] { makeProfile(tmp + "_synth", o); }));

        // 真交付配置：enabledValue=false 让覆写**必须动真键**（出厂是 true），而 rtgi 块里真键
        // 之前的注释行「上一版（滚回关闭）= `enabled = false`」正是裸 find 的陷阱（它会把注释
        // 改掉、真键不动）——两条断言一边钉「落上了」，一边钉「注释没被吃」，缺一条都能被
        // 「改错位置但字符串在」骗过。
        const std::string on = genRuntime(tmp + "_on", true, false);
        const std::string rtgiOn = blockText(on, "rtgi");
        // 判「真键翻转」用**旧值消失**而不是新值出现：块内注释本来就写着 `enabled = false`，
        // find("enabled = false") 会被注释喂饱 = 空断言。出厂真键是 enabled = true / realtime =
        // false，翻转后块内应当**再也找不到**这两个旧值。
        c.chk("rtgi 门：开门后 rtgi 块内真键翻转（旧值 enabled = true / realtime = false 都消失，"
              "新值 realtime = true 在场）",
            rtgiOn.find("realtime = true") != std::string::npos
                && rtgiOn.find("enabled = true") == std::string::npos
                && rtgiOn.find("realtime = false") == std::string::npos);
        c.chk("rtgi 门：rtgi 块内注释行没被覆写吃掉（「两枚旧锚随之改叫」仍在——裸 find 会把它"
              "当成覆写目标，真键反而静默不动）",
            on.find("两枚旧锚随之改叫") != std::string::npos);
        const std::string ssrOn = blockText(on, "ssr");
        c.chk("rtgi 门：ssr 块的同名 enabled 键不被牵连（按表定位，不是全文 find）",
            ssrOn.find("enabled = false") != std::string::npos);

        const std::string off = genRuntime(tmp + "_off", false, true);
        const std::string rtgiOff = blockText(off, "rtgi");
        // 🔴 判「门关 = 没动过」用**与出厂文件逐字节相同**，不写死任何一枚键的值
        //（2026-11-06 修正：原文断言 `realtime = false` + `enabled = true`，把「出厂默认
        // realtime 关」这条**策略**焊进了自检——出厂一翻真值它就假红，而它想量的其实是
        // 「门关路径不碰这个块」。改后无论出厂翻哪边都只问同一件事。）
        const std::string factory = readAll(fs::path(projectRoot()) / "configs" / "runtime.lua");
        c.chk("rtgi 门：门关 = rtgi 块与出厂文件逐字节相同（不写死任何键值；其他命令逐位不变的机器形态）",
            rtgiOff == blockText(factory, "rtgi"));
        std::error_code ec;
        fs::remove_all(tmp + "_on", ec);
        fs::remove_all(tmp + "_off", ec);
    }

}

//! ⑩ 相机激励注入（`applyCameraLua` 的 frame_yaw 分支）—— **G1 在真机跑红之后落下的回归测试**。
//! 交付 `configs/camera.lua` 的 `frame_yaw` 自债-140 动机位批起是**真键**（默认 0.0，注释里
//! 自己写着「键只存在于注释里 ⟹ 注入直接 FAIL」），而注入当时留的是「插一行到 `mode` 旁」：
//! 插的那行在真键**之前**，Lua 表构造器同名键**后者覆盖前者** ⟹ 相机从第 0 帧就不动，而所有
//! 走 `--yaw` 的量具（temporal-motion / rtgi-motion / …）的「运动激励」静默退化成静止机位。
//! 三条断言分别钉：键唯一（重复即失效）、值 = 注入值、注释示例没被吃。
void checkRtgiMotionCameraInject(Checker& c)
{
    const std::string tmp = "/tmp/imgqa_selftest_rtgi_motion_yaw";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    ProfileOpts o;
    o.deliveryConfigDir = projectRoot() + "/configs";
    o.cameraFrameYaw = 0.00349066;  // 0.2°/帧 = CLI 默认 = 激励本体
    makeProfile(tmp, o);
    const std::string cam = readAll(fs::path(tmp) / "camera.lua");
    const auto lines = uncommentedKeyLines(cam, "frame_yaw");
    c.chk("相机注入：camera.lua 里未注释的 frame_yaw 恰好 1 行（>1 = Lua 后者覆盖前者 = 注入静默"
          "失效，相机不动而工具以为改了）",
        lines.size() == 1, std::to_string(lines.size()));
    c.chk("相机注入：那一行的值就是 --yaw 给的值（出厂 0.0 不再以未注释形态在场）",
        lines.size() == 1 && lines[0].find("= 0.00349066") != std::string::npos,
        lines.empty() ? "" : lines[0]);
    c.chk("相机注入：注释里的示例行原样留着（subLuaLine 只改第一条未注释同名行，不碰注释）",
        cam.find("-- frame_yaw = 0.00349066,") != std::string::npos);
    fs::remove_all(tmp, ec);

    // **另一条分支**：合成 profile 的模板（`qa/configs/analytic/camera.lua`）至今没有真键
    // ⟹ 必须走「插到 `mode` 旁」。一律原地替换会让 `temporal-flicker --target edge` 当场抛
    // （它的 --sweep 恒 >0，而那份配置里只有注释示例）。
    const std::string syn = tmp + "_synth_cam";
    fs::remove_all(syn, ec);
    ProfileOpts so;
    so.cameraFrameYaw = 0.00349066;
    makeProfile(syn, so);
    const auto synLines = uncommentedKeyLines(readAll(fs::path(syn) / "camera.lua"), "frame_yaw");
    c.chk("相机注入·合成模板（无真键）→ 插行分支也恰好 1 行且值 = 注入值（两条分支各自成立，"
          "少一条要么静默失效要么当场抛）",
        synLines.size() == 1 && synLines[0].find("= 0.00349066") != std::string::npos,
        synLines.empty() ? "无" : synLines[0]);
    fs::remove_all(syn, ec);

    // ── ⑬ 推拉键 `frame_dolly`（与 ⑩ 同一段注入代码 = 同一份失效面，所以两条都要钉）──────
    // 交付配置里它是**真键 + 出厂 0.0**（`configs/camera.lua` 自己的注释写着为什么必须是真键：
    // `smoke.py --set` 的替换语义要求键在场恰好 1 次）。注错分支的下一种坏法是「插到真键前面
    // ⟹ Lua 后者覆盖前者 ⟹ 相机不动而工具以为改了」——⑩ 就是那次事故留下的回归测试。
    const std::string dtmp = tmp + "_dolly";
    fs::remove_all(dtmp, ec);
    ProfileOpts dop;
    dop.deliveryConfigDir = projectRoot() + "/configs";
    dop.cameraFrameDolly = 0.002;  // = `--dolly` 的推荐档 = 激励本体
    makeProfile(dtmp, dop);
    const std::string dcam = readAll(fs::path(dtmp) / "camera.lua");
    const auto dlines = uncommentedKeyLines(dcam, "frame_dolly");
    c.chk("相机注入：camera.lua 里未注释的 frame_dolly 恰好 1 行且值 = 注入值"
          "（>1 = Lua 后者覆盖前者 = 静默失效；出厂 0.0 若还在场就是没改到真键）",
        dlines.size() == 1 && dlines[0].find("= 0.002") != std::string::npos,
        dlines.empty() ? "无" : dlines[0]);
    c.chk("相机注入：frame_dolly 的注释示例行原样留着（subLuaLine 只改未注释的同名行）",
        dcam.find("-- frame_dolly = 0.2,") != std::string::npos);
    // 🔴 门关的那一枚**不被牵连**：只注入推拉时 `frame_yaw` 必须仍是出厂 0.0（未写键 = 不动）。
    // 这条钉的是「两枚门各自独立」在注入面上的形态——它一旦坏，推拉档会顺带把相机转起来，
    // 而表里只有位移列好看，旋转那部分没人报（G1 推拉档的 yaw 不变判据反倒会因此恒红/恒绿漂）。
    const auto yawLines = uncommentedKeyLines(dcam, "frame_yaw");
    c.chk("相机注入·反向半边：只注入 frame_dolly 时 frame_yaw 仍是出厂 0.0（门关不牵连另一枚）",
        yawLines.size() == 1 && yawLines[0].compare(0, 15, "frame_yaw = 0.0") == 0
            && yawLines[0].find("0.00349066") == std::string::npos,
        yawLines.empty() ? "无" : yawLines[0]);
    fs::remove_all(dtmp, ec);
    // 合成模板同样没有 frame_dolly 真键 ⟹ 也走插行分支（与 yaw 那条同一判据的另一枚键）
    const std::string dsyn = tmp + "_synth_dolly";
    fs::remove_all(dsyn, ec);
    ProfileOpts dso;
    dso.cameraFrameDolly = 0.002;
    makeProfile(dsyn, dso);
    const auto dsynLines = uncommentedKeyLines(readAll(fs::path(dsyn) / "camera.lua"), "frame_dolly");
    c.chk("相机注入·合成模板（无真键）→ frame_dolly 也走插行分支且恰好 1 行、值 = 注入值",
        dsynLines.size() == 1 && dsynLines[0].find("= 0.002") != std::string::npos,
        dsynLines.empty() ? "无" : dsynLines[0]);
    fs::remove_all(dsyn, ec);
}

//! ⑫ 推拉速率闭式（G1 推拉档与 G3 位置对齐**共用的那把尺**）：断言全部闭式手算，不启引擎。
//! 立命点 = 「侧向残差与沿视线分量必须分开报」——只看模长的实现能把「相机被别的门带着飘」
//! 读成「按 --dolly 平移」（两者模长可以一样），而那条判据存在的意义正是分开这两格。
void checkRtgiMotionDollyRate(Checker& c)
{
    // ── 纯推进：16 帧走 32 mm，位移与视线同向 ────────────────────────────────────
    {
        const RtgiMotionDollyRate d
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -1.0}, 16);
        c.chk("推拉速率·纯推进 → valid，沿视线恰 +0.002 m/帧（带符号 = 与 --dolly 同号才对）",
            d.valid && d.alongPerFrame == 0.002,
            "valid=" + std::to_string(d.valid) + " along=" + std::to_string(d.alongPerFrame));
        c.chk("推拉速率·纯推进 → 侧向残差**恰 0**（叉积版；点积相减版在 off≪distance 时被"
              "两个近乎相等的数相减淹没，而这条判据要的正是那个小量）",
            d.offPerFrame == 0.0, "off=" + std::to_string(d.offPerFrame));
        c.chk("推拉速率·模长速率与沿视线速率相等（无侧向分量时两列本就该同值；分母 = 帧数 16）",
            d.perFrame == 0.002 && d.distance == 0.032 && d.frames == 16,
            "perFrame=" + std::to_string(d.perFrame) + " dist=" + std::to_string(d.distance));
    }
    // ── 反向半边：侧向漂移（模长与偏航档一样好看，但量的不是推拉）──────────────────
    {
        const RtgiMotionDollyRate d
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.016, 0.0, -0.032}, {0.0, 0.0, -1.0}, 16);
        c.chk("推拉速率·位移带侧向分量时：沿视线仍是 0.002 而**侧向残差 = 0.001**（只看 |Δp|/帧"
              "的实现会把这一格读成「按 --dolly 平移」）",
            d.alongPerFrame == 0.002 && d.offPerFrame == 0.001
                && d.perFrame > 0.0022 && d.perFrame < 0.0023,
            "along=" + std::to_string(d.alongPerFrame) + " off=" + std::to_string(d.offPerFrame)
                + " perFrame=" + std::to_string(d.perFrame));
    }
    // ── 拉远（--dolly < 0）：沿视线分量必须**变号** ───────────────────────────────
    {
        const RtgiMotionDollyRate pull
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, 0.032}, {0.0, 0.0, -1.0}, 16);
        const RtgiMotionDollyRate push
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -1.0}, 16);
        c.chk("推拉速率·拉远 → alongPerFrame = −0.002（与推进**反号**：守卫吃带符号值，"
              "「命令写推进而实际在拉远」才红得掉；无符号版对此失明）",
            pull.alongPerFrame == -0.002 && push.alongPerFrame == 0.002
                && pull.perFrame == push.perFrame,
            "pull=" + std::to_string(pull.alongPerFrame));
    }
    // ── 视线不必预先归一化（引擎回显的 target−position 是任意长度）─────────────────
    {
        const RtgiMotionDollyRate unit
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -1.0}, 16);
        const RtgiMotionDollyRate long3
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -3.0}, 16);
        c.chk("推拉速率·viewDir 未归一化（target−position 的原始长度）→ 与归一化版逐位相同"
              "（内部归一是口径；不归一的话「速率」会随机位到注视点的距离漂）",
            long3.alongPerFrame == unit.alongPerFrame && long3.offPerFrame == unit.offPerFrame);
    }
    // ── 两条「无从求值」的反向用例（一律 invalid + 全 NaN，不编一个 0）─────────────
    {
        const RtgiMotionDollyRate noFrames
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -1.0}, 0);
        c.chk("推拉速率·Δframe = 0 → invalid 且四个读数全 NaN（帧计数没推进 = 采集/读序坏了，"
              "把它读成「位移为 0」会指错故障）",
            !noFrames.valid && std::isnan(noFrames.perFrame) && std::isnan(noFrames.alongPerFrame)
                && std::isnan(noFrames.offPerFrame) && std::isnan(noFrames.distance));
        const RtgiMotionDollyRate negFrames
            = rtgiMotionDollyRate({0.0, 0.0, 0.0}, {0.0, 0.0, -0.032}, {0.0, 0.0, -1.0}, -3);
        c.chk("推拉速率·Δframe < 0（回显读反了）→ 同样 invalid（负分母摊出一个「漂亮」的负速率"
              "是最坏的一种假读数）",
            !negFrames.valid && std::isnan(negFrames.alongPerFrame));
        const RtgiMotionDollyRate degenerateView
            = rtgiMotionDollyRate({1.0, 2.0, 3.0}, {1.0, 2.0, 2.0}, {0.0, 0.0, 0.0}, 16);
        c.chk("推拉速率·视线退化（target 与 position 重合，aim() 是零向量）→ invalid："
              "「沿哪条轴推」没有定义，不猜一个方向出来",
            !degenerateView.valid && std::isnan(degenerateView.alongPerFrame));
    }
}

//! ⑨ 挂号：CLI 注册表是默认值的唯一真相源，漂了 = 读数口径变了而命令还是同一条。
void checkRtgiMotionRegistration(Checker& c)
{
    // ── ⑨ 挂号（CLI 注册表 = 默认值的唯一真相源）─────────────────────────────────
    {
        const SubcommandSpec* spec = findSubcommand("rtgi-motion");
        c.chk("挂号：CLI 注册表里有 rtgi-motion", spec != nullptr);
        if (spec == nullptr)
            return;
        const std::vector<std::string> noargs;
        const Args empty(noargs, *spec);
        c.chk("挂号：--warm 默认 1288（⟹ 锚点 1800 = 默认 --yaw 的一整圈；改小 = 机位转离场景，"
              "G6 红。漂了 = 换口径）",
            empty.integer("--warm") == 1288, empty.get("--warm"));
        c.chk("挂号：--burst 默认 16（相邻帧对的样本数）", empty.integer("--burst") == 16,
            empty.get("--burst"));
        c.chk("挂号：--yaw 默认 0.00349066 rad/帧 = 0.2°/帧（激励本体，与 temporal-motion 同档）",
            std::abs(empty.number("--yaw") - 0.00349066) < 1e-9, empty.get("--yaw"));
        // 推拉档的默认值必须是**关**：它决定「不加 --dolly 的既有跑法逐位不变」（与引擎侧
        // `frame_dolly` 出厂 0.0 同一条红线）。翻成非 0 = 所有历史读数换口径，而命令名一个字没改。
        c.chk("挂号：--dolly 默认 **0.0**（= 推拉门关 = 默认命令仍是偏航档；翻非 0 = 换口径）",
            empty.number("--dolly") == 0.0, empty.get("--dolly"));
        c.chk("挂号：--edge-pct 默认 0.90（边缘带 = 梯度最高的 10%）",
            std::abs(empty.number("--edge-pct") - 0.90) < 1e-12, empty.get("--edge-pct"));
        c.chk("挂号：--config-b 默认空 = A/A 仪器自检模式（缺省必须是「B 不存在」而不是某个目录）",
            empty.get("--config-b").empty(), empty.get("--config-b"));
    }
}

//! ⑪ 整圈锚点提示（G6 的归因输出本体）：`frame_yaw` 累计转角把机位转到背对场景时，
//! 正解是把锚点放到整圈帧上。闭式可测（360 / 每帧角），故与度量层同侧自检。
void checkRtgiMotionWholeTurn(Checker& c)
{

    // ── ⑪ 整圈锚点提示（G6 的归因输出：`frame_yaw` 累计转角让机位背对场景时的正解）────────
    {
        // 闭式：0.2°/帧 × 1800 帧 = 360° 整圈 ⟹ 残差恰 0（真机首跑的建议值就是 1800）。
        const auto a = rtgiWholeTurnFrame(0.2, 576);
        c.chk("整圈提示·0.2°/帧 从帧 576 → 帧 1800（= 360° 整圈，残差恰 0）",
            a.frame == 1800 && a.residualDeg == 0.0,
            "frame=" + std::to_string(a.frame) + " residual=" + std::to_string(a.residualDeg));
        const auto b = rtgiWholeTurnFrame(0.5, 10);
        c.chk("整圈提示·0.5°/帧 从帧 10 → 帧 720（k 向下取整到 0 时**必须抬到 1 圈**，"
              "否则建议落在第 0 帧 = 连热身都没有）",
            b.frame == 720 && b.residualDeg == 0.0,
            "frame=" + std::to_string(b.frame) + " residual=" + std::to_string(b.residualDeg));
        // 每帧角除不尽 360 ⟹ 整帧落不到精确整圈，残差必须如实报出而不是假装 0。
        const auto h3 = rtgiWholeTurnFrame(0.7, 100);
        c.chk("整圈提示·0.7°/帧 除不尽 360 → 帧 514（累计 359.8°），残差如实 0.2°（不粉饰成 0）",
            h3.frame == 514 && std::abs(h3.residualDeg - 0.2) < 1e-9,
            "frame=" + std::to_string(h3.frame) + " residual=" + std::to_string(h3.residualDeg));
        c.chk("整圈提示·每帧角 ≤ 0 → 抛（门关时没有累计转角，提示无从定义）",
            throwsStd([&] { (void)rtgiWholeTurnFrame(0.0, 576); }));
    }
}

void checkRtgiMotionAll(Checker& c)
{
    checkRtgiMotionZeroAndScale(c);
    checkRtgiMotionSpatial(c);
    checkRtgiMotionLumaWeights(c);
    checkRtgiMotionBandsAndGuards(c);
    checkRtgiMotionConfigGate(c);
    checkRtgiMotionCameraInject(c);
    checkRtgiMotionDollyRate(c);
    checkRtgiMotionRegistration(c);
    checkRtgiMotionWholeTurn(c);
    // 本轮加的两块：① 跨仪器共用件（G2 的日志指纹表 / 采集面映射 / `--ladder` 清单）；
    // ② 度量层新增的两个读数算子（亮度分布 / 尖峰突出度）。挂在这里而不是另占一条
    // `cmdSelftest` 路由位，理由与 `checkRtgiDollyAll` 同一条：汇总路由函数已正好 120 代码行上限。
    checkRtgiGatesAll(c);
    checkRtgiMotionLevelsAll(c);
    // 同族的下一台仪器（`rtgi-dolly`：RPC 推拉机位）。挂在这里而不是另占一条 `cmdSelftest`
    // 路由位，理由与 `checkGiAbAll` 同一条：汇总路由函数已正好 120 代码行上限。两台的度量层
    // 共用 `rtgi_motion_metric` 那几个算子 ⟹ 断言相邻排着，红了也能一眼看出是不是共用的那把尺坏。
    checkRtgiDollyAll(c);
    // 边宽那一列（`edge_profile_metric.cpp` 的共用数值层 + `rtgi_motion_sharpness.cpp` 的采样与
    // 配对）。挂在 `checkRtgiMotionAll` 体内 = 它是边宽列的**消费者**，两者一起红先看共用尺；
    // 不占 `cmdSelftest` 路由位，理由同上（该函数已正好 120 代码行上限）。
    checkEdgeProfileAll(c);
    // 边宽列的消费侧（采样窗口 / 统计 / 配对 / 出表），与上一行分文件的判据 = 被测层。
    checkEdgeSharpnessAll(c);
}

}  // namespace RGL::imgqa
