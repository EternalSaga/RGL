// selftest_sensitivity.cpp —— `sensitivity-report`（数学视图阶段 2 第 1 步）自检段。
//
// 缝 = 被测层（照 `selftest_seq.cpp` 的拆法）：先喂合成字节直打纯解码/统计层
// （`sensitivity_report_metric.cpp`：四种浮点格式闭式值 / 非有限不计入范数但计数 / 未知格式
// 跳过 / 长度不符抛），再用临时目录里的合成 manifest + state + KDXRAW01 夹具端到端打
// `cmdSensitivityReport`（JSON 字段、rc=0/1 语义、反锚 declaredZeroButNonzero、缺输入抛）。
// 不启引擎；名字是 `check...` 挂在外层 test 里（不占 cmdSelftest 路由位）。
//
// ## 变异红线（哪个变异让我红）
//  M1. half 解码用错端序或系数 → rgbaf16/rf16 闭式用例红；
//  M2. 非有限像素仍计入 l1/l2/max（或漏计 nonFinitePixels）→ 非有限用例红；
//  M3. 未知格式抛而不是跳过 → 未知格式用例红；
//  M4. readout 原值/尾部检查或结构零分类写错 → 反锚 declaredZeroButNonzero rc/JSON 红；
//  M5. 非浮点附件（ao）也进 attachments 数组 → 附件闭式计数用例红。
#include "selftest.h"

#include "cli.h"
#include "imgqa.h"
#include "imgqa_io.h"
#include "sensitivity_report_metric.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

import raw_image;
import upscale_param_registry;

namespace Knodax::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

void putHalf(std::vector<uint8_t>& out, uint16_t bits)
{
    out.push_back(static_cast<uint8_t>(bits & 0xFFu));
    out.push_back(static_cast<uint8_t>(bits >> 8));
}

void putF32(std::vector<uint8_t>& out, float v)
{
    const size_t at = out.size();
    out.resize(at + sizeof(float));
    std::memcpy(out.data() + at, &v, sizeof(v));
}

std::vector<std::string> allDeclaredPassStrings()
{
    std::vector<std::string> out;
    auto add = [&out](std::string_view name) {
        if (name.empty())
            return;
        const std::string s{name};
        for (const auto& e : out)
            if (e == s)
                return;
        out.push_back(s);
    };
    for (const auto& spec : upscaleBackwardCompletenessSpecs()) {
        for (const auto p : spec.forwardPasses)
            add(p);
        for (const auto p : spec.adjointPasses)
            add(p);
        for (const auto p : spec.adjointSeedPasses)
            add(p);
    }
    return out;
}

void writeRaw(const fs::path& p, uint32_t w, uint32_t h, const std::string& fmt,
    const std::vector<uint8_t>& payload)
{
    const std::vector<uint8_t> bytes = Knodax::encodeRawImage(w, h, fmt, payload);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
}

struct AttachmentSpec {
    std::string name;
    std::string format;
    uint32_t w;
    uint32_t h;
    std::vector<uint8_t> payload;
};

json writeReadbackDir(const fs::path& dir, const std::vector<AttachmentSpec>& specs,
    uint32_t manifestFrame)
{
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    json atts = json::array();
    for (const auto& s : specs) {
        const std::string file = s.name + ".bin";
        writeRaw(dir / file, s.w, s.h, s.format, s.payload);
        atts.push_back(json{{"name", s.name}, {"file", file}, {"png", s.name + ".png"},
            {"format", s.format}, {"width", static_cast<int>(s.w)},
            {"height", static_cast<int>(s.h)},
            {"bytesPerPixel", static_cast<int>(Knodax::rawImageFormatBytes(s.format))}});
    }
    const json manifest{{"version", 1}, {"frame", manifestFrame}, {"attachments", atts}};
    writeTextFile(dir / "manifest.json", manifest.dump(2) + "\n",
        "sensitivity selftest: 写不出 manifest: ");
    return manifest;
}

json makeStateJson(const std::vector<std::string>& passes, bool includeTunables)
{
    json root;
    root["frame"] = 77;
    if (includeTunables) {
        root["fsr"] = {{"tunables", {{"sharpness", 0.2}, {"velocityFactor", 1.0},
            {"reactivenessScale", 1.0}, {"shadingChangeScale", 1.0},
            {"accumulationAddedPerFrame", 1.0 / 3.0}, {"minDisocclusionAccumulation", -1.0 / 3.0}}}};
    }
    json arr = json::array();
    for (const auto& p : passes)
        arr.push_back(json{{"name", p}});
    root["capabilities"] = {{"passes", arr}};
    return root;
}

struct CmdRun {
    int rc = -1;
    std::string out;
};

CmdRun runSensitivityCmd(const std::vector<std::string>& args)
{
    CmdRun r;
    const SubcommandSpec* spec = findSubcommand("sensitivity-report");
    if (spec == nullptr) {
        r.rc = -99;
        return r;
    }
    Args a(args, *spec);
    a.rejectUnknown();
    r.out = captureStdout([&] {
        r.rc = cmdSensitivityReport(a.get("--readback"), a.get("--state"), a.get("--json"));
    });
    return r;
}

void checkDecodeLayer(Checker& c)
{
    {
        std::vector<uint8_t> halfPayload;
        putHalf(halfPayload, 0x3C00);  // 1.0
        putHalf(halfPayload, 0x4000);  // 2.0
        putHalf(halfPayload, 0xB800);  // -0.5
        putHalf(halfPayload, 0x0000);  // 0.0
        const auto s = analyzeFloatAttachment("rgba16_sfloat", halfPayload, 1, 1, "t16");
        c.chk("sens decode：rgba16_sfloat 1×1 基本字段（channels=4/pixels=1/nonzero=1）",
            s && s->channels == 4 && s->pixels == 1 && s->nonFinitePixels == 0
                && s->nonzeroPixels == 1);
        c.chk("sens decode：rgba16_sfloat 闭式 l1=3.5 / l2=√5.25 / max=2 / mean=0.875",
            s && std::abs(s->l1Norm - 3.5) < 1e-12 && std::abs(s->l2Norm - std::sqrt(5.25)) < 1e-12
                && std::abs(s->maxAbs - 2.0) < 1e-12 && std::abs(s->meanAbs - 0.875) < 1e-12);
    }
    {
        std::vector<uint8_t> payload;
        for (const float v : {1.0f, 2.0f, 3.0f, 4.0f, 0.0f, 0.0f, 0.0f, 0.0f})
            putF32(payload, v);
        const auto s = analyzeFloatAttachment("rgba32_sfloat", payload, 1, 2, "t32");
        c.chk("sens decode：rgba32_sfloat 1×2 闭式（nonzero=1/l1=10/l2=√30/max=4/mean=1.25）",
            s && s->channels == 4 && s->pixels == 2 && s->nonzeroPixels == 1
                && std::abs(s->l1Norm - 10.0) < 1e-12
                && std::abs(s->l2Norm - std::sqrt(30.0)) < 1e-12
                && std::abs(s->maxAbs - 4.0) < 1e-12 && std::abs(s->meanAbs - 1.25) < 1e-12);
    }
    {
        std::vector<uint8_t> payload;
        putHalf(payload, 0x3E00);  // 1.5
        putHalf(payload, 0xB800);  // -0.5
        const auto s = analyzeFloatAttachment("r16_sfloat", payload, 2, 1, "t16r");
        c.chk("sens decode：r16_sfloat 1×2 闭式（channels=1/l1=2/l2=√2.5/max=1.5/mean=1）",
            s && s->channels == 1 && s->pixels == 2 && s->nonzeroPixels == 2
                && std::abs(s->l1Norm - 2.0) < 1e-12
                && std::abs(s->l2Norm - std::sqrt(2.5)) < 1e-12
                && std::abs(s->maxAbs - 1.5) < 1e-12 && std::abs(s->meanAbs - 1.0) < 1e-12);
    }
    {
        std::vector<uint8_t> payload;
        putF32(payload, -3.0f);
        const auto s = analyzeFloatAttachment("r32_sfloat", payload, 1, 1, "t32r");
        c.chk("sens decode：r32_sfloat 1×1 闭式（channels=1/l1=3/l2=3/max=3/mean=3）",
            s && s->channels == 1 && s->pixels == 1 && s->nonzeroPixels == 1
                && std::abs(s->l1Norm - 3.0) < 1e-12 && std::abs(s->l2Norm - 3.0) < 1e-12
                && std::abs(s->maxAbs - 3.0) < 1e-12 && std::abs(s->meanAbs - 3.0) < 1e-12);
    }
    {
        std::vector<uint8_t> payload;
        putF32(payload, 1.0f);
        putF32(payload, std::numeric_limits<float>::quiet_NaN());
        putF32(payload, 3.0f);
        putF32(payload, 4.0f);
        const auto s = analyzeFloatAttachment("rgba32_sfloat", payload, 1, 1, "tnan");
        c.chk("sens decode：非有限像素计入 nonFinitePixels 且整像素不进范数（l1/max=0）",
            s && s->nonFinitePixels == 1 && s->nonzeroPixels == 0 && s->l1Norm == 0.0
                && s->l2Norm == 0.0 && s->maxAbs == 0.0 && s->meanAbs == 0.0);
    }
    {
        std::vector<uint8_t> payload;
        putHalf(payload, 0x4000);  // 2.0
        putHalf(payload, 0x7C00);  // +Inf
        const auto s = analyzeFloatAttachment("r16_sfloat", payload, 2, 1, "tinf");
        c.chk("sens decode：一有限一 Inf → 只有有限像素进范数且分母=有限通道数",
            s && s->pixels == 2 && s->nonFinitePixels == 1 && s->nonzeroPixels == 1
                && std::abs(s->l1Norm - 2.0) < 1e-12 && std::abs(s->l2Norm - 2.0) < 1e-12
                && std::abs(s->maxAbs - 2.0) < 1e-12 && std::abs(s->meanAbs - 2.0) < 1e-12);
    }
    {
        c.chk("sens decode：未知格式返回 nullopt 且不认作浮点档",
            !isFloatAttachmentFormat("r8_unorm") && !isFloatAttachmentFormat("rg16_snorm")
                && !analyzeFloatAttachment("r8_unorm", std::vector<uint8_t>{1}, 1, 1, "t8")
                        .has_value());
        c.chk("sens decode：通道数映射（rgba16=4 / r32=1 / 未知=0）",
            floatAttachmentChannels("rgba16_sfloat") == 4
                && floatAttachmentChannels("r32_sfloat") == 1
                && floatAttachmentChannels("d32_sfloat") == 0);
        c.chk("sens decode：已知格式 payload 长度不符 → 抛",
            throwsStd([] {
                const std::vector<uint8_t> shortPayload(4, 0);
                (void)analyzeFloatAttachment("rgba32_sfloat", shortPayload, 1, 1, "tshort");
            }));
    }
}

const json* findAtt(const json& root, const std::string& name)
{
    for (const auto& a : root["attachments"])
        if (a["name"].get<std::string>() == name)
            return &a;
    return nullptr;
}

const json* findParam(const json& root, const std::string& name)
{
    for (const auto& p : root["params"])
        if (p["name"].get<std::string>() == name)
            return &p;
    return nullptr;
}

json readJsonFile(const fs::path& p)
{
    return json::parse(readTextFile(p, "sens selftest: 读不到 JSON: "));
}

std::vector<AttachmentSpec> baselineSpecs(float reactivenessGrad)
{
    std::vector<AttachmentSpec> specs;
    specs.push_back({"ao", "r8_unorm", 1, 1, {255}});
    std::vector<uint8_t> pos;
    for (int i = 0; i < 4; ++i)
        putF32(pos, 0.0f);
    specs.push_back({"gbuffer_position", "rgba32_sfloat", 1, 1, pos});
    std::vector<uint8_t> readout;
    for (const float v : {1.5f, reactivenessGrad, 2.5f, 0.0f, 0.75f, 2.0f, 0.0f, 0.0f, 0.0f,
             0.0f, 0.0f, 0.0f})
        putF32(readout, v);
    specs.push_back({"training_dparams_readout", "rgba32_sfloat", 3, 1, readout});
    std::vector<uint8_t> dmask;
    for (const float v : {1.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -3.0f})
        putF32(dmask, v);
    specs.push_back({"training_accum_dmask", "rgba32_sfloat", 1, 2, dmask});
    std::vector<uint8_t> dluma;
    putF32(dluma, 2.0f);
    putF32(dluma, -2.0f);
    specs.push_back({"training_accum_dluma", "r32_sfloat", 2, 1, dluma});
    return specs;
}

void checkCmdPositive(Checker& c, const fs::path& tmp)
{
    const fs::path dir = tmp / "rb_ok";
    const fs::path state = tmp / "state_ok.json";
    const fs::path out = tmp / "report_ok.json";
    writeReadbackDir(dir, baselineSpecs(0.0f), 42);
    writeTextFile(state, makeStateJson(allDeclaredPassStrings(), true).dump(2) + "\n",
        "sens selftest: 写不出 state: ");
    const CmdRun run = runSensitivityCmd(
        {"--readback", dir.string(), "--state", state.string(), "--json", out.string()});
    c.chk("sens cmd：合成夹具 rc=0", run.rc == 0, std::to_string(run.rc));
    const json j = readJsonFile(out);
    c.chk("sens cmd：summary.ok=true / active=4 / structuralZero=2 / readoutTailZero=true",
        j["summary"]["ok"].get<bool>() && j["summary"]["active"].get<int>() == 4
            && j["summary"]["structuralZero"].get<int>() == 2
            && j["summary"]["unreachable"].get<int>() == 0
            && j["summary"]["readoutTailZero"].get<bool>());
    c.chk("sens cmd：params 数=6 且 structuralZeros 名字/kind 精确",
        j["params"].size() == 6 && j["structuralZeros"].size() == 2
            && j["structuralZeros"][0]["name"] == "reactiveness_scale"
            && j["structuralZeros"][0]["kind"] == "defaultZeroInput"
            && j["structuralZeros"][1]["name"] == "accumulation_added_per_frame"
            && j["structuralZeros"][1]["kind"] == "k1NextFrameOnly");
    // frame 优先取 manifest.frame（= 42，/readback 产物帧），不取 state.frame（= 77，
    // `/state` 另发、可能已多跑一两帧）——两个数刻意不同，谁赢一条断言钉死。
    c.chk("sens cmd：frame 取 manifest.frame=42（非 state.frame=77）/ readout 12 值原样 / tailZero=true",
        j["frame"].get<int>() == 42 && j["frame"].get<int>() != 77
            && j["readout"]["values"].size() == 12
            && j["readout"]["values"][0].get<double>() == 1.5
            && j["readout"]["values"][5].get<double>() == 2.0
            && j["readout"]["tailZero"].get<bool>());
    {
        const json* sharp = findParam(j, "sharpness");
        c.chk("sens cmd：sharpness 语义梯度 = raw × 2·ln2·exp2(2·0.2−2)",
            sharp != nullptr && sharp->contains("semanticGradient")
                && std::abs(sharp->at("semanticGradient").get<double>()
                       - 2.0 * (2.0 * std::log(2.0)) * std::exp2(2.0 * 0.2 - 2.0)) < 1e-6);
    }
    c.chk("sens cmd：非浮点 ao 被跳过（attachments 数=4）",
        j["attachments"].size() == 4 && findAtt(j, "ao") == nullptr);
    {
        const json* dmask = findAtt(j, "training_accum_dmask");
        c.chk("sens cmd：training_accum_dmask 闭式（l1=6/l2=√14/max=3/contributionMap）",
            dmask != nullptr && std::abs(dmask->at("l1Norm").get<double>() - 6.0) < 1e-12
                && std::abs(dmask->at("l2Norm").get<double>() - std::sqrt(14.0)) < 1e-12
                && std::abs(dmask->at("maxAbs").get<double>() - 3.0) < 1e-12
                && dmask->at("contributionMap").get<bool>());
        const json* dluma = findAtt(j, "training_accum_dluma");
        c.chk("sens cmd：training_accum_dluma r32_sfloat 闭式（channels=1/l1=4/l2=√8/max=2）",
            dluma != nullptr && dluma->at("channels").get<int>() == 1
                && std::abs(dluma->at("l1Norm").get<double>() - 4.0) < 1e-12
                && std::abs(dluma->at("l2Norm").get<double>() - std::sqrt(8.0)) < 1e-12
                && std::abs(dluma->at("maxAbs").get<double>() - 2.0) < 1e-12);
        const json* gb = findAtt(j, "gbuffer_position");
        c.chk("sens cmd：非 training_ 附件 contributionMap=false",
            gb != nullptr && !gb->at("contributionMap").get<bool>());
    }
    c.chk("sens cmd：opLevel entries = 6 paramGradient + 3 training attachmentNorm（含 readout）",
        j["opLevel"]["entries"].size() == 9
            && j["opLevel"]["entries"][6]["kind"] == "attachmentNorm"
            && j["opLevel"]["entries"][6]["name"] == "training_dparams_readout"
            && j["opLevel"]["status"] == "mvp_existing_adjacent_and_param_probes");
    const fs::path out2 = tmp / "report_ok2.json";
    const CmdRun run2 = runSensitivityCmd(
        {"--readback", dir.string(), "--state", state.string(), "--json", out2.string()});
    c.chk("sens cmd：两次输出 JSON 逐字节相同（无时间戳/路径）",
        run2.rc == 0
            && readTextFile(out, "sens selftest: 读不到 out: ")
                == readTextFile(out2, "sens selftest: 读不到 out2: "));
}

void checkCmdNegative(Checker& c, const fs::path& tmp)
{
    const fs::path state = tmp / "state_ok.json";
    {
        const fs::path dir = tmp / "rb_bad_react";
        const fs::path out = tmp / "report_bad.json";
        writeReadbackDir(dir, baselineSpecs(0.25f), 42);
        const CmdRun run = runSensitivityCmd(
            {"--readback", dir.string(), "--state", state.string(), "--json", out.string()});
        c.chk("sens cmd 反锚：结构零置非 0 → rc=1 且 stdout 点名 violation",
            run.rc == 1 && run.out.find("VIOLATION reactiveness_scale") != std::string::npos
                && run.out.find("declaredZeroButNonzero") != std::string::npos,
            "rc=" + std::to_string(run.rc));
        const json j = readJsonFile(out);
        const json* react = findParam(j, "reactiveness_scale");
        c.chk("sens cmd 反锚：JSON summary.ok=false / declaredZeroButNonzero=1",
            !j["summary"]["ok"].get<bool>()
                && j["summary"]["declaredZeroButNonzero"].get<int>() == 1
                && react != nullptr && react->at("status") == "declaredZeroButNonzero"
                && react->at("violation").get<bool>());
    }
    {
        const fs::path dir = tmp / "rb_noreadout";
        writeReadbackDir(dir, {{"ao", "r8_unorm", 1, 1, {255}}}, 42);
        c.chk("sens cmd 前置：缺 training_dparams_readout → 抛",
            throwsStd([&] {
                (void)runSensitivityCmd(
                    {"--readback", dir.string(), "--state", state.string()});
            }));
    }
    {
        const fs::path badState = tmp / "state_no_tunables.json";
        writeTextFile(badState, makeStateJson(allDeclaredPassStrings(), false).dump(2) + "\n",
            "sens selftest: 写不出 bad state: ");
        c.chk("sens cmd 前置：state 缺 fsr.tunables → 抛",
            throwsStd([&] {
                (void)runSensitivityCmd({"--readback", (tmp / "rb_ok").string(),
                    "--state", badState.string()});
            }));
    }
    {
        const fs::path missingState = tmp / "state_no_passes.json";
        json root = makeStateJson({}, true);
        root.erase("capabilities");
        writeTextFile(missingState, root.dump(2) + "\n", "sens selftest: 写不出 no passes: ");
        c.chk("sens cmd 前置：state 缺 capabilities.passes → 抛",
            throwsStd([&] {
                (void)runSensitivityCmd({"--readback", (tmp / "rb_ok").string(),
                    "--state", missingState.string()});
            }));
    }
}

}  // namespace

void checkSensitivityAll(Checker& c)
{
    checkDecodeLayer(c);
    const fs::path tmp = fs::temp_directory_path() / "imgqa_sensitivity_selftest";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);
    checkCmdPositive(c, tmp);
    checkCmdNegative(c, tmp);
    fs::remove_all(tmp, ec);
}

}  // namespace Knodax::imgqa
