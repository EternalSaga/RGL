// rtgi_motion_guards.cpp —— `imgqa rtgi-motion` 的**六道仪器守卫**（本命令唯一能决定退出码的地方）。
//
// 每条守卫判的都是「这批数能不能信」，**没有一条**判画质：逐帧噪声多大、时域残差多大、两臂谁
// 更平滑一律 report-only（表在 `rtgi_motion.cpp`）。🔴 加推拉档时**一条都没有放松**：G2/G4/G5 的
// 判据本体一字未动，G6 的判据本体同一条（只有归因文案分档），G3 是「yaw 对齐照旧 + 追加位置
// 对齐」，只有 G1 必须与激励匹配——判「相机真的在按 `--yaw` / `--dolly` 动」。激励换了还拿 Δyaw
// 当尺子，推拉档就会**恒绿**在一台根本没动的相机上；那是把 G1 存在的理由反过来用。
//
// ## 六条的分工
//   G1 激励在场（**与激励匹配**）：
//     · 偏航档 = 每臂 burst 前后各读一次姿态，Δyaw/Δframe ≈ `--yaw`（换算成度；容差 5% + 0.01°）。
//       相机没转 = `frame_yaw` 键没生效（lua 侧拼错键是**静默**的）= 整张表作废。yaw 与帧计数是
//       分开的两次 RPC，各有 ±1 帧不确定度——两侧用**同一种读序**让差值里的偏移相消
//       （同 `temporal_flicker.cpp` 的 yawFrame 自证思路）。
//     · 推拉档 = 引擎回显的 position 在 burst 期间的**沿视线**分量速率 ≈ `--dolly`（**带符号**比，
//       所以「命令写推进而实际在拉远」也红），且**侧向残差 ≈ 0**（只平移不飘：模长对上而方向不对
//       量的就不是推拉），且 yaw/pitch 前后差 < 1e-3 度（= 证明这一档真的只有平移，口径同
//       `rtgi-dolly` 的 G1）。三个数全部由 `rtgiMotionDollyRate`（度量层，selftest 闭式直测）从
//       **引擎回显**算出，不吃命令行值（吃命令行值 = 「用被测量证明被测量」）。
//       容差同风格：5% + 1e-4 米/帧（绝对项 = 默认档 0.002 m/帧 的 5%，与偏航那条同一条构造法）。
//       ⚠ 分辨力取决于 Δframe：位置与帧计数是相邻两次 RPC（读序两臂相同 ⟹ 系统性偏差相消），残余
//       ±1 帧；Δframe 实测 ~10² 帧 ⟹ ≤1%，5% 留五倍余量。`--burst 2` 时 Δframe 掉到 ~20，±1 帧
//       就是 5% —— 真红在这里先看表里那列 Δframe，别先怀疑激励。
//   G2 被测链 + 采集面 + 去噪尾 三者都在场：判据原料 = `rtgi_gates.h/.cpp` 那张「这一跑该出现
//     哪几行引擎日志」的清单（纯函数、selftest 闭式直测），本条只判「清单里每一条都真出现过」，
//     并逐条打印命中行数与首行原文（绿的那声「在」因此带着物证）。缺一条即红。
//     🔴 2026-11-13 加 `--attachment` / `--nrd` 时这条**收紧**而不是放松：
//       · 旧版认两条固定字面量，其中第二条是**裸附件名** —— 门关时那条 1×1 fallback 行也含它
//         （旧注释自己写了这件事，全靠第一条兜住）。新版面指纹取「`<附件名> (`」这个槽行形态，
//         fallback 行（`rtgi_diffuse_full fallback: 1x1 …`）喂不饱它。
//       · 换面/换尾时清单**整套换掉**而不是摘几条：自研尾查 `rtgi: realtime atrous`，`--nrd` 查
//         `rtgi: nrd_external` + `rtgi restir:`（后者是蕴含前置，NRD 臂里没有它就是装配没成）。
//       · 清单与扫描条目数不同 = 当场红（采集与守卫用的不是同一份采集口径时，逐条判定会拿错条目）。
//   G3 两臂对齐：burst 中点 yaw 两臂差 < 0.01°（各臂 yawPre + 实测每帧角外推到中点帧）——**两档都判**。
//     推拉档那里 yaw 恒定，所以这条量的是「两臂启动朝向同不同」，**再追加**一条同形式的中点
//     **位置**对齐：各臂用自己的实测沿视线速率把 position 外推到同一个绝对中点帧，两臂距离 ≤
//     2 帧的推拉量 + 1e-6 m 绝对地板。
//     ⚠ 敏感处（两档同一句）：yaw/位置与帧计数的读对若跨帧边界，中点外推带 1 帧 × 速率的偏移——
//     红了先看两臂 Δframe 是否相等，别直接下「机位不同」的结论。为什么位置那条不能像 yaw 那样收到
//     亚帧：速率是「位移/帧数」的商，±1 帧的配对不确定度同时进分子与分母，残差不像角度那样可折回；
//     而本条要抓的失效是「B 臂动了 camera.lua / 两臂根本是两个实验」= 米量级，与 2 帧的量差三个
//     数量级以上。A/A 下「逐位同一台相机」这种强性质归 G5，不在这里冒充。
//   G4 VVL/错误：两臂引擎日志 `[error]` 行数 = 0、VVL 行数 = 0。VVL 行的标记 = `Vulkan-Validation`
//     （`rgl/utils.cppm` vulkanDebugCallback 把日志源文件名写成它）；同时数全大写 `VALIDATION`，
//     两种形态都在，日志格式漂了会从这里而不是从绿守卫里露出来。读不到日志 = 抛——「0 行」的
//     判据不能建立在没测上（先例 = `blend_lit.cpp::countErrorLines`）。
//   G5 A/A 确定性：A/A 模式下两臂 PNG 逐字节比对，允许落在**噪声地板**内
//     （≤ 8 px / 每帧 meanD ≤ 0.01 LSB；实测同配置两跑 16 帧里出现过 1 个饱和 firefly、15 LSB，
//     两次 A/A 一次 0 一次 1 ⟹ 引擎有极稀有的单像素非确定性，把它当「仪器坏」会让守卫随机红）。
//     超过地板 ⟹ 报真实原因不掩盖：锚点一致性由 shotBurstAt 的回显闸门兑现（走到这里必然相同），
//     故接着看 G3——没对齐 = 启动路径/键问题；对齐而图大面积不同 = 引擎非确定性/接线坏。
//     🔴 处置永远是修仪器，**不是改判据**；地板是**仪器噪声**，不是画质阈值。
//   G6 画面非退化：每臂 max meanLuma > 0 且 max spatialNoise > 0。全黑/全平在表里画成一片
//     `0.0000`，看起来像「噪声为零」的结论 = 假绿的图像形态。真机首跑（G1 修好后）就是它抓的。
//     判据本体两档同一条，分档的只有「下一步该改什么」：
//     · 偏航档：`frame_yaw` 是帧号纯函数而本量具零 RPC 写相机 ⟹ 基准 = 启动机位、不重定基，到锚点
//       帧可能已累计转到背对场景。失败行给「整圈锚点」的 `--warm` 建议（→ `rtgiWholeTurnFrame`），
//       默认 warm 就取整圈值 1288（锚点 1800 = 0.2°/帧 的一整圈）——默认命令必须测到东西。
//     · 推拉档：**角度有周期、位移没有「整圈」可回** ⟹ 那条正解在这里无从定义（拿 yawDeg = 0 去调
//       `rtgiWholeTurnFrame` 更是直接抛）。这里出声的是**累计位移** = 中点帧号 × 每帧量：推拉是
//       单向的，默认锚点下走到中点帧已经推过 1800 × 2 mm = 3.6 m（Bistro 世界包围球半径 ≈1.17 m
//       ⟹ 早穿进几何，画面退化成「没画面」而不是「有噪声」）。所以建议是调小 **|--dolly|** 或
//       **--warm**，把锚点处的累计位移压回场景尺度以内（每帧激励本身不用动——G1 判的就是它）。
#include "rtgi_motion.h"

#include "imgqa.h"
#include "rtgi_motion_metric.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace RGL::imgqa {
namespace {

/// A/A 自检的**噪声地板**（仪器噪声，不是画质阈值）。实测（16 帧、1280×720、两臂同配置）：
/// 两次 A/A 一次逐位相同、一次只有 **1 个像素**差（饱和 firefly，15 LSB）⟹ 引擎有极稀有的
/// 单像素非确定性。8 px 是实测上界的 8 倍余量，同时比任何真实 A/B（正控 380 万 px）低 6 个
/// 数量级——超过它只可能是锚点/接线坏了，不是随机。`meanD` 同理（1 px 15 LSB 摊到 92 万像素
/// 是 1.6e-5，0.01 的全帧均值门槛能抓住任何整幅 1 LSB 漂移）。
constexpr int64_t kAaNoiseFloorPixels = 8;
constexpr double kAaNoiseFloorMeanD = 0.01;

/// G1 两档共用的**相对容差**（5%）；绝对项分档：偏航 0.01°（原口径，一字未改）、推拉 1e-4 米/帧
/// （= 默认档 0.002 的 5%，与偏航那条「绝对项 ≈ 默认激励的 5%」同一条构造方式）。
constexpr double kRateRelTol = 0.05;
constexpr double kYawRateFloorDeg = 0.01;
constexpr double kDollyRateFloorMeterPerFrame = 1e-4;
/// 「全程只平移」的角度不变判据（口径逐字同 `rtgi-dolly` 的 G1）。
constexpr double kPoseHoldDeg = 1e-3;
/// G3 推拉档的位置对齐容差 = 几帧的推拉量 + 绝对地板（理由 → 文件头 G3）。
constexpr double kDollyAlignFrames = 2.0;
constexpr double kDollyAlignFloorMeter = 1e-6;

/// 守卫结论的唯一措辞出口（红必须带 `**`，与 `rtgi_dolly_guards.cpp` 同形：result.txt 上扫一眼
/// 就能找到红的那行）。
[[nodiscard]] const char* okText(bool ok) { return ok ? "PASS" : "**FAIL**"; }

/// 实测每帧角（度/帧，折角后）。Δframe ≤ 0 时给 NaN（G1 当场红，不在这里编一个 0）。
double measuredYawRate(const RtgiMotionArm& arm)
{
    const long span = arm.frameSpan();
    return span > 0
        ? rtgiMotionFoldDeg(arm.post.yawDegrees - arm.pre.yawDegrees) / static_cast<double>(span)
        : kRtgiMotionNaN;
}

/// 一臂的推拉速率（G1 与 G3 共用**一次**求值：两处各算一遍 = 同一条读数有两个版本）。
[[nodiscard]] RtgiMotionDollyRate dollyRateOf(const RtgiMotionArm& arm)
{
    return rtgiMotionDollyRate(arm.pre.position, arm.post.position, arm.pre.aim(), arm.frameSpan());
}

/// 把 position 外推到同一个绝对帧号（G3 推拉档；形态与偏航档的 `midYaw` 逐字对称）。
/// 速率无效（帧数差 ≤0 / 视线退化）时不外推、原样带出 `pre.position`：那时 G1 已经先红，
/// 本函数的责任是**不编**一个数，而不是跟着编。
std::array<double, 3> extrapolatePosition(
    const RtgiMotionArm& arm, const RtgiMotionDollyRate& rate, double midFrame)
{
    if (!rate.valid)
        return arm.pre.position;
    const std::array<double, 3> aim = arm.pre.aim();
    const double len = std::sqrt(aim[0] * aim[0] + aim[1] * aim[1] + aim[2] * aim[2]);
    if (!(len > 1e-12))
        return arm.pre.position;
    const double dt = midFrame - static_cast<double>(arm.framePre);
    std::array<double, 3> out = arm.pre.position;
    for (size_t i = 0; i < 3; ++i)
        out[i] += aim[i] / len * rate.alongPerFrame * dt;
    return out;
}

/// G1·偏航档：Δyaw/Δframe ≈ `--yaw`。判据本体与拆 TU 前**逐字相同**（配置的 0.2°/帧 从参数换成
/// 激励表里的同一枚值），只是文案标了档位。
bool guardStimulusYaw(
    RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm, double yawDegPerFrame)
{
    const double rate = measuredYawRate(arm);
    const double tol = kRateRelTol * std::abs(yawDegPerFrame) + kYawRateFloorDeg;
    const bool ok = !std::isnan(rate) && std::abs(rate - yawDegPerFrame) <= tol;
    r.print("  G1 激励在场（臂 %s·偏航）：实测 %s°/帧 vs 配置 %s°/帧（容差 5%%+%g° = ±%s）… %s\n", name,
        rtgiMotionNum(rate, 6).c_str(), rtgiMotionNum(yawDegPerFrame, 6).c_str(), kYawRateFloorDeg,
        rtgiMotionNum(tol, 6).c_str(),
        ok ? okText(true) : "**FAIL：相机没转 = frame_yaw 键没生效 = 整张表作废**");
    return ok;
}

/// G1·推拉档：见文件头。三个数一个来源（引擎回显 + 度量层闭式），三个都是必要条件。
bool guardStimulusDolly(
    RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm, double dollyPerFrame)
{
    const RtgiMotionDollyRate d = dollyRateOf(arm);
    const double tol = kRateRelTol * std::abs(dollyPerFrame) + kDollyRateFloorMeterPerFrame;
    const bool rateOk = d.valid && std::abs(d.alongPerFrame - dollyPerFrame) <= tol;
    const bool straightOk = d.valid && d.offPerFrame <= tol;
    const double dyaw = rtgiMotionFoldDeg(arm.post.yawDegrees - arm.pre.yawDegrees);
    const double dpitch = arm.post.pitchDegrees - arm.pre.pitchDegrees;
    const bool holdOk = std::abs(dyaw) < kPoseHoldDeg && std::abs(dpitch) < kPoseHoldDeg;
    r.print("  G1 激励在场（臂 %s·推拉）：沿视线 %s m/帧 vs 配置 %s m/帧（容差 5%%+%gm = ±%s）… %s\n",
        name, rtgiMotionNum(d.alongPerFrame, 8).c_str(), rtgiMotionNum(dollyPerFrame, 8).c_str(),
        kDollyRateFloorMeterPerFrame, rtgiMotionNum(tol, 8).c_str(), okText(rateOk));
    r.print("      侧向残差 %s m/帧（≤ %s = 只平移不飘）… %s｜Δyaw %s°｜Δpitch %s°（都要 < %g°）… %s\n",
        rtgiMotionNum(d.offPerFrame, 8).c_str(), rtgiMotionNum(tol, 8).c_str(), okText(straightOk),
        rtgiMotionNum(dyaw, 6).c_str(), rtgiMotionNum(dpitch, 6).c_str(), kPoseHoldDeg,
        okText(holdOk));
    if (!rateOk && d.valid)
        r.print("      机位回显：%s → %s｜整段位移 %s m（Δframe = %ld 帧）\n",
            rtgiMotionVecText(arm.pre.position).c_str(),
            rtgiMotionVecText(arm.post.position).c_str(),
            rtgiMotionNum(d.distance, 6).c_str(), arm.frameSpan());
    if (!rateOk && !d.valid)
        r.print("      无从求值：Δframe = %ld（≤0 = 帧计数没推进 = 采集/读序坏了，与「相机没动」"
                "是两种故障，处置不同）\n",
            d.frames);
    const bool ok = rateOk && straightOk && holdOk;
    if (!ok)
        r.print("      **FAIL：相机没按 `--dolly` 平移 = frame_dolly 键没生效 / 被别的门改成了转动"
                " = 整张表作废**\n");
    return ok;
}

/// G1：激励在场（每臂）——**判据与激励匹配**（为什么不能一条判据通吃 → 文件头）。
bool guardStimulus(RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm,
    const RtgiMotionStimulusSpec& stim)
{
    return stim.kind == RtgiMotionStimulus::Yaw
        ? guardStimulusYaw(r, name, arm, stim.yawRadPerFrame * kRtgiMotionRad2Deg)
        : guardStimulusDolly(r, name, arm, stim.dollyMeterPerFrame);
}

/// G2：被测链 + 采集面 + 去噪尾 三者都在场（每臂）。
///
/// 判据原料**不在本 TU**：那张「这一跑该出现哪几行」的清单由 `rtgiRequiredLogNeedles(采集面, 尾)`
/// 现算（唯一出处 = `rtgi_gates.h/.cpp`，被 selftest 闭式直测）。本 TU 只判「清单里每一条都
/// 真出现过」，缺一条即红。
/// 🔴 与旧版的差别是**收紧**，不是放松：
///   · 旧版只认两条固定字面量（`rtgi: realtime upsample` + `rtgi_diffuse_full`），且第二条是
///     **裸附件名** —— 门关时那条 1×1 fallback 行也含它（旧注释自己就写了这件事，靠第一条兜住）。
///     新版面指纹取「`<附件名> (`」这个**槽行形态**，fallback 行喂不饱它（它写的是
///     `rtgi_diffuse_full fallback: 1x1 …`，没有紧跟的左括号）。
///   · 换采集面/换去噪尾之后清单**随之换一套**（自研尾查 `rtgi: realtime atrous`；`--nrd` 查
///     `rtgi: nrd_external` + `rtgi restir:`），而不是把判据摘掉几条让它绿。
///   · 每一条都打印「命中几行 + 首行原文」，绿的那声「在」因此带着物证，不是一句断言。
bool guardChainPresent(RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm,
    const RtgiMotionCapture& capture)
{
    const std::vector<RtgiLogNeedle> need = rtgiRequiredLogNeedles(capture.attachment, capture.nrd);
    // 扫描产物与清单**必须同序同数**（`scanEngineLog` 按清单逐条扫）。不同数 = 采集与守卫用的
    // 不是同一份清单（例如日志是在换面之前扫的），那时逐条判定会拿错条目 ⟹ 直接红并点名。
    if (arm.log.hits.size() != need.size()) {
        r.print("  G2 被测链与采集面在场（臂 %s）… **FAIL：清单 %zu 条、扫描 %zu 条不同数"
                "（采集与守卫用的不是同一份采集口径，逐条判定无从谈起）**\n",
            name, need.size(), arm.log.hits.size());
        return false;
    }
    bool ok = true;
    for (const auto& hit : arm.log.hits)
        ok = ok && hit.lines > 0;
    r.print("  G2 被测链与采集面在场（臂 %s｜面 = %s｜尾 = %s｜要求 %zu 条日志全命中）… %s\n", name,
        rtgiFaceLabel(capture.attachment).c_str(), capture.tailName(), need.size(), okText(ok));
    for (const auto& hit : arm.log.hits) {
        r.print("      \"%s\" %s（%d 行）｜%s\n", hit.needle.c_str(),
            hit.lines > 0 ? "在" : "**缺**", hit.lines, hit.what.c_str());
        if (hit.lines > 0)
            r.print("          命中行：%s\n", hit.sample.c_str());
        else
            r.print("          🔴 这一行没出现 ⟹ 采的**不是**它声称的那条链 / 那一面（三种可能："
                    "图里没这条链 / 实时门没开、拿的是 1x1 fallback / 装的是另一条去噪尾）。\n");
    }
    return ok;
}

/// G3：两臂 burst 中点对齐。偏航档 = yaw 一条；推拉档 = yaw 一条**再加**位置一条（不是替换）。
bool guardAlignment(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b,
    const RtgiMotionStimulusSpec& stim, uint32_t anchor, uint32_t burst)
{
    const double midFrame = static_cast<double>(anchor) + 0.5 * static_cast<double>(burst - 1);
    const auto midYaw = [midFrame](const RtgiMotionArm& arm) {
        return arm.pre.yawDegrees
            + measuredYawRate(arm) * (midFrame - static_cast<double>(arm.framePre));
    };
    const double diff = rtgiMotionFoldDeg(midYaw(a) - midYaw(b));
    const bool yawOk = std::abs(diff) < 0.01;
    r.print("  G3 两臂朝向对齐：中点帧 %.1f 的 yaw 差 = %s°（< 0.01°）… %s\n", midFrame,
        rtgiMotionNum(diff, 6).c_str(),
        yawOk ? okText(true)
              : "**FAIL：A/B 不同视点，逐像素对比无意义**（先查两臂 Δframe 是否相等，"
                "再下「机位不同」的结论）");
    if (stim.kind != RtgiMotionStimulus::Dolly)
        return yawOk;
    // 推拉档追加的那一条：yaw 恒定 ⟹ 上面那条只证明「朝向相同」，**位置**得单独对齐。
    const std::array<double, 3> pa = extrapolatePosition(a, dollyRateOf(a), midFrame);
    const std::array<double, 3> pb = extrapolatePosition(b, dollyRateOf(b), midFrame);
    const double dist = std::sqrt(std::pow(pa[0] - pb[0], 2.0) + std::pow(pa[1] - pb[1], 2.0)
        + std::pow(pa[2] - pb[2], 2.0));
    const double perFrame = std::abs(stim.dollyMeterPerFrame);
    const double tol = kDollyAlignFrames * perFrame + kDollyAlignFloorMeter;
    const bool posOk = dist <= tol;
    r.print("  G3 两臂位置对齐：中点帧的机位距离 = %s m = %s 帧的推拉量（容差 %g 帧 × |--dolly| + %gm"
            " = %s）… %s\n",
        rtgiMotionNum(dist, 6).c_str(),
        rtgiMotionNum(perFrame > 0.0 ? dist / perFrame : kRtgiMotionNaN, 2).c_str(),
        kDollyAlignFrames, kDollyAlignFloorMeter, rtgiMotionNum(tol, 8).c_str(), okText(posOk));
    return yawOk && posOk;
}

/// G4：VVL / error 零行（两臂之和）。判据本体一字未改。
bool guardClean(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b)
{
    const int err = a.log.errorLines + b.log.errorLines;
    const int vvl = a.log.vvlLines + b.log.vvlLines;
    const bool ok = err == 0 && vvl == 0;
    r.print("  G4 VVL/错误：[error] %d+%d 行｜VVL %d+%d 行 … %s\n", a.log.errorLines,
        b.log.errorLines, a.log.vvlLines, b.log.vvlLines,
        ok ? okText(true) : "**FAIL：日志不干净，读数不可信**（见 build/rgl/imgqa_run.log）");
    return ok;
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

/// G5：A/A 确定性（仅 A/A 模式求值）。失败时点名归因，不改判据。
bool guardDeterminism(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b,
    bool aligned, const RtgiMotionAbSummary& ab)
{
    const long first = firstByteDiff(a.files, b.files);
    const bool ok = ab.changedTotal <= kAaNoiseFloorPixels && ab.maxMeanD <= kAaNoiseFloorMeanD;
    // PASS 的三种形态分开说，别都叫「地板内」：**PNG 逐字节相同** 是最强的；changed=0 而 PNG 有差
    // = 亚阈值（≤1 LSB）抖动，它是字节级的常态而不是「逐位相同」——混着写会让读者把弱证据读成强
    // 证据（本仓反复要的那种区分）。
    const char* how = first < 0 ? "PASS（PNG 逐字节相同）"
                    : ab.changedTotal == 0 ? "PASS（changed 恰 0；PNG 仍有 ≤1 LSB 的字节抖动）"
                                           : "PASS（地板内：稀有单像素 >1 LSB）";
    r.print("  G5 A/A 确定性：两臂 %zu 张 PNG 逐字节比对 → changed %lld px / max meanD %s LSB"
            "（地板 %lld px / %s LSB）… %s\n",
        a.files.size(), static_cast<long long>(ab.changedTotal), rtgiMotionNum(ab.maxMeanD, 6).c_str(),
        static_cast<long long>(kAaNoiseFloorPixels), rtgiMotionNum(kAaNoiseFloorMeanD, 6).c_str(),
        ok ? how : ("**FAIL：首张不同 = 第 " + std::to_string(first) + " 帧，且超出噪声地板**").c_str());
    if (!ok)
        r.print("      归因：锚点两臂相同（shotBurstAt 回显闸门已兑现）；G3 对齐 = %s ⟹ %s\n",
            aligned ? "是" : "否",
            aligned ? "对齐而图不同 = **引擎非确定性**（同配置同帧号出了两种字节）"
                    : "没对齐 = 两臂启动路径/键不同（先修 G1/G3，确定性无从谈起）");
    return ok;
}

/// G6：画面非退化（每臂）。两种「什么都没测到」的形态：**全黑**（meanLuma 恰 0 = 附件整幅没有
/// 表面覆盖，机位背对场景 / 附件根本没写）与**全平**（有亮度而逐像素同值 = 相邻差处处为 0）。
/// 为什么必须是守卫而不是读数：这两种形态在表里画成一片 `0.0000`，看起来像「噪声为零」的**结论**
/// ——正是「假绿」的图像形态。真机首跑就是它（G1 修好之后）：机位朝天空，16 帧全黑。
/// 🔴 判据本体两档同一条；分档的只有归因文案（同一句「转到整圈」的建议在推拉档既无意义又会抛）。
bool guardNonDegenerate(RtgiMotionReport& r, const char* name, const RtgiMotionArm& arm,
    const RtgiMotionStimulusSpec& stim, uint32_t anchor, uint32_t burst)
{
    double maxMean = 0.0;
    double maxNoise = 0.0;
    for (const auto& m : arm.lumas) {
        maxMean = std::max(maxMean, cv::mean(m)[0]);
        maxNoise = std::max(maxNoise, rtgiSpatialNoise(m));
    }
    const bool ok = maxMean > 0.0 && maxNoise > 0.0;
    r.print("  G6 画面非退化（臂 %s）：max meanLuma = %s｜max spatialNoise = %s … %s\n", name,
        rtgiMotionNum(maxMean).c_str(), rtgiMotionNum(maxNoise).c_str(),
        ok ? okText(true)
           : "**FAIL：附件全黑/全平 = 本批没有几何可测，0.0000 不是「噪声为零」**");
    if (ok)
        return true;
    const long mid = static_cast<long>(anchor) + static_cast<long>(burst) / 2;
    if (stim.kind == RtgiMotionStimulus::Yaw) {
        const double yawDeg = stim.yawRadPerFrame * kRtgiMotionRad2Deg;
        const auto hint = rtgiWholeTurnFrame(yawDeg, mid);
        r.print("      归因：`frame_yaw` = 基准 + %s°/帧 × 帧号（零 RPC 写入 ⟹ 基准 = 启动机位，"
                "不重定基）⟹ 中点帧 %ld 已累计 %s°。把锚点放到**整圈**上朝向就回到启动机位："
                "--warm %ld（帧 %ld，与整圈差 %s°）\n",
            rtgiMotionNum(yawDeg, 6).c_str(), mid, rtgiMotionNum(static_cast<double>(mid) * yawDeg, 4).c_str(),
            hint.frame - static_cast<long>(kBurstAnchorBase), hint.frame,
            rtgiMotionNum(hint.residualDeg, 4).c_str());
    }
    else {
        r.print("      归因：`frame_dolly` = 每帧量 × 帧号，**角度有周期而位移没有「整圈」可回**"
                " ⟹ 到中点帧 %ld 已沿视线走过 %s m（= %ld × %s m/帧）。Bistro 世界包围球半径 ≈1.17 m"
                " ⟹ 走过这个量级就是穿过几何（画面退化成「没画面」而不是「有噪声」）。正解 = 调小"
                " **|--dolly|** 或 **--warm**，把锚点处的累计位移压回场景尺度以内；每帧激励本身"
                "不用动（G1 判的就是它）\n",
            mid, rtgiMotionNum(static_cast<double>(mid) * stim.dollyMeterPerFrame, 4).c_str(), mid,
            rtgiMotionNum(stim.dollyMeterPerFrame, 8).c_str());
    }
    return ok;
}

}  // namespace

bool runRtgiMotionGuards(RtgiMotionReport& r, const RtgiMotionArm& a, const RtgiMotionArm& b,
    const RtgiMotionStimulusSpec& stim, const RtgiMotionCapture& capture, uint32_t anchor,
    uint32_t burst, bool aaMode, const RtgiMotionAbSummary& ab)
{
    r.print("\n── 仪器守卫（激励 = %s｜采集面 = %s｜尾 = %s）──\n",
        stim.kind == RtgiMotionStimulus::Yaw ? "偏航 frame_yaw" : "推拉 frame_dolly",
        rtgiFaceLabel(capture.attachment).c_str(), capture.tailName());
    bool ok = true;
    ok = guardStimulus(r, "A", a, stim) && ok;
    ok = guardStimulus(r, "B", b, stim) && ok;
    ok = guardChainPresent(r, "A", a, capture) && ok;
    ok = guardChainPresent(r, "B", b, capture) && ok;
    const bool aligned = guardAlignment(r, a, b, stim, anchor, burst);
    ok = aligned && ok;
    ok = guardClean(r, a, b) && ok;
    ok = guardNonDegenerate(r, "A", a, stim, anchor, burst) && ok;
    ok = guardNonDegenerate(r, "B", b, stim, anchor, burst) && ok;
    if (aaMode)
        ok = guardDeterminism(r, a, b, aligned, ab) && ok;
    r.print("  结论：%s。本量具**只出数**——A/B 谁好谁坏由读表的人结合守卫结论判断，"
            "命令本身不设画质线。\n",
        ok ? "守卫全绿，读数可用" : "**守卫红，本批读数不可用**（先修仪器再谈数）");
    return ok;
}

}  // namespace RGL::imgqa
