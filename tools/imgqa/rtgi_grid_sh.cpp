// rtgi_grid_sh.cpp —— `rtgi-grid` 的 **SH 与闭式几何层**（独立第二实现；纯函数，selftest 直接打）。
//
// 失效形态 = 「算错」：基函数换序 / 矩公式符号 / 裁剪半平面方向 / 深度序判据，每一条都在
// selftest_rtgi_grid.cpp 有闭式锚（半球/球冠/八分球/已知立体角/遮挡容斥的合成场景）。
//
// ## l=0/l=1 精确闭式的推导（决定 D 的"精确"两字住在这里）
//
// 系数 c_l(p) = ∫_Ω L(ω)·Y_l(ω) dω（radiance 投影，基 = 工具侧 double 版，从 π 闭式推导）。
// L 分片常值（决定 C：每枚预设一个 baseColor），⟹ 每个系数 = Σ_实例 ρ·∫_{可见区域} Y_l dω。
//
//  · **l=0**：Y_0 是常数 ⟹ 积分 = Y_0 × 立体角。
//  · **l=1**：Y ∈ {y, z, x} 是 ω 的**线性函数** ⟹ 积分 = k1 × (∫ω dω) 的对应分量。
//
// 🔴 两个矩都**只依赖区域的边界**（这是"精确"的机制，不是运气）：对球面多边形（边为大圆弧）
//  · ∫_R dω = Σ_顶点 角盈（球面过剩 = 球面角和 − (n−2)π），实现取 van Oosterom–Strackee 扇形
//    三角 atan2 式 Ω△(a,b,c) = 2·atan2(a·(b×c), 1 + a·b + b·c + c·a)（带符号，CCW 为正）。
//  · ∫_R ω dω = ½ Σ_边 θ_e·n̂_e（n̂_e = normalize(v_e × v_{e+1})，θ_e = 边的圆心角）。
//    推导：球面散度定理 + 切向场 F = −½(c − (c·ω)ω) 满足 ∇_s·F = c·ω，而大圆弧的外余法向
//    恒为 ±n̂_e（弧上 ω·n̂_e = 0 ⟹ 共法向），边界积分化成 Σ θ_e(c·n̂_e)/2。自检锚：
//    半球 → π·ŷ（∫ω_y dω = π）；八分球 → (π/4)(1,1,1)；球冠（多边形逼近）→ π·sin²α·ŝ。
//
// 物体间遮挡：可见区域 = 本体剪影 − Σ_{更近者}（容斥），交集 = 球面凸多边形逐边裁剪
// （Sutherland–Hodgman 对大圆半平面，交点 = 弦与平面求交再归一）。"更近"用**分离平面**判据
// （见 frontOf 注释）——它是"重叠区内深度序恒定"的充分条件；判不出来（相交体/掠射并列）
// 的探针整格标 ambiguous 跳过精确判据并计数（不猜；非空性由编排层守卫）。
//
// 球网格 vs 理想球：精确侧吃**网格顶点**的剪影（GPU 追的就是网格，两侧同一几何模型）；
// 重放侧（rtgi_grid_replay.cpp）吃理想球 + 缝隙带豁免（刀 4b-1 的既有件），两者之差由
// 缝隙带偏置项进容差（推导在 replay 文件头）。

#include "rtgi_grid.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

struct V3 {
    double x = 0.0, y = 0.0, z = 0.0;
};
[[nodiscard]] V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
[[nodiscard]] V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
[[nodiscard]] V3 operator*(double s, V3 a) { return {s * a.x, s * a.y, s * a.z}; }
[[nodiscard]] V3 cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
[[nodiscard]] double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] double norm(V3 a) { return std::sqrt(dot(a, a)); }
[[nodiscard]] V3 normalize(V3 a, const char* what)
{
    const double n = norm(a);
    if (n <= 0.0)
        throw std::runtime_error(std::string("rtgi-grid: ") + what + " 零长度归一化");
    return {(1.0 / n) * a.x, (1.0 / n) * a.y, (1.0 / n) * a.z};
}
[[nodiscard]] V3 toV3(const std::array<double, 3>& a) { return {a[0], a[1], a[2]}; }
[[nodiscard]] std::array<double, 3> toA(V3 v) { return {v.x, v.y, v.z}; }
[[nodiscard]] std::vector<std::array<double, 3>> toA3(const std::vector<V3>& v)
{
    std::vector<std::array<double, 3>> out;
    out.reserve(v.size());
    for (const auto& p : v)
        out.push_back(toA(p));
    return out;
}
[[nodiscard]] std::vector<V3> toV3s(const std::vector<std::array<double, 3>>& v)
{
    std::vector<V3> out;
    out.reserve(v.size());
    for (const auto& p : v)
        out.push_back(toV3(p));
    return out;
}

// SH 基的推导常数（🔴 从 π 闭式推导，不抄 shader 字面量——工具是独立第二实现；与引擎侧
// sh9.slang / scene.slang::irradianceSH 的"同一约定"由 tests/test_rtgi_bake.cppm 的源树
// 字面量对账 + 本工具重放/精确判据的红绿共同钉住）。
constexpr double kPi = std::numbers::pi_v<double>;
double shK0() { return 0.5 * std::sqrt(1.0 / kPi); }        // 0.28209479…
double shK1() { return std::sqrt(3.0 / (4.0 * kPi)); }      // 0.48860251…
double shK2a() { return std::sqrt(15.0 / (4.0 * kPi)); }    // 1.09254843…
double shK2b() { return 0.25 * std::sqrt(5.0 / kPi); }      // 0.31539157…
double shK2c() { return 0.25 * std::sqrt(15.0 / kPi); }     // 0.54627422…

/// 绕单轴旋转（度）。与 rtgi_closed_form 的同一约定（X→Y→Z，均匀缩放），两侧同一位姿契约。
V3 rotAxis(V3 q, double aDeg, int axis)
{
    const double a = aDeg * kPi / 180.0;
    const double c = std::cos(a), s = std::sin(a);
    if (axis == 0)
        return V3 {q.x, c * q.y - s * q.z, s * q.y + c * q.z};
    if (axis == 1)
        return V3 {c * q.x + s * q.z, q.y, -s * q.x + c * q.z};
    return V3 {c * q.x - s * q.y, s * q.x + c * q.y, q.z};
}

/// 位姿正变换（与 rtgi_closed_form 的 toLocal 互逆）：world = s·Rx(rx)·Ry(ry)·Rz(rz)·local + p。
V3 poseApply(const RtgiInstance& inst, V3 local)
{
    V3 v = rotAxis(local, inst.rz, 2);
    v = rotAxis(v, inst.ry, 1);
    v = rotAxis(v, inst.rx, 0);
    v = inst.scale * v;
    return v + V3 {inst.px, inst.py, inst.pz};
}

/// 位姿逆变换（先除缩放、再按 Rx→Ry→Rz 的**反序**转回去）。
V3 poseInverse(const RtgiInstance& inst, V3 world)
{
    V3 q = world - V3 {inst.px, inst.py, inst.pz};
    q = {(q.x) / inst.scale, (q.y) / inst.scale, (q.z) / inst.scale};
    q = rotAxis(q, -inst.rx, 0);
    q = rotAxis(q, -inst.ry, 1);
    return rotAxis(q, -inst.rz, 2);
}

/// 盒（OBB）上离 `world` 最近的点：局部系 clamp 到盒内再变换回来。均匀缩放 ⟹ 局部 clamp
/// 的像就是世界系的最近点（相似变换保角，盒的局部轴正交）。
V3 boxClosestWorld(const RtgiInstance& inst, V3 world)
{
    const V3 q = poseInverse(inst, world);
    const V3 h {inst.shape.hx, inst.shape.hy, inst.shape.hz};
    const V3 clamped {std::clamp(q.x, -h.x, h.x), std::clamp(q.y, -h.y, h.y),
        std::clamp(q.z, -h.z, h.z)};
    return poseApply(inst, clamped);
}

/// 盒的 8 角（局部 ±h）；球 = makeUVSphere 参数化逐顶点（出处 = rtgiSphereMaxGap 同一条：
/// θ = π·i/stacks，φ = 2π·(j mod slices)/slices，(r·sinθ·cosφ, r·sinθ·sinφ, r·cosθ)）。
/// 两者都是**凸**体（盒显然；内接 UV 球网格是凸多面体）⟹ 剪影 = 投影顶点的凸包。
std::vector<V3> localVertices(const RtgiShape& s)
{
    std::vector<V3> out;
    if (!s.sphere) {
        for (int i = 0; i < 8; ++i)
            out.push_back(V3 {((i & 1) ? 1.0 : -1.0) * s.hx, ((i & 2) ? 1.0 : -1.0) * s.hy,
                ((i & 4) ? 1.0 : -1.0) * s.hz});
        return out;
    }
    for (uint32_t i = 0; i <= s.stacks; ++i) {
        const double theta = kPi * i / s.stacks;
        const double st = std::sin(theta), ct = std::cos(theta);
        for (uint32_t j = 0; j < s.slices; ++j) {
            const double phi = 2.0 * kPi * (j % s.slices) / s.slices;
            out.push_back(V3 {s.radius * st * std::cos(phi), s.radius * st * std::sin(phi),
                s.radius * ct});
        }
    }
    return out;
}

/// 2D 单调链凸包（CCW）；投影到切平面后在 (e1,e2) 坐标上做。
std::vector<std::pair<double, double>> convexHull2d(std::vector<std::pair<double, double>> pts)
{
    std::sort(pts.begin(), pts.end());
    pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
    if (pts.size() < 3)
        return pts;
    const size_t n = pts.size();
    std::vector<std::pair<double, double>> h(2 * n);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        while (k >= 2 && (h[k - 1].first - h[k - 2].first) * (pts[i].second - h[k - 2].second)
                   - (h[k - 1].second - h[k - 2].second) * (pts[i].first - h[k - 2].first)
               <= 0.0)
            --k;
        h[k++] = pts[i];
    }
    const size_t lower = k + 1;
    for (size_t i = n - 1; i-- > 0;) {
        while (k >= lower
               && (h[k - 1].first - h[k - 2].first) * (pts[i].second - h[k - 2].second)
                      - (h[k - 1].second - h[k - 2].second) * (pts[i].first - h[k - 2].first)
                  <= 0.0)
            --k;
        h[k++] = pts[i];
    }
    h.resize(k - 1);
    return h;
}

/// 视向 s = 指向**凸体上离探针最近点**的单位方向。为什么必须是它（不是包围盒中心向）：
/// 凸体 ⟹ 全体顶点与 s 的夹角 **严格 < 90°**（证明：最近点 q 处切平面把体与探针分开，
/// dot(x−q, q−p) ≥ 0 ⟹ dot(x−p, q−p) ≥ |q−p|² > 0）。这条性质正是下面 gnomonic 投影
/// 不炸、且 2D 凸包 = 球面凸包的**前提**，中心向没有它（24m 地面包围盒中心在 y=−6，
/// 探针在 y=3.5 时其"张角"算出来 > 90° 而真实剪影只有 81°——中心向会假红）。
V3 viewAxis(const RtgiInstance& inst, V3 probe)
{
    if (inst.shape.sphere)
        return normalize(V3 {inst.px, inst.py, inst.pz} - probe, "视向（球心）");
    const V3 q = boxClosestWorld(inst, probe);  // 盒：OBB 上的最近点（clamp 到盒内）
    if (norm(q - probe) <= 1e-9)
        throw std::runtime_error("rtgi-grid: 探针落在实例盒体内（剪影公式前提被破坏）");
    return normalize(q - probe, "视向（盒最近点）");
}

/// 一枚实例的球面剪影多边形（单位顶点、CCW 从球外看；(e1,e2,s) 右手系下 CCW ⟺ 叉积朝 s）。
///
/// 🔴 投影取 **gnomonic**（除以 dot(q,s)），不是正交投影：只有 gnomonic 把大圆弧映成直线，
/// 于是"2D 凸包的边 = 球面凸包的边"。正交投影在张角 80° 量级就会让凸包顶点集与球面凸包
/// 不同（本场景地面从探针看正好张 81°，不是可忽略的高阶项）。前提 dot(q,s) > 0 由 viewAxis
/// 保证；> 88° 的残余情形（切平面坐标 → ∞）抛，不静默出坏多边形。
std::vector<V3> silhouette(V3 probe, const std::vector<V3>& worldVerts, V3 s)
{
    const V3 ref = std::abs(s.y) > 0.9 ? V3 {1, 0, 0} : V3 {0, 1, 0};
    const V3 e1 = normalize(cross(ref, s), "silhouette e1");
    const V3 e2 = cross(s, e1);  // (e1,e2,s) 右手系
    std::vector<std::pair<double, double>> proj;
    proj.reserve(worldVerts.size());
    for (const auto& v : worldVerts) {
        const V3 q = normalize(v - probe, "silhouette 顶点视向");
        const double along = dot(q, s);
        if (along <= 1e-6)
            throw std::runtime_error("rtgi-grid: 实例剪影张角 ≥ 88°（gnomonic 投影发散，"
                                     "换网格 AABB 或挪场景）");
        proj.emplace_back(dot(q, e1) / along, dot(q, e2) / along);
    }
    std::vector<V3> poly;
    for (const auto& [u, w] : convexHull2d(std::move(proj)))
        poly.push_back(normalize(u * e1 + w * e2 + s, "silhouette 提升"));
    return poly;
}

/// 球面三角形的带符号立体角（van Oosterom–Strackee；CCW 为正）。
double solidAngleTri(V3 a, V3 b, V3 c)
{
    const double num = dot(a, cross(b, c));
    const double den = 1.0 + dot(a, b) + dot(b, c) + dot(c, a);
    return 2.0 * std::atan2(num, den);
}

}  // namespace

double rtgiSh9Basis(int l, const double d[3])
{
    switch (l) {
        case 0: return shK0();
        case 1: return shK1() * d[1];  // y
        case 2: return shK1() * d[2];  // z
        case 3: return shK1() * d[0];  // x（🔴 y,z,x 序 = irradianceSH 的 sh[1..3]，不是 x,y,z）
        case 4: return shK2a() * d[0] * d[1];
        case 5: return shK2a() * d[1] * d[2];
        case 6: return shK2b() * (3.0 * d[2] * d[2] - 1.0);
        case 7: return shK2a() * d[0] * d[2];
        default: return shK2c() * (d[0] * d[0] - d[1] * d[1]);
    }
}

double rtgiSh9MaxAbs(int l)
{
    switch (l) {
        case 0: return shK0();
        case 1:
        case 2:
        case 3: return shK1();
        case 4:
        case 5:
        case 7: return 0.5 * shK2a();  // |xy|,|yz|,|xz| ≤ ½(x²+y²+…)
        case 6: return 2.0 * shK2b();  // |3z²−1| ≤ 2
        default: return shK2c();       // |x²−y²| ≤ 1
    }
}

std::vector<std::array<double, 3>> rtgiGridWorldVertices(const RtgiInstance& inst)
{
    std::vector<std::array<double, 3>> out;
    out.reserve(64);
    for (const auto& v : localVertices(inst.shape))
        out.push_back(toA(poseApply(inst, v)));
    return out;
}

namespace {

/// 球面多边形对大圆半平面 {q : n̂·q > 0} 裁剪一边（Sutherland–Hodgman；交点 = 弦-平面求交
/// 再归一，两端点跨过零平面时 t ∈ (0,1) 存在）。
void clipHalfPlane(std::vector<V3>& poly, V3 n)
{
    if (poly.empty())
        return;
    std::vector<V3> out;
    out.reserve(poly.size() + 2);
    for (size_t i = 0; i < poly.size(); ++i) {
        const V3 s = poly[i], e = poly[(i + 1) % poly.size()];
        const double ds = dot(n, s), de = dot(n, e);
        if (ds >= 0.0)
            out.push_back(s);
        if ((ds > 0.0) != (de > 0.0)) {
            const double t = ds / (ds - de);
            out.push_back(normalize(s + t * (e - s), "裁剪交点"));
        }
    }
    poly = std::move(out);
}

/// 多边形 A 与凸多边形 B 的交（B 的每条边给出一个"内部"半平面）。
std::vector<V3> intersectPoly(const std::vector<V3>& subject, const std::vector<V3>& clipPoly)
{
    auto poly = subject;
    for (size_t i = 0; i < clipPoly.size() && !poly.empty(); ++i)
        clipHalfPlane(poly, normalize(cross(clipPoly[i], clipPoly[(i + 1) % clipPoly.size()]),
                               "裁剪法向"));
    return poly;
}

}  // namespace

std::vector<std::array<double, 3>> rtgiGridClipSpherePoly(
    const std::vector<std::array<double, 3>>& subject,
    const std::vector<std::array<double, 3>>& clip)
{
    std::vector<V3> s, c;
    for (const auto& v : subject)
        s.push_back(toV3(v));
    for (const auto& v : clip)
        c.push_back(toV3(v));
    std::vector<std::array<double, 3>> out;
    for (const auto& v : intersectPoly(s, c))
        out.push_back(toA(v));
    return out;
}

bool rtgiGridPolysOverlap(const std::vector<std::array<double, 3>>& a,
    const std::vector<std::array<double, 3>>& b)
{
    std::vector<V3> s, c;
    for (const auto& v : a)
        s.push_back(toV3(v));
    for (const auto& v : b)
        c.push_back(toV3(v));
    double m0 = 0.0;
    double m1[3] = {0.0, 0.0, 0.0};
    const auto inter = intersectPoly(s, c);
    rtgiGridPolyMoments(toA3(inter), m0, m1);
    return m0 > 1e-9;
}

void rtgiGridPolyMoments(const std::vector<std::array<double, 3>>& poly, double& m0,
    double m1[3])
{
    m0 = 0.0;
    m1[0] = m1[1] = m1[2] = 0.0;
    if (poly.size() < 3)
        return;
    std::vector<V3> p;
    p.reserve(poly.size());
    for (const auto& v : poly)
        p.push_back(toV3(v));
    // 0 阶矩：扇形三角的带符号立体角之和（凸多边形从任一内点扇形化都同值，取顶点 0）。
    for (size_t i = 1; i + 1 < p.size(); ++i)
        m0 += solidAngleTri(p[0], p[i], p[i + 1]);
    // 1 阶矩：½ Σ_边 θ_e·n̂_e（推导见文件头；θ_e ∈ (0,π) 由 acos(clamp) 给出，n̂ 取叉积向）。
    for (size_t i = 0; i < p.size(); ++i) {
        const V3 a = p[i], b = p[(i + 1) % p.size()];
        const V3 n = cross(a, b);
        const double nl = norm(n);
        if (nl <= 0.0)
            continue;  // 对径/重合退化边（合法输入里不出现；守卫防 NaN 静默进和）
        const double theta = std::acos(std::clamp(dot(a, b), -1.0, 1.0));
        m1[0] += 0.5 * theta * n.x / nl;
        m1[1] += 0.5 * theta * n.y / nl;
        m1[2] += 0.5 * theta * n.z / nl;
    }
}

namespace {

/// 支撑函数（分离轴判据用）：球取 c±r·n̂，盒取 8 角极值。
double support(const RtgiInstance& inst, V3 n, bool maxSide)
{
    if (inst.shape.sphere) {
        const double base = dot(n, V3 {inst.px, inst.py, inst.pz});
        const double r = inst.shape.radius * inst.scale * norm(n);
        return maxSide ? base + r : base - r;
    }
    double best = maxSide ? -1e300 : 1e300;
    for (const auto& v : localVertices(inst.shape)) {
        const double d = dot(n, poseApply(inst, v));
        best = maxSide ? std::max(best, d) : std::min(best, d);
    }
    return best;
}

/// "A 在 B 前面"的充分判据：存在分离平面 n̂·x = h 使 **探针与 A 在 + 侧、B 在 − 侧**
/// （允许贴合等号——共面接触只发生在零测集上，深度序仍恒定）。此时任何同时穿过两者的
/// 射线上 |hitA| ≤ |hitB|（射线与半空间的交是区间，A 在区间内、B 在区间外）。
/// 候选轴 = 两侧盒法向 + 中心连线（盒-盒 / 盒-球 / 球-球 的 SAT 完备集）。
bool frontOf(V3 probe, const RtgiInstance& a, const RtgiInstance& b)
{
    std::vector<V3> axes;
    auto addAxes = [&](const RtgiInstance& inst) {
        if (inst.shape.sphere)
            return;
        for (int i = 0; i < 3; ++i) {
            V3 e {i == 0 ? 1.0 : 0.0, i == 1 ? 1.0 : 0.0, i == 2 ? 1.0 : 0.0};
            // 世界系盒轴 = 局部基向量经旋转（与 poseApply 同序：先 Rz 再 Ry 再 Rx）。
            axes.push_back(poseApply(inst, e) - V3 {inst.px, inst.py, inst.pz});
        }
    };
    addAxes(a);
    addAxes(b);
    const V3 ca {a.px, a.py, a.pz}, cb {b.px, b.py, b.pz};
    if (norm(cb - ca) > 0.0)
        axes.push_back(cb - ca);
    for (const auto& raw : axes) {
        if (norm(raw) <= 1e-12)
            continue;
        const V3 n = normalize(raw, "分离轴");
        for (const double sign : {1.0, -1.0}) {
            const V3 m = sign * n;
            const double maxB = support(b, m, true);
            if (support(a, m, false) >= maxB && dot(m, probe) >= maxB)
                return true;
        }
    }
    return false;
}

}  // namespace

/// 两两关系矩阵（[i][j] 用**可见子集**下标；i/j 都 < vis.size()）。
struct PairRelations {
    std::vector<std::vector<bool>> overlap;
    std::vector<std::vector<bool>> front;  ///< [i][j] = i 整体在 j 前（分离平面判据）
    std::vector<uint16_t> unorderable;     ///< 重叠但两个方向都判不出序（存**实例下标**对）
};

/// 一对重叠剪影的定向：两个方向各测一次分离平面；都判不出 ⟹ 记进 unorderable（存**实例
/// 下标**，不是可见子集下标——后者逐探针变，直方图没法跨探针合并）。
void classifyPair(PairRelations& r, V3 probe, const std::vector<size_t>& vis, size_t i, size_t j,
    const std::vector<RtgiInstance>& instances)
{
    const bool ij = frontOf(probe, instances[vis[i]], instances[vis[j]]);
    const bool ji = frontOf(probe, instances[vis[j]], instances[vis[i]]);
    if (!ij && !ji) {
        r.unorderable.push_back(static_cast<uint16_t>((vis[i] << 8) | vis[j]));
        return;
    }
    r.front[i][j] = ij;
    r.front[j][i] = ji;
}

/// 两两：剪影重叠？谁在前？（分离平面判据见 frontOf）。重叠而序不可判 ⟹ 记进 unorderable，
/// 由调用方把那块区域换成有界区间（见 RtgiExactProbe）。从 rtgiGridExactProbe 拆出：这段
/// 回答"几何之间的先后关系成不成立"，而调用方回答"给定关系怎么积分"，坏法不同。
PairRelations pairwiseRelations(
    V3 probe, const std::vector<size_t>& vis, const std::vector<std::vector<V3>>& sil,
    const std::vector<RtgiInstance>& instances)
{
    const size_t n = vis.size();
    PairRelations r;
    r.overlap.assign(n, std::vector<bool>(n, false));
    r.front.assign(n, std::vector<bool>(n, false));
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j) {
            if (!rtgiGridPolysOverlap(toA3(sil[i]), toA3(sil[j])))
                continue;
            r.overlap[i][j] = r.overlap[j][i] = true;
            classifyPair(r, probe, vis, i, j, instances);
        }
    return r;
}

/// 把与 k 重叠的邻居分成"可证在前"与"判不出序"两类（后者 = 两个方向都没有分离平面）。
void splitNeighbours(const PairRelations& rel, size_t n, size_t k, std::vector<size_t>& closer,
    std::vector<size_t>& unknown)
{
    for (size_t j = 0; j < n; ++j) {
        if (j == k || !rel.overlap[j][k])
            continue;
        if (rel.front[j][k])
            closer.push_back(j);
        else if (!rel.front[k][j])
            unknown.push_back(j);
    }
}

/// 每枚实例的可见区域矩（容斥）并累进 9 个系数。干净区域 = S_k − ∪_{j ∈ 更近者 ∪ 不可判者} S_j；
/// 不可判者单独再算一次"被剪掉的量"作为区间宽度（见 rtgi_grid.h 的 RtgiExactProbe）。
/// 从 rtgiGridExactProbe 拆出：那段管"关系成不成立"，这段管"给定关系怎么积分"，
/// 两者的坏法不同（前者 = 分离平面判据/剪影方向；后者 = 容斥符号/矩公式/出参清零）。
void accumulateVisible(RtgiExactProbe& out, const std::vector<size_t>& vis,
    const std::vector<std::vector<V3>>& sil, const PairRelations& rel,
    const std::vector<RtgiInstance>& instances)
{
    const size_t n = vis.size();
    for (size_t k = 0; k < n; ++k) {
        std::vector<size_t> closer, unknown;
        splitNeighbours(rel, n, k, closer, unknown);
        const RtgiInstance& inst = instances[vis[k]];
        const double rho[3] = {inst.cr, inst.cg, inst.cb};
        // 容斥的子集数 = 2^|剪掉者|：本判据载体的上限取 12（>12 = 场景重叠形态变了，指数
        // 爆炸不是靠等下去解决的——大声抛，逼着来改判据形态，别静默跑一小时）。
        const auto exclude = [&](const std::vector<size_t>& set, double& m0Out,
                                 double m1Out[3]) {
            m0Out = 0.0;
            m1Out[0] = m1Out[1] = m1Out[2] = 0.0;
            if (set.size() > 12)
                throw std::runtime_error(
                    "rtgi-grid: 单枚实例需要剪掉的重叠邻居数 " + std::to_string(set.size())
                        + " > 12（容斥 2^n 爆炸，本判据载体不支持这种重叠形态）");
            const size_t subsets = size_t(1) << set.size();
            for (size_t m = 0; m < subsets; ++m) {
                auto region = sil[k];
                int bits = 0;
                for (size_t t = 0; t < set.size() && !region.empty(); ++t)
                    if (m & (size_t(1) << t)) {
                        ++bits;
                        region = intersectPoly(region, sil[set[t]]);
                    }
                // 🔴 必须用**局部量**接矩再累加：rtgiGridPolyMoments 进门先把出参清零，
                // 直接把累加器传进去 = 每个子集覆盖前一个，只剩最后一个子集（实机第一跑
                // 就中招：l=0 少算整片地面，偏差 1.55 = 5.5 球面度，判据红在 p0 c0）。
                double mm0 = 0.0, mm1[3];
                rtgiGridPolyMoments(toA3(region), mm0, mm1);
                if (mm0 <= 1e-12)
                    continue;
                const double sign = (bits % 2 == 0) ? 1.0 : -1.0;
                m0Out += sign * mm0;
                for (int ch = 0; ch < 3; ++ch)
                    m1Out[ch] += sign * mm1[ch];
            }
        };
        double m0 = 0.0, m1[3] = {0, 0, 0};
        std::vector<size_t> cut = closer;
        cut.insert(cut.end(), unknown.begin(), unknown.end());
        exclude(cut, m0, m1);
        // 区间宽度 = "忽略不可判邻居时本可精确算出的面积" 与 "把它们也剪掉的干净面积" **之差**。
        // 🔴 exclude() 算的是 S_k − ∪set（差集），不是 S_k ∩ ∪set（交集）——直接拿它的返回值
        // 当"不可判区域面积"用 = 把整枚剪影记成未知（实机读数：钉不住的天空 26%，而两面墙的
        // 真实角域交叠只有 ~0.01 球面度）。两次容斥相减才是那块被剪掉的量。
        double m0Known = 0.0, m1Known[3];
        exclude(closer, m0Known, m1Known);
        for (int ch = 0; ch < 3; ++ch) {
            out.c[0][ch] += rho[ch] * shK0() * m0;
            out.c[1][ch] += rho[ch] * shK1() * m1[1];
            out.c[2][ch] += rho[ch] * shK1() * m1[2];
            out.c[3][ch] += rho[ch] * shK1() * m1[0];
        }
        // 裁剪残差可能给出 −1e-16 量级的负值，钳 0（缝隙带偏置项的输入不许是负的）。
        out.vis0[vis[k]] = std::max(0.0, m0);
        if (unknown.empty())
            continue;
        const double amb = std::max(0.0, m0Known - m0);
        out.ambArea += amb;
        for (int l = 0; l < 4; ++l)
            out.ambBound[l] += std::max({rho[0], rho[1], rho[2]}) * rtgiSh9MaxAbs(l) * amb;
    }
}

/// 一枚探针的**精确**系数（l=0..3，含物体间遮挡的容斥）。
RtgiExactProbe rtgiGridExactProbe(const double probePos[3],
    const std::vector<RtgiInstance>& instances, double tMax)
{
    RtgiExactProbe out;
    if (instances.size() > 64)
        throw std::runtime_error("rtgi-grid: 精确闭式的容斥上限 = 64 实例（本判据载体不支持更多）");
    const V3 probe = toV3({probePos[0], probePos[1], probePos[2]});
    // 剪影 + 可见性预筛（整枚实例都在远界之外 → 无可见区域，不进容斥）。
    std::vector<size_t> vis;
    std::vector<std::vector<V3>> sil;
    for (size_t k = 0; k < instances.size(); ++k) {
        const auto verts = toV3s(rtgiGridWorldVertices(instances[k]));
        double minD = 1e300;
        for (const auto& v : verts)
            minD = std::min(minD, norm(v - probe));
        if (minD > tMax)
            continue;
        vis.push_back(k);
        sil.push_back(silhouette(probe, verts, viewAxis(instances[k], probe)));
    }
    const PairRelations rel = pairwiseRelations(probe, vis, sil, instances);
    out.unorderable = rel.unorderable;
    accumulateVisible(out, vis, sil, rel, instances);
    out.ambiguous = out.ambArea > 1e-12;
    return out;
}


bool rtgiGridMonoVerdict(double rmsLow, double rmsHigh, double& ratioOut)
{
    ratioOut = rmsHigh > 0.0 ? rmsLow / rmsHigh : 0.0;
    return rmsLow > rmsHigh && ratioOut >= 1.5;
}

double rtgiGridProbeClearance(const double probePos[3], const RtgiInstance& inst)
{
    const V3 p {probePos[0], probePos[1], probePos[2]};
    if (inst.shape.sphere) {
        // 网格 ⊆ 理想球 ⟹ 减掉 G 之前先按理想球算再减 G 才是**对网格**的保守下界。
        const double g = rtgiSphereMaxGap(inst.shape.radius, inst.shape.stacks,
            inst.shape.slices) * inst.scale;
        return norm(p - V3 {inst.px, inst.py, inst.pz}) - inst.shape.radius * inst.scale - g;
    }
    return norm(boxClosestWorld(inst, p) - p);
}

}  // namespace Knodax::imgqa
