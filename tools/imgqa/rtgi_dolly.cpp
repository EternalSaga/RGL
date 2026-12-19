// imgqa rtgi-dolly —— 门洞机位 + 沿视线推拉（dolly）+ 逐档时序的**采集编排**。

/**
 * 职责边界（本 TU 只管「把一次实验跑出来」）：
 *   建配置副本 → 起一次引擎 → 按锚点计划采集（三条腿）→ 扫引擎日志。
 * 算数与出表在 `rtgi_dolly_report.cpp`（它不判），仪器守卫在 `rtgi_dolly_guards.cpp`
 * （它是唯一决定退出码的地方），可闭式断言的算子在 `rtgi_dolly_metric.cpp`。
 * 缝按**生命周期阶段**划：本 TU 吃「引擎 + RPC」，产出 `RtgiDollyArm`（帧号 + luma 字节域）；
 * 后两级只吃那个数据结构，从此不再碰设备——这正是 `just test` 之外也能测到判据的原因。
 *
 * ── RPC 时序（口径，不是实现细节）────────────────────────────────
 * 🔴 全程只有一种采集路径：`/shotburst start_frame=<绝对帧锚> count=1 attachment=<面>`。
 * 绝对帧锚是 `rtgi_trace` 样本序号（= `frameIndex * kRaysPerPixel + slot`，
 * `rgl/shaders/restir_init.comp.slang`）的**唯一自变量**，所以「同帧号 ⟺ 同采样序列」；一旦允许
 * 某行退化成相对锚或「睡一会儿再拍」，两臂的样本序列就错开，表里的 Δ 列不再是时域残差
 * （`Engine::shotBurstAt` 对此判死并抛，先例见其注释）。
 * 每行的落帧 = 我们**请求**的那个绝对帧号，由引擎闸门保证：`rgl/debug_rpc_exec_impl.cppm` 在
 * `start_frame` 已被越过时直接 400/409（实测踩通过一次：409 抛「run loop ended after 0 frames」），
 * 所以「采集成功」这件事本身就是锚点被兑现的证据，不需要另外回显。**不做**的事：先 `advanceToFrame`
 * 到锚点附近再发请求——`advanceToFrame` 以 20ms 粒度采样帧计数，过冲 1–2 帧，会把锚点余量吃掉
 * （首版就是这么 409 的）。等锚点交给引擎侧的帧首钩子，客户端只管把请求发出去，余量全由 `--dwell`
 * 承担，入口据此校验 `--dwell ≥ kRtgiDollyPostMargin`。
 * 唯一允许的退让 = 锚点**后移**（写入落帧吃掉了计划锚点时），并记进 `arm.shifted` 由 G3 点名；
 * 🔴 **绝不**压缩 dwell —— 压缩 dwell = 改「这一行有几帧历史」= 换口径，而表格长得一模一样。
 *
 * ── 锚点账本（跨进程复现的前提，逐段写明）────────────────────────
 * 动态腿：`anchor(k) = kBurstAnchorBase + warm + k·stride`（`rtgiDollySchedule`，两臂同一张表）。
 * 静态腿：接在动态腿之后，间隔 = `--ref-warm + kRtgiDollyLegSlack`（沉降是它唯一的口径）。
 * 探针腿：接在最后（`+ kRtgiDollyLegSlack` 的 slack 给 `POST /camera` 的 drain + 1 帧写入落帧）。
 * 🔴 后两条腿的起点必须**从上一腿的实际落帧往后推**，不能用 `plan.firstAnchor`：那是动态腿的起点，
 * 拿它当静态腿起点会让静态腿第一行的锚点落在已跑过的帧上 ⟹ `shotBurstAt` 当场 409。
 */
#include "imgqa.h"
#include "rtgi_dolly.h"
#include "rtgi_dolly_metric.h"
#include "rtgi_gates.h"  // 共用词汇：日志指纹名 / 采集面 → RPC 字段的映射
#include "temporal_residual.h"  // kBistroCams / BistroCam（doorframe 坐标的唯一来源）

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

namespace fs = std::filesystem;

namespace RGL::imgqa {
namespace {

// 引擎日志里的链在场指纹（真值 = 引擎侧装配日志；同一条线两种形态都数，见 scanEngineLog）。
// 引擎日志里的链在场指纹：名取自 `rtgi_gates.h`（两台 rtgi 仪器共用一份），本 TU 只留别名。
// ⚠ 本命令的 G2 判的是「这条链在图里」，所以 `kLogDiffuseFull` 用**裸附件名**（门关时那条 1×1
// fallback 行也含附件名，判死它靠的是 `kLogUpsample` 那条）——那是 `rtgi-dolly` 自己的口径。
// `rtgi-motion` 的 G2 已改成按采集面查「槽行形态」（`<附件名> (`），两处刻意不同源，理由各写在
// 自己的守卫头注里；把它们合并 = 拿一台仪器的口径改另一台的判据。
constexpr const char* kLogUpsample = kRtgiLogUpsample;
constexpr const char* kLogDiffuseFull = kRtgiAttachment;

/// 一条腿结束到下一条腿开始之间的锚点余量（帧）：写完新位姿后 `POST /camera` 要 drain，
/// 写入本身要落一帧，`/shotburst` 请求也要在锚点之前被 drain 到（口径见文件头）。
constexpr uint32_t kLegSlack = 40;

/// 探针「沉降后」那一帧给多少历史：取 `--ref-warm`，为 0 时兜底到本常量。
/// 判据 = 沉降端要能代表「该位姿已收敛」，否则 G6 比的是两个瞬态，标定作废。
constexpr uint32_t kProbeSettleFloor = 64;

/// 起始机位的视线深度（|target − position|）：`--step` 换算成「屏幕上大约移动多少像素」用。
double camDepth(const BistroCam& c)
{
    double acc = 0.0;
    for (int i = 0; i < 3; ++i)
        acc += (c.target[i] - c.position[i]) * (c.target[i] - c.position[i]);
    return std::sqrt(acc);
}

/// 扫**最后一次**引擎运行的日志（`build/rgl/imgqa_run.log` 每次启动覆盖 ⟹ 必须在两臂之间读）。
/// 读不到 = 抛：守卫的「0 行」不能建立在没测上（先例 = `rtgi_motion.cpp::scanEngineLog`）。
RtgiDollyLogScan scanEngineLog()
{
    std::ifstream in(fs::path(buildRglDir()) / "imgqa_run.log", std::ios::binary);
    if (!in)
        throw std::runtime_error(
            "rtgi-dolly：读不到 build/rgl/imgqa_run.log——VVL/error 与「链在场」守卫不能建立在没测上");
    const std::string body{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    RtgiDollyLogScan s;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.find("[error]") != std::string::npos)
            ++s.errorLines;
        // VVL 的两种形态都数（标记来源 = `rgl/utils.cppm` vulkanDebugCallback 把日志源文件名写成
        // `Vulkan-Validation`；同一条线两种都命中只记一次）。口径逐字同 rtgi-motion。
        if (line.find("Vulkan-Validation") != std::string::npos
            || line.find("VALIDATION") != std::string::npos)
            ++s.vvlLines;
        if (line.find(kLogUpsample) != std::string::npos)
            s.realtime = true;
        if (line.find(kLogDiffuseFull) != std::string::npos)
            s.diffuseFull = true;
    }
    return s;
}

/// 采集面 → `/shotburst` 的 `attachment` 字段（映射本体在 `rtgi_gates.h` 的
/// `rtgiRpcAttachment`，两台 rtgi 仪器共用一份；本函数只负责从 plan 里取那一枚）。
/// 🔴 引擎语义：**空串 = 后缓冲**（`postShotBurst` 只在非空时写这个字段），而图里没有叫
/// `swapchain` 的附件——`swapchain` 只是本命令对外的名字，直接发会 404
/// （实测原文：「attachment 'swapchain' is in the graph but its RT was never created」）。
std::string rpcAttachment(const RtgiDollyPlan& plan)
{
    return rtgiRpcAttachment(plan.attachment);
}

/**
 * 采一行：写位姿（取引擎回显）→ 发绝对帧锚请求 → 读成字节域 luma。
 *
 * `anchor` 按引用传 = 运行期唯一允许的退让入口：写入落帧可能已经吃掉计划锚点，那时**后移锚点**
 * 并让调用侧数着（G3 打印），而**不**压缩 dwell（理由见文件头）。
 * `prevAnchor == 0` 表示这是整臂第一行，「上一行」不存在 ⟹ gap 记 0（表里出 `-`），
 * 免得把 `anchor − 0` 这个没有对应物理量的数当成帧距喂给 G3 的下界。
 */
RtgiDollyShot captureRow(Engine& eng, const std::string& dir, const std::string& prefix,
    const std::string& attachment, const RtgiDollyPose& pose, uint32_t& anchor, uint32_t dwell,
    int slot, int poseIdx, RtgiDollyLeg leg, double dist, uint32_t prevAnchor)
{
    // 1) 写位姿并取回显。守卫 G1 吃回显、不吃传进来的 dist——那正是「用被测量证明被测量」。
    const EngineCamPos echo
        = eng.setCameraEcho(Engine::Camera{ pose.position, pose.target, pose.fov });
    const uint32_t fWritten = eng.frameCount();
    // 2) 锚点必须还在前面且留出 dwell：写入落帧 ≤ fWritten ⟹ `anchor ≥ fWritten + dwell` 才
    //    谈得上「跳完至少 dwell 帧」；同时不得早于「上一行 + dwell」，否则帧距口径不成立。
    const uint32_t minByWrite = fWritten + dwell;
    const uint32_t minByPrev = prevAnchor != 0 ? prevAnchor + dwell : 0;
    if (const uint32_t floorAnchor = std::max(minByWrite, minByPrev); anchor < floorAnchor)
        anchor = floorAnchor;
    // 3) 绝对帧锚采一张（三道闸门全在 `Engine::shotBurstAt` 内，不绕过）。
    const auto files = eng.shotBurstAt(dir, 1, anchor, prefix, attachment);
    if (files.size() != 1)
        throw std::runtime_error("rtgi-dolly：/shotburst 第 " + std::to_string(slot)
            + " 行没交回文件（期望 1 张）");
    RtgiDollyShot s;
    s.slot = slot;
    s.pose = poseIdx;
    s.leg = leg;
    s.dist = dist;
    s.anchor = anchor;
    s.dwell = anchor - fWritten;
    s.gap = prevAnchor != 0 ? anchor - prevAnchor : 0;
    s.echoedPos = echo.position;
    s.file = files[0];
    s.luma = byteLuma(readPngBgr(s.file));
    return s;
}

/// 动态腿：逐档写机位 + 逐档绝对帧锚采一张（进场 + 出场拼成一条序列）。
/// 锚点取自 `rtgiDollySchedule`（**不**从上一行的落帧推）：这样只要有一行需要后移，
/// 它就是「计划表与实况的差异」，G3 能点名到行；从落帧推会把差异摊平进表里看不出来。
void collectDynLeg(Engine& eng, const std::string& dir, const BistroCam& base,
    const RtgiDollyPlan& plan, const std::vector<int>& ladder, RtgiDollyArm& arm)
{
    const RtgiDollyTiming t
        = rtgiDollySchedule(plan.firstAnchor, ladder, plan.dwell, plan.stride);
    uint32_t prev = 0;
    for (size_t k = 0; k < t.pose.size(); ++k) {
        const int i = t.pose[k];
        const uint32_t planned = t.anchor[k];
        uint32_t anchor = planned;
        const double dist = rtgiDollyDistance(i, plan.step);
        const bool out = plan.roundtrip && k > static_cast<size_t>(plan.hops);
        // 前缀带行号：每次 shotBurstAt 都从 000 起编号，同前缀会**覆盖上一行**的 PNG
        // （视觉归因要逐档看图，不能只剩最后一张）。
        const std::string prefix = (out ? "dyo" : "dyi") + std::to_string(k);
        arm.dyn.push_back(captureRow(eng, dir, prefix, rpcAttachment(plan),
            rtgiDollyPose(base, dist), anchor, plan.dwell, static_cast<int>(k), i,
            out ? RtgiDollyLeg::Out : RtgiDollyLeg::In, dist, prev));
        if (anchor != planned)
            ++arm.shifted;  // 计划锚点被抬过 ⟹ G3 报「本臂 N 行后移」并点名后移到第几帧
        prev = arm.dyn.back().anchor;
    }
}

/**
 * 静态参考腿：每个**去重后的档位**沉降 `--ref-warm` 帧再采一张（口径 (a) 的参考、G6 的静态端）。
 * `refWarm = 0` = 整条腿不跑；届时 Δ 列与 G6 都出「未采」而不是数。
 * 🔴 起点从动态腿**最后一行的实际落帧**往后推（不是 `plan.firstAnchor`，见文件头锚点账本）。
 */
void collectRefLeg(Engine& eng, const std::string& dir, const BistroCam& base,
    const RtgiDollyPlan& plan, const std::vector<int>& poses, RtgiDollyArm& arm)
{
    if (plan.refWarm == 0 || poses.empty())
        return;
    const uint32_t last = arm.dyn.empty() ? plan.firstAnchor : arm.dyn.back().anchor;
    uint32_t anchor = last + plan.refWarm + kLegSlack;
    for (size_t j = 0; j < poses.size(); ++j) {
        const int i = poses[j];
        const double dist = rtgiDollyDistance(i, plan.step);
        const std::string prefix = "rf" + std::to_string(j);  // 同前缀会覆盖上一档，理由同动态腿
        arm.ref.push_back(captureRow(eng, dir, prefix, rpcAttachment(plan),
            rtgiDollyPose(base, dist), anchor, std::max(plan.refWarm, kRtgiDollyPostMargin),
            static_cast<int>(arm.dyn.size() + j), i, RtgiDollyLeg::Static, dist,
            arm.ref.empty() ? last : arm.ref.back().anchor));
        anchor = arm.ref.back().anchor + plan.refWarm + kLegSlack;
    }
}

/// 探针腿：一次 `--probe` 大跳之后的**首帧** + 同位姿沉降帧（G6 的「历史死了」那一端）。
/// 位移**带符号**（默认负 = 拉远）：门洞机位向前跳会穿进几何里（首跑实测那一帧全屏 0.00 =
/// 纯黑 ⟹ 探针端退化成「没画面」而不是「没历史」，标定作废）。
void collectProbe(Engine& eng, const std::string& dir, const BistroCam& base,
    const RtgiDollyPlan& plan, RtgiDollyArm& arm)
{
    const auto& last = !arm.ref.empty() ? arm.ref.back()
                                        : (!arm.dyn.empty() ? arm.dyn.back() : arm.probe.back());
    const uint32_t settled
        = std::max(plan.refWarm != 0 ? plan.refWarm : kProbeSettleFloor, kRtgiDollyPostMargin);
    const int first = static_cast<int>(arm.dyn.size() + arm.ref.size());
    // 🔴 大跳首帧的锚点 = **写完机位后的 `--dwell` 帧**（传 0，由 `captureRow` 抬到
    // `fWritten + dwell`），不是「上一腿落帧 + kLegSlack」：后者实测让这一行带 35 帧历史，
    // 大跳端早被 TAA 洗成沉降态（spN 3.02 vs 沉降 3.02），G6 的两点标定直接失效。
    // 这也是客户端 RPC 能拿到的最短历史深度（请求送达本身要 2–3 帧，见 `--dwell` 的下界）。
    uint32_t anchor = 0;
    arm.probe.push_back(captureRow(eng, dir, "pb0", rpcAttachment(plan),
        rtgiDollyPose(base, plan.probeDist), anchor, plan.dwell, first, -1,
        RtgiDollyLeg::ProbeHop, plan.probeDist, last.anchor));
    anchor = arm.probe.back().anchor + settled + kLegSlack;
    arm.probe.push_back(captureRow(eng, dir, "pb1", rpcAttachment(plan),
        rtgiDollyPose(base, plan.probeDist), anchor, settled, first + 1, -1,
        RtgiDollyLeg::ProbeSettled, plan.probeDist, arm.probe.back().anchor));
}

/// 跑一臂：交付配置副本 → 起一次引擎 → 三条腿 → 扫日志。
/// `Engine` 析构（/quit 干净退出、日志落盘）在函数体内完成，日志扫描必须在它之后。
RtgiDollyArm collectArm(const RtgiDollyPlan& plan, const BistroCam& base,
    const std::string& configDir, const std::string& profileDir, const std::string& burstDir)
{
    ProfileOpts o;
    o.deliveryConfigDir = configDir;   // 红线：判据不跑在合成绿上（ProfileOpts 该字段注释）
    o.overrideRtgiEnabled = true;      // 第 11 枚例外门：这次跑的就是实时 GI
    o.overrideRtgiRealtime = true;     // 第 12 枚：采的是实时链尾，不是探针 bake
    // 起点机位写进 camera.lua（从第 1 帧生效，避开「RPC 落帧之前那几帧已经进了历史」那条实测
    // 污染）；frame_yaw 不注入 ⟹ 全程只有平移，G1 才分得开谁在动。
    o.hasCamera = true;
    o.cameraPosition = base.position;
    o.cameraTarget = base.target;
    o.cameraFov = base.fov;
    makeProfile(profileDir, o);

    std::error_code ec;
    fs::create_directories(burstDir, ec);

    RtgiDollyArm arm;
    {
        Engine eng(profileDir);  // 端口 8788；构造内的 pgrep 单实例守卫 = 「起跑前守残留」
        // 🔴 **先 RPC 写一次基线机位，再热身**。理由（首跑真机实测抓出来的）：交付 camera.lua
        // 自己写着「`target` 仅 trackball 消费（fps 模式朝向走 yaw/pitch 状态，写 target 无效）」
        // ⟹ `ProfileOpts::hasCamera` 那份写入只钉住了**位置**，朝向仍是出厂默认 ⟹ 整个热身阶段
        // 相机在朝天上看，GI 时域链攒的全是错的历史；第一行锚点虽然 RPC 改对了位姿，但 dwell
        // 只有 8 帧，洗不掉那几百帧（首跑读数 = 全屏 253.98 / spN 0.02 = 整幅削顶，就是这个）。
        // 与 `captureStepRun` 同一条做法：makeProfile 写 camera.lua + 起跑后立刻 setCamera。
        (void)eng.setCameraEcho(Engine::Camera{ base.position, base.target, base.fov });
        // 热身 = 在**起始机位**上跑到动态腿第一行的锚点之前（GI 时域链要长够历史，否则第 0 档
        // 参考本身还在瞬态里）。按帧数等，不按墙钟 → skill rgl-verify 的测量纪律。
        // 目标留 `dwell + 8` 帧在锚点之前：`POST /camera` 本身（发请求 → 引擎 drain → 写入
        // 落帧 → 读回帧计数）实测吃掉 2–3 帧，而 `advanceToFrame` 的 20ms 轮询还会过冲 1–2 帧。
        // 只留 `dwell + 1` 时实测第一行锚点被抬 +3 帧（G3 红）；留足这一枚余量后锚点才落在
        // 计划表上。
        // 🔴 `firstAnchor` **已经含** `--warm`（= kBurstAnchorBase + warm），这里不能再加一遍：
        // 首跑就是把 warm 加了两次，引擎跑到 1018 帧才起跑，而计划锚点是 768 ⟹ 整条锚点链
        // 被后移 258 帧、G3 全红。
        const uint32_t lead = plan.dwell + kRtgiDollyPostMargin;
        const uint32_t warmTo = plan.firstAnchor > lead ? plan.firstAnchor - lead : 0;
        if (eng.frameCount() < warmTo)
            eng.advanceToFrame(warmTo);
        arm.posePre = eng.cameraPoseDegrees();
        const std::vector<int> ladder = rtgiDollyLadder(plan.hops, plan.roundtrip);
        collectDynLeg(eng, burstDir, base, plan, ladder, arm);
        arm.posePost = eng.cameraPoseDegrees();
        std::vector<int> uniq;  // 往返腿每档采两次，静态参考只需要一张
        for (const int i : ladder)
            if (std::find(uniq.begin(), uniq.end(), i) == uniq.end())
                uniq.push_back(i);
        std::sort(uniq.begin(), uniq.end());
        collectRefLeg(eng, burstDir, base, plan, uniq, arm);
        collectProbe(eng, burstDir, base, plan, arm);
    }  // Engine 析构 = /quit + 等退出；日志随进程收尾落盘
    arm.log = scanEngineLog();
    return arm;
}

}  // namespace

namespace {

/// 参数合法性与 `--dwell` 下界的唯一出口（从 `cmdRtgiDolly` 拆出：后者认知复杂度 23 > 15）。
/// 每条拒绝都点名**旋钮与处置**，不共用一句「参数不合法」。
bool rtgiDollyArgsValid(double step, int stride, int frames, int warm, int dwell, int refWarm,
    double probe, double edgePct)
{
    if (!(step > 0.0) || stride < 1 || frames < 1 || warm < 0 || dwell < 1 || refWarm < 0
        || !(std::abs(probe) > 0.0) || !(edgePct > 0.0 && edgePct <= 1.0)) {
        std::fprintf(stderr,
            "参数不合法: --step > 0、--stride ≥ 1、--frames ≥ 1、--warm ≥ 0、--dwell ≥ 1、"
            "--ref-warm ≥ 0、--probe ≠ 0（带符号）、--edge-pct ∈ (0,1]（给了 step=%g stride=%d "
            "frames=%d warm=%d dwell=%d ref-warm=%d probe=%g edge-pct=%g）\n",
            step, stride, frames, warm, dwell, refWarm, probe, edgePct);
        return false;
    }
    // dwell 承担「把 /shotburst 请求赶在锚点之前送达」的全部余量（客户端不 advanceToFrame，
    // 等锚在引擎侧做）⟹ 它有自己的下限，理由见 `kRtgiDollyPostMargin` 的注释。
    if (dwell < static_cast<int>(kRtgiDollyPostMargin)) {
        std::fprintf(stderr,
            "--dwell(%d) 必须 ≥ %u：写完机位后请求要赶在锚点之前被引擎 drain 到，而本机 headless "
            "≈62 fps 下「读帧计数 + POST + 引擎 drain」实测要 2–3 帧；8 帧是留了一倍余量的下界。"
            "想量更短的历史深度请降 --step 而不是 --dwell（更短的 dwell 只会变成 409）\n",
            dwell, kRtgiDollyPostMargin);
        return false;
    }
    if (stride < dwell + 2) {
        std::fprintf(stderr,
            "--stride(%d) 必须 ≥ --dwell(%d) + 2：锚点间隔小于「写入落帧 + 请求送达」时锚点必然"
            "被吃掉，届时只能逐行后移锚点 = 帧号跨进程不复现（G3 会红，别指望它绿）\n",
            stride, dwell);
        return false;
    }
    // 静态参考的沉降帧数也要能兑现它自己那句口径（「历史活着且已收敛」）：下限同 dwell。
    if (refWarm != 0 && refWarm < static_cast<int>(kRtgiDollyPostMargin)) {
        std::fprintf(stderr,
            "--ref-warm(%d) 要么 0（不采静态参考），要么 ≥ %u：沉降帧数就是静态腿的 dwell，"
            "小于请求送达余量时锚点会被吃掉（口径见文件头）\n",
            refWarm, kRtgiDollyPostMargin);
        return false;
    }
    return true;
}

/// 机位名 → 仓库资产里的那一枚（找不到 = nullptr，由调用侧打印可选名单）。
const BistroCam* findBistroCam(const std::string& name)
{
    for (const BistroCam& c : kBistroCams)
        if (name == c.name)
            return &c;
    return nullptr;
}

/**
 * 起点机位的唯一解析出口（从 `cmdRtgiDolly` 拆出：加 `--camera-pose` 后认知复杂度 17 > 15）。
 *
 * 两条来源：`--camera-pose` 规格串（别的场景的机位，调用方从它的单一真相源生成）优先；
 * 否则查仓库机位表。返回的 `BistroCam::name` 指向静态存储（机位表的字面量 / 本函数的
 * `"cli-pose"` 字面量）⟹ 拷贝返回值不会悬空。
 * @param error 失败时写入给用户的完整一句（调用侧只打印，不再拼文案）
 * @return 机位；nullopt = 失败（error 已填）
 */
std::optional<BistroCam> resolveDollyBaseCamera(const std::string& cameraName,
    const std::string& cameraPose, std::string& error)
{
    if (!cameraPose.empty()) {
        const std::optional<RtgiDollyPose> p = rtgiDollyPoseFromSpec(cameraPose);
        if (!p) {
            error = "机位规格不认识: " + cameraPose
                + "（期望 \"px,py,pz;tx,ty,tz;fov\"，七个数全为有限值、fov > 0、position ≠ target）";
            return std::nullopt;
        }
        if (findBistroCam(cameraName) != nullptr)
            std::fprintf(stderr,
                "同时给了 --camera %s 与 --camera-pose ⟹ 用规格串（%s）；机位表那一枚忽略\n",
                cameraName.c_str(), cameraPose.c_str());
        return BistroCam{ "cli-pose", p->position, p->target, p->fov };
    }
    const BistroCam* named = findBistroCam(cameraName);
    if (named == nullptr) {
        error = "机位不存在: " + cameraName + "（可选 " + bistroCamNames()
            + "；或用 --camera-pose 直接给坐标）";
        return std::nullopt;
    }
    return *named;
}

}  // namespace

int cmdRtgiDolly(const std::string& configDir, const std::string& configBDir,
    const std::string& cameraName, const std::string& cameraPose, double step, int stride,
    int frames, int warm, int dwell, int refWarm, double probe, double edgePct,
    const std::string& attachment, bool noRoundtrip, const std::string& outDir)
{
    // 机位来源：给了 `--camera-pose` 就用它（规格串 "px,py,pz;tx,ty,tz;fov"，由调用方从场景
    // 自己的单一真相源生成），否则查仓库机位表。解析与两条来源的取舍在 resolveDollyBaseCamera。
    std::string camError;
    const std::optional<BistroCam> baseOpt
        = resolveDollyBaseCamera(cameraName, cameraPose, camError);
    if (!baseOpt) {
        std::fprintf(stderr, "%s\n", camError.c_str());
        return 2;
    }
    const BistroCam* const base = &*baseOpt;
    if (!rtgiDollyArgsValid(step, stride, frames, warm, dwell, refWarm, probe, edgePct))
        return 2;

    RtgiDollyPlan plan;
    plan.warm = static_cast<uint32_t>(warm);
    // 第一行的绝对帧锚 = base + warm（`RtgiDollyPlan::firstAnchor` 的口径就是「第一行」，
    // 所有下游（schedule / G3 / 打印）都只吃这一枚，不在各处各自 +warm）。
    plan.firstAnchor = kBurstAnchorBase + plan.warm;
    plan.dwell = static_cast<uint32_t>(dwell);
    plan.stride = static_cast<uint32_t>(stride);
    plan.refWarm = static_cast<uint32_t>(refWarm);
    plan.hops = static_cast<int>(frames);
    plan.step = step;
    plan.probeDist = probe;
    plan.roundtrip = !noRoundtrip;
    plan.edgePct = edgePct;
    plan.attachment = attachment.empty() ? "swapchain" : attachment;

    fs::path out(outDir);
    if (out.is_relative())
        out = fs::absolute(fs::path(buildRglDir()) / outDir);
    std::error_code ec;
    fs::create_directories(out, ec);

    // 报告走 stdout（管道友好），同时留一份 result.txt：台账与主 agent 复核要看落盘物。
    RtgiDollyReport r;
    r.print("imgqa rtgi-dolly —— 门洞机位沿视线推拉 + 逐帧全屏亮度变化（**只出数不设画质阈值**）\n");
    r.print("  口径与全部已知局限见源码头注释 + `imgqa -h rtgi-dolly`；退出码只反映下面的仪器守卫。\n");
    const double depth = camDepth(*base);
    r.print("  机位 %s = pos(%.3f,%.3f,%.3f) target(%.3f,%.3f,%.3f) fov %.1f°｜视线深度 %.3f\n",
        base->name, base->position[0], base->position[1], base->position[2], base->target[0],
        base->target[1], base->target[2], base->fov, depth);
    r.print("  锚点 base=%u warm=%u 第一行=%u｜动态档 %d（往返）｜--step %s｜--stride %u｜"
            "--dwell %u｜--ref-warm %u｜--probe %s｜--edge-pct %.2f｜采集面 %s｜臂 %s\n",
        kBurstAnchorBase, plan.warm, plan.firstAnchor, plan.hops,
        rtgiDollyNum(plan.step, 4).c_str(), plan.stride, plan.dwell, plan.refWarm,
        (rtgiDollyNum(plan.probeDist, 4) + (plan.probeDist < 0.0 ? "（负 = 拉远）" : "（正 = 推进）"))
            .c_str(),
        plan.edgePct,
        (plan.attachment == "swapchain" ? "交付面后缓冲（tonemap 后）" : plan.attachment.c_str()),
        "默认（自研 EMA 尾）");
    r.print("  每跳 |位移| = %g 世界单位 ≈ %s px@720p（按目标深度换算，只作量级说明）；"
            "探针 = %g ≈ %s px\n",
        plan.step, rtgiDollyNum(rtgiHopPixels(plan.step, depth, 720.0, base->fov), 1).c_str(),
        plan.probeDist,
        rtgiDollyNum(rtgiHopPixels(plan.probeDist, depth, 720.0, base->fov), 1).c_str());
    r.print("  每行的 frame 列 = **请求的绝对帧号**，由引擎闸门自证（做不到就 400/409 抛，见文件头）；"
            "dwell / gap 两列由实况帧计数算出，G3 校验它们与计划一致。\n");

    const std::string baseDir = buildRglDir();
    // 两臂跑**同一份计划**（plan 只有一份）是跨臂对比的前提；A/A = 同一份交付配置的第二次进程。
    const bool aaMode = configBDir.empty() || configBDir == configDir;
    const std::string cfgB = aaMode ? configDir : configBDir;
    r.print("  模式：%s（A = %s｜B = %s）\n",
        aaMode ? "**A/A 仪器自检**：两臂是同一份配置的两次进程 ⟹ G7 有硬判据"
               : "A/B 对比：G7 不评（两臂本来就该不同）",
        configDir.c_str(), cfgB.c_str());

    RtgiDollyArm a;
    RtgiDollyArm b;
    try {
        r.print("\n  采集臂 A …\n");
        a = collectArm(plan, *base, configDir, baseDir + "/imgqa_rtgi_dolly_a",
            (out / "arm_a").string());
        r.print("  采集臂 B %s…\n", aaMode ? "（A/A：同一份配置的第二跑）" : "");
        b = collectArm(plan, *base, cfgB, baseDir + "/imgqa_rtgi_dolly_b", (out / "arm_b").string());
    }
    catch (const std::exception& e) {
        r.print("\n[采集失败] %s\n", e.what());
        std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
        o << r.text;
        return 1;
    }

    // 派生读数 → 表（report TU）→ 仪器守卫（guards TU，唯一决定退出码的地方）。
    const RtgiDollyStats sa = computeRtgiDollyStats(a, plan);
    const RtgiDollyStats sb = computeRtgiDollyStats(b, plan);
    printRtgiDollyArm(r, "A", a, sa, plan);
    printRtgiDollyArm(r, "B", b, sb, plan);
    const bool ok = runRtgiDollyGuards(r, a, b, sa, sb, plan, aaMode);
    std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
    o << r.text;
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
