// ao_gt.cpp —— `imgqa ao-gt` 的**仪器层**：冻结配置自检 + 起跑前删除陈旧产物 + Engine
// 会话 + `/readback` + 读 GT bins + 调纯判据层 + 打印 + 台账。
//
// ## 分层的缝
// 纯判据层（oct 解码 / 三线性 / 逐探针 AO / 分布统计 / 覆盖守卫 / J1·J2 本体）住
// `ao_gt_metric.cpp`：那一层不碰引擎、`imgqa selftest` 用合成字段直接打。本文件只留
// **采集生命周期**——启动引擎、发一次 `/readback`、读磁盘、把读数交给判据层、落台账。
//
// ## 为什么输出目录与 GT 三件每次起跑前删除
// `writeIfChanged` 让陈旧文件长得和新鲜产物一模一样（同 readback / rtgi-hits 的纪律）。
// 尤其是 GT 三件：上一轮成功留下的 `rt_gt_sky_cells.bin` 会让"这一轮根本没跑 GT"看起来
// 完全正常。删除是"这次真跑了"的唯一可靠证据。
//
// ## 报告 vs 判据
// 本仪器**没有画质阈值**：SSAO 的 0.5 m 近场与 GT 的全天空可见度量的不是同一个物理量，
// 差异大首先是定义差。J1/J2 只钉"输入自洽 + 仪器量到了东西"；分布行是交付本身。
//
// 判据契约（容差理由 + guard 出处 + 定义边界）→ `judgments_table_ao_gt.cpp`。
#include "ao_gt.h"

#include "rtgi_grid.h"  // 复用 loadRtgiSceneFacts（网格参数唯一来源）
#include "rtgi_hits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

import raw_image;  // kRawReadbackAttachments（附件顺序契约；与 readback 同一份）

namespace RGL::imgqa {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("ao-gt: 读不到文件 " + p.string());
    return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

std::vector<uint8_t> readFileBytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("ao-gt: 读不到文件 " + p.string());
    return std::vector<uint8_t>{std::istreambuf_iterator<char>{in},
        std::istreambuf_iterator<char>{}};
}

size_t countNeedle(const std::string& haystack, const std::string& needle)
{
    size_t n = 0;
    for (size_t at = haystack.find(needle); at != std::string::npos;
        at = haystack.find(needle, at + needle.size()))
        ++n;
    return n;
}

/// 冻结配置自检：五枚键**各恰出现 1 次**。少一次 = 键被删/换了写法；多一次 = 注释里也有
/// （本工具只认带前导换行 + 缩进的**键行**，不认文件头注里的提及）。
void requireConfigPinned()
{
    const fs::path dir = fs::path(projectRoot()) / kAoGtConfigDir;
    if (!fs::is_directory(dir))
        throw std::runtime_error("ao-gt: 找不到冻结配置目录 " + dir.string()
            + "——本命令的输入就是这份冻结配置（qa/configs/ao_gt）");
    struct Need {
        const char* file;
        const char* needle;
        const char* what;
    };
    const Need needs[] = {
        {"runtime.lua", "\n        enabled = true,", "rtgi.enabled = true（GT 嵌在主门内）"},
        {"runtime.lua", "\n        reference = true,", "rtgi.reference = true（GT 天空项）"},
        {"runtime.lua", "\n    headless = true,", "runtime.headless = true（RPC 驱动）"},
        {"scene.lua", "\n    ao = { strength = 0.5", "scene.ao.strength = 0.5（要量到 SSAO）"},
        {"diagnostics.lua", "\n    rpc = true,", "diagnostics.rpc = true（/readback 端点）"},
    };
    for (const auto& need : needs) {
        const fs::path p = dir / need.file;
        const size_t hits = countNeedle(readFileText(p), need.needle);
        if (hits != 1)
            throw std::runtime_error("ao-gt: 冻结配置 " + p.string() + " 的 `"
                + std::string(need.needle) + "` 命中 " + std::to_string(hits)
                + " 次（应为 1）——" + need.what + " 是量具前提，改它必须重推判据");
    }
}

/// 起跑前删掉 GT 三件与输出根：陈旧文件能长得和新鲜产物一模一样。
void clearStaleArtifacts()
{
    const fs::path root = fs::path(buildRglDir());
    std::error_code ec;
    for (const char* name : {kAoGtCellsName, kAoGtUnoccName, kAoGtProbesName})
        fs::remove(root / name, ec);
    fs::remove_all(root / kAoGtOutRoot, ec);
}

std::array<double, 3> readVec3(const json& j, const char* what)
{
    if (!j.is_array() || j.size() != 3)
        throw std::runtime_error(std::string("ao-gt: ") + what + " 不是三元数组");
    std::array<double, 3> out{};
    for (int a = 0; a < 3; ++a) {
        out[a] = j.at(static_cast<size_t>(a)).get<double>();
        if (!std::isfinite(out[a]))
            throw std::runtime_error(std::string("ao-gt: ") + what + " 含非有限值");
    }
    return out;
}

/// `/state` → J1 视图（相机 + 渲染尺寸）。缺键 = 抛，不猜。
AoGtStateView parseStateView(const std::string& body)
{
    json s;
    try {
        s = json::parse(body);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("ao-gt: GET /state 不是合法 JSON（") + e.what()
            + "）");
    }
    if (!s.is_object() || !s.contains("render") || !s.contains("camera"))
        throw std::runtime_error("ao-gt: GET /state 缺 render/camera 段");
    AoGtStateView v;
    v.renderWidth = s["render"].at("renderWidth").get<uint32_t>();
    v.renderHeight = s["render"].at("renderHeight").get<uint32_t>();
    const auto pos = readVec3(s["camera"].at("position"), "/state camera.position");
    const auto target = readVec3(s["camera"].at("target"), "/state camera.target");
    for (int a = 0; a < 3; ++a) {
        v.cameraPosition[a] = pos[a];
        v.cameraTarget[a] = target[a];
    }
    v.fovDegrees = s["camera"].at("fovDegrees").get<double>();
    return v;
}

/// manifest → J1 视图 + 三附件元数据（字段名 = 引擎侧写死的键）。
AoGtManifestView parseManifestView(const std::string& body,
    std::vector<ReadbackManifestEntry>& entries)
{
    json m;
    try {
        m = json::parse(body);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("ao-gt: manifest 不是合法 JSON（") + e.what() + "）");
    }
    if (!m.is_object())
        throw std::runtime_error("ao-gt: manifest 顶层不是对象");
    for (const char* key : {"version", "frame", "renderOrigin", "camera", "attachments"})
        if (!m.contains(key))
            throw std::runtime_error(std::string("ao-gt: manifest 缺字段 `") + key + "`");
    AoGtManifestView v;
    const auto origin = readVec3(m["renderOrigin"], "manifest.renderOrigin");
    for (int a = 0; a < 3; ++a)
        v.renderOrigin[a] = origin[a];
    const auto pos = readVec3(m["camera"].at("position"), "manifest.camera.position");
    const auto target = readVec3(m["camera"].at("target"), "manifest.camera.target");
    for (int a = 0; a < 3; ++a) {
        v.cameraPosition[a] = pos[a];
        v.cameraTarget[a] = target[a];
    }
    v.fovDegrees = m["camera"].at("fovDegrees").get<double>();
    const auto& atts = m["attachments"];
    if (!atts.is_array() || atts.size() != 3)
        throw std::runtime_error("ao-gt: manifest.attachments 不是 3 条");
    for (const auto& a : atts) {
        for (const char* key :
            {"name", "file", "png", "format", "width", "height", "bytesPerPixel"})
            if (!a.contains(key))
                throw std::runtime_error(std::string("ao-gt: manifest.attachments 某条缺 `")
                    + key + "`");
        entries.push_back(ReadbackManifestEntry{a["name"].get<std::string>(),
            a["format"].get<std::string>(), a["width"].get<uint32_t>(),
            a["height"].get<uint32_t>(), a["bytesPerPixel"].get<uint32_t>()});
    }
    return v;
}

void requireBundleFiles(const ReadbackBundle& bundle)
{
    const size_t n = RGL::kRawReadbackAttachments.size();
    if (bundle.files.size() != n || bundle.pngs.size() != n || bundle.manifest.empty())
        throw std::runtime_error("ao-gt: /readback 回包条数不对（files/pngs/manifest）");
    for (const auto& f : bundle.files)
        if (!fs::exists(f))
            throw std::runtime_error("ao-gt: /readback 返回的 .bin 不存在: " + f);
    if (!fs::exists(bundle.manifest))
        throw std::runtime_error("ao-gt: /readback 返回的 manifest 不存在: " + bundle.manifest);
}

std::vector<uint8_t> readBin(const fs::path& p)
{
    if (!fs::exists(p))
        throw std::runtime_error("ao-gt: 读不到 " + p.string()
            + "——GT 三件没落盘（rtgi.reference 没开 / RT 能力不齐 / GT 崩在落盘之前？）");
    return readFileBytes(p);
}

/// GT 场视图：三份字节的指针 + 网格（生命周期由调用方的 vector 保证）。
AoGtFieldView makeField(const std::vector<uint8_t>& cells,
    const std::vector<uint8_t>& unocc, const AoGtGrid& grid)
{
    AoGtFieldView f;
    f.occ = reinterpret_cast<const float*>(cells.data());
    f.unocc = reinterpret_cast<const float*>(unocc.data());
    f.probes = aoGtProbeCount(grid);
    f.grid = grid;
    return f;
}

/// 一次采集 + 读盘 + 逐像素配对（生命周期阶段 1：需要引擎/磁盘）。
struct AoGtRun {
    ReadbackBundle bundle;
    ReadbackFrameSize render;
    AoGtStateView state;
    AoGtManifestView manifest;
    std::vector<ReadbackManifestEntry> entries;
    std::vector<ReadbackLayer> layers;
    AoGtGrid grid;
    ReadbackAoStats ssaoBytes;
    AoGtStats stats;
    uint64_t skipped = 0;
    uint64_t totalPixels = 0;
    size_t probesBytes = 0;
    size_t cellsBytes = 0;
    size_t unoccBytes = 0;
    bool j1Ok = false;
    std::string j1Why;
};

AoGtRun measureAoGt()
{
    AoGtRun run;
    const std::string profile = (fs::path(projectRoot()) / kAoGtConfigDir).string();
    {
        Engine eng(profile);
        run.state = parseStateView(eng.stateRaw());
        std::printf("  引擎 /state 渲染尺寸 = %ux%u\n", run.state.renderWidth,
            run.state.renderHeight);
        run.bundle = eng.readback(kAoGtReadbackDir);
        std::printf("  /readback → 帧 %u\n", run.bundle.frame);
    }

    const RtgiSceneFacts facts = loadRtgiSceneFacts((fs::path(projectRoot())
        / kAoGtConfigDir).string());
    run.grid = aoGtGridFrom(facts.grid);
    requireBundleFiles(run.bundle);
    run.manifest = parseManifestView(readFileText(run.bundle.manifest), run.entries);
    run.render = ReadbackFrameSize{run.state.renderWidth, run.state.renderHeight};
    for (size_t i = 0; i < run.bundle.files.size(); ++i)
        run.layers.push_back(parseReadbackLayer(readFileBytes(run.bundle.files[i]),
            std::string(RGL::kRawReadbackAttachments[i])));

    const fs::path root = fs::path(buildRglDir());
    const std::vector<uint8_t> probes = readBin(root / kAoGtProbesName);
    const std::vector<uint8_t> cells = readBin(root / kAoGtCellsName);
    const std::vector<uint8_t> unocc = readBin(root / kAoGtUnoccName);
    std::string why;
    run.j1Ok = checkAoGtInputs(probes, cells, unocc, run.grid, run.layers, run.entries,
        run.render, run.manifest, run.state, why);
    run.j1Why = why;
    if (!run.j1Ok)
        throw std::runtime_error("ao-gt: 输入前置不成立——J1 红，拒出分布读数：" + why);
    run.probesBytes = probes.size();
    run.cellsBytes = cells.size();
    run.unoccBytes = unocc.size();

    run.ssaoBytes = readbackAoStats(run.layers.front());
    const AoGtFieldView field = makeField(cells, unocc, run.grid);
    const ReadbackLayer& ao = run.layers[0];
    const ReadbackLayer& pos = run.layers[1];
    const ReadbackLayer& nor = run.layers[2];
    run.totalPixels = static_cast<uint64_t>(ao.width) * ao.height;
    std::vector<double> ssao, gt;
    ssao.reserve(run.totalPixels);
    gt.reserve(run.totalPixels);
    for (uint64_t i = 0; i < run.totalPixels; ++i) {
        double p[3] = {0.0, 0.0, 0.0};
        for (int a = 0; a < 3; ++a) {
            float v = 0.0f;
            std::memcpy(&v, pos.payload.data() + i * pos.bytesPerPixel
                    + static_cast<size_t>(a) * sizeof(float), sizeof(float));
            p[a] = static_cast<double>(v) + run.manifest.renderOrigin[a];
        }
        int16_t nx = 0, ny = 0;
        std::memcpy(&nx, nor.payload.data() + i * nor.bytesPerPixel, sizeof(int16_t));
        std::memcpy(&ny, nor.payload.data() + i * nor.bytesPerPixel + sizeof(int16_t),
            sizeof(int16_t));
        double n[3];
        aoGtOctDecode(nx, ny, n);
        double gtAo = 0.0;
        if (aoGtSamplePixel(field, p, n, gtAo) != AoGtSkip::None) {
            ++run.skipped;
            continue;
        }
        ssao.push_back(ao.payload[i] / 255.0);
        gt.push_back(gtAo);
    }
    if (!ssao.empty())
        run.stats = aoGtCompare(ssao, gt);
    return run;
}

std::string fixed2(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

std::string fixed4(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%+.4f", v);
    return buf;
}

/// 分布打印（生命周期阶段 2：只读 run，不碰引擎）。**这一整段都是报告，不是判据**。
void printReport(const AoGtRun& run)
{
    std::printf("\n  输入：GT probes=%zu B cells=%zu B unocc=%zu B / 网格 %ux%ux%u\n",
        run.probesBytes, run.cellsBytes, run.unoccBytes, run.grid.res[0], run.grid.res[1],
        run.grid.res[2]);
    const double frac = run.totalPixels == 0 ? 0.0
        : static_cast<double>(run.stats.comparable) / static_cast<double>(run.totalPixels);
    std::printf("  可比像素 %llu/%llu（%.2f%%），跳过 %llu（E_unocc RGB 均值 ≤ 1e-6 / 非有限）\n",
        static_cast<unsigned long long>(run.stats.comparable),
        static_cast<unsigned long long>(run.totalPixels), 100.0 * frac,
        static_cast<unsigned long long>(run.skipped));
    if (run.stats.comparable == 0) {
        std::printf("  🔴 可比像素为 0——没有分布可报（先看 J2 的失败原因）\n");
        return;
    }
    std::printf("  SSAO AO 均值 %.4f   GT AO 均值 %.4f\n", run.stats.ssaoMean,
        run.stats.gtMean);
    std::printf("  diff = SSAO - GT：mean %s，p5 %s，p50 %s，p95 %s，|.|mean %.4f，|.|p95 %.4f\n",
        fixed4(run.stats.diffMean).c_str(), fixed4(run.stats.diffP5).c_str(),
        fixed4(run.stats.diffP50).c_str(), fixed4(run.stats.diffP95).c_str(),
        run.stats.absDiffMean, run.stats.absDiffP95);
    std::printf("  遮挡量均值：SSAO %.4f  GT %.4f\n", run.stats.ssaoOcclusionMean,
        run.stats.gtOcclusionMean);
    std::printf("  Pearson（遮挡量）%.3f，Spearman（平均秩）%.3f\n", run.stats.pearson,
        run.stats.spearman);
    for (const auto& b : run.stats.buckets) {
        const double pct = run.totalPixels == 0 ? 0.0
            : 100.0 * static_cast<double>(b.count) / static_cast<double>(run.totalPixels);
        std::printf("  SSAO AO < %.2f：%llu px（%.2f%%），GT mean %.4f，SSAO mean %.4f\n",
            b.threshold, static_cast<unsigned long long>(b.count), pct, b.gtMean, b.ssaoMean);
    }
    std::printf("  全局遮挡增益拟合（GT_occ ≈ g·SSAO_occ）：g=%.4f，残差 RMS=%.4f\n",
        run.stats.gain, run.stats.gainResidualRms);
    std::printf("  report-only：本行不设阈值，分布本身就是交付\n");
}

/// 两条判据（生命周期阶段 3：只读 run，纯判决）。
std::vector<Verdict> judgeAoGt(const AoGtRun& run)
{
    std::string j2Why;
    const bool j2 = aoGtBothAlive(run.ssaoBytes.min, run.ssaoBytes.max, run.totalPixels,
        run.stats, j2Why);
    const double spread = run.stats.gtP95 - run.stats.gtP5;
    const double cov = run.totalPixels == 0 ? 0.0
        : static_cast<double>(run.stats.comparable) / static_cast<double>(run.totalPixels);

    std::vector<Verdict> vs;
    vs.push_back(verdictFor("ao-gt-inputs", run.j1Ok,
        run.j1Ok ? "GT 三件尺寸互推 / 探针格点与配置一致 / readback 三容器自洽 / "
                   "manifest 与 /state 无矛盾"
                 : run.j1Why));
    vs.push_back(verdictFor("ao-gt-both-alive", j2,
        j2 ? "SSAO min=" + std::to_string(run.ssaoBytes.min) + " max="
                + std::to_string(run.ssaoBytes.max) + " · GT p95−p5="
                + fixed4(spread) + " · 可比 " + fixed2(100.0 * cov) + "%"
           : j2Why));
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

int cmdAoGt()
{
    std::printf("ao-gt —— 逐像素 SSAO AO vs GT 天空可见度（report-only，不设画质阈值）\n");
    requireConfigPinned();
    std::printf("  ✓ 冻结配置自检通过（rtgi.enabled/reference=true / ao.strength=0.5 / "
                "rpc=true / headless=true）\n");
    clearStaleArtifacts();

    AoGtRun run = measureAoGt();
    printReport(run);
    const std::vector<Verdict> vs = judgeAoGt(run);
    printVerdicts(vs);

    logCall("ao-gt", {{"frame", std::to_string(run.bundle.frame)},
                         {"render", std::to_string(run.render.width) + "x"
                             + std::to_string(run.render.height)},
                         {"comparable", std::to_string(run.stats.comparable)},
                         {"skipped", std::to_string(run.skipped)},
                         {"ssaoMean", fixed2(run.stats.ssaoMean)},
                         {"gtMean", fixed2(run.stats.gtMean)},
                         {"pearson", fixed2(run.stats.pearson)},
                         {"spearman", fixed2(run.stats.spearman)},
                         {"gain", fixed2(run.stats.gain)}},
        vs);
    const bool ok = std::ranges::all_of(vs, [](const Verdict& v) { return v.ok; });
    std::printf("\n%s\n", ok ? "全部判据绿" : "有判据红（正文点名先查哪一层）");
    return ok ? 0 : 1;
}

}  // namespace RGL::imgqa
