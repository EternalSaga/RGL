// tangents.cpp —— 缺 TANGENT 的三档判据 + UV 累加切线（Lengyel）。判据与手性口径见 tangents.h。
//
// 实现注意：
//   · 顶点记录是 48B ModelVertex 契约（format.h），这里只用字段偏移常量、不写裸字节数。
//   · 工具不链 glm（依赖红线：只 meshoptimizer + tinygltf）⟹ 自带最小 Vec2/Vec3 运算，
//     算式与 kdx/base/assets/gltf_loader_impl.cppm 的 C++ 版逐式同义（两份实现有意不共享代码，
//     理由 = tools 不链引擎，见 glb_source.cpp 头注）。
//   · 累加用 double 存每顶点的 ∂P/∂u、∂P/∂v 和：村庄单资产几万顶点、浮点加法不满足
//     结合律，double 只是把"逐三角累加序"的 round-off 压到不改变方向的量级；判据不看
//     绝对位型（切线的位型不属于产物契约，法线贴图只消费方向）。
#include "tangents.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "format.h"

namespace Knodax::meshpack {

namespace {

struct Vec2 {
    float x = 0.0f, y = 0.0f;
};

struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

Vec3 operator+(Vec3 a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator*(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }

Vec3 loadVec3(const uint8_t* vertex, uint32_t offset)
{
    float f[3];
    std::memcpy(f, vertex + offset, sizeof f);
    return {f[0], f[1], f[2]};
}

void storeVec3(uint8_t* vertex, uint32_t offset, const Vec3& v)
{
    const float f[3] = {float(v.x), float(v.y), float(v.z)};
    std::memcpy(vertex + offset, f, sizeof f);
}

Vec2 loadVec2(const uint8_t* vertex, uint32_t offset)
{
    float f[2];
    std::memcpy(f, vertex + offset, sizeof f);
    return {f[0], f[1]};
}

/// Frisvad 2012 解析正交基（与 kdx/base/assets/gltf_loader.cppm::frisvadTangent 同式）：
/// 返回单位 tangent ⟂ 单位 n；n.z 逼近 −1 的奇点显式回落 (0,−1,0)。
Vec3 frisvad(const Vec3& n)
{
    if (n.z < -0.9999999)
        return {0.0, -1.0, 0.0};
    const double a = 1.0 / (1.0 + n.z);
    const double b = -n.x * n.y * a;
    const Vec3 t{1.0 - n.x * n.x * a, b, -n.x};
    const double len = length(t);
    return len > 0.0 ? t * (1.0 / len) : Vec3{1.0, 0.0, 0.0};
}

/// 每顶点的单位法线；缺失/零法线给 (0,0,1)（Frisvad 与正交化都需要单位前提）。
Vec3 unitNormal(const uint8_t* vertex)
{
    Vec3 n = loadVec3(vertex, kVertNormal);
    const double len = length(n);
    return len > 1e-6 ? n * (1.0 / len) : Vec3{0.0, 0.0, 1.0};
}

const uint8_t* vertexAt(const SourcePrim& prim, uint32_t index)
{
    return prim.vertices.data() + std::size_t(index) * kVertexStride;
}

/// 逐三角累加 ∂P/∂u（Lengyel）：det(uv) 退化 = 该三角对切线空间没有信息，跳过。
/// 只累加切线不累加副切线：手性 w 由 shader 逐三角重算（tangents.h 手性口径），
/// 池里的 w 恒为规范值，副切线方向没有消费者。
void accumulateTriangle(const SourcePrim& prim, std::size_t tri, std::vector<Vec3>& tangentSum)
{
    const uint32_t i0 = prim.indices[tri], i1 = prim.indices[tri + 1], i2 = prim.indices[tri + 2];
    const Vec3 p0 = loadVec3(vertexAt(prim, i0), kVertPos);
    const Vec3 e1 = loadVec3(vertexAt(prim, i1), kVertPos) - p0;
    const Vec3 e2 = loadVec3(vertexAt(prim, i2), kVertPos) - p0;
    const Vec2 d1uv = loadVec2(vertexAt(prim, i1), kVertUv), d0uv = loadVec2(vertexAt(prim, i0), kVertUv);
    const Vec2 d2uv = loadVec2(vertexAt(prim, i2), kVertUv);
    const Vec2 d1{d1uv.x - d0uv.x, d1uv.y - d0uv.y};
    const Vec2 d2{d2uv.x - d0uv.x, d2uv.y - d0uv.y};
    const double det = double(d1.x) * double(d2.y) - double(d2.x) * double(d1.y);
    if (std::fabs(det) < 1e-12)
        return;
    const double r = 1.0 / det;
    const Vec3 t = (e1 * double(d2.y) - e2 * double(d1.y)) * r;
    const uint32_t ids[3] = {i0, i1, i2};
    for (uint32_t idx : ids)
        tangentSum[idx] = tangentSum[idx] + t;
}

/// 逐顶点收口：T 对 N 做 Gram-Schmidt 并归一；整顶点无有效三角（或与 N 平行）→ Frisvad。
uint32_t finishVertexTangents(SourcePrim& prim, const std::vector<Vec3>& tangentSum)
{
    uint32_t fallback = 0;
    for (uint32_t v = 0; v < prim.vertexCount; ++v) {
        uint8_t* vertex = prim.vertices.data() + std::size_t(v) * kVertexStride;
        const Vec3 n = unitNormal(vertex);
        Vec3 t = tangentSum[v] - n * dot(n, tangentSum[v]);
        const double len = length(t);
        if (len < 1e-6) {
            t = frisvad(n);
            ++fallback;
        } else {
            t = t * (1.0 / len);
        }
        storeVec3(vertex, kVertTangent, t);
    }
    return fallback;
}

/// warning 的公共前缀：资产名 + prim 序号 + 材质名（材质缺省时点名 <none>）。
void warnPrefix(const std::string& assetName, std::size_t primIndex, const MaterialLegality& material)
{
    std::fprintf(stderr, "warning: %s: primitive #%zu material '%s'", assetName.c_str(), primIndex,
        material.name.empty() ? "<none>" : material.name.c_str());
}

}  // namespace

uint32_t generateUvTangents(SourcePrim& prim)
{
    std::vector<Vec3> tangentSum(prim.vertexCount);
    for (std::size_t t = 0; t + 2 < prim.indices.size(); t += 3)
        accumulateTriangle(prim, t, tangentSum);
    return finishVertexTangents(prim, tangentSum);
}

TangentSource resolveMissingTangents(SourcePrim& prim, const std::string& assetName,
                                    std::size_t primIndex, const MaterialLegality& material)
{
    if (material.hasNormalTexture) {
        prim.tangentSource = TangentSource::Error;
        throw std::runtime_error(assetName + ": primitive #" + std::to_string(primIndex)
            + " material '" + (material.name.empty() ? "<none>" : material.name) + "' 提供了法线贴图"
            "（glTF normalTexture）但缺 TANGENT —— 切线基是法线贴图的前提，不自动补"
            "（请导出切线，或去掉该材质的法线贴图）");
    }
    const uint32_t fallback = generateUvTangents(prim);
    const bool allFallback = prim.vertexCount == 0 || fallback == prim.vertexCount;
    warnPrefix(assetName, primIndex, material);
    if (!prim.hasUv) {
        std::fprintf(stderr, " 缺 TANGENT 且无 TEXCOORD_0：切线回落 Frisvad 解析正交基（与 UV 方向无关）\n");
    } else if (material.isProcedural()) {
        std::fprintf(stderr, " (style %s) 缺 TANGENT：程序化法线需要切线基，已按 UV 生成切线",
            material.style.c_str());
        if (fallback) std::fprintf(stderr, "（%u 个顶点 UV 退化，回落 Frisvad）", fallback);
        std::fprintf(stderr, "\n");
    } else {
        std::fprintf(stderr, " 缺 TANGENT：已按 UV 生成切线");
        if (fallback) std::fprintf(stderr, "（%u 个顶点 UV 退化，回落 Frisvad）", fallback);
        std::fprintf(stderr, "\n");
    }
    prim.tangentSource = allFallback ? TangentSource::Frisvad : TangentSource::GeneratedUv;
    return prim.tangentSource;
}

}  // namespace Knodax::meshpack
