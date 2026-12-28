// rtgi_closed_form.cpp —— `rtgi-hits` 的**闭式追交层**（独立第二实现；纯函数，selftest 直接打）。
//
// 输入 = 引擎 dump 的射线（决定 A：不自己算相机——两条独立实现各错一半再对拍抵消，比没
// 判据更糟）+ 数据档场景事实；输出 = 每条射线的期望命中 + **逐像素**容差。
// 失效形态 = 「算错」：OBB 求交符号、球二次式取根、弦高推导、容差公式，每一条都在
// selftest_rtgi.cpp 有闭式锚点。
//
// ## 决定 C 的完整推导（球的容差为什么长这样、为什么全程没有手调的数）
//
// GPU 打的是 makeUVSphere 的**内接网格球**，闭式解析的是**理想球**。网格顶点在球面上、
// 三角形是平的 ⟹ 网格面处处落在球内，且
//
//   · 每个三角形到球心的平面距离 d_face ≥ r − G，其中 **G = max_face (r − d_face)**，
//     由生成器参数化（θ = π·i/stacks，φ = 2π·j/slices，中腰 quad 沿 v0→v2 对角线剖开）
//     **逐三角形枚举精确算出**（rtgiSphereMaxGap）。这不是近似：|P| ≥ d_face 对面上点恒成立。
//   · 于是 网格 ⊇ 内接球 ball(R−G)，网格 ⊆ 理想球 sphere(R)。
//   · 射线（b = 球心到射线的距离）：
//       b ≤ R−G ⟹ 射线必穿过内接球 ⟹ 必在穿入内接球**之前**打中网格 ⟹ 命中确定，且
//         Δt = t_mesh − t_sphere ≤ Rc − √(R²c² − 2RG + G²)（c = |dot(dir, N)|，N = 闭式
//         命中法向）。这就是 brief 的 `sagitta/|dot|` 的**闭合形式**：对 g≪Rc 展开到一阶
//         恰是 G/c（本机 r=0.5/32/48：G ≈ 1.67 mm，brief 引的经度弦矢高 1.071 mm 是它的
//         下界——三角形沿对角线剖开，最远点在面内不在边中点，所以枚举面比取弦严格）。
//       b ∈ (R−G, R) ⟹ 网格可能从缝里漏过射线 ⟹ **hitKind 不做硬断言**（缝隙带），但打中
//         时距离仍被弦长 2Rc 卡住。
//       b > R ⟹ 必不中（网格 ⊆ 球）。
//   · 掠射（c→0）界自动放宽，正对处收紧到 G 量级——界逐像素算，不取全局最大。
//
// ⚠ 盒/墙/地面**不给这种容差**（rtgiFloatTol 只管它们）：那里没有「网格 vs 解析」的缝隙，
// 偏差只吃 float32 舍入。两类容差混成一个全局 tol = 把盒的那一半也放宽了（§1.10.2 决定 C
// 点名的做坏方式；变异「球的界改固定大数」由反半的 SphereShift 抓，见 rtgi_hits_inject.cpp）。

#include "rtgi_hits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

struct V3 {
    double x = 0.0, y = 0.0, z = 0.0;
};
[[nodiscard]] V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
[[nodiscard]] V3 cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
[[nodiscard]] double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] double norm2(V3 a) { return dot(a, a); }
[[nodiscard]] V3 normalize(V3 a, const char* what)
{
    const double n = std::sqrt(norm2(a));
    if (n <= 0.0)
        throw std::runtime_error(std::string("rtgi-closed-form: ") + what + " 零长度归一化");
    return {a.x / n, a.y / n, a.z / n};
}

/// 探针 shader 的 t 地板（kdx/shaders/rtgi_probe.comp.slang 的 kProbeTMin = 1mm 防自交）。
/// 闭式侧必须吃**同一条**地板，否则「t < 1mm 的交点」两侧语义不同；它是文件布局同级的
/// 契约常数（出处点名），不是场景数值。
constexpr double kProbeTMin = 0.001;

/// 与引擎 `rootTransformOf` 逐字同构的位姿契约：M = T(position) · Rx · Ry · Rz · S
/// （度、X→Y→Z、均匀缩放；契约原文 = kdx/scene_config.cppm 的头注释）。世界→局部：
/// local = S⁻¹ · Rz(−rz) · Ry(−ry) · Rx(−rx) · (world − p)，先 Rx⁻¹ 后 Ry⁻¹ 后 Rz⁻¹。
struct Pose {
    V3 p;
    double rx = 0.0, ry = 0.0, rz = 0.0, s = 1.0;

    /// 世界点/方向 → 局部（方向**不归一化**：|d'| = 1/s 让局部参数 t 与世界 t 逐字相等，
    /// 交点距离不需要换元）。
    void toLocal(V3& o, V3& d) const
    {
        auto rotInv = [](V3 v, double ax, double ay, double az) {
            // R⁻¹ = Rz(−az)·Ry(−ay)·Rx(−ax)：先 Rx(−ax)，再 Ry，再 Rz。
            auto rot = [](V3 q, double a, int axis) {
                const double c = std::cos(a), s = std::sin(a);
                const double x = q.x, y = q.y, z = q.z;
                if (axis == 0)
                    return V3 {q.x, c * y - s * z, s * y + c * z};
                if (axis == 1)
                    return V3 {c * x + s * z, q.y, -s * x + c * z};
                return V3 {c * x - s * y, s * x + c * y, q.z};
            };
            v = rot(v, -ax, 0);
            v = rot(v, -ay, 1);
            v = rot(v, -az, 2);
            return v;
        };
        o = rotInv(o - p, rx, ry, rz);
        d = rotInv(d, rx, ry, rz);
        o.x /= s; o.y /= s; o.z /= s;
        d.x /= s; d.y /= s; d.z /= s;
    }
};

/// 盒（局部系三半轴）∩ 射线（局部参数 = 世界参数）。slab 法；返回进入距离（原点在盒内
/// 时 = 穿出距离，与 GPU「两侧面都可命中」的 NONE 剔除档同语义）。
bool intersectBox(const Pose& pose, V3 half, V3 ow, V3 dw, double tMax, double& out)
{
    V3 o = ow, d = dw;
    pose.toLocal(o, d);
    double entry = -std::numeric_limits<double>::infinity();
    double exit = std::numeric_limits<double>::infinity();
    const double ho[3] = {o.x, o.y, o.z};
    const double di[3] = {d.x, d.y, d.z};
    const double hi[3] = {half.x, half.y, half.z};
    for (int a = 0; a < 3; ++a) {
        if (std::abs(di[a]) < 1e-30) {
            if (std::abs(ho[a]) > hi[a])
                return false;  // 平行且不在板内
            continue;
        }
        double ta = (-hi[a] - ho[a]) / di[a];
        double tb = (hi[a] - ho[a]) / di[a];
        if (ta > tb)
            std::swap(ta, tb);
        entry = std::max(entry, ta);
        exit = std::min(exit, tb);
        if (entry > exit)
            return false;
    }
    if (exit <= kProbeTMin)
        return false;  // 整块盒在射线地板之前（含反向）
    out = entry > kProbeTMin ? entry : exit;
    return out <= tMax;
}

/// 理想球（局部系原点，半径 r）∩ 射线；返回进入距离 + 世界几何量（R、c、b）。
bool intersectSphere(const Pose& pose, double r, V3 ow, V3 dw, double tMax, double& out,
    double& cAbs, double& bPerp)
{
    V3 o = ow, d = dw;
    pose.toLocal(o, d);
    const double a = norm2(d);
    const double b = dot(o, d);
    const double c = norm2(o) - r * r;
    const double disc = b * b - a * c;
    if (disc < 0.0)
        return false;
    const double sq = std::sqrt(disc);
    double t = -b - sq;
    if (t <= kProbeTMin)
        t = -b + sq;  // 原点在球内：GPU 的 NONE 剔除档打背面 = 穿出距离
    if (t <= kProbeTMin || t > tMax)
        return false;
    // 世界量：d 是 rays.bin 的 float 方向（近单位）；归一化只用于 c/b 这两个无量纲量。
    const V3 dh = normalize(dw, "ray dir");
    const V3 q = {ow.x + t * dh.x, ow.y + t * dh.y, ow.z + t * dh.z};  // 理想球命中点
    const V3 n = normalize(q - pose.p, "sphere normal");               // 闭式自己的命中法向
    cAbs = std::abs(dot(dh, n));
    bPerp = std::sqrt(std::max(0.0, norm2(cross(dh, pose.p - ow))));
    out = t;
    return true;
}

/// 候选的「最晚可能命中」上界（遮挡推断用；见 rtgiComparePixel 注释）。
/// 🔴 缝隙带球 = +∞：它的定义就是「网格可能整个漏过射线」，拿它当遮挡物会把
/// 「GPU 从缝里穿过去打中后面的东西」判成红（实跑 9 格假红全是这个形态）。它只在
/// 「GPU 真的打了它」时提供距离窗口（[t, t+shell]），不参与遮挡推断。
double candidateHi(const RtgiCand& cand)
{
    if (!cand.sphere)
        return cand.t;
    if (cand.uncertain)
        return std::numeric_limits<double>::infinity();
    return cand.t + cand.bound;
}

uint8_t classOf(const RtgiInstance& inst, bool sphere, bool uncertain)
{
    if (sphere)
        return uncertain ? kClassSphereGap : kClassSphere;
    if (inst.role == "ground")
        return kClassGround;
    if (inst.role == "wall")
        return kClassWall;
    return kClassBox;
}

}  // namespace

double rtgiFloatTol(double t)
{
    // 容差 = **2⁻¹⁶ × max(1 m, t)**，形态是推导不是调出来的：
    //  · GPU 侧全链 float32（24 位尾数，ULP 相对 2⁻²³）：实例矩阵（float32 mat4，元素
    //    |m| ≤ 24）、求交（slab/二次式 ~10–20 次浮点运算，累积 ≤ 2⁻²⁰ 相对）、
    //  · 射线原点/方向是两侧**共用**的同一份 float32（决定 A），不引入输入差；
    //  · 1 m 地板盖住小 t 处的绝对项（float32 在 t~1 的 ULP 2⁻²³ 与矩阵平移的舍入 ~1e-6）。
    // 2⁻²⁰ 之上再留 16 倍余量 = 2⁻¹⁶ ≈ 1.5e-5（t=10 m 处 0.15 mm）。它同时**必须**远小于
    // 球的几何缝隙（本机 G ≈ 1.67 mm，差两个数量级）——两类容差不混、盒的那一半不被放宽，
    // 由 selftest 的「rtgiFloatTol(10) < 0.5·G(0.5,32,48)」断言钉住。
    return (1.0 / 65536.0) * std::max(1.0, t);
}

double rtgiSphereMaxGap(double radius, uint32_t stacks, uint32_t slices)
{
    // 逐三角形枚举生成器（参数化出处 = kdx/procedural_geometry_impl.cppm 的 makeUVSphere：
    // θ = π·i/stacks，φ = 2π·(j mod slices)/slices，北极带三角形 / 中腰 quad 沿 v0→v2 剖 /
    // 南极带三角形）。G = max(r − 平面距离)。这是**精确的最大径向缝隙**，不是上界近似——
    // 上界近似（拿弦矢高当 G）会在掠对角线面时把界立小了（红假案），下界更不行。
    if (radius <= 0.0 || stacks < 2u || slices < 3u)
        throw std::runtime_error("rtgi-closed-form: rtgiSphereMaxGap 非法网格参数");
    const double pi = std::numbers::pi;
    auto vert = [&](double theta, double phi) {
        const double st = std::sin(theta);
        return V3 {radius * st * std::cos(phi), radius * st * std::sin(phi),
            radius * std::cos(theta)};
    };
    const auto ring = [&](uint32_t i, uint32_t j) {
        return vert(pi * i / stacks, 2.0 * pi * (j % slices) / slices);
    };
    double gapMax = 0.0;
    auto face = [&](V3 a, V3 b, V3 c) {
        const V3 n = cross(b - a, c - a);
        const double len = std::sqrt(norm2(n));
        if (len <= 0.0)
            return;  // 退化面（合法网格里不存在；守卫防 NaN 静默进 max）
        const double d = std::abs(dot(n, a)) / len;  // 球心（=原点）到面平面的距离
        gapMax = std::max(gapMax, radius - d);
    };
    const V3 poleN = vert(0.0, 0.0);
    const V3 poleS = vert(pi, 0.0);
    for (uint32_t j = 0; j < slices; ++j) {
        face(poleN, ring(1, j), ring(1, j + 1));
        face(ring(stacks - 1, j), poleS, ring(stacks - 1, j + 1));
    }
    for (uint32_t i = 2; i < stacks; ++i)
        for (uint32_t j = 0; j < slices; ++j) {
            const V3 v0 = ring(i - 1, j), v1 = ring(i, j), v2 = ring(i, j + 1),
                     v3 = ring(i - 1, j + 1);
            face(v0, v1, v2);
            face(v0, v2, v3);
        }
    return gapMax;
}

/// 一枚球实例的候选（理想球交点 + 逐像素界；界推导见文件头决定 C 段）。无交点 = false。
bool sphereCandidate(const RtgiInstanceGeom& g, V3 o, V3 d, double tMax, RtgiCand& cand)
{
    const Pose pose {V3 {g.inst->px, g.inst->py, g.inst->pz}, g.inst->rx * std::numbers::pi
        / 180.0, g.inst->ry * std::numbers::pi / 180.0, g.inst->rz * std::numbers::pi / 180.0,
        g.inst->scale};
    double t = 0.0, cAbs = 0.0, bPerp = 0.0;
    if (!intersectSphere(pose, g.inst->shape.radius, o, d, tMax, t, cAbs, bPerp))
        return false;
    const double R = g.inst->shape.radius * g.inst->scale;
    const double G = g.gap;
    cand.sphere = true;
    cand.t = t;
    // D2 < 0 ⟺ 射线穿不进内接球 ⟹ 缝隙带。
    const double rc = R * cAbs;
    const double d2 = rc * rc - 2.0 * R * G + G * G;
    cand.shell = 2.0 * rc;  // 打中时 Δ 的硬上界 = 球内弦长
    cand.uncertain = bPerp > R - G;
    // 几何界（闭合根式）**之上叠盒同款 float32 舍入容差**：GPU 的 Δ 读数本身带 float32
    // 噪声，几何界是确界（正对最深处比值→1），不给这一项噪声余量 = 把「界是确界」误读成
    // 「实测永远明显小于界」（实跑最大比值 0.9999）。它不是手调数：与盒共用同一个
    // rtgiFloatTol 模型，且比几何界小一个数量级。
    cand.bound = (d2 >= 0.0 ? rc - std::sqrt(d2) : cand.shell) + rtgiFloatTol(t);
    // 远界边缘：t + 界 越过 tMax 时「网格必中」不成立（GPU 的远界先关门）。
    if (t + cand.bound > tMax)
        cand.uncertain = true;
    return true;
}

/// 一枚盒实例的候选。无交点 = false。
bool boxCandidate(const RtgiInstanceGeom& g, V3 o, V3 d, double tMax, RtgiCand& cand)
{
    const Pose pose {V3 {g.inst->px, g.inst->py, g.inst->pz}, g.inst->rx * std::numbers::pi
        / 180.0, g.inst->ry * std::numbers::pi / 180.0, g.inst->rz * std::numbers::pi / 180.0,
        g.inst->scale};
    double t = 0.0;
    const V3 half {g.inst->shape.hx, g.inst->shape.hy, g.inst->shape.hz};
    if (!intersectBox(pose, half, o, d, tMax, t))
        return false;
    cand.t = t;
    cand.bound = rtgiFloatTol(t);  // 盒：只吃 float32 舍入（决定 C 末段）
    return true;
}

RtgiExpected rtgiExpectHit(const RtgiRay& ray, const std::vector<RtgiInstanceGeom>& geom,
    double tMax)
{
    RtgiExpected exp;
    const V3 o {ray.ox, ray.oy, ray.oz};
    const V3 d {ray.dx, ray.dy, ray.dz};
    for (const auto& g : geom) {
        RtgiCand cand;
        cand.slot = g.inst->slot;
        const bool hit = g.inst->shape.sphere ? sphereCandidate(g, o, d, tMax, cand)
                                              : boxCandidate(g, o, d, tMax, cand);
        if (!hit)
            continue;
        cand.hitClass = classOf(*g.inst, cand.sphere, cand.uncertain);
        if (!cand.uncertain)
            exp.hasGuaranteed = true;
        exp.cands.push_back(cand);
    }
    std::stable_sort(exp.cands.begin(), exp.cands.end(),
        [](const RtgiCand& a, const RtgiCand& b) { return a.t < b.t; });
    return exp;
}

/// 一条命中记录的格式计数（kind==1 分支）。
void countHitRecord(const RtgiGpuHit& h, uint64_t instanceCount, double tMax, RtgiWeakCounts& w)
{
    ++w.hits;
    if (!(h.distanceT > 0.0f) || h.distanceT > tMax + rtgiFloatTol(h.distanceT))
        ++w.badRange;
    if (h.instanceIndex >= instanceCount)
        ++w.outOfRange;
}

/// 一条 miss 记录的格式计数（哨兵四元组 = 探针 shader 写侧常数，kdx/shaders/
/// rtgi_probe.comp.slang：distanceT=−1 / hitKind=0 / instanceIndex=primitiveIndex=0xFFFFFFFF）。
void countMissRecord(const RtgiGpuHit& h, RtgiWeakCounts& w)
{
    ++w.miss;
    if (h.distanceT != -1.0f || h.instanceIndex != 0xFFFFFFFFu
        || h.primitiveIndex != 0xFFFFFFFFu)
        ++w.badSentinel;
}

RtgiWeakCounts rtgiWeakFormatCheck(const std::vector<RtgiGpuHit>& hits,
    uint64_t instanceCount, double tMax)
{
    RtgiWeakCounts w;
    for (const auto& h : hits) {
        if (h.hitKind > 1u) {
            ++w.badKind;
            continue;
        }
        if (h.hitKind == 1u)
            countHitRecord(h, instanceCount, tMax, w);
        else
            countMissRecord(h, w);
    }
    return w;
}

/// GPU miss 那一半：闭式有「网格必中」候选（盒，或穿过内接球 ball(R−G) 的确定球）⟹ 不许
/// miss；只有缝隙带候选或无候选 ⟹ miss 合法。
void compareMiss(const RtgiExpected& exp, RtgiPixelVerdict& v)
{
    v.shapeClass = exp.cands.empty() ? kClassMiss
                   : exp.hasGuaranteed ? exp.cands.front().hitClass
                                       : kClassSphereGap;
    if (exp.hasGuaranteed) {
        v.ok = false;
        v.reason = "miss";
    }
}

/// GPU 命中那一半：距离窗口 + 遮挡推断 + 并列信息位。
void compareHit(const RtgiGpuHit& gpu, const RtgiExpected& exp, const RtgiCand& own,
    RtgiPixelVerdict& v)
{
    const double ftol = rtgiFloatTol(gpu.distanceT);
    v.shapeClass = own.hitClass;
    if (own.sphere) {
        v.deviation = gpu.distanceT - own.t;
        v.ratio = own.bound > 0.0 ? v.deviation / own.bound : 0.0;
    } else {
        v.deviation = std::abs(gpu.distanceT - own.t);
        v.ratio = v.deviation / own.bound;  // 盒：偏差 / float 容差（> 1 = 超舍入模型）
    }
    if (gpu.distanceT < own.t - ftol || gpu.distanceT > candidateHi(own) + ftol) {
        v.ok = false;
        v.reason = "distance";
        return;
    }
    // 遮挡推断：任何候选的「最晚可能命中」严格早于 GPU 报的距离 ⟹ GPU 该打中那个候选
    //（缝隙带候选的 candidateHi = +∞，天然不参与，见 candidateHi 注释）。
    for (const auto& c : exp.cands) {
        if (&c == &own)
            continue;
        if (candidateHi(c) + ftol < gpu.distanceT) {
            v.ok = false;
            v.reason = "instance";  // 更近的东西被越过 = 打中的对象不对
            return;
        }
    }
    // 并列（共面/相切处两表面在容差内重合）：能走到这里 = 被遮挡推断筛过仍成立 =
    // 与 best 的窗口重叠 ⟹ 记 tie 信息位（读数里数得出有多少格是「两个面都算对」）。
    v.tie = &own != &exp.cands.front();
    v.uncertain = own.uncertain;
}

RtgiPixelVerdict rtgiComparePixel(const RtgiRay& /*ray*/, const RtgiGpuHit& gpu,
    const RtgiExpected& exp)
{
    RtgiPixelVerdict v;
    v.gotSlot = gpu.instanceIndex;
    v.gotT = gpu.distanceT;
    if (!exp.cands.empty()) {
        v.wantSlot = exp.cands.front().slot;
        v.wantT = exp.cands.front().t;
    }
    if (gpu.hitKind != 1u) {
        compareMiss(exp, v);
        return v;
    }
    // GPU 命中：先找它报的那一枚候选。
    const RtgiCand* own = nullptr;
    for (const auto& c : exp.cands)
        if (c.slot == gpu.instanceIndex)
            own = &c;
    if (own == nullptr) {
        // 打中了「这条射线解析不出交点」的实例：要么 index 排布错（决定 A 的稠密性），
        // 要么打穿了理想球都不覆盖的地方（网格 ⊆ 球 ⟹ 不可能），要么几何外有东西。
        v.ok = false;
        v.reason = "instance";
        v.shapeClass = exp.cands.empty() ? kClassMiss : exp.cands.front().hitClass;
        return v;
    }
    compareHit(gpu, exp, *own, v);
    return v;
}

}  // namespace Knodax::imgqa
