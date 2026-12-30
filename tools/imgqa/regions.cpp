//
// regions.cpp —— `imgqa regions` 仪器层：命令路由 + 「按材质分割」的标签图与区域清单。
//
// ## 本命令族现在有四个动作（路由就在文件尾 `cmdRegions`）
//
//   · 无 flag        → 只做规则表 ↔ glb 材质的分类审计（便宜两个量级，改表先跑这条）；
//   · `--build-labels` → 起引擎采 object_id，出**掩膜的来源**（标签图 + 图例 + 彩色 PNG）：
//     就是本 TU 下面那套（本 TU 只剩这一个动作，另两个动作各住自己的 TU）；
//   · `--capture`    → 按位姿采原始附件（默认六件，`--attachments` 可点名追加），落**臂目录** → `regions_capture.cpp`；
//   · `--labels`     → 吃标签图 + 臂目录，出**区域画质表**（材质类 × 距离带 × 三级阶梯）
//                      → `regions_measure.cpp`。
//   🔴 后两个动作**不解析 glb**（481 MB 的资产，只有材质名需要它）：路由在解析之前分流，
//   否则每出一张表都要白读一遍 glb。
//
// ## 掩膜生产的采集口径（三条都承重）
//
//   1. **位姿来自 manifest，不来自肉眼**。`--pose-from` 吃已有臂的 `manifest.json`（或它所在
//      目录），读 `camera.position/target/fovDegrees` 与 `frame` —— 这样标签图与被测的那一跑
//      是**同一个取景**，跨臂对账才成立。缺 `camera` 字段一律抛（宁可不出图，不许猜位姿）。
//      另一条路 `--camera <名>` 走仓库机位预设（`kBistroCams`，同样不是肉眼坐标），二选一。
//      两条路的坐标都是**绝对层**（manifest 的 `camera.*` 直接来自 `Camera::position`，
//      不加 `renderOrigin`；预设本来就是绝对坐标），喂 `/camera` 之前不需要任何换算。
//      ⚠ 这与 `raw_gbuffer_position.bin` 的**渲染相对**空间是两回事（那个要 +renderOrigin，
//      归 `raw_view.h` 管）——两个数都叫 camera.position，混用 = 距离场整体平移一个常量。
//   2. **`object_id` 附件要 `diagnostics.picking = true`**，交付配置默认关着它。走的是
//      `ProfileOpts::overridePicking` 这枚**既有例外门**（`temporal.cpp` / `ao_noise.cpp` 同一
//      条路），不新造门。配置基底 = 交付配置副本（`--config`，默认仓库 `configs/`）。
//   3. **锚点 = `kBurstAnchorBase + warm` 的绝对帧号**（`shotBurstAt` 三闸门），而**不是**
//      manifest 里那个 `frame`。理由：manifest 的 frame = 那一跑的落帧（本机 RPC 就绪已 ~60 帧），
//      直接 `advanceToFrame(65)` 换台机器/换一轮就可能"锚已过"当场抛；而 object_id 的时间输入
//      只有光栅化的相机相位（交付 `aa = "off"` ⟹ 无 jitter 相位），把帧号钉成跨进程确定的绝对锚
//      才是可复现的。manifest 的 frame 仍然回显并写进 JSON，只做溯源。
//      🔴 「帧号对 object_id 不承重」不是说法，由**两遍逐字节相同**自证（见下）。
//      ⚠ `--capture` 走的是**另一条**口径（`/readback` 没有绝对帧锚，落帧只能是引擎回显的实况值
//      + 两条落帧守卫），理由与守卫全文 → `regions_capture.cpp` 头注。两件事不是一条线，别照着
//      这边改那边。
//
// ## 两遍确定性自证（仪器自己的地板）
//
// `--passes`（默认 2）= 同一位姿起**几次独立引擎进程**。第 1、2 遍之间比三样：object_id 的
// 像素（`samePng`）、标签 `.bin` 的字节、以及 `labels ≠ 0` 的像素数。**不相同就报 rc=1** 并点名
// 是哪一样不同——不绕过、不改分母。这一格红了意味着上面第 3 条的口径假设不成立（该改的是采集
// 口径，不是判据）。
//
// ## 结构线（不判画质，只判"这张表能不能读"）
//
// 图例像素合计 = 标签非零像素 = objectID 像素，且 **id 越界 = 0**。越界非零 ⟹ objectID 序与
// glb 摊平序不一致 ⟹ 材质名整片不可信（`material_attribution.h` 同一条警报），这时区域表
// 仍然打出来（好看清错成什么样），但退出码非 0。
//
// ## 缝
//
// 本 TU = `--build-labels` 的生命周期（读 manifest → 起引擎 → 读图 → 落盘 → 定退出码）。
// 分类口径 / 色板 / JSON 形状在 `region_labels.{h,cpp}`（纯函数）；**区域清单表的列**在
// `regions_report.{h,cpp}`；**区域画质表的列**在 `region_table.{h,cpp}`；glb 解析在
// `material_attribution.{h,cpp}`（🔴 一份，不在此重写）；规则表数据在 `tools/imgqa/data/regions.lua`，
// 装载的严格校验在本 TU；位姿读法在 `regions_pose.cpp`（三个动作共用）。
//
#include "region_labels.h"
#include "regions_report.h"  // 出表面（区域清单表 / 规则审计行）：缝 → 该头注
#include "regions_instrument.h"  // `--capture` / `--labels` 的入口 + 共享路径与帧清单口径
#include "regions_pose.h"        // 位姿读法与回显对账（三个动作共用一份）

#include "ao_noise_metric.h"  // samePng（object_id 两遍的逐位对账用它，不抄第二份）
#include "cli.h"
#include "imgqa.h"
#include "imgqa_lua_data.h"
#include "material_attribution.h"
#include "sha256.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

namespace fs = std::filesystem;
namespace Knodax::imgqa {
namespace {

/// 绝对锚 = 连拍锚基座 + 固定热身（`imgqa.h` 债-89 那一段：基座必须远高于「RPC 就绪落在第几帧」
/// 的抖动）。warm 不进任何判据，只是让采集点离起跑足够远。
constexpr uint32_t kRegionsWarmFrames = 64;

/// `--glb` 的解析口径 = **引擎加载的那一份资产**（工具侧既有形：`blend_lit.cpp` /
/// `shadow_edge_target.cpp` / `transparent_gi_target.cpp` 都按 `projectRoot()/build/kdx/models`
/// 拼 glb）。三种形态分开是因为：把默认值直接写成 `build/kdx/models/...` 会让"换一份资产试试"
/// 的人以为那个前缀是命令的硬编码，而它只是资产的摆放位置。
/// · 绝对路径 = 原样；· 带目录的相对路径 = 按工程根展开；
/// · **只给文件名**（默认值走这条）= 落到 `build/kdx/models/<文件名>`。
std::string resolveGlb(const std::string& arg)
{
    const fs::path p(arg);
    if (p.is_absolute())
        return arg;
    if (p.has_parent_path())
        return projectRoot() + "/" + arg;
    return (fs::path(projectRoot()) / "build/kdx/models" / arg).string();
}

/// 两个文件逐字节相同（标签 `.bin` 的对账口径 = **字节**，不是"解出来一样"：字节级才是
/// 跨臂共用同一份标签的前提）。任一个不存在 / 尺寸不同 / 读失败 = 不相同（不放行）。
bool sameFile(const fs::path& a, const fs::path& b)
{
    std::error_code ec;
    if (!fs::exists(a, ec) || !fs::exists(b, ec) || fs::file_size(a, ec) != fs::file_size(b, ec))
        return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    constexpr size_t kChunk = 1u << 16;
    std::string ba(kChunk, '\0'), bb(kChunk, '\0');
    for (;;) {
        fa.read(ba.data(), static_cast<std::streamsize>(kChunk));
        fb.read(bb.data(), static_cast<std::streamsize>(kChunk));
        const std::streamsize na = fa.gcount(), nb = fb.gcount();
        if (na != nb)
            return false;
        if (na == 0)
            return true;
        if (std::memcmp(ba.data(), bb.data(), static_cast<size_t>(na)) != 0)
            return false;
    }
}

// ────────────────────────────── 规则表 ──────────────────────────────

const LuaValue& needField(const LuaValue& table, const char* key, const std::string& file)
{
    const LuaValue* v = table.find(key);
    if (v == nullptr)
        throw std::runtime_error(file + ": 规则条目缺 `" + std::string(key) + "` 键（宁缺勿猜）");
    return *v;
}

/// 未知键必须点名：写错的键若被静默当成没写过，规则会"看起来在、其实没生效"。
void rejectUnknownKeys(
    const LuaValue& table, const std::vector<std::string>& allowed, const std::string& file)
{
    for (const auto& name : table.names)
        if (!std::count(allowed.begin(), allowed.end(), name))
            throw std::runtime_error(file + ": 规则条目有未知键 `" + name
                + "`（本命令族只按材质分 + 按几何分距离带，没有「深度带」这类键的消费者）");
}

/// `regions.lua` 的根表 → 规则表（表序 = 优先级，原样保留）。
std::vector<RegionRule> loadRegionRules(const std::string& path)
{
    const LuaValue root = parseLuaFile(path, LuaDataRole::TableQa);
    std::vector<RegionRule> rules;
    for (const auto& item : root.items) {
        if (item.kind != LuaValue::Kind::Table)
            throw std::runtime_error(path + ": 规则条目不是表");
        rejectUnknownKeys(item, { "name", "match" }, path);
        const LuaValue& name = needField(item, "name", path);
        const LuaValue& match = needField(item, "match", path);
        if (name.kind != LuaValue::Kind::String)
            throw std::runtime_error(path + ": 规则 name 必须是字符串");
        if (match.kind != LuaValue::Kind::Table || match.items.empty())
            throw std::runtime_error(path + ": 规则 match 必须是非空的字符串数组");
        RegionRule r;
        r.name = name.str;
        for (const auto& m : match.items) {
            if (m.kind != LuaValue::Kind::String)
                throw std::runtime_error(path + ": 规则 " + r.name + " 的 match 里混进非字符串");
            r.matchAny.push_back(m.str);
        }
        rules.push_back(std::move(r));
    }
    if (rules.empty())
        throw std::runtime_error(path + ": 规则表是空的（那样全部材质都会进 other，是"
                                 "「没读到」而不是「分完了」的形态）");
    return rules;
}

// ─────────────────────────────── 采集 ───────────────────────────────

/// 一次采集 = **一次独立引擎进程**（两遍之间唯一的共同点是位姿与配置，跨进程相同才算复现）。
struct Capture {
    cv::Mat ids;
    std::string idPng;  ///< object_id PNG（归档后的绝对路径）
    uint32_t frame = 0;  ///< 实际采集所在绝对帧号（`shotBurstAt` 的锚，引擎侧自证）
};

/// 起一臂：交付配置副本（开 picking 例外门 + 机位写 camera.lua）→ 引擎 → RPC 钉机位并**读回**
/// → 空转到绝对锚 → `shotBurstAt{1}` 采一张 `object_id` → 解码成 CV_32SC1。
Capture captureObjectId(const std::string& configDir, const RegionPose& pose,
    const std::string& profileDir, const std::string& burstDir, const std::string& tag)
{
    ProfileOpts o;
    o.deliveryConfigDir = configDir;  // 红线：产物长在交付配置上，不是合成绿
    o.overridePicking = true;         // object_id 附件的唯一门（不新造门）
    o.hasCamera = true;               // 机位从第 1 帧就对上（RPC 之前那几帧会进历史）
    o.cameraPosition = pose.position;
    o.cameraTarget = pose.target;
    o.cameraFov = pose.fovDegrees;
    makeProfile(profileDir, o);

    std::error_code ec;
    fs::create_directories(burstDir, ec);

    Capture cap;
    {
        Engine eng(profileDir);
        // 🔴 写完 camera.lua 还要 RPC 再钉一次：交付 camera.lua 自己写着「target 仅 trackball
        //   消费」（fps 模式朝向走 yaw/pitch 状态）⟹ lua 那份只钉住了位置。先例与实测后果
        //   → `rtgi_dolly.cpp::collectArm` 的同名注释。对账本体（容差与文案）在
        //   `regions_pose.cpp::requireEchoedPose`，三个动作共用一份。
        const EngineCamPos echo = eng.setCameraEcho(
            Engine::Camera { pose.position, pose.target, pose.fovDegrees });
        requireEchoedPose(echo, pose, "regions --build-labels");
        const uint32_t anchor = kBurstAnchorBase + kRegionsWarmFrames;
        if (eng.frameCount() + kAnchorLead < anchor)
            eng.advanceToFrame(anchor - kAnchorLead);
        const auto files = eng.shotBurstAt(burstDir, 1, anchor, "reg_", "object_id");
        if (files.size() != 1)
            throw std::runtime_error("shotBurstAt 回显 " + std::to_string(files.size())
                + " 张，不是 1 张（object_id 的落帧口径不成立）");
        cap.frame = anchor;
        cap.idPng = files.at(0);
        cap.ids = decodeObjectId(readPngBgr(cap.idPng));
    }
    // 引擎侧产物收进本仪器目录：PNG 是判据的第一手数据，不是附属品（同 `ao_noise.cpp::keep`）。
    const std::string kept = (fs::path(profileDir) / ("objectid_" + tag + ".png")).string();
    fs::copy_file(cap.idPng, kept, fs::copy_options::overwrite_existing, ec);
    if (ec)
        throw std::runtime_error("object_id PNG 归档失败: " + cap.idPng + " → " + kept);
    cap.idPng = kept;
    return cap;
}

// ───────────────────────────── 产物与出表 ─────────────────────────────

/// 落标签 `.bin` + 彩色 `.png`（`.json` 由调用侧写：它要的元信息比这里多）。
/// `suffix` = 第二遍起的 `.p2`，避免覆盖第一遍（两遍都在盘上，红了能直接 diff）。
void writeArtifacts(
    const std::string& outDir, const std::string& tag, const std::string& suffix, const Labeling& lab)
{
    std::error_code ec;
    fs::create_directories(outDir, ec);
    const cv::Mat cont = lab.labels.isContinuous() ? lab.labels : lab.labels.clone();
    const size_t bytes = cont.total() * cont.elemSize();
    const std::string binPath = (fs::path(outDir) / ("labels_" + tag + suffix + ".bin")).string();
    std::ofstream bin(binPath, std::ios::binary | std::ios::trunc);
    if (!bin)
        throw std::runtime_error("打不开标签 .bin 输出: " + binPath);
    bin.write(reinterpret_cast<const char*>(cont.data), static_cast<std::streamsize>(bytes));
    if (!bin)
        throw std::runtime_error("写标签 .bin 中途失败: " + binPath);
    const std::string pngPath = (fs::path(outDir) / ("labels_" + tag + suffix + ".png")).string();
    if (!cv::imwrite(pngPath, colorizeLabels(lab.labels, lab.legend)))
        throw std::runtime_error("写彩色标签 PNG 失败: " + pngPath);
}

/// 多遍对账 + 结构线 + 区域表。这里是**本动作**唯一决定非零退出的地方。
int reportAndRc(const std::string& tag, const std::string& outDir,
    const std::vector<Capture>& caps, const std::vector<Labeling>& labs)
{
    bool ok = true;
    const fs::path first = fs::path(outDir) / ("labels_" + tag + ".bin");
    for (size_t k = 1; k < caps.size(); ++k) {
        const std::string suffix = ".p" + std::to_string(k + 1);
        const bool pngSame = samePng(caps[0].idPng, caps[k].idPng);
        const bool binSame = sameFile(first, fs::path(outDir) / ("labels_" + tag + suffix + ".bin"));
        std::printf("  确定性 第1↔%zu遍：object_id 像素 %s ｜ labels .bin 字节 %s ｜ 非零标签像素 "
                    "%lld vs %lld\n",
            k + 1, pngSame ? "相同" : "**不同**", binSame ? "相同" : "**不同**",
            static_cast<long long>(labs[0].labeledPixels),
            static_cast<long long>(labs[k].labeledPixels));
        ok = ok && pngSame && binSame && labs[0].labeledPixels == labs[k].labeledPixels;
    }
    const Labeling& lab = labs.front();
    int64_t legendSum = 0;
    for (const auto& r : lab.legend)
        legendSum += r.pixels;
    const bool tallyOk = legendSum == lab.labeledPixels && lab.labeledPixels == lab.idPixels
        && lab.idOutOfRange == 0;
    std::printf("  对账：图例像素合计 %lld ｜ 标签非零 %lld ｜ idPixels %lld ｜ id 越界 %lld → %s\n",
        static_cast<long long>(legendSum), static_cast<long long>(lab.labeledPixels),
        static_cast<long long>(lab.idPixels), static_cast<long long>(lab.idOutOfRange),
        tallyOk ? "OK" : "**不成立**（映射链或写标签那条路有问题，这张表别读）");
    printRegionTable(lab, tag, (fs::path(outDir) / ("labels_" + tag + ".png")).string());
    return ok && tallyOk ? 0 : 1;
}

/// 写图例 JSON（元信息比 `writeArtifacts` 落的多，故由调用侧写）。
void writeLegendJson(const Labeling& lab, const std::vector<RegionRule>& rules,
    const std::string& jsonPath, const RegionProvenance& prov)
{
    std::ofstream js(jsonPath, std::ios::binary | std::ios::trunc);
    if (!js)
        throw std::runtime_error("打不开图例 JSON 输出: " + jsonPath);
    js << legendJson(lab, rules, prov);
    if (!js)
        throw std::runtime_error("写图例 JSON 中途失败: " + jsonPath);
}

/// 一个机位的全部工作：采集 `--passes` 遍 → 每遍出三件产物 → 对账 + 出表。
int runOnePose(const Args& P, const RegionPose& pose, const std::string& configDir,
    const std::string& glbPath, const std::vector<RegionRule>& rules,
    const std::string& rulesPath)
{
    const std::vector<GlbPrim> prims = parseGlbPrimitives(glbPath);
    if (!sha256SelfTest())
        throw std::runtime_error("SHA-256 已知答案自检没过 —— 产物指纹不可信，拒绝出图"
                                 "（这是工具自己的地板，不是被测项）");
    int64_t glbBytes = 0;
    const std::string glbSha = sha256HexFile(glbPath, glbBytes);

    std::string tag = P.get("--tag");
    if (tag.empty())
        tag = pose.tagHint;
    const std::string outDir = regionPathUnderRoot(P.get("--out"));
    const int passes = std::max(1, P.integer("--passes"));
    const std::string baseDir = projectRoot() + "/build/imgqa_regions/" + tag;

    std::printf("\n── 机位 %s（位姿来源 %s｜manifest 帧号 %lld）────────\n", tag.c_str(),
        pose.source.c_str(), static_cast<long long>(pose.frame));
    std::printf("  pos(%.6f,%.6f,%.6f) target(%.6f,%.6f,%.6f) fov %.4f°\n", pose.position[0],
        pose.position[1], pose.position[2], pose.target[0], pose.target[1], pose.target[2],
        pose.fovDegrees);
    std::printf("  配置 %s ｜ glb %s（%lld B，sha256 %s…）\n", configDir.c_str(), glbPath.c_str(),
        static_cast<long long>(glbBytes), glbSha.substr(0, 16).c_str());

    std::vector<Capture> caps;
    std::vector<Labeling> labs;
    for (int k = 0; k < passes; ++k) {
        const std::string suffix = k == 0 ? "" : ".p" + std::to_string(k + 1);
        std::printf("  第 %d/%d 遍采集（独立引擎进程，绝对锚 = %u）…\n", k + 1, passes,
            kBurstAnchorBase + kRegionsWarmFrames);
        const std::string passDir = baseDir + "/p" + std::to_string(k + 1);
        Capture c = captureObjectId(
            configDir, pose, passDir, passDir + "/burst", tag + suffix);
        Labeling lab = labelRegions(c.ids, prims, rules);
        writeArtifacts(outDir, tag, suffix, lab);

        RegionProvenance prov;
        prov.tag = tag;
        prov.glbPath = glbPath;
        prov.glbBytes = glbBytes;
        prov.glbSha256 = glbSha;
        prov.rulesPath = rulesPath;
        prov.configDir = configDir;
        prov.poseSource = pose.source;
        prov.position = pose.position;
        prov.target = pose.target;
        prov.fovDegrees = pose.fovDegrees;
        prov.manifestFrame = pose.frame;
        prov.captureFrame = static_cast<int64_t>(c.frame);
        prov.size = { c.ids.cols, c.ids.rows };
        const std::string stem = (fs::path(outDir) / ("labels_" + tag + suffix)).string();
        writeLegendJson(lab, rules, stem + ".json", prov);
        std::printf("    产物 → %s{.bin,.json,.png}\n", stem.c_str());
        caps.push_back(std::move(c));
        labs.push_back(std::move(lab));
    }
    return reportAndRc(tag, outDir, caps, labs);
}

/// 需要位姿的两个动作（`--build-labels` / `--capture`）共用的位姿解析：`--pose-from` 与
/// `--camera` 二选一（都给 = 不知道按哪个取景；都不给 = 没有位姿）。
RegionPose poseOrUsage(const Args& P)
{
    const bool hasFrom = !P.get("--pose-from").empty();
    const bool hasCam = !P.get("--camera").empty();
    if (hasFrom == hasCam) {
        std::fprintf(stderr,
            "--pose-from 与 --camera 必须**二选一**（都给 = 不知道按哪个取景出标签/采集；"
            "都不给 = 没有位姿）。\n");
        throw UsageError("--pose-from / --camera 没二选一");
    }
    return hasFrom ? regionPoseFromManifest(P.get("--pose-from"))
                   : regionPoseFromPreset(P.get("--camera"), P.integer("--frame"));
}

/**
 * 「规则表审计」那个动作（五个动作里唯一不读附件、也不起引擎的那个）。
 * 抽出来是因为 `cmdRegions` 里混着它时，路由函数同时拿着「动作裁决」与「某条动作的实现」
 * 两件事，加到第五个动作（`--fields`）就顶穿认知复杂度 15（2026-11-18 实测 19）。
 */
int runRegionsAudit(const Args& P)
{
    const std::string rulesPath = regionPathUnderRoot(P.get("--rules"));
    const std::vector<GlbPrim> prims = parseGlbPrimitives(resolveGlb(P.get("--glb")));
    std::printf("imgqa regions —— 按材质分割的规则表审计（不起引擎）\n");
    auditRulesAgainstGlb(loadRegionRules(rulesPath), prims, rulesPath);
    std::printf("  没给 `--build-labels` / `--capture` / `--labels` / `--fields` ⟹ 只做规则表审计。\n"
                "  四种动作：`--build-labels` 采标签图 ｜ `--capture` 采臂附件 ｜"
                " `--labels <目录> --arm <臂目录>` 出区域画质表 ｜"
                " `--fields --arm <目录>` 出附件通道统计。\n");
    return 0;
}

/**
 * 需要引擎的两个动作（`--capture` 与 `--build-labels`）：先把位姿读出来，再按 `--motion`
 * 分三条腿（静态臂 / dolly / truck）。抽出来的理由与 `runRegionsAudit` 同一条：路由函数
 * 不该同时持有「互斥裁决」与「引擎侧动作的参数装配」。
 */
int runRegionsEngineAction(const Args& P, bool wantsCapture)
{
    const std::string configDir = regionPathUnderRoot(P.get("--config"));
    const RegionPose pose = poseOrUsage(P);
    if (!wantsCapture) {   // --build-labels：采 object_id 出标签图（掩膜的来源）
        const std::string rulesPath = regionPathUnderRoot(P.get("--rules"));
        const std::string glbPath = resolveGlb(P.get("--glb"));
        const std::vector<RegionRule> rules = loadRegionRules(rulesPath);
        const std::vector<GlbPrim> prims = parseGlbPrimitives(glbPath);
        std::printf("imgqa regions —— 按材质分割的标签图 + 区域清单（掩膜的来源）\n");
        auditRulesAgainstGlb(rules, prims, rulesPath);
        return runOnePose(P, pose, configDir, glbPath, rules, rulesPath);
    }
    requireMotionKnown(P.get("--motion"));
    if (!P.get("--motion").empty()) {   // dolly / truck（requireMotionKnown 已判过取值）
        std::printf("imgqa regions —— 往返阶梯采集（%s；交付档 + rtgi 两枚门；阶梯与锚点表吃 "
                    "rtgi_dolly_metric 的既有件，两条腿只差一个单位向量）\n",
            P.get("--motion") == "truck" ? "truck = 沿相机右向量横移"
                                         : "dolly = 沿视线推拉");
        return runRegionsMotionCapture(P, pose, configDir);
    }
    std::printf("imgqa regions —— 臂目录采集（交付档 + rtgi 两枚门，三级阶梯要的默认六件附件；"
                "`--attachments` 可点名追加）\n");
    return runRegionsCapture(P, pose, configDir);
}

}  // namespace

int cmdRegions(const Args& P)
{
    // ── 路由：五个动作，按「需不需要 glb / 需不需要引擎」分流（顺序 = 便宜在先）──
    // 🔴 `--fields` 必须比 `wantsMeasure` 先判：它也吃 `--arm`，而它是「只读产物、不起引擎、
    //    不裁决画质」的另一件事（区域表要标签图与阶梯档位，这里只要通道统计）。
    if (P.has("--fields")) {
        if (P.has("--capture") || P.has("--build-labels"))
            throw UsageError("--fields（只读已有产物出通道统计）与 --capture/--build-labels"
                             "（起引擎采集）不能同时给");
        std::printf("imgqa regions —— 附件通道统计（**不起引擎**；只答「这枚附件里有没有数、"
                    "是不是常数、量级对不对」，不裁决画质）\n");
        return runRegionsFields(P);
    }
    const bool wantsMeasure = !P.get("--labels").empty() || !P.get("--arm").empty();
    if (wantsMeasure) {
        if (P.has("--capture") || P.has("--build-labels"))
            throw UsageError("--labels/--arm（出表，不起引擎）与 --capture/--build-labels"
                             "（起引擎采集）不能同时给：同一次调用里到底是「量已有产物」还是"
                             "「产新产物」？");
        std::printf("imgqa regions —— 区域画质表（材质类 × 距离带 × 三级阶梯；**不起引擎**）\n");
        return runRegionsMeasure(P);
    }
    const bool wantsCapture = P.has("--capture");
    if (wantsCapture && P.has("--build-labels"))
        throw UsageError("--capture（采三级阶梯的原始附件）与 --build-labels（采 object_id 出"
                         "标签图）是两次独立采集，请分两次跑：标签图要 picking 门，附件要 rtgi 两枚门");
    if (!wantsCapture && !P.has("--build-labels"))
        return runRegionsAudit(P);
    return runRegionsEngineAction(P, wantsCapture);
}

}  // namespace Knodax::imgqa
