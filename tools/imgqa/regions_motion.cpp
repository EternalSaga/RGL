//
// regions_motion.cpp —— `imgqa regions --capture --motion dolly`：在指定位姿上跑**往返推拉**
// 阶梯，逐行取 `raw_rtgi_diffuse_full.bin`（线性辐亮度域）——**三列唯一的原料**（滞后比 / 运动中的
// DCR / 运动中的火点同一量纲，口径 → `region_motion.h`）。
//
// 每行仍然另外发一次 `/shotburst` 拿 PNG，但它**不参与任何判定**：这条阶梯的 dwell（「这一行有几帧
// 历史」）只有 `/shotburst` 的 `start_frame` 闸门会兑现，`/readback` 没有闸门 ⟹ 没有这次调用，
// 「同档位两条腿各有 8 帧历史」这件事就只能靠注释说。所以它留在采集路径上、路径记进 `rows.json`
// （`png_role` 写明它是锚点兑现物），而字节域那把尺子在这台量具上**已经没有调用点**。
//
// ## 机制照抄谁（一条都不自立）
//
// 阶梯 / 位移 / 锚点表 / 滞后比全部吃 `rtgi_dolly_metric.{h,cpp}` 的既有件：
//   · `motionLadder(hops, true)` → `rtgiDollyLadder`：进场 `0..hops` + 出场 `hops−1..0`；
//   · `rtgiDollyDistance(i, step)` = `i * step`（**乘**出来，不是累加 ⟹ 同一档位两条腿的位姿
//     逐位相同，那里的差才是纯时域量）；
//   · `rtgiDollyPose(BistroCam, dist)` = 沿 `normalize(target − position)` **同步平移** position
//     与 target ⟹ yaw/pitch/fov 逐位不变（只平移不转，`rtgi-dolly` 的 G1 同一条）；
//   · `rtgiDollySchedule(firstAnchor, ladder, dwell, stride)` = 绝对帧锚表（非法参数当场抛）。
// 采集路径与静态腿同一条：`makeProfile`（交付副本 + rtgi 两枚门）+ `Engine` + `shotBurstAt`
// （PNG，绝对锚兑现）+ `Engine::readback(..., attachments)`（线性 .bin，同一根 `/readback` 线）。
//
// ## 三条承重口径
//
//   1. **默认步长 = 「全帧高 1 像素当量的世界距离」× 0.5**，且这个换算**复用**
//      `rtgiHopPixels(1.0, depth, heightPx, fov)` 自己（它给的是「1 世界单位 = 多少像素」，
//      取倒数就是「1 像素 = 多少世界单位」）。帧高与视野不是命令行抄来的：帧高问 `GET /state`
//      的 `render.renderHeight`（引擎报的现场值），fov 问 manifest 的位姿。`--step` 显式给值时
//      照用给的值并在 JSON 里标 `step_auto = false`。
//   2. **每行的两个落帧不是同一帧**，且都逐行落盘：PNG 的落帧 = 请求的绝对锚（引擎闸门兑现，
//      锚被吃掉就**当场抛**，不后移）；`.bin` 的落帧 = `/readback` 的实况回显（那端点没有
//      `start_frame` 闸门，见 `regions_capture.cpp` 头注口径 2）。同一档位、同一位姿、同一条
//      时域链，只是多累积几帧。两个帧号都进 `rows.json`，不假装它们是一件事。
//      🔴 换到线性域之后，**判据全部吃 `.bin`**（列①的滞后比也一样，见 `region_motion.h`）⟹
//      三列读的是「同一位姿、历史比锚点多几帧」那一组帧，而不是 PNG 那一组。这件事表里看得见：
//      JSON 逐行给 `anchor_frame` 与 `readback_frame`。
//   3. **`/readback` 的固定三项 `.bin` 在 dolly 行里是纯冗余**（距离带与区域 id 的几何一律取自
//      静态那一跑，见 `regions_motion_measure.cpp` 头注口径 3），而它们是 19 MB/行 × 33 行
//      × 两臂 ≈ 1.3 GB——全落在 tmpfs（= RAM）上。所以每行落盘后**删掉这三枚 `.bin`**，并把
//      删了什么、多少字节、为什么写进 `rows.json` 的 `pruned` 字段。
//      🔴 这不是「产物不完整」：`manifest.json` 原样保留（它描述的是**捕获时**在场的一切），
//      盘上现状以 `rows.json` 为权威。哪天 dolly 要按行量几何，先别删它。
//      同理 PNG：出表**不读它**（只读 `rows.json` 里记的两个帧号），所以跑完出表就可以连 PNG 与
//      逐行 `.bin` 一起清掉，留 `rows.json` + 结果 JSON 即可复现口径。
//
// ## 退出码
//   2 = 用法（hops/step 等参数非法）；3 = 跑挂（引擎失败 / 锚点被越过 / 附件不齐 / 落盘失败）。
//
#include "regions_instrument.h"

#include <sys/statvfs.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "imgqa.h"
#include "readback.h"
#include "region_motion.h"
#include "rtgi_dolly.h"  // kRtgiDollyPostMargin（锚点余量常量与 rtgi-dolly 同一枚）
#include "rtgi_dolly_metric.h"
#include "regions_pose.h"
#include "temporal_residual.h"  // BistroCam（`rtgiDollyPose` 的入参形态）

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

using nlohmann::json;

/// dolly 行要的附件 = 交付面一枚（三列**全部**吃它的线性像素）。
constexpr const char* kMotionAttachment = "rtgi_diffuse_full";

/// `/readback` 固定三项的 `.bin` 与它们的可视化 PNG（dolly 行里全部删掉，见文件头口径 3）。
/// 🔴 PNG 也删：本命令**没有一列**吃几何（距离带与区域 id 一律取静态那一跑），而这六件是
/// 每行几 MB 的 tmpfs 占用——实跑撞到过一次「跑到 row30 磁盘写满 ⟹ 引擎 500」，剩下的 30 行
/// 白采。交付面那一枚（`raw_rtgi_diffuse_full.bin` 与同名 PNG）**保留**：前者是三列的原料、
/// 后者是裁剪图的原料。
const char* const kPrunableFiles[] = { "raw_ao.bin", "raw_gbuffer_position.bin",
    "raw_gbuffer_normal.bin", "raw_ao.png", "raw_gbuffer_position.png", "raw_gbuffer_normal.png" };

/// 自动步长里的那枚系数（任务钦定「1 像素当量 × 0.5」）。
constexpr double kMotionStepFactor = 0.5;

/// 步长换算用的档位数下限（0 档没有运动 = 本命令无对象）。
constexpr int kMotionMinHops = 1;

[[noreturn]] void fail(const std::string& what)
{
    throw std::runtime_error("regions --capture --motion dolly：" + what);
}

/// `GET /state` 的渲染高度（引擎报的现场值；自动步长要用它把「1 像素」换成世界距离）。
double renderHeightOf(Engine& eng)
{
    const json s = json::parse(eng.stateRaw(), nullptr, false);
    if (s.is_discarded() || !s.is_object() || !s.contains("render")
        || !s["render"].contains("renderHeight"))
        fail("GET /state 里没有 render.renderHeight（帧高是自动步长的分母，拿不到就**不猜** 720）");
    return s["render"]["renderHeight"].get<double>();
}

/// 一行目录名（`row00`…`row32`）：零填充到 2 位，字典序 = 采集序。
std::string rowDirName(int slot)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "row%02d", slot);
    return buf;
}

/// 一行的采集计划（档位 + 腿 + 计划锚点 + dwell）。为什么是结构体而不是把六个值一个个传进去：
/// 「腿」这个事实必须与「档位」一起到达采集函数——第一版让采集函数按 `index < 0` 猜腿，
/// 而 `rtgiDollyLadder` 给的档位**永远是**非负的，于是采集侧一律当进场，全靠调用侧在返回后
/// 补一刀 `row.out = k > hops`（补漏了就整表错配，而数字看着仍是「残差」那种量级）。
struct RowPlan {
    int slot = 0;     ///< 全局采集序（= 打印序 = 目录名里的 NN）
    int index = 0;    ///< 阶梯档位 i（同 i ⟹ 同位姿）
    bool out = false; ///< 出场腿（阶梯后半段，同一个 i 再走一遍）
    double step = 0.0;      ///< 每档位移（世界单位）
    uint32_t anchor = 0;    ///< 计划绝对帧锚（可因「写入落帧」后移，绝不前移）
    uint32_t dwell = 0;     ///< 请求的最小历史帧数
};

/// 采一行：写位姿（回显对账）→ 绝对锚采一张 PNG（**只为兑现锚点**：`/shotburst` 是本阶梯唯一的
/// `start_frame` 闸门，没有它 dwell 就是注释）→ 同位姿再发一次 `/readback` 取线性附件（判据吃它）。
/// `prunedBytes` 累加本行删掉的固定三项 `.bin` 的**删除前**字节数（删完再问 = 恒 0，
/// 而 `rows.json` 里那一格是「这批省了多少 tmpfs」的唯一读数）。
MotionRow captureMotionRow(Engine& eng, const fs::path& root, const BistroCam& base,
    const RowPlan& plan, uint32_t prevAnchor, uint32_t& lastAnchor, int64_t& prunedBytes)
{
    MotionRow row;
    row.slot = plan.slot;
    row.index = plan.index;
    row.out = plan.out;
    row.dist = rtgiDollyDistance(plan.index, plan.step);
    const RtgiDollyPose pose = rtgiDollyPose(base, row.dist);
    const EngineCamPos echo
        = eng.setCameraEcho(Engine::Camera { pose.position, pose.target, pose.fov });
    requireEchoedPose(echo, RegionPose { pose.position, pose.target, pose.fov, "dolly", "dolly", -1 },
        "regions --capture --motion dolly");
    row.position = pose.position;
    row.target = pose.target;

    // 锚点只允许**后移**（写入落帧吃掉了计划锚点时），与 `rtgi_dolly.cpp::captureRow` 同一条；
    // 绝不压缩 dwell（= 改「这一行有几帧历史」= 换口径而表不变）。
    const uint32_t fWritten = eng.frameCount();
    uint32_t anchor = plan.anchor;
    const uint32_t minByWrite = fWritten + plan.dwell;
    const uint32_t minByPrev = prevAnchor != 0 ? prevAnchor + plan.dwell : 0;
    if (const uint32_t floorAnchor = std::max(minByWrite, minByPrev); anchor < floorAnchor)
        anchor = floorAnchor;
    row.dwell = anchor - fWritten;
    row.gap = prevAnchor != 0 ? anchor - prevAnchor : 0;
    row.anchor = anchor;
    lastAnchor = anchor;

    const fs::path dir = root / rowDirName(plan.slot);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        fail("建行目录失败: " + dir.string() + "（" + ec.message() + "）");
    const auto files
        = eng.shotBurstAt(dir.string(), 1, anchor, "dy_", kMotionAttachment);
    if (files.size() != 1)
        fail("/shotburst 第 " + std::to_string(plan.slot) + " 行没交回 PNG（滞后比没有原料）");
    row.dir = dir.string();
    row.png = files.at(0);

    const ReadbackBundle bundle = eng.readback(dir.string(), "raw_", { kMotionAttachment });
    row.readbackFrame = bundle.frame;
    const FrameManifest manifest = readFrameManifest(row.dir);
    row.bin = frameAttachment(row.dir, manifest, kMotionAttachment);
    // 删掉本命令不消费的固定三项 `.bin`（口径 3：几何一律取静态那一跑；19 MB/行落在 tmpfs 上）。
    for (const char* name : kPrunableFiles) {
        std::error_code sz;
        const fs::path p = fs::path(row.dir) / name;
        if (const auto bytes = fs::file_size(p, sz); !sz)
            prunedBytes += static_cast<int64_t>(bytes);
        fs::remove(p, sz);
    }
    return row;
}

/// `rows.json`：这一跑的账本（阶梯参数 + 每一行的位姿/位移/两个落帧 + 删了什么）。
/// 测量侧（`--labels --motion dolly`）读它来装配，**不再碰引擎**。
void writeLedger(const fs::path& path, const std::vector<MotionRow>& rows,
    const MotionProvenance& prov, int64_t prunedBytes, const std::string& tag)
{
    json doc {
        { "version", 1 },
        { "kind", "regions-dolly-ledger" },
        { "tag", tag },
        { "hops", prov.hops },
        { "step_m", prov.step },
        { "step_auto", prov.stepAuto },
        { "frame_height_px", prov.frameHeightPx },
        { "view_depth_m", prov.viewDepth },
        { "dwell_frames", prov.dwell },
        { "stride_frames", prov.stride },
        { "attachment", kMotionAttachment },
        { "png_role", "`png` 那一列只是绝对帧锚的兑现物（/shotburst 的 start_frame 闸门；/readback "
              "没有闸门 ⟹ 没有它「这一行有几帧历史」没人兑现）。出表**不读**它，跑完出表可连行目录"
              "一起清盘" },
        { "taa", json { { "clip_mode", prov.taaClipMode }, { "clip_soft", prov.taaClipSoft },
              { "note", "0 = 不写键 ⟹ 引擎默认 0（门关硬盒）；交付态要把交付配置里那一档传进来，"
                        "否则表里的数属于哪一态没人说得出" } } },
        { "pruned", json { { "files_per_row",
                      json { kPrunableFiles[0], kPrunableFiles[1], kPrunableFiles[2],
                          kPrunableFiles[3], kPrunableFiles[4], kPrunableFiles[5] } },
              { "bytes_total", prunedBytes },
              { "why", "dolly 行的判据不吃几何（距离带与区域 id 一律取静态那一跑），而这三枚 .bin"
                       " 是 19 MB/行 × 行数 × 两臂的 tmpfs 占用；PNG 全部保留，manifest 原样保留" } } },
        { "rows", json::array() },
    };
    for (const auto& r : rows) {
        doc["rows"].push_back(json {
            { "slot", r.slot },
            { "pose_index", r.index },
            { "leg", r.out ? "out" : "in" },
            { "dist_m", r.dist },
            { "anchor_frame", r.anchor },
            { "dwell_frames", r.dwell },
            { "gap_frames", r.gap },
            { "readback_frame", r.readbackFrame },
            { "position", json { r.position[0], r.position[1], r.position[2] } },
            { "target", json { r.target[0], r.target[1], r.target[2] } },
            { "dir", r.dir },
            { "png", r.png },
            { "bin", r.bin },
        });
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        fail("打不开 rows.json: " + path.string());
    out << doc.dump(2) << "\n";
    if (!out)
        fail("写 rows.json 中途失败: " + path.string());
}

/// 参数合法性（非法时回一段人读的说明，空串 = 通过）。
/// 抽出来的理由不是复杂度：这四条下界全是「静默改口径」的形态（dwell 太小 ⟹ 请求来不及在锚点
/// 前被 drain 到 ⟹ 那一行的历史帧数不是表上写的那个），文案必须与判据待在一起。
std::string motionArgsError(int hops, int dwell, int stride, int warm, double stepArg)
{
    if (hops >= kMotionMinHops && dwell >= int(kRtgiDollyPostMargin) && stride >= dwell + 2
        && warm >= 0 && stepArg >= 0.0)
        return {};
    char buf[512];
    std::snprintf(buf, sizeof buf,
        "参数不合法: --hops ≥ %d、--dwell ≥ %u（请求要赶在锚点之前被 drain 到）、"
        "--stride ≥ --dwell + 2（相邻锚点之间至少要留「写入落帧 + 两次往返」）、--warm ≥ 0、"
        "--step ≥ 0（0 = 用自动档「1 像素当量 × 0.5」）。收到 hops=%d dwell=%d stride=%d "
        "warm=%d step=%g\n",
        kMotionMinHops, kRtgiDollyPostMargin, hops, dwell, stride, warm, stepArg);
    return buf;
}

/// 落盘产物的文件系统还有多少可用字节（读不了 = 0，让调用侧按「不够」处理：宁可拒跑也别跑一半
/// 撞 ENOSPC —— 实跑撞到过一次：跑到 row30 写满 ⟹ 引擎 500，前面 29 行的机位与帧锚全部作废）。
[[nodiscard]] int64_t freeBytesUnder(const std::string& path)
{
    std::error_code ec;
    fs::path probe = fs::path(path);
    while (!fs::exists(probe, ec) && probe.has_parent_path() && probe != probe.parent_path())
        probe = probe.parent_path();
    struct statvfs vfs {};
    if (statvfs(probe.string().c_str(), &vfs) != 0)
        return 0;
    return static_cast<int64_t>(vfs.f_bavail) * static_cast<int64_t>(vfs.f_frsize);
}

/// 每行的落盘量级（`.bin` 交付面 + 两张 PNG，减去剪掉的固定三项）× 余量系数。
/// 只用来做**起跑前**的门，不进任何读数；写宽一点（20 MB/行）是因为同一 tmpfs 上还住着别的批次。
constexpr int64_t kMotionRowBytesBudget = 20LL << 20;

/// 每档位移：`--step` 给了就用；0 或负 ⟹ 自动档「全帧高 1 像素当量的世界距离 × 0.5」。
/// 「1 像素当量」不重新推导针孔公式，而是问既有件 `rtgiHopPixels`：它给「1 世界单位在帧高方向
/// 折多少像素」，取倒数就是「1 像素 = 多少世界单位」（同一个式子，同一处）。帧高问引擎报的现场值。
double resolveMotionStep(Engine& eng, const RegionPose& pose, double stepArg, MotionProvenance& prov)
{
    const double depth = std::sqrt(std::pow(pose.target[0] - pose.position[0], 2)
        + std::pow(pose.target[1] - pose.position[1], 2)
        + std::pow(pose.target[2] - pose.position[2], 2));
    const double heightPx = renderHeightOf(eng);
    double step = stepArg;
    if (step <= 0.0) {
        const double pxPerUnit = rtgiHopPixels(1.0, depth, heightPx, pose.fovDegrees);
        step = kMotionStepFactor / pxPerUnit;
        prov.stepAuto = true;
    }
    prov.step = step;
    prov.frameHeightPx = heightPx;
    prov.viewDepth = depth;
    return step;
}

}  // namespace

int runRegionsMotionCapture(const Args& args, const RegionPose& pose, const std::string& configDir)
{
    const int hops = args.integer("--hops");
    const int dwell = args.integer("--dwell");
    const int stride = args.integer("--stride");
    const int warm = args.integer("--warm");
    const double stepArg = args.number("--step");
    if (const std::string why = motionArgsError(hops, dwell, stride, warm, stepArg); !why.empty()) {
        std::fputs(why.c_str(), stderr);
        return 2;
    }
    const std::vector<int> ladder = motionLadder(hops, /*roundtrip = */ true);
    std::string tag = args.get("--tag");
    if (tag.empty())
        tag = pose.tagHint;
    const fs::path armDir = fs::path(regionPathUnderRoot(args.get("--out"))) / tag / "dolly";

    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：交付副本，不是合成绿（也不用夜景档）
    o.overrideRtgiEnabled = true;     // 第 11 枚例外门
    o.overrideRtgiRealtime = true;    // 第 12 枚
    o.taaClipMode = args.number("--clip");      // 0 = 不写键 ⟹ makeProfile 出声（见 --clip 的说明）
    o.taaClipSoft = args.number("--clip-soft");
    o.hasCamera = true;               // 机位从第 1 帧就对上（进场第一档就是它）
    o.cameraPosition = pose.position;
    o.cameraTarget = pose.target;
    o.cameraFov = pose.fovDegrees;
    const std::string profileDir = projectRoot() + "/build/imgqa_regions_dolly/" + tag;
    makeProfile(profileDir, o);

    std::printf("\n── 往返推拉 · 机位 %s ────────\n", tag.c_str());
    std::printf("  配置 %s（交付副本 + rtgi.enabled/rtgi.realtime）｜产物 → %s/row<NN>/\n",
        configDir.c_str(), armDir.string().c_str());

    MotionProvenance prov;
    prov.tag = tag;
    prov.hops = hops;
    prov.dwell = static_cast<uint32_t>(dwell);
    prov.stride = static_cast<uint32_t>(stride);
    prov.taaClipMode = args.number("--clip");
    prov.taaClipSoft = args.number("--clip-soft");
    std::vector<MotionRow> rows;
    int64_t prunedBytes = 0;
    try {
        Engine eng(profileDir);
        requireEchoedPose(eng.setCameraEcho(
            Engine::Camera { pose.position, pose.target, pose.fovDegrees }), pose,
            "regions --capture --motion dolly");
        BistroCam base;
        base.name = tag.c_str();
        base.position = pose.position;
        base.target = pose.target;
        base.fov = pose.fovDegrees;
        const int64_t need = static_cast<int64_t>(ladder.size()) * kMotionRowBytesBudget;
        const int64_t freeBytes = freeBytesUnder(armDir.string());
        if (freeBytes < need)
            fail("磁盘余量不够：产物目录所在文件系统只剩 "
                 + std::to_string(freeBytes / (1 << 20)) + " MiB，" + std::to_string(ladder.size())
                 + " 行按 20 MiB/行的预算要 " + std::to_string(need / (1 << 20))
                 + " MiB。跑一半写满 = 前面几十行的机位与帧锚全部作废（tmpfs 上还住着别的批次，"
                   "先清盘或换 `--out`）");
        const double step = resolveMotionStep(eng, pose, stepArg, prov);
        std::printf("  落盘余量 %lld MiB（%zu 行 × 20 MiB/行的预算）\n",
            static_cast<long long>(freeBytes / (1 << 20)), ladder.size());
        std::printf("  阶梯 %zu 行（进场 %d 档 + 出场 %d 档）｜step = %.6g m%s｜帧高 %.0f px"
                    "｜视线深度 %.4f m｜dwell %d｜stride %d｜warm %d\n",
            ladder.size(), hops, hops, step,
            prov.stepAuto ? "（= 1 像素当量 × 0.5，自动）" : "（--step 给定）", prov.frameHeightPx,
            prov.viewDepth, dwell, stride, warm);
        const uint32_t firstAnchor = kBurstAnchorBase + static_cast<uint32_t>(warm);
        const RtgiDollyTiming timing
            = rtgiDollySchedule(firstAnchor, ladder, prov.dwell, prov.stride);
        const uint32_t lead = prov.dwell + kRtgiDollyPostMargin;
        if (eng.frameCount() + kAnchorLead < firstAnchor - lead)
            eng.advanceToFrame(firstAnchor - lead);
        uint32_t prevAnchor = 0;
        uint32_t lastAnchor = 0;
        for (size_t k = 0; k < ladder.size(); ++k) {
            const RowPlan plan { .slot = static_cast<int>(k), .index = ladder[k],
                .out = k > static_cast<size_t>(hops), .step = step, .anchor = timing.anchor[k],
                .dwell = prov.dwell };
            MotionRow row
                = captureMotionRow(eng, armDir, base, plan, prevAnchor, lastAnchor, prunedBytes);
            prevAnchor = lastAnchor;
            std::printf("    row%02d %s 档 %2d 位移 %.6g m｜锚 %u dwell %u gap %u｜PNG 落帧 %u"
                        " ｜.bin 落帧 %u%s\n",
                row.slot, row.out ? "出场" : "进场", row.index, row.dist, row.anchor, row.dwell,
                row.gap, row.anchor, row.readbackFrame,
                row.readbackFrame >= row.anchor ? "" : "（早于锚点！）");
            rows.push_back(std::move(row));
        }
        writeLedger(armDir / "rows.json", rows, prov, prunedBytes, tag);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "  [采集失败] %s\n", e.what());
        if (!rows.empty())  // 已经采到的行不丢：账本先落盘，下一步能接着看是哪一行断的
            writeLedger(armDir / "rows.partial.json", rows, prov, prunedBytes, tag);
        return 3;
    }
    std::printf("  账本 → %s（%zu 行，逐行位姿/位移/两个落帧全在里面）\n",
        (armDir / "rows.json").string().c_str(), rows.size());
    return 0;
}

}  // namespace RGL::imgqa
