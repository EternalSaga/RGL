// rtgi_hits.cpp —— `imgqa rtgi-hits`：逐像素闭式对拍（RTGI 批 2 刀 4b-1）。
//
// ## 这台仪器判什么（brief = docs/rtgi批2_场景TLAS.md §1.10）
//
// 自己把引擎开着 RT 起跑 → 读探针落盘的 `rtgi_probe_rays.bin` + `rtgi_probe_hits.bin` →
// 用独立第二实现（rtgi_closed_form.cpp，场景事实来自两份数据档）算出每条射线该打中什么 →
// 逐像素对拍 `(hitKind, instanceIndex, distanceT)`（决定 B：primitiveIndex 只作合法区间
// 信息位）。判据成对（§1.10.4）：**正半** = 真实 9 万条射线逐像素全过；**反半** = 在 hits
// 的字节上注入错值（rtgi_hits_inject.cpp），断言判据必须红且红在那一格。
//
// ## 两种模式（数据驱动，不靠旗标猜）
//
//   · **全量**（scene.lua 的 entities 全是 proc 预设）：逐像素双向对拍 + 反半。
//     qa/configs/proc_scene 走这条，miss 应当是 0（地面铺满 + 两墙挡天穹是它的正确答案，
//     由「闭式也判 miss=0」的对拍兑现，不是单独断言一个 0）。
//   · **弱**（scene.lua 含 glb/cube：闭式侧没有它的模型）：只判**格式一致性 + 非平凡性**。
//     🔴 弱模式**不判**「每条射线该打中什么」——bistro 的几何是真实 glb，闭式侧无模型，
//     任何"该打中什么"的断言都是无中生有；也不跑反半（没有可违反的期望可归因到单格）。
//     边界写进读数行，不许被下游读成「两个场景都全量过了」。
//
// ## 前提守卫（跑不成 ≠ 跑出来红；抛 = rc 3，绝不静默）
//
//  ① 四件探针产物**起跑前删除**、起跑后必须存在——writeIfChanged 的「内容没变不重写」
//     意味着陈旧文件能长得和新鲜的一模一样，删除是唯一可靠的「这次真跑了」证据。
//  ② 引擎日志必须有本次的 `rtgi: probe … rays / hits=… miss=…` 汇总行 + TLAS 实例数
//     （门没开 / 设备能力不齐 = 探针根本没跑；Engine 析构走 /quit 干净退出，INFO 行随
//     C 运行时收尾落盘——SIGTERM 路径会丢缓冲，所以这里读的是析构之后的日志）。
//  ③ bin 记录数 == 日志 total == PPM 头 W·H；全量模式再加 instanceCount == 数据档实例数
//     （slot 映射前提「每 proc entity 一枚实例、按声明序领槽」被未来改动破坏时当场出声）。
//
// 一台仪器一个 TU 的既有形态（样板 = probe.cpp）：Verdict + logCall。判据契约（容差理由 +
// guard 出处）住 `judgments_table_rtgi.cpp`，`imgqa check` 可查。
#include "rtgi_hits.h"

#include "engine_lua_edit.h"
#include "imgqa.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <utility>
#include <sstream>
#include <string>
#include <vector>

namespace RGL::imgqa {
namespace {

namespace fs = std::filesystem;

constexpr const char* kRaysName = "rtgi_probe_rays.bin";
constexpr const char* kHitsName = "rtgi_probe_hits.bin";
constexpr const char* kInstancePpmName = "rtgi_probe_instance.ppm";
constexpr const char* kDistancePpmName = "rtgi_probe_distance.ppm";

std::vector<uint8_t> readBinOrThrow(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw std::runtime_error("读不到 " + p.string() + "（探针没跑？见前提守卫注释①）");
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    return data;
}

}  // namespace

// ── bin 读盘（布局注释 → rtgi_hits.h 文件头；尺寸互推守卫在这里，不写死网格 W×H）──
// 🔴 这两个定义**不在**匿名 namespace：rtgi_hits.h 声明了它们（selftest 的读盘往返断言
// 直接打这里）。留在匿名 namespace 会造出「声明有、定义是另一个内部函数」的链接期空洞。

std::vector<RtgiRay> rtgiReadRays(const std::vector<uint8_t>& bytes)
{
    static_assert(sizeof(RtgiRay) == 24);
    if (bytes.size() % 24 != 0)
        throw std::runtime_error("rtgi-hits: rays.bin 长度不是 24 的整数倍（布局变了？）");
    std::vector<RtgiRay> out(bytes.size() / 24);
    for (size_t i = 0; i < out.size(); ++i)
        std::memcpy(out.data() + i, bytes.data() + i * 24, 24);
    return out;
}

std::vector<RtgiGpuHit> rtgiReadHits(const std::vector<uint8_t>& bytes)
{
    static_assert(sizeof(RtgiGpuHit) == 16);
    if (bytes.size() % 16 != 0)
        throw std::runtime_error("rtgi-hits: hits.bin 长度不是 16 的整数倍（布局变了？）");
    std::vector<RtgiGpuHit> out(bytes.size() / 16);
    for (size_t i = 0; i < out.size(); ++i) {
        auto& h = out[i];
        const uint8_t* b = bytes.data() + i * 16;
        std::memcpy(&h.distanceT, b, 4);
        std::memcpy(&h.hitKind, b + 4, 4);
        std::memcpy(&h.instanceIndex, b + 8, 4);
        std::memcpy(&h.primitiveIndex, b + 12, 4);
    }
    return out;
}

namespace {

/// 从 P6 PPM 头读网格尺寸（同一次 run 的产物；读不到 = 探针产物不全，抛）。
void readPpmSize(const fs::path& p, uint32_t& w, uint32_t& h)
{
    std::ifstream in(p);
    std::string magic;
    if (!(in >> magic) || magic != "P6")
        throw std::runtime_error("rtgi-hits: " + p.string() + " 不是 P6 PPM");
    if (!(in >> w >> h))
        throw std::runtime_error("rtgi-hits: " + p.string() + " 头里读不到宽高");
}

// ── 引擎日志守卫（②）──────────────────────────────────────────────────────────

struct ProbeSummary {
    uint64_t total = 0, hits = 0, miss = 0, instanceCount = 0;
};

bool grabAfter(const std::string& text, const std::string& needle, uint64_t& into)
{
    const size_t p = text.rfind(needle);
    if (p == std::string::npos)
        return false;
    into = std::strtoull(text.c_str() + p + needle.size(), nullptr, 10);
    return true;
}

/// 从引擎 stdout 日志里取**最后一条**探针汇总行（重试/多跑都在同一份日志里追加）。
/// 行格式的唯一出处 = rgl/rtgi_probe_impl.cppm 的 logProbeSummary（改那边先看这里）。
ProbeSummary parseProbeSummary(const std::string& logPath)
{
    std::ifstream in(logPath, std::ios::binary);
    if (!in)
        throw std::runtime_error("rtgi-hits: 读不到引擎日志 " + logPath);
    std::string line, lastSummary, lastHist;
    while (std::getline(in, line)) {
        if (line.find("rays / hits=") != std::string::npos)
            lastSummary = line;
        if (line.find("TLAS 实例数") != std::string::npos)
            lastHist = line;
    }
    ProbeSummary s;
    const bool ok = grabAfter(lastSummary, "probe ", s.total)
        && grabAfter(lastSummary, "hits=", s.hits) && grabAfter(lastSummary, "miss=", s.miss)
        && grabAfter(lastHist, "TLAS 实例数 ", s.instanceCount);
    if (!ok)
        throw std::runtime_error("rtgi-hits: 引擎日志里没有探针汇总（rtgi 门没开？设备 RT "
                                 "能力不齐？探针崩在落盘之前？）见 "
            + logPath + logTail(logPath, 8));
    if (s.hits + s.miss != s.total)
        throw std::runtime_error("rtgi-hits: 日志 hits+miss ≠ total（读串行了？）");
    return s;
}

// ── 配置副本（冻结目录 + 三处回读管线键；渲染门一个不碰）─────────────────────

std::string stageRtgiProfile(const std::string& configDir)
{
    const fs::path src = configDir.starts_with('/')
        ? fs::path(configDir)
        : fs::path(projectRoot()) / configDir;
    const fs::path dst = fs::path(buildRglDir()) / "imgqa_rtgi_hits_profile";
    std::error_code ec;
    fs::remove_all(dst, ec);
    fs::create_directories(dst);
    for (const auto& e : fs::directory_iterator(src))
        fs::copy_file(e.path(), dst / e.path().filename(), fs::copy_options::overwrite_existing);

    auto edit = [&](const fs::path& file, auto&& fn) {
        std::ifstream f(file);
        std::stringstream buf;
        buf << f.rdbuf();
        std::string text = buf.str();
        fn(text, file.filename().string());
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
    };
    // ① RPC 打开（Engine 驱动要它）② llm_debug 关（第 8 帧自截自退会抢跑）③ rtgi 门开。
    // 渲染门（shadow/env/ao/wet…）一个不碰——本仪器判的是命中事实，不是像素。
    // 定位失败一律抛（engine_lua_edit 的契约）：「配置看起来写了、实际跑在出厂值上」
    // 在这台仪器上的形态 = rtgi 门没开 → 守卫② 红，但归因会绕远路，不如在写侧就炸。
    edit(dst / "diagnostics.lua",
        [](std::string& t, const std::string& f) { subLuaLine(t, "rpc", "true", f); });
    edit(dst / "runtime.lua", [](std::string& t, const std::string&) {
        subLuaLine(t, "llm_debug", "false", "runtime.lua");
    });
    edit(dst / "runtime.lua", [](std::string& t, const std::string& f) {
        replaceValueInBlock(t, f, "rtgi", "enabled", "true");
    });
    return dst.string();
}

// ── 对拍循环（正半与反半共用同一个算子；红了点名像素）───────────────────────

struct FailSplit {
    uint64_t solid = 0, sphere = 0, miss = 0;
};

struct CompareRun {
    std::map<int, RtgiClassStats> byClass;
    std::vector<std::pair<size_t, RtgiPixelVerdict>> failures;  ///< 前 8 条（点名像素）
    FailSplit fails;
    uint64_t red = 0, gpuHits = 0, gpuMiss = 0, ties = 0;
};

/// 一格的对拍结果并入统计（分桶 + 失败计数 + 前 8 条点名样本）。
void accumulateCell(CompareRun& r, size_t p, const RtgiGpuHit& gpu, const RtgiPixelVerdict& v)
{
    auto& st = r.byClass[static_cast<int>(v.shapeClass)];
    ++st.pixels;
    st.ties += v.tie ? 1 : 0;
    st.maxDeviation = std::max(st.maxDeviation, v.deviation);
    if (v.ratio > st.maxRatio) {
        st.maxRatio = v.ratio;
        st.maxRatioPixel = p;
    }
    if (gpu.hitKind == 1u)
        ++r.gpuHits;
    else
        ++r.gpuMiss;
    if (v.tie)
        ++r.ties;
    if (v.ok)
        return;
    ++r.red;
    if (std::strcmp(v.reason, "miss") == 0)
        ++r.fails.miss;
    else if (v.shapeClass == kClassSphere || v.shapeClass == kClassSphereGap)
        ++r.fails.sphere;
    else
        ++r.fails.solid;
    if (r.failures.size() < 8)
        r.failures.emplace_back(p, v);
}

CompareRun runCompare(const std::vector<RtgiRay>& rays, const std::vector<RtgiGpuHit>& hits,
    const std::vector<RtgiInstanceGeom>& geom, double tMax)
{
    CompareRun r;
    for (size_t p = 0; p < rays.size(); ++p) {
        const RtgiExpected exp = rtgiExpectHit(rays[p], geom, tMax);
        const RtgiPixelVerdict v = rtgiComparePixel(rays[p], hits[p], exp);
        accumulateCell(r, p, hits[p], v);
    }
    return r;
}

const char* className(int cls)
{
    switch (cls) {
        case kClassMiss: return "miss";
        case kClassGround: return "地面";
        case kClassWall: return "墙";
        case kClassBox: return "盒";
        case kClassSphere: return "球(确定)";
        case kClassSphereGap: return "球(缝隙带)";
        default: return "?";
    }
}

const char* reasonName(const char* reason)
{
    return reason[0] == '\0' ? "ok" : reason;
}

std::string failLine(const CompareRun& r)
{
    if (r.failures.empty())
        return "无";
    std::string s;
    for (const auto& [p, v] : r.failures)
        s += " px" + std::to_string(p) + "[" + reasonName(v.reason) + " want=slot"
            + std::to_string(v.wantSlot) + "@" + std::to_string(v.wantT) + " got=slot"
            + std::to_string(v.gotSlot) + "@" + std::to_string(v.gotT) + " Δ"
            + std::to_string(v.deviation) + " r" + std::to_string(v.ratio) + "]";
    return s;
}

// ── 反半编排 ──────────────────────────────────────────────────────────────────

struct InjectCheck {
    bool ok = false;
    std::string observed;
};

/// 一条注入的完整反半：字节确实改了 + 只动一格 + 判据恰红在注入格 + reason 对号。
/// 「只动一格」防注入器改飞别处；「reason 对号」防红错了对象（instance 注入红成 distance
/// = 判据的归因不可信）。
InjectCheck checkInjection(RtgiInjectKind kind, const char* wantReason,
    const std::vector<uint8_t>& hitsBytes, const std::vector<RtgiRay>& rays,
    const std::vector<RtgiGpuHit>& baselineHits, const std::vector<RtgiInstanceGeom>& geom,
    double tMax)
{
    InjectCheck out;
    const RtgiInjection inj = rtgiInject(kind, hitsBytes, rays, geom, tMax);
    const bool changed = rtgiInjectionChanged(inj, hitsBytes);
    const auto injHits = rtgiReadHits(inj.bytes);
    size_t diffPixels = 0, firstDiff = 0;
    for (size_t p = 0; p < injHits.size(); ++p) {
        if (std::memcmp(&injHits[p], &baselineHits[p], sizeof(RtgiGpuHit)) != 0) {
            ++diffPixels;
            firstDiff = p;
        }
    }
    const CompareRun r = runCompare(rays, injHits, geom, tMax);
    const bool rightCell = r.red == 1 && !r.failures.empty()
        && r.failures[0].first == inj.pixel
        && std::strcmp(r.failures[0].second.reason, wantReason) == 0;
    out.ok = changed && diffPixels == 1 && firstDiff == inj.pixel && rightCell;
    std::ostringstream os;
    os << "注入格 px" << inj.pixel << " 字节改动=" << (changed ? "是" : "否")
       << " 影响格数=" << diffPixels << " 判据红格数=" << r.red;
    if (!r.failures.empty())
        os << " 首红 px" << r.failures[0].first << "[" << reasonName(r.failures[0].second.reason)
           << "]";
    if (kind == RtgiInjectKind::SphereShift)
        os << " δ=" << inj.shift;
    if (kind == RtgiInjectKind::InstanceSwap)
        os << " →slot" << inj.wantSlot;
    out.observed = os.str();
    return out;
}

/// 一枚实例的三角形数（primitiveIndex 合法区间的上界；公式出处 = procedural_geometry
/// 接口文档「三角形数 = 12（盒）/ 2·slices + (stacks−2)·slices·2（球）」，
/// procedural_presets.lua 的注释引的同一条）。
uint32_t triCountOf(const RtgiShape& s)
{
    if (!s.sphere)
        return 12u;
    return 2u * s.slices + (s.stacks - 2u) * s.slices * 2u;
}

/// primitiveIndex / instanceIndex 的合法区间扫描（决定 B 的信息位：区间判据与三角形
/// **顺序无关**；比顺序 = 把生成器内部结构抄成第二真相源）。
std::pair<uint64_t, uint64_t> scanIndexRanges(const std::vector<RtgiGpuHit>& hits,
    const std::vector<RtgiInstanceGeom>& geom, const ProbeSummary& summary)
{
    std::map<uint32_t, uint32_t> triBySlot;
    for (const auto& g : geom)
        triBySlot[g.inst->slot] = triCountOf(g.inst->shape);
    uint64_t prim = 0, idx = 0;
    for (const auto& h : hits) {
        if (h.hitKind != 1u)
            continue;
        if (h.instanceIndex >= summary.instanceCount)
            ++idx;
        else if (h.primitiveIndex >= triBySlot[h.instanceIndex])
            ++prim;
    }
    return {prim, idx};
}

const RtgiClassStats kEmptyStats {};

const RtgiClassStats& classStats(const CompareRun& r, int c)
{
    const auto it = r.byClass.find(c);
    return it == r.byClass.end() ? kEmptyStats : it->second;
}

// ── 两个模式 ──────────────────────────────────────────────────────────────────

int cmdRtgiHitsFull(const std::string& configDir, const RtgiSceneFacts& facts,
    const ProbeSummary& summary, const std::vector<RtgiRay>& rays,
    const std::vector<RtgiGpuHit>& hits, const std::vector<uint8_t>& hitsBytes,
    const std::vector<RtgiInstanceGeom>& geom)
{
    const CompareRun r = runCompare(rays, hits, geom, facts.tMax);

    const auto [primOutOfRange, idxOutOfRange] = scanIndexRanges(hits, geom, summary);

    const auto& gr = classStats(r, kClassGround);
    const auto& wl = classStats(r, kClassWall);
    const auto& bx = classStats(r, kClassBox);
    const auto& sph = classStats(r, kClassSphere);
    const auto& gap = classStats(r, kClassSphereGap);
    const double solidMaxDev = std::max({gr.maxDeviation, wl.maxDeviation, bx.maxDeviation});

    const std::string obsSolid = "地面 " + std::to_string(gr.pixels) + " 盒 "
        + std::to_string(bx.pixels) + " 墙 " + std::to_string(wl.pixels)
        + " 像素；最大偏差 " + std::to_string(solidMaxDev) + " m；红 "
        + std::to_string(r.fails.solid) + " 格" + failLine(r);
    const Verdict vSolid = verdictFor("rtgi-hits-solid", r.fails.solid == 0, obsSolid);

    const std::string obsSphere = "球(确定) " + std::to_string(sph.pixels) + " 像素 + 缝隙带 "
        + std::to_string(gap.pixels) + "；最大比值(偏差/逐像素界) " + std::to_string(sph.maxRatio)
        + " @px" + std::to_string(sph.maxRatioPixel) + "；红 " + std::to_string(r.fails.sphere)
        + " 格";
    const Verdict vSphere = verdictFor("rtgi-hits-sphere", r.fails.sphere == 0, obsSphere);

    const std::string obsMiss = "GPU miss " + std::to_string(r.gpuMiss) + "；闭式确定命中却 miss "
        + std::to_string(r.fails.miss) + " 格；闭式 miss 类像素 "
        + std::to_string(classStats(r, kClassMiss).pixels);
    const Verdict vMiss = verdictFor("rtgi-hits-miss", r.fails.miss == 0, obsMiss);

    // 非平凡性：四类都有像素（否则 solid/sphere 的绿是空集上的绿——本批点名的假绿形态）
    // + 区间信息位全 0。miss=0 **不是**这里的判据（proc 场景它由对拍 + 闭式侧共同兑现，
    // 换场景它就不是正确答案了）。
    const bool classes = gr.pixels > 0 && wl.pixels > 0 && bx.pixels > 0 && sph.pixels > 0;
    const std::string obsNt = "像素 " + std::to_string(rays.size()) + " hits="
        + std::to_string(r.gpuHits) + " miss=" + std::to_string(r.gpuMiss) + " 并列="
        + std::to_string(r.ties) + " idx越界=" + std::to_string(idxOutOfRange) + " prim越界="
        + std::to_string(primOutOfRange)
        + (classes ? "" : " 🔴 有类别 0 像素（对应判决线的绿是空集上的绿）");
    const Verdict vNt = verdictFor("rtgi-hits-nontrivial",
        classes && idxOutOfRange == 0 && primOutOfRange == 0, obsNt);

    struct InjSpec {
        RtgiInjectKind kind;
        const char* reason;
        const char* name;
    } const kInjs[] = {
        {RtgiInjectKind::InstanceSwap, "instance", "rtgi-hits-inject-instance"},
        {RtgiInjectKind::DistanceShift, "distance", "rtgi-hits-inject-distance"},
        {RtgiInjectKind::HitToMiss, "miss", "rtgi-hits-inject-miss"},
        {RtgiInjectKind::SphereShift, "distance", "rtgi-hits-inject-sphere"},
    };
    std::printf("rtgi-hits[全量] 配置=%s 像素=%zu tMax=%.1f 实例=%zu\n", configDir.c_str(),
        rays.size(), facts.tMax, facts.instances.size());
    for (const auto& [c, st] : r.byClass)
        std::printf("  %-12s 像素 %8llu  最大偏差 %.3e m  最大比值 %.4f  并列 %llu\n",
            className(c), static_cast<unsigned long long>(st.pixels), st.maxDeviation,
            st.maxRatio, static_cast<unsigned long long>(st.ties));
    // 🔴 正半四条**先打再跑反半**：反半的注入器抛（rc=3，如变异「盒求交写反」把可注入格
    // 全消灭）时，正半的归因读数必须已经在 stdout 上——否则最 informative 的一条红被
    // 异常吞掉，只剩日志尾部（本批点名的「崩会吞掉整份汇总」形态，债-166 同族）。
    std::vector<Verdict> vs {vSolid, vSphere, vMiss, vNt};
    for (const auto& v : vs)
        std::printf("  %s\n", v.line().c_str());
    std::fflush(stdout);
    for (const auto& i : kInjs) {
        const InjectCheck c = checkInjection(i.kind, i.reason, hitsBytes, rays, hits, geom,
            facts.tMax);
        vs.push_back(verdictFor(i.name, c.ok, c.observed));
        std::printf("  %s\n", vs.back().line().c_str());
        std::fflush(stdout);
    }

    bool ok = true;
    for (const auto& v : vs)
        ok = ok && v.ok;
    logCall("rtgi-hits", {{"mode", "full"}, {"config", configDir},
        {"pixels", std::to_string(rays.size())}, {"hits", std::to_string(r.gpuHits)},
        {"miss", std::to_string(r.gpuMiss)},
        {"sphereMaxRatio", std::to_string(sph.maxRatio)}},
        vs);
    return ok ? 0 : 1;
}

int cmdRtgiHitsWeak(const std::string& configDir, const RtgiSceneFacts& facts,
    const ProbeSummary& summary, const std::vector<RtgiGpuHit>& hits)
{
    // 格式与非平凡性两条判决线住在纯层（rtgiWeakFormatCheck，selftest 三臂直接打）。
    const RtgiWeakCounts w = rtgiWeakFormatCheck(hits, summary.instanceCount, facts.tMax);
    std::set<uint32_t> distinct;
    for (const auto& h : hits)
        if (h.hitKind == 1u)
            distinct.insert(h.instanceIndex);
    const std::string obsFmt = "kind∉{0,1} " + std::to_string(w.badKind) + " 距离越界 "
        + std::to_string(w.badRange) + " miss哨兵坏 " + std::to_string(w.badSentinel) + " idx越界 "
        + std::to_string(w.outOfRange) + "（实例上界 " + std::to_string(summary.instanceCount) + "）";
    const Verdict vFmt = verdictFor("rtgi-hits-weak-format",
        w.badKind == 0 && w.badRange == 0 && w.badSentinel == 0 && w.outOfRange == 0, obsFmt);

    const bool nontrivial = summary.hits > 0 && summary.miss > 0;
    const std::string obsNt = "hits=" + std::to_string(summary.hits) + " miss="
        + std::to_string(summary.miss) + " distinct=" + std::to_string(distinct.size())
        + "（弱模式**不判**该打中什么：闭式侧无 glb 模型；不跑反半）";
    const Verdict vNt = verdictFor("rtgi-hits-weak-nontrivial", nontrivial, obsNt);

    std::printf("rtgi-hits[弱] 配置=%s 不可全量：%s\n", configDir.c_str(),
        facts.weakReason.c_str());
    std::printf("  %s\n  %s\n", vFmt.line().c_str(), vNt.line().c_str());
    logCall("rtgi-hits", {{"mode", "weak"}, {"config", configDir},
        {"reason", facts.weakReason}, {"hits", std::to_string(summary.hits)},
        {"miss", std::to_string(summary.miss)}},
        {vFmt, vNt});
    return vFmt.ok && vNt.ok ? 0 : 1;
}

}  // namespace

int cmdRtgiHits(const std::string& configDir)
{
    // ① 场景事实（数据消费层；坏数据 = 抛，rc 3）。
    const RtgiSceneFacts facts = loadRtgiSceneFacts(configDir);
    std::vector<RtgiInstanceGeom> geom;
    if (facts.fullyModeled) {
        for (const auto& inst : facts.instances) {
            RtgiInstanceGeom g;
            g.inst = &inst;
            if (inst.shape.sphere)
                g.gap = rtgiSphereMaxGap(inst.shape.radius, inst.shape.stacks,
                              inst.shape.slices)
                * inst.scale;
            geom.push_back(g);
        }
    }

    // ② 起跑前删掉四件探针产物（陈旧文件能长得和新鲜的一模一样——删除是唯一可靠证据）。
    const fs::path run = buildRglDir();
    std::error_code ec;
    for (const char* name : {kRaysName, kHitsName, kInstancePpmName, kDistancePpmName})
        fs::remove(run / name, ec);

    // ③ 引擎起跑（RPC 就绪 = 配置被接受 = rtgi 门真的开了；Engine 自带单实例与 SPV
    //    新鲜度守卫；作用域结束 = /quit 干净退出 + 日志落盘）。
    const std::string profile = stageRtgiProfile(configDir);
    {
        Engine eng(profile);
        eng.advanceFrames(8);  // 热身按帧数；探针在启动期已跑完并落盘
    }
    const std::string logPath = (run / "imgqa_run.log").string();

    // ④ 读盘 + 三道前提守卫（①产物在场 ②日志有本次汇总 ③三方尺寸互推）。
    const auto raysBytes = readBinOrThrow(run / kRaysName);
    const auto hitsBytes = readBinOrThrow(run / kHitsName);
    const ProbeSummary summary = parseProbeSummary(logPath);
    const auto rays = rtgiReadRays(raysBytes);
    const auto hits = rtgiReadHits(hitsBytes);
    uint32_t pw = 0, ph = 0;
    readPpmSize(run / kInstancePpmName, pw, ph);
    if (rays.size() != hits.size() || rays.empty()
        || rays.size() != static_cast<size_t>(summary.total)
        || static_cast<uint64_t>(pw) * ph != rays.size())
        throw std::runtime_error("rtgi-hits: 产物互推失败（rays " + std::to_string(rays.size())
            + " / hits " + std::to_string(hits.size()) + " / PPM " + std::to_string(pw) + "x"
            + std::to_string(ph) + " / 日志 total " + std::to_string(summary.total)
            + "）——不是同一次 run 的产物？");
    if (facts.fullyModeled && summary.instanceCount != facts.instances.size())
        throw std::runtime_error("rtgi-hits: TLAS 实例数 " + std::to_string(summary.instanceCount)
            + " ≠ 数据档实例数 " + std::to_string(facts.instances.size())
            + "——「每 proc entity 一枚实例、按声明序领槽」的前提被破坏，slot 映射不可信");

    if (!facts.fullyModeled)
        return cmdRtgiHitsWeak(configDir, facts, summary, hits);
    return cmdRtgiHitsFull(configDir, facts, summary, rays, hits, hitsBytes, geom);
}

}  // namespace RGL::imgqa
