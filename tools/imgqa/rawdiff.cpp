// rawdiff.cpp —— `imgqa rawdiff` 的**仪器层**：读四份 manifest / 四组 raw 容器、跑前置、出表 +
// JSON + 退出码。判据算术全在 rawdiff_metric.cpp（本文件一行都不重写）。
//
// ## 命令形状与目录语义（help 与错误文案的唯一口径）
// `imgqa rawdiff --a1 DIR --a2 DIR --b1 DIR --b2 DIR [--attachments n1,n2] [--json PATH]`
//   · `--a1`/`--a2` = **臂 A 的同构建两跑**；`--b1`/`--b2` = **臂 B 的同构建两跑**。
//     名字不是"四台机器"，是"两臂 × 每臂两跑"——少一跑就没有自校准地板。
//   · 跨臂对拍取 `--a1` vs `--b1`（两臂的主跑）；`--a2`/`--b2` 只用来量本臂抖动地板。
//   · 本机**不启引擎**：输入是已经落好盘的四份产物（manifest.json + raw_<name>.bin + PNG）。
//   · `--attachments` 缺省 = 四份清单并集（前置先核对四份集合相等）；给了就只判这些，四份里
//     缺哪枚就点名哪个目录。
//
// ## 为什么前置是抛而不是 FAIL（rc=3 vs rc=1）
// 同落帧不等 / 附件集合不等 / 几何与格式四份不一 / 缺附件，都意味着**输入根本不可比**；
// 继续出 PASS/FAIL 会把"没跑对"伪装成"判据结论"。与 readback / blend-lit 同惯例：前置抛，
// 判据 FAIL 才 rc=1。
#include "rawdiff.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // parseRawImageHeader / kRawImageHeaderBytes（容器解析唯一出处）

#include <nlohmann/json.hpp>

namespace RGL::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::vector<uint8_t> readFileBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到文件: " + p.string());
    return std::vector<uint8_t>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

/// manifest 顶层形状——字段校验与文案口径照 readback.cpp::requireManifestDocument，
/// 唯一差别：**不假设 attachments 恰 3 条**（rawdiff 判任意枚 debug 附件）。
void requireManifestDocument(const json& m, const fs::path& path)
{
    if (!m.is_object())
        throw std::runtime_error("manifest 顶层不是对象: " + path.string());
    for (const char* key : {"version", "frame", "renderOrigin", "camera", "attachments"})
        if (!m.contains(key))
            throw std::runtime_error("manifest 缺字段 `" + std::string(key) + "`: "
                + path.string());
    if (!m["renderOrigin"].is_array() || m["renderOrigin"].size() != 3)
        throw std::runtime_error("manifest.renderOrigin 不是三元数组: " + path.string());
    const auto& cam = m["camera"];
    if (!cam.is_object() || !cam.contains("position") || !cam.contains("target")
        || !cam.contains("fovDegrees"))
        throw std::runtime_error("manifest.camera 缺 position/target/fovDegrees: "
            + path.string());
    if (!m["attachments"].is_array())
        throw std::runtime_error("manifest.attachments 不是数组: " + path.string());
    if (!m["frame"].is_number_unsigned())
        throw std::runtime_error("manifest.frame 不是无符号整数: " + path.string());
}

RawDiffAttachmentMeta parseManifestEntry(const json& a, const fs::path& path)
{
    for (const char* key :
        {"name", "file", "png", "format", "width", "height", "bytesPerPixel"})
        if (!a.contains(key))
            throw std::runtime_error("manifest.attachments 某条缺字段 `" + std::string(key)
                + "`: " + path.string());
    RawDiffAttachmentMeta e;
    e.name = a["name"].get<std::string>();
    e.file = a["file"].get<std::string>();
    e.format = a["format"].get<std::string>();
    e.width = a["width"].get<uint32_t>();
    e.height = a["height"].get<uint32_t>();
    e.bytesPerPixel = a["bytesPerPixel"].get<uint32_t>();
    return e;
}

RawDiffManifestFacts loadManifest(const std::string& dir)
{
    const fs::path path = fs::path(dir) / "manifest.json";
    json m;
    try {
        m = json::parse(readFileText(path));
    } catch (const std::exception& e) {
        throw std::runtime_error("manifest 不是合法 JSON: " + path.string() + "（"
            + e.what() + "）");
    }
    requireManifestDocument(m, path);
    RawDiffManifestFacts out;
    out.frame = m["frame"].get<uint32_t>();
    for (const auto& a : m["attachments"])
        out.attachments.push_back(parseManifestEntry(a, path));
    return out;
}

std::array<RawDiffManifestFacts, 4> loadAllManifests(
    const std::array<std::string, 4>& dirs)
{
    std::array<RawDiffManifestFacts, 4> out;
    for (size_t i = 0; i < dirs.size(); ++i)
        out[i] = loadManifest(dirs[i]);
    return out;
}

/// `--attachments a,b` → 去空白、去空串；空串（没给 flag）= 调用方改用并集。
std::vector<std::string> splitAttachments(const std::string& csv)
{
    std::vector<std::string> out;
    std::string cur;
    for (const char ch : csv + std::string(",")) {
        if (ch == ',') {
            const size_t first = cur.find_first_not_of(" \t");
            if (first != std::string::npos)
                out.push_back(cur.substr(first, cur.find_last_not_of(" \t") - first + 1));
            cur.clear();
        } else {
            cur += ch;
        }
    }
    return out;
}

const RawDiffAttachmentMeta* findMeta(const RawDiffManifestFacts& run, const std::string& name)
{
    for (const auto& m : run.attachments)
        if (m.name == name)
            return &m;
    return nullptr;
}

/// 一个目录里的一枚附件 → 已解析容器。容器头与 manifest 的对账在这里（不抄头偏移）。
RawDiffLayer loadLayer(const std::string& dir, const RawDiffAttachmentMeta& meta)
{
    const fs::path path = fs::path(dir) / meta.file;
    const auto bytes = readFileBytes(path);
    const auto header = RGL::parseRawImageHeader(bytes);
    if (!header)
        throw std::runtime_error("raw 容器解析失败: " + path.string()
            + "（magic / 头布局 / payloadBytes / 文件长度任一不符；只走 raw_image 的解析器）");
    if (header->width != meta.width || header->height != meta.height
        || header->formatTag != meta.format || header->bytesPerPixel != meta.bytesPerPixel)
        throw std::runtime_error("容器 ↔ manifest 不一致: " + path.string()
            + " 容器 " + std::to_string(header->width) + "x" + std::to_string(header->height)
            + " " + header->formatTag + " bpp=" + std::to_string(header->bytesPerPixel)
            + "；manifest " + std::to_string(meta.width) + "x" + std::to_string(meta.height)
            + " " + meta.format + " bpp=" + std::to_string(meta.bytesPerPixel));
    RawDiffLayer layer;
    layer.name = meta.name;
    layer.width = header->width;
    layer.height = header->height;
    layer.bytesPerPixel = header->bytesPerPixel;
    layer.formatTag = header->formatTag;
    layer.payload.assign(bytes.begin() + RGL::kRawImageHeaderBytes, bytes.end());
    return layer;
}

/// 同枚附件在四个目录里的容器（manifest 顺序不承诺一致，按名字定位）。
std::array<RawDiffLayer, 4> fourLayersOf(const std::array<std::vector<RawDiffLayer>, 4>& layers,
    const std::string& name)
{
    std::array<RawDiffLayer, 4> one;
    for (size_t i = 0; i < 4; ++i) {
        const auto& vec = layers[i];
        size_t at = 0;
        for (; at < vec.size(); ++at)
            if (vec[at].name == name)
                break;
        if (at == vec.size())
            throw std::runtime_error("容器里找不到附件 '" + name + "'（目录 "
                + std::string(kRawDiffDirLabels[i]) + "）——前置通过后不应发生");
        one[i] = vec[at];
    }
    return one;
}

json metricsJson(const RawDiffMetrics& m)
{
    return {{"cellsDiff", m.cellsDiff}, {"maxUlp", m.maxUlp}, {"maxAbs", m.maxAbs},
        {"signMismatch", m.signMismatch}, {"nonFiniteMismatch", m.nonFiniteMismatch}};
}

json rowJson(const std::string& name, const RawDiffAttachmentMeta& meta,
    const RawDiffVerdict& v)
{
    return {{"name", name}, {"format", meta.format}, {"width", meta.width},
        {"height", meta.height},
        {"class", v.cls == RawDiffClass::Deterministic ? "deterministic" : "jittery"},
        {"armA", metricsJson(v.armA)}, {"armB", metricsJson(v.armB)},
        {"floor", metricsJson(v.floor)}, {"cross", metricsJson(v.cross)},
        {"pass", v.pass}, {"why", v.why}};
}

void requireDirs(const std::array<std::string, 4>& dirs)
{
    for (size_t i = 0; i < dirs.size(); ++i)
        if (dirs[i].empty())
            throw std::runtime_error(std::string("必须给 ") + kRawDiffDirLabels[i]
                + " 目录（四个目录 = 两臂 × 每臂两跑）");
}

/// 附件名单：给了 --attachments 就用它（前置负责点名缺哪个目录的哪枚）；没给就用并集。
std::vector<std::string> resolveSelected(const std::array<RawDiffManifestFacts, 4>& runs,
    const std::string& attachmentsCsv)
{
    std::vector<std::string> selected = splitAttachments(attachmentsCsv);
    if (const std::string e = rawdiffPreconditionError(runs, selected); !e.empty())
        throw std::runtime_error(e);
    if (selected.empty())
        for (const auto& m : runs[0].attachments)
            selected.push_back(m.name);
    return selected;
}

std::array<std::vector<RawDiffLayer>, 4> loadAllLayers(
    const std::array<std::string, 4>& dirs, const std::array<RawDiffManifestFacts, 4>& runs)
{
    std::array<std::vector<RawDiffLayer>, 4> layers;
    for (size_t i = 0; i < 4; ++i)
        for (const auto& meta : runs[i].attachments)
            layers[i].push_back(loadLayer(dirs[i], meta));
    return layers;
}

/// 一枚附件：算三对差 → 裁决 → 打印一行 → 追加 JSON；返回更新后的 allPass 累积量。
bool judgeAndAppend(json& out, size_t idx, const std::string& name,
    const std::array<RawDiffManifestFacts, 4>& runs,
    const std::array<std::vector<RawDiffLayer>, 4>& layers, bool allPass)
{
    const auto* meta = findMeta(runs[0], name);
    const auto one = fourLayersOf(layers, name);
    const RawDiffVerdict v = rawdiffJudge(rawdiffCompare(one[0], one[1]),
        rawdiffCompare(one[2], one[3]), rawdiffCompare(one[0], one[2]));
    std::printf("    [%zu] %s\n", idx, rawdiffRowText(name, meta->format, meta->width,
        meta->height, v).c_str());
    out["rows"].push_back(rowJson(name, *meta, v));
    return allPass && v.pass;
}

void writeJson(const std::string& path, const json& out)
{
    std::ofstream f(path);
    if (!f)
        throw std::runtime_error("写不了 --json 文件: " + path);
    f << out.dump(2) << "\n";
    std::printf("  JSON → %s\n", path.c_str());
}

}  // namespace

int cmdRawdiff(const std::string& a1, const std::string& a2, const std::string& b1,
    const std::string& b2, const std::string& attachmentsCsv, const std::string& jsonPath)
{
    std::printf("rawdiff —— 两臂各两次同构建回读的 raw 附件逐位对拍（不启引擎）\n");
    std::printf("  --a1/--a2 = 臂 A 的两跑，--b1/--b2 = 臂 B 的两跑；跨臂对拍 = a1 vs b1\n");
    const std::array<std::string, 4> dirs{a1, a2, b1, b2};
    requireDirs(dirs);
    const auto runs = loadAllManifests(dirs);
    const auto selected = resolveSelected(runs, attachmentsCsv);
    std::printf("  同落帧 frame=%u；判 %zu 枚附件\n", runs[0].frame, selected.size());
    const auto layers = loadAllLayers(dirs, runs);

    json out;
    out["frame"] = runs[0].frame;
    out["dirs"] = {{"a1", a1}, {"a2", a2}, {"b1", b1}, {"b2", b2}};
    out["attachments"] = selected;
    out["rows"] = json::array();
    bool allPass = true;
    std::printf("\n  附件读数（A=a1↔a2 · B=b1↔b2 · cross=a1↔b1）：\n");
    for (size_t idx = 0; idx < selected.size(); ++idx)
        allPass = judgeAndAppend(out, idx, selected[idx], runs, layers, allPass);
    out["pass"] = allPass;
    std::printf("\n  %s —— %zu 枚附件\n",
        allPass ? "全部 PASS" : "有附件 FAIL", selected.size());
    if (!jsonPath.empty())
        writeJson(jsonPath, out);
    return allPass ? 0 : 1;
}

}  // namespace RGL::imgqa
