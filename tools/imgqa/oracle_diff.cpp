// oracle_diff.cpp —— `imgqa fsr-oracle` 的**仪器层**：读两份 dump 目录（manifest + raw 容器）、
// 前置对账、把读数交给纯判据层（oracle_diff_metric.cpp）、出表 + JSON + 退出码。
//
// 命令形状（help 与错误文案唯一口径 → cli_table_oracle.cpp）：
//   imgqa fsr-oracle --ref DIR --cand DIR [--json PATH]
//   · 两个目录各有 manifest.json + raw_*.bin（阶段 2 夹具 `fsr_oracle` 的产物）。
//   · 前置不满足（schema/设备/排列/场景/附件集合/几何）一律抛 rc=3：输入不可比，
//     继续出 PASS/FAIL 会把「没跑对」伪装成判据结论（同 rawdiff/readback 惯例）。
//   · 判据 FAIL（A 档逐位不等 / A0 结构不等 / B 档缺预算或超预算）= rc=1。
#include "oracle_diff.h"
#include "imgqa_io.h"  // readTextFile / readBinaryFile / writeTextFile

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // parseRawImageHeader / kRawImageHeaderBytes（容器解析唯一出处）

#include <nlohmann/json.hpp>

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

void requireKeys(const json& obj, const std::vector<const char*>& keys, const fs::path& path)
{
    if (!obj.is_object())
        throw std::runtime_error("manifest 某节不是对象: " + path.string());
    for (const char* k : keys)
        if (!obj.contains(k))
            throw std::runtime_error("manifest 缺字段 `" + std::string(k) + "`: "
                + path.string());
}

json loadManifestJson(const std::string& dir)
{
    const fs::path path = fs::path(dir) / "manifest.json";
    const std::string text = readTextFile(path);
    json m;
    try {
        m = json::parse(text);
    } catch (const std::exception& e) {
        throw std::runtime_error("manifest 不是合法 JSON: " + path.string() + "（"
            + e.what() + "）");
    }
    requireKeys(m, {"schema", "device", "permutation", "scenario", "nonBitExact", "frame",
                   "frameIndexBits", "resourceFrameIndex", "reset", "resetAccumulation",
                   "enableSharpening", "dispatchBits", "constantsBits", "spdBits", "rcasBits",
                   "resources", "actions", "passes", "pingPong", "inputs", "attachments"},
        path);
    requireKeys(m["device"], {"name"}, path);
    return m;
}

void addSection(OracleFacts& f, const json& m, const char* key)
{
    if (!m.contains(key))
        throw std::runtime_error(std::string("manifest 缺 A0 结构节 `") + key + "`");
    f.structuralSections.emplace_back(key, m[key].dump());
}

OracleFacts parseFacts(const std::string& dir)
{
    json m = loadManifestJson(dir);
    OracleFacts f;
    f.schema = m["schema"].get<std::string>();
    f.scenario = m["scenario"].get<std::string>();
    f.policy = m.contains("policy") ? m["policy"].get<std::string>() : std::string();
    f.tier = m.contains("tier") ? m["tier"].get<std::string>() : std::string();
    f.deviceName = m["device"]["name"].get<std::string>();
    f.permutationJson = m["permutation"].dump();
    f.nonBitExact = m["nonBitExact"].get<bool>();
    f.frame = m["frame"].get<uint32_t>();

    // A0 结构面 = 资源/pass/动作/绑定/常量位/输入 sha/帧相位（跨实现逐位相等）
    for (const char* key : {"resources", "actions", "passes", "pingPong", "constantsBits",
             "spdBits", "rcasBits", "dispatchBits", "inputs"})
        addSection(f, m, key);
    json frameSec = {
        {"frame", m["frame"]},
        {"frameIndexBits", m["frameIndexBits"]},
        {"resourceFrameIndex", m["resourceFrameIndex"]},
        {"reset", m["reset"]},
        {"resetAccumulation", m["resetAccumulation"]},
        {"enableSharpening", m["enableSharpening"]},
    };
    f.structuralSections.emplace_back("frame-phase", frameSec.dump());
    return f;
}

void parseBudget(const json& a, OracleLayer& layer, const fs::path& path)
{
    if (!a.contains("budget") || a["budget"].is_null()) {
        layer.budgetError = "未声明预算（B 档 budget 为 null/缺失）: " + layer.name;
        return;
    }
    const json& b = a["budget"];
    if (!b.is_object()) {
        layer.budgetError = "budget 不是对象: " + layer.name + " (" + path.string() + ")";
        return;
    }
    for (const char* key : {"maxAbs", "maxUlp", "diffPixelRatio"}) {
        if (!b.contains(key) || !b[key].is_number() || b[key].get<double>() < 0.0) {
            layer.budgetError = "budget 缺字段/非法 `" + std::string(key) + "`: " + layer.name;
            return;
        }
    }
    layer.hasBudget = true;
    layer.budgetMaxAbs = b["maxAbs"].get<double>();
    layer.budgetMaxUlp = b["maxUlp"].get<double>();
    layer.budgetDiffPixelRatio = b["diffPixelRatio"].get<double>();
    if (b.contains("energyRatio") && b["energyRatio"].is_number()
        && b["energyRatio"].get<double>() >= 0.0) {
        layer.hasBudgetEnergyRatio = true;
        layer.budgetEnergyRatio = b["energyRatio"].get<double>();
    }
    if (b.contains("centroidPx") && b["centroidPx"].is_number()
        && b["centroidPx"].get<double>() >= 0.0) {
        layer.hasBudgetCentroidPx = true;
        layer.budgetCentroidPx = b["centroidPx"].get<double>();
    }
}

std::vector<OracleLayer> parseLayers(const std::string& dir, const json& m)
{
    std::vector<OracleLayer> out;
    for (const auto& a : m["attachments"]) {
        const fs::path mpath = fs::path(dir) / "manifest.json";
        requireKeys(a, {"name", "file", "pass", "resource", "criterion", "format", "width",
                       "height", "bytesPerPixel", "tier"},
            mpath);
        OracleLayer l;
        l.name = a["name"].get<std::string>();
        l.pass = a["pass"].get<std::string>();
        l.resource = a["resource"].get<std::string>();
        l.criterion = a["criterion"].get<std::string>();
        l.format = a["format"].get<std::string>();
        l.width = a["width"].get<uint32_t>();
        l.height = a["height"].get<uint32_t>();
        l.bytesPerPixel = a["bytesPerPixel"].get<uint32_t>();
        l.tier = a["tier"].get<std::string>();
        if (a.contains("downgradedFrom") && a["downgradedFrom"].is_string())
            l.downgradedFrom = a["downgradedFrom"].get<std::string>();
        if (a.contains("downgradeReason") && a["downgradeReason"].is_string())
            l.downgradeReason = a["downgradeReason"].get<std::string>();
        parseBudget(a, l, mpath);
        const fs::path rpath = fs::path(dir) / a["file"].get<std::string>();
        const auto bytes = readBinaryFile(rpath);
        const auto header = Knodax::parseRawImageHeader(bytes);
        if (!header)
            throw std::runtime_error("raw 容器解析失败: " + rpath.string()
                + "（只走 raw_image 的解析器）");
        if (header->width != l.width || header->height != l.height
            || header->formatTag != l.format || header->bytesPerPixel != l.bytesPerPixel)
            throw std::runtime_error("容器 ↔ manifest 不一致: " + rpath.string());
        l.payload.assign(bytes.begin() + Knodax::kRawImageHeaderBytes, bytes.end());
        out.push_back(std::move(l));
    }
    return out;
}

const OracleLayer* findLayer(const OracleFacts& f, const std::string& name)
{
    for (const auto& l : f.layers)
        if (l.name == name) return &l;
    return nullptr;
}

json metricsJson(const OracleVerdict& v)
{
    return {{"cellsDiff", v.metrics.cellsDiff}, {"diffPixelRatio", v.metrics.diffPixelRatio},
        {"maxUlp", v.metrics.maxUlp}, {"maxAbs", v.metrics.maxAbs},
        {"signMismatch", v.metrics.signMismatch},
        {"nonFiniteMismatch", v.metrics.nonFiniteMismatch},
        {"energyRatio", v.metrics.energyRatio}, {"centroidPx", v.metrics.centroidPx}};
}

void writeJson(const std::string& path, const json& out)
{
    writeTextFile(path, out.dump(2) + "\n");
    std::printf("  JSON → %s\n", path.c_str());
}

bool reportStructureOnlyLayers(const OracleFacts& ref, json& out)
{
    out["verifiedCount"] = 0;
    out["skippedCount"] = ref.layers.size();
    for (const auto& rl : ref.layers) {
        // 占位内容档（tier=UNVERIFIED）不参与 A1/B 判据：只标 SKIP，不进 rc。
        std::printf("    SKIP [STRUCT] %s — 结构面模式跳过 raw 判据\n", rl.name.c_str());
        out["rows"].push_back({{"name", rl.name}, {"tier", "SKIP"}, {"informational", true},
            {"pass", true}, {"why", "structure-only：内容附件不参与判据"},
            {"metrics", json::object()}});
    }
    return true;
}

bool judgeAllLayers(const OracleFacts& ref, const OracleFacts& cand, json& out)
{
    bool allPass = true;
    size_t verifiedTotal = 0;
    size_t skippedTotal = 0;
    for (const auto& rl : ref.layers) {
        const OracleLayer* cl = findLayer(cand, rl.name);
        const OracleVerdict v = oracleJudge(ref, rl, cand, *cl);
        std::printf("    %s\n", oracleRowText(rl, v).c_str());
        if (v.skipped) {
            ++skippedTotal;
            out["rows"].push_back({{"name", rl.name}, {"tier", v.tierUsed},
                {"informational", true}, {"skipped", true}, {"pass", false},
                {"why", v.why}, {"metrics", metricsJson(v)}});
            continue;
        }
        ++verifiedTotal;
        out["rows"].push_back({{"name", rl.name}, {"tier", v.tierUsed},
            {"informational", v.informational}, {"skipped", false}, {"pass", v.pass},
            {"why", v.why}, {"metrics", metricsJson(v)}});
        allPass = allPass && v.pass;
    }
    out["verifiedCount"] = verifiedTotal;
    out["skippedCount"] = skippedTotal;
    if (verifiedTotal == 0) {
        // UNVERIFIED 层不得被算作 PASS 判据：一份全部 UNVERIFIED 的 cand 没有已验证层，
        // 不能因为"没判到失败"就出 PASS。
        std::printf("    FAIL [GLOBAL] 没有可判的已验证层（全部 %zu 层 SKIP/UNVERIFIED）\n",
            skippedTotal);
        allPass = false;
    }
    return allPass;
}

/// A0 结构面对账 + 出表；返回结构面是否 PASS。
bool reportStructural(const OracleFacts& ref, const OracleFacts& cand, json& out)
{
    const std::string structural = oracleStructuralDiff(ref, cand);
    const bool structPass = structural.empty();
    std::printf("  %s [A0] manifest-structure — %s\n", structPass ? "PASS" : "FAIL",
        structPass ? "resources/actions/passes/pingPong/constants/frame-phase 逐节相等"
                   : structural.c_str());
    out["structural"] = {{"pass", structPass}, {"why", structural}};
    return structPass;
}

}  // namespace

int cmdFsrOracle(const std::string& refDir, const std::string& candDir,
    const std::string& jsonPath, bool structureOnly)
{
    std::printf("fsr-oracle —— FSR 逐 pass oracle dump 按档对拍（不启引擎）\n");
    std::printf("  --ref/--cand = 两份 dump 目录（manifest.json + raw_*.bin）\n");
    if (structureOnly)
        std::printf("  --structure-only = 只判 A0 manifest 结构面（逐附件 raw 判据 SKIP）\n");
    if (refDir.empty() || candDir.empty())
        throw std::runtime_error("必须同时给 --ref 与 --cand（两份 dump 目录）");

    OracleFacts ref = parseFacts(refDir);
    OracleFacts cand = parseFacts(candDir);
    ref.layers = parseLayers(refDir, loadManifestJson(refDir));
    cand.layers = parseLayers(candDir, loadManifestJson(candDir));
    const std::string pre = oraclePreconditionError(ref, cand, structureOnly);
    if (!pre.empty())
        throw std::runtime_error("fsr-oracle 前置不满足：" + pre);
    std::printf("  scenario=%s device=%s nonBitExact=%s attachments=%zu%s\n",
        ref.scenario.c_str(), ref.deviceName.c_str(), ref.nonBitExact ? "true" : "false",
        ref.layers.size(), structureOnly ? " (structure-only)" : "");

    json out;
    out["scenario"] = ref.scenario;
    out["device"] = ref.deviceName;
    out["nonBitExact"] = ref.nonBitExact;
    out["structureOnly"] = structureOnly;
    out["refDir"] = refDir;
    out["candDir"] = candDir;
    out["rows"] = json::array();
    const bool structPass = reportStructural(ref, cand, out);
    const bool layersPass = structureOnly ? reportStructureOnlyLayers(ref, out)
                                          : judgeAllLayers(ref, cand, out);
    const bool allPass = structPass && layersPass;
    out["pass"] = allPass;
    const size_t verified = out.contains("verifiedCount")
        ? out["verifiedCount"].get<size_t>() : ref.layers.size();
    const size_t skipped = out.contains("skippedCount")
        ? out["skippedCount"].get<size_t>() : 0u;
    std::printf("\n  %s —— %zu 枚附件（A0 结构 %s；已验证 %zu / SKIP %zu）\n",
        allPass ? "全部 PASS" : "有判据 FAIL", ref.layers.size(),
        structPass ? "PASS" : "FAIL", verified, skipped);
    if (!jsonPath.empty()) writeJson(jsonPath, out);
    return allPass ? 0 : 1;
}

}  // namespace Knodax::imgqa
