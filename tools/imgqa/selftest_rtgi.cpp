// selftest_rtgi.cpp —— `rtgi-hits` 口径层自检（RTGI 批 2 刀 4b-1；全部闭式，不启引擎）。
//
// 缝按被测仪器 = `rtgi-hits` 一台（先例 = selftest_block.cpp 等）。四段：
//   · testRtgiSceneFacts  = 数据消费层：真实两份数据档的装载读数（继承规则/slot 序/角色）
//     + 合成坏数据档的**该炸必炸**（未知形态/缺键/坏数字/坏 lua）。
//   · testRtgiClosedForm  = 闭式追交：OBB/球的逐式闭式锚（正入/45°/旋转/内含/相切/偏心）+
//     遮挡与并列 + miss 两半边 + 「盒容差 ≪ 球缝隙」两类容差不混。
//   · testRtgiSagitta     = 决定 C 的推导本体：G 的上下界夹逼（弦矢高 ≤ G ≤ 对角半弦矢高）、
//     随网格加密单调下降、界公式 c=1 处恰等于 G、**bound ≤ 2·G_chord/c 逐 c 档**（这条是
//     反半 SphereShift 的 δ=3× 必越界的推导保证——注入的越界性是定理不是赌）。
//   · testRtgiInject      = 反半端到端（合成 4 像素场景）：基线全绿 → 四条注入各恰红一格
//     且 reason 对号 → 恒等注入被识破（注入器停用的形态）；弱格式三臂；bin 读盘往返。
//
// 🔴 变异红线（本文件的每条 chk 都能红；整文件的红线 = 变异任务单）：盒 slab 符号写反 /
// 球的界改固定大数 / 闭式恒命中 / 闭式恒 miss / 注入器停用——四条注入断言 + 正半锚点在这
// 些变异下逐条转红（实跑读数 → git:docs/rtgi批2_场景TLAS.md §1.10 验收段）。
#include "selftest.h"

#include "rtgi_hits.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

namespace Knodax::imgqa {
namespace {

namespace fs = std::filesystem;

RtgiRay downRay(double x, double z, double y0 = 3.0)
{
    return RtgiRay {static_cast<float>(x), static_cast<float>(y0), static_cast<float>(z),
        0.0f, -1.0f, 0.0f};
}

/// 合成场景：slot0 = 地面盒（scale 24 压 y=−12 ⟹ 顶面 y=0），slot1 = 球（r=0.5 坐 y=0.5）。
/// 与 qa/configs/proc_scene 同构的缩小版（两枚实例足够覆盖全部选格谓词）。
struct SynthScene {
    std::vector<RtgiInstance> instances;
    std::vector<RtgiInstanceGeom> geom;
    std::vector<RtgiRay> rays;
    std::vector<uint8_t> hitsBytes;
    double tMax = 200.0;

    SynthScene()
    {
        RtgiInstance ground;
        ground.type = "proc_ground";
        ground.role = "ground";
        ground.slot = 0;
        ground.shape.hx = ground.shape.hy = ground.shape.hz = 0.5;
        ground.py = -12.0;
        ground.scale = 24.0;
        RtgiInstance sphere;
        sphere.type = "proc_sphere";
        sphere.slot = 1;
        sphere.shape.sphere = true;
        sphere.shape.radius = 0.5;
        sphere.shape.stacks = 32;
        sphere.shape.slices = 48;
        sphere.py = 0.5;
        instances = {ground, sphere};
        for (const auto& i : instances) {
            RtgiInstanceGeom g;
            g.inst = &i;  // ⚠ 指向 instances 元素——本结构体内不再增删
            if (i.shape.sphere)
                g.gap = rtgiSphereMaxGap(i.shape.radius, i.shape.stacks, i.shape.slices)
                    * i.scale;
            geom.push_back(g);
        }
        rays = {downRay(5.0, 0.0), downRay(0.0, 0.0),
            RtgiRay {0.0f, 3.0f, 0.0f, 0.0f, 1.0f, 0.0f}, downRay(6.0, 0.0)};
        // 基线 GPU 事实 = 闭式期望（盒 Δ=0；球 Δ=0 ≤ 界）。像素 2 = 合法 miss。
        const float t[4] = {3.0f, 2.0f, -1.0f, 3.0f};
        const uint32_t idx[4] = {0u, 1u, 0xFFFFFFFFu, 0u};
        const uint32_t prim[4] = {5u, 100u, 0xFFFFFFFFu, 11u};
        hitsBytes.resize(4 * 16);
        for (size_t p = 0; p < 4; ++p) {
            float tt = t[p];
            uint32_t kind = t[p] > 0 ? 1u : 0u, i = idx[p], pr = prim[p];
            std::memcpy(hitsBytes.data() + p * 16, &tt, 4);
            std::memcpy(hitsBytes.data() + p * 16 + 4, &kind, 4);
            std::memcpy(hitsBytes.data() + p * 16 + 8, &i, 4);
            std::memcpy(hitsBytes.data() + p * 16 + 12, &pr, 4);
        }
    }
};

/// 对拍全部像素，返回红格列表（(像素, reason)）。
std::vector<std::pair<size_t, std::string>> redPixels(
    const SynthScene& s, const std::vector<uint8_t>& hitsBytes)
{
    const auto hits = rtgiReadHits(hitsBytes);
    std::vector<std::pair<size_t, std::string>> red;
    for (size_t p = 0; p < s.rays.size(); ++p) {
        const RtgiExpected exp = rtgiExpectHit(s.rays[p], s.geom, s.tMax);
        const RtgiPixelVerdict v = rtgiComparePixel(s.rays[p], hits[p], exp);
        if (!v.ok)
            red.emplace_back(p, v.reason);
    }
    return red;
}

void writeText(const fs::path& p, const std::string& text)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
}

}  // namespace

// ── 数据消费层 ────────────────────────────────────────────────────────────────

void testRtgiSceneFacts(Checker& c)
{
    const std::string root = projectRoot();
    const RtgiSceneFacts proc = loadRtgiSceneFacts(root + "/qa/configs/proc_scene");
    c.chk("proc_scene 全量可建模（entities 全 proc、无 glb）", proc.fullyModeled,
        proc.weakReason);
    c.chk("proc_scene 实例数 == 9（1 地面 + 2 墙 + 3 盒 + 3 球）", proc.instances.size() == 9,
        std::to_string(proc.instances.size()));
    c.chk("slot 0 = 地面（role 来自预设数据档，不是表下标拼写）",
        proc.instances[0].role == "ground" && proc.instances[0].slot == 0);
    c.chk("地面继承盒的 halfExtent（数据档规则：geometry 缺省 = 第一枚声明 geometry 的 box）",
        proc.instances[0].shape.hx == 0.5 && proc.instances[0].scale == 24.0);
    c.chk("墙 = 薄板三半轴 4/2.5/0.05（box3 不靠 scale 变形）",
        proc.instances[1].role == "wall" && proc.instances[1].shape.hx == 4.0
            && proc.instances[1].shape.hy == 2.5 && proc.instances[1].shape.hz == 0.05);
    c.chk("墙 B 绕 Y 转 90°（rotation 度，声明序 = slot 序）",
        proc.instances[2].ry == 90.0 && proc.instances[2].slot == 2);
    c.chk("三枚球 = 同预设三实例（r=0.5, 32×48 来自数据档）",
        proc.instances[6].shape.sphere && proc.instances[6].shape.radius == 0.5
            && proc.instances[6].shape.stacks == 32 && proc.instances[6].shape.slices == 48
            && proc.instances[8].slot == 8);
    c.chk("tMax = camera.lua 的 far（探针 push 的远界，不抄常数）", proc.tMax == 200.0,
        std::to_string(proc.tMax));

    const RtgiSceneFacts bistro = loadRtgiSceneFacts(root + "/configs");
    c.chk("出厂 bistro 不可全量（glb 无闭式模型）且原因点名 entity",
        !bistro.fullyModeled && bistro.weakReason.find("model") != std::string::npos,
        bistro.weakReason);

    // 坏数据必炸（合成目录只放 scene.lua/camera.lua；预设档走真实路径不动）。
    const fs::path tmp = fs::temp_directory_path() / "imgqa_rtgi_selftest";
    fs::create_directories(tmp);
    writeText(tmp / "camera.lua", "return { far = 100.0 }\n");
    struct BadCase {
        const char* name;
        std::string scene;
    } cases[] = {
        {"scale 非数字炸（不回落 1.0）",
            "return { entities = { { type = 'proc_box', scale = 'big' } }, far = 1 }"},
        {"scale ≤ 0 炸", "return { entities = { { type = 'proc_box', scale = -1.0 } } }"},
        {"position 非三元炸", "return { entities = { { type = 'proc_box', position = { 1, 2 } } } }"},
        {"坏 lua（截断）炸", "return { entities = { { type = 'proc_box' "},
        {"子集外语法（函数调用）炸", "return { entities = setmetatable({}, {}) }"},
    };
    for (const auto& bc : cases) {
        writeText(tmp / "scene.lua", bc.scene);
        c.chk(bc.name, throwsStd([&] { loadRtgiSceneFacts(tmp.string()); }), bc.name);
    }
    writeText(tmp / "scene.lua", "return { entities = { { type = 'proc_box' } } }\n");
    fs::remove(tmp / "camera.lua");
    c.chk("camera.lua 缺失炸（不回落缺省 far）",
        throwsStd([&] { loadRtgiSceneFacts(tmp.string()); }));
    fs::remove_all(tmp);
}

// ── 闭式追交 ──────────────────────────────────────────────────────────────────

/// 球候选那组锚（从 testRtgiClosedForm 拆出 = 认知复杂度护栏；断言一条没动）。
void closedFormSphereChecks(Checker& c, SynthScene& s)
{
    const RtgiExpected e1 = rtgiExpectHit(s.rays[1], s.geom, s.tMax);
    c.chk("球正入：理想球 t=2 且是确定命中（b=0 ≤ R−G）",
        e1.cands.size() == 2 && e1.cands[0].sphere && std::abs(e1.cands[0].t - 2.0) < 1e-12
            && !e1.cands[0].uncertain,
        std::to_string(e1.cands.size()));
    // ⚠ 所有 cands[i] 取用**先钉 size 再下标**（&& 短路）：变异把候选打没了的时候，
    // 自检要给出「红」而不是越界崩溃（崩溃吞掉整份汇总 = 债-166 的形态，测试代码自己
    // 不许制造它）。
    c.chk("遮挡序：球(2) 在地面(3) 前，期望 = 球",
        e1.cands.size() == 2 && e1.cands[0].slot == 1 && e1.cands[1].slot == 0);
    // 🔴 钉**实现**的界（不是自检自己的模型）：正入射线 c=1 ⟹ bound = G + rtgiFloatTol(t)。
    // 变异「把球的逐像素界改成固定大数」若不同时被反半抓到、也被这条抓到（界离开
    // 几何缝隙量级 = 红；cm 量级的固定数尤其红）。
    const double Gsynth = rtgiSphereMaxGap(0.5, 32, 48);
    const bool e1sphere = e1.cands.size() == 2 && e1.cands[0].sphere;
    c.chk("实现的 bound(c=1) = G + float 容差（界住在几何缝隙量级，不是固定大数）",
        e1sphere && e1.cands[0].bound >= Gsynth
            && e1.cands[0].bound <= Gsynth + rtgiFloatTol(2.0) + 1e-12,
        e1sphere ? std::to_string(e1.cands[0].bound) + " vs G=" + std::to_string(Gsynth)
                 : "候选形态已坏");
    // 球 Δ=0.5·界：比值 ≈ 0.5（比值容差 1e-4：注入的 t 过 float32（ULP(2)=2.4e-7），
    // 除以 bound≈1.7e-3 后相对误差放大到 ~1e-4 量级——这是**输入精度**决定的，不是算子的）。
    const double halfBound = e1sphere ? e1.cands[0].bound * 0.5 : 0.0;
    const RtgiGpuHit sphOk {static_cast<float>(2.0 + halfBound), 1u, 1u, 0u};
    const RtgiPixelVerdict vs = rtgiComparePixel(s.rays[1], sphOk, e1);
    c.chk("球 Δ=0.5·界 ⟹ 绿且比值≈0.5（界逐像素推导，> 1 才是红）",
        e1sphere && vs.ok && std::abs(vs.ratio - 0.5) < 1e-4, std::to_string(vs.ratio));
}

void testRtgiClosedForm(Checker& c)
{
    SynthScene s;
    // 盒：正入地面（顶面 y=0，眼 y=3 ⟹ t=3）。
    const RtgiExpected e0 = rtgiExpectHit(s.rays[0], s.geom, s.tMax);
    c.chk("OBB 正入：地面顶面 t=3（闭式）", e0.cands.size() == 1 && std::abs(e0.cands[0].t - 3.0) < 1e-12,
        e0.cands.empty() ? "无候选" : std::to_string(e0.cands[0].t));
    closedFormSphereChecks(c, s);
    // 相切带：b = R−G/2 的射线 = 缝隙带（网格可漏）——用偏心射线构造近似 b。
    const RtgiRay grazing {0.4995f, 3.0f, 0.0f, 0.0f, -1.0f, 0.0f};
    const RtgiExpected eg = rtgiExpectHit(grazing, s.geom, s.tMax);
    bool sawGap = false;
    for (const auto& cand : eg.cands)
        sawGap = sawGap || (cand.sphere && cand.uncertain);
    c.chk("b ∈ (R−G, R) 的球候选标为缝隙带（hitKind 不硬判）", sawGap);
    // miss 半边：朝上的射线无候选；GPU 打中确定盒却报 miss = 红。
    const RtgiExpected e2 = rtgiExpectHit(s.rays[2], s.geom, s.tMax);
    c.chk("朝上射线无候选（闭式 miss）", e2.cands.empty() && !e2.hasGuaranteed);
    const RtgiGpuHit hitGround {3.0f, 1u, 0u, 0u};
    const RtgiGpuHit missSentinel {-1.0f, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu};
    c.chk("闭式确定命中 + GPU 逐值一致 ⟹ 绿（对拍算子的阳性锚：恒红的比较器过不了这条）",
        rtgiComparePixel(s.rays[0], hitGround, e0).ok);
    c.chk("闭式确定命中 + GPU miss ⟹ reason=miss（miss 判据的这半边）",
        !rtgiComparePixel(s.rays[0], missSentinel, e0).ok
            && std::strcmp(rtgiComparePixel(s.rays[0], missSentinel, e0).reason, "miss") == 0);
    c.chk("闭式 miss + GPU miss ⟹ 绿（miss 判据的那半边）",
        rtgiComparePixel(s.rays[2], missSentinel, e2).ok);
    // 距离容差分家：盒 Δ=1mm ≫ float 容差 ⟹ 红；球 Δ=0.5·界 ⟹ 绿且比值 0.5。
    const RtgiGpuHit boxOff {3.001f, 1u, 0u, 0u};
    const RtgiPixelVerdict vb = rtgiComparePixel(s.rays[0], boxOff, e0);
    c.chk("盒 Δ=1mm 超 float 容差 ⟹ 红（盒不给网格容差，决定 C 末段）",
        !vb.ok && std::strcmp(vb.reason, "distance") == 0);
    // 打中「解析不出交点」的实例 = instance 红（决定 A 的 index 承重）。
    const RtgiGpuHit bogus {3.0f, 1u, 77u, 0u};
    c.chk("GPU instanceIndex 不在候选集 ⟹ reason=instance",
        !rtgiComparePixel(s.rays[0], bogus, e0).ok);
    // 45° 入射盒：entry = 角点（闭式 0.7071…）。拿掉球（本锚只判盒的 slab 语义）。
    SynthScene s2;
    s2.instances.resize(1);
    s2.instances[0].py = 0.0;  // 盒中心在原点
    s2.instances[0].scale = 1.0;
    s2.geom.clear();
    for (const auto& i : s2.instances) {
        RtgiInstanceGeom g;
        g.inst = &i;
        s2.geom.push_back(g);
    }
    const double q = 0.5 * std::numbers::sqrt2;
    const RtgiRay diag {0.0f, 1.0f, 0.0f, static_cast<float>(q), static_cast<float>(-q), 0.0f};
    const RtgiExpected ed = rtgiExpectHit(diag, s2.geom, 200.0);
    // 容差 1e-6：射线方向是 float32（rays.bin 的存储精度），0.5/float(√2/2) 的偏差
    // ~3e-8 来自输入量化，不是 slab 算子的。
    c.chk("OBB 45° 角点入射 t=√2/2（slab 的 entry=max 语义）",
        !ed.cands.empty() && std::abs(ed.cands[0].t - std::numbers::sqrt2 / 2) < 1e-6,
        ed.cands.empty() ? "无候选" : std::to_string(ed.cands[0].t));
    // 两类容差不混：盒容差(t=10) 必须远小于球的几何缝隙（否则「混成一个全局 tol」无人出声）。
    const double gap = rtgiSphereMaxGap(0.5, 32, 48);
    c.chk("rtgiFloatTol(10) < 0.5·G(0.5,32,48)（盒/球两类容差不共享）",
        rtgiFloatTol(10.0) < 0.5 * gap,
        std::to_string(rtgiFloatTol(10.0)) + " vs " + std::to_string(gap));
}

// ── 决定 C 的推导本体 ─────────────────────────────────────────────────────────

void testRtgiSagitta(Checker& c)
{
    const double r = 0.5;
    const double G = rtgiSphereMaxGap(r, 32, 48);
    const double chordLon = r * (1.0 - std::cos(std::numbers::pi / 48.0));   // 经度弦矢高
    c.chk("G ≥ 经度弦矢高（brief 引的 1.071 mm 是下界：三角形沿对角线剖开，最远点在面内）",
        G >= chordLon - 1e-15, std::to_string(G) + " vs " + std::to_string(chordLon));
    const double chordLat = r * (1.0 - std::cos(std::numbers::pi / 64.0));   // 纬度弦矢高
    c.chk("G ≥ 纬度弦矢高（面比边更深）", G >= chordLat - 1e-15, std::to_string(G));
    // 上界：三角形外接圆半角 ≤ 格对角半角 δ（Jung 定理的球面近似，取等号于直角三角形）。
    const double dTheta = std::numbers::pi / 32.0, dPhi = 2.0 * std::numbers::pi / 48.0;
    const double delta = 0.5 * std::sqrt(dTheta * dTheta + dPhi * dPhi);
    c.chk("G ≤ r(1−cos δ_对角)（枚举的面距离没有算穿）", G <= r * (1.0 - std::cos(delta)) + 1e-12,
        std::to_string(G));
    c.chk("G 随网格加密单调下降（推导不是巧合数）",
        rtgiSphereMaxGap(r, 64, 96) < G && rtgiSphereMaxGap(r, 128, 192) < rtgiSphereMaxGap(r, 64, 96));
    c.chk("非法网格参数抛（stacks<2 / slices<3 / r≤0）",
        throwsStd([&] { rtgiSphereMaxGap(0.5, 1, 48); })
            && throwsStd([&] { rtgiSphereMaxGap(0.5, 32, 2); })
            && throwsStd([&] { rtgiSphereMaxGap(0.0, 32, 48); }));
    // 界公式：c=1 处闭合根式恰等于 G（√(R²−2RG+G²)=R−G 的初等结论）。
    // 与实现同式：几何界 + float32 舍入余量（rtgiFloatTol 的 t 取本场景量级 10 m 的上界）。
    const auto bound = [&](double cc) {
        const double rc = r * cc;
        const double d2 = rc * rc - 2.0 * r * G + G * G;
        return (d2 >= 0.0 ? rc - std::sqrt(d2) : 2.0 * rc) + rtgiFloatTol(10.0);
    };
    c.chk("闭合根式(c=1) == G（正入处退化为弦高本身；ftol 单列不加进这条）",
        std::abs((bound(1.0) - rtgiFloatTol(10.0)) - G) < 1e-12, std::to_string(bound(1.0)));
    c.chk("bound 随 c 减小单调放宽（掠射自动发散 = 决定 C 的形态）",
        bound(0.5) > bound(1.0) && bound(0.3) > bound(0.5));
    // 🔴 反半的推导保证：bound ≤ 2·G_chord/c 逐 c 档 ⟹ δ=3× 的注入必越界（rtgi_hits_inject
    // 的独立性链条；比值 G/G_chord 也被上面的夹逼钉在 <2）。
    bool margin = true;
    for (const double cc : {0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0})
        margin = margin && bound(cc) <= 2.0 * chordLon / cc + 1e-15;
    c.chk("bound(c) ≤ 2·G_chord/c 逐 c 档（δ=3× 注入的越界性是定理）", margin);
}

// ── 反半端到端 + 读盘往返 + 弱格式三臂 ───────────────────────────────────────

void testRtgiInject(Checker& c)
{
    SynthScene s;
    c.chk("合成场景基线全绿（反半的『先绿』前提）", redPixels(s, s.hitsBytes).empty());

    struct Case {
        RtgiInjectKind kind;
        const char* reason;
    } cases[] = {
        {RtgiInjectKind::InstanceSwap, "instance"},
        {RtgiInjectKind::DistanceShift, "distance"},
        {RtgiInjectKind::HitToMiss, "miss"},
        {RtgiInjectKind::SphereShift, "distance"},
    };
    for (const auto& k : cases) {
        // 闭式侧被变异打坏时注入器会**抛**（选格前提没了）——这里把抛记成该条红，
        // 不让异常带着整份 selftest 崩溃（崩溃吞汇总 = 债-166）。
        RtgiInjection inj;
        try {
            inj = rtgiInject(k.kind, s.hitsBytes, s.rays, s.geom, s.tMax);
        } catch (const std::exception& e) {
            c.chk("注入必须红且红在注入格（reason 对号）", false,
                  std::string(k.reason) + " 注入器抛：" + e.what());
            continue;
        }
        const bool changed = rtgiInjectionChanged(inj, s.hitsBytes);
        const auto red = redPixels(s, inj.bytes);
        bool one = red.size() == 1 && red[0].second == k.reason;
        c.chk("注入必须红且红在注入格（reason 对号）", changed && one,
            std::string(k.reason) + " px" + std::to_string(inj.pixel) + " 红格数"
                + std::to_string(red.size()));
    }
    // 注入器停用形态（变异 ⑤ 的常驻等价物）：恒等注入必须被「字节改动=否」识破。
    RtgiInjection identity;
    identity.bytes = s.hitsBytes;
    identity.pixel = 0;
    c.chk("恒等注入被 rtgiInjectionChanged 识破（反半真的依赖注入器）",
        !rtgiInjectionChanged(identity, s.hitsBytes));

    // bin 读盘往返（编码→解码逐字段；尺寸守卫）。
    const auto hits = rtgiReadHits(s.hitsBytes);
    c.chk("hits 读盘往返：像素 1 = (t=2, kind=1, idx=1, prim=100)",
        hits.size() == 4 && hits[1].distanceT == 2.0f && hits[1].hitKind == 1u
            && hits[1].instanceIndex == 1u && hits[1].primitiveIndex == 100u);
    const auto raysBack = rtgiReadRays(std::vector<uint8_t>(
        reinterpret_cast<const uint8_t*>(s.rays.data()),
        reinterpret_cast<const uint8_t*>(s.rays.data()) + s.rays.size() * 24));
    c.chk("rays 读盘往返逐字段相同 + 尺寸守卫抛",
        raysBack.size() == 4 && raysBack[0].oy == 3.0f && raysBack[2].dy == 1.0f
            && throwsStd([&] { rtgiReadRays(std::vector<uint8_t>(23)); })
            && throwsStd([&] { rtgiReadHits(std::vector<uint8_t>(17)); }));

    // 弱格式三臂：全中 / 全空合法但非平凡性各红一边 / 哨兵坏、越界各点名。
    std::vector<RtgiGpuHit> allHit(4, RtgiGpuHit {1.0f, 1u, 0u, 0u});
    RtgiWeakCounts w1 = rtgiWeakFormatCheck(allHit, 1, 200.0);
    c.chk("弱格式：全中 = 格式绿（非平凡性红在 miss=0 那半边，由调用侧判）",
        w1.badKind == 0 && w1.badRange == 0 && w1.badSentinel == 0 && w1.outOfRange == 0
            && w1.hits == 4 && w1.miss == 0);
    std::vector<RtgiGpuHit> allMiss(4, RtgiGpuHit {-1.0f, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu});
    RtgiWeakCounts w2 = rtgiWeakFormatCheck(allMiss, 1, 200.0);
    c.chk("弱格式：全空 = 格式绿、miss 计数 4（hits=0 的红由非平凡性线出）",
        w2.miss == 4 && w2.hits == 0);
    std::vector<RtgiGpuHit> bad = {
        RtgiGpuHit {-2.0f, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu},  // 哨兵坏
        RtgiGpuHit {300.0f, 1u, 0u, 0u},                    // 超 tMax
        RtgiGpuHit {1.0f, 1u, 9u, 0u},                      // idx 越界
        RtgiGpuHit {1.0f, 7u, 0u, 0u},                      // kind 非法
    };
    RtgiWeakCounts w3 = rtgiWeakFormatCheck(bad, 1, 200.0);
    c.chk("弱格式：哨兵坏/超远界/idx越界/kind非法 各计 1（四臂分别点名）",
        w3.badSentinel == 1 && w3.badRange == 1 && w3.outOfRange == 1 && w3.badKind == 1);
}

}  // namespace Knodax::imgqa
