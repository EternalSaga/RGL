// rtgi_motion.cpp —— `imgqa rtgi-motion` 的**采集 + 出表**（判「数能不能信」的六道守卫在
// `rtgi_motion_guards.cpp`，跨 TU 词汇在 `rtgi_motion.h`；🔴 本 TU 不决定退出码的语义，它只把
// 守卫的返回值带出去）。
//
// ## 为什么必须有这条（一句话）
// 实时 RTGI 链（`rtgi.realtime`）出厂默认关，静态画面对 GT 约 2.0 LSB；下一问是「**相机运动**下的
// 去遮挡噪声 / 时域滞后」。`temporal-motion` 读的是 TAA 的 `taa_out`（交付图离理想 720p 多远），
// **不读 GI**；`/camera` 跳切激励又撞债-182。本量具因此：激励 = `camera.lua` 的**帧号纯函数**
// （`frame_yaw` 匀速偏航 / `frame_dolly` 匀速推拉，两档互斥），**零 RPC 写相机**，观测量 = GI 链尾
// 附件 `rtgi_diffuse_full` 的连拍（具名附件连拍与 temporal-motion 的 taa_out alpha 掩膜同一条引擎
// 路径）。未来 history-fix 变体（探针先验注入等）用 `--config-b` 做 A/B。
//
// ## 为什么激励是「帧号纯函数」而不是速度×dt（这一条决定整台仪器能不能成立）
// 抖动相位 = Halton(**绝对帧号**)，机位 = 帧号的纯函数 ⟹ 两臂在同一个绝对帧号上量的就是同一台
// 相机（A/A 才可能逐位相同，A/B 才是同一实验）。dt 驱动 ⟹ 两条时间轴在两个进程里根本不对齐
// （`tools/imgqa/temporal.cpp` 头注释记的就是这件事；推拉档同理：位移 = 每帧量 × 帧号）。
// 两枚门共用引擎里那一枚帧号计数器（`rgl/base/camera.cppm::applyFrameDrivenMotion`）⟹ 偏航与
// 推拉描述的是**同一段时间**，不是两条各自的时间轴。
//
// ## 两档激励量的不是同一件事（读表的人必须先知道这一条）
//   · 偏航档（`--yaw`）：刚体**原地**转动 ⟹ 像素位移与深度无关（u′=(u+tanθ)/(1−u·tanθ)）⟹ 无视差
//     ⟹ **结构上不产生去遮挡**。它量的是「普通运动边缘上的时域行为」。
//   · 推拉档（`--dolly`）：沿视线平移 ⟹ 位移 ∝ 1/深度、随屏位（离主点的半径）变化 ⟹ 有去遮挡，
//     新露出的表面**没有历史**，这正是时域 GI（ReSTIR）闪烁与水波纹的主激励。
//     ⚠ 代价：这一档的帧序列**不是**均匀位移的画面，跨帧读数只能同位对比，不能先配准再比。
//   → 两档各跑一次才有完整的两格，而不是「更准的那一次」。
//
// ## 出什么数（全部在 8-bit PNG 字节域；口径本体 → `rtgi_motion_metric.h` 头注）
//   逐帧（k = 0..burst−1）：meanLuma / spatialNoise（水平+垂直相邻像素 |Δluma| 合并均值）/
//     temporalResidual（相邻帧 |Δluma| 均值；k=0 无定义 → 打印「—」），**整帧与边缘带各一份**；
//   A/B（同一帧号）：d = |A_k − B_k| 的均值 / p99 / `d > 1 LSB` 占比；changed = `d > 1` 像素集上
//     的 spatialNoiseA/B、temporalResidualA/B、meanLumaA/B（谁更平滑/更稳）；亮度比 meanLumaB/meanLumaA。
//   A/A（`--config-b` 缺省）：changed 必须落在地板内（实测 0–1 px；见 G5）——那是**仪器自检**，不是画质结论。
//   🔴 没有任何画质阈值：读数一律 report-only。本命令非零退出的唯一途径 = 六道仪器守卫红。
//   A/B 而 changed 总计 = 0 时额外出一行「**B 键零响应**」（不是守卫，不改退出码）：真机实测
//   `scene.environment.intensity`（1.0→0.5）与 `rtgi.grid.rays_per_probe`（256→64）在**这条附件**上
//   逐位相同（后者只喂探针 bake，实时链是 `1 ray/pixel`），而 `rtgi.debug_emit_rgb_cycle` 有响应
//   （changed 25.7%、亮度比 0.822）⟹ 「B 与 A 一致」既可能是合法结论（键不进门）也可能是白跑，
//   必须出声让人去判，绝不能被读成「A/B 无差异 = 通过」。
//
// ## 已知局限（随输出回显，不许忘）
//   · 字节域 = 交付链已把 HDR 压进 8bit：削顶（255 堆积）与暗部量化不可逆，贴在 0/255 上的像素
//     其噪声与残差被系统性**低估**（与 `build/rgl/rtgi_tools/rtgi_denoise_arm.py` 同口径的固有
//     代价——那份工装是机器本地产物、不在仓库里，口径以本头注为准）；
//   · 边缘带定在**被采帧自身**的梯度上（本量具无参考图）⟹ 带随内容移动，「两臂同式」的对比才作数，
//     绝对带内读数只作形状不作分数；
//   · 采的是 GI 链尾（rgba16_sfloat 的 L，引擎 `convRgba16Half` sRGB 编码后落 PNG），**不是交付面**
//     ——「最终画面噪不噪」归 temporal-* 族量具；
//   · 推拉档**不能**用默认 `--warm`：位移不周期，锚点帧 1800 × 2 mm = 3.6 m 会把相机推过整个
//     Bistro 世界球（半径 ≈1.17 m）。默认值是为偏航档「一整圈」定的，换档就要换 warm（表头会把
//     锚点处的累计位移打出来，G6 红时也给同一条建议）。
//
// ## 采集（绝对帧锚；债-89 纪律，范式抄 `temporal_flicker.cpp`）
//   anchor = kBurstAnchorBase + warm；`advanceToFrame(anchor − kAnchorLead)` → `shotBurstAt(anchor)`。
//   三闸门（发请求前预检 / 引擎 409 / 应答回显）全在 `Engine::shotBurstAt` 内，**不绕过**
//   （不用相对锚的 `shotBurst`）。两臂**串行**、同一个端口 8788；起跑前的残留进程守卫由 `Engine`
//   构造函数的 `pgrep -x rgl` 单实例纪律兑现。两臂锚点**必须相同**：抖动相位 = Halton(绝对帧号)、
//   机位 = 帧号纯函数，同锚才谈得上逐像素 A/B。
//   回显读序（两臂、前后**完全同一种顺序**）：姿态 → 机位 → 帧计数。三次 RPC 各自落在第几帧不
//   确定，但同一顺序 ⟹ 差值里的偏移相消（偏航档当年就靠这条；推拉档同理，见守卫头 G1 的不确定度账）。
#include "rtgi_motion.h"

#include "imgqa.h"
#include "rtgi_dolly_metric.h"  // rtgiClipFractions（字节域削顶/压黑占比；两台仪器同一条字节域口径，只有一份算子）
#include "rtgi_motion_metric.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

/// 一臂引擎日志的扫描结果（G2/G4 的原料；结构在 `rtgi_motion.h`，这里只做扫描）。
/// 扫**最后一次**引擎运行的日志（`build/rgl/imgqa_run.log` 每次启动覆盖 ⟹ 必须在两臂之间读）。
/// 读不到 = 抛：守卫的「0 行」不能建立在读不到上（先例 = `blend_lit.cpp::countErrorLines`）。
RtgiMotionLogScan scanEngineLog()
{
    std::ifstream in(fs::path(buildRglDir()) / "imgqa_run.log", std::ios::binary);
    if (!in)
        throw std::runtime_error(
            "rtgi-motion：读不到 build/rgl/imgqa_run.log——VVL/error 守卫不能建立在没测上");
    const std::string body{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    RtgiMotionLogScan s;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.find("[error]") != std::string::npos)
            ++s.errorLines;
        // VVL 行的两种可能形态都数（口径理由 → 守卫 TU 头 G4）。同一条线两种都命中只记一次。
        if (line.find("Vulkan-Validation") != std::string::npos
            || line.find("VALIDATION") != std::string::npos)
            ++s.vvlLines;
        if (line.find(kRtgiLogUpsample) != std::string::npos)
            s.upsample = true;
        if (line.find(kRtgiLogDiffuseFull) != std::string::npos)
            s.diffuseFull = true;
    }
    return s;
}

/// 一次「姿态 → 机位」的回显（读序在 `collectArm` 里钉死；见文件头「采集」段）。
void readEcho(Engine& eng, RtgiMotionPose& pose)
{
    const EngineCameraPose p = eng.cameraPoseDegrees();
    const EngineCamPos c = eng.cameraPosition();
    pose.yawDegrees = p.yawDegrees;
    pose.pitchDegrees = p.pitchDegrees;
    pose.position = c.position;
    pose.target = c.target;
}

/// 跑一臂：交付配置副本（强制 headless / rtgi.enabled / rtgi.realtime / rpc + **一枚激励键**）→
/// 起引擎 → 空转到绝对锚点 → `shotBurstAt` 连拍 GI 附件 → 逐帧读成字节域 luma → 扫日志。
/// `Engine` 析构（/quit 干净退出、日志落盘）在函数体内完成，日志扫描必须在它之后。
RtgiMotionArm collectArm(const std::string& configDir, const std::string& profileDir,
    const std::string& burstDir, uint32_t anchor, uint32_t burst,
    const RtgiMotionStimulusSpec& stim)
{
    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：判据不跑在合成绿上（ProfileOpts::deliveryConfigDir 注释）
    o.overrideRtgiEnabled = true;     // 第 11 枚例外门：这次跑的就是实时 GI
    o.overrideRtgiRealtime = true;    // 第 12 枚：采的是实时链尾，不是探针 bake
    // 激励键（两档互斥，所以只写被选中的那一枚；另一枚不写 = 引擎默认 0 = 门关）
    o.cameraFrameYaw = stim.kind == RtgiMotionStimulus::Yaw ? stim.yawRadPerFrame : 0.0;
    o.cameraFrameDolly = stim.kind == RtgiMotionStimulus::Dolly ? stim.dollyMeterPerFrame : 0.0;
    // headless=true 与 rpc=true 是交付路径的**无条件**覆写（applyDeliveryRuntimeLua /
    // applyDeliveryDiagnosticsLua），本命令不另开门。
    makeProfile(profileDir, o);

    RtgiMotionArm arm;
    {
        Engine eng(profileDir);  // 端口默认 8788；构造内的 pgrep 单实例守卫 = 「起跑前守残留」
        eng.advanceToFrame(anchor - kAnchorLead);
        // 读序（姿态 → 机位 → 帧计数）两侧同式：三次 RPC 各落在第几帧不确定，差值里相消。
        readEcho(eng, arm.pre);
        arm.framePre = eng.frameCount();
        arm.files = eng.shotBurstAt(burstDir, burst, anchor, "rm_", kRtgiAttachment);
        readEcho(eng, arm.post);
        arm.framePost = eng.frameCount();
        for (const auto& f : arm.files)
            arm.lumas.push_back(byteLuma(readPngBgr(f)));
    }  // Engine 析构 = /quit + 等退出；日志随进程收尾落盘
    arm.log = scanEngineLog();
    return arm;
}

/// 一臂的「实测 vs 配置」那一行（**按激励分档**：量纲不同，两档不可能同一行）。
void printStimulusLine(RtgiMotionReport& r, const RtgiMotionArm& arm,
    const RtgiMotionStimulusSpec& stim)
{
    if (stim.kind == RtgiMotionStimulus::Yaw) {
        const double configured = stim.yawRadPerFrame * kRtgiMotionRad2Deg;
        const long span = arm.frameSpan();
        const double measured = span > 0
            ? rtgiMotionFoldDeg(arm.post.yawDegrees - arm.pre.yawDegrees) / static_cast<double>(span)
            : kRtgiMotionNaN;
        r.print("  帧计数 %u→%u（Δ=%ld）｜yaw %s°→%s°｜实测 %s°/帧 vs 配置 %s°/帧\n", arm.framePre,
            arm.framePost, span, rtgiMotionNum(arm.pre.yawDegrees, 6).c_str(),
            rtgiMotionNum(arm.post.yawDegrees, 6).c_str(), rtgiMotionNum(measured, 6).c_str(),
            rtgiMotionNum(configured, 6).c_str());
        return;
    }
    const RtgiMotionDollyRate d
        = rtgiMotionDollyRate(arm.pre.position, arm.post.position, arm.pre.aim(), arm.frameSpan());
    r.print("  帧计数 %u→%u（Δ=%ld）｜position %s → %s\n", arm.framePre, arm.framePost,
        arm.frameSpan(), rtgiMotionVecText(arm.pre.position).c_str(),
        rtgiMotionVecText(arm.post.position).c_str());
    r.print("  沿视线 %s m/帧 vs 配置 %s m/帧｜侧向残差 %s m/帧｜整段位移 %s m（= %s 帧的量）"
            "｜yaw %s°→%s°｜pitch %s°→%s°\n",
        rtgiMotionNum(d.alongPerFrame, 8).c_str(),
        rtgiMotionNum(stim.dollyMeterPerFrame, 8).c_str(), rtgiMotionNum(d.offPerFrame, 8).c_str(),
        rtgiMotionNum(d.distance, 6).c_str(),
        rtgiMotionNum(std::abs(stim.dollyMeterPerFrame) > 0.0
                ? d.distance / std::abs(stim.dollyMeterPerFrame)
                : kRtgiMotionNaN,
            1).c_str(),
        rtgiMotionNum(arm.pre.yawDegrees, 6).c_str(), rtgiMotionNum(arm.post.yawDegrees, 6).c_str(),
        rtgiMotionNum(arm.pre.pitchDegrees, 6).c_str(), rtgiMotionNum(arm.post.pitchDegrees, 6).c_str());
}

/// 一臂的**削顶 / 压黑**占比（全 burst 的均值；算子复用 `rtgiClipFractions`，口径与理由 →
/// `rtgi_dolly_metric.h` 的同名注释，那里是为 `rtgi-dolly` 立的，本量具同一条字节域口径就直接吃
/// 它，**不抄第二份**）。
/// 为什么推拉档特别需要这一列：G6 只拦「全黑 / 全平」，而机位**贴进几何**时画面是**整幅近面**——
/// meanLuma 很高、噪声也有（G6 绿），但 GI 链尾整片贴在 254 上 ⟹ 逐帧 LSB 读数全部失去含义。
/// 实跑（2026-11-13，交付机位 `--dolly 0.002 --warm 0`）就撞在这：meanLuma 236.0，六条守卫全绿。
/// 🔴 这条是**读数不是守卫**（改退出码 = 给画质设线）；它的作用是让「噪声很小」这句话能被读者
/// 分辨成「时域链稳」还是「图整个贴在 255 上」。
void printClipLine(RtgiMotionReport& r, const RtgiMotionArm& arm)
{
    double hi = 0.0;
    double lo = 0.0;
    for (const auto& m : arm.lumas) {
        const auto f = rtgiClipFractions(m);
        hi += f.first;
        lo += f.second;
    }
    const double n = static_cast<double>(std::max<size_t>(1, arm.lumas.size()));
    r.print("  削顶（≥254）占比 = %s%%｜压黑（==0）占比 = %s%%（字节域不可逆；这两格大时上表的"
            " LSB 读数含义受限。读数不是守卫）\n",
        rtgiMotionNum(100.0 * hi / n, 2).c_str(), rtgiMotionNum(100.0 * lo / n, 2).c_str());
}

/// 一臂的逐帧表（整帧 + 边缘带）。
void printArmTable(RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm,
    const RtgiMotionSeries& s, const RtgiMotionStimulusSpec& stim)
{
    r.print("\n── 臂 %s：逐帧（字节域 luma，LSB；「—」= 无定义：首帧无前帧 / 空带）──\n", name);
    printStimulusLine(r, arm, stim);
    r.print("  日志：[error]=%d 行｜VVL=%d 行｜\"%s\"=%s｜\"%s\"=%s\n", arm.log.errorLines,
        arm.log.vvlLines, kRtgiLogUpsample, arm.log.upsample ? "在" : "**缺**",
        kRtgiLogDiffuseFull, arm.log.diffuseFull ? "在" : "**缺**");
    printClipLine(r, arm);
    r.print("   k | meanLuma | spatialNoise | temporalResidual | 带px | 带spatialNoise | 带temporalResidual\n");
    for (size_t k = 0; k < s.full.size(); ++k) {
        const auto& f = s.full[k];
        const auto& e = s.edge[k];
        r.print("  %2zu | %8s | %12s | %16s | %6lld | %14s | %18s\n", k,
            rtgiMotionNum(f.meanLuma).c_str(), rtgiMotionNum(f.spatialNoise).c_str(),
            rtgiMotionNum(f.temporalResidual).c_str(), static_cast<long long>(s.bands[k].pixels),
            rtgiMotionNum(e.spatialNoise).c_str(), rtgiMotionNum(e.temporalResidual).c_str());
    }
}

/// A/B 逐帧对表 + 汇总（同一帧号配对；k=0 的时域两列是「—」）。`aaMode` = A/A 自检：
/// 那里 changed 恒 0 是**期望**（G5 判的就是它），不能再喊一遍「B 键零响应」。
RtgiMotionAbSummary printAbTable(
    RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b, bool aaMode)
{
    r.print("\n── A/B（同一帧号；d = |A−B| 字节 luma；changed = d > %.0f LSB）──\n",
        kRtgiMotionChangedThr);
    r.print("   k | meanD | p99D | changed占比 | changedPx | spN_A | spN_B | trA | trB | lumaA | lumaB\n");
    RtgiMotionAbSummary summary;
    for (size_t k = 0; k < a.lumas.size(); ++k) {
        const cv::Mat prevA = k > 0 ? a.lumas[k - 1] : cv::Mat{};
        const cv::Mat prevB = k > 0 ? b.lumas[k - 1] : cv::Mat{};
        const RtgiMotionAbStat d = rtgiMotionAbPair(a.lumas[k], b.lumas[k], prevA, prevB);
        summary.changedTotal += d.changedPixels;
        summary.maxMeanD = std::max(summary.maxMeanD, d.meanD);
        r.print("  %2zu | %5s | %4s | %9s | %9lld | %5s | %5s | %4s | %4s | %5s | %5s\n", k,
            rtgiMotionNum(d.meanD).c_str(), rtgiMotionNum(d.p99D).c_str(),
            rtgiMotionNum(100.0 * d.changedFraction).c_str(),
            static_cast<long long>(d.changedPixels), rtgiMotionNum(d.spatialNoiseA).c_str(),
            rtgiMotionNum(d.spatialNoiseB).c_str(), rtgiMotionNum(d.temporalResidualA).c_str(),
            rtgiMotionNum(d.temporalResidualB).c_str(), rtgiMotionNum(d.meanLumaA).c_str(),
            rtgiMotionNum(d.meanLumaB).c_str());
    }
    const double ratio = rtgiLumaRatio(a.lumas, b.lumas);
    r.print("  changed 总像素 = %lld｜亮度比 meanLumaB/meanLumaA = %s%s\n",
        static_cast<long long>(summary.changedTotal), rtgiMotionNum(ratio, 6).c_str(),
        std::isnan(ratio) ? "（A 臂均值为 0 = 无亮度可比，先查画面是不是黑的）" : "");
    // A/B 而**一个像素都没差** = B 键在这条附件上零响应。真机实测两枚「看着该有用」的键都是这个
    // 形态：`scene.environment.intensity`（1.0→0.5）与 `rtgi.grid.rays_per_probe`（256→64）——
    // 后者只喂探针 bake，实时链是 `1 ray/pixel`（引擎日志 `rtgi: realtime trace … 1 ray/pixel`）。
    // 为什么只是**出声**而不是红守卫：「B 与 A 逐位相同」本身是一次合法测量（键不进门 = 结论），
    // 红会把这种合法运行误判成仪器坏；但它绝不能被读成「两臂一致 = 无差异 = 通过」。
    if (!aaMode && summary.changedTotal == 0)
        r.print("  🔴 **B 键零响应**：两臂 %zu 张 PNG 逐位相同 ⟹ 本次 A/B 没有对比对象。"
                "先确认这个键进不进**实时链尾**（bake 侧的键 / 不进 GI 的场景键都会是这个形态），"
                "别把它读成「A/B 无差异」。\n",
            a.files.size());
    return summary;
}

/// 表头：激励是什么、跑在哪一帧上、累计走了多远（推拉档那一行是防「穿墙了还以为在量噪声」的）。
void printRunHeader(RtgiMotionReport& r, const std::string& configDir,
    const std::string& configBDir, int warm, int burst, const RtgiMotionStimulusSpec& stim,
    double edgePct, uint32_t anchor)
{
    r.print("=== imgqa rtgi-motion —— 运动态 RTGI 量具（只出数、无 GT、无画质阈值；A/A = 仪器自检）===\n");
    r.print("  config A = %s\n  config B = %s\n", configDir.c_str(),
        (configBDir.empty() ? "(缺省 = A) → **A/A 仪器自检模式**" : configBDir.c_str()));
    if (stim.kind == RtgiMotionStimulus::Yaw) {
        const double yawDeg = stim.yawRadPerFrame * kRtgiMotionRad2Deg;
        r.print("  激励 = **偏航**（camera.lua `frame_yaw`）= %.8g rad/帧（%.6f°/帧）｜"
                "刚体原地转动：无视差、无去遮挡\n",
            stim.yawRadPerFrame, yawDeg);
    }
    else {
        const double travelled = static_cast<double>(anchor) * stim.dollyMeterPerFrame;
        r.print("  激励 = **推拉**（camera.lua `frame_dolly`）= %.8g 米/帧（>0 沿视线推进）｜"
                "有视差 = 有去遮挡；位移 ∝ 1/深度 且随屏位变化 ⟹ 跨帧读数只能同位对比\n",
            stim.dollyMeterPerFrame);
        r.print("  推拉档的累计量：锚点帧 %u × 每帧量 = %s m（Bistro 世界球半径 ≈1.17 m；"
                "超过它就是穿过几何，不是「画面变干净了」）\n",
            anchor, rtgiMotionNum(travelled, 4).c_str());
    }
    r.print("  warm=%d burst=%d edge-pct=%.2f｜附件 = %s\n", warm, burst, edgePct, kRtgiAttachment);
    r.print("  锚点 = kBurstAnchorBase(%u) + warm = %u（两臂同一个绝对帧号；shotBurstAt 三闸门自证）\n",
        kBurstAnchorBase, anchor);
}

/// 参数校验：把「跑不出来」的形态在起跑前挡掉（三种互斥/无效组合各一条，指名字段）。
[[nodiscard]] std::optional<std::string> validateArgs(int warm, int burst, double yawRad,
    double dollyMeter, bool yawSupplied, double edgePct)
{
    if (burst < 2 || warm < 0 || !(edgePct > 0.0 && edgePct <= 1.0))
        return "参数越界：--burst ≥ 2（temporalResidual 要相邻帧对）、--warm ≥ 0、"
               "--edge-pct ∈ (0,1]";
    if (dollyMeter != 0.0 && yawSupplied && yawRad != 0.0)
        return "两枚激励互斥：`--dolly` 与非零的显式 `--yaw` 不能同时给。一台仪器不跑两套时序"
               "前提（G1/G3 的判据本体按档分岔，见 `-h`），要两种都测请跑两次：一次默认（偏航）、"
               "一次只带 `--dolly`。";
    if (dollyMeter == 0.0 && yawRad == 0.0)
        return "没有运动激励：`--yaw` 与 `--dolly` 都是 0 ⟹ 本量具无对象（静止机位请用 "
               "`just regress burst` / `imgqa temporal-*` 族）";
    return std::nullopt;
}

void printMotionUsage()
{
    std::printf("用法: imgqa rtgi-motion [--config <dir>] [--config-b <dir>] [--warm N] [--burst N]\n"
                "      [--yaw <rad/frame> | --dolly <meter/frame>] [--edge-pct P] [--out <dir>]\n"
                "  --burst ≥ 2（temporalResidual 要相邻帧对）；--edge-pct ∈ (0,1]（0.90 = 梯度最高的 10%）\n"
                "  激励两档互斥：缺省 = --yaw 0.00349066（0.2°/帧，原地偏航，无视差）；给了 --dolly\n"
                "  （米/帧，沿视线推拉，**有**视差 = 有去遮挡）就用推拉档，此时 --yaw 不再被消费。\n"
                "  两档都非零 = 拒绝（同一台仪器不跑两套时序前提）；推拉档请**同时调小 --warm**\n"
                "  （位移不周期：锚点帧 × 每帧量 = 累计推进，默认 1800 帧 × 2 mm = 3.6 m 会穿墙）。\n");
}

}  // namespace

std::string rtgiMotionNum(double v, int digits)
{
    if (std::isnan(v))
        return "—";
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", digits, v);
    return b;
}

std::string rtgiMotionVecText(const std::array<double, 3>& v)
{
    char b[128];
    std::snprintf(b, sizeof b, "(%.6f, %.6f, %.6f)", v[0], v[1], v[2]);
    return b;
}

double rtgiMotionFoldDeg(double d)
{
    double x = std::fmod(d, 360.0);
    if (x > 180.0)
        x -= 360.0;
    if (x < -180.0)
        x += 360.0;
    return x;
}

int cmdRtgiMotion(const std::string& configDir, const std::string& configBDir, int warm,
    int burst, double yawRadPerFrame, double dollyMeterPerFrame, bool yawSupplied, double edgePct,
    const std::string& outDir)
{
    if (const auto bad = validateArgs(warm, burst, yawRadPerFrame, dollyMeterPerFrame, yawSupplied,
                                   edgePct);
        bad) {
        printMotionUsage();
        std::printf("  🔴 %s\n", bad->c_str());
        return 2;
    }
    RtgiMotionStimulusSpec stim;
    stim.kind = dollyMeterPerFrame != 0.0 ? RtgiMotionStimulus::Dolly : RtgiMotionStimulus::Yaw;
    stim.yawRadPerFrame = stim.kind == RtgiMotionStimulus::Dolly ? 0.0 : yawRadPerFrame;
    stim.dollyMeterPerFrame = dollyMeterPerFrame;

    const bool aaMode = configBDir.empty() || configBDir == configDir;
    const std::string cfgB = aaMode ? configDir : configBDir;
    const auto anchor = kBurstAnchorBase + static_cast<uint32_t>(warm);
    const auto n = static_cast<uint32_t>(burst);

    const fs::path out = fs::path(outDir).is_absolute()
        ? fs::path(outDir)
        : fs::path(projectRoot()) / outDir;
    std::error_code ec;
    fs::remove_all(out / "arm_a", ec);  // 陈旧 burst 不清掉，读者会把上一次的图当这次的
    fs::remove_all(out / "arm_b", ec);
    fs::create_directories(out, ec);

    RtgiMotionReport r;
    printRunHeader(r, configDir, configBDir, warm, burst, stim, edgePct, anchor);
    r.print("  已知局限：字节域削顶/暗部量化会**低估**贴 0/255 像素的噪声；边缘带定在被采帧自身梯度上\n"
            "            （两臂同式的对比才作数）；采的是 GI 链尾 L，不是交付面。详见本命令 -h 与源码头注。\n");

    const std::string base = buildRglDir();
    RtgiMotionArm a;
    RtgiMotionArm b;
    try {
        r.print("\n  采集臂 A …\n");
        a = collectArm(configDir, base + "/imgqa_rtgi_motion_a", (out / "arm_a").string(), anchor,
            n, stim);
        r.print("  采集臂 B %s…\n", aaMode ? "（A/A：同一份配置的第二跑）" : "");
        b = collectArm(cfgB, base + "/imgqa_rtgi_motion_b", (out / "arm_b").string(), anchor, n,
            stim);
    }
    catch (const std::exception& e) {
        r.print("\n[采集失败] %s\n", e.what());
        std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
        o << r.text;
        return 1;
    }

    // 度量层（纯函数，selftest 直测的就是它）+ 读数表 + 仪器守卫（判据本体在另一个 TU）。
    const RtgiMotionSeries sa = rtgiMotionSeriesStats(a.lumas, edgePct);
    const RtgiMotionSeries sb = rtgiMotionSeriesStats(b.lumas, edgePct);
    printArmTable(r, "A", a, sa, stim);
    printArmTable(r, "B", b, sb, stim);
    const RtgiMotionAbSummary ab = printAbTable(r, a, b, aaMode);
    const bool ok = runRtgiMotionGuards(r, a, b, stim, anchor, n, aaMode, ab);

    std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
    o << r.text;
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
