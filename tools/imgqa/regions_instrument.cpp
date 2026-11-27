//
// regions_instrument.cpp —— `regions_instrument.h` 的共享件：路径展开、`--frames` 解析、
// 帧目录 manifest 的读法（附件按名字认）。为什么只有这几件 → 该头注。
//
#include "regions_instrument.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "region_table.h"  // regionDefaultLadder / regionTierFormatError（名字→格式的主人）

import raw_image;  // rawImageFormatBytes（格式→字节数：容器的表，不在这里抄第二份）

namespace fs = std::filesystem;
namespace RGL::imgqa {
namespace {

using nlohmann::json;

/// manifest 里的三元数组（renderOrigin / camera.position）。缺键 / 长度不对 = 抛并点名键。
std::array<double, 3> readVec3(const json& obj, const char* key, const std::string& file)
{
    if (!obj.contains(key) || !obj.at(key).is_array() || obj.at(key).size() != 3)
        throw std::runtime_error("manifest 的 `" + std::string(key) + "` 不是三元素数组: " + file);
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

}  // namespace

std::string regionPathUnderRoot(const std::string& path)
{
    const fs::path p(path);
    // Windows 的 fs::path("/abs/path").is_absolute() 是 false（没有盘符），
    // 但本工具的 RPC/CLI 路径契约一直把前导 '/' 当绝对路径（Linux 侧实测口径）。
    // 两侧都要认，否则同一个 --out 在 Windows 上会被错拼到工程根下。
    if (path.empty() || p.is_absolute() || path.front() == '/')
        return path;
    return projectRoot() + "/" + path;
}

std::vector<std::string> parseNameList(const std::string& text, const std::string& flag,
    bool allowEmpty)
{
    std::vector<std::string> out;
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        if (allowEmpty)
            return out;
        throw UsageError("`" + flag + "` 是空的：要名字清单，别把这个 flag 整个交上来");
    }
    std::istringstream parts(text);
    std::string item;
    while (std::getline(parts, item, ',')) {
        const auto head = std::find_if_not(item.begin(), item.end(), [](char ch) {
            return ch == ' ' || ch == '\t';
        });
        const auto tail = std::find_if_not(item.rbegin(), item.rend(), [](char ch) {
            return ch == ' ' || ch == '\t';
        });
        if (head == item.end() || head > tail.base())
            throw UsageError("`" + flag + "` 有空段（原文 `" + text + "`）：逗号之间要有名字");
        out.emplace_back(head, tail.base());
    }
    return out;
}

std::vector<uint32_t> parseFrameList(const std::string& text)
{
    std::vector<uint32_t> out;
    std::istringstream parts(text);
    std::string item;
    const auto isDigit = [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)) != 0; };
    while (std::getline(parts, item, ',')) {
        // 只剥首尾空白，其余必须**全是数字**：`-5` / `64 128` / `0x20` 都是写错了，不是「另一种
        // 写法」。原先的实现是「找首末数字再截」，于是 `-5` 静默变成 `5` —— 那正是本仓最忌的
        // 「把输入错误读成一个合法读数」的形态（这里合法读数会真去等第 5 帧）。
        const auto head = std::find_if_not(item.begin(), item.end(), [](char ch) {
            return ch == ' ' || ch == '\t';
        });
        const auto tail = std::find_if_not(item.rbegin(), item.rend(), [](char ch) {
            return ch == ' ' || ch == '\t';
        });
        const std::string body(head, tail.base());
        if (body.empty() || !std::all_of(body.begin(), body.end(), isDigit))
            throw UsageError("`--frames` 里有一段不是**正整数**：`" + item + "`（原文 `" + text
                + "`；要的是逗号分隔的帧号，例如 64,256）");
        const long long value = std::strtoll(body.c_str(), nullptr, 10);
        if (value <= 0 || value > 100000000LL)
            throw UsageError("`--frames` 的帧号必须在 (0, 1e8]，收到 " + body + "（原文 `" + text
                + "`）：0 或负数没有「第几帧」的含义，而极大值只会让引擎在 advanceToFrame 的"
                  "超时预算里干等");
        out.push_back(static_cast<uint32_t>(value));
    }
    if (out.empty())
        throw UsageError("`--frames` 是空的（原文 `" + text
                         + "`）：没有帧号就没有要采/要读的帧目录");
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

int FrameManifest::indexOf(const std::string& name) const
{
    const auto it = std::find(names.begin(), names.end(), name);
    return it == names.end() ? -1 : static_cast<int>(std::distance(names.begin(), it));
}

FrameManifest readFrameManifest(const std::string& dir)
{
    const fs::path path = fs::path(dir) / "manifest.json";
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到帧目录的 manifest: " + path.string()
                                 + "（这一格还没采？先跑 `imgqa regions --capture …`）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        throw std::runtime_error("manifest 不是合法 JSON 对象: " + path.string());
    FrameManifest m;
    m.frame = j.contains("frame") && j["frame"].is_number_integer() ? j["frame"].get<int64_t>()
                                                                    : -1;
    m.renderOrigin = readVec3(j, "renderOrigin", path.string());  // 距离口径要用
    if (!j.contains("camera") || !j["camera"].is_object())
        throw std::runtime_error("manifest 缺 `camera` 块: " + path.string());
    m.cameraPosition = readVec3(j["camera"], "position", path.string());
    if (!j.contains("attachments") || !j["attachments"].is_array())
        throw std::runtime_error("manifest.attachments 缺失: " + path.string());
    for (const auto& att : j["attachments"]) {
        m.names.push_back(att.value("name", std::string()));
        m.files.push_back(att.value("file", std::string()));
    }
    return m;
}

std::string frameAttachment(const std::string& dir, const FrameManifest& manifest,
    const std::string& name)
{
    const int at = manifest.indexOf(name);
    if (at < 0) {
        std::string got;
        for (const auto& n : manifest.names)
            got += (got.empty() ? "" : " ") + n;
        throw std::runtime_error("帧目录 " + dir + " 的 manifest 里没有附件 `" + name
            + "`（实到 " + std::to_string(manifest.names.size()) + " 件：" + got
            + "）——`rtgi_*` 三枚的前提是 `rtgi.enabled` + `rtgi.realtime` 两枚门（`--capture`"
              " 默认开），固定三项的前提是 deferred 装配");
    }
    const fs::path p = fs::path(dir) / manifest.files[static_cast<size_t>(at)];
    if (!fs::exists(p))
        throw std::runtime_error("manifest 说这一格有 `" + name + "`，但文件不在盘上: "
                                 + p.string() + "（dolly 行会删固定三项的 .bin，见 rows.json 的"
                                   " `pruned`；要读几何请回到静态帧目录）");
    return p.string();
}

namespace {

/// 读一个文件的全部字节（错误文案点名文件；两个出表动作共用）。
std::vector<uint8_t> readBytesOrThrow(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("regions：读不到文件 " + p.string());
    return std::vector<uint8_t> { std::istreambuf_iterator<char> { in },
        std::istreambuf_iterator<char> {} };
}

/// 行紧凑 `CV_16UC1`、无文件头（尺寸见图例 JSON 的 `size`）。
cv::Mat readLabelBin(const fs::path& bin, const cv::Size& size)
{
    const auto bytes = readBytesOrThrow(bin);
    const size_t need = static_cast<size_t>(size.width) * static_cast<size_t>(size.height) * 2u;
    if (bytes.size() != need)
        throw std::runtime_error("标签 `.bin` 是 " + std::to_string(bytes.size())
            + " B，而图例 JSON 写的尺寸是 " + std::to_string(size.width) + "x"
            + std::to_string(size.height) + "（需要 " + std::to_string(need)
            + " B）——两份产物不是同一次生成的，别把它们拼在一起读");
    cv::Mat labels(size.height, size.width, CV_16UC1);
    std::memcpy(labels.data, bytes.data(), bytes.size());
    return labels;
}

/// 图例 JSON 的 `size` 段（所有尺寸对账的基准）。
cv::Size legendSize(const json& j, const fs::path& path)
{
    if (!j.contains("size") || !j["size"].is_object() || !j["size"].contains("width")
        || !j["size"].contains("height"))
        throw std::runtime_error("regions：图例 JSON 缺 `size.width/height`: " + path.string());
    return cv::Size(j["size"]["width"].get<int>(), j["size"]["height"].get<int>());
}

/// 图例 JSON 的 `legend` 段 → (id, 名) 按 id 升序。区域名单的**唯一**真相源 = 标签产物：
/// 在出表侧另立一份材质类清单 = 规则表一改，表就静默少一行或多一行。
std::vector<std::pair<uint16_t, std::string>> legendRegions(const json& j, const fs::path& path)
{
    if (!j.contains("legend") || !j["legend"].is_array())
        throw std::runtime_error("regions：图例 JSON 缺 `legend` 数组: " + path.string());
    std::vector<std::pair<uint16_t, std::string>> regions;
    for (const auto& row : j["legend"]) {
        const int id = row.value("id", 0);
        const std::string name = row.value("name", std::string());
        if (id <= 0 || name.empty())
            continue;  // 0 = 未分类/天空（不进表）；无名的行不配占一行
        regions.emplace_back(static_cast<uint16_t>(id), name);
    }
    std::sort(regions.begin(), regions.end());
    if (regions.empty())
        throw std::runtime_error(
            "regions：图例里一个区域都没有（那张标签图本来就不该进表）: " + path.string());
    return regions;
}

/// 图例 JSON → 尺寸 / 区域名表 / 取景 / glb 指纹（后两样只用于溯源对账）。
void readLegend(const fs::path& path, RegionLabels& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("regions：读不到图例 JSON " + path.string()
                                 + "（标签 `.bin` 的尺寸与区域名都只在那里）");
    const json j = json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.is_object())
        throw std::runtime_error("regions：图例 JSON 不是合法对象: " + path.string());
    out.size = legendSize(j, path);
    out.regions = legendRegions(j, path);
    if (j.contains("pose") && j["pose"].is_object()) {
        const auto& p = j["pose"];
        if (!p.contains("position") || !p.contains("target"))
            throw std::runtime_error("regions：图例 JSON 的 `pose` 缺 position/target，无法与帧目录"
                                     "的取景对账（对不上就整表错位而数字照样好看）: " + path.string());
        p.at("position").get_to(out.posePosition);
        p.at("target").get_to(out.poseTarget);
    }
    if (j.contains("glb") && j["glb"].is_object())
        out.glbSha256 = j["glb"].value("sha256", std::string());
}

}  // namespace

RegionLabels loadRegionLabels(
    const std::string& labelsArg, const std::string& tagArg, const std::string& armRoot)
{
    RegionLabels out;
    std::string tag = tagArg;
    fs::path bin = labelsArg;
    if (fs::is_directory(labelsArg)) {
        if (tag.empty())
            tag = fs::path(armRoot).filename().string();
        if (tag.empty())
            throw std::runtime_error("regions：`--labels` 给的是目录，而 `--tag` 与 `--arm` 都给不出"
                                     "机位名，不知道要读哪份标签");
        bin = fs::path(labelsArg) / ("labels_" + tag + ".bin");
    } else if (tag.empty()) {
        const std::string stem = fs::path(labelsArg).stem().string();  // `labels_A` → `A`
        const auto at = stem.rfind('_');
        tag = at == std::string::npos ? stem : stem.substr(at + 1);
    }
    if (!fs::exists(bin))
        throw std::runtime_error("regions：找不到标签图 " + bin.string()
            + "（`--labels` 给目录时按 `labels_<tag>.bin` 找，tag 取 `--tag`，没有就取 `--arm` 的"
              "目录名）");
    out.tag = tag;
    out.binPath = bin.string();
    out.legendPath = (bin.parent_path() / (bin.stem().string() + ".json")).string();
    readLegend(out.legendPath, out);  // 尺寸在这里落（`readLabelBin` 用它校验字节数）
    out.labels = readLabelBin(bin, out.size);
    return out;
}

ReadbackLayer loadFrameLayer(
    const std::string& dir, const FrameManifest& manifest, const std::string& name)
{
    const std::string file = frameAttachment(dir, manifest, name);
    return parseReadbackLayer(readBytesOrThrow(file), name);
}

void requireSameFraming(
    const RegionLabels& labels, const FrameManifest& manifest, const std::string& dir)
{
    double dp = 0.0;
    for (int a = 0; a < 3; ++a)
        dp = std::max(dp, std::abs(labels.posePosition[a] - manifest.cameraPosition[a]));
    if (dp > kPoseEchoTolM)
        throw std::runtime_error("regions：标签图的取景（图例 JSON 的 pose.position）与帧目录 "
            + dir + " 的 manifest.camera.position 差 " + std::to_string(dp) + " m > 容差 "
            + std::to_string(kPoseEchoTolM)
            + " —— 掩膜与图像来自两个取景，整表错位而数字照样好看");
}

void requireMotionKnown(const std::string& motion)
{
    if (motion.empty() || motion == "dolly" || motion == "truck")
        return;
    throw UsageError("`--motion` 只认 `dolly`（往返推拉，沿视线）、`truck`（往返左右横移，沿相机"
        "右向量）或留空（静态），收到 `" + motion
        + "`：打错的值静默当成静态跑 = 用另一条腿的口径出一张表，而表上没有任何东西说明这一点");
}

// 前置声明：定义在本函数下方（保持「先读账本、再报错」的阅读顺序；编译器不认顺序，只认声明）。
void motionMeasureFail(const std::string& what);

void requireLedgerLeg(const std::string& ledgerMotion, const std::string& requestedMotion,
    const std::string& pathText)
{
    if (ledgerMotion.empty()) {
        // 没有该字段的账本**只可能**是旧代码写的，而旧代码只会写进 `<tag>/dolly/` ⟹ 请求
        // truck 时它必然是别处挪来的文件。那种「冒充」比拿错腿更难发现，所以直接拒。
        if (requestedMotion != "dolly")
            motionMeasureFail("账本 " + pathText + " 没有 `motion` 字段（早于 truck 档的产物）"
                "⟹ 它只可能是 dolly 批，而本次请求是 `" + requestedMotion
                + "`：别拿旧产物冒充新腿，重采。");
        std::printf("  ⚠ 这份账本没有 `motion` 字段（早于 truck 档的产物）⟹ 按 `dolly` 读。"
                    "要复现这条阶梯请重新采集（账本里没有方向这一格，表上也就没有）。\n");
        return;
    }
    if (ledgerMotion == requestedMotion)
        return;
    motionMeasureFail("账本 " + pathText + " 记的是 `motion = " + ledgerMotion + "`，而本次 `--motion "
        + requestedMotion + "`。两条腿的阶梯参数一模一样、只有位移方向不同 ⟹ 拿错目录出的表"
          "数字照样好看，但量的是另一个运动。");
}

void motionMeasureFail(const std::string& what)
{
    throw std::runtime_error("regions --labels --motion：" + what);
}

std::string joinNames(const std::vector<std::string>& names, char sep)
{
    std::string text;
    for (const auto& name : names) {
        if (!text.empty())
            text += sep;
        text += name;
    }
    return text;
}

std::string motionSubdir(const std::string& motion)
{
    // 空串**不给默认目录**：调用点在 motion 分支里（那里已经过 `requireMotionKnown`），
    // 真到了这里说明有人把静态腿也接进来了 —— 那正是「表上没有任何东西说明它是哪条腿」的形态。
    requireMotionKnown(motion);
    if (motion.empty())
        throw UsageError("motionSubdir 只在 `--motion` 非空时调用（静态腿的产物在 `<tag>/frame<N>`，"
            "没有运动子目录）");
    return motion;
}

namespace {

[[noreturn]] void planFail(const std::string& what)
{
    throw std::runtime_error("采集名单装配：" + what);
}

/// 名字在清单里吗（planner 的去重与归属判定都吃它；O(n²) 无所谓，清单长度是个位数）。
bool holds(const std::vector<std::string>& xs, const std::string& x)
{
    return std::find(xs.begin(), xs.end(), x) != xs.end();
}

/// 图里有没有这枚附件 + 它报的格式（`format` 空串 = 图里没有）。
std::string graphFormat(const std::vector<GraphAttachmentInfo>& graph, const std::string& name)
{
    for (const auto& att : graph)
        if (att.name == name)
            return att.format;
    return {};
}

/// 这枚附件「该由哪枚门保证在场」的一句话（抛时用；不给死表，只给**该看哪里**的指向）。
const char* gateHint(const std::string& name)
{
    if (name == "rtgi_diffuse" || name == "rtgi_diffuse_full" || name == "rtgi_nrd_accum")
        return "它依赖 `rtgi.nrd_shape`（去噪尾在场才有这几枚）";
    if (name == "rtgi_signal")
        return "它只在**对照臂**（`rtgi.restir=false`）的图里（ReSTIR 臂没有 signal 这个中间量）";
    if (name == "rtgi_hitdist")
        return "它依赖去噪尾在场（`rtgi.restir && rtgi.nrd_shape`，判点 = `rtgiHitDistName`）";
    if (name == "rtgi_fixed" || name == "rtgi_fixed2")
        return "它依赖 `rtgi.restir`（resolve 的输出；`rtgi_fixed2` 是二阶矩那一路）";
    return "它依赖产生这枚附件的那条 pass 的门（`/state` 的 capabilities.attachments 是权威清单）";
}

}  // namespace

std::vector<GraphAttachmentInfo> parseStateAttachments(const std::string& stateJson)
{
    const nlohmann::json state = nlohmann::json::parse(stateJson, nullptr, false);
    const bool hasCap = !state.is_discarded() && state.is_object() && state.contains("capabilities")
        && state["capabilities"].is_object()
        && state["capabilities"].contains("attachments")
        && state["capabilities"]["attachments"].is_array();
    if (!hasCap)
        planFail("`GET /state` 里没有 `capabilities.attachments`（引擎版本与工具不匹配，或 RPC "
                 "回包被截）。**不返回空清单**：空清单会让 planner 把每一档都判成\"图里没有\"，"
                 "于是采出一份空臂而 stdout 上全是解释");
    std::vector<GraphAttachmentInfo> out;
    for (const auto& att : state["capabilities"]["attachments"]) {
        GraphAttachmentInfo info;
        info.name = att.value("name", std::string());
        info.kind = att.value("kind", std::string());
        info.format = att.value("format", std::string());
        info.width = att.value("width", 0u);
        info.height = att.value("height", 0u);
        info.bpp = RGL::rawImageFormatBytes(info.format);
        if (info.name.empty())
            planFail("capabilities.attachments 里有一项没有 `name`（回包形状不符，别猜它是谁）");
        out.push_back(std::move(info));
    }
    return out;
}

AttachmentPlan planCaptureAttachments(const std::vector<std::string>& tierNames,
    const std::vector<std::string>& extras, const std::vector<GraphAttachmentInfo>& graph)
{
    if (graph.empty())
        planFail("编译图的附件清单是**空的**（`parseStateAttachments` 拿到空数组）。没有清单就"
                 "没有\"哪档该跳过\"的依据，宁可不采也不出空产物");
    // 默认档 = 登记表前三枚；用户点过名的 = `--tiers`（整张表换掉）∪ `--attachments`（追加）。
    const std::vector<std::string> defaults = [&] {
        if (!tierNames.empty())
            return tierNames;
        std::vector<std::string> names;
        for (const auto& tier : regionDefaultLadder())
            names.push_back(tier.name);
        return names;
    }();
    AttachmentPlan plan;
    const auto consider = [&](const std::string& name, bool explicitName) {
        if (holds(plan.requested, name) || holds(plan.skippedDefault, name))
            return;   // 只留一次：两份同名产物会写同一个 .bin（引擎侧也会 400 点名）
        const std::string format = graphFormat(graph, name);
        if (format.empty()) {
            if (explicitName)
                planFail("点名的附件 `" + name + "` 不在编译图里。" + std::string(gateHint(name))
                         + "。要问\"这条臂到底有哪些\"：`GET /state` → capabilities.attachments"
                           "（本命令起跑时已经打过一份）");
            plan.skippedDefault.push_back(name);
            return;
        }
        if (const std::string why = regionTierFormatError(name, format); !why.empty())
            planFail("图里 `" + name + "` 报的格式与阶梯登记表不符 ⟹ " + why);
        plan.requested.push_back(name);
    };
    for (const auto& name : defaults)
        consider(name, /*explicitName = */ !tierNames.empty());
    for (const auto& name : extras)
        consider(name, /*explicitName = */ true);
    return plan;
}

}  // namespace RGL::imgqa
