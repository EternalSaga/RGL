// rtgi_grid_engine.cpp —— `rtgi-grid` 的**引擎会话与产物读盘层**（RTGI 批 2 刀 5）。
//
// 🔴 这条缝按**失效形态**切，不是按行数找空位：本层回答的问题是"怎么把引擎跑起来、怎么把它
// 吐出的五件产物与一行汇总读成可信的数"（坏法 = 配置副本没生效 / 日志格式漂了 / 文件读到旧的 /
// 小端读错），而 `rtgi_grid.cpp` 回答的是"闭式算子判得对不对"（坏法 = 算错）。两者红了走的是
// 完全不同的排查路径，且本层被**三个臂共用**（基线 / 敏感性 / 门关）——它一旦漂，三条判据一起
// 失去意义，所以它必须是一个能单独读完整、单独审的 TU。
//
// 汇总行格式的**唯一出处** = kdx/rtgi_bake_dump.cppm::logGridSummary；本文件是它的读侧。
// 改那边先看这里（解析失败一律抛并附日志尾部，绝不"读到 0"——一个看起来合法的 0 比抛更糟）。

#include "rtgi_grid.h"
#include "imgqa_io.h"  // 文件读写唯一口径层（readTextFile / readBinaryFile / writeTextFile）

#include "engine_lua_edit.h"
#include "engine_profile_gates.h"  // ensureRpcProfileForm

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;

/// 报错文案前缀：点名本仪器（`imgqa_io.h` 头注解释了前缀为什么留在调用方而不是写死在层里）。
constexpr const char* kIoErr = "rtgi-grid: 读不到 ";

bool grabAfter(const std::string& text, const std::string& needle, uint64_t& into)
{
    const size_t p = text.rfind(needle);
    if (p == std::string::npos)
        return false;
    into = std::strtoull(text.c_str() + p + needle.size(), nullptr, 10);
    return true;
}

/// 取 needle 之后的**两个**整数（汇总行里 "hits 123 → 456" 的形态）。🔴 不能像单值那样
/// rfind(" → ")：同一行里 "filterLinear=false → 采样路径 …" 也含 " → "，rfind 会取到它，
/// 然后 strtoull 在中文串上返回 0 —— 一个"读到了 0"的假读数比抛更糟。
bool grabPairAfter(const std::string& text, const std::string& needle, uint64_t& a, uint64_t& b)
{
    const size_t p = text.rfind(needle);
    if (p == std::string::npos)
        return false;
    const char* s = text.c_str() + p + needle.size();
    char* e = nullptr;
    a = std::strtoull(s, &e, 10);
    if (e == s)
        return false;
    while (*e != '\0' && (*e < '0' || *e > '9'))
        ++e;  // 跳过 " → "（多字节分隔）
    char* e2 = nullptr;
    b = std::strtoull(e, &e2, 10);
    return e2 != e;
}

}  // namespace

// ── 跨 TU 共享面（rtgi_grid_arms.cpp 也用；声明 = rtgi_grid.h）────────────────

// ── 前提守卫（跑不成 ≠ 跑出来红；抛 = rc 3，绝不静默）─────────────────────
// 三道守卫问的都是「这次跑出来的东西能不能信」，与本文件的失效形态同源，故不住编排 TU。

/// 五件互推（不是同一次 run 的产物 = 抛；日志回显 ≠ 配置 = 抛）。
void guardArtifactSizes(uint32_t probeCount, uint32_t raysLow, uint32_t raysHigh,
    const GridLogSummary& summary, const Baseline& b)
{
    const auto n = [](const std::vector<uint8_t>& v) { return v.size(); };
    if (n(b.probesBytes) / kGridProbeBytes != probeCount
        || n(b.raysBytes) != static_cast<size_t>(probeCount) * raysHigh * kGridRayBytes
        || n(b.hitsBytes) != static_cast<size_t>(probeCount) * raysHigh * 4u
        || n(b.cellsLow) != static_cast<size_t>(probeCount) * kGridCellBytes
        || n(b.cellsHigh) != static_cast<size_t>(probeCount) * kGridCellBytes
        || n(b.totalLow) != static_cast<size_t>(probeCount) * kGridCellBytes
        || n(b.totalHigh) != static_cast<size_t>(probeCount) * kGridCellBytes)
        throw std::runtime_error("rtgi-grid: 五件产物互推失败（不是同一次 run 的产物？尺寸 = "
                                 "探针×{12, 4R×24, 4R×4, 108, 108}）");
    if (summary.probes != probeCount || summary.raysLow != raysLow
        || summary.raysHigh != raysHigh)
        throw std::runtime_error("rtgi-grid: 日志回显（probes " + std::to_string(summary.probes)
            + " rays " + std::to_string(summary.raysLow) + "）≠ 配置（"
            + std::to_string(probeCount) + " / " + std::to_string(raysLow)
            + "）——配置副本没生效？");
}

/// 格点阵对账：probes.bin 必须等于配置 AABB 现算的格点（公式漂移 = 米级差，容差 1e-5 只盖
/// float 收窄；这是"格点阵公式只有一份"的机器对账，见 rtgi_bake.cppm 落盘契约）。
void guardLattice(const std::vector<uint8_t>& probesBytes, const RtgiGridParams& gp)
{
    for (uint32_t iz = 0; iz < gp.res[2]; ++iz)
        for (uint32_t iy = 0; iy < gp.res[1]; ++iy)
            for (uint32_t ix = 0; ix < gp.res[0]; ++ix) {
                const size_t p = (static_cast<size_t>(iz) * gp.res[1] + iy) * gp.res[0] + ix;
                const uint32_t idx[3] = {ix, iy, iz};
                for (int a = 0; a < 3; ++a) {
                    const double lo = gp.aabbMin[a], hi = gp.aabbMax[a];
                    const double expect = lo + (hi - lo) * static_cast<double>(idx[a])
                                                   / static_cast<double>(gp.res[a] - 1u);
                    const double got = gridF32at(probesBytes, p * kGridProbeBytes + a * 4);
                    if (std::abs(got - expect) > 1e-5)
                        throw std::runtime_error(
                            "rtgi-grid: probes.bin 格点 [" + std::to_string(p) + "."
                            + std::to_string(a) + "] = " + std::to_string(got)
                            + " ≠ 配置 AABB 现算 " + std::to_string(expect)
                            + "（格点阵公式漂了 = 两个来源）");
                }
            }
}

/// 探针必须在一切几何之外（精确闭式与逐射线重放的共同前提；被未来改场景破坏时当场拒跑）。
void guardClearance(const std::vector<uint8_t>& probesBytes, uint32_t probeCount,
    const std::vector<RtgiInstance>& instances)
{
    for (uint32_t p = 0; p < probeCount; ++p) {
        const double pos[3] = {gridF32at(probesBytes, p * kGridProbeBytes),
            gridF32at(probesBytes, p * kGridProbeBytes + 4),
            gridF32at(probesBytes, p * kGridProbeBytes + 8)};
        for (const auto& inst : instances)
            if (const double clear = rtgiGridProbeClearance(pos, inst); clear < 0.2)
                throw std::runtime_error("rtgi-grid: 探针 " + std::to_string(p)
                    + " 落在实例 " + inst.type + " 的 0.2m 内（clearance="
                    + std::to_string(clear)
                    + "）——精确闭式/重放的前提被破坏，改网格 AABB 或挪场景");
    }
}

std::string gridCellsName(uint32_t rays)
{
    return "rtgi_grid_cells_r" + std::to_string(rays) + ".bin";
}

std::string gridSurfaceCellsName(uint32_t rays)
{
    return "rtgi_grid_cells_surface_r" + std::to_string(rays) + ".bin";
}

std::vector<uint8_t> readGridBin(const std::string& path)
{
    try {
        return readBinaryFile(path, kIoErr);
    }
    catch (const std::exception&) {
        throw std::runtime_error("rtgi-grid: 读不到 " + path
            + "（网格烘焙没跑？见前提守卫①：门关/门没开/RT 能力不齐）");
    }
}

float gridF32at(const std::vector<uint8_t>& b, size_t byte)
{
    float v = 0.0f;
    std::memcpy(&v, b.data() + byte, 4);
    return v;
}

uint32_t gridU32at(const std::vector<uint8_t>& b, size_t byte)
{
    uint32_t v = 0;
    std::memcpy(&v, b.data() + byte, 4);
    return v;
}

double gridMaxRadiance(const std::vector<RtgiInstance>& instances)
{
    double m = 0.0;
    for (const auto& i : instances)
        m = std::max({m, i.cr, i.cg, i.cb});
    return m;
}

/// 日志行是否为网格烘焙汇总行（`rtgi: grid bake <探针数> ...`）；后接 `cache: ...` 的诊断行不算。
bool isGridBakeSummaryLine(const std::string& line, std::string& out)
{
    constexpr std::string_view kPrefix = "rtgi: grid bake ";
    const size_t t = line.find(kPrefix);
    if (t == std::string::npos || t + kPrefix.size() >= line.size()
        || !std::isdigit(static_cast<unsigned char>(line[t + kPrefix.size()])))
        return false;
    out = line.substr(t);  // 取掉日志前缀（时间戳/级别），从本模块的原文开始解析
    return true;
}

GridLogSummary parseGridSummary(const std::string& logPath, bool required)
{
    const auto raw = readBinaryFile(logPath, kIoErr);
    const std::string text(raw.begin(), raw.end());
    std::string line, lastLine;
    std::istringstream in(text);
    bool found = false;
    while (std::getline(in, line)) {
        if (!isGridBakeSummaryLine(line, lastLine))
            continue;
        found = true;
    }
    GridLogSummary s;
    if (!found) {
        if (required)
            throw std::runtime_error("rtgi-grid: 引擎日志里没有网格烘焙汇总行（rtgi 门没开？设备 "
                                     "RT 能力不齐？烘焙崩在落盘之前？）见 "
                + logPath + logTail(logPath, 8));
        return s;  // 门关臂：probes = 0 = 期望值（由调用方断言"产物也不在"）
    }
    const bool ok = grabAfter(lastLine, "grid bake ", s.probes)
        && grabAfter(lastLine, "射线 ", s.raysLow)
        && grabPairAfter(lastLine, "hits ", s.hitsLow, s.hitsHigh);
    if (!ok)
        throw std::runtime_error("rtgi-grid: 汇总行解析失败：'" + lastLine + "'");
    s.raysHigh = s.raysLow * kGridRayMultiplier;
    const size_t fl = lastLine.rfind("filterLinear=");
    if (fl != std::string::npos) {
        s.hasFilterLinear = true;
        const char c = lastLine[fl + 13];
        if (c == 't' || c == '1')
            s.filterLinear = true;
        else if (c == 'f' || c == '0')
            s.filterLinear = false;
        else
            throw std::runtime_error(
                std::string("rtgi-grid: filterLinear 读数不是布尔（'") + c
                + "'）——日志格式改了，读数不许猜");
    }
    return s;
}

std::string stageGridProfile(const std::string& configDir, bool rtgiReference)
{
    // 展开口径 = `pathUnderProjectRoot`（唯一实现住 `engine.cpp`，契约 → `imgqa.h`）；这里原先
    // 自己写 `is_absolute()`，与调用方 `main.cpp` 那套（额外认前导 '/'）不是同一条判据。
    const fs::path src(pathUnderProjectRoot(configDir));
    const fs::path dst = fs::path(buildKdxDir()) / "imgqa_rtgi_grid_profile";
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst);
    // 场景档目录（`scenes/<name>.lua`）也要随配置副本搬过去（递归拷贝）。
    fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing);

    auto edit = [&](const fs::path& file, auto&& fn) {
        std::ifstream f(file);
        std::stringstream buf;
        buf << f.rdbuf();
        std::string text = buf.str();
        fn(text, file.filename().string());
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
    };
    // ① RPC 打开（Engine 驱动要它；顺带补齐缺席的 rpc_port）② **headless 开**
    // （本目录是离屏判据用的）③ rtgi.reference 按臂开（RT 恒前置，`rtgi.enabled` 键已删）。
    // 渲染门（shadow/env/ao/wet…）一个不碰——本仪器判的是网格事实，不是像素。
    ensureRpcProfileForm(dst.string());
    // 🔴 `headless = true` 必须在**这里**改，别指望源配置或 Engine 类：源 `qa/configs/proc_scene`
    // 的 `headless = false` 是**给 `just run-procedural` 开窗口亲眼看**用的（那是它存在的理由，
    // 见该文件头注释），而那条配方**直接读源目录、不读本 staging 副本**⟹ 本目录只有 imgqa 用，
    // 没有任何理由留窗口。`Engine` 类也不兜底（全仓只有 `engine_profile.cpp` 那条 makeProfile
    // 路改 headless），漏改 = 每次跑判据都弹一个没用的窗抢焦点（2026-10-28 用户叫停实测踩到）。
    edit(dst / "runtime.lua",
        [](std::string& t, const std::string&) { subLuaLine(t, "headless", "true", "runtime.lua"); });
    edit(dst / "runtime.lua", [rtgiReference](std::string& t, const std::string& f) {
        if (rtgiReference)
            replaceValueInBlock(t, f, "rtgi", "reference", "true");
    });
    return dst.string();
}

void deleteGridArtifacts(const std::string& runDir, uint32_t raysLow, uint32_t raysHigh)
{
    std::error_code ec;
    for (const char* name : {kGridProbesName, kGridRaysName, kGridHitsName})
        fs::remove(fs::path(runDir) / name, ec);
    fs::remove(fs::path(runDir) / gridCellsName(raysLow), ec);
    fs::remove(fs::path(runDir) / gridCellsName(raysHigh), ec);
}

void deleteGtArtifacts(const std::string& runDir)
{
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(runDir,
             fs::directory_options::skip_permission_denied, ec)) {
        std::error_code tec;
        if (ec || !e.is_regular_file(tec))
            continue;
        const std::string name = e.path().filename().string();
        if (name.starts_with("rt_gt"))
            fs::remove(e.path(), ec);
    }
}

void deleteAllGridArtifacts(const std::string& runDir)
{
    // 浅臂（刀 5b）的删除面：前缀 glob，理由见 rtgi_grid.h 声明处（起跑前不知道 R）。
    // 目录不存在/不可达 = 静默返回（runDir = buildKdxDir() 的产物，Engine 会建它；本函数
    // 的两个调用点一个在起跑前一个在读盘后，都不依赖"这里必须炸"）。
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(runDir, fs::directory_options::skip_permission_denied, ec)) {
        std::error_code tec;
        if (ec || !e.is_regular_file(tec))
            continue;
        if (e.path().filename().string().starts_with("rtgi_grid_"))
            fs::remove(e.path(), ec);
    }
}

std::string runGridEngine(const std::string& profile, const std::string& runDir)
{
    // 网格判据读的是落盘五件产物；RTGI 网格盘缓存命中会跳过 dump（只装缓存）⟹ 显式冷跑。
#ifdef _WIN32
    _putenv_s("KDX_RTGI_CACHE", "0");
#else
    setenv("KDX_RTGI_CACHE", "0", 1);
#endif
    {
        Engine eng(profile);
        eng.advanceFrames(8);  // 热身按帧数；烘焙在启动期已跑完并落盘
    }  // Engine 析构 = /quit 干净退出 + 日志随 C 运行时收尾落盘（SIGTERM 路径会丢缓冲）
    return (fs::path(runDir) / "imgqa_run.log").string();
}

}  // namespace Knodax::imgqa
