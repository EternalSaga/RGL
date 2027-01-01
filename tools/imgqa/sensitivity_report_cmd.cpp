// sensitivity_report_cmd.cpp —— `imgqa sensitivity-report` 仪器层（dev-only report-only）。
//
// ## 命令形状（唯一口径 = cli_table_sensitivity.cpp + 本头注）
//   imgqa sensitivity-report --readback DIR --state PATH [--json PATH]
//
// 输入：`/readback` 输出目录（`manifest.json` + 每附件 KDXRAW01 `.bin`）与 `/state` 响应 JSON
// 存盘文件（`fsr.tunables` 6 旋钮 + `capabilities.passes[].name`）。输出：简化表到 stdout；
// `--json` 非空时落确定性 JSON（不含绝对路径/时间戳/耗时）。**报告不是判据阈值**：没有可调
// 判据 flag；退出码 0 = 报告生成且 `summary.ok`，1 = 报告生成但 `summary.ok=false`（仍写 JSON
// 并逐条打印 violation），输入/manifest/state 非法或缺失 = 抛异常（main 映射 rc=3）。
//
// 职责分界：纯解码/统计在 `sensitivity_report_metric.*`（不读盘不解析 JSON）；本 TU 只做
// manifest/state 读盘校验、12 float readout 解码、调 kdxbase `buildSensitivityReport`、出表与
// JSON。
#include "sensitivity_report_metric.h"

#include "cli.h"
#include "fmt.h"
#include "imgqa.h"
#include "imgqa_io.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

import raw_image;
import sensitivity_report;
import upscale_param_registry;
import upscale_types;

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

[[noreturn]] void bad(const std::string& what)
{
    throw std::runtime_error("sensitivity-report: " + what);
}

const json& member(const json& j, const char* key, const std::string& ctx)
{
    if (!j.is_object() || !j.contains(key))
        bad(ctx + " 缺字段 `" + key + "`");
    return j.at(key);
}

std::string strMember(const json& j, const char* key, const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_string() || v.get<std::string>().empty())
        bad(ctx + " 字段 `" + key + "` 必须是非空字符串");
    return v.get<std::string>();
}

uint32_t u32Member(const json& j, const char* key, const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_number_integer())
        bad(ctx + " 字段 `" + key + "` 必须是整数");
    const int64_t n = v.get<int64_t>();
    if (n <= 0 || n > 0xffffffffLL)
        bad(ctx + " 字段 `" + key + "` 必须是正整数（收到 " + std::to_string(n) + "）");
    return static_cast<uint32_t>(n);
}

float finiteFloatMember(const json& j, const char* key, const std::string& ctx)
{
    const json& v = member(j, key, ctx);
    if (!v.is_number())
        bad(ctx + " 字段 `" + key + "` 必须是数字");
    const double d = v.get<double>();
    const float f = static_cast<float>(d);
    if (!std::isfinite(d) || !std::isfinite(f))
        bad(ctx + " 字段 `" + key + "` 必须有限（收到 " + std::to_string(d) + "）");
    return f;
}

std::optional<uint32_t> optionalFrame(const json& j, const std::string& ctx)
{
    if (!j.is_object() || !j.contains("frame"))
        return std::nullopt;
    const json& v = j.at("frame");
    if (!v.is_number_integer() || v.get<int64_t>() < 0)
        bad(ctx + " 字段 `frame` 必须是非负整数");
    return static_cast<uint32_t>(v.get<int64_t>());
}

struct ManifestEntry {
    std::string name;
    std::string file;
    std::string format;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytesPerPixel = 0;
};

struct ManifestInfo {
    std::optional<uint32_t> frame;
    std::vector<ManifestEntry> attachments;
};

ManifestEntry parseManifestEntry(const json& entry, size_t i)
{
    const std::string ctx = "manifest.attachments[" + std::to_string(i) + "]";
    if (!entry.is_object())
        bad(ctx + " 不是对象");
    ManifestEntry e;
    e.name = strMember(entry, "name", ctx);
    e.file = strMember(entry, "file", ctx);
    e.format = strMember(entry, "format", ctx);
    e.width = u32Member(entry, "width", ctx);
    e.height = u32Member(entry, "height", ctx);
    e.bytesPerPixel = u32Member(entry, "bytesPerPixel", ctx);
    return e;
}

ManifestInfo loadManifest(const fs::path& dir)
{
    const std::string text = readTextFile(dir / "manifest.json",
        "sensitivity-report: 读不到 manifest.json: ");
    json root;
    try {
        root = json::parse(text);
    } catch (const json::parse_error& e) {
        bad("manifest.json 解析失败: " + std::string(e.what()));
    }
    if (!root.is_object())
        bad("manifest.json 根不是对象");
    const json& atts = member(root, "attachments", "manifest");
    if (!atts.is_array())
        bad("manifest 字段 `attachments` 必须是数组");
    ManifestInfo out;
    out.frame = optionalFrame(root, "manifest");
    for (size_t i = 0; i < atts.size(); ++i)
        out.attachments.push_back(parseManifestEntry(atts[i], i));
    return out;
}

struct StateInfo {
    std::optional<uint32_t> frame;
    UpscaleTunables tunables{};
    std::vector<std::string> passNames;
};

UpscaleTunables parseTunables(const json& root)
{
    const json& fsr = member(root, "fsr", "state");
    const json& t = member(fsr, "tunables", "state.fsr");
    const std::string ctx = "state.fsr.tunables";
    UpscaleTunables u{};
    u.sharpness = finiteFloatMember(t, "sharpness", ctx);
    u.velocityFactor = finiteFloatMember(t, "velocityFactor", ctx);
    u.reactivenessScale = finiteFloatMember(t, "reactivenessScale", ctx);
    u.shadingChangeScale = finiteFloatMember(t, "shadingChangeScale", ctx);
    u.accumulationAddedPerFrame = finiteFloatMember(t, "accumulationAddedPerFrame", ctx);
    u.minDisocclusionAccumulation = finiteFloatMember(t, "minDisocclusionAccumulation", ctx);
    // enableSharpening 保持默认（报告不使用它；只有 6 旋钮进语义梯度换算）。
    return u;
}

std::vector<std::string> parsePasses(const json& root)
{
    const json& caps = member(root, "capabilities", "state");
    const json& passes = member(caps, "passes", "state.capabilities");
    if (!passes.is_array())
        bad("state.capabilities 字段 `passes` 必须是数组");
    std::vector<std::string> out;
    out.reserve(passes.size());
    for (size_t i = 0; i < passes.size(); ++i) {
        const json& p = passes[i];
        const std::string ctx
            = "state.capabilities.passes[" + std::to_string(i) + "]";
        if (!p.is_object())
            bad(ctx + " 不是对象");
        out.push_back(strMember(p, "name", ctx));
    }
    return out;
}

StateInfo loadState(const fs::path& path)
{
    const std::string text = readTextFile(path, "sensitivity-report: 读不到 state 文件: ");
    json root;
    try {
        root = json::parse(text);
    } catch (const json::parse_error& e) {
        bad("state JSON 解析失败: " + std::string(e.what()));
    }
    if (!root.is_object())
        bad("state JSON 根不是对象");
    StateInfo out;
    out.frame = optionalFrame(root, "state");
    out.tunables = parseTunables(root);
    out.passNames = parsePasses(root);
    return out;
}

struct LoadedAttachment {
    ManifestEntry meta;
    Knodax::RawImageHeader header;
    std::vector<uint8_t> bytes;
};

LoadedAttachment loadAttachment(const fs::path& dir, const ManifestEntry& meta)
{
    LoadedAttachment out;
    out.meta = meta;
    const std::string prefix = "sensitivity-report: 读不到附件文件（" + meta.name + "）: ";
    out.bytes = readBinaryFile(dir / meta.file, prefix.c_str());
    const auto header = Knodax::parseRawImageHeader(out.bytes);
    if (!header)
        bad("附件 `" + meta.name + "` 的 raw 容器解析失败: " + meta.file
            + "（magic / 头布局 / payloadBytes / 文件长度任一不符）");
    out.header = *header;
    if (out.header.width != meta.width || out.header.height != meta.height)
        bad("附件 `" + meta.name + "` 尺寸 " + std::to_string(out.header.width) + "x"
            + std::to_string(out.header.height) + " ≠ manifest "
            + std::to_string(meta.width) + "x" + std::to_string(meta.height));
    if (out.header.formatTag != meta.format)
        bad("附件 `" + meta.name + "` 格式 `" + out.header.formatTag + "` ≠ manifest `"
            + meta.format + "`");
    if (out.header.bytesPerPixel != meta.bytesPerPixel)
        bad("附件 `" + meta.name + "` bytesPerPixel " + std::to_string(out.header.bytesPerPixel)
            + " ≠ manifest " + std::to_string(meta.bytesPerPixel));
    return out;
}

std::array<float, 12> decodeReadout(const std::vector<LoadedAttachment>& loaded)
{
    const LoadedAttachment* found = nullptr;
    for (const auto& a : loaded) {
        if (a.meta.name != "training_dparams_readout")
            continue;
        if (found != nullptr)
            bad("manifest 里出现多枚 `training_dparams_readout`");
        found = &a;
    }
    if (found == nullptr)
        bad("manifest 缺必需附件 `training_dparams_readout`（/readback 请求须点名它）");
    if (found->meta.format != "rgba32_sfloat" || found->meta.width != 3
        || found->meta.height != 1 || found->header.payloadBytes != 48
        || found->header.bytesPerPixel != 16)
        bad("`training_dparams_readout` 必须是 rgba32_sfloat 3×1 / 48B payload（实际 "
            + found->meta.format + " " + std::to_string(found->meta.width) + "x"
            + std::to_string(found->meta.height) + " / "
            + std::to_string(found->header.payloadBytes) + "B）");
    std::array<float, 12> values{};
    std::memcpy(values.data(), found->bytes.data() + Knodax::kRawImageHeaderBytes,
        sizeof(float) * values.size());
    return values;
}

struct AttachmentReport {
    ManifestEntry meta;
    SensitivityAttachmentStats stats;
    bool contributionMap = false;
};

std::vector<AttachmentReport> analyzeAttachments(const std::vector<LoadedAttachment>& loaded)
{
    std::vector<AttachmentReport> out;
    for (const auto& a : loaded) {
        if (!isFloatAttachmentFormat(a.meta.format))
            continue;  // 非浮点附件（ao / gbuffer_normal 等）跳过，不抛
        const std::span<const uint8_t> payload(a.bytes.data() + Knodax::kRawImageHeaderBytes,
            a.header.payloadBytes);
        const auto stats = analyzeFloatAttachment(a.meta.format, payload, a.meta.width,
            a.meta.height, "附件 `" + a.meta.name + "`");
        if (!stats)
            continue;
        AttachmentReport r;
        r.meta = a.meta;
        r.stats = *stats;
        r.contributionMap = a.meta.name.starts_with("training_");
        out.push_back(std::move(r));
    }
    return out;
}

json paramsJson(const SensitivityReport& report)
{
    json out = json::array();
    for (const auto& e : report.params) {
        json j;
        j["name"] = std::string(e.name);
        j["gradFieldIndex"] = static_cast<int>(e.gradFieldIndex);
        j["structuralZero"] = std::string(sensitivityStructuralZeroKindName(e.structuralZero));
        j["reason"] = std::string(e.reason);
        j["rawGradient"] = static_cast<double>(e.rawReadoutGradient);
        j["semanticGradient"] = static_cast<double>(e.semanticGradient);
        j["reachability"] = {{"forward", e.forwardReachable},
            {"adjoint", e.adjointReachable}, {"seeds", e.seedsReachable},
            {"missingPasses", e.missingPasses}};
        j["status"] = std::string(sensitivityParamStatusName(e.status));
        j["violation"] = e.violation;
        out.push_back(std::move(j));
    }
    return out;
}

json structuralZerosJson(const SensitivityReport& report)
{
    json out = json::array();
    for (const auto& e : report.params) {
        if (e.structuralZero == UpscaleStructuralZeroKind::none)
            continue;
        json j;
        j["name"] = std::string(e.name);
        j["kind"] = std::string(sensitivityStructuralZeroKindName(e.structuralZero));
        j["reason"] = std::string(e.reason);
        j["semanticGradient"] = static_cast<double>(e.semanticGradient);
        j["status"] = std::string(sensitivityParamStatusName(e.status));
        out.push_back(std::move(j));
    }
    return out;
}

json summaryJson(const SensitivityReport& report)
{
    return json{{"ok", report.ok}, {"active", report.activeCount},
        {"structuralZero", report.structuralZeroCount},
        {"unreachable", report.unreachableCount},
        {"declaredZeroButNonzero", report.declaredZeroButNonzeroCount},
        {"undeclaredZero", report.undeclaredZeroCount},
        {"nonFinite", report.nonFiniteCount}, {"readoutTailZero", report.readoutTailZero}};
}

json attachmentsJson(const std::vector<AttachmentReport>& attachments)
{
    json out = json::array();
    for (const auto& a : attachments) {
        json j;
        j["name"] = a.meta.name;
        j["format"] = a.meta.format;
        j["width"] = a.meta.width;
        j["height"] = a.meta.height;
        j["channels"] = a.stats.channels;
        j["pixels"] = a.stats.pixels;
        j["nonFinitePixels"] = a.stats.nonFinitePixels;
        j["nonzeroPixels"] = a.stats.nonzeroPixels;
        j["l1Norm"] = a.stats.l1Norm;
        j["l2Norm"] = a.stats.l2Norm;
        j["maxAbs"] = a.stats.maxAbs;
        j["meanAbs"] = a.stats.meanAbs;
        j["contributionMap"] = a.contributionMap;
        out.push_back(std::move(j));
    }
    return out;
}

json opLevelJson(const SensitivityReport& report,
    const std::vector<AttachmentReport>& attachments)
{
    json entries = json::array();
    for (const auto& e : report.params)
        entries.push_back(json{{"kind", "paramGradient"}, {"name", std::string(e.name)},
            {"value", static_cast<double>(e.semanticGradient)}});
    for (const auto& a : attachments) {
        if (!a.contributionMap)
            continue;
        entries.push_back(json{{"kind", "attachmentNorm"}, {"name", a.meta.name},
            {"l2Norm", a.stats.l2Norm}});
    }
    return json{{"status", "mvp_existing_adjacent_and_param_probes"},
        {"note",
            "MVP 列 6 参数语义梯度 + training_ 前缀附件 l2Norm；op 级全量 dL/dValue 等 recipe "
            "落地后补齐（数学视图计划阶段 2/3）"},
        {"entries", std::move(entries)}};
}

json buildReportJson(uint32_t frame, const SensitivityReport& report,
    const std::vector<AttachmentReport>& attachments)
{
    json values = json::array();
    for (const float v : report.readout)
        values.push_back(static_cast<double>(v));
    json root;
    root["note"] = "数学视图阶段2 dev-only 敏感度/归因报告；来源 = /readback KDXRAW01 + "
                   "/state；报告不是判据阈值";
    root["frame"] = frame;
    root["params"] = paramsJson(report);
    root["structuralZeros"] = structuralZerosJson(report);
    root["summary"] = summaryJson(report);
    root["readout"] = {{"values", std::move(values)}, {"tailZero", report.readoutTailZero}};
    root["attachments"] = attachmentsJson(attachments);
    root["opLevel"] = opLevelJson(report, attachments);
    return root;
}

void printParamsSection(const SensitivityReport& report)
{
    std::printf("  params:\n");
    for (const auto& e : report.params)
        std::printf("    %-32s %-24s semantic=%s raw=%s\n", std::string(e.name).c_str(),
            std::string(sensitivityParamStatusName(e.status)).c_str(),
            fx6(static_cast<double>(e.semanticGradient)).c_str(),
            fx6(static_cast<double>(e.rawReadoutGradient)).c_str());
}

void printTrainingAttachments(const std::vector<AttachmentReport>& attachments)
{
    std::printf("  training attachments:\n");
    for (const auto& a : attachments) {
        if (!a.contributionMap)
            continue;
        std::printf("    %-32s l2=%s maxAbs=%s\n", a.meta.name.c_str(),
            fx6(a.stats.l2Norm).c_str(), fx6(a.stats.maxAbs).c_str());
    }
}

void printViolations(const SensitivityReport& report)
{
    for (const auto& e : report.params) {
        if (!e.violation)
            continue;
        std::printf("  VIOLATION %s status=%s", std::string(e.name).c_str(),
            std::string(sensitivityParamStatusName(e.status)).c_str());
        if (!e.missingPasses.empty()) {
            std::printf(" missingPasses=[");
            for (size_t i = 0; i < e.missingPasses.size(); ++i)
                std::printf("%s%s", i ? "," : "", e.missingPasses[i].c_str());
            std::printf("]");
        }
        std::printf("\n");
    }
    if (!report.readoutTailZero)
        std::printf("  VIOLATION readoutTailZero=false（readout[6..11] 含非零值）\n");
}

void printReport(uint32_t frame, const SensitivityReport& report,
    const std::vector<AttachmentReport>& attachments)
{
    std::printf("sensitivity-report: frame=%u ok=%s\n", frame, report.ok ? "true" : "false");
    printParamsSection(report);
    printTrainingAttachments(attachments);
    printViolations(report);
    std::printf("  ok: %s\n", report.ok ? "true" : "false");
}

}  // namespace

int cmdSensitivityReport(const std::string& readbackDir, const std::string& statePath,
    const std::string& jsonPath)
{
    if (readbackDir.empty())
        bad("--readback 必须给 /readback 输出目录");
    if (statePath.empty())
        bad("--state 必须给 /state 响应 JSON 存盘文件");
    const fs::path dir(readbackDir);
    const ManifestInfo manifest = loadManifest(dir);
    const StateInfo state = loadState(statePath);
    std::vector<LoadedAttachment> loaded;
    loaded.reserve(manifest.attachments.size());
    for (const auto& meta : manifest.attachments)
        loaded.push_back(loadAttachment(dir, meta));
    const std::array<float, 12> readout = decodeReadout(loaded);
    std::vector<std::string_view> passViews;
    passViews.reserve(state.passNames.size());
    for (const auto& p : state.passNames)
        passViews.push_back(p);
    const SensitivityReport report = buildSensitivityReport(readout, state.tunables, passViews,
        upscaleBackwardCompletenessSpecs());
    const std::vector<AttachmentReport> attachments = analyzeAttachments(loaded);
    // 报告属于 readback 产物的帧：优先 manifest.frame（/readback 锚点帧），state.frame 只作缺省
    // （state 是在回读之后另发 /state 取的，可能已多跑一两帧；拿它会让确定性对拍漂）。
    const uint32_t frame = manifest.frame ? *manifest.frame : (state.frame ? *state.frame : 0u);
    const json root = buildReportJson(frame, report, attachments);
    printReport(frame, report, attachments);
    if (!jsonPath.empty()) {
        writeTextFile(jsonPath, root.dump(2) + "\n", "sensitivity-report: JSON 写不出去: ");
        std::printf("  JSON: %s\n", jsonPath.c_str());
    }
    return report.ok ? 0 : 1;
}

}  // namespace Knodax::imgqa
