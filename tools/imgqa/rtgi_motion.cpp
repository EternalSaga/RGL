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

/// 逐行计数那一遍（error / VVL / ReSTIR 生产段）。VVL 的两种形态都数（标记来源 =
/// `rgl/utils.cppm` 的 vulkanDebugCallback 把日志源文件名写成 `Vulkan-Validation`；同一条线
/// 两种都命中只记一次）。口径逐字同 `rtgi-dolly` 的那份。
void scanEngineLine(const std::string& line, RtgiMotionLogScan& s)
{
    if (line.find("[error]") != std::string::npos)
        ++s.errorLines;
    if (line.find("Vulkan-Validation") != std::string::npos
        || line.find("VALIDATION") != std::string::npos)
        ++s.vvlLines;
    if (line.find(kRtgiLogRestir) != std::string::npos)
        s.restirArm = true;
}

/// 一条 needle 在整份日志里的命中情况（命中行数 + 首行原文，截到 120 字符：够认出是哪一行，
/// 又不把 result.txt 撑爆）。
/// 拆出本函数的触发点 = 样式护栏（`scanEngineLog` 加完逐条扫描后认知 27 > 15），缝 = 「按行计数」
/// vs「在整份文本里找一条子串」：两者的失效形态不同轴（前者漏的是标记串，后者漏的是命中行定位）。
[[nodiscard]] RtgiMotionLogHit scanNeedle(const std::string& body, const RtgiLogNeedle& n)
{
    RtgiMotionLogHit hit;
    hit.needle = n.needle;
    hit.what = n.what;
    for (size_t at = body.find(n.needle); at != std::string::npos;
         at = body.find(n.needle, at + n.needle.size())) {
        if (hit.lines == 0) {
            const size_t start = body.rfind('\n', at);
            const size_t from = start == std::string::npos ? 0 : start + 1;
            const size_t eol = body.find('\n', at);
            hit.sample
                = body.substr(from, eol == std::string::npos ? std::string::npos : eol - from);
            if (hit.sample.size() > 120)
                hit.sample = hit.sample.substr(0, 120) + "…";
        }
        ++hit.lines;
    }
    return hit;
}

/// 扫**最后一次**引擎运行的日志（`build/rgl/imgqa_run.log` 每次启动覆盖 ⟹ 必须在两臂之间读）。
/// 读不到 = 抛：守卫的「0 行」与「链在场」都不能建立在没测上。
/// `needles` = 本次采集口径下**必须真出现过**的指纹清单（`rtgiRequiredLogNeedles` 现算），逐条扫。
/// 另外单独记 `restirArm`（`rtgi restir:` 在不在）：它不在清单里也照样要读 —— 两臂里只有一臂出现
/// 它，就等于两臂的**同名附件装的是不同的量**（口径不同，见 `printDomainCaveat`）。那句话只能由
/// 引擎报，不能由命令行猜。
RtgiMotionLogScan scanEngineLog(const std::vector<RtgiLogNeedle>& needles)
{
    std::ifstream in(fs::path(buildRglDir()) / "imgqa_run.log", std::ios::binary);
    if (!in)
        throw std::runtime_error(
            "rtgi-motion：读不到 build/rgl/imgqa_run.log——VVL/error 与「链在场」守卫不能建立在没测上");
    const std::string body{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    RtgiMotionLogScan s;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line))
        scanEngineLine(line, s);
    for (const auto& n : needles)
        s.hits.push_back(scanNeedle(body, n));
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

/// 跑一臂：交付配置副本（强制 headless / rtgi 双门 + rpc + **一枚激励键** + 可选 NRD 三门）→
/// 起引擎 → 空转到绝对锚点 → `shotBurstAt` 连拍**采集面** → 逐帧读成字节域 luma → 扫日志。
/// `Engine` 析构（/quit 干净退出、日志落盘）在函数体内完成，日志扫描必须在它之后。
RtgiMotionArm collectArm(const std::string& configDir, const std::string& profileDir,
    const std::string& burstDir, uint32_t anchor, uint32_t burst,
    const RtgiMotionStimulusSpec& stim, const RtgiMotionCapture& capture)
{
    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：判据不跑在合成绿上（ProfileOpts::deliveryConfigDir 注释）
    o.overrideRtgiEnabled = true;     // 第 11 枚例外门：这次跑的就是实时 GI
    o.overrideRtgiRealtime = true;    // 第 12 枚：采的是实时链尾，不是探针 bake
    // 第 13/14/15 枚（`--nrd` = 真 NRD 尾）：`nrd_external` 蕴含 restir + nrd_shape
    //（判点 = `rgl/app/main_graph.cppm`，不满足直接拒启动），所以三门一起写。形态逐字同
    // `rtgi-dolly --nrd`；构建没带 RGL_NRD 的拦截在起跑前（`nrdBuildNotice`），**不静默回落**。
    if (capture.nrd) {
        o.overrideRtgiRestir = true;
        o.overrideRtgiNrdShape = true;
        o.overrideRtgiNrdExternal = true;
    }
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
        // 采集面（`--attachment`）：交付面 = 传空串给引擎（后缓冲），具名附件 = 原名。
        arm.files = eng.shotBurstAt(
            burstDir, burst, anchor, "rm_", rtgiRpcAttachment(capture.attachment));
        readEcho(eng, arm.post);
        arm.framePost = eng.frameCount();
        for (const auto& f : arm.files)
            arm.lumas.push_back(byteLuma(readPngBgr(f)));
    }  // Engine 析构 = /quit + 等退出；日志随进程收尾落盘
    arm.log = scanEngineLog(rtgiRequiredLogNeedles(capture.attachment, capture.nrd));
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

/// 一臂的**亮度分布**那一行（mean/p50/p95 + 削顶/压黑；口径 → `rtgiMotionLumaDistribution`）。
/// 为什么这一行特别为「推拉档 + 换采集面」而加：G6 只拦「全黑 / 全平」，而机位**贴进几何**时
/// 画面是**整幅近面**——meanLuma 很高、噪声也有（G6 绿），但那一面整片贴在 254 上 ⟹ 逐帧 LSB
/// 读数全部失去含义。实跑（2026-11-13，交付机位 `--dolly 0.002 --warm 0`）就撞在这：
/// meanLuma 236.0，六条守卫全绿。p50/p95 补的是另一格：两臂均值差 2 倍时，「整条分布挪了」与
/// 「只有一条尾巴挪了」处置不同，而均值分不开。
/// 🔴 这条是**读数不是守卫**（改退出码 = 给画质设线）；它的作用是让「噪声很小」这句话能被读者
/// 分辨成「时域链稳」还是「图整个贴在 255 上」。
void printDistributionLine(RtgiMotionReport& r, const RtgiMotionArm& arm)
{
    std::string note;
    try {
        const RtgiLumaDistribution d = rtgiMotionLumaDistribution(arm.lumas);
        note = "  亮度分布（" + std::to_string(d.frames) + " 帧逐帧统计的均值）：mean = "
            + rtgiMotionNum(d.mean) + "｜p50 = " + rtgiMotionNum(d.p50) + "｜p95 = "
            + rtgiMotionNum(d.p95) + "｜削顶（≥254）= " + rtgiMotionNum(100.0 * d.clipHi, 2)
            + "%｜压黑（==0）= " + rtgiMotionNum(100.0 * d.clipLo, 2)
            + "%（字节域不可逆；这两格大时上表的 LSB 读数含义受限。读数不是守卫）\n";
    }
    catch (const std::exception& e) {
        note = std::string("  亮度分布：**算不出**（") + e.what() + "）\n";
    }
    r.print("%s", note.c_str());
}

/// 一臂的**时域残差尖峰突出度**两行（边缘带 + 整帧；口径与「为什么不比均值」→
/// `rtgiMotionSpikeProminence` 声明处）。序列 = 度量层那份逐帧 `temporalResidual`，
/// 首帧的 NaN 由度量层剔掉（本层不自己判 k==0，免得两处口径各写一遍）。
[[nodiscard]] std::vector<double> residualSeries(const std::vector<RtgiMotionFrameStat>& fs)
{
    std::vector<double> out;
    out.reserve(fs.size());
    for (const auto& f : fs)
        out.push_back(f.temporalResidual);
    return out;
}

void printSpikeLines(RtgiMotionReport& r, const RtgiMotionSeries& s)
{
    const auto line = [&r](const char* what, const std::vector<double>& xs) {
        const RtgiSpikeProminence p = rtgiMotionSpikeProminence(xs);
        r.print("  尖峰突出度%s：本底(p50) = %s｜最尖一帧 = %s｜max/median = %s｜≥%.1f× 本底的帧数"
                " = %s / %lld（「—」= 样本不足或本底为 0；均值不做判据，理由见 -h）\n",
            what, rtgiMotionNum(p.baseline).c_str(), rtgiMotionNum(p.peak).c_str(),
            rtgiMotionNum(p.prominence, 3).c_str(), kRtgiMotionSpikeFactor,
            p.spikes < 0 ? "—" : std::to_string(p.spikes).c_str(),
            static_cast<long long>(p.samples));
    };
    line("（边缘带时域残差）", residualSeries(s.edge));
    line("（整帧时域残差）  ", residualSeries(s.full));
}

/// 一臂的逐帧表（整帧 + 边缘带）。
void printArmTable(RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm,
    const RtgiMotionSeries& s, const RtgiMotionStimulusSpec& stim,
    const RtgiMotionCapture& capture, const RtgiMotionSharpSeries& sharp,
    const std::string& sharpUnavailable)
{
    r.print("\n── 臂 %s：逐帧（字节域 luma，LSB；「—」= 无定义：首帧无前帧 / 空带）──\n", name);
    printStimulusLine(r, arm, stim);
    r.print("  采集面 = %s（尾 = %s）\n", rtgiFaceLabel(capture.attachment).c_str(),
        capture.tailName());
    r.print("  日志：[error]=%d 行｜VVL=%d 行｜\"%s\"=%s\n", arm.log.errorLines, arm.log.vvlLines,
        kRtgiLogRestir, arm.log.restirArm ? "在（ReSTIR 生产段）" : "缺（对照臂）");
    printDistributionLine(r, arm);
    printSpikeLines(r, s);
    // 与尖峰并排的那根秤砣：尖峰只认「相邻帧差小」，糊成一坨也能拿高分（理由 → 本 TU 头注）。
    printRtgiMotionSharpSummary(r, name, sharp, sharpUnavailable);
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

/// **域口径**那一段（只在「两臂的生产段不同」时打印；事实来源 = 引擎日志里的 `rtgi restir:`，
/// 不是命令行——用被测量证明被测量）。
///
/// 这段是本轮 A 的读数能不能被解释的开关：两臂的**同名附件装的不是同一个量**，所以「两臂
/// meanLuma 差 2.1–2.7×」这句话在这条链上从一开始就没有可比的对象。逐条给出文件与函数名，
/// 读表的人可以自己去核。
void printDomainCaveat(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b,
    const RtgiMotionCapture& capture)
{
    if (a.log.restirArm == b.log.restirArm)
        return;
    r.print("\n── 🔴 两臂**不同域**（这条链上的 meanLuma / p50 / p95 比值因此不可读，先读这段）──\n");
    r.print("  事实：臂 %s 的日志里有 \"%s\"（ReSTIR 生产段），臂 %s 没有 ⟹ 两臂跑的是两条生产段。\n",
        a.log.restirArm ? "A" : "B", kRtgiLogRestir, a.log.restirArm ? "B" : "A");
    r.print("  写这一面的 pass：**同一个**（`rgl/scene/render_graph_decorate_rtgi.cppm` 的 "
            "`rtgi_upsample` 写 `rtgi_diffuse_full`，两条臂共用同一张 `rtgi_upsample.comp.slang`）。\n");
    r.print("  但**喂进去的量不同域**：对照臂 `rtgi_fixed` ← `rtgi_history_fix`（入射辐亮度 L）；"
            "ReSTIR 臂 `rtgi_fixed` ← `restir_resolve`（**出射 radiance**，已乘 BRDF·visibility）"
            "——口径见 `rgl/shaders/restir_resolve.comp.slang` 文件头与 "
            "`rgl/frame/rtgi_restir_impl.cppm::resolve` 的启动日志原文。\n");
    r.print("  消费者按一个位选路：`rgl/shaders/scene.slang::RtgiParamsBlock::finalParams.x`"
            "（CPU 侧 = `rgl/app/main_impl.cppm` 的 `tuning.restirFinalBrdf = rtgiTraceDecorated "
            "&& rtgi.restir`，经 `rgl/scene/render_list_scene_tail.cppm` 写入）。读取面 = "
            "`rgl/shaders/rtgi.slang`：对照臂走 `rtgiIrradiance`（返回 `π·L`，随后 `rtgiDiffuse` "
            "除 π、乘 albedo/π），ReSTIR 臂走 `rtgiRealtimeRadiance`（**原样加**，再乘一次就是双乘）。\n");
    r.print("  ⟹ 附件上 ReSTIR 臂比对照臂**恰好少乘一次 π、多乘一次 albedo**（净 ≈ ×albedo），"
            "所以链上任何一级的 meanLuma 比值都不是「谁丢了能量」。可比的两格 = **交付面**"
            "（两条臂在那里同域）与**比值随帧号的变化**（同域内的相对量）。\n");
    if (!rtgiIsDeliveryFace(capture.attachment))
        r.print("  ⚠ 本跑采的是具名附件 **%s**，正是那段不同域的面之一：表里的亮度比只说明"
                "口径差，不说明质量差。\n",
            capture.attachment.c_str());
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

/// 表头：激励是什么、跑在哪一帧上、**采哪一面 / 装哪条尾**、累计走了多远（推拉档那一行是防
/// 「穿墙了还以为在量噪声」的）。
void printRunHeader(RtgiMotionReport& r, const RtgiMotionRun& run,
    const RtgiMotionCapture& capture, int warm, int burst)
{
    r.print("=== imgqa rtgi-motion —— 运动态 RTGI 量具（只出数、无 GT、无画质阈值；A/A = 仪器自检）===\n");
    r.print("  config A = %s\n  config B = %s\n", run.configDir.c_str(),
        (run.configBDir.empty() ? "(缺省 = A) → **A/A 仪器自检模式**" : run.configBDir.c_str()));
    const RtgiMotionStimulusSpec& stim = run.stim;
    if (stim.kind == RtgiMotionStimulus::Yaw) {
        const double yawDeg = stim.yawRadPerFrame * kRtgiMotionRad2Deg;
        r.print("  激励 = **偏航**（camera.lua `frame_yaw`）= %.8g rad/帧（%.6f°/帧）｜"
                "刚体原地转动：无视差、无去遮挡\n",
            stim.yawRadPerFrame, yawDeg);
    }
    else {
        const double travelled = static_cast<double>(run.anchor) * stim.dollyMeterPerFrame;
        r.print("  激励 = **推拉**（camera.lua `frame_dolly`）= %.8g 米/帧（>0 沿视线推进）｜"
                "有视差 = 有去遮挡；位移 ∝ 1/深度 且随屏位变化 ⟹ 跨帧读数只能同位对比\n",
            stim.dollyMeterPerFrame);
        r.print("  推拉档的累计量：锚点帧 %u × 每帧量 = %s m（Bistro 世界球半径 ≈1.17 m；"
                "超过它就是穿过几何，不是「画面变干净了」）\n",
            run.anchor, rtgiMotionNum(travelled, 4).c_str());
    }
    r.print("  warm=%d burst=%d edge-pct=%.2f｜采集面 = %s｜去噪尾 = %s%s\n", warm, burst, run.edgePct,
        rtgiFaceLabel(capture.attachment).c_str(), capture.tailName(),
        rtgiIsDeliveryFace(capture.attachment)
            ? "（RPC 不传 attachment = 后缓冲；图里没有叫 swapchain 的附件）" : "");
    r.print("  锚点 = kBurstAnchorBase(%u) + warm = %u（两臂同一个绝对帧号；shotBurstAt 三闸门自证）\n",
        kBurstAnchorBase, run.anchor);
    // 边宽列的采样窗口回显：**这是读数的一部分**（读表的人必须知道数是屏幕上哪块取的），
    // 数值唯一出处 = `RtgiMotionSharpWindow` 的默认值，`-h` 与 selftest 都对账这一句。
    r.print("  边宽列（缺省开）窗口：%s\n", rtgiMotionSharpGeometryText().c_str());
    r.print("  已知局限：字节域削顶/暗部量化会**低估**贴 0/255 像素的噪声；边缘带定在被采帧自身梯度上\n"
            "            （两臂同式的对比才作数）；采集面由上面的「采集面」一行给出，**不是**交付面时\n"
            "            「最终画面噪不噪」不归本命令判。边宽列走 PNG 字节域（raw 通路不认这枚附件，"
            "理由见\n"
            "            本命令 -h），平台中位数贴 0 或 254 的剖面**不给数**、只计数。详见 -h 与源码头注。\n");
}

/// 一个采集面的一跑（两臂采集 → 度量层 → 表 → 六道守卫）。住本 TU：缝 = 「一面之内」，
/// 逐级清单与逐级汇总表在 `rtgi_motion_ladder.cpp`。`levelDir` = 本面的目录（相对
/// `run.outRoot`）；**单面跑传空串** ⟹ 目录仍是 `arm_a`/`arm_b`（与加这两个旋钮之前逐字相同，
/// 缺省档的可比性包括产物落点），逐级跑才多一层「序号_面名」目录。
/// 返回守卫是否全绿；`res` 带出逐级汇总表要的那几格读数。
bool runRtgiMotionLevel(RtgiMotionReport& r, const RtgiMotionRun& run,
    const RtgiMotionCapture& capture, const std::string& levelDir, RtgiMotionLevelResult& res)
{
    const int warm = static_cast<int>(run.anchor - kBurstAnchorBase);
    res.attachment = capture.attachment;
    printRunHeader(r, run, capture, warm, static_cast<int>(run.burst));

    const fs::path out = levelDir.empty()
        ? fs::path(run.outRoot) : fs::path(run.outRoot) / levelDir;
    RtgiMotionArm a;
    RtgiMotionArm b;
    try {
        r.print("\n  采集臂 A …\n");
        a = collectArm(run.configDir, run.profileBase + "/imgqa_rtgi_motion_a",
            (out / "arm_a").string(), run.anchor, run.burst, run.stim, capture);
        r.print("  采集臂 B %s…\n", run.aaMode() ? "（A/A：同一份配置的第二跑）" : "");
        b = collectArm(run.aaMode() ? run.configDir : run.configBDir,
            run.profileBase + "/imgqa_rtgi_motion_b", (out / "arm_b").string(), run.anchor,
            run.burst, run.stim, capture);
    }
    catch (const std::exception& e) {
        // 🔴 采集失败**不是**「读数不好看」，是这批数根本没有。逐级模式里这一面的那行表会全是
        // 「—」，而其余面照跑（一条链上少一级 ≠ 整台仪器坏）；这里不吞异常信息，原文进 result.txt。
        r.print("\n[采集失败] 采集面 %s：%s\n", capture.attachment.c_str(), e.what());
        return false;
    }
    res.collected = true;

    // 度量层（纯函数，selftest 直测的就是它）+ 读数表 + 仪器守卫（判据本体在另一个 TU）。
    const RtgiMotionSeries sa = rtgiMotionSeriesStats(a.lumas, run.edgePct);
    const RtgiMotionSeries sb = rtgiMotionSeriesStats(b.lumas, run.edgePct);
    // 边宽列（缺省开启，无开关）。整列**不适用**时把原因原文留着打印，不静默少一列：
    // 半分辨率那几级（640×360）走的就是这条分支——窗口的像素坐标只在全分辨率面上有意义。
    // 一臂失败 = 两臂一起不出（窗口是公共刻度，一臂量能出、另一臂量不出 = 网格不同，
    // 那已经不是一个实验了），所以只留一份原因。
    RtgiMotionSharpSeries sharpA, sharpB;
    std::string sharpBad;
    try {
        sharpA = rtgiMotionSharpSeries(a.lumas);
        sharpB = rtgiMotionSharpSeries(b.lumas);
    } catch (const std::exception& e) {
        sharpBad = e.what();
    }
    printArmTable(r, "A", a, sa, run.stim, capture, sharpA, sharpBad);
    printArmTable(r, "B", b, sb, run.stim, capture, sharpB, sharpBad);
    printDomainCaveat(r, a, b, capture);
    const RtgiMotionAbSummary ab = printAbTable(r, a, b, run.aaMode());
    if (sharpBad.empty()) {
        printRtgiMotionSharpTable(r, sharpA, sharpB, rtgiMotionSharpPair(sharpA, sharpB));
        res.sharpA = std::move(sharpA);
        res.sharpB = std::move(sharpB);
    }
    else {
        r.print("\n── 边宽逐帧：**本级整列不适用**（见上面两臂那两行原因），不出表 ──\n");
    }
    try {
        res.distA = rtgiMotionLumaDistribution(a.lumas);
        res.distB = rtgiMotionLumaDistribution(b.lumas);
        res.spikeA = rtgiMotionSpikeProminence(residualSeries(sa.edge));
        res.spikeB = rtgiMotionSpikeProminence(residualSeries(sb.edge));
    }
    catch (const std::exception& e) {
        r.print("  🔴 逐级汇总表的那几格算不出（%s）——这一行的比值按「—」出，不当成 0\n", e.what());
    }
    return runRtgiMotionGuards(r, a, b, run.stim, capture, run.anchor, run.burst, run.aaMode(), ab);
}

/// 参数校验：把「跑不出来」的形态在起跑前挡掉（每条拒绝都点名旋钮与处置，不共用一句「参数不合法」）。
[[nodiscard]] std::optional<std::string> validateArgs(int warm, int burst, double yawRad,
    double dollyMeter, bool yawSupplied, double edgePct, const std::string& ladderSpec,
    bool attachmentSupplied)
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
    if (!ladderSpec.empty() && attachmentSupplied)
        return "两个采集口径互斥：`--ladder` 本身就是采集面**清单**（每面各一跑），再显式给 "
               "`--attachment` 就有两种「这一跑采哪一面」的说法。逐级跑只给 `--ladder`；"
               "单面跑只给 `--attachment`。";
    // 🔴 **不**在这里预先拒绝「`--nrd` + à-trous 那一族面名」：那等于把图形状（哪条尾申报哪些
    // 附件）在工具里抄第二份，引擎改了图就静默失真。图上有没有这一面**只有引擎知道**，而它已经
    // 说得很响（`attachment 'X' is not in the compiled render graph`）；逐级模式下那一面那一跑
    // 就是 `[采集失败]` + 表里一行「**缺**」，其余面照跑。
    return std::nullopt;
}

void printMotionUsage()
{
    std::printf("用法: imgqa rtgi-motion [--config <dir>] [--config-b <dir>] [--warm N] [--burst N]\n"
                "      [--yaw <rad/frame> | --dolly <meter/frame>] [--edge-pct P] [--out <dir>]\n"
                "      [--attachment <面名|delivery>] [--nrd] [--ladder <a,b,c>]\n"
                "  --burst ≥ 2（temporalResidual 要相邻帧对）；--edge-pct ∈ (0,1]（0.90 = 梯度最高的 10%）\n"
                "  激励两档互斥：缺省 = --yaw 0.00349066（0.2°/帧，原地偏航，无视差）；给了 --dolly\n"
                "  （米/帧，沿视线推拉，**有**视差 = 有去遮挡）就用推拉档，此时 --yaw 不再被消费。\n"
                "  两档都非零 = 拒绝（同一台仪器不跑两套时序前提）；推拉档请**同时调小 --warm**\n"
                "  （位移不周期：锚点帧 × 每帧量 = 累计推进，默认 1800 帧 × 2 mm = 3.6 m 会穿墙）。\n"
                "  --attachment 缺省 = rtgi_diffuse_full（= 加这个旋钮之前的唯一形态）；delivery /\n"
                "  swapchain / 空值 = 交付面后缓冲。--nrd = 注入 rtgi.nrd_external（蕴含 restir +\n"
                "  nrd_shape），需 RGL_NRD=ON 的构建，不满足**起跑前**报错、不静默回落自研尾。\n");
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
    const std::string& attachment, bool attachmentSupplied, bool nrd,
    const std::string& ladderSpec, const std::string& outDir)
{
    if (const auto bad = validateArgs(warm, burst, yawRadPerFrame, dollyMeterPerFrame, yawSupplied,
                                   edgePct, ladderSpec, attachmentSupplied);
        bad) {
        printMotionUsage();
        std::printf("  🔴 %s\n", bad->c_str());
        return 2;
    }
    // `--nrd` 的构建前置在**起跑前**读 `build/CMakeCache.txt`（门关构建里引擎装配期会 throw，
    // 但那要白付一次进程启动 + BLAS 装配，而文案还得读者自己判是配置写坏了还是门没开）。
    // 不满足当场抛 → 台账里的 rc=3 + 直指旋钮的一句话；**不静默回落到自研尾**。
    const std::string notice = nrd ? nrdBuildNotice() : std::string{};

    RtgiMotionStimulusSpec stim;
    stim.kind = dollyMeterPerFrame != 0.0 ? RtgiMotionStimulus::Dolly : RtgiMotionStimulus::Yaw;
    stim.yawRadPerFrame = stim.kind == RtgiMotionStimulus::Dolly ? 0.0 : yawRadPerFrame;
    stim.dollyMeterPerFrame = dollyMeterPerFrame;

    RtgiMotionRun run;
    run.configDir = configDir;
    run.configBDir = configBDir;
    run.stim = stim;
    run.anchor = kBurstAnchorBase + static_cast<uint32_t>(warm);
    run.burst = static_cast<uint32_t>(burst);
    run.edgePct = edgePct;
    run.outRoot = (fs::path(outDir).is_absolute() ? fs::path(outDir)
                                                  : fs::path(projectRoot()) / outDir)
                      .string();
    run.profileBase = buildRglDir();

    std::error_code ec;
    fs::remove_all(run.outRoot, ec);  // 陈旧 burst 不清掉，读者会把上一次的图当这次的
    fs::create_directories(run.outRoot, ec);

    // 采集面清单：`--ladder` 给的就是它（每面各起一次引擎，共用上面那一份锚点/激励）；没给就是
    // 单面跑 —— 那一面就是 `--attachment`，而它的注册表默认值 = `rtgi_diffuse_full`
    // = 加这两个旋钮之前的唯一形态（缺省档逐位兼容的落点）。
    const std::string spec = ladderSpec.empty() ? attachment : ladderSpec;
    std::vector<std::string> levels = rtgiMotionLadderLevels(spec);
    if (levels.empty())
        levels.push_back(kRtgiAttachment);
    const bool ladderMode = levels.size() > 1;

    std::vector<RtgiMotionLevelResult> results;
    RtgiMotionReport r;
    if (!notice.empty())
        r.print("%s", notice.c_str());
    bool allOk = true;
    for (size_t i = 0; i < levels.size(); ++i) {
        if (ladderMode)  // 逐级模式：每面一个目录 + 一段醒目的分隔，读者不会把上一面的图当这一面
            r.print("\n\n██████ 逐级 %zu/%zu：采集面 = %s ██████\n", i + 1, levels.size(),
                levels[i].c_str());
        RtgiMotionCapture capture;
        capture.attachment = levels[i];
        capture.nrd = nrd;
        results.push_back(RtgiMotionLevelResult{});
        const std::string dir = ladderMode ? rtgiMotionLevelDir(i, levels[i]) : std::string{};
        allOk = runRtgiMotionLevel(r, run, capture, dir, results.back()) && allOk;
    }
    printRtgiMotionLadderTable(r, results);

    std::ofstream o(fs::path(run.outRoot) / "result.txt", std::ios::binary | std::ios::trunc);
    o << r.text;
    return allOk ? 0 : 1;
}

}  // namespace RGL::imgqa
