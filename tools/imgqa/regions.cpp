//
// regions.cpp —— `imgqa regions` 仪器层：把「按材质分割」做成**标签图 + 区域清单**。
//
// ## 这台仪器在整条链里的位置
//
// `region_metric.{h,cpp}` 能按掩膜量「这一片有多少细节 / 多少斑驳」，但它**不生产掩膜**：
// 此前每批都要在 /tmp 里现写一份 Python 去圈"湿面那块""门洞那块"（skill `rgl-diag` 点名的病）。
// 本命令把掩膜的生产收进仓库：objectID 附件 → glb 材质名 → 规则表 → `CV_16UC1` 标签图 +
// JSON 图例 + 彩色 PNG。本轮**刻意不出任何画质指标**：先把「哪些像素属于哪一类」钉成可复现的
// 产物，画质数字留给下一轮吃这份产物（先量区域，再在区域上量数）。
//
// ## 采集口径（三条都承重）
//
//   1. **位姿来自 manifest，不来自肉眼**。`--pose-from` 吃已有臂的 `manifest.json`（或它所在
//      目录），读 `camera.position/target/fovDegrees` 与 `frame` —— 这样标签图与被测的那一跑
//      是**同一个取景**，跨臂对账才成立。缺 `camera` 字段一律抛（宁可不出图，不许猜位姿）。
//      另一条路 `--camera <名>` 走仓库机位预设（`kBistroCams`，同样不是肉眼坐标），二选一。
//      两条路的坐标都是**绝对层**（manifest 的 `camera.*` 直接来自 `Camera::position`，
//      不加 `renderOrigin`；预设本来就是绝对坐标），喂 `/camera` 之前不需要任何换算。
//   2. **`object_id` 附件要 `diagnostics.picking = true`**，交付配置默认关着它。走的是
//      `ProfileOpts::overridePicking` 这枚**既有例外门**（`temporal.cpp` / `ao_noise.cpp` 同一
//      条路），不新造门。配置基底 = 交付配置副本（`--config`，默认仓库 `configs/`）。
//   3. **锚点 = `kBurstAnchorBase + warm` 的绝对帧号**（`shotBurstAt` 三闸门），而**不是**
//      manifest 里那个 `frame`。理由：manifest 的 frame = 那一跑的落帧（本机 RPC 就绪已 ~60 帧），
//      直接 `advanceToFrame(65)` 换台机器/换一轮就可能"锚已过"当场抛；而 object_id 的时间输入
//      只有光栅化的相机相位（交付 `aa = "off"` ⟹ 无 jitter 相位），把帧号钉成跨进程确定的绝对锚
//      才是可复现的。manifest 的 frame 仍然回显并写进 JSON，只做溯源。
//      🔴 「帧号对 object_id 不承重」不是说法，由**两遍逐字节相同**自证（见下）。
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
// 本 TU = 生命周期（读 manifest → 起引擎 → 读图 → 落盘 → 定退出码）。分类口径 / 色板 /
// JSON 形状在 `region_labels.{h,cpp}`（纯函数）；**表的列**（区域表与规则审计行的排版与读法）在
// `regions_report.{h,cpp}`；glb 解析在 `material_attribution.{h,cpp}`（🔴 一份，不在此重写）；
// 规则表数据在 `tools/imgqa/data/regions.lua`，装载的严格校验在本 TU。
//
#include "region_labels.h"
#include "regions_report.h"  // 出表面（表 / 规则审计行）：缝 → 该头注

#include "ao_noise_metric.h"  // samePng（object_id 两遍的逐位对账用它，不抄第二份）
#include "cli.h"
#include "imgqa.h"
#include "imgqa_lua_data.h"
#include "material_attribution.h"
#include "sha256.h"
#include "temporal_residual.h"  // kBistroCams / bistroCamNames（机位预设的唯一来源）

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

using nlohmann::json;

/// 绝对锚 = 连拍锚基座 + 固定热身（`imgqa.h` 债-89 那一段：基座必须远高于「RPC 就绪落在第几帧」
/// 的抖动）。warm 不进任何判据，只是让采集点离起跑足够远。
constexpr uint32_t kRegionsWarmFrames = 64;

/// 机位回显的对账容差（米）。引擎的 Camera 是 float32，回显 = float 的 double 化，本数量级
/// （~0.3 m）下的舍入 < 1e-7；1e-4 是**放过 float、抓住"根本没写进去"**（那类误差是 0.01 起）。
constexpr double kPoseEchoTolM = 1e-4;

// ─────────────────────────── 路径解析 ───────────────────────────

/// 相对路径按工程根展开（`--rules` / `--out` 的口径；绝对路径原样用）。
/// 语义与 `main.cpp::configDirOrRoot` 相同；那枚是 dispatch 私有的匿名实现，这里不复用。
std::string underRoot(const std::string& path)
{
    const fs::path p(path);
    if (path.empty() || p.is_absolute())
        return path;
    return projectRoot() + "/" + path;
}

/// `--glb` 的解析口径 = **引擎加载的那一份资产**（工具侧既有形：`blend_lit.cpp` /
/// `shadow_edge_target.cpp` / `transparent_gi_target.cpp` 都按 `projectRoot()/build/rgl/models`
/// 拼 glb）。三种形态分开是因为：把默认值直接写成 `build/rgl/models/...` 会让"换一份资产试试"
/// 的人以为那个前缀是命令的硬编码，而它只是资产的摆放位置。
/// · 绝对路径 = 原样；· 带目录的相对路径 = 按工程根展开；
/// · **只给文件名**（默认值走这条）= 落到 `build/rgl/models/<文件名>`。
std::string resolveGlb(const std::string& arg)
{
    const fs::path p(arg);
    if (p.is_absolute())
        return arg;
    if (p.has_parent_path())
        return projectRoot() + "/" + arg;
    return (fs::path(projectRoot()) / "build/rgl/models" / arg).string();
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

/// 读一份 JSON 文件（manifest）。读不到 / 不是对象 = 抛，文案点名文件本身。
json readJsonFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到 manifest: " + path);
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        throw std::runtime_error("manifest 不是一份 JSON 对象: " + path);
    return j;
}

// ─────────────────────────────── 位姿 ───────────────────────────────

/// 位姿 + 溯源（`--pose-from` 与 `--camera` 两条路的共同出口）。
struct Pose {
    std::array<double, 3> position{};
    std::array<double, 3> target{};
    double fovDegrees = 45.0;
    std::string source;   ///< 回显与 JSON 里的"这组数从哪来"
    std::string tagHint;  ///< 未给 `--tag` 时的产物名
    int64_t frame = -1;   ///< manifest 的帧号（无 = -1）
};

/// 三元素向量。缺字段 / 长度不对 / 非数 = 抛并点名键（"读不懂就回落"在这里是禁区）。
std::array<double, 3> readVec3(const json& obj, const char* key, const std::string& file)
{
    if (!obj.contains(key) || !obj.at(key).is_array() || obj.at(key).size() != 3)
        throw std::runtime_error("manifest 的 `" + std::string(key)
            + "` 不是三元素数组 —— 位姿不可信，拒绝猜: " + file);
    std::array<double, 3> out{};
    for (int i = 0; i < 3; ++i) {
        const json& v = obj.at(key).at(static_cast<size_t>(i));
        if (!v.is_number())
            throw std::runtime_error("manifest 的 `" + std::string(key) + "` 第 "
                + std::to_string(i + 1) + " 个不是数: " + file);
        out[i] = v.get<double>();
    }
    return out;
}

/// `manifest.json`（或它所在目录）→ 位姿。字段名 = 引擎 `capture_sink_impl.cppm::writeRawCapture`
/// 写的那份（version 1）；`camera.position/target` 是**绝对层**（同 `RawCaptureMeta` 的注释）。
Pose poseFromManifest(const std::string& arg)
{
    std::string file = arg;
    if (fs::is_directory(arg))
        file = (fs::path(arg) / "manifest.json").string();
    const json j = readJsonFile(file);
    if (!j.contains("camera") || !j.at("camera").is_object())
        throw std::runtime_error("manifest 里没有 `camera` 块，无法按同一位姿重采集 —— "
                                 "请改用 `--camera <预设名>`，或换一份带 camera 的 manifest: "
                                 + file);
    Pose p;
    p.position = readVec3(j.at("camera"), "position", file);
    p.target = readVec3(j.at("camera"), "target", file);
    if (!j.at("camera").contains("fovDegrees") || !j.at("camera").at("fovDegrees").is_number())
        throw std::runtime_error("manifest 的 `camera.fovDegrees` 缺失或非数 —— 视野不同 = 取景"
                                 "不同 = 区域清单不可比: " + file);
    p.fovDegrees = j.at("camera").at("fovDegrees").get<double>();
    if (j.contains("frame") && j.at("frame").is_number_integer())
        p.frame = j.at("frame").get<int64_t>();
    // tag = 机位目录名（`…/A/wet/frame64/manifest.json` → `wet`）：机位比帧号更值得进产物名。
    const fs::path cam = fs::path(file).parent_path().parent_path();
    p.source = file;
    p.tagHint = cam.has_filename() ? cam.filename().string() : "pose";
    if (p.tagHint.empty())
        p.tagHint = "pose";
    return p;
}

/// 仓库机位预设名 → 位姿。找不到 = 抛用法错误（rc=2）并点名可选名单。
Pose poseFromPreset(const std::string& name, int64_t frame)
{
    for (const auto& c : kBistroCams) {
        if (name != c.name)
            continue;
        Pose p;
        p.position = c.position;
        p.target = c.target;
        p.fovDegrees = c.fov;
        p.source = std::string("kBistroCams:") + c.name;
        p.tagHint = c.name;
        p.frame = frame;
        return p;
    }
    throw UsageError("机位预设不存在: " + name + "（可选 " + bistroCamNames() + "）");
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
                + "`（本轮只按材质分，深度带这类键没有消费者）");
}

/// `regions.lua` 的根表 → 规则表（表序 = 优先级，原样保留）。
std::vector<RegionRule> loadRegionRules(const std::string& path)
{
    const LuaValue root = parseLuaFile(path);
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
    cv::Mat ids;  ///< CV_32SC1
    std::string idPng;  ///< object_id PNG（归档后的绝对路径）
    uint32_t frame = 0;  ///< 实际采集所在绝对帧号（`shotBurstAt` 的锚，引擎侧自证）
    std::array<double, 3> echoedPosition{};
    std::array<double, 3> echoedTarget{};
};

double maxAbsDiff(const std::array<double, 3>& a, const std::array<double, 3>& b)
{
    return std::max({ std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2]) });
}

/// 起一臂：交付配置副本（开 picking 例外门 + 机位写 camera.lua）→ 引擎 → RPC 钉机位并**读回**
/// → 空转到绝对锚 → `shotBurstAt{1}` 采一张 `object_id` → 解码成 CV_32SC1。
Capture captureObjectId(const std::string& configDir, const Pose& pose,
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
        //   → `rtgi_dolly.cpp::collectArm` 的同名注释。
        const EngineCamPos echo = eng.setCameraEcho(
            Engine::Camera { pose.position, pose.target, pose.fovDegrees });
        const double dp = maxAbsDiff(echo.position, pose.position);
        const double dt = maxAbsDiff(echo.target, pose.target);
        if (dp > kPoseEchoTolM || dt > kPoseEchoTolM)
            throw std::runtime_error("引擎回显的机位与请求差 dp=" + std::to_string(dp)
                + " dt=" + std::to_string(dt) + " m（容差 " + std::to_string(kPoseEchoTolM)
                + "）：机位没落上去，标签图与 manifest 的取景不是同一幅");
        const uint32_t anchor = kBurstAnchorBase + kRegionsWarmFrames;
        if (eng.frameCount() + kAnchorLead < anchor)
            eng.advanceToFrame(anchor - kAnchorLead);
        const auto files = eng.shotBurstAt(burstDir, 1, anchor, "reg_", "object_id");
        if (files.size() != 1)
            throw std::runtime_error("shotBurstAt 回显 " + std::to_string(files.size())
                + " 张，不是 1 张（object_id 的落帧口径不成立）");
        cap.frame = anchor;
        cap.echoedPosition = echo.position;
        cap.echoedTarget = echo.target;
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

/// 多遍对账 + 结构线 + 区域表。这里是本命令**唯一**决定非零退出的地方。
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

/// 一个机位的全部工作：采集 `--passes` 遍 → 每遍出三件产物 → 对账 + 出表。
int runOnePose(const Args& P, const Pose& pose, const std::string& configDir,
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
    const std::string outDir = underRoot(P.get("--out"));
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
        const std::string jsonPath =
            (fs::path(outDir) / ("labels_" + tag + suffix + ".json")).string();
        std::ofstream js(jsonPath, std::ios::binary | std::ios::trunc);
        if (!js)
            throw std::runtime_error("打不开图例 JSON 输出: " + jsonPath);
        js << legendJson(lab, rules, prov);
        if (!js)
            throw std::runtime_error("写图例 JSON 中途失败: " + jsonPath);
        std::printf("    产物 → %s{.bin,.json,.png}\n",
            (fs::path(outDir) / ("labels_" + tag + suffix)).string().c_str());
        caps.push_back(std::move(c));
        labs.push_back(std::move(lab));
    }
    return reportAndRc(tag, outDir, caps, labs);
}

}  // namespace

int cmdRegions(const Args& P)
{
    const std::string rulesPath = underRoot(P.get("--rules"));
    // ⚠ `--config` 在本命令内展开（`underRoot` 与 `main.cpp` 私有的 `configDirOrRoot` 同语义）：
    //   那条在 dispatch 的匿名 namespace 里，而本命令按「一句转发」进 kFlagCmd 表，拿不到它。
    const std::string configDir = underRoot(P.get("--config"));
    const std::string glbPath = resolveGlb(P.get("--glb"));
    const std::vector<RegionRule> rules = loadRegionRules(rulesPath);
    const std::vector<GlbPrim> prims = parseGlbPrimitives(glbPath);

    std::printf("imgqa regions —— 按材质分割的标签图 + 区域清单（本轮**不出画质指标**）\n");
    auditRulesAgainstGlb(rules, prims, rulesPath);
    if (!P.has("--build-labels")) {
        std::printf("  没给 `--build-labels` ⟹ 只做规则表审计（不起引擎）。\n");
        return 0;
    }
    const bool hasFrom = !P.get("--pose-from").empty();
    const bool hasCam = !P.get("--camera").empty();
    if (hasFrom == hasCam) {
        std::fprintf(stderr,
            "--pose-from 与 --camera 必须**二选一**（都给 = 不知道按哪个取景出标签；都不给 = "
            "没有位姿）。\n");
        return 2;
    }
    const Pose pose = hasFrom ? poseFromManifest(P.get("--pose-from"))
                              : poseFromPreset(P.get("--camera"), P.integer("--frame"));
    return runOnePose(P, pose, configDir, glbPath, rules, rulesPath);
}

}  // namespace RGL::imgqa
