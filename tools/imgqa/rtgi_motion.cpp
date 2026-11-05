// rtgi_motion.cpp —— `imgqa rtgi-motion`：**运动态 RTGI 量具**（只出数 + 仪器守卫；🔴 无画质阈值、无 GT）
//
// ## 为什么必须有这条（一句话）
// 实时 RTGI 链（`rtgi.realtime`）出厂默认关，静态画面对 GT 约 2.0 LSB；下一问是「**相机运动**下的
// 去遮挡噪声 / 时域滞后」。`temporal-motion` 读的是 TAA 的 `taa_out`（交付图离理想 720p 多远），
// **不读 GI**；`/camera` 跳切激励又撞债-182。本量具因此：激励 = `camera.lua frame_yaw`（帧号纯函数，
// **零 RPC 写相机**），观测量 = GI 链尾附件 `rtgi_diffuse_full` 的连拍（具名附件连拍与
// temporal-motion 的 taa_out alpha 掩膜同一条引擎路径）。未来 history-fix 变体（探针先验注入等）
// 用 `--config-b` 做 A/B。
//
// ## 出什么数（全部在 8-bit PNG 字节域；口径本体 → `rtgi_motion_metric.h` 头注）
//   逐帧（k = 0..burst−1）：meanLuma / spatialNoise（水平+垂直相邻像素 |Δluma| 合并均值）/
//     temporalResidual（相邻帧 |Δluma| 均值；k=0 无定义 → 打印「—」），**整帧与边缘带各一份**；
//   A/B（同一帧号）：d = |A_k − B_k| 的均值 / p99 / `d > 1 LSB` 占比；changed = `d > 1` 像素集上
//     的 spatialNoiseA/B、temporalResidualA/B、meanLumaA/B（谁更平滑/更稳）；亮度比 meanLumaB/meanLumaA。
//   A/A（`--config-b` 缺省）：changed 必须落在地板内（实测 0–1 px；见 G5）——那是**仪器自检**，不是画质结论。
//   🔴 没有任何画质阈值：读数一律 report-only。本命令非零退出的唯一途径 = 仪器守卫红。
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
//     ——「最终画面噪不噪」归 temporal-* 族量具。
//
// ## 采集（绝对帧锚；债-89 纪律，范式抄 `temporal_flicker.cpp`）
//   anchor = kBurstAnchorBase + warm；`advanceToFrame(anchor − kAnchorLead)` → `shotBurstAt(anchor)`。
//   三闸门（发请求前预检 / 引擎 409 / 应答回显）全在 `Engine::shotBurstAt` 内，**不绕过**
//   （不用相对锚的 `shotBurst`）。两臂**串行**、同一个端口 8788；起跑前的残留进程守卫由 `Engine`
//   构造函数的 `pgrep -x rgl` 单实例纪律兑现。两臂锚点**必须相同**：抖动相位 = Halton(绝对帧号)、
//   frame_yaw 机位 = 帧号纯函数，同锚才谈得上逐像素 A/B。
//
// ## 仪器守卫（任何一条红 = 非零退出 + 点名；它们判「数能不能信」，不判画质）
//   G1 激励在场：每臂 burst 前后各读一次 `cameraPoseDegrees()`，Δyaw/Δframe ≈ `--yaw`（换算成度；
//     容差 5% + 0.01°）。相机没动 = `frame_yaw` 键没生效（lua 侧拼错键是**静默**的）= 整张表作废。
//     yaw/frame 计数是分开的两次 RPC，各有 ±1 帧不确定度——两侧用**同一种读序**（先 yaw 后 frame）
//     让差值里的偏移相消（同 `temporal_flicker.cpp` 的 yawFrame 自证思路）。
//   G2 实时链在场：引擎日志必须有 `rtgi: realtime upsample` 与 `rtgi_diffuse_full` 行。附件不在图里
//     连拍自己会 404，本守卫多抓的是另一种形态：链在图里但实时门没开（门关的 fallback 行同样含
//     `rtgi_diffuse_full` 字样，而 `rtgi: realtime upsample` 只在实时门开时才有）⟹ 没有它 = 采的是
//     探针 GI 或图里没这条链。
//   G3 两臂姿态对齐：burst 中点 yaw 两臂差 < 0.01°（各臂 yawPre + 实测每帧角外推到中点帧）。
//     A/A 必然满足；A/B 不同配置也必须满足，否则 A/B 无意义（B 臂动了 camera.lua = 这条点名）。
//     ⚠ 敏感处：yaw 与帧计数的读对若跨帧边界，中点 yaw 外推带 1 帧 × rate 的偏移——红了先看
//     两臂 Δframe 是否相等，别直接下「机位不同」的结论。
//   G4 VVL/错误：两臂引擎日志 `[error]` 行数 = 0、VVL 行数 = 0。VVL 行的标记 = `Vulkan-Validation`
//     （`rgl/utils.cppm` vulkanDebugCallback 把日志源文件名写成它）；同时数全大写 `VALIDATION`，
//     两种形态都在，日志格式漂了会从这里而不是从绿守卫里露出来。读不到日志 = 抛——「0 行」的
//     判据不能建立在没测上（先例 = `blend_lit.cpp::countErrorLines`）。
//   G5 A/A 确定性：A/A 模式下两臂 PNG 逐字节比对，允许落在**噪声地板**内
//     （≤ 8 px / 每帧 meanD ≤ 0.01 LSB；实测同配置两跑 16 帧里出现过 1 个饱和 firefly、15 LSB，
//     两次 A/A 一次 0 一次 1 ⟹ 引擎有极稀有的单像素非确定性，把它当「仪器坏」会让守卫随机红）。
//     超过地板 ⟹ 报真实原因不掩盖：锚点一致性由 shotBurstAt 的回显闸门兑现（走到这里必然相同），
//     故接着看 G3——姿态没对齐 = 启动路径/键问题；姿态对齐而图大面积不同 = 引擎非确定性/接线坏。
//     🔴 处置永远是修仪器，**不是改判据**；地板是**仪器噪声**，不是画质阈值。
//   G6 画面非退化：每臂 max meanLuma > 0 且 max spatialNoise > 0。全黑/全平在表里画成一片
//     `0.0000`，看起来像「噪声为零」的结论 = 假绿的图像形态。真机首跑（G1 修好后）就是它抓的：
//     `frame_yaw` 是帧号纯函数而本量具零 RPC 写相机 ⟹ 到锚点帧已累计转 115°，机位背对场景、
//     GI 附件无表面覆盖。失败行直接给「整圈锚点」的 `--warm` 建议（机制 → `rtgiWholeTurnFrame`），
//     默认 warm 就取整圈值 1288（锚点 1800 = 0.2°/帧 的一整圈）——默认命令必须测到东西。

#include "imgqa.h"
#include "rtgi_motion_metric.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

/// 采集的 GI 链尾附件名（引擎侧唯一出处 = `rgl/render_graph.cppm::kRtgiDiffuseFullName`；
/// imgqa 不链 rgl，同值重抄，先例 = `kTaaFeedbackLabel`）。
constexpr const char* kRtgiAttachment = "rtgi_diffuse_full";
/// 实时链在场性的日志指纹（引擎侧出处 = `rgl/rtgi_realtime_impl.cppm` 的 upsample 行与
/// `rgl/render_graph_rtslot.cppm` 的槽行）。
constexpr const char* kLogUpsample = "rtgi: realtime upsample";
constexpr const char* kLogDiffuseFull = "rtgi_diffuse_full";

constexpr double kRad2Deg = 57.29577951308232087680;

/// A/A 自检的**噪声地板**（仪器噪声，不是画质阈值）。实测（16 帧、1280×720、两臂同配置）：
/// 两次 A/A 一次逐位相同、一次只有 **1 个像素**差（饱和 firefly，15 LSB）⟹ 引擎有极稀有的
/// 单像素非确定性。8 px 是实测上界的 8 倍余量，同时比任何真实 A/B（正控 380 万 px）低 6 个
/// 数量级——超过它只可能是锚点/接线坏了，不是随机。`meanD` 同理（1 px 15 LSB 摊到 92 万像素
/// 是 1.6e-5，0.01 的全帧均值门槛能抓住任何整幅 1 LSB 漂移）。
constexpr int64_t kAaNoiseFloorPixels = 8;
constexpr double kAaNoiseFloorMeanD = 0.01;

/// 报告 = 同时进 stdout 与 result.txt 的**同一份**文本（两份各写一遍迟早漂成两个结论）。
struct Report {
    std::string text;
    void print(const char* fmt, ...)
    {
        char buf[2048];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        text += buf;
        std::fputs(buf, stdout);
    }
};

/// 读数格式化：NaN = 「—」（空带 / 首帧无前帧 / changed 空集三种「无定义」共用一个记号，
/// 具体原因在表头与守卫里点名，不在数字上打哑谜）。
std::string d4(double v)
{
    if (std::isnan(v))
        return "—";
    char b[32];
    std::snprintf(b, sizeof b, "%.4f", v);
    return b;
}
std::string d6(double v)
{
    if (std::isnan(v))
        return "—";
    char b[40];
    std::snprintf(b, sizeof b, "%.6f", v);
    return b;
}

/// 把角度差折回 (−180, 180]：yaw 是累加角，跨 0°/360° 边界时直减会跳 360（先例 =
/// `temporal_smear.cpp` 的配对折角）。
double foldDeg(double d)
{
    double x = std::fmod(d, 360.0);
    if (x > 180.0)
        x -= 360.0;
    if (x < -180.0)
        x += 360.0;
    return x;
}

/// 一臂引擎日志的扫描结果（G2/G4 的原料）。
struct LogScan {
    int errorLines = 0;
    int vvlLines = 0;
    bool upsample = false;
    bool diffuseFull = false;
};

/// 扫**最后一次**引擎运行的日志（`build/rgl/imgqa_run.log` 每次启动覆盖 ⟹ 必须在两臂之间读）。
/// 读不到 = 抛：守卫的「0 行」不能建立在读不到上（先例 = `blend_lit.cpp::countErrorLines`）。
LogScan scanEngineLog()
{
    std::ifstream in(fs::path(buildRglDir()) / "imgqa_run.log", std::ios::binary);
    if (!in)
        throw std::runtime_error(
            "rtgi-motion：读不到 build/rgl/imgqa_run.log——VVL/error 守卫不能建立在没测上");
    const std::string body{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    LogScan s;
    std::istringstream lines(body);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.find("[error]") != std::string::npos)
            ++s.errorLines;
        // VVL 行的两种可能形态都数（口径理由 → 文件头 G4）。同一条线两种都命中只记一次。
        if (line.find("Vulkan-Validation") != std::string::npos
            || line.find("VALIDATION") != std::string::npos)
            ++s.vvlLines;
        if (line.find(kLogUpsample) != std::string::npos)
            s.upsample = true;
        if (line.find(kLogDiffuseFull) != std::string::npos)
            s.diffuseFull = true;
    }
    return s;
}

/// 一臂的采集产物（帧 luma 序列 + 姿态回显 + 日志扫描）。
struct ArmRun {
    std::vector<cv::Mat> lumas;      ///< 字节域 Rec.709 luma（byteLuma 产出）
    std::vector<std::string> files;  ///< 引擎回显的 PNG 绝对路径（顺序 = 帧序）
    double yawPre = 0.0, yawPost = 0.0;
    uint32_t framePre = 0, framePost = 0;
    LogScan log;
    /// 实测每帧角（度/帧，折角后）；Δframe = 0 时为 NaN（G1 当场红）。
    [[nodiscard]] double rateDegPerFrame() const
    {
        const long df = static_cast<long>(framePost) - static_cast<long>(framePre);
        return df > 0 ? foldDeg(yawPost - yawPre) / static_cast<double>(df)
                      : std::numeric_limits<double>::quiet_NaN();
    }
};

/// 跑一臂：交付配置副本（强制 headless / rtgi.enabled / rtgi.realtime / rpc / frame_yaw）→
/// 起引擎 → 空转到绝对锚点 → `shotBurstAt` 连拍 GI 附件 → 逐帧读成字节域 luma → 扫日志。
/// `Engine` 析构（/quit 干净退出、日志落盘）在函数体内完成，日志扫描必须在它之后。
ArmRun collectArm(const std::string& configDir, const std::string& profileDir,
    const std::string& burstDir, uint32_t anchor, uint32_t burst, double yawRadPerFrame)
{
    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：判据不跑在合成绿上（ProfileOpts::deliveryConfigDir 注释）
    o.overrideRtgiEnabled = true;     // 第 11 枚例外门：这次跑的就是实时 GI
    o.overrideRtgiRealtime = true;    // 第 12 枚：采的是实时链尾，不是探针 bake
    o.cameraFrameYaw = yawRadPerFrame;  // camera.lua `frame_yaw`（rad/帧）
    // headless=true 与 rpc=true 是交付路径的**无条件**覆写（applyDeliveryRuntimeLua /
    // applyDeliveryDiagnosticsLua），本命令不另开门。
    makeProfile(profileDir, o);

    ArmRun arm;
    {
        Engine eng(profileDir);  // 端口默认 8788；构造内的 pgrep 单实例守卫 = 「起跑前守残留」
        eng.advanceToFrame(anchor - kAnchorLead);
        // G1 的读序（先 yaw 后 frame，两侧同式）：两次 RPC 各自落在第几帧不确定，但差值里相消。
        arm.yawPre = eng.cameraPoseDegrees().yawDegrees;
        arm.framePre = eng.frameCount();
        arm.files = eng.shotBurstAt(burstDir, burst, anchor, "rm_", kRtgiAttachment);
        arm.yawPost = eng.cameraPoseDegrees().yawDegrees;
        arm.framePost = eng.frameCount();
        for (const auto& f : arm.files)
            arm.lumas.push_back(byteLuma(readPngBgr(f)));
    }  // Engine 析构 = /quit + 等退出；日志随进程收尾落盘
    arm.log = scanEngineLog();
    return arm;
}

/// PNG 文件逐字节比对（A/A 的「逐位相同」判据本体）。返回首个不同的帧号；全同 = -1。
/// 尺寸不同按「第一个就不同」处理（连尺寸都不同 = 两臂渲染网格不同，也是不等）。
long firstByteDiff(const std::vector<std::string>& a, const std::vector<std::string>& b)
{
    const auto readAll = [](const std::string& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    };
    if (a.size() != b.size())
        return 0;
    for (size_t k = 0; k < a.size(); ++k)
        if (readAll(a[k]) != readAll(b[k]))
            return static_cast<long>(k);
    return -1;
}

/// 一臂的逐帧表（整帧 + 边缘带）。
void printArmTable(Report& r, const char* name, const ArmRun& arm,
    const RtgiMotionSeries& s, double yawDeg)
{
    r.print("\n── 臂 %s：逐帧（字节域 luma，LSB；「—」= 无定义：首帧无前帧 / 空带）──\n", name);
    r.print("  帧计数 %u→%u（Δ=%ld）｜yaw %s°→%s°｜实测 %s°/帧 vs 配置 %s°/帧\n",
        arm.framePre, arm.framePost,
        static_cast<long>(arm.framePost) - static_cast<long>(arm.framePre), d6(arm.yawPre).c_str(),
        d6(arm.yawPost).c_str(), d6(arm.rateDegPerFrame()).c_str(), d6(yawDeg).c_str());
    r.print("  日志：[error]=%d 行｜VVL=%d 行｜\"%s\"=%s｜\"%s\"=%s\n", arm.log.errorLines,
        arm.log.vvlLines, kLogUpsample, arm.log.upsample ? "在" : "**缺**", kLogDiffuseFull,
        arm.log.diffuseFull ? "在" : "**缺**");
    r.print("   k | meanLuma | spatialNoise | temporalResidual | 带px | 带spatialNoise | 带temporalResidual\n");
    for (size_t k = 0; k < s.full.size(); ++k) {
        const auto& f = s.full[k];
        const auto& e = s.edge[k];
        r.print("  %2zu | %8s | %12s | %16s | %6lld | %14s | %18s\n", k,
            d4(f.meanLuma).c_str(), d4(f.spatialNoise).c_str(), d4(f.temporalResidual).c_str(),
            static_cast<long long>(s.bands[k].pixels), d4(e.spatialNoise).c_str(),
            d4(e.temporalResidual).c_str());
    }
}

/// A/B 逐帧对表 + 汇总（同一帧号配对；k=0 的时域两列是「—」）。`aaMode` = A/A 自检：
/// 那里 changed 恒 0 是**期望**（G5 判的就是它），不能再喊一遍「B 键零响应」。
struct AbSummary {
    int64_t changedTotal = 0;
    double maxMeanD = 0.0;
};

AbSummary printAbTable(Report& r, const ArmRun& a, const ArmRun& b, bool aaMode)
{
    r.print("\n── A/B（同一帧号；d = |A−B| 字节 luma；changed = d > %.0f LSB）──\n",
        kRtgiMotionChangedThr);
    r.print("   k | meanD | p99D | changed占比 | changedPx | spN_A | spN_B | trA | trB | lumaA | lumaB\n");
    AbSummary summary;
    for (size_t k = 0; k < a.lumas.size(); ++k) {
        const cv::Mat prevA = k > 0 ? a.lumas[k - 1] : cv::Mat{};
        const cv::Mat prevB = k > 0 ? b.lumas[k - 1] : cv::Mat{};
        const RtgiMotionAbStat d = rtgiMotionAbPair(a.lumas[k], b.lumas[k], prevA, prevB);
        summary.changedTotal += d.changedPixels;
        summary.maxMeanD = std::max(summary.maxMeanD, d.meanD);
        r.print("  %2zu | %5s | %4s | %9s | %9lld | %5s | %5s | %4s | %4s | %5s | %5s\n", k,
            d4(d.meanD).c_str(), d4(d.p99D).c_str(), d4(100.0 * d.changedFraction).c_str(),
            static_cast<long long>(d.changedPixels), d4(d.spatialNoiseA).c_str(),
            d4(d.spatialNoiseB).c_str(), d4(d.temporalResidualA).c_str(),
            d4(d.temporalResidualB).c_str(), d4(d.meanLumaA).c_str(), d4(d.meanLumaB).c_str());
    }
    const double ratio = rtgiLumaRatio(a.lumas, b.lumas);
    r.print("  changed 总像素 = %lld｜亮度比 meanLumaB/meanLumaA = %s%s\n",
        static_cast<long long>(summary.changedTotal), d6(ratio).c_str(),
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

/// G1：激励在场（每臂）。
bool guardStimulus(Report& r, const char* name, const ArmRun& arm, double yawDeg)
{
    const double rate = arm.rateDegPerFrame();
    const double tol = 0.05 * std::abs(yawDeg) + 0.01;
    const bool ok = !std::isnan(rate) && std::abs(rate - yawDeg) <= tol;
    r.print("  G1 激励在场（臂 %s）：实测 %s°/帧 vs 配置 %s°/帧（容差 5%%+0.01° = ±%s）… %s\n", name,
        d6(rate).c_str(), d6(yawDeg).c_str(), d6(tol).c_str(),
        ok ? "PASS" : "**FAIL：相机没动 = frame_yaw 键没生效 = 整张表作废**");
    return ok;
}

/// G2：实时链在场（每臂）。
bool guardRealtimeChain(Report& r, const char* name, const ArmRun& arm)
{
    const bool ok = arm.log.upsample && arm.log.diffuseFull;
    r.print("  G2 实时链在场（臂 %s）：\"%s\"=%s｜\"%s\"=%s … %s\n", name, kLogUpsample,
        arm.log.upsample ? "在" : "**缺**", kLogDiffuseFull, arm.log.diffuseFull ? "在" : "**缺**",
        ok ? "PASS" : "**FAIL：采的不是实时 GI 链（探针 GI / 图里没这条链 / 实时门没开）**");
    return ok;
}

/// G3：两臂 burst 中点姿态对齐。
bool guardAlignment(Report& r, const ArmRun& a, const ArmRun& b, uint32_t anchor, uint32_t burst)
{
    const double midFrame = static_cast<double>(anchor) + 0.5 * static_cast<double>(burst - 1);
    const auto midYaw = [midFrame](const ArmRun& arm) {
        return arm.yawPre + arm.rateDegPerFrame() * (midFrame - static_cast<double>(arm.framePre));
    };
    const double diff = foldDeg(midYaw(a) - midYaw(b));
    const bool ok = std::abs(diff) < 0.01;
    r.print("  G3 两臂姿态对齐：中点帧 %.1f 的 yaw 差 = %s°（< 0.01°）… %s\n", midFrame,
        d6(diff).c_str(), ok ? "PASS"
                             : "**FAIL：A/B 不同视点，逐像素对比无意义**（先查两臂 Δframe 是否相等，"
                               "再下「机位不同」的结论）");
    return ok;
}

/// G4：VVL / error 零行（两臂之和）。
bool guardClean(Report& r, const ArmRun& a, const ArmRun& b)
{
    const int err = a.log.errorLines + b.log.errorLines;
    const int vvl = a.log.vvlLines + b.log.vvlLines;
    const bool ok = err == 0 && vvl == 0;
    r.print("  G4 VVL/错误：[error] %d+%d 行｜VVL %d+%d 行 … %s\n", a.log.errorLines,
        b.log.errorLines, a.log.vvlLines, b.log.vvlLines,
        ok ? "PASS" : "**FAIL：日志不干净，读数不可信**（见 build/rgl/imgqa_run.log）");
    return ok;
}

/// G5：A/A 确定性（仅 A/A 模式求值）。失败时点名归因，不改判据。
bool guardDeterminism(Report& r, const ArmRun& a, const ArmRun& b, bool aligned,
    const AbSummary& ab)
{
    const long first = firstByteDiff(a.files, b.files);
    const bool ok = ab.changedTotal <= kAaNoiseFloorPixels
        && ab.maxMeanD <= kAaNoiseFloorMeanD;
    r.print("  G5 A/A 确定性：两臂 %zu 张 PNG 逐字节比对 → changed %lld px / max meanD %s LSB"
            "（地板 %lld px / %s LSB）… %s\n",
        a.files.size(), static_cast<long long>(ab.changedTotal), d6(ab.maxMeanD).c_str(),
        static_cast<long long>(kAaNoiseFloorPixels), d6(kAaNoiseFloorMeanD).c_str(),
        ok ? (first < 0 ? "PASS（逐位相同）" : "PASS（地板内：稀有单像素噪声）")
           : ("**FAIL：首张不同 = 第 " + std::to_string(first) + " 帧，且超出噪声地板**").c_str());
    if (!ok)
        r.print("      归因：锚点两臂相同（shotBurstAt 回显闸门已兑现）；G3 姿态对齐 = %s ⟹ %s\n",
            aligned ? "是" : "否",
            aligned ? "姿态对齐而图不同 = **引擎非确定性**（同配置同帧号出了两种字节）"
                    : "姿态没对齐 = 两臂启动路径/键不同（先修 G1/G3，确定性无从谈起）");
    return ok;
}

/// G6：画面非退化（每臂）。两种「什么都没测到」的形态：**全黑**（meanLuma 恰 0 = 附件整幅没有
/// 表面覆盖，机位背对场景 / 附件根本没写）与**全平**（有亮度而逐像素同值 = 相邻差处处为 0）。
/// 为什么必须是守卫而不是读数：这两种形态在表里画成一片 `0.0000`，看起来像「噪声为零」的**结论**
/// ——正是「假绿」的图像形态。真机首跑就是它：G1 修好之后相机在锚点帧已累计转了 115°（`frame_yaw`
/// 是帧号纯函数、零 RPC 写入 ⟹ 不重定基），机位朝天空，16 帧全黑。
bool guardNonDegenerate(Report& r, const char* name, const ArmRun& arm, double yawDeg,
    uint32_t anchor, uint32_t burst)
{
    double maxMean = 0.0;
    double maxNoise = 0.0;
    for (const auto& m : arm.lumas) {
        maxMean = std::max(maxMean, cv::mean(m)[0]);
        maxNoise = std::max(maxNoise, rtgiSpatialNoise(m));
    }
    const bool ok = maxMean > 0.0 && maxNoise > 0.0;
    r.print("  G6 画面非退化（臂 %s）：max meanLuma = %s｜max spatialNoise = %s … %s\n", name,
        d4(maxMean).c_str(), d4(maxNoise).c_str(),
        ok ? "PASS" : "**FAIL：附件全黑/全平 = 本批没有几何可测，0.0000 不是「噪声为零」**");
    if (!ok) {
        const long mid = static_cast<long>(anchor) + static_cast<long>(burst) / 2;
        const auto hint = rtgiWholeTurnFrame(yawDeg, mid);
        r.print("      归因：`frame_yaw` = 基准 + %s°/帧 × 帧号（零 RPC 写入 ⟹ 基准 = 启动机位，"
                "不重定基）⟹ 中点帧 %ld 已累计 %s°。把锚点放到**整圈**上朝向就回到启动机位："
                "--warm %ld（帧 %ld，与整圈差 %s°）\n",
            d6(yawDeg).c_str(), mid, d4(static_cast<double>(mid) * yawDeg).c_str(),
            hint.frame - static_cast<long>(kBurstAnchorBase), hint.frame, d4(hint.residualDeg).c_str());
    }
    return ok;
}

/// 跑六道仪器守卫并打印（红一条 = 调用侧 rc 1）。抽出来不是为压行数，是让 `cmdRtgiMotion`
/// 的认知复杂度回到护栏内（守卫的「&& ok」链 + try 挤一个函数会到 19 > 15），缝 = 编排 vs 执行。
bool runAllGuards(Report& r, const ArmRun& a, const ArmRun& b, double yawDeg, uint32_t anchor,
    uint32_t burst, bool aaMode, const AbSummary& ab)
{
    r.print("\n── 仪器守卫 ──\n");
    bool ok = true;
    ok = guardStimulus(r, "A", a, yawDeg) && ok;
    ok = guardStimulus(r, "B", b, yawDeg) && ok;
    ok = guardRealtimeChain(r, "A", a) && ok;
    ok = guardRealtimeChain(r, "B", b) && ok;
    const bool aligned = guardAlignment(r, a, b, anchor, burst);
    ok = aligned && ok;
    ok = guardClean(r, a, b) && ok;
    ok = guardNonDegenerate(r, "A", a, yawDeg, anchor, burst) && ok;
    ok = guardNonDegenerate(r, "B", b, yawDeg, anchor, burst) && ok;
    if (aaMode)
        ok = guardDeterminism(r, a, b, aligned, ab) && ok;
    r.print("  结论：%s。本量具**只出数**——A/B 谁好谁坏由读表的人结合守卫结论判断，"
            "命令本身不设画质线。\n",
        ok ? "守卫全绿，读数可用" : "**守卫红，本批读数不可用**（先修仪器再谈数）");
    return ok;
}

}  // namespace

int cmdRtgiMotion(const std::string& configDir, const std::string& configBDir, int warm,
    int burst, double yawRadPerFrame, double edgePct, const std::string& outDir)
{
    if (burst < 2 || warm < 0 || yawRadPerFrame == 0.0 || !(edgePct > 0.0 && edgePct <= 1.0)) {
        std::printf(
            "用法: imgqa rtgi-motion [--config <dir>] [--config-b <dir>] [--warm N] [--burst N]\n"
            "      [--yaw <rad/frame>] [--edge-pct P] [--out <dir>]\n"
            "  --burst ≥ 2（temporalResidual 要相邻帧对）；--yaw ≠ 0（=0 = 没有运动激励，本量具无对象）；\n"
            "  --edge-pct ∈ (0,1]（0.90 = 梯度最高的 10% 为边缘带）\n");
        return 2;
    }
    const bool aaMode = configBDir.empty() || configBDir == configDir;
    const std::string cfgB = aaMode ? configDir : configBDir;
    const auto anchor = kBurstAnchorBase + static_cast<uint32_t>(warm);
    const auto n = static_cast<uint32_t>(burst);
    const double yawDeg = yawRadPerFrame * kRad2Deg;

    const fs::path out = fs::path(outDir).is_absolute()
        ? fs::path(outDir)
        : fs::path(projectRoot()) / outDir;
    std::error_code ec;
    fs::remove_all(out / "arm_a", ec);  // 陈旧 burst 不清掉，读者会把上一次的图当这次的
    fs::remove_all(out / "arm_b", ec);
    fs::create_directories(out, ec);

    Report r;
    r.print("=== imgqa rtgi-motion —— 运动态 RTGI 量具（只出数、无 GT、无画质阈值；A/A = 仪器自检）===\n");
    r.print("  config A = %s\n  config B = %s\n", configDir.c_str(),
        (configBDir.empty() ? "(缺省 = A) → **A/A 仪器自检模式**" : configBDir.c_str()));
    r.print("  warm=%d burst=%d yaw=%.8g rad/帧（%.6f°/帧）edge-pct=%.2f｜附件 = %s\n", warm,
        burst, yawRadPerFrame, yawDeg, edgePct, kRtgiAttachment);
    r.print("  锚点 = kBurstAnchorBase(%u) + warm = %u（两臂同一个绝对帧号；shotBurstAt 三闸门自证）\n",
        kBurstAnchorBase, anchor);
    r.print("  已知局限：字节域削顶/暗部量化会**低估**贴 0/255 像素的噪声；边缘带定在被采帧自身梯度上\n"
            "            （两臂同式的对比才作数）；采的是 GI 链尾 L，不是交付面。详见本命令 -h 与源码头注。\n");

    const std::string base = buildRglDir();
    ArmRun a;
    ArmRun b;
    try {
        r.print("\n  采集臂 A …\n");
        a = collectArm(configDir, base + "/imgqa_rtgi_motion_a", (out / "arm_a").string(), anchor,
            n, yawRadPerFrame);
        r.print("  采集臂 B %s…\n", aaMode ? "（A/A：同一份配置的第二跑）" : "");
        b = collectArm(cfgB, base + "/imgqa_rtgi_motion_b", (out / "arm_b").string(), anchor, n,
            yawRadPerFrame);
    }
    catch (const std::exception& e) {
        r.print("\n[采集失败] %s\n", e.what());
        std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
        o << r.text;
        return 1;
    }

    // 度量层（纯函数，selftest 直测的就是它）+ 读数表 + 仪器守卫。
    const RtgiMotionSeries sa = rtgiMotionSeriesStats(a.lumas, edgePct);
    const RtgiMotionSeries sb = rtgiMotionSeriesStats(b.lumas, edgePct);
    printArmTable(r, "A", a, sa, yawDeg);
    printArmTable(r, "B", b, sb, yawDeg);
    const AbSummary ab = printAbTable(r, a, b, aaMode);
    const bool ok = runAllGuards(r, a, b, yawDeg, anchor, n, aaMode, ab);

    std::ofstream o(out / "result.txt", std::ios::binary | std::ios::trunc);
    o << r.text;
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
