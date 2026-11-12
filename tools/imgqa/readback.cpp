// readback.cpp —— `imgqa readback` 的**仪器层**：冻结配置自检 + Engine 会话 + RPC + 读盘 +
// 四条 Verdict + 台账。
//
// ## 分层的缝
// 纯判据层（容器契约 / 投影对拍 / AO 分布 / 逐字节相同）住 `readback_metric.cpp`：那一层不碰
// 引擎，`imgqa selftest` 用合成字节直接打。本文件只留**采集生命周期**——启动引擎、发两次
// `/readback`、读 manifest 与 PNG、把读数交给判据层、落台账。两边的改动原因不同（判据口径 vs
// 采集时序），且合在一起会超过工具侧 500 代码行。
//
// ## 为什么输出目录每次起跑前删除
// 陈旧文件能长得和新鲜产物一模一样（同 `rtgi_hits.cpp` 的纪律）：删除是唯一可靠的「这次真
// 跑了」证据。目录固定 `build/rgl/readback_qa/{r1,r2}`，不做 flag（能调 = 能调绿）。
//
// ## 变异红线（实测）
// 把 `capture_sink_impl.cppm` 里写 PNG 的捕获换成另一件（`cap` → `captures->front()`）→ J2 红
// （maxDiff 变正）、J1/J3/J4 绿；还原后四条全绿。论证与阈值理由 → `tools/imgqa/data/judgments.lua`。
#include "readback.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

import raw_image;  // kRawReadbackAttachments / kRawImageHeaderBytes（仪器层的尺寸前置对账）

#include <nlohmann/json.hpp>

namespace RGL::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

// ═══════════════════════════════════════════ 仪器层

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

/// 冻结配置自检：三处差异是本仪器成立的前提（RPC 门 / AO 强度 / headless）。
/// 子串带前导换行 + 缩进，避免命中文件头注里的说明文字（只认真正的键行）。
void requireConfigPinned()
{
    const fs::path dir = fs::path(projectRoot()) / kReadbackConfigDir;
    if (!fs::is_directory(dir))
        throw std::runtime_error("找不到冻结配置目录 " + dir.string()
            + "——本命令的输入就是这份冻结配置（qa/configs/readback），没有它无从可测");
    const auto need = [](const fs::path& p, const char* needle, const char* what) {
        if (readFileText(p).find(needle) == std::string::npos)
            throw std::runtime_error("冻结配置 " + p.string() + " 缺 `" + std::string(needle)
                + "`——" + what + " 是本仪器的量具前提，改它必须重推判据");
    };
    need(dir / "diagnostics.lua", "\n    rpc = true,", "diagnostics.rpc = true（/readback 端点）");
    need(dir / "scene.lua", "\n    ao = { strength = 0.5",
        "scene.ao.strength = 0.5（J3 要量到遮蔽量）");
    need(dir / "runtime.lua", "\n    headless = true,", "runtime.headless = true（无窗口 RPC 驱动）");
}

/// 起跑前整棵删除输出根：陈旧文件能长得和新鲜产物一模一样，删除是唯一可靠的「这次真跑了」。
void clearOutputRoot()
{
    std::error_code ec;
    fs::remove_all(fs::path(buildRglDir()) / kReadbackOutRoot, ec);
}

ReadbackPng readReadbackPng(const fs::path& p)
{
    cv::Mat img = cv::imread(p.string(), cv::IMREAD_UNCHANGED);
    if (img.empty())
        throw std::runtime_error("PNG 读不出来: " + p.string()
            + "（读图器是判据的入口，坏了会被读成「渲染变了」）");
    if (img.type() != CV_8UC4)
        throw std::runtime_error("PNG 不是 RGBA8（type=" + std::to_string(img.type()) + "）: "
            + p.string() + "——引擎 writePng 恒写 RGBA，通道数不符说明文件不是本仪器要的那张");
    // 🔴 OpenCV 的 imread 对彩色图**一律按 BGR(A) 序**返回（IMREAD_UNCHANGED 也保留
    // 这个约定），而判据的期望值是 RGBA（= 引擎 toRgba8 的写出序）。不换序会让 AO 之外
    // 的两个附件把 R/B 对调：position/normal 的 R/B 语义不同，maxDiff 会变成几十到两百，
    // 而 AO 因为 RGB 三通道同值**照样全绿**——正是「一个错误被另一种恒等盖住」的形态。
    cv::Mat rgbaMat;
    cv::cvtColor(img, rgbaMat, cv::COLOR_BGRA2RGBA);
    ReadbackPng out;
    out.width = rgbaMat.cols;
    out.height = rgbaMat.rows;
    out.rgba.assign(rgbaMat.data, rgbaMat.data + static_cast<size_t>(rgbaMat.total()) * 4);
    return out;
}

/// 回包三组路径都必须存在且条数 == 附件数；缺一个 = 抛（不静默少判一个附件）。
void requireBundleFiles(const ReadbackBundle& bundle, const char* which)
{
    const size_t n = RGL::kRawReadbackAttachments.size();
    if (bundle.files.size() != n || bundle.pngs.size() != n || bundle.manifest.empty())
        throw std::runtime_error(std::string("/readback（") + which + "）回包条数不对: files="
            + std::to_string(bundle.files.size()) + " pngs="
            + std::to_string(bundle.pngs.size()) + " manifest="
            + (bundle.manifest.empty() ? "<空>" : "有"));
    for (const auto& f : bundle.files)
        if (!fs::exists(f))
            throw std::runtime_error("/readback 返回的 .bin 不存在: " + f);
    for (const auto& p : bundle.pngs)
        if (!fs::exists(p))
            throw std::runtime_error("/readback 返回的 .png 不存在: " + p);
    if (!fs::exists(bundle.manifest))
        throw std::runtime_error("/readback 返回的 manifest 不存在: " + bundle.manifest);
}

/// manifest 文档形状（顶层字段 + attachments 条数）。缺字段 = 抛，消息给修复命令。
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
    const auto& atts = m["attachments"];
    if (!atts.is_array() || atts.size() != RGL::kRawReadbackAttachments.size())
        throw std::runtime_error("manifest.attachments 不是 "
            + std::to_string(RGL::kRawReadbackAttachments.size()) + " 条: " + path.string());
}

/// 单条 attachments 的形状（字段齐 + 类型对）。
ReadbackManifestEntry parseManifestEntry(const json& a, const fs::path& path)
{
    for (const char* key :
        {"name", "file", "png", "format", "width", "height", "bytesPerPixel"})
        if (!a.contains(key))
            throw std::runtime_error("manifest.attachments 某条缺字段 `" + std::string(key)
                + "`: " + path.string());
    ReadbackManifestEntry e;
    e.name = a["name"].get<std::string>();
    e.format = a["format"].get<std::string>();
    e.width = a["width"].get<uint32_t>();
    e.height = a["height"].get<uint32_t>();
    e.bytesPerPixel = a["bytesPerPixel"].get<uint32_t>();
    return e;
}

/// manifest 形状（缺字段 = 抛，消息给修复命令）。字段名是引擎侧写死的键。
std::vector<ReadbackManifestEntry> loadManifestEntries(const fs::path& path)
{
    json m;
    try {
        m = json::parse(readFileText(path));
    } catch (const std::exception& e) {
        throw std::runtime_error("manifest 不是合法 JSON: " + path.string() + "（"
            + e.what() + "）");
    }
    requireManifestDocument(m, path);
    std::vector<ReadbackManifestEntry> out;
    for (const auto& a : m["attachments"])
        out.push_back(parseManifestEntry(a, path));
    return out;
}

/// 附件名字与顺序是**前置**（rc=3）：顺序错了，下游「第 i 个 .bin 对应哪个附件」就没有
/// 可靠含义，继续跑只会把 position 的字节当 normal 判。J1 仍会独立复核（它是容器契约判据）。
void requireAttachmentOrder(const std::vector<ReadbackManifestEntry>& entries)
{
    for (size_t i = 0; i < entries.size(); ++i) {
        const std::string expected = std::string(RGL::kRawReadbackAttachments[i]);
        if (entries[i].name != expected)
            throw std::runtime_error("manifest attachments[" + std::to_string(i) + "].name `"
                + entries[i].name + "` ≠ `" + expected + "`——顺序契约 = kRawReadbackAttachments");
    }
}

/// `/state` 的 render 段（引擎的键名是 renderWidth/renderHeight）。
ReadbackFrameSize parseRenderSize(const std::string& stateJson)
{
    json s;
    try {
        s = json::parse(stateJson);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("GET /state 不是合法 JSON（") + e.what() + "）");
    }
    if (!s.is_object() || !s.contains("render"))
        throw std::runtime_error("GET /state 缺 render 段（键名真相源 = rpc_schema 的 state）");
    ReadbackFrameSize out;
    out.width = s["render"].at("renderWidth").get<uint32_t>();
    out.height = s["render"].at("renderHeight").get<uint32_t>();
    return out;
}

/// 尺寸不一致是**前置**（rc=3）：它意味着 input 已经不可用，继续跑只会产出无解释的读数。
void requireReadbackSizes(const std::vector<ReadbackLayer>& layers,
    const std::vector<ReadbackManifestEntry>& entries, ReadbackFrameSize render)
{
    for (size_t i = 0; i < layers.size(); ++i) {
        const auto& l = layers[i];
        const auto& e = entries[i];
        const std::string name = std::string(RGL::kRawReadbackAttachments[i]);
        if (l.width != e.width || l.height != e.height)
            throw std::runtime_error(name + " 容器尺寸 " + std::to_string(l.width) + "x"
                + std::to_string(l.height) + " ≠ manifest " + std::to_string(e.width) + "x"
                + std::to_string(e.height) + "——尺寸不一致时后续判据无解释");
        if (l.width != render.width || l.height != render.height)
            throw std::runtime_error(name + " 容器尺寸 " + std::to_string(l.width) + "x"
                + std::to_string(l.height) + " ≠ /state 渲染尺寸 "
                + std::to_string(render.width) + "x" + std::to_string(render.height));
        if (l.bytesPerPixel != e.bytesPerPixel)
            throw std::runtime_error(name + " bpp 与 manifest 不一致");
        const uint64_t expected = static_cast<uint64_t>(l.width) * l.height * l.bytesPerPixel;
        if (l.payloadBytes != expected || l.payload.size() != expected)
            throw std::runtime_error(name + " payload 长度与 width*height*bpp 不一致");
        if (l.fileBytes != RGL::kRawImageHeaderBytes + expected)
            throw std::runtime_error(name + " 文件长度与 64 + payloadBytes 不一致");
    }
}

/// 引擎日志里的成功痕迹（若可读）：RPC 监听行在 = 端点存在；出现 [error] = 写盘/捕获失败。
/// 日志不可读时**不跳过判据**（返回）；「若可读」只免掉取证，不免掉结论。
void requireEngineLogEvidence()
{
    const fs::path log = fs::path(buildRglDir()) / "imgqa_run.log";
    std::error_code ec;
    if (!fs::exists(log, ec))
        return;
    const std::string text = readFileText(log);
    if (text.empty())
        return;
    if (text.find("debug_rpc: HTTP RPC \xe7\x9b\x91\xe5\x90\xac") == std::string::npos)
        throw std::runtime_error("引擎日志里没有 RPC 监听痕迹（`debug_rpc: HTTP RPC 监听`）："
            "diagnostics.rpc 门没开 / 端点没起来，见 " + log.string());
    if (text.find("[error]") != std::string::npos)
        throw std::runtime_error("引擎日志出现 [error]（/readback 写盘或帧捕获失败），见 "
            + log.string() + "；先修根因，本命令拒绝在错误日志上出判据");
}

std::string layerLine(const ReadbackLayer& l, const ReadbackProjection& p)
{
    return l.formatTag + " " + std::to_string(l.width) + "x" + std::to_string(l.height)
        + " bpp=" + std::to_string(l.bytesPerPixel) + " payload="
        + std::to_string(l.payloadBytes) + " maxDiff=" + std::to_string(p.maxDiff)
        + " exact=" + (p.exact ? "true" : "false");
}

std::string fixed2(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

}  // namespace

namespace {

/// 一次运行的全部读数（采集 / 解析 / 度量三层的结果，判据与打印都只读它）。
struct ReadbackRun {
    ReadbackBundle r1;
    ReadbackBundle r2;
    ReadbackFrameSize render;
    std::vector<ReadbackManifestEntry> entries;
    std::vector<ReadbackLayer> layers;
    std::vector<ReadbackProjection> projections;
    ReadbackAoStats ao;
    std::vector<bool> identical;
};

/// 采集 + 解析 + 度量（生命周期阶段 1：需要引擎/磁盘；判据与打印不碰它们）。
ReadbackRun measureReadback()
{
    ReadbackRun run;
    {
        Engine eng((fs::path(projectRoot()) / kReadbackConfigDir).string());
        run.render = parseRenderSize(eng.stateRaw());
        std::printf("  引擎 /state 渲染尺寸 = %ux%u\n", run.render.width, run.render.height);
        run.r1 = eng.readback(kReadbackRun1Dir);
        std::printf("  第 1 次 /readback → 帧 %u\n", run.r1.frame);
        run.r2 = eng.readback(kReadbackRun2Dir);
        std::printf("  第 2 次 /readback → 帧 %u\n", run.r2.frame);
    }
    requireEngineLogEvidence();
    requireBundleFiles(run.r1, "r1");
    requireBundleFiles(run.r2, "r2");
    run.entries = loadManifestEntries(run.r1.manifest);
    requireAttachmentOrder(run.entries);
    for (size_t i = 0; i < run.r1.files.size(); ++i)
        run.layers.push_back(parseReadbackLayer(readFileBytes(run.r1.files[i]),
            std::string(RGL::kRawReadbackAttachments[i])));
    requireReadbackSizes(run.layers, run.entries, run.render);
    for (size_t i = 0; i < run.layers.size(); ++i)
        run.projections.push_back(
            compareReadbackProjection(run.layers[i], readReadbackPng(run.r1.pngs[i])));
    run.ao = readbackAoStats(run.layers.front());
    for (size_t i = 0; i < run.r1.files.size(); ++i)
        run.identical.push_back(readbackBinsIdentical(readFileBytes(run.r1.files[i]),
            readFileBytes(run.r2.files[i])));
    return run;
}

/// 读数打印（生命周期阶段 2：只读 run，不碰引擎）。
void printReadings(const ReadbackRun& run)
{
    std::printf("\n  附件读数（工具侧投影 vs 同帧 PNG）：\n");
    for (size_t i = 0; i < run.layers.size(); ++i)
        std::printf("    [%zu] %-16s %s\n", i, run.layers[i].name.c_str(),
            layerLine(run.layers[i], run.projections[i]).c_str());
    std::printf("  AO 原始字节：distinct=%d min=%d max=%d mean=%s\n", run.ao.distinct,
        run.ao.min, run.ao.max, fixed2(run.ao.mean).c_str());
    std::printf("  第二次 /readback 逐文件 identical：");
    for (size_t i = 0; i < run.layers.size(); ++i)
        std::printf("%s=%s%s", run.layers[i].name.c_str(),
            run.identical[i] ? "true" : "false",
            i + 1 == run.layers.size() ? "\n" : "  ");
}

/// 四条判据（生命周期阶段 3：只读 run，纯判决）。
std::vector<Verdict> judgeReadback(const ReadbackRun& run)
{
    std::string why;
    const bool j1 = checkReadbackContainer(run.layers, run.entries, run.render, why);
    const bool j2 = std::ranges::all_of(run.projections, [](const ReadbackProjection& p) {
        return p.exact;
    });
    const bool j3 = readbackAoAlive(run.ao);
    const bool j4 = std::ranges::all_of(run.identical, [](bool v) { return v; });

    std::string j2obs;
    for (size_t i = 0; i < run.layers.size(); ++i)
        j2obs += std::string(i ? " · " : "") + run.layers[i].name + " maxDiff="
            + std::to_string(run.projections[i].maxDiff);
    std::string j4obs;
    for (size_t i = 0; i < run.layers.size(); ++i)
        j4obs += std::string(i ? " · " : "") + run.layers[i].name + "="
            + (run.identical[i] ? "identical" : "different");

    std::vector<Verdict> vs;
    vs.push_back(verdictFor("readback-container", j1,
        j1 ? "3 个容器均按 raw_image 头解析；尺寸一致；名字/顺序 = kRawReadbackAttachments"
           : why));
    vs.push_back(verdictFor("readback-projection", j2, j2obs));
    vs.push_back(verdictFor("readback-ao-alive", j3,
        "distinct=" + std::to_string(run.ao.distinct) + " min=" + std::to_string(run.ao.min)
            + " max=" + std::to_string(run.ao.max) + " mean=" + fixed2(run.ao.mean)));
    vs.push_back(verdictFor("readback-repeatable", j4, j4obs));
    return vs;
}

void printVerdicts(const std::vector<Verdict>& vs)
{
    std::printf("\n");
    for (const auto& v : vs)
        std::cout << "  " << v.line() << "\n";
    for (const auto& v : vs)
        std::printf("\n  [%s] 容差理由: %s\n", v.name.c_str(), v.whyTol.c_str());
}

}  // namespace

int cmdReadback()
{
    std::printf("readback —— 同帧原始回读（ao + gbuffer_position + gbuffer_normal）\n");
    std::printf("  判据 = 容器契约 / 工具侧投影逐像素对拍 / AO 活性 / 两次请求逐字节相同\n");

    requireConfigPinned();
    std::printf("  ✓ 冻结配置自检通过（rpc=true / ao.strength=0.5 / headless=true）\n");
    clearOutputRoot();

    const ReadbackRun run = measureReadback();
    printReadings(run);
    const std::vector<Verdict> vs = judgeReadback(run);
    printVerdicts(vs);

    logCall("readback", {{"frame1", std::to_string(run.r1.frame)},
                            {"frame2", std::to_string(run.r2.frame)},
                            {"render", std::to_string(run.render.width) + "x"
                                + std::to_string(run.render.height)},
                            {"aoDistinct", std::to_string(run.ao.distinct)},
                            {"aoMin", std::to_string(run.ao.min)},
                            {"aoMax", std::to_string(run.ao.max)}},
        vs);
    const bool ok = std::ranges::all_of(vs, [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n", ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）");
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
