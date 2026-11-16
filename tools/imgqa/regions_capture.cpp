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
// 是不是请求的那一帧、六件附件齐不齐，全靠人看）。本命令把它变成仓库里的一条命令，采集路径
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
//   3. **附件按 manifest 的名字认，不按位置猜**（`readFrameManifest` / `frameAttachment`，与
//      `--labels` 共用同一份读法）。六件**必须齐**：缺哪一枚就点名它，并说清它依赖哪枚门。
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

#include "imgqa.h"
#include "readback.h"  // ReadbackBundle（imgqa.h 只前置声明；回包类型住定义处）
#include "region_table.h"
#include "regions_pose.h"

import raw_image;  // kRawReadbackAttachments（固定三项名单的唯一来源，不按位置抄字面量）

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

/// 发 `/readback` 前留给「请求送达 + drain + 结算」的帧数余量。本机 headless 实时 RTGI 下一次
/// roundtrip 实测 2–6 帧（写 6 件 .bin + 6 张 PNG 的耗时落在结算帧里），16 帧 = 一倍余量。
constexpr uint32_t kReadbackLeadFrames = 16;

/// 落帧允许**晚于**请求帧号多少帧（超过 = 抛，见文件头口径 2）。
constexpr uint32_t kReadbackLandingSlackFrames = 64;

/// 「结算帧早于请求帧号」时最多重采几次（每次至少推进 1 帧 ⟹ 这枚就是 lead 余量的下界）。
constexpr int kReadbackAttempts = 12;

/// `--capture` 要点名的 debug 附件 = 阶梯表的三枚（`rtgi_fixed2` / `rtgi_nrd_*` 只有
/// `restir` / `nrd_*` 门开才在图里，而本仪器钉的是**交付档**，不点它们）。
std::vector<std::string> requestedAttachments()
{
    std::vector<std::string> names;
    for (const auto& tier : regionDefaultLadder())
        names.push_back(tier.name);
    return names;
}

/// 必产物的全清单 = 固定三项（`kRawReadbackAttachments`）+ 阶梯三枚。
std::vector<std::string> requiredAttachmentNames()
{
    std::vector<std::string> names;
    for (const auto name : RGL::kRawReadbackAttachments)
        names.push_back(std::string(name));
    for (const auto& name : requestedAttachments())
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

/// 采一帧：反复发 `/readback` 直到结算帧 ≥ 目标，再做落帧守卫与六件附件对账。
/// @return 引擎回显的落帧
uint32_t captureOneFrame(Engine& eng, const fs::path& dir, uint32_t target)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        throw std::runtime_error("建帧目录失败: " + dir.string() + "（" + ec.message() + "）");
    waitNearFrame(eng, target);
    ReadbackBundle bundle;
    const std::string dirText = dir.string();
    for (int attempt = 0; attempt < kReadbackAttempts; ++attempt) {
        bundle = eng.readback(dirText, "raw_", requestedAttachments());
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
    for (const auto& name : requiredAttachmentNames())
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

}  // namespace

int runRegionsCapture(const Args& args, const RegionPose& pose, const std::string& configDir)
{
    const std::vector<uint32_t> frames = parseFrameList(args.get("--frames"));
    std::string tag = args.get("--tag");
    if (tag.empty())
        tag = pose.tagHint;
    const std::string outRoot = regionPathUnderRoot(args.get("--out"));
    const fs::path poseDir = fs::path(outRoot) / tag;
    const std::string profileDir = projectRoot() + "/build/imgqa_regions_capture/" + tag;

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
    std::printf("  ｜点名的 debug 附件：");
    const std::vector<std::string> wanted = requestedAttachments();
    for (size_t i = 0; i < wanted.size(); ++i)
        std::printf("%s%s", i == 0 ? "" : " ", wanted[i].c_str());
    std::printf("\n  产物 → %s/frame<N>/{manifest.json, raw_*.bin, raw_*.png}\n",
        poseDir.string().c_str());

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

    // 台账把「本次实际写进配置的 TAA 裁剪档」记下来：`--clip 0` 时 scene.lua 里**没有**这个键
    // ⟹ 引擎默认 0（门关），而交付配置写的是另一档（makeProfile 会当场出声）——读数属于哪一态
    // 只能靠这行说清，不然表本身看不出来。
    std::string log = "imgqa regions --capture\n  tag = " + tag + "\n  pose = " + pose.source
        + "\n  config = " + configDir + " (+rtgi.enabled,+rtgi.realtime)"
        + "\n  taa.clip_mode = " + std::string(o.taaClipMode == 0.0 ? "（不写键 = 引擎默认 0 = 门关硬盒）" : std::to_string(o.taaClipMode))
        + " ｜ taa.clip_soft = " + std::to_string(o.taaClipSoft) + "\n";
    int rc = 0;
    try {
        Engine eng(profileDir);  // 端口 8788；构造内的 pgrep 单实例守卫 = 「起跑前查残留」
        requireEchoedPose(eng.setCameraEcho(
            Engine::Camera { pose.position, pose.target, pose.fovDegrees }), pose,
            "regions --capture");
        for (const uint32_t f : frames) {
            const fs::path dir = poseDir / ("frame" + std::to_string(f));
            const uint32_t landed = captureOneFrame(eng, dir, f);
            log += "  frame" + std::to_string(f) + " -> landed " + std::to_string(landed) + "\n";
        }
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
