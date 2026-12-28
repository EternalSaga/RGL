// rtgi_hits_inject.cpp —— `rtgi-hits` 的**反半注入器**（§1.10.4：判据必须成对）。
//
// 缝 = 「在 hits 的字节上造错值」这件事本身。失效形态 = 注入器坏了（没改到字节 / 改到了
// 判据不看的地方）⟹ 反半一路绿灯——所以每条注入的产物都带「目标像素下标」，调用侧断言
// 判据**必须红且红在那一格**；`rtgiInjectionChanged` 是常驻的「我能改变判据结果」自检的
// 数据面（红没红由调用侧判，改没改由这里判）。
//
// 🔴 注入不走引擎（那是改被测方）：这里只碰内存里的字节，落盘的 .bin 原样不动。
//
// ## SphereShift 的独立性（变异「球的界改固定大数」为什么会被抓）
//
// 挪出的量 δ = **3 × 经度弦矢高/|dot|**，其中弦矢高 = R·(1 − cos(π/slices)) 由注入器
// **自己**从数据档参数推导（slices 来自 procedural_presets.lua），**不调用**被判据的
// rtgiSphereMaxGap / 界公式。链条：
//   · 正确的界：bound_exact ≤ 2·G_chord/c（selftest 逐 c 档钉住；G_face/G_chord 实测 ≈1.56）
//     ⟹ δ = 3·G_chord/c **必然越界** ⟹ 判据红 ⟹ 反半绿。
//   · 界被改成固定大数（≥ δ）：判据不红 ⟹ 「注入必须红」的断言红 ⟹ 变异被抓。
//   · 界被改成 0 / 恒假：正半自己就红。
// 选格谓词要求 c = |dot(dir, N)| ≥ 0.5（掠射格 δ 巨大且界也巨大，信号不干净），且该格
// 是**确定命中**球（缝隙带格的 hitKind 本来就不硬判，挪距离没有唯一归因）。

#include "rtgi_hits.h"

#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>

namespace Knodax::imgqa {
namespace {

// hits.bin 记录布局（RtgiProbeHit = float32 + 3×uint32；字段偏移的权威出处 =
// kdx/generated/rtgi_probe_types_generated.cppm 的 static_assert，本文件读盘守卫
// （尺寸互推）+ selftest 的往返断言兜住「布局变了没读出来」）。小端（x86-64/ARM 皆 LE）。
constexpr size_t kHitRec = 16;
constexpr size_t kHitT = 0, kHitKind = 4, kHitIdx = 8, kHitPrim = 12;

float readF32(const std::vector<uint8_t>& b, size_t off)
{
    float v = 0.0f;
    std::memcpy(&v, b.data() + off, sizeof v);
    return v;
}
uint32_t readU32(const std::vector<uint8_t>& b, size_t off)
{
    uint32_t v = 0;
    std::memcpy(&v, b.data() + off, sizeof v);
    return v;
}
void writeF32(std::vector<uint8_t>& b, size_t off, float v)
{
    std::memcpy(b.data() + off, &v, sizeof v);
}
void writeU32(std::vector<uint8_t>& b, size_t off, uint32_t v)
{
    std::memcpy(b.data() + off, &v, sizeof v);
}

RtgiGpuHit decodeHit(const std::vector<uint8_t>& b, size_t p)
{
    RtgiGpuHit h;
    const size_t off = p * kHitRec;
    h.distanceT = readF32(b, off + kHitT);
    h.hitKind = readU32(b, off + kHitKind);
    h.instanceIndex = readU32(b, off + kHitIdx);
    h.primitiveIndex = readU32(b, off + kHitPrim);
    return h;
}

/// GPU 命中在**闭式期望**里的类别（选格谓词；分类用期望侧而不是 GPU 自报——GPU 说什么都
/// 不该影响我们挑哪一格开刀）。miss = kClassMiss；打了无交点实例 = −1。
int gpuPixelClass(const RtgiGpuHit& gpu, const RtgiExpected& exp)
{
    if (gpu.hitKind != 1u)
        return kClassMiss;
    for (const auto& c : exp.cands)
        if (c.slot == gpu.instanceIndex)
            return static_cast<int>(c.hitClass);
    return -1;
}

/// 球候选的 |dot(dir, N)|（与闭式侧同式：N = normalize(理想球命中点 − 球心)；这里只为
/// δ 的分母服务，N 用**理想球**法向——决定 C 原文）。非确定命中球 = −1。
double sphereDotAt(const RtgiRay& ray, const RtgiExpected& exp,
    const std::vector<RtgiInstanceGeom>& geom, uint32_t slot)
{
    for (const auto& c : exp.cands) {
        if (c.slot != slot || !c.sphere || c.uncertain)
            continue;
        for (const auto& g : geom) {
            if (g.inst->slot != slot)
                continue;
            const double dx = ray.ox + c.t * ray.dx - g.inst->px;
            const double dy = ray.oy + c.t * ray.dy - g.inst->py;
            const double dz = ray.oz + c.t * ray.dz - g.inst->pz;
            const double n = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (n <= 0.0)
                return -1.0;
            const double d = (dx * ray.dx + dy * ray.dy + dz * ray.dz) / n;
            return std::abs(d);
        }
    }
    return -1.0;
}

const RtgiInstanceGeom* findGeom(
    const std::vector<RtgiInstanceGeom>& geom, uint32_t slot)
{
    for (const auto& g : geom)
        if (g.inst->slot == slot)
            return &g;
    return nullptr;
}

/// InstanceSwap 的选格 + 落刀：换成一枚「该像素解析不出交点」的合法实例。命中 = true。
bool injectSwap(size_t p, const RtgiExpected& exp, const std::vector<uint8_t>& src,
    RtgiInjection& inj, const std::vector<RtgiInstanceGeom>& geom)
{
    const size_t off = p * kHitRec;
    const uint32_t from = readU32(src, off + kHitIdx);
    for (const auto& g : geom) {
        if (g.inst->slot == from)
            continue;
        bool isCand = false;
        for (const auto& c : exp.cands)
            if (c.slot == g.inst->slot)
                isCand = true;
        if (isCand)
            continue;
        writeU32(inj.bytes, off + kHitIdx, g.inst->slot);
        inj.pixel = p;
        inj.wantSlot = g.inst->slot;
        return true;
    }
    return false;
}

}  // namespace

namespace {

/// 四种注入各自的「这一格能不能开刀 + 落刀」。命中 = true，inj 已填。
bool trySwap(size_t p, const RtgiExpected& exp, const std::vector<uint8_t>& src,
    RtgiInjection& inj, const std::vector<RtgiInstanceGeom>& geom, int cls)
{
    if (cls < kClassGround || cls > kClassBox)
        return false;
    return injectSwap(p, exp, src, inj, geom);  // 全实例都是候选 = false，换下一格
}

bool tryDistance(size_t p, int cls, const std::vector<uint8_t>& src, RtgiInjection& inj)
{
    if (cls < kClassGround || cls > kClassBox)
        return false;
    // +5cm：≫ float 容差（t=24m 处 3.7e-4 m），且改的是盒——不碰球的界。
    const size_t off = p * kHitRec;
    writeF32(inj.bytes, off + kHitT, readF32(src, off + kHitT) + 0.05f);
    inj.pixel = p;
    return true;
}

bool tryHitToMiss(size_t p, const RtgiExpected& exp, int cls, RtgiInjection& inj)
{
    if (cls < kClassGround || cls > kClassSphere)
        return false;
    if (!exp.hasGuaranteed)
        return false;  // 缝隙带格改成 miss 是合法读数，不能拿来当反半靶
    const size_t off = p * kHitRec;
    writeF32(inj.bytes, off + kHitT, -1.0f);
    writeU32(inj.bytes, off + kHitKind, 0u);
    writeU32(inj.bytes, off + kHitIdx, 0xFFFFFFFFu);
    writeU32(inj.bytes, off + kHitPrim, 0xFFFFFFFFu);
    inj.pixel = p;
    return true;
}

bool trySphereShift(size_t p, const RtgiRay& ray, const RtgiExpected& exp, int cls,
    const std::vector<uint8_t>& src, RtgiInjection& inj,
    const std::vector<RtgiInstanceGeom>& geom)
{
    if (cls != kClassSphere)
        return false;
    const uint32_t slot = readU32(src, p * kHitRec + kHitIdx);
    const double cAbs = sphereDotAt(ray, exp, geom, slot);
    if (cAbs < 0.5)
        return false;  // 掠射格界与 δ 同时发散，信号不干净（文件头）
    const RtgiInstanceGeom* g = findGeom(geom, slot);
    // δ 的独立性：经度**弦**矢高（注入器自己的公式，不调被判据的界函数）。
    const double R = g->inst->shape.radius * g->inst->scale;
    const double chord = R * (1.0
        - std::cos(std::numbers::pi / static_cast<double>(g->inst->shape.slices)));
    const double delta = 3.0 * chord / cAbs;
    const size_t off = p * kHitRec;
    writeF32(inj.bytes, off + kHitT, readF32(src, off + kHitT) + static_cast<float>(delta));
    inj.pixel = p;
    inj.shift = delta;
    return true;
}

}  // namespace

RtgiInjection rtgiInject(RtgiInjectKind kind, const std::vector<uint8_t>& hitsBytes,
    const std::vector<RtgiRay>& rays, const std::vector<RtgiInstanceGeom>& geom, double tMax)
{
    if (hitsBytes.size() % kHitRec != 0 || hitsBytes.size() / kHitRec != rays.size())
        throw std::runtime_error("rtgi-inject: hits 字节数与射线条数不匹配");
    RtgiInjection inj;
    inj.bytes = hitsBytes;
    const size_t n = rays.size();

    for (size_t p = 0; p < n; ++p) {
        const RtgiGpuHit gpu = decodeHit(hitsBytes, p);
        const RtgiExpected exp = rtgiExpectHit(rays[p], geom, tMax);
        const int cls = gpuPixelClass(gpu, exp);
        const bool done = kind == RtgiInjectKind::InstanceSwap
            ? trySwap(p, exp, hitsBytes, inj, geom, cls)
            : kind == RtgiInjectKind::DistanceShift
                ? tryDistance(p, cls, hitsBytes, inj)
                : kind == RtgiInjectKind::HitToMiss
                    ? tryHitToMiss(p, exp, cls, inj)
                    : trySphereShift(p, rays[p], exp, cls, hitsBytes, inj, geom);
        if (done)
            return inj;
    }
    throw std::runtime_error("rtgi-inject: 场景里没有可注入的像素（反半前提不成立——"
                             "该场景不满足全量对拍？还是分类器坏了？）");
}

bool rtgiInjectionChanged(const RtgiInjection& inj, const std::vector<uint8_t>& originalBytes)
{
    return inj.bytes != originalBytes;
}

}  // namespace Knodax::imgqa
