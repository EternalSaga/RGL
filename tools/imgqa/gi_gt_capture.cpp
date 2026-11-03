// gi_gt_capture.cpp —— 两段共用的读盘 / manifest 解析 / 陈旧产物删除（缝 → .h）。
#include "gi_gt_capture.h"

#include "gi_gt.h"
#include "gi_gt_probe_direct.h"  // kGiGtProbeDirectName（起跑前一并删除的启动期产物）
#include "rtgi_grid.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

import raw_image;  // kRawReadbackAttachments（附件顺序契约）

namespace RGL::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::array<double, 3> readVec3(const json& j, const char* what)
{
    if (!j.is_array() || j.size() != 3)
        throw std::runtime_error(std::string("gi-gt: ") + what + " 不是三元数组");
    std::array<double, 3> out{};
    for (int a = 0; a < 3; ++a) {
        out[a] = j.at(static_cast<size_t>(a)).get<double>();
        if (!std::isfinite(out[a]))
            throw std::runtime_error(std::string("gi-gt: ") + what + " 含非有限值");
    }
    return out;
}

}  // namespace

std::string readGiGtFileText(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("gi-gt: 读不到文件 " + path.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::vector<uint8_t> readGiGtFileBytes(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("gi-gt: 读不到文件 " + path.string());
    return std::vector<uint8_t>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

ReadbackFrameSize parseGiGtStateSize(const std::string& body)
{
    json s;
    try {
        s = json::parse(body);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("gi-gt: GET /state 不是合法 JSON（") + e.what()
            + "）");
    }
    if (!s.is_object() || !s.contains("render"))
        throw std::runtime_error("gi-gt: GET /state 缺 render 段");
    ReadbackFrameSize v;
    v.width = s["render"].at("renderWidth").get<uint32_t>();
    v.height = s["render"].at("renderHeight").get<uint32_t>();
    return v;
}

std::array<double, 3> parseGiGtManifestOrigin(const std::string& body,
    std::vector<ReadbackManifestEntry>& entries)
{
    json m;
    try {
        m = json::parse(body);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("gi-gt: manifest 不是合法 JSON（") + e.what() + "）");
    }
    if (!m.is_object())
        throw std::runtime_error("gi-gt: manifest 顶层不是对象");
    for (const char* key : {"version", "frame", "renderOrigin", "camera", "attachments"})
        if (!m.contains(key))
            throw std::runtime_error(std::string("gi-gt: manifest 缺字段 `") + key + "`");
    const auto origin = readVec3(m["renderOrigin"], "manifest.renderOrigin");
    const auto& atts = m["attachments"];
    if (!atts.is_array() || atts.size() != 3)
        throw std::runtime_error("gi-gt: manifest.attachments 不是 3 条");
    for (const auto& a : atts) {
        for (const char* key :
            {"name", "file", "png", "format", "width", "height", "bytesPerPixel"})
            if (!a.contains(key))
                throw std::runtime_error(std::string("gi-gt: manifest.attachments 某条缺 `")
                    + key + "`");
        entries.push_back(ReadbackManifestEntry{a["name"].get<std::string>(),
            a["format"].get<std::string>(), a["width"].get<uint32_t>(),
            a["height"].get<uint32_t>(), a["bytesPerPixel"].get<uint32_t>()});
    }
    return origin;
}

void requireGiGtBundleFiles(const ReadbackBundle& bundle)
{
    const size_t n = RGL::kRawReadbackAttachments.size();
    if (bundle.files.size() != n || bundle.pngs.size() != n || bundle.manifest.empty())
        throw std::runtime_error("gi-gt: /readback 回包条数不对（files/pngs/manifest）");
    for (const auto& f : bundle.files)
        if (!fs::exists(f))
            throw std::runtime_error("gi-gt: /readback 返回的 .bin 不存在: " + f);
    if (!fs::exists(bundle.manifest))
        throw std::runtime_error("gi-gt: /readback 返回的 manifest 不存在: " + bundle.manifest);
}

std::vector<uint8_t> readGiGtBin(const fs::path& path, const char* what)
{
    if (!fs::exists(path))
        throw std::runtime_error("gi-gt: 读不到 " + path.string() + "——" + what
            + "（rtgi 门没开 / RT 能力不齐 / 烘焙崩在落盘之前？）");
    return readGiGtFileBytes(path);
}

void clearGiGtStaleArtifacts(uint32_t raysHigh, const char* outRoot)
{
    const fs::path root = fs::path(buildRglDir());
    std::error_code ec;
    const std::string names[] = {gridCellsName(raysHigh), gridSurfaceCellsName(raysHigh),
        kGiGtGtTotalName, kGiGtGtBounceName, kGiGtGtSkyName, kGiGtGtUnoccName,
        kGiGtProbesName, kGridRaysName, kGiGtGtSkySamplesName, kGiGtGtSkyProbesName,
        kGiGtProbeDirectName,
        // 表面档三件（阶段 1 坐标 / 阶段 2 cells / 表面档 direct）：`writeIfChanged` 让陈旧
        // 文件长得和新鲜产物一模一样，而表面臂的三方互推只在「同一次 run」上成立——上一轮
        // 留下的任何一件都会让 J1 在跨轮拼配上照样绿。一并删除（bistro 段门开必重生）。
        kGiGtSurfaceProbesName, kGiGtSurfaceCellsName, kGiGtProbeDirectSurfaceName};
    for (const auto& name : names)
        fs::remove(root / name, ec);
    fs::remove_all(root / outRoot, ec);
}

std::string giGtFixed2(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

std::string giGtFixed4(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%+.4f", v);
    return buf;
}

std::string giGtPct(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4f%%", 100.0 * v);
    return buf;
}

}  // namespace RGL::imgqa
