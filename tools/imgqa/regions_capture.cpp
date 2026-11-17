//
// regions_capture.cpp —— `imgqa regions --capture`：按指定位姿起引擎，把**三级阶梯要的原始
// 附件**按既有臂目录的格式落到 `<out>/<tag>/frame<N>/`。
//
// ## 这台仪器补的是哪一格
//
// `--labels`（`regions_measure.cpp`）要在「材质类 × 距离带」的区域上量 DCR / 块 std / 火点，
// 吃的是 `raw_rtgi_fixed.bin` / `raw_rtgi_diffuse.bin` / `raw_rtgi_diffuse_full.bin` 再加一份
// 几何（`raw_gbuffer_position.bin`，用于距离带）。这三枚浮点附件此前**只有** /tmp 里的一次性
// Python 能采（`p0_raw/run_arms.py`：自己 fork 引擎、自己拼 RPC、自己 stage 配置）——仓库里
// 没有第二份能跑，每批重写一遍，而重写的那份没有任何闸门（引擎日志里有没有 `[error]`、落帧
// 是不是请求的那一帧、点名的附件齐不齐，全靠人看）。本命令把它变成仓库里的一条命令，采集路径
// **照抄既有件**：`makeProfile`（交付配置副本 + 例外门）+ `Engine`（RPC 客户端）+
// `Engine::readback(dir, prefix, attachments)`（同一根 `/readback` 线，**没有**另写一套 RPC）。
//
// ## 三条承重口径
//
//   1. **配置 = 交付配置副本 + 第 11/12 枚例外门**（`rtgi.enabled` / `rtgi.realtime`）。
//      这两枚是「被测对象在场」的前提（门关 ⟹ 图里根本没有 `rtgi_*` 附件，`/readback` 当场 404
//      点名），不是调参：其余一切**不动**（夜景档 / 合成绿 / 升频 / 其余例外门全不开）。
//      🔴 门开而无交付配置目录 = `makeProfile` 直接抛（既有纪律）。
//   2. **帧号 = 引擎进程的绝对帧号；目录名 `frame<N>` 读作「N 帧时域历史的采样点」，真实落帧
//      另记两处**（本目录 `manifest.json` 的 `frame` 字段 = 引擎回显，以及 `capture.txt` 台账）。
//      为什么不能像 `/shotburst` 那样钉死：`/readback` 没有 `start_frame` 闸门（登记一次、下个
//      帧边界结算），落帧是实况值。所以本命令的做法是「等到位姿稳定 + 帧计数进入 lead 帧内 →
//      发请求 → 吃回显」，再用两条守卫兜住：落帧**不得早于**请求帧号（历史不足）、**不得晚于**
//      请求帧号 + `kReadbackLandingSlackFrames`（晚到这个程度，`frame<N>` 这个名字就不再是它
//      自己）。两条都抛，不静默改目录名、不改口径。
//      ⚠ 为什么值得较真：`rtgi_trace` 的样本序列 = `frameIndex * kRaysPerPixel + slot` 的纯函数
//      （帧号 = 采样相位），而 `frame64` vs `frame256` 这两格要的是**历史深度**之差；落帧漂到
//      几百帧以外就把「短历史 vs 长历史」读成「长历史 vs 更长历史」。
//   3. **`--delivery-shot <帧号>`：在同一个进程里、同一个锚点上补采一张交付外观 PNG**（`/shotburst`
//      无附件 = 用户真正看到的画面，而不是任何一枚 debug 附件）。判「糊不糊 / 噪不噪」需要它：
//      区域裁剪图此前只吃 `raw_rtgi_diffuse_full.png`（GI 附件的 log2 可视化），那是一张**去噪中间
//      面**，拿它判最终画面的观感，用户实跑的反馈就是「看不出好不好」。
//      时序：该帧的采集顺序 = 「先 `shotBurstAt` 钉死锚点出交付图 → 再发 `/readback`」，两者同属
//      这一次静态收敛。⚠ 但交付图落在**锚点帧**（闸门兑现），附件落在 manifest 的实况帧（burst
//      自己要烧 ~10 帧）⟹ 两个帧号分别进 `delivery/delivery.json` 与 `frame<N>/manifest.json`，
//      本文件不许把它们说成同一帧。
//   4. **附件按 manifest 的名字认，不按位置猜**（`readFrameManifest` / `frameAttachment`，与
//      `--labels` 共用同一份读法）。点名的每一枚都**必须齐**：缺哪一枚就点名它，并说清它依赖哪枚门。
//
// ## 缝
//
// 本 TU = 生命周期（起进程 → 逐帧采集 → 校验 → 落台账）。位姿与回显对账在 `regions_pose.cpp`
// （三个动作共用）；档位表（哪三枚附件、各自半径与网格）在 `region_table.h::regionDefaultLadder`
// （采集与出表共用，采集侧照它点名附件）；路径展开 / `--frames` / manifest 读法在
// `regions_instrument.cpp`。
//
#include "regions_instrument.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "imgqa.h"
#include "readback.h"  // ReadbackBundle（imgqa.h 只前置声明；回包类型住定义处）
#include "region_table.h"
#include "regions_pose.h"

import raw_image;  // kRawReadbackAttachments（固定三项名单的唯一来源，不按位置抄字面量）

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

/// 发 `/readback` 前留给「请求送达 + drain + 结算」的帧数余量。本机 headless 实时 RTGI 下一次
/// roundtrip 实测 2–6 帧（默认六件 = 写 6 件 .bin + 6 张 PNG 的耗时落在结算帧里；`--attachments`
/// 每追加一枚再加一份落盘量），16 帧 = 一倍余量。
constexpr uint32_t kReadbackLeadFrames = 16;

/// 落帧允许**晚于**请求帧号多少帧（超过 = 抛，见文件头口径 2）。
constexpr uint32_t kReadbackLandingSlackFrames = 64;

/// 「结算帧早于请求帧号」时最多重采几次（每次至少推进 1 帧 ⟹ 这枚就是 lead 余量的下界）。
constexpr int kReadbackAttempts = 12;

// 名单装配本身在 `regions_instrument.cpp`（`planCaptureAttachments`）——静态腿与 motion 腿**共用
// 同一份逻辑**，理由与三条判据（点名的缺 = 抛 / 默认档缺 = 响亮跳过 / 格式与登记表对账）在那边
// 的文件头。本 TU 只负责「什么时候问引擎」与「把结果说给人看」。

/// 必产物的全清单 = 固定三项（`kRawReadbackAttachments`）+ **实际请求**的每一枚（缺哪枚抛哪枚）。
/// 🔴 吃的是 plan 而不是「意图」：默认档里被跳过的那枚（该臂图里没有）不该要求它落盘，而点名过
/// 的早在 planner 里抛了 —— 这两件事分开，才会有「缺一枚就在这里抛」仍然是句硬话。
std::vector<std::string> requiredAttachmentNames(const AttachmentPlan& plan)
{
    std::vector<std::string> names;
    for (const auto name : RGL::kRawReadbackAttachments)
        names.push_back(std::string(name));
    for (const auto& name : plan.requested)
        names.push_back(name);
    return names;
}

/// 等到位姿稳定、且帧计数进入目标的 lead 帧内（**不**发请求）。
/// 已越过目标不在这里抛：`/readback` 的落帧本来就是实况值，交给落帧守卫判（口径 2）。
void waitNearFrame(Engine& eng, uint32_t target)
{
    const uint32_t waitTo = target > kReadbackLeadFrames ? target - kReadbackLeadFrames : 0u;
    if (eng.frameCount() < waitTo)
        eng.advanceToFrame(waitTo);
}

/**
 * `--delivery-shot`：在**绝对帧号** `anchor` 上出一张交付外观 PNG（无附件 = 走引擎正常的
 * `/shotburst` 截图路）。返回落盘路径；`anchor == 0` = 没要这一张（返回空路径，不发请求）。
 * 锚点的三道闸门全在 `Engine::shotBurstAt` 里（预检 / 409 / 回显自证），本函数不绕过。
 */
fs::path captureDeliveryShot(Engine& eng, const fs::path& dir, uint32_t anchor)
{
    if (anchor == 0u)
        return {};
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        throw std::runtime_error("建交付外观目录失败: " + dir.string() + "（" + ec.message() + "）");
    const auto files = eng.shotBurstAt(dir.string(), 1, anchor, "bt_", "");
    if (files.size() != 1)
        throw std::runtime_error("--delivery-shot：/shotburst 没交回交付帧（请求锚点 "
            + std::to_string(anchor) + "）");
    std::printf("    delivery  → 锚点第 %llu 帧（无附件 = 交付外观）→ %s\n",
        static_cast<unsigned long long>(anchor), files.at(0).c_str());
    return files.at(0);
}

/// 采一帧：反复发 `/readback` 直到结算帧 ≥ 目标，再做落帧守卫与「请求点名的附件全齐」对账。
/// @param plan 实际要发 `/readback` 的 debug 附件名单（图里没有的已被 planner 处理掉：
///             点名的抛、默认档响亮跳过）。到得了这里就说明它们都该在产物里，缺 = 引擎写盘坏。
/// @return 引擎回显的落帧
uint32_t captureOneFrame(Engine& eng, const fs::path& dir, uint32_t target,
    const AttachmentPlan& plan)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        throw std::runtime_error("建帧目录失败: " + dir.string() + "（" + ec.message() + "）");
    waitNearFrame(eng, target);
    ReadbackBundle bundle;
    const std::string dirText = dir.string();
    for (int attempt = 0; attempt < kReadbackAttempts; ++attempt) {
        bundle = eng.readback(dirText, "raw_", plan.requested);
        if (bundle.frame >= target)
            break;
    }
    if (bundle.frame < target)
        throw std::runtime_error("帧目录 " + dirText + "：重采 "
            + std::to_string(kReadbackAttempts) + " 次仍落在第 " + std::to_string(bundle.frame)
            + " 帧 < 请求的 " + std::to_string(target) + " —— 时域历史不足，这一格不是「第 N 帧」"
              "的读数（要么机位没落上，要么引擎比预想慢）");
    if (bundle.frame > target + kReadbackLandingSlackFrames)
        throw std::runtime_error("帧目录 " + dirText + "：落帧第 " + std::to_string(bundle.frame)
            + " 帧 > 请求 " + std::to_string(target) + " + "
            + std::to_string(kReadbackLandingSlackFrames) + " 帧余量 —— 目录名与实际帧号差到这个"
              "程度，`frame<N>` 就不再是它自己了（宁可不采，见文件头口径 2）");
    const FrameManifest m = readFrameManifest(dirText);
    for (const auto& name : requiredAttachmentNames(plan))
        (void)frameAttachment(dirText, m, name);  // 缺一枚就在这里抛，文案点名门与实到清单
    if (m.frame != static_cast<int64_t>(bundle.frame))
        throw std::runtime_error("帧目录 " + dirText + "：回包 frame "
            + std::to_string(bundle.frame) + " ≠ manifest frame " + std::to_string(m.frame)
            + " —— 同一张回包里的两处帧号不一致，产物不可信");
    std::printf("    frame%-5u → 落帧 %llu（+%llu）｜附件 %zu 件齐 ｜ renderOrigin(%.6f,%.6f,%.6f)"
                " camera(%.6f,%.6f,%.6f)\n",
        target, static_cast<unsigned long long>(bundle.frame),
        static_cast<unsigned long long>(bundle.frame - target), m.names.size(),
        m.renderOrigin[0], m.renderOrigin[1], m.renderOrigin[2], m.cameraPosition[0],
        m.cameraPosition[1], m.cameraPosition[2]);
    return bundle.frame;
}

/**
 * 交付外观那一格的**回执**（`<arm>/delivery/delivery.json`）：帧号、文件、以及"两个帧号不是一回事"
 * 的那句提醒。为什么单拎出来：它与附件目录是两个产物（附件没了 = 没有数；回执没了 = 数还在、
 * 只是没有那张给人看的图），而且出表侧读的就是它 —— 没有这个文件，`--labels` 那一条腿就只能写
 * `beauty.whyNot`，写不出图。
 */
void writeDeliveryReceipt(const fs::path& poseDir, const std::string& tag, uint32_t deliveryFrame,
    const fs::path& file, const std::vector<uint32_t>& frames)
{
    nlohmann::json rec { { "version", 1 }, { "kind", "regions-delivery-shot" }, { "tag", tag },
        { "anchor_frame", deliveryFrame }, { "file", file.string() },
        { "attachmentFrames", nlohmann::json::array() } };
    for (const uint32_t f : frames)
        rec["attachmentFrames"].push_back(f);
    rec["note"] = "交付外观落在 anchor_frame（/shotburst 的绝对锚 = 闸门兑现），"
        "而判据附件落在 frame<N>/manifest.json 的 frame（/readback 没有闸门，落帧是实况值、"
        "且要等这次 burst 烧掉的 ~10 帧）—— 两个帧号各说各的，读图时别当同一帧";
    const fs::path path = poseDir / "delivery" / "delivery.json";
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        throw std::runtime_error("写交付外观回执失败: " + path.string());
    out << rec.dump(2) << "\n";
    if (!out)
        throw std::runtime_error("写交付外观回执行中途失败: " + path.string());
}

/// 「这次跑的是什么」打给人看：机位 / 配置 / 帧号 / 点名的 debug 附件 / 产物落点。
/// 为什么单拎出来（而不是继续往编排函数里加行）：它与下面的台账头**读者不同**（人眼扫一眼 vs
/// 后回复盘时逐行比对）、排版也不同（全角对齐 vs 键值行）。两块文本都留在 `runRegionsCapture`
/// 里 = 复杂度全记在编排函数头上——`--attachments` 那一档本来就把认知复杂度顶过 15 的线了。
void printCaptureHeader(const std::string& tag, const RegionPose& pose,
    const std::string& configDir, const std::vector<uint32_t>& frames,
    const std::vector<std::string>& tiers, const std::vector<std::string>& extra,
    const fs::path& poseDir)
{
    std::printf("\n── 采集 · 机位 %s（位姿来源 %s｜manifest 帧号 %lld）────────\n", tag.c_str(),
        pose.source.c_str(), static_cast<long long>(pose.frame));
    std::printf("  pos(%.6f,%.6f,%.6f) target(%.6f,%.6f,%.6f) fov %.4f°\n", pose.position[0],
        pose.position[1], pose.position[2], pose.target[0], pose.target[1], pose.target[2],
        pose.fovDegrees);
    std::printf("  配置 %s（交付副本 + `rtgi.enabled` / `rtgi.realtime` 两枚门，其余一律不动）\n",
        configDir.c_str());
    std::printf("  帧号 %zu 个：", frames.size());
    for (size_t i = 0; i < frames.size(); ++i)
        std::printf("%s%u", i == 0 ? "" : ", ", frames[i]);
    // 名单在这里**只报意图**（此刻还没问引擎，「图里到底有什么」是下一段的事）；实际请求集与
    // 跳过项由 printAttachmentPlan 在拿到 /state 之后打，两处都在 stdout 上，读者拿得到全貌。
    std::printf("  ｜档位名单：%s ｜ --attachments 点名追加：%s\n",
        tiers.empty() ? "默认阶梯三枚（rtgi_fixed rtgi_diffuse rtgi_diffuse_full）"
                      : joinNames(tiers, ' ').c_str(),
        extra.empty() ? "（无）" : joinNames(extra, ' ').c_str());
    std::printf("  产物 → %s/frame<N>/{manifest.json, raw_*.bin, raw_*.png}\n",
        poseDir.string().c_str());
}

/// 把 plan 说给人看：实际请求集 + **被跳过的默认档**（缺档必须响，不许静默少采）。
/// 为什么单独一个函数：静态腿与 motion 腿都要打，而两处各写一遍文案迟早一处只打「打了什么」
/// 不打「跳过了什么」——那正是本批要修的洞的另一种形态。
void printAttachmentPlan(const AttachmentPlan& plan, const std::vector<GraphAttachmentInfo>& graph)
{
    std::printf("  编译图里有 %zu 枚附件｜实际请求 debug 附件 %zu 枚：%s\n", graph.size(),
        plan.requested.size(), joinNames(plan.requested, ' ').c_str());
    if (plan.skippedDefault.empty())
        return;
    std::printf("  ⚠ 默认档里有 %zu 枚**不在本臂的编译图里**，已跳过：%s\n",
        plan.skippedDefault.size(), joinNames(plan.skippedDefault, ' ').c_str());
    std::printf("     ⟹ 这一臂的阶梯比默认少这些级（出表时 `--tiers` 要给同一份名单，否则那一档"
                "在表侧会点名「没采过」）。这是该臂的正常形态，不是故障：`nrd_external` 没有"
                "à-trous 的 `rtgi_diffuse`，对照臂没有 ReSTIR 的 `rtgi_fixed`。\n");
}

/// `capture.txt` 的键值头。台账是「这批读数属于哪一态」的唯一凭据：`--clip 0` 时 scene.lua 里
/// **没有** `taa.clip_mode` 这个键（= 引擎默认 0 = 门关硬盒），表本身看不出来，只能靠这行说清。
/// ⚠ 名单这一格写的是**实际请求集**与**被跳过的默认档**（不是「用户敲了什么」）：跨臂复现时
/// 「这条臂少采了一枚」必须能从台账读出来，而 stdout 是会滚过去的。
std::string captureLedgerHeader(const std::string& tag, const RegionPose& pose,
    const std::string& configDir, double clipMode, double clipSoft, const AttachmentPlan& plan)
{
    const std::string attached = "固定三项 + " + joinNames(plan.requested, ',')
        + (plan.skippedDefault.empty()
               ? std::string()
               : "（跳过：图里没有 " + joinNames(plan.skippedDefault, ',') + "）");
    return "imgqa regions --capture\n  tag = " + tag + "\n  pose = " + pose.source
        + "\n  config = " + configDir + " (+rtgi.enabled,+rtgi.realtime)"
        + "\n  attachments = " + attached
        + "\n  taa.clip_mode = "
        + std::string(clipMode == 0.0 ? "（不写键 = 引擎默认 0 = 门关硬盒）" : std::to_string(clipMode))
        + " ｜ taa.clip_soft = " + std::to_string(clipSoft) + "\n";
}

/// 一个引擎进程里的全部采集：逐帧（必要时先钉交付锚点）→ 附件 → 回执。
/// 拆出来是为了让 `runRegionsCapture` 只管「profile + 台账 + 退出码」这一层（认知复杂度护栏）。
void captureArmFrames(Engine& eng, const fs::path& poseDir, const std::string& tag,
    const std::vector<uint32_t>& frames, uint32_t deliveryFrame, const AttachmentPlan& plan,
    std::string& log)
{
    fs::path deliveryFile;
    for (const uint32_t f : frames) {
        // 同一帧上先钉锚点出交付图、再发 /readback（顺序反了锚点就已被 readback 的等待推过）
        if (deliveryFrame == f && deliveryFile.empty())
            deliveryFile = captureDeliveryShot(eng, poseDir / "delivery", f);
        const uint32_t landed = captureOneFrame(eng, poseDir / ("frame" + std::to_string(f)), f, plan);
        log += "  frame" + std::to_string(f) + " -> landed " + std::to_string(landed) + "\n";
    }
    if (deliveryFrame == 0u)
        return;
    if (deliveryFile.empty()) {
        std::string want;
        for (const uint32_t f : frames)
            want += (want.empty() ? "" : ",") + std::to_string(f);
        throw std::runtime_error("--delivery-shot 给了帧号 " + std::to_string(deliveryFrame)
            + "，但它不在 --frames（" + want
            + "）里 ⟹ 没有那一次收敛可以挂这张交付图。要么把帧号加进 --frames，要么别要这张图");
    }
    writeDeliveryReceipt(poseDir, tag, deliveryFrame, deliveryFile, frames);
    log += "  delivery shot -> anchor " + std::to_string(deliveryFrame) + " "
        + deliveryFile.string() + "\n";
}

}  // namespace

int runRegionsCapture(const Args& args, const RegionPose& pose, const std::string& configDir)
{
    const std::vector<uint32_t> frames = parseFrameList(args.get("--frames"));
    // 名字清单的拼法只有一份（`parseNameList`，与 `--tiers` 共用）；重名不在这里查：
    // 引擎侧 400 已点名那一项，在这边再写一份判据 = 第二份真相。
    const std::vector<std::string> extra =
        parseNameList(args.get("--attachments"), "--attachments", true);
    // `--tiers` 在采集侧也吃：必请求集 = 这份名单（空 = 默认阶梯三枚）。这不是「多开一个旋钮」，
    // 是让采集的必请求集与出表的档位名单**同源**——否则外部臂永远采不出来（工具洞 2）。
    const std::vector<std::string> tierNames =
        parseNameList(args.get("--tiers"), "--tiers", true);
    const double deliveryWant = args.number("--delivery-shot");
    if (deliveryWant < 0.0 || deliveryWant > 1e9)
        throw std::runtime_error("--delivery-shot 得是 ≥0 的帧号（0 = 不采）");
    const uint32_t deliveryFrame = static_cast<uint32_t>(deliveryWant);
    std::string tag = args.get("--tag");
    if (tag.empty())
        tag = pose.tagHint;
    const std::string outRoot = regionPathUnderRoot(args.get("--out"));
    const fs::path poseDir = fs::path(outRoot) / tag;
    const std::string profileDir = projectRoot() + "/build/imgqa_regions_capture/" + tag;

    printCaptureHeader(tag, pose, configDir, frames, tierNames, extra, poseDir);

    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：产物长在交付配置上，不是合成绿
    o.overrideRtgiEnabled = true;     // 第 11 枚例外门：这次采的就是实时 GI 链
    o.overrideRtgiRealtime = true;    // 第 12 枚：附件来自实时链，不是探针 bake
    o.taaClipMode = args.number("--clip");      // 0 = 不写键 ⟹ makeProfile 出声（见 --clip 的说明）
    o.taaClipSoft = args.number("--clip-soft");
    o.hasCamera = true;               // 机位从第 1 帧就对上（RPC 之前那几帧会进历史）
    o.cameraPosition = pose.position;
    o.cameraTarget = pose.target;
    o.cameraFov = pose.fovDegrees;
    makeProfile(profileDir, o);

    std::string log;  // 台账头在下面按 plan 现拼（plan 要问引擎，引擎在 try 里才起得来）
    int rc = 0;
    try {
        Engine eng(profileDir);  // 端口 8788；构造内的 pgrep 单实例守卫 = 「起跑前查残留」
        requireEchoedPose(eng.setCameraEcho(
            Engine::Camera { pose.position, pose.target, pose.fovDegrees }), pose,
            "regions --capture");
        // 名单装配 = 问过引擎再定（「图里到底有哪些附件」的权威是 `/state` 的 capabilities 段，
        // 不是本文件里的任何一份名单）。它失败要**在采之前**响，不要采一半才说少一枚。
        const std::vector<GraphAttachmentInfo> graph = parseStateAttachments(eng.stateRaw());
        const AttachmentPlan plan = planCaptureAttachments(tierNames, extra, graph);
        printAttachmentPlan(plan, graph);
        log = captureLedgerHeader(tag, pose, configDir, o.taaClipMode, o.taaClipSoft, plan);
        captureArmFrames(eng, poseDir, tag, frames, deliveryFrame, plan, log);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "  [采集失败] %s\n", e.what());
        log += std::string("  FAILED: ") + e.what() + "\n";
        rc = 3;
    }
    std::error_code ec;
    fs::create_directories(poseDir, ec);
    std::ofstream out(poseDir / "capture.txt", std::ios::binary | std::ios::trunc);
    out << log;
    if (!out)
        return 3;
    std::printf("  台账 → %s\n", (poseDir / "capture.txt").string().c_str());
    return rc;
}

}  // namespace RGL::imgqa
