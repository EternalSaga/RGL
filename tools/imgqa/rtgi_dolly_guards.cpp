// rtgi_dolly_guards.cpp —— `imgqa rtgi-dolly` 的**七道仪器守卫**（本命令唯一能决定退出码的地方）。
//
// 每条守卫判的都是「这批数能不能信」，**没有一条**判画质：相机没动 / 被测链不在场 / 帧号与
// dwell 没兑现 / 日志脏 / 画面退化 / 历史被切 / 两臂跑成了两个实验。Δ(a) 多大、往返差 Δ(b)
// 多大、噪声多大一律 report-only（表与 summary 在 `rtgi_dolly_report.cpp`）——「画质线」会被
// 谈到通过为止，而这里每一条的红都必须指向一处可修的接线。
//
// ## 七条的分工
//   G1 激励在场：逐行**引擎回显**的 position 相邻位移 == `--step`（容差 = step 的百万分之一
//      + 1e-9 绝对项），且动态腿前后 yaw/pitch/fov 差 < 1e-3 度。「回显」不是装饰：吃命令行值
//      就是「用被测量证明被测量」——写入被静默忽略时，表里的位移列照样好看。朝向不变是 dolly
//      口径的前提：一旦有别的 system 把平移改成转镜头，Δ(a)/Δ(b) 的「几何同构」前提当场失效。
//   G2 被测链在场：日志必须有 `rtgi: realtime upsample` 与 `rtgi_diffuse_full`。`--nrd` 时再多
//      两枚指纹（`rtgi: nrd_external`、`rtgi restir:`）。门关构建里引擎本来就在装配期硬失败
//      （`rgl/main_gi.cppm`「rtgi.nrd_external = true 需要 RGL_NRD=ON 的构建」），本条兜的是
//      **另一半**：配置写下去了而门没生效（键名漂了 / 蕴含门没一起开）。
//   G3 帧时序兑现：每行 `dwell ≥ --dwell` 且**落帧逐行等于计划锚点**。
//      dwell 是本命令的**口径参数**（这一行有几帧历史），它被压缩 ⟹ 行与行不可比，而表格长得
//      一模一样。锚点被后移也**红**（不是只数着报）：`rtgi_trace` 的样本序号是绝对帧号的函数，
//      后移会让两臂同一行错开采样序列，A/A 的 Δ 列凭空变大——详见 `guardTiming` 头注。
//   G4 VVL/错误：两臂 `[error]` 与 VVL 行数都是 0（口径逐字同 rtgi-motion：两种 VVL 形态都数，
//      日志读不到时 `scanEngineLog` 直接抛，不让「0 行」建立在没测上）。
//   G5 画面非退化：max meanLuma > 0 且 max spN > 0。全黑/全平在表里都是一片 `0.0000`，看起来
//      像「噪声为零」的**结论** = 假绿的图像形态（rtgi-motion 的同名守卫当年就是它抓出来的）。
//   G6 历史在场性：同一次运行内**两点标定**（静态端 ↔ 大跳端）判「本步长下每帧还有没有可用
//      历史」。三态里只有 **Cut** 红；**Indeterminate 不红，但明确写着「本批读数不能声称历史
//      在场」**——把「判不了」伪装成「通过」才是本命令最该防的形态。
//      为什么不直接读 `0.25·sceneRadius` 那个阈值：它是 CPU 侧 `SceneBounds.radius`，imgqa 不链
//      rgl、拿不到（`temporal_step.cpp` 记过同一课）；而现场标定连「遮挡判据把历史拒了」这条
//      **非** cameraJumps 路径也一起量到，判的是现象不是名字。
//   G7 两臂同源：同档位**静态参考**的跨进程 mean|Δluma| ≤ 「本批动态腿相邻帧差中位数 × 2」
//      （尺子取自本批数据自己的同族量，不借外部画质线；绝对地板只兜「中位数恰为 0 ⟹ 判据恒真」
//      那一格），并逐行打印两臂的绝对帧号。
//      为什么**不**要求逐位相同：`rtgi_trace` 的样本序号 = `frameIndex × kRaysPerPixel + r`
//      （那份文件头的确定性契约），而本命令的锚点里含 RPC 时序 ⟹ 两臂同一 slot 的绝对帧号会
//      错开 ⟹ 射线样本的 realization 不同。**逐位相同在这里不是可修的缺陷，是协议本身买不到的
//      性质**；把它立成红线只会让守卫随机红，然后有人来把线调松，那才是真事故。本条抓的是另一
//      种失效：机位/配置副本/附件名错 ⟹ 两臂根本是两个实验，那种差是几十 LSB 量级，与这里的地
//      板差一个数量级以上。
#include "rtgi_dolly.h"

#include "imgqa.h"
#include "rtgi_dolly_metric.h"
#include "rtgi_motion_metric.h"  // rtgiTemporalResidual（跨进程逐像素差用的就是那一个算子）

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

/// 守卫结论的唯一措辞出口（红必须带 `**`，与 rtgi-motion 的表同形，让 result.txt 扫一眼就能
/// 找到红的那行）。
[[nodiscard]] const char* okText(bool ok) { return ok ? "PASS" : "**FAIL**"; }

/// 日志指纹文案（匹配用的同一批字面量在 `rtgi_dolly.cpp`；这里只用于打印）。
constexpr const char* kUpsampleTxt = "rtgi: realtime upsample";
constexpr const char* kDiffuseTxt = "rtgi_diffuse_full";
constexpr const char* kRestirTxt = "rtgi restir:";
constexpr const char* kNrdTxt = "rtgi: nrd_external";

/// G7：跨进程静态差 ≤ `kAaFactor × 本批动态相邻差中位数`，且不低于绝对地板 `kAaFloorAbsLsb`。
/// 绝对地板兜的是「动态相邻差恰为 0 ⟹ 线为 0 ⟹ 任何差都红 / 或除法恒真」这一格。
constexpr double kAaFactor = 2.0;
constexpr double kAaFloorAbsLsb = 0.05;

std::vector<double> field(const std::vector<RtgiDollyRowStat>& rows,
    double RtgiDollyRowStat::*f)
{
    std::vector<double> v;
    v.reserve(rows.size());
    for (const auto& x : rows)
        v.push_back(x.*f);
    return v;
}

double maxOf(const std::vector<RtgiDollyRowStat>& rows, double RtgiDollyRowStat::*f)
{
    double m = -std::numeric_limits<double>::infinity();
    for (const auto& x : rows)
        if (!std::isnan(x.*f))
            m = std::max(m, x.*f);
    return m;
}

/// G1：激励在场（每臂）。
bool guardMotion(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyPlan& plan)
{
    double maxStepErr = 0.0;
    for (size_t k = 1; k < arm.dyn.size(); ++k) {
        const auto& a = arm.dyn[k - 1].echoedPos;
        const auto& b = arm.dyn[k].echoedPos;
        const double dx = b[0] - a[0];
        const double dy = b[1] - a[1];
        const double dz = b[2] - a[2];
        maxStepErr = std::max(maxStepErr,
            std::abs(std::sqrt(dx * dx + dy * dy + dz * dz) - plan.step));
    }
    const double tol = 1e-9 + 1e-6 * plan.step;
    const bool stepOk = !arm.dyn.empty() && maxStepErr <= tol;
    const double dYaw = arm.posePost.yawDegrees - arm.posePre.yawDegrees;
    const double dPitch = arm.posePost.pitchDegrees - arm.posePre.pitchDegrees;
    const double dFov = arm.posePost.fovDegrees - arm.posePre.fovDegrees;
    const bool aimOk = std::abs(dYaw) < 1e-3 && std::abs(dPitch) < 1e-3 && std::abs(dFov) < 1e-3;
    r.print("  G1 激励在场（臂 %s）：逐行回显位置的相邻位移 vs --step 最大偏差 = %s（容差 %s）"
            "｜动态腿前后 yaw/pitch/fov 差 = %s / %s / %s 度（各 < 1e-3）… %s\n",
        name, rtgiDollyNum(maxStepErr, 12).c_str(), rtgiDollyNum(tol, 12).c_str(),
        rtgiDollyNum(dYaw, 6).c_str(), rtgiDollyNum(dPitch, 6).c_str(),
        rtgiDollyNum(dFov, 6).c_str(), okText(stepOk && aimOk));
    if (!stepOk)
        r.print("      红的意思是：机位**没按请求动**。偏差 ≈ --step = 写入被忽略（查 /camera 是否"
                " 200、查副本 camera.lua）；偏差 ≈ 0 而 yaw/pitch 也变 ⟹ 有别的 system 在动相机"
                " ⟹「只平移」前提破了，Δ(a)/Δ(b) 的几何同构不成立，整张表作废\n");
    return stepOk && aimOk;
}

/// G2：被测链在场（每臂）。
bool guardChain(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyPlan& plan)
{
    const bool baseOk = arm.log.realtime && arm.log.diffuseFull;
    const bool nrdOk = !plan.nrd || (arm.log.nrdExternal && arm.log.restir);
    std::string extra;
    if (plan.nrd)
        extra = std::string("｜\"") + kNrdTxt + "\"=" + (arm.log.nrdExternal ? "在" : "**缺**")
            + "｜\"" + kRestirTxt + "\"=" + (arm.log.restir ? "在" : "**缺**");
    r.print("  G2 被测链在场（臂 %s）：\"%s\"=%s｜\"%s\"=%s%s… %s\n", name, kUpsampleTxt,
        arm.log.realtime ? "在" : "**缺**", kDiffuseTxt, arm.log.diffuseFull ? "在" : "**缺**",
        extra.c_str(), okText(baseOk && nrdOk));
    if (plan.nrd && !nrdOk)
        r.print("      红的意思是：写了 `rtgi.nrd_external = true` 而日志里没有 NRD 的行 ⟹ 这批图采的"
                "**不是**真 NRD 尾（本构建 RGL_NRD=OFF？蕴含门 restir / nrd_shape 没一起开？）。"
                "🔴 不静默回落：回落形态下的读数会被下游读成「NRD 的运动态」\n");
    else if (!baseOk)
        r.print("      红的意思是：采的不是实时 GI 链尾（探针 GI / 图里没这条链 / 实时门没开）。"
                "门关的 fallback 行同样含 `rtgi_diffuse_full` 字样，所以两枚指纹都要在\n");
    return baseOk && nrdOk;
}

/**
 * G3：帧时序兑现（每臂）—— 落帧**必须逐行等于计划表**，不是「≥ 某个下界」。
 *
 * 为什么下界不够（首跑实测把我从「容忍后移」推回「要求精确」）：`rtgi_trace` 的样本序号 =
 * `frameIndex * kRaysPerPixel + r` ⟹ 绝对帧号是采样序列的自变量。计划表由 imgqa 算、两臂共用，
 * 一旦允许某行后移，两臂同一行的绝对帧号就错开，G7 要求的「两臂跑同一张表」立刻不成立——
 * 而错开的两臂做 A/A 时 Δ 列会凭空变大，看起来像噪声，其实是协议破了。
 * 所以：锚点被吃掉 = 本臂的采集节奏没跑成，直接红，红线指向 `--stride`（抬它，不是降 `--dwell`）。
 */
bool guardTiming(RtgiDollyReport& r, const char* name, const RtgiDollyArm& arm,
    const RtgiDollyPlan& plan)
{
    const uint32_t base = plan.firstAnchor;  // 第 0 行的计划锚点（与采集侧同式）
    uint32_t minDwell = std::numeric_limits<uint32_t>::max();
    uint32_t minGap = std::numeric_limits<uint32_t>::max();
    int badRow = -1;      // 第一处「落帧 ≠ 计划锚点」的行号
    for (size_t k = 0; k < arm.dyn.size(); ++k) {
        const RtgiDollyShot& s = arm.dyn[k];
        minDwell = std::min(minDwell, s.dwell);
        if (s.gap != 0)
            minGap = std::min(minGap, s.gap);
        if (badRow < 0 && s.anchor != base + static_cast<uint32_t>(k) * plan.stride)
            badRow = static_cast<int>(k);
    }
    if (arm.dyn.empty()) {
        minDwell = 0;
        minGap = 0;
        badRow = 0;  // 一行都没采 ⟹ 计划表无从对照，按「没跑成」算红
    }
    const bool dwellOk = minDwell >= plan.dwell;
    const bool schedOk = badRow < 0;
    const bool ok = dwellOk && schedOk;
    r.print("  G3 帧时序兑现（臂 %s）：落帧 == 计划锚点（firstAnchor + k·stride）%s｜最小 dwell %u ≥"
            " --dwell %u｜最小帧距 %u（= --stride %u）｜锚点被后移的行数 %d… %s\n",
        name, schedOk ? "全部成立" : "**首个失配见下行**", minDwell, plan.dwell, minGap,
        plan.stride, arm.shifted, okText(ok));
    if (badRow >= 0)
        r.print("      失配在第 %d 行：计划 %u，实况 %u（差 %+d 帧）。红的意思是：写入落帧或请求送达"
                "吃掉了计划锚点 ⟹ 本臂的帧号表与另一臂不同源。**唯一正确响应是抬 --stride**，"
                "不是把 --dwell 改小（那是把测不到的东西改成不测）；抬它是为了留出「上一行的 "
                "/shotburst + 读图」实际占掉的帧数（量级见 --stride -h）\n",
            badRow, base + static_cast<uint32_t>(badRow) * plan.stride,
            arm.dyn.empty() ? 0u : arm.dyn[static_cast<size_t>(badRow)].anchor,
            arm.dyn.empty()
                ? 0
                : static_cast<int>(arm.dyn[static_cast<size_t>(badRow)].anchor)
                    - static_cast<int>(base + static_cast<uint32_t>(badRow) * plan.stride));
    if (!dwellOk)
        r.print("      还有行的历史深度 < 计划 --dwell(%u) ⟹ 行与行不是同一个口径。\n", plan.dwell);
    return ok;
}

/// G4：VVL / error 零行（两臂之和）。
bool guardClean(RtgiDollyReport& r, const RtgiDollyArm& a, const RtgiDollyArm& b)
{
    const int err = a.log.errorLines + b.log.errorLines;
    const int vvl = a.log.vvlLines + b.log.vvlLines;
    const bool ok = err == 0 && vvl == 0;
    r.print("  G4 VVL/错误：[error] %d+%d 行｜VVL %d+%d 行 … %s\n", a.log.errorLines,
        b.log.errorLines, a.log.vvlLines, b.log.vvlLines, okText(ok));
    if (!ok)
        r.print("      日志是本命令自己读的（读不到就直接抛），所以「0 行」这句话必须建立在"
                "读到了之上；有 [error]/VVL 行时，画面与「没有诊断异常」同时成立是不可信的\n");
    return ok;
}

/// G5：画面非退化（每臂）—— 三种「什么都没测到」的形态都在这里拦：全黑、全平、整幅削顶。
bool guardNonDegenerate(RtgiDollyReport& r, const char* name, const RtgiDollyStats& s)
{
    const double maxNoise = s.dyn.empty() ? 0.0 : maxOf(s.dyn, &RtgiDollyRowStat::noise);
    const double maxMean = s.dyn.empty() ? 0.0 : maxOf(s.dyn, &RtgiDollyRowStat::mean);
    const double maxHi = s.dyn.empty() ? 0.0 : maxOf(s.dyn, &RtgiDollyRowStat::clipHi);
    const double maxLo = s.dyn.empty() ? 0.0 : maxOf(s.dyn, &RtgiDollyRowStat::clipLo);
    const bool liveOk = !s.dyn.empty() && maxMean > 0.0 && maxNoise > 0.0;
    const bool clipOk = maxHi <= kRtgiDollySaturateWarn && maxLo <= kRtgiDollySaturateWarn;
    r.print("  G5 画面非退化（臂 %s）：max meanLuma = %s｜max spN = %s｜max 削顶比(≥254) = %s"
            "｜max 压黑比(==0) = %s（红阈 %.2f）… %s\n",
        name, rtgiDollyNum(maxMean).c_str(), rtgiDollyNum(maxNoise).c_str(),
        rtgiDollyNum(maxHi, 4).c_str(), rtgiDollyNum(maxLo, 4).c_str(), kRtgiDollySaturateWarn,
        okText(liveOk && clipOk));
    if (!liveOk)
        r.print("      红的意思是：附件全黑/全平 = 本批没有几何可测。这两种形态在表里都是一片"
                " `0.0000`，看起来像「噪声为零」的结论，其实是「什么都没测到」\n");
    if (!clipOk)
        r.print("      红的意思是：超过 %.0f%% 的像素贴在 0 或 255 上 = 整幅被 tonemap 削顶/压黑。"
                "字节域里削掉的亮度**不会**再进相邻帧差，所以这种批次的所有噪声数都被系统性低估——"
                "首跑实测就是这条抓出来的：门洞机位热身时朝向没跟到位（fps 模式不消费 camera.lua 的"
                " `target`），整幅 253.98 / spN 0.02，看着像「噪声极低」，其实是没画面可测。"
                "处置：换机位或等热身朝向修好（采集侧已改成起跑后先 RPC 写基线位姿再热身）\n",
            100.0 * kRtgiDollySaturateWarn);
    return liveOk && clipOk;
}

/// G6：历史在场性（每臂，同一次运行内两点标定）。
bool guardHistory(RtgiDollyReport& r, const char* name, const RtgiDollyStats& s,
    const RtgiDollyPlan& plan)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double statS = rtgiSummarize(field(s.ref, &RtgiDollyRowStat::noise)).p50;
    const double dollyS = rtgiSummarize(field(s.dyn, &RtgiDollyRowStat::noise)).p50;
    const double cutS = s.probe.empty() ? nan : s.probe[0].noise;
    const double settledS = s.probe.size() > 1 ? s.probe[1].noise : nan;
    const RtgiHistoryState st = rtgiHistoryState(statS, dollyS, cutS);
    const bool red = st == RtgiHistoryState::Cut;
    r.print("  G6 历史在场性（臂 %s，两点标定）：spN 静态端 = %s｜动态腿中位 = %s｜大跳首帧 = %s"
            "（同位姿沉降后 = %s）… %s\n",
        name, rtgiDollyNum(statS).c_str(), rtgiDollyNum(dollyS).c_str(),
        rtgiDollyNum(cutS).c_str(), rtgiDollyNum(settledS).c_str(), rtgiHistoryStateName(st));
    if (st == RtgiHistoryState::Indeterminate)
        r.print("      这条**不算红**，但它说的是：探针两端没分开（或参考腿没采，`--ref-warm 0`）"
                "⟹ 本批动态读数**不能声称**「历史在动」。🔴 实测（2026-11-11，doorframe）："
                "`--probe -1` 与 `-40` 都判不了——大跳首帧的 spN 与同位姿沉降只差 <0.07，"
                "spN 被「探针换了位姿」的内容差异主导，不随历史被切而抬。**别把「加大 --probe」"
                "当处置**：它不产生动态范围。G6 因此只是顾问（不红）；本命令的硬证据是 G1/G3"
                "（激励真的只平移、锚点逐行兑现），不是这一条%s\n",
            plan.nrd ? "（--nrd 臂的历史确实由 cameraJumps 管，但本条量不到它）" : "");
    if (red)
        r.print("      红的意思是：本 --step 下的动态行与大跳首帧落在同一端 ⟹ 每一帧都在从头累积。"
                "先降 --step（引擎跳切判据吃的就是「每跳位移 = step」这一枚），别改这条线\n");
    return !red;
}

/// G7：两臂同源（仅 A/A 模式求值）。
bool guardDeterminism(RtgiDollyReport& r, const RtgiDollyArm& a, const RtgiDollyArm& b,
    const RtgiDollyStats& sa, const RtgiDollyStats& sb)
{
    if (a.ref.size() != b.ref.size() || a.ref.empty()) {
        r.print("  G7 两臂同源：静态参考腿档数不等或为空（%zu vs %zu）… **FAIL：两臂跑的不是"
                "同一张计划**（--ref-warm 只作用在一臂？中途抛过？）\n",
            a.ref.size(), b.ref.size());
        return false;
    }
    std::vector<double> refD;
    for (size_t j = 0; j < a.ref.size(); ++j)
        refD.push_back(rtgiTemporalResidual(a.ref[j].luma, b.ref[j].luma));
    std::vector<double> dynD;
    const size_t n = std::min(a.dyn.size(), b.dyn.size());
    for (size_t k = 0; k < n; ++k)
        dynD.push_back(rtgiTemporalResidual(a.dyn[k].luma, b.dyn[k].luma));
    const RtgiSummary rs = rtgiSummarize(refD);
    const RtgiSummary ds = rtgiSummarize(dynD);
    // 尺子：本批动态腿的**相邻行**全屏差中位数（同一臂、同口径、同批），取两臂的较大者。
    const double adjA = rtgiSummarize(field(sa.dyn, &RtgiDollyRowStat::adj)).p50;
    const double adjB = rtgiSummarize(field(sb.dyn, &RtgiDollyRowStat::adj)).p50;
    const double yard = std::isnan(adjA) ? adjB : (std::isnan(adjB) ? adjA : std::max(adjA, adjB));
    const double line = std::isnan(yard)
        ? kAaFloorAbsLsb : std::max(kAaFloorAbsLsb, kAaFactor * std::abs(yard));
    const bool ok = !rs.empty() && rs.max <= line;
    r.print("  G7 两臂同源：静态参考腿 %zu 档跨进程 mean|Δluma| = %s（max %s）｜动态腿 %zu 行 = %s"
            "（max %s，**只出数**）｜线 = max(%s, %.1f × 动态相邻差中位数 %s) = %s … %s\n",
        a.ref.size(), rtgiDollyNum(rs.mean).c_str(), rtgiDollyNum(rs.max).c_str(), n,
        rtgiDollyNum(ds.mean).c_str(), rtgiDollyNum(ds.max).c_str(),
        rtgiDollyNum(kAaFloorAbsLsb).c_str(), kAaFactor, rtgiDollyNum(yard).c_str(),
        rtgiDollyNum(line).c_str(), okText(ok));
    size_t same = 0;
    for (size_t k = 0; k < n; ++k)
        if (a.dyn[k].anchor == b.dyn[k].anchor)
            ++same;
    if (same == n) {
        r.print("      帧号回显：两臂同 slot 且绝对帧号相同 = %zu/%zu 行 ⟹ `rtgi_trace` 的样本序号"
                "逐行相同。动态腿剩下的差来自 `POST /camera` 的写入落帧在两臂间差 1–2 帧（历史里"
                "多/少一帧 EMA），不是采样序列错开；静态参考腿沉降 `--ref-warm` 帧后已收敛，"
                "跨进程差落在地板内（**不承诺逐位相同**）\n",
            same, n);
    } else {
        r.print("      帧号回显：两臂同 slot 且绝对帧号相同 = %zu/%zu 行。不相同的那些行里"
                " `rtgi_trace` 的样本序号（= frameIndex × kRaysPerPixel + r）不同 ⟹ 单帧逐位不同"
                "**是协议的性质**，不是仪器坏；要逐位可复现的运动态采集请用 `imgqa rtgi-motion`"
                "（零 RPC 写相机）\n",
            same, n);
    }
    if (!ok)
        r.print("      红的意思是：**同档位、长沉降**的静态参考两臂都对不齐，而它的差比「动态腿一行"
                "的相邻差」还大 ⟹ 两臂大概率是两个实验（机位 / --config 与 --config-b / 附件名 /"
                " 渲染尺寸）。G1 已核对回显机位、G3 已核对锚点表，剩下查配置副本是不是同一份\n");
    return ok;
}

}  // namespace

bool runRtgiDollyGuards(RtgiDollyReport& r, const RtgiDollyArm& a, const RtgiDollyArm& b,
    const RtgiDollyStats& sa, const RtgiDollyStats& sb, const RtgiDollyPlan& plan, bool aaMode)
{
    r.print("\n── 仪器守卫（七条全部判「数能不能信」，没有一条判画质）──\n");
    bool ok = true;
    ok = guardMotion(r, "A", a, plan) && ok;
    ok = guardMotion(r, "B", b, plan) && ok;
    ok = guardChain(r, "A", a, plan) && ok;
    ok = guardChain(r, "B", b, plan) && ok;
    ok = guardTiming(r, "A", a, plan) && ok;
    ok = guardTiming(r, "B", b, plan) && ok;
    ok = guardClean(r, a, b) && ok;
    ok = guardNonDegenerate(r, "A", sa) && ok;
    ok = guardNonDegenerate(r, "B", sb) && ok;
    ok = guardHistory(r, "A", sa, plan) && ok;
    ok = guardHistory(r, "B", sb, plan) && ok;
    if (aaMode)
        ok = guardDeterminism(r, a, b, sa, sb) && ok;
    else
        r.print("  G7 两臂同源：**未评**（--config-b 给了第二份配置 = A/B 模式，两臂本来就该不同）。"
                "A/A 自检请去掉 --config-b 重跑\n");
    r.print("  结论：%s。本量具**只出数**——Δ(a)/Δ(b)/噪声/滞后比谁大谁小由读表的人结合守卫结论"
            "判断，命令本身不设画质线。\n",
        ok ? "守卫全绿，读数可用" : "**守卫红，本批读数不可用**（先修仪器再谈数）");
    return ok;
}

}  // namespace RGL::imgqa
