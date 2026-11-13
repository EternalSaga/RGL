module;
/**
 * test_restir_gi_algebra —— [gpu] **真 `restir_gi.slang`** 的 Make/Combine/Finalize/Shade/Pack 代数
 *
 * ## 与 `test_restir_gi.cppm` 的分工（别把两条读成重复）
 *
 * `tests/test_restir_gi.cppm` 是**纯 CPU** 的估计量判据：它在 C++ 里把同一套公式再写一遍，
 * 用固定种子跑 4000 组随机输入验 `(★)`。那条线守的是“这套数学本身对不对”，但它**不会**
 * 因为 `rgl/shaders/restir_gi.slang` 改错而变红 —— C++ 副本与 shader 是两份实现。
 *
 * 本文件补的就是这一格：把**引擎真模块** import 进一个测试 compute shader（经
 * `compile_slang_imports` 的 `-I rgl/shaders`），在设备上跑闭式输入，逐槽位对拍。它守的是
 * “shader 里那四则运算与分支有没有被写歪”，例如：
 *   · `pdf > 0 ? 1/pdf : 0` 的负半支被删（pdf=0 时出 inf/NaN）；
 *   · Combine 的 `risWeight` 少乘 `incoming.M`；
 *   · Finalize 用“当前候选的 t”而不是“被选中样本的 t”；
 *   · pack/unpack 的通道交换（`position` 读到 `normal`）。
 *
 * ⚠ 本文件**不是**引擎 SPV 的消费者：`restir_gi.slang` 是没有入口的模块，引擎把它编进
 * `restir_init/temporal/spatial/resolve` 四条 shader。测试侧用同一个源文件、同一组
 * `SLANG_FLAGS` 另编一份测试入口（`tests/shaders/restir_gi_algebra.comp.slang`）——
 * 与 `test_mip_gen_chain` 读引擎 `mip_gen.comp.spv` 的差别只在“被测物是纯模块而非入口”。
 *
 * ## 判据结构（按 op 分组，各自独立可归因；合成、确定性、零 RNG、零墙钟）
 *
 *   ① Make：pdf > 0 / = 0 / < 0 三态（`weightSum = 1/pdf` 或 0，M 恒 1，age 恒 0），
 *      外加一档 **pdf = 1/π**（cosθ=1 的真立体角密度）⟹ weightSum = π，把测度口径钉成数值；
 *   ② Combine：选中 / 不选中两条路径 + `weightSum`/`M` 累加与随机无关；
 *   ③ Finalize：basic 闭式 / bias-corrected 闭式 / 分母为 0 归 0（不是 inf/NaN）；
 *   ④ Shade + Empty：`radiance·weightSum`、空 reservoir 的 M=0 与全零；
 *   ⑤ Pack/Unpack：**两个方向分别**对拍，12 个字段两两不同（通道交换必红）；
 *   ⑥ op13 Jacobian：五档解析 J（含被钳制的 9→3、被丢弃的 25）+ **退化返回 0 且被 Validate 丢**；
 *   ⑦ op14 TargetPdf：一次交回「余弦 / 真密度 / target」三格，钉住
 *      `t = lum(L)·cosθ/π` 与「余弦 ≠ 密度」（本刀改的测度口径）。
 *   ⑧ op16 ValidNeighbor：规格 §3.2 的「法向点积 + 线性视深相对差」，
 *      含 10% 边界两侧、零/负阈值恒真（`RelDiff` 的语义同上）。
 *
 * 期望值出处 = `restir_gi.slang` 函数注释里的闭式（Make 的 1/pdf、Combine 的
 * `t·w·M`、Finalize 的 `w/(t̂·M)`、Shade 的 `rad·w`），**不是**调用被测函数算出来的。
 *
 * ## 判据 ⓪：哨兵机制自检（每条用例都先跑）
 *
 * 输出图先铺 `kSentinel`（一个与所有期望值都不相等的数）并**回读逐槽 REQUIRE**，然后才
 * dispatch。跑完再断言“一个哨兵都不剩”。缺这一步时，“compute 从未写目标”与“代数算对了”
 * 在回读里长得一模一样（先例 → `test_mip_gen_chain.cppm` 文件头判据 ⓪④）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   M1 `restirGiMake` 的 `pdf > 0 ? 1.0/pdf : 0.0` 改成 `1.0/pdf`（去掉负半支）→ ① 的
 *      pdf=0 / pdf<0 两条红（inf/NaN，且哨兵断言之前的数值断言就出声）。
 *   M2 `restirGiCombine` 的 `risWeight = targetPdf * incoming.weightSum * incoming.M`
 *      删掉 `* incoming.M`（本用例 M 恒 1，结构上不可观测）→ **不声明**；要钉它必须让
 *      incoming.M > 1，那需要一条“已 Finalize 的邻居”输入路径，属下一刀。
 *   M3 `restirGiFinalize` 的分母改成 `selectedTargetPdf`（漏乘 M）→ ③ 的 basic 用例红。
 *   M4 `restirGiFinalize` 的 `denominator == 0 ? 0 : …` 改成直接除 → ③ 的零分母用例红。
 *   M5 `restirGiCombine` 的选中判据 `<=` 改成 `>=`（或把 random 丢掉）→ ② 的
 *      “选中/不选中”两条必有一条红。
 *   M6 `restirGiPack0/1/2` 的任一通道交换（例如 position.xyz 与 normal.xyz 对调）→
 *      ⑤ 的 Pack 用例红（12 个字段两两不同）。
 *   M7 `restirGiUnpack` 的通道交换 → ⑤ 的 Unpack 用例红（它按语义字段手工展开，不经过 pack）。
 *   M8 测试自己把 `kSentinel` 写成某个期望值（例如 0）→ `runCases` 开头的
 *      “哨兵与每个期望值都不同”断言先红（只回读哨兵铺上了不够：它得与期望值可分）。
 *
 * 实测（2026-11-10，AMD Radeon 8060S / RADV STRIX_HALO）：M1/M3/M4/M5/M6/M7 全部 TEST=1
 * （分别 8/8/4/22/14/12 条断言红），M8 TEST=1（哨兵-期望值互斥断言 5 条红）；每条还原后
 * 重建并重跑基线 = 全绿。
 *
 * ## NRD 形状契约（同一文件新增 op 8..12）的变异红线
 *
 *   M9  `nrdPackNormalRoughness` 交换 normal.x / normal.z → NRD 形状用例红（实测 2 条断言）。
 *   M10 `nrdMotionVectorUV` 用 `extent.yx` 代替 `extent` → NRD 形状用例红（实测 2 条）。
 *   M11 `nrdPackConfidence` 去掉 `clamp(0,1)` → NRD 形状用例红（实测 2 条）。
 *   三条还原后基线 456 断言全绿（RADV STRIX_HALO，2026-11-10）。
 *   ⚠ 这一层只验**语义/通道/往返**；NRD 的 R10G10B10A2/OCT、YCoCg、归一化 hitDist 与
 *     两个 descriptor space 是接真库时的 adapter，不能拿本用例当“NRD 已兼容”的证据。
 *
 * ⚠ M2 刻意**不声明为已测**：本文件第一条用例只有 `M=1` 的 incoming，乘不乘 M 在数值上
 * 不可区分。写出来是为了防止后来人把“Combine 测过了”读成“M 那一项也测过了”。
 */
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <set>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import 带进来
#include <string>
#include <utility>
#include <vector>

export module test_restir_gi_algebra;

import rlstd;
import rlvk;
import test_device_primitives;  // Fixture / Image2D / makeImage / writeImage / readImage
import test_support;            // expectNear（实际值/期望值/容差全打出来）

namespace RGL::testing::restir_gi_algebra {

namespace {

using testing::expectNear;
using testing::gpu::Fixture;
using testing::gpu::Image2D;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

constexpr uint32_t kInFloats = 32;   ///< 每个 case 的输入 float 数（槽位表 → 测试 shader 文件头）
constexpr uint32_t kOutFloats = 16;  ///< 每个 case 的输出 float 数（同上）
constexpr float kSentinel = -777.25f;  ///< 与所有期望值都不相等（含 0 与负数用例）

constexpr uint32_t kOpMake = 0;
constexpr uint32_t kOpCombine = 1;
constexpr uint32_t kOpFinalize = 2;
constexpr uint32_t kOpFinalizeBias = 3;
constexpr uint32_t kOpShade = 4;
constexpr uint32_t kOpPack = 5;
constexpr uint32_t kOpUnpack = 6;
constexpr uint32_t kOpEmpty = 7;
// NRD 形状契约用例（与 tests/shaders/restir_gi_algebra.comp.slang 的 kOpNrd* 同步）
constexpr uint32_t kOpNrdNormal = 8;
constexpr uint32_t kOpNrdRadiance = 9;
constexpr uint32_t kOpNrdMotion = 10;
constexpr uint32_t kOpNrdConfidence = 11;
constexpr uint32_t kOpNrdDemod = 12;
// 测度口径用例（与 tests/shaders/restir_gi_algebra.comp.slang 的 kOp* 同步）
constexpr uint32_t kOpJacobian = 13;
constexpr uint32_t kOpTargetPdf = 14;
// 沸腾过滤判据（🔴 这两条纯函数唯一的"引擎真模块"判据；CPU 镜像在 test_restir_gi.cppm）
constexpr uint32_t kOpBoiling = 15;
// 表面匹配判据（restirGiIsValidNeighbor / restirGiCompareRelativeDifference）
constexpr uint32_t kOpValidNeighbor = 16;
// BRDF 单方向闭式（restirGiBrdfTimesNoL，2026-11-11 标准 BRDF final 那一刀新增）
constexpr uint32_t kOpBrdfTimesNoL = 17;
// 材质相似（restirGiAreMaterialsSimilar，规格 §2.8 的三条判据）
constexpr uint32_t kOpMaterialSimilar = 18;
// surface2 的 12+12 bit 打包/解包往返（restirGiPackSurface2 / restirGiUnpackSurface）
constexpr uint32_t kOpSurfaceMaterial = 19;
// DI 灯采样纯函数契约（rtgi_di_light.slang；Stage 1）
constexpr uint32_t kOpDiLight = 20;
// DI reservoir（rtgi_di_reservoir.slang；Stage 4c-2）：规格 §2.4 的位打包 + §4.4 的可见性 store/reuse
constexpr uint32_t kOpDiReservoir = 21;
// op21 的子模式（选择子 = [3] selectedTargetPdf 槽；与 shader 的 kDiRes* 同步）。
constexpr uint32_t kDiResPack = 0;
constexpr uint32_t kDiResUnpack = 1;
constexpr uint32_t kDiResCombine = 2;
constexpr uint32_t kDiResFinalize = 3;
// 空间自证：`empty → combine(base) → combine(base) → finalize`（与 spatial 同一序列）。
constexpr uint32_t kDiResSpatialSame = 4;
constexpr uint32_t kDiResStoreVisibility = 5;
constexpr uint32_t kDiResReuseVisibility = 6;
// bias-corrected finalize：`weightSum·pi/(targetPdf·piSum)`（pi 走 [1]、piSum 走 [2]）。
constexpr uint32_t kDiResBiasCorrected = 7;
constexpr uint32_t kDiResPermutation = 8;
constexpr uint32_t kDiResBoiling = 9;
constexpr uint32_t kDiResBiasSame = 10;
constexpr uint32_t kDiResMFactor = 11;
constexpr uint32_t kDiResPairwiseWeight = 12;
constexpr uint32_t kDiResStream = 13;
constexpr uint32_t kDiResPairwiseSeq = 14;

/// op13/op14/op17 的输出**不是** reservoir 语义（那几条 op 没有 reservoir），按测试 shader
/// 文件头那张表逐槽摆：[0..3]（或 [0..4]）是各自的量 + "跑过了"标记，其余恒 0，[15] = 1。
/// 🔴 未用槽必须**显式写 0**（shader 里也显式写了）：否则判据 ⓪ 的"一个哨兵都不剩"会红在
///    一些与代数无关的槽上，把真失败混进噪声里。
std::array<float, kOutFloats> scalarExpected(float a, float b, float c) {
    std::array<float, kOutFloats> e{};
    e[0] = a;
    e[1] = b;
    e[2] = c;
    e[3] = 1.0f;
    e[15] = 1.0f;
    return e;
}

/// 同上，但本 op 交回**四个**量（[0..3]）+ [4] = "跑过了"标记（op14 标准 BRDF 口径用的就是它：
/// target / 余弦 / BRDF 亮度 / 真密度）。
std::array<float, kOutFloats> scalarExpected4(float a, float b, float c, float d) {
    std::array<float, kOutFloats> e{};
    e[0] = a;
    e[1] = b;
    e[2] = c;
    e[3] = d;
    e[4] = 1.0f;
    e[15] = 1.0f;
    return e;
}

// ── CPU 侧的 BRDF 镜像（op14 / op17 的**期望值出处**）───────────────────────────────────
//
// 🔴 它是**独立第二实现**，不是把 `restir_gi.slang` 的式子复制过来对抄：
//  · π 这里取 double 常量收窄（`3.14159265358979323846f`），shader 取 `rtgi_units::kPi`
//    = `3.14159265`，两者相对差 ~1e-8；
//  · 其余算式（`a = r²`、`a2 = a²`、`d`、`D`、`F`、`k = a/2`、`G`、`specular` 的 epsilon）
//    与 `pbr.slang::shadeLight` 同式，是**亮度定义与 GGX 的标准形式**，不是本实现的选择。
// 容差因此取 1e-5 相对（远大于两条的舍入差，又足以咬住"少乘 NdotL""F0 没混 metallic"
// 这类量级错误 —— 那些错的偏差是 1e-1 起步，不是千分位）。
constexpr float kPiCpu = 3.14159265358979323846f;
constexpr float kMinRoughness = 0.03f;  ///< ↔ `kRestirGiMinRoughness`（标准 kMinRoughness）

using Vec3f = std::array<float, 3>;

float dot3(const Vec3f& a, const Vec3f& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float len3(const Vec3f& a) { return std::sqrt(dot3(a, a)); }
Vec3f norm3(const Vec3f& a) {
    const float l = len3(a);
    return {a[0] / l, a[1] / l, a[2] / l};
}
Vec3f mul3(const Vec3f& a, const Vec3f& b) { return {a[0] * b[0], a[1] * b[1], a[2] * b[2]}; }
Vec3f scale3(const Vec3f& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
Vec3f sub3(const Vec3f& a, const Vec3f& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3f add3(const Vec3f& a, const Vec3f& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
float lum3(const Vec3f& v) { return v[0] * 0.2126f + v[1] * 0.7152f + v[2] * 0.0722f; }

/// ↔ `restirGiBrdfTimesNoL`（BRDF × cosθ，Lambert 漫反射 + GGX 镜面）。
/// @param roughness **未钳**的粗糙度（钳在 makeMaterial 那一步，与 shader 同一条分工）
Vec3f cpuBrdfTimesNoL(const Vec3f& n, const Vec3f& v, const Vec3f& l,
    const Vec3f& albedo, float metallic, float roughness) {
    const float ndotl = dot3(n, l);
    if (ndotl <= 0.0f)
        return {0.0f, 0.0f, 0.0f};  // ↔ shader 的早退（也挡住 normalize(v+l) 的 NaN）
    const float r = std::max(roughness, kMinRoughness);
    const Vec3f f0{0.04f + (albedo[0] - 0.04f) * metallic,
        0.04f + (albedo[1] - 0.04f) * metallic, 0.04f + (albedo[2] - 0.04f) * metallic};
    const float ndotv = std::max(dot3(n, v), 1e-4f);
    const Vec3f h = norm3(add3(v, l));
    const float ndoth = std::clamp(dot3(n, h), 0.0f, 1.0f);
    const float vdoth = std::clamp(dot3(v, h), 0.0f, 1.0f);

    const float a = r * r;
    const float a2 = a * a;
    const float d = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
    const float dd = a2 / (kPiCpu * d * d + 1e-7f * a2);
    const float powTerm = std::pow(1.0f - vdoth, 5.0f);
    const Vec3f fres{f0[0] + (1.0f - f0[0]) * powTerm, f0[1] + (1.0f - f0[1]) * powTerm,
        f0[2] + (1.0f - f0[2]) * powTerm};
    const float k = a * 0.5f;
    const float g = (ndotv / (ndotv * (1.0f - k) + k)) * (ndotl / (ndotl * (1.0f - k) + k));
    const float denom = 4.0f * ndotv * ndotl + 1e-4f;
    const Vec3f spec = scale3(fres, dd * g / denom);
    const Vec3f diff = scale3(albedo, (1.0f - metallic) / kPiCpu);
    return scale3(add3(diff, spec), ndotl);
}

// ── CPU 侧的材质相似镜像（op18 的**期望值出处**）─────────────────────────────────────────
//
// 🔴 独立第二实现，不是把 `restir_gi.slang` 的判据复制过来对抄：这里按规格 §2.8 的三条判据
// 与 §3.2 的 `RelDiff` **契约**手写，用本文件已有的 `lum3` / `kMinRoughness`。
//  · roughness：相对差（阈值 0.5），阈值 <= 0 恒真；
//  · specularF0：`lerp(0.04, albedo, metallic)` 的**亮度**绝对差 <= 0.25；
//  · diffuseAlbedo：**亮度**绝对差 <= 0.25。
// 粗糙度下限与产品同一条构造点（`kMinRoughness`），所以期望值也要先钳再比。
constexpr float kMaterialRoughnessThreshold = 0.5f;
constexpr float kMaterialReflectivityThreshold = 0.25f;
constexpr float kMaterialAlbedoThreshold = 0.25f;

bool cpuCompareRelativeDifference(float reference, float candidate, float threshold) {
    return threshold <= 0.0f
        || std::abs(reference - candidate) <= threshold * std::max(reference, candidate);
}

Vec3f cpuSpecularF0(const Vec3f& albedo, float metallic) {
    return {0.04f + (albedo[0] - 0.04f) * metallic,
        0.04f + (albedo[1] - 0.04f) * metallic, 0.04f + (albedo[2] - 0.04f) * metallic};
}

struct MaterialSimilarExpect {
    bool similar = false;
    bool roughness = false;
    bool reflectivity = false;
    bool albedo = false;
    float lumF0a = 0.0f;
    float lumF0b = 0.0f;
    float lumAlbedoA = 0.0f;
    float lumAlbedoB = 0.0f;
};

MaterialSimilarExpect cpuAreMaterialsSimilar(const Vec3f& albedoA, float metallicA,
    float roughnessA, const Vec3f& albedoB, float metallicB, float roughnessB) {
    MaterialSimilarExpect e;
    const float roughA = std::max(roughnessA, kMinRoughness);
    const float roughB = std::max(roughnessB, kMinRoughness);
    const Vec3f f0a = cpuSpecularF0(albedoA, metallicA);
    const Vec3f f0b = cpuSpecularF0(albedoB, metallicB);
    e.lumF0a = lum3(f0a);
    e.lumF0b = lum3(f0b);
    e.lumAlbedoA = lum3(albedoA);
    e.lumAlbedoB = lum3(albedoB);
    e.roughness = cpuCompareRelativeDifference(roughA, roughB, kMaterialRoughnessThreshold);
    e.reflectivity = std::abs(e.lumF0a - e.lumF0b) <= kMaterialReflectivityThreshold;
    e.albedo = std::abs(e.lumAlbedoA - e.lumAlbedoB) <= kMaterialAlbedoThreshold;
    e.similar = e.roughness && e.reflectivity && e.albedo;
    return e;
}

/// op18 的 16 槽期望（槽位见测试 shader 文件头 op18 那条）。
std::array<float, kOutFloats> materialSimilarExpected(const MaterialSimilarExpect& e) {
    std::array<float, kOutFloats> out{};
    out[0] = e.similar ? 1.0f : 0.0f;
    out[1] = e.roughness ? 1.0f : 0.0f;
    out[2] = e.reflectivity ? 1.0f : 0.0f;
    out[3] = e.albedo ? 1.0f : 0.0f;
    out[4] = e.lumF0a;
    out[5] = e.lumF0b;
    out[6] = e.lumAlbedoA;
    out[7] = e.lumAlbedoB;
    out[8] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 surface2 12+12 bit 打包镜像（op19 的**期望值出处**）────────────────────────────
//
// 🔴 独立第二实现，按 `restir_gi.slang` 通道契约手写（不是抄 shader）：metallic/roughness 各
// 量化到 12 bit，`packed = (m << 12) | r`；解包再除 4095。浮点只有 24 位尾数 ⟹ 12+12 是能
// **精确**塞进 float32 的上界（16+16 会丢低位，那是设计红线，不是风格）。
constexpr float kPackChannelMax = 4095.0f;  ///< 12-bit 量化的分母（下限 0 / 上限 1 → 0 / 4095）
constexpr float kPackQuantum = 1.0f / kPackChannelMax;  ///< ≈ 2.44e-4
constexpr float kPackTolerance = 3.0e-4;  ///< expectNear 的绝对容差（> 半格；不拿 1e-5 卡量化）

uint32_t cpuPackChannel(float v) {
    return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * kPackChannelMax));
}

float cpuUnpackChannel(uint32_t bits) {
    return static_cast<float>(bits) / kPackChannelMax;
}

struct SurfaceMaterialExpect {
    Vec3f albedo{};
    float metallic = 0.0f;
    float roughness = 0.0f;
    bool valid = false;
};

/// 与 `packSurface0/1/2 → unpackSurface` 同语义的 CPU 侧往返：`valid=false` 走 `-1` 哨兵分支，
/// 解出的材质与 `restirGiMakeMaterial` 同一条下限（roughness 钳到 `kMinRoughness`）。
SurfaceMaterialExpect cpuSurfaceMaterialRoundtrip(
    const Vec3f& albedo, float metallic, float roughness, bool valid) {
    SurfaceMaterialExpect e;
    if (!valid) {
        // invalid：packSurface2 写 -1 ⟹ unpack 出零材质，再经 makeMaterial（roughness 0.03）。
        e.albedo = {0.0f, 0.0f, 0.0f};
        e.metallic = 0.0f;
        e.roughness = std::max(0.0f, kMinRoughness);
        e.valid = false;
        return e;
    }
    const float rClamped = std::max(roughness, kMinRoughness);  // 先过构造点，再打包
    const uint32_t packed = (cpuPackChannel(metallic) << 12) | cpuPackChannel(rClamped);
    e.albedo = albedo;
    e.metallic = cpuUnpackChannel(packed >> 12);
    e.roughness = std::max(cpuUnpackChannel(packed & 0xFFFu), kMinRoughness);
    e.valid = true;
    return e;
}

/// op19 的 16 槽期望（槽位见测试 shader 文件头 op19 那条）。
std::array<float, kOutFloats> surfaceMaterialExpected(const SurfaceMaterialExpect& e) {
    std::array<float, kOutFloats> out{};
    out[0] = e.albedo[0];
    out[1] = e.albedo[1];
    out[2] = e.albedo[2];
    out[3] = e.metallic;
    out[4] = e.roughness;
    out[5] = e.valid ? 1.0f : 0.0f;
    out[6] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 DI 灯采样镜像（op20 的**期望值出处**）────────────────────────────────────────
//
// 独立第二实现，按 `docs/restir_di_plan.md` §2.1 的本仓灯模型手写：
//   · 点光：radiance = color·intensity · max(0, 1 − dist/range)，normal = normalize(P − position)；
//   · 方向光：position = P + (−dir)·1e7，normal = dir，radiance = color·intensity；
//   · target = lum(radiance ⊙ BRDF·cos) / solidAnglePdf（`solidAnglePdf` = 1）。
// 🔴 点光**不是**常见的 flux/d²（规格 §2.6 刻意不同，见 `docs/restir_di_plan.md` 的偏差表）；这条镜像就是为了防它被抄错。

constexpr float kCpuDiDistantLightDistance = 1.0e7f;

struct CpuDiLight {
    Vec3f position{};
    Vec3f direction{};
    Vec3f radiance{};
    float range = 0.0f;
    uint32_t type = 0;
};

struct CpuDiSample {
    Vec3f position{};
    Vec3f normal{};
    Vec3f radiance{};
    float solidAnglePdf = 0.0f;
};

CpuDiSample cpuDiSamplePoint(const CpuDiLight& light, const Vec3f& p) {
    const Vec3f toLight = sub3(light.position, p);
    const float dist = len3(toLight);
    CpuDiSample s;
    s.position = light.position;
    s.normal = dist > 1e-8f ? scale3(sub3(p, light.position), 1.0f / dist) : Vec3f{};
    s.radiance = scale3(light.radiance, std::max(0.0f, 1.0f - dist / std::max(light.range, 1e-6f)));
    s.solidAnglePdf = 1.0f;
    return s;
}

CpuDiSample cpuDiSampleDirectional(const CpuDiLight& light, const Vec3f& p) {
    const Vec3f dir = norm3(light.direction);
    const Vec3f toLight = scale3(dir, -1.0f);
    CpuDiSample s;
    s.position = add3(p, scale3(toLight, kCpuDiDistantLightDistance));
    s.normal = dir;
    s.radiance = light.radiance;
    s.solidAnglePdf = 1.0f;
    return s;
}

float cpuDiTarget(const CpuDiSample& s, const Vec3f& p, const Vec3f& n, const Vec3f& v,
    const Vec3f& albedo, float metallic, float roughness) {
    const Vec3f L = norm3(sub3(s.position, p));
    const float cosTheta = std::max(0.0f, dot3(n, L));
    if (cosTheta <= 0.0f)
        return 0.0f;
    const Vec3f b = cpuBrdfTimesNoL(n, v, L, albedo, metallic, roughness);
    return lum3(mul3(s.radiance, b)) / std::max(s.solidAnglePdf, 1e-8f);
}

/// op20 的 16 槽期望（槽位见测试 shader 文件头 op20）。
std::array<float, kOutFloats> diLightExpected(const CpuDiSample& s, float target) {
    std::array<float, kOutFloats> out{};
    out[0] = s.position[0];
    out[1] = s.position[1];
    out[2] = s.position[2];
    out[3] = s.normal[0];
    out[4] = s.normal[1];
    out[5] = s.normal[2];
    out[6] = s.radiance[0];
    out[7] = s.radiance[1];
    out[8] = s.radiance[2];
    out[9] = s.solidAnglePdf;
    out[10] = target;
    out[11] = 1.0f;  // 跑到本分支的哨兵
    out[15] = 1.0f;
    return out;
}

// ── CPU 侧的 DI reservoir 镜像（op21 的**期望值出处**，Stage 4c-2 = 规格 §2.4 的通道布局）──────
//
// 🔴 独立第二实现：通道布局是对着规格 §2.4 的**通道表**手写的（第一张 = 样本身份与权重、
// 第二张 = 可见性证据），不是把 `rtgi_di_reservoir.slang` 抄一遍。`visibility` 在结构体里是
// **已量化**的 8-bit 值（`uint(saturate(x)·255)/255`）——与 shader 的
// `diReservoirStoreVisibility`/`diReservoirDecode` 同一口径。
struct DiResSpec {
    uint32_t lightIndex = 0;
    float u = 0.0f;
    float v = 0.0f;
    float weightSum = 0.0f;
    float M = 0.0f;
    float targetPdf = 0.0f;
    float visX = 0.0f;
    float visY = 0.0f;
    float visZ = 0.0f;
    int32_t distX = 0;
    int32_t distY = 0;
    uint32_t age = 0;
    float canonicalWeight = 0.0f;  ///< pairwise 的 pass 内暂存（不编码、combine 不拷）
};

constexpr uint32_t kDiVisByteMax = 255u;
constexpr int32_t kDiSpatialDistanceHalf = 32767;  ///< int16 半幅（实际半径 ≤ 32）
/// op21 的 pack 子模式给 `diReservoirIsValid` 的测试上界（够大 ⟹ 只测前三条判据）。
constexpr uint32_t kDiTestMaxLights = 0xffffu;

uint32_t cpuDiVisibilityToByte(float v) {
    const float s = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint32_t>(s * static_cast<float>(kDiVisByteMax));
}

float cpuDiVisibilityFromByte(uint32_t b) {
    return static_cast<float>(b & 0xffu) / static_cast<float>(kDiVisByteMax);
}

/// `diReservoirStoreVisibility` 的镜像。
DiResSpec cpuDiStoreVisibility(DiResSpec r, float vx, float vy, float vz, bool discard) {
    const uint32_t qx = cpuDiVisibilityToByte(vx);
    const uint32_t qy = cpuDiVisibilityToByte(vy);
    const uint32_t qz = cpuDiVisibilityToByte(vz);
    r.visX = cpuDiVisibilityFromByte(qx);
    r.visY = cpuDiVisibilityFromByte(qy);
    r.visZ = cpuDiVisibilityFromByte(qz);
    r.distX = 0;
    r.distY = 0;
    r.age = 0u;
    if (discard && qx == 0u && qy == 0u && qz == 0u) {
        r.lightIndex = 0u;
        r.weightSum = 0.0f;
    }
    return r;
}

/// `diReservoirCombine` 的镜像（返回合并后的 base 与 selected）。
std::pair<DiResSpec, bool> cpuDiCombine(const DiResSpec& base, const DiResSpec& inc, float random,
    float targetNew) {
    DiResSpec r = base;
    const float risWeight = targetNew * inc.weightSum * inc.M;
    r.M += inc.M;
    r.weightSum += risWeight;
    const bool selected = random * r.weightSum < risWeight;
    if (selected) {
        r.lightIndex = inc.lightIndex;
        r.u = inc.u;
        r.v = inc.v;
        r.targetPdf = targetNew;
        r.visX = inc.visX;
        r.visY = inc.visY;
        r.visZ = inc.visZ;
        r.distX = inc.distX;
        r.distY = inc.distY;
        r.age = inc.age;
    }
    return {r, selected};
}

DiResSpec cpuDiFinalize(DiResSpec r) {
    r.weightSum = r.weightSum / std::max(r.targetPdf * r.M, 1e-6f);
    return r;
}

DiResSpec cpuDiFinalizeBiasCorrected(DiResSpec r, float pi, float piSum) {
    const float denominator = r.targetPdf * piSum;
    r.weightSum = (denominator == 0.0f) ? 0.0f : (r.weightSum * pi) / denominator;
    return r;
}

std::pair<DiResSpec, bool> cpuDiReuseVisibility(const DiResSpec& r, uint32_t maxAge,
    float maxDistance) {
    const bool ok = r.age > 0u && r.age <= maxAge
        && std::sqrt(static_cast<float>(r.distX) * static_cast<float>(r.distX)
               + static_cast<float>(r.distY) * static_cast<float>(r.distY))
            < maxDistance;
    DiResSpec out = r;
    if (!ok) {
        out.visX = 0.0f;
        out.visY = 0.0f;
        out.visZ = 0.0f;
    }
    return {out, ok};
}

/// spatial 的自证序列（`empty → combine(base,0.5) → combine(base,0.5) → finalize`）。
DiResSpec cpuDiSpatialSame(const DiResSpec& base) {
    DiResSpec state{};
    auto [s1, ignored1] = cpuDiCombine(state, base, 0.5f, base.targetPdf);
    (void)ignored1;
    auto [s2, ignored2] = cpuDiCombine(s1, base, 0.5f, base.targetPdf);
    (void)ignored2;
    return cpuDiFinalize(s2);
}

/// `diApplyPermutationSampling` 的镜像（= 规格 §4.2 的 `Permute`）。
std::pair<int32_t, int32_t> cpuDiApplyPermutation(int32_t px, int32_t py, uint32_t rnd) {
    const int32_t ox = static_cast<int32_t>(rnd & 3u);
    const int32_t oy = static_cast<int32_t>((rnd >> 2) & 3u);
    int32_t x = px + ox;
    int32_t y = py + oy;
    x ^= 3;
    y ^= 3;
    return {x - ox, y - oy};
}

/// `diReservoirShouldBoil` 的镜像（阈值 = `10/clamp(strength,1e-6,1) − 9`）。
float cpuDiBoilingMultiplier(float strength) {
    return 10.0f / std::clamp(strength, 1e-6f, 1.0f) - 9.0f;
}

bool cpuDiShouldBoil(float weight, float average, float strength) {
    return weight > average * cpuDiBoilingMultiplier(strength);
}

/// `diMFactor` 的镜像（= 规格 §4.3 的 `MFactor`）。
float cpuDiMFactor(float q0, float q1) {
    return (q0 <= 0.0f) ? 1.0f : std::clamp(std::pow(std::min(q1 / q0, 1.0f), 8.0f), 0.0f, 1.0f);
}

/// `diPairwiseMisWeight` 的镜像（= 规格 §4.3 的 `Balance`）。
float cpuDiPairwiseMisWeight(float w0, float w1, float m0, float m1) {
    const float balance = m0 * w0 + m1 * w1;
    return (balance <= 0.0f) ? 0.0f : std::max(0.0f, m0 * w0) / balance;
}

/// `diReservoirStream` 的镜像（= 规格 §4.3 的 `Stream`；**不拷 canonicalWeight**）。
struct DiStreamResult {
    DiResSpec r{};
    bool selected = false;
};

DiStreamResult cpuDiStream(const DiResSpec& base, const DiResSpec& inc, float random,
    float targetPdf, float sampleNormalization, float sampleM) {
    DiResSpec r = base;
    const float risWeight = targetPdf * sampleNormalization;
    r.M += sampleM;
    r.weightSum += risWeight;
    const bool selected = random * r.weightSum < risWeight;
    if (selected) {
        r.lightIndex = inc.lightIndex;
        r.u = inc.u;
        r.v = inc.v;
        r.targetPdf = targetPdf;
        r.visX = inc.visX;
        r.visY = inc.visY;
        r.visZ = inc.visZ;
        r.distX = inc.distX;
        r.distY = inc.distY;
        r.age = inc.age;
        // canonicalWeight 刻意不拷。
    }
    return {r, selected};
}

/// `diReservoirStreamNeighborWithPairwiseMIS` 的镜像。
DiStreamResult cpuDiStreamNeighborWithPairwiseMIS(const DiResSpec& state, float random,
    const DiResSpec& neighbor, float nn, float nc, float cn, float cc, uint32_t numSpatial,
    float canonicalM) {
    const float weightedNeighborM = neighbor.M * static_cast<float>(numSpatial);
    const float w0 = cpuDiPairwiseMisWeight(nn, nc, weightedNeighborM, canonicalM);
    const float w1 = cpuDiPairwiseMisWeight(cn, cc, weightedNeighborM, canonicalM);
    const float m = neighbor.M * std::min(cpuDiMFactor(nn, nc), cpuDiMFactor(cn, cc));
    DiResSpec r = state;
    r.canonicalWeight += (1.0f - w1);
    return cpuDiStream(r, neighbor, random, nc, neighbor.weightSum * w0, m);
}

/// `diReservoirStreamCanonicalWithPairwiseStep` 的镜像。
DiStreamResult cpuDiStreamCanonicalWithPairwiseStep(const DiResSpec& state, float random,
    const DiResSpec& canonical) {
    return cpuDiStream(state, canonical, random, canonical.targetPdf,
        canonical.weightSum * state.canonicalWeight, canonical.M);
}

/// `diReservoirFinalizePairwise` 的镜像。
DiResSpec cpuDiFinalizePairwise(DiResSpec r, uint32_t validSpatialSamples) {
    r.weightSum = r.weightSum
        / std::max(r.targetPdf * static_cast<float>(std::max(1u, validSpatialSamples)), 1e-6f);
    return r;
}

/// `diReservoirEncode` 的观测分量（op21 的 pack 子模式逐个交回；按 §2.4 的通道表手算）。
struct DiPackedBits {
    float weightSum = 0.0f;         ///< res0.x（asuint 往返无损）
    float targetPdf = 0.0f;         ///< res0.y
    uint32_t lightIndex = 0;        ///< res0.z（纯下标）
    uint32_t lightIndexHighBit = 0; ///< res0.z 的 bit31：**必须恒 0**（没有有效位）
    uint32_t uvLow = 0;             ///< res0.w 低半（u）
    uint32_t uvHigh = 0;            ///< res0.w 高半（v）
    uint32_t visR = 0;              ///< res1.x bits 0..7（8-bit）
    uint32_t visG = 0;              ///< res1.x bits 8..15
    uint32_t visB = 0;              ///< res1.x bits 16..23
    uint32_t M = 0;                 ///< res1.y（uint32，不压位）
    int32_t distX = 0;              ///< res1.z 低半（int16）
    int32_t distY = 0;              ///< res1.z 高半（int16）
    uint32_t age = 0;               ///< res1.w（uint32，不压位）
    bool valid = false;             ///< 解码后**现算**的判据（不是位）
};

DiPackedBits cpuDiPackBits(const DiResSpec& r) {
    DiPackedBits b;
    b.weightSum = r.weightSum;
    b.targetPdf = r.targetPdf;
    b.lightIndex = r.lightIndex;  // 纯下标：不掩码、不塞位
    b.lightIndexHighBit = (r.lightIndex >> 31) & 1u;
    b.uvLow = static_cast<uint32_t>(std::clamp(r.u, 0.0f, 1.0f) * 65535.0f);
    b.uvHigh = static_cast<uint32_t>(std::clamp(r.v, 0.0f, 1.0f) * 65535.0f);
    b.visR = cpuDiVisibilityToByte(r.visX);
    b.visG = cpuDiVisibilityToByte(r.visY);
    b.visB = cpuDiVisibilityToByte(r.visZ);
    b.M = static_cast<uint32_t>(r.M);  // 候选数：不压 14 位（pairwise 的小数按截断，与 shader 同）
    b.distX = std::clamp(r.distX, -kDiSpatialDistanceHalf - 1, kDiSpatialDistanceHalf);
    b.distY = std::clamp(r.distY, -kDiSpatialDistanceHalf - 1, kDiSpatialDistanceHalf);
    b.age = r.age;  // 不压 8 位
    // 有效性四条里的前三条（上界那条在 shader 侧吃 maxLights，本测试用 kDiTestMaxLights）。
    b.valid = r.M > 0.0f && r.targetPdf > 0.0f && r.weightSum > 0.0f
        && r.lightIndex < kDiTestMaxLights;
    return b;
}

/// `diReservoirDecode` 的期望：由**手工给的字面分量**解回语义。
struct DiUnpackInput {
    uint32_t uvLow = 0;
    uint32_t uvHigh = 0;
    uint32_t lightIndex = 0;
    float weightSum = 0.0f;
    float targetPdf = 0.0f;
    uint32_t visR = 0;
    uint32_t visG = 0;
    uint32_t visB = 0;
    uint32_t M = 0;
    int32_t distX = 0;
    int32_t distY = 0;
    uint32_t age = 0;
};

DiResSpec cpuDiUnpack(const DiUnpackInput& in) {
    DiResSpec r;
    r.lightIndex = in.lightIndex;  // 纯下标：解码不做掩码（没有有效位可剥）
    r.u = static_cast<float>(in.uvLow) / 65535.0f;
    r.v = static_cast<float>(in.uvHigh) / 65535.0f;
    r.weightSum = in.weightSum;
    r.targetPdf = in.targetPdf;
    r.M = static_cast<float>(in.M);
    r.visX = cpuDiVisibilityFromByte(in.visR);
    r.visY = cpuDiVisibilityFromByte(in.visG);
    r.visZ = cpuDiVisibilityFromByte(in.visB);
    // 落位是 16 位截断 + int16 符号扩展（输入已在 int16 域内 ⟹ 恒等）。
    r.distX = static_cast<int16_t>(static_cast<uint16_t>(in.distX));
    r.distY = static_cast<int16_t>(static_cast<uint16_t>(in.distY));
    r.age = in.age;
    return r;
}

/// 一个 reservoir 的输入/期望字段（语义与 `restir_gi.slang` 的 struct 同名）。
struct Fields {
    std::array<float, 3> pos{};
    std::array<float, 3> nrm{};
    std::array<float, 3> rad{};
    float pdf = 0.0f;        ///< Make 的**真立体角采样密度** p = cosθ/π（sr⁻¹）；op14 复用为 sky flag；op17 复用为 metallic
    float weightSum = 0.0f;  ///< 覆盖值（Finalize/Pack/Shade 用例）；op14/17 复用为 roughness
    float M = 0.0f;          ///< 覆盖值；op14 复用为 roughness
    float age = 0.0f;        ///< 覆盖值
    /// 输入槽 [30]（此前恒 0 的"保留"格）。op14 拿它装 albedo 的 z 分量。
    /// ⚠ 槽 [29] 已经是 `weightSum`（op16 拿它装 depthThreshold），所以 op14 的 albedo
    ///   拆成 `b.pdf` = x、`b.weightSum` = y、本字段 = z —— 协议写在测试 shader 文件头。
    float reserved30 = 0.0f;
};

/// 一个设备端 case（输入 + 期望输出）。
struct Case {
    std::string name;
    uint32_t op = kOpMake;
    float random = 0.0f;
    float targetPdf = 0.0f;
    float selectedTargetPdf = 0.0f;
    float numerator = 0.0f;
    float denominator = 0.0f;
    Fields a{};
    Fields b{};
    std::array<float, kOutFloats> expected{};
    /// `expectNear` 的成对容差。默认 = 逐位口径（既有用例的强度不变）；
    /// op19（12-bit 量化）单独放宽到 1/4095 量级 —— 量化是设计的一部分，不是误差预算。
    double relTol = 1e-5;
    double absTol = 1e-6;
};

void putVec3(std::array<float, kInFloats>& v, uint32_t at, const std::array<float, 3>& x) {
    v[at + 0] = x[0];
    v[at + 1] = x[1];
    v[at + 2] = x[2];
}

/// Case → 测试 shader 的 32 槽输入（槽位表 → `tests/shaders/restir_gi_algebra.comp.slang`）。
std::array<float, kInFloats> encode(const Case& c) {
    std::array<float, kInFloats> v{};
    v[0] = static_cast<float>(c.op);
    v[1] = c.random;
    v[2] = c.targetPdf;
    v[3] = c.selectedTargetPdf;
    v[4] = c.numerator;
    v[5] = c.denominator;
    putVec3(v, 6, c.a.pos);
    putVec3(v, 9, c.a.nrm);
    putVec3(v, 12, c.a.rad);
    v[15] = c.a.pdf;
    v[16] = c.a.weightSum;
    v[17] = c.a.M;
    v[18] = c.a.age;
    putVec3(v, 19, c.b.pos);
    putVec3(v, 22, c.b.nrm);
    putVec3(v, 25, c.b.rad);
    v[28] = c.b.pdf;
    v[29] = c.b.weightSum;  // op16 复用为 depthThreshold；op14 复用为 albedo.y；其余 op 默认 0
    v[30] = c.b.reserved30;  // op14 复用为 albedo.z；其余 op 恒 0
    // [31] 保留：显式留在 0（std::array 值初始化已经保证，这里写出来是给读者看的）。
    v[31] = 0.0f;
    return v;
}

std::array<float, kOutFloats> packExpected(const Fields& f, bool valid) {
    const float shadeR = f.rad[0] * f.weightSum;
    const float shadeG = f.rad[1] * f.weightSum;
    const float shadeB = f.rad[2] * f.weightSum;
    return {f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M,
        f.rad[0], f.rad[1], f.rad[2], f.age,
        shadeR, shadeG, shadeB, valid ? 1.0f : 0.0f};
}

/// Unpack 用例的**手工展开**输出（语义字段顺序，不是 pack 回去）。
std::array<float, kOutFloats> unpackExpected(const Fields& f, bool valid) {
    const float shadeR = f.rad[0] * f.weightSum;
    const float shadeG = f.rad[1] * f.weightSum;
    const float shadeB = f.rad[2] * f.weightSum;
    return {f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M,
        f.rad[0], f.rad[1], f.rad[2], f.age,
        shadeR, shadeG, shadeB, valid ? 1.0f : 0.0f};
}

/// `restirGiMake` 的期望值（独立闭式：`weightSum = pdf>0 ? 1/pdf : 0`，M=1，age=0）。
Fields makeFields(const std::array<float, 3>& pos, const std::array<float, 3>& nrm,
    const std::array<float, 3>& rad, float pdf) {
    Fields f;
    f.pos = pos;
    f.nrm = nrm;
    f.rad = rad;
    f.pdf = pdf;
    f.weightSum = pdf > 0.0f ? 1.0f / pdf : 0.0f;
    f.M = 1.0f;
    f.age = 0.0f;
    return f;
}

/**
 * 5 个 case 一次 dispatch 的脚手架（输入/输出都用 R32_SFLOAT storage image）。
 * @return 逐 case×16 的输出 float（行紧凑）
 */
std::vector<float> runCases(const std::vector<Case>& cases) {
    REQUIRE_MESSAGE(!cases.empty(), "runCases 收到空 case 集（哨兵断言会恒真）");
    const Fixture fx;
    const uint32_t n = static_cast<uint32_t>(cases.size());

    // ── 输入：32 float/case，按槽位表铺成一列 ─────────────────────────────────
    std::vector<float> input(static_cast<size_t>(n) * kInFloats);
    for (uint32_t i = 0; i < n; ++i) {
        const auto encoded = encode(cases[i]);
        std::memcpy(input.data() + static_cast<size_t>(i) * kInFloats, encoded.data(),
            kInFloats * sizeof(float));
    }
    const auto inBytes = [&] {
        std::vector<uint8_t> bytes(input.size() * sizeof(float));
        std::memcpy(bytes.data(), input.data(), bytes.size());
        return bytes;
    }();

    // ── 输出：先铺哨兵（判据 ⓪：回读自证，然后才 dispatch）────────────────────
    std::vector<float> sentinel(static_cast<size_t>(n) * kOutFloats, kSentinel);
    const auto outBytes = [&] {
        std::vector<uint8_t> bytes(sentinel.size() * sizeof(float));
        std::memcpy(bytes.data(), sentinel.data(), bytes.size());
        return bytes;
    }();

    auto inImg = makeImage(fx, vk::Format::eR32Sfloat, n * kInFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    auto outImg = makeImage(fx, vk::Format::eR32Sfloat, n * kOutFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    writeImage(fx, inImg, inBytes);
    writeImage(fx, outImg, outBytes);

    // 判据 ⓪ 的前半：哨兵必须与**每一个**期望值都不同。只做“回读确认铺上了”不够——
    // 若哨兵恰好等于某个期望值，那个槽位即使 compute 从没写过也会绿（M8 的机器判据）。
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t slot = 0; slot < kOutFloats; ++slot)
            REQUIRE_MESSAGE(cases[i].expected[slot] != kSentinel,
                "case[" << i << "] " << cases[i].name << " 的期望槽 " << slot
                        << " 与哨兵同值（" << kSentinel << "）⟹ 该槽的“未写”锚点会静默失效");

    const auto primedBytes = readImage(fx, outImg);
    REQUIRE(primedBytes.size() == outBytes.size());
    for (size_t i = 0; i < sentinel.size(); ++i) {
        float got = 0.0f;
        std::memcpy(&got, primedBytes.data() + i * sizeof(float), sizeof(float));
        REQUIRE_MESSAGE(got == kSentinel,
            "哨兵未生效：输出槽 " << i << " 读到 " << got << "（应为 " << kSentinel
                                 << "）⟹「compute 从未写目标」锚点会静默失效");
    }

    // ── 视图 / 描述符（⚠️ 老式 pool + set：测试侧例外，引擎侧零 pool，见 mip 测试文件头）──
    vk::ImageViewCreateInfo vi{};
    vi.image = *inImg.image;
    vi.viewType = vk::ImageViewType::e2D;
    vi.format = vk::Format::eR32Sfloat;
    vi.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const vk::raii::ImageView inView(fx.device(), vi);
    vi.image = *outImg.image;
    const vk::raii::ImageView outView(fx.device(), vi);

    const std::array<vk::DescriptorSetLayoutBinding, 2> bindings{{
        {0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
    }};
    vk::DescriptorSetLayoutCreateInfo li{};
    li.setBindings(bindings);
    const vk::raii::DescriptorSetLayout dsLayout(fx.device(), li);
    const std::array<vk::DescriptorPoolSize, 1> poolSizes{
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 2}};
    vk::DescriptorPoolCreateInfo pi{};
    pi.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
    pi.setPoolSizes(poolSizes);
    pi.setMaxSets(1);
    const vk::raii::DescriptorPool pool(fx.device(), pi);
    vk::DescriptorSetAllocateInfo sai{};
    sai.descriptorPool = *pool;
    sai.descriptorSetCount = 1;
    sai.pSetLayouts = &*dsLayout;
    const auto sets = fx.device().allocateDescriptorSets(sai);
    REQUIRE(sets.size() == 1);

    const std::array<vk::DescriptorImageInfo, 2> imgInfos{{
        {{}, *inView, vk::ImageLayout::eGeneral},
        {{}, *outView, vk::ImageLayout::eGeneral},
    }};
    std::array<vk::WriteDescriptorSet, 2> writes{};
    for (uint32_t i = 0; i < 2u; ++i) {
        writes[i].dstSet = *sets[0];
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = vk::DescriptorType::eStorageImage;
        writes[i].pImageInfo = &imgInfos[i];
    }
    fx.device().updateDescriptorSets(writes, {});

    vk::PipelineLayoutCreateInfo plci{};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &*dsLayout;
    const vk::raii::PipelineLayout pipeLayout(fx.device(), plci);

    // 测试侧产物目录（tests/CMakeLists.txt 的 compile_slang_imports；缺失 = 响亮失败）
    std::ifstream f(RGL_TEST_SHADER_DIR "/restir_gi_algebra.comp.spv", std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 restir_gi_algebra.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
    std::vector<char> spvBytes(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(spvBytes.data(), static_cast<std::streamsize>(spvBytes.size()));
    vk::ShaderModuleCreateInfo mi{};
    const std::vector<uint32_t> code(
        reinterpret_cast<const uint32_t*>(spvBytes.data()),
        reinterpret_cast<const uint32_t*>(spvBytes.data()) + spvBytes.size() / 4);
    mi.setCode(code);  // ArrayProxyNoTemporaries：必须具名左值
    const vk::raii::ShaderModule mod(fx.device(), mi);

    vk::PipelineShaderStageCreateInfo st{};
    st.stage = vk::ShaderStageFlagBits::eCompute;
    st.module = *mod;
    st.pName = "main";
    vk::ComputePipelineCreateInfo ci{};
    ci.stage = st;
    ci.layout = *pipeLayout;
    const vk::raii::Pipeline pipe(fx.device(), nullptr, ci);

    const auto imageBarrier = [](const vk::raii::Image& image, vk::PipelineStageFlags2 srcStage,
                                  vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage,
                                  vk::AccessFlags2 dstAccess) {
        vk::ImageMemoryBarrier2 b{};
        b.srcStageMask = srcStage;
        b.srcAccessMask = srcAccess;
        b.dstStageMask = dstStage;
        b.dstAccessMask = dstAccess;
        b.oldLayout = vk::ImageLayout::eGeneral;
        b.newLayout = vk::ImageLayout::eGeneral;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = *image;
        b.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
        return b;
    };

    fx.submitAndWait([&](vk::raii::CommandBuffer& cmd) {
        // writeImage 的最后一次写是 transfer；queue.waitIdle 分隔了 submission，但
        // 显式的 src=Transfer/TransferWrite → dst=Compute/StorageRead|Write 仍要录，
        // 否则 syncval 会把“跨 submission 的可见性”当成未定义。
        std::array pre{
            imageBarrier(inImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageRead),
            imageBarrier(outImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageWrite),
        };
        vk::DependencyInfo dep0{};
        dep0.setImageMemoryBarriers(pre);
        cmd.pipelineBarrier2(dep0);

        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pipeLayout, 0, *sets[0], {});
        cmd.dispatch(n, 1, 1);  // [numthreads(1,1,1)]：每个 case 一个线程

        const auto post = imageBarrier(outImg.image, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferRead);
        vk::DependencyInfo dep1{};
        dep1.setImageMemoryBarriers(post);
        cmd.pipelineBarrier2(dep1);
    });

    const auto out = readImage(fx, outImg);  // 内部会从 eGeneral 转进转出
    REQUIRE(out.size() == sentinel.size() * sizeof(float));
    std::vector<float> result(sentinel.size());
    std::memcpy(result.data(), out.data(), out.size());

    // 阳性锚点：一个哨兵都不该留（与逐槽数值判据分开归因）。
    int unwritten = 0;
    for (const float v : result)
        if (v == kSentinel)
            ++unwritten;
    CHECK_MESSAGE(unwritten == 0,
        n << " 个 case 仍有 " << unwritten << " 个输出槽 = 哨兵 ⟹ compute 未写目标"
          << "（dispatch 忘发 / 线程索引算错 / 绑定写错）");

    MESSAGE("设备 " << fx.deviceName() << "，case 数 " << n);
    for (uint32_t i = 0; i < n; ++i) {
        INFO("case[" << i << "] " << cases[i].name);
        for (uint32_t slot = 0; slot < kOutFloats; ++slot) {
            const float got = result[static_cast<size_t>(i) * kOutFloats + slot];
            const float want = cases[i].expected[slot];
            INFO("output slot " << slot);
            CHECK_MESSAGE(got != kSentinel, "该槽仍是哨兵 ⟹ shader 没写它");
            expectNear(static_cast<double>(got), static_cast<double>(want),
                cases[i].relTol, cases[i].absTol);
        }
    }
    return result;
}

// 标准输入（A 与 B 的每个分量都不同；Combine 的两条分支靠 radiance 区分色度）。
constexpr std::array<float, 3> kPosA{1.25f, -2.5f, 3.75f};
constexpr std::array<float, 3> kNrmA{0.0f, 0.6f, 0.8f};
constexpr std::array<float, 3> kRadA{0.25f, 0.5f, 0.75f};
constexpr std::array<float, 3> kPosB{-4.5f, 5.25f, -6.0f};
constexpr std::array<float, 3> kNrmB{0.8f, 0.0f, 0.6f};
constexpr std::array<float, 3> kRadB{1.0f, 0.5f, 0.25f};

}  // namespace

}  // namespace RGL::testing::restir_gi_algebra

TEST_SUITE("gpu") {

using namespace RGL::testing::restir_gi_algebra;

TEST_CASE("restir gi shader 代数：Make 的 pdf 正/零/负三态") {
    std::vector<Case> cases;

    {
        Case c;
        c.name = "Make pdf=0.25 → weightSum=4, M=1, age=0";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 0.25f);
        c.expected = packExpected(c.a, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf=2 → weightSum=0.5";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 2.0f);
        c.expected = packExpected(c.a, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf=0 → weightSum=0（不是 inf/NaN）";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, 0.0f);
        REQUIRE(c.a.weightSum == 0.0f);  // 前提：这条的期望不是“恰好也是 0”的空断言
        c.expected = packExpected(c.a, true);  // M 恒 1 ⟹ isValid 仍为 true
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Make pdf<0 → weightSum=0（负半支同一条守卫）";
        c.op = kOpMake;
        c.a = makeFields(kPosA, kNrmA, kRadA, -1.0f);
        REQUIRE(c.a.weightSum == 0.0f);
        c.expected = packExpected(c.a, true);
        cases.push_back(c);
    }
    {
        // 🔴 **真密度口径**的数值锚：cosθ = 1 ⟹ p = 1/π ⟹ weightSum = π。
        // 上面几档的 pdf 是任意数（Make 的四则与"这个数怎么来的"无关，所以表示无关、数值不变），
        // 而这一档把**现行换算**钉成一个可核对的数：把 `cosToSolidAnglePdf` 撤掉，本档的
        // weightSum 从 π 变成 1（差 3.14 倍）⟹ 本条红。
        // 期望值出处 = 余弦加权半球 PDF 的定义（归一化常数 1/π），不是从 shader 抄的。
        Case c;
        c.name = "Make pdf=1/π（cosθ=1 的真立体角密度）→ weightSum=π";
        c.op = kOpMake;
        constexpr float kPiF = 3.14159265358979323846f;
        c.a = makeFields(kPosA, kNrmA, kRadA, 1.0f / kPiF);
        c.expected = packExpected(c.a, true);
        REQUIRE(c.expected[3] > 3.1f);   // 前提：期望的 weightSum 确实是 π 量级而不是 1
        REQUIRE(c.expected[3] < 3.2f);
        cases.push_back(c);
    }

    // 反向半边：pdf>0 的用例必须给出非零权重，否则“pdf<=0 时归 0”会被读成“Make 永远写 0”。
    REQUIRE(cases[0].expected[3] != 0.0f);
    REQUIRE(cases[1].expected[3] != 0.0f);

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Combine 的选中/不选中两条路径 + 权重累加") {
    // A: pdf=0.25 ⟹ weightSum=4、M=1；B: pdf=0.5 ⟹ weightSum=2、M=1。
    // targetPdf=0.75 ⟹ risWeight = 0.75·2·1 = 1.5；合并后 weightSum = 5.5。
    // 选中阈值 = risWeight/weightSum = 1.5/5.5 ≈ 0.2727 ⟹ random=0.1 必选中、0.9 必不选中。
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);
    const Fields b = makeFields(kPosB, kNrmB, kRadB, 0.5f);
    const float targetPdf = 0.75f;
    const float risWeight = targetPdf * b.weightSum * b.M;
    const float totalWeight = a.weightSum + risWeight;
    const float selectThreshold = risWeight / totalWeight;
    REQUIRE(selectThreshold > 0.2f);
    REQUIRE(selectThreshold < 0.35f);

    std::vector<Case> cases;
    {
        Case c;
        c.name = "Combine random=0.1 → 选中 incoming（字段换成 B）";
        c.op = kOpCombine;
        c.random = 0.1f;
        c.targetPdf = targetPdf;
        c.a = a;
        c.b = b;
        Fields merged = b;
        merged.weightSum = totalWeight;
        merged.M = a.M + b.M;
        merged.age = b.age;
        c.expected = packExpected(merged, true);
        c.expected[15] = 1.0f;  // op1 的第 16 槽 = Combine 的 selected 标志（不是 isValid）
        REQUIRE(c.expected[15] == 1.0f);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Combine random=0.9 → 不选中（字段保留 A，但权重仍累加）";
        c.op = kOpCombine;
        c.random = 0.9f;
        c.targetPdf = targetPdf;
        c.a = a;
        c.b = b;
        Fields merged = a;
        merged.weightSum = totalWeight;
        merged.M = a.M + b.M;
        c.expected = packExpected(merged, true);
        c.expected[15] = 0.0f;  // 未选中也写 0（与 selected 标志对齐）
        REQUIRE(c.expected[15] == 0.0f);
        cases.push_back(c);
    }

    // 前提自证：两条分支的输出色度必须不同，否则“选中/不选中”在数值上不可区分。
    REQUIRE(cases[0].expected[8] != cases[1].expected[8]);
    REQUIRE(cases[0].expected[0] != cases[1].expected[0]);

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Finalize basic / bias-corrected / 零分母") {
    std::vector<Case> cases;
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);

    {
        Case c;
        c.name = "Finalize basic：weightSum=4, M=4, t̂=0.5 → 2";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 4.0f;
        c.a.age = 2.0f;
        c.selectedTargetPdf = 0.5f;
        Fields out = c.a;
        out.weightSum = c.a.weightSum / (c.selectedTargetPdf * c.a.M);
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Finalize basic：weightSum=6, M=3, t̂=2 → 1";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 6.0f;
        c.a.M = 3.0f;
        c.a.age = 1.0f;
        c.selectedTargetPdf = 2.0f;
        Fields out = c.a;
        out.weightSum = c.a.weightSum / (c.selectedTargetPdf * c.a.M);
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Finalize basic：t̂=0 → 0（不是 inf/NaN）";
        c.op = kOpFinalize;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 4.0f;
        c.a.age = 2.0f;
        c.selectedTargetPdf = 0.0f;
        Fields out = c.a;
        out.weightSum = 0.0f;
        c.expected = packExpected(out, true);
        REQUIRE(c.a.weightSum != 0.0f);  // 前提：输入非零，输出归零才有信息量
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "FinalizeBiasCorrected：w=4, num=0.5, den=8 → 0.25";
        c.op = kOpFinalizeBias;
        c.a = a;
        c.a.weightSum = 4.0f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        c.numerator = 0.5f;
        c.denominator = 8.0f;
        Fields out = c.a;
        out.weightSum = (c.a.weightSum * c.numerator) / c.denominator;
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "FinalizeBiasCorrected：den=0 → 0";
        c.op = kOpFinalizeBias;
        c.a = a;
        c.a.weightSum = 3.0f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        c.numerator = 0.5f;
        c.denominator = 0.0f;
        Fields out = c.a;
        out.weightSum = 0.0f;
        c.expected = packExpected(out, true);
        REQUIRE(c.a.weightSum != 0.0f);
        cases.push_back(c);
    }

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Shade / Empty / isValid") {
    std::vector<Case> cases;
    const Fields a = makeFields(kPosA, kNrmA, kRadA, 0.25f);

    {
        Case c;
        c.name = "Shade：radiance·2.5";
        c.op = kOpShade;
        c.a = a;
        c.a.weightSum = 2.5f;
        c.a.M = 2.0f;
        c.a.age = 1.0f;
        Fields out = c.a;
        c.expected = packExpected(out, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Shade：weightSum=0 → 0（反向半边）";
        c.op = kOpShade;
        c.a = a;
        c.a.weightSum = 0.0f;
        c.a.M = 2.0f;
        Fields out = c.a;
        c.expected = packExpected(out, true);
        REQUIRE(cases[0].expected[12] != c.expected[12]);  // 与上一条区分
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Empty：M=0，isValid=false，全零";
        c.op = kOpEmpty;
        c.expected = packExpected(Fields{}, false);
        cases.push_back(c);
    }

    runCases(cases);
}

TEST_CASE("restir gi shader 代数：Pack / Unpack 通道映射（两个方向分别对拍）") {
    // 12 个语义字段**两两不同**：任何通道交换都会让至少一个槽位读到隔壁字段。
    Fields f;
    f.pos = {1.0f, 2.0f, 3.0f};
    f.weightSum = 4.0f;
    f.nrm = {5.0f, 6.0f, 7.0f};
    f.M = 8.0f;
    f.rad = {9.0f, 10.0f, 11.0f};
    f.age = 12.0f;
    // 前提自证：两两不同（否则交换两个同值字段不会被发现）
    const std::array<float, 12> fields{f.pos[0], f.pos[1], f.pos[2], f.weightSum,
        f.nrm[0], f.nrm[1], f.nrm[2], f.M, f.rad[0], f.rad[1], f.rad[2], f.age};
    for (size_t i = 0; i < fields.size(); ++i)
        for (size_t j = i + 1; j < fields.size(); ++j)
            REQUIRE(fields[i] != fields[j]);

    std::vector<Case> cases;
    {
        Case c;
        c.name = "Pack：12 字段 → 三个 float4 的语义槽位";
        c.op = kOpPack;
        c.a = f;
        c.expected = packExpected(f, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Unpack：三个 float4 → 12 字段（手工展开，不经 pack）";
        c.op = kOpUnpack;
        c.a = f;
        c.expected = unpackExpected(f, true);
        cases.push_back(c);
    }
    {
        Case c;
        c.name = "Unpack：M=0 → isValid=false";
        c.op = kOpUnpack;
        c.a = f;
        c.a.M = 0.0f;
        c.expected = unpackExpected(c.a, false);
        REQUIRE(c.expected[15] == 0.0f);
        cases.push_back(c);
    }

    runCases(cases);
}


TEST_CASE("NRD 形状契约：normal/roughness、radiance/hitDist、motion、confidence、demod 往返") {
    // 这组用例只验**语义层**（rtgi_nrd_shape.slang 的纯函数），不验 NRD 的真实 ABI：
    // 真 NRD 的 R10G10B10A2/OCT、YCoCg、归一化 hitDist、两个 descriptor space 是接库时的
    // adapter 细节。这里先把“通道/单位/往返”钉住，后面生产 pass 与测试共用同一份函数。
    std::vector<Case> cases;

    // ① normal + roughness 往返（线性原型；roughness 两两不同才看得出通道交换）
    {
        Case c;
        c.name = "NRD normal/roughness 往返";
        c.op = kOpNrdNormal;
        c.a.pos = {0.267f, 0.535f, 0.802f};
        c.a.pdf = 0.35f;
        Fields out;
        out.pos = c.a.pos;
        out.weightSum = c.a.pdf;
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ② radiance + hitDist 往返：两个 hitDist 档必须让输出不同（证明 .w 真的被读）
    const std::array<float, 3> radiance{0.4f, 0.5f, 0.6f};
    for (const float hitDist : {0.5f, 0.05f}) {
        Case c;
        c.name = std::string{"NRD radiance/hitDist 往返 hitDist="} + std::to_string(hitDist);
        c.op = kOpNrdRadiance;
        c.a.rad = radiance;
        c.a.pdf = hitDist;
        Fields out;
        out.pos = radiance;
        out.weightSum = hitDist;
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ③ motion：像素位移 → UV、viewZ 差；extent 用非方形，防 x/y 写反
    {
        Case c;
        c.name = "NRD motion：像素位移→UV + viewZ 差";
        c.op = kOpNrdMotion;
        c.a.pos = {4.0f, -2.0f, 0.0f};
        c.a.pdf = 5.0f;       // viewZPrev
        c.a.weightSum = 4.5f; // viewZCur
        c.a.M = 1600.0f;      // extentW
        c.a.age = 900.0f;     // extentH
        Fields out;
        out.pos = {4.0f / 1600.0f, -2.0f / 900.0f, 5.0f - 4.5f};
        out.weightSum = 1.0f;  // valid
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ④ confidence 钳制：上界/下界各一条反向半边
    for (const float conf : {1.5f, -0.5f}) {
        Case c;
        c.name = std::string{"NRD confidence 钳制 input="} + std::to_string(conf);
        c.op = kOpNrdConfidence;
        c.a.pdf = conf;
        Fields out;
        out.pos = {conf > 1.0f ? 1.0f : (conf < 0.0f ? 0.0f : conf), 0.0f, 0.0f};
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // ⑤ demodulation 往返：outgoing = L·diffFactor，再除回去必须回到 L
    {
        Case c;
        c.name = "NRD demod：toOutgoing → toIncident 往返";
        c.op = kOpNrdDemod;
        c.a.rad = {0.3f, 0.4f, 0.5f};
        c.a.nrm = {0.2f, 0.3f, 0.4f};
        Fields out;
        out.pos = c.a.rad;
        out.nrm = {0.3f * 0.2f, 0.4f * 0.3f, 0.5f * 0.4f};
        c.expected = packExpected(out, /*valid=*/false);
        cases.push_back(c);
    }

    // 前提自证：两个 hitDist 档的输出必须不同，否则“.w 被读了”这条是空话。
    REQUIRE(cases[1].expected[3] != cases[2].expected[3]);
    // 两个 confidence 档必须不同（1.0 vs 0.0），否则钳制用例对输入不敏感。
    REQUIRE(cases[4].expected[0] != cases[5].expected[0]);

    runCases(cases);
}

// ── op13 / op14：**测度口径**的设备端判据（本刀新增）─────────────────────────────────────
//
// ## 为什么这两条必须在 GPU 上跑
//
// `tests/test_restir_gi.cppm` 是 CPU 副本，它**不会**因为 `restir_gi.slang` 改错而变红。
// 本刀改掉的正是那份文件里的两条语义：
//   · `restirGiJacobian` 退化时 `return 1` → **`return 0`**（0 被 Validate 的 `j < 1/10` 丢弃，
//     对齐规格 §3.2 的 `J` 退化 ⟹ 0 + §3.2 的 `ValidateJacobian`）；
//   · `restirGiTargetPdf` 现在过 `cosToSolidAnglePdf`（真立体角密度 cos/π）。
// 源树对账能钉"写法"，钉不了"算出来的数"。这两条 op 打的是**引擎真模块**编出来的 SPV。
//
// ## 变异红线（哪个变异让我红）
//
//   M12 `restirGiJacobian` 退化改回 `return 1.0` → 「Jacobian 退化」那条红
//       （期望 raw=0 / kept=0 / clamped=0，错版给 1/1/1）。
//   M13 `restirGiValidateJacobian` 的下界从 `1/10` 挪到 `0`（= 0 被放行）→ 同一条红
//       （kept 期望 0 变 1）。**两条函数是一对**，这就是"成对判"的意义。
//   M14 `cosToSolidAnglePdf` 退化成 `return cosTheta` → 「TargetPdf 的测度口径」那条红
//       （[0] 与 [2] 同时差 π 倍；[1] 余弦不动，正好暴露"少除的那个常数"）。
//   M15 `restirGiTargetPdf` 整个漏掉密度（`t = lum(L)`）→ 同一条红（[0] 差一个 p̂ 倍）。
//   M16 `restirGiShouldBoil` 的 `10/s − 9` 写成 `10/s + 9`（阈值 41→59）→ 「沸腾过滤」那条红
//       （41.0001 倍那档期望判沸=1，错版给 0）。
//   M17 同一条判据删掉 `averageNonzeroWeight > 0` 半边 → 同一条红的**第 [2] 槽**
//       （那一槽恒拿 avg=0 调判据，删了 guard 就从 0 变 1，而 [0] 完全不变）。
//       🔴 这一条是 op15 存在的理由：只钉 [0] 的写法对这条半边是瞎的。
//   M18 `restirGiBoilingWeight` 漏乘 `weightSum` → 同一条红的第 [1] 槽（期望 = weightSum 本身，
//       因为 radiance 取 (1,1,1) ⟹ lum = 1；漏乘就恒 1）。
TEST_CASE("restir gi shader 代数：Jacobian 退化返回 0 且被 Validate 丢弃（成对判）") {
    // 几何：两个接收面都法向 +y；样本在 (0,1,0)、样本法向 −y（指向接收面，否则 cos=0 直接退化）。
    // 沿法向平移邻居接收面 δ ⟹ 两个 cos 都是 1、只有 d² 变 ⟹ **J = ((δ+1)/1)²**（解析）。
    struct Row {
        float delta;
        float wantRaw;   // 未钳制 J
        bool kept;
        float wantClamped;
    };
    // δ = 0 ⟹ J=1；δ = 1/2 ⟹ 9/4；δ = −1/4 ⟹ 9/16（三个都在 [1/3,3] 内，不吃钳制）
    // δ = 2 ⟹ 9：在 ±10 内**留**，但被钳到 3（钉"丢弃阈值比钳制范围宽"）
    // δ = 4 ⟹ 25：> 10 ⟹ 丢
    const Row rows[] = {
        {0.0f, 1.0f, true, 1.0f},
        {0.5f, 2.25f, true, 2.25f},
        {-0.25f, 0.5625f, true, 0.5625f},
        {2.0f, 9.0f, true, 3.0f},
        {4.0f, 25.0f, false, 25.0f},   // 丢弃：clamped 那格不被写回（shader 里 return false 前不动 j）
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = "Jacobian delta=" + std::to_string(r.delta);
        c.op = kOpJacobian;
        c.a.pos = {0.0f, 0.0f, 0.0f};                              // 当前接收面
        c.a.nrm = {0.0f, 1.0f, 0.0f};                              // 样本位置
        c.a.rad = {0.0f, -1.0f, 0.0f};                             // 样本法向
        c.b.pos = {0.0f, -r.delta, 0.0f};                           // 旧接收面
        c.expected = scalarExpected(r.wantRaw, r.kept ? 1.0f : 0.0f, r.wantClamped);
        cases.push_back(c);
    }
    // 🔴 退化：旧接收面落在样本的**切平面**上（同高、侧向）⟹ cos_prev = 0 ⟹ 分母为 0。
    // 期望 raw = **0**（本刀改的）、kept = **0**（被丢）、clamped = 0（没被钳，因为直接返回了）。
    // 变异红线 M12：改回 `return 1.0` ⟹ 这三格同时红。
    {
        Case c;
        c.name = "Jacobian 退化（cos_prev = 0）→ 0 且被丢";
        c.op = kOpJacobian;
        c.a.pos = {0.0f, 0.0f, 0.0f};
        c.a.nrm = {0.0f, 1.0f, 0.0f};
        c.a.rad = {0.0f, -1.0f, 0.0f};
        c.b.pos = {-1.0f, 1.0f, 0.0f};
        c.expected = scalarExpected(0.0f, 0.0f, 0.0f);
        // 前提自证：这条的期望**不是**"恰好也是 1"的旧行为，否则 M12 测不出东西。
        REQUIRE(c.expected[0] == 0.0f);
        REQUIRE(c.expected[1] == 0.0f);
        cases.push_back(c);
    }
    // 阳性锚点：上面那些档必须**彼此不同**，否则"kept 恒 1 / raw 恒 0"这类整体失效看不出来。
    REQUIRE(cases[0].expected[0] != cases[1].expected[0]);
    REQUIRE(cases[1].expected[1] != cases[4].expected[1]);
    REQUIRE(cases[2].expected[0] != 1.0f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：TargetPdf = lum(BRDF·L·cos)（标准 BRDF 口径，不含采样密度）") {
    // 期望值出处 = `cpuBrdfTimesNoL`（本文件上面的独立第二实现）+ 定义式
    // `t = luminance(L ⊙ brdfTimesNoL)`。🔴 **不再含 `cos/π`**：2026-11-11 之前这条 op 钉的是
    // B′ 的替身 `lum(L)·cos/π`，那一版 target 与材质无关，金属面与暗墙在重采样眼里一样重要。
    // 接收面固定在原点、法向 +y、视线方向 +y（与样本方向分开取，否则 GGX 的 H 退化）。
    const Vec3f rad{0.731f, 0.214f, 0.556f};
    const Vec3f recvNrm{0.0f, 1.0f, 0.0f};
    const Vec3f recvView{0.371f, 0.812f, 0.449f};  // 不归一：shader 侧也不归一（调用点负责单位化）
    const Vec3f viewUnit = norm3(recvView);

    struct Row {
        Vec3f samplePos;
        Vec3f storedNrm;
        float sky;
        Vec3f albedo;
        float metallic;
        float roughness;
        float wantCos;
    };
    // 四档几何 + 三档材质：前两条与旧口径同几何（cos = 1 / 0.8），材质取**纯漫非灰**；
    // 第三条切向（cos = 0 ⟹ BRDF 早退归零）；第四条天空（方向 = −存储法向）。
    const Row rows[] = {
        {{0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 1.0f},
        {{3.0f, 4.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 0.8f},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 0.0f, {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f, 0.0f},
        {{0.0f, 1.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 1.0f, {0.11f, 0.62f, 0.93f}, 0.85f, 0.12f, 1.0f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = "TargetPdf cos=" + std::to_string(r.wantCos) + (r.sky > 0.5f ? " (sky)" : "");
        c.op = kOpTargetPdf;
        c.a.pos = r.samplePos;
        c.a.nrm = r.storedNrm;
        c.a.rad = rad;
        c.a.pdf = r.sky;
        c.a.weightSum = r.metallic;   // ↔ 槽 [16]
        c.a.M = r.roughness;          // ↔ 槽 [17]
        c.b.pos = {0.0f, 0.0f, 0.0f};
        c.b.nrm = recvNrm;
        c.b.rad = viewUnit;           // ↔ 槽 [25..27] = 接收面视线方向
        c.b.pdf = r.albedo[0];        // ↔ 槽 [28] = albedo.x
        c.b.weightSum = r.albedo[1];  // ↔ 槽 [29] = albedo.y
        c.b.reserved30 = r.albedo[2]; // ↔ 槽 [30] = albedo.z

        // ── 四条期望值，各自独立算 ──
        const Vec3f L = r.sky > 0.5f
            ? Vec3f{-r.storedNrm[0], -r.storedNrm[1], -r.storedNrm[2]}
            : norm3(r.samplePos);  // 接收面在原点
        const float cosTheta = std::max(0.0f, dot3(recvNrm, L));
        const Vec3f b = cpuBrdfTimesNoL(recvNrm, viewUnit, L, r.albedo, r.metallic, r.roughness);
        const float wantP = cosTheta / kPiCpu;
        c.expected = scalarExpected4(lum3(mul3(rad, b)), cosTheta, lum3(b), wantP);
        // 前提自证（阳性锚点的**可分辨性**半边，逐条对应一条变异）：
        //  · [1] 与 [3] 必须分开 ⟹ 否则 M14（`cosToSolidAnglePdf` 撤掉 /π）不可见；
        //  · [0] 必须不等于 `lum(rad)·[3]`（旧 B′ 口径）⟹ 否则"target 忘了换 BRDF"不可见；
        //  · [0] 必须不等于 `lum(rad)` ⟹ 否则"target 整个不看接收面"不可见。
        if (r.wantCos > 0.5f) {
            REQUIRE(std::abs(c.expected[1] - c.expected[3]) > 0.1f);
            REQUIRE(std::abs(c.expected[0] - lum3(rad) * c.expected[3]) > 1e-3f);
            REQUIRE(std::abs(c.expected[0] - lum3(rad)) > 1e-3f);
        }
        cases.push_back(c);
    }
    // 🔴 材质必须真的改变 target：同几何两档、只换 roughness，[0] 与 [2] 都要动。
    // 少了这一对，"BRDF 里把 metallic/roughness 全忽略"（退化成 `lum(L)·cos`）在上面的
    // 逐档期望里**也可能**被 cpuBrdfTimesNoL 的同一处错掩盖 —— 这里判的是两档互不相同。
    {
        Case base;
        base.name = "TargetPdf roughness 敏感性";
        base.op = kOpTargetPdf;
        base.a.pos = {3.0f, 4.0f, 0.0f};
        base.a.nrm = {0.0f, 1.0f, 0.0f};
        base.a.rad = rad;
        base.b.pos = {0.0f, 0.0f, 0.0f};
        base.b.nrm = recvNrm;
        base.b.rad = viewUnit;
        base.b.pdf = 0.72f;
        base.b.weightSum = 0.31f;
        base.b.reserved30 = 0.18f;
        base.a.weightSum = 0.0f;
        const Vec3f L = norm3(base.a.pos);
        auto expectFor = [&](float rough) {
            const Vec3f b = cpuBrdfTimesNoL(recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, rough);
            return lum3(mul3(rad, b));
        };
        const float rough02 = expectFor(0.2f);
        const float rough09 = expectFor(0.9f);
        // 前提自证：两档的期望**必须**不同（否则本条对"材质不进 BRDF"是瞎的）。
        REQUIRE(std::abs(rough02 - rough09) > 1e-3f);
        base.a.M = 0.2f;
        base.expected = scalarExpected4(rough02, 0.8f, lum3(cpuBrdfTimesNoL(
            recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, 0.2f)), 0.8f / kPiCpu);
        cases.push_back(base);
        Case alt = base;
        alt.name = "TargetPdf roughness 敏感性（粗档）";
        alt.a.M = 0.9f;
        alt.expected = scalarExpected4(rough09, 0.8f, lum3(cpuBrdfTimesNoL(
            recvNrm, viewUnit, L, {0.72f, 0.31f, 0.18f}, 0.0f, 0.9f)), 0.8f / kPiCpu);
        cases.push_back(alt);
    }
    runCases(cases);
}

// ── op17：BRDF 单方向闭式（把 `brdfTimesNoL` 从 target 里**单独摘出来**钉）──────────────────
//
// ## 为什么 op14 不够、必须再来一条
//
// op14 交回的 [0] 是 `lum(L ⊙ b)` —— 一个标量。`b` 写错与"L 的乘法写错"在那里混成一个数，
// 归因不了。本条直接交回 float3 的 `b` 本体，于是三类错各有独立红点：
//   M19 忘了乘 NdotL（`return diffuse + specular`）→ 四档全红（差一个 cos 倍）
//   M20 F0 没用 metallic 混（写成常数 0.04）→ 金属那档红，纯漫档**不红**（这就是分档的意义）
//   M21 GGX 的两处 epsilon 丢了 → 掠射/粗糙档红（`d = 0` 时 0/0）
//   M22 NdotL <= 0 没早退 → 背面那档给 NaN/负数而不是 0
// 期望值出处 = `cpuBrdfTimesNoL`（本文件的独立第二实现，见它上面那段）。
TEST_CASE("restir gi shader 代数：BRDF 单方向闭式（NdotL / F0 / GGX / 背面归零）") {
    const Vec3f n{0.0f, 1.0f, 0.0f};
    const Vec3f v{0.0f, 0.928477f, 0.371391f};  // 与 +y 夹 22°，单位向量

    struct Row {
        const char* name;
        Vec3f v;
        Vec3f l;
        Vec3f albedo;
        float metallic;
        float roughness;
    };
    const Row rows[] = {
        // 正对（L = N = V 附近）：GGX 的 D 项吃满，F0 的差别最明显。
        {"正面 纯漫 中粗糙", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 0.0f, 0.5f},
        // 金属档：F0 = albedo，与 M20（F0 不混 metallic）直接对撞。
        {"正面 金属 中粗糙", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 1.0f, 0.5f},
        // 掠射 + 极粗：`d` 接近 0，epsilon 在这一档才承重（M21）。
        {"掠射 纯漫 极粗", {0.0f, 0.928477f, 0.371391f}, {0.906f, 0.4227f, 0.0f},
            {0.72f, 0.31f, 0.18f}, 0.0f, 1.0f},
        // 粗糙度**低于** kMinRoughness：验钳制真的发生在构造点（不钳则 a2 = 0 ⟹ D = 0/0）。
        {"正面 纯漫 粗糙归零", {0.0f, 0.928477f, 0.371391f}, {0.0f, 1.0f, 0.0f},
            {0.11f, 0.62f, 0.93f}, 0.0f, 0.0f},
        // 🔴 背面（L 与 N 反向）：必须整条归零，而不是给负数或 NaN。
        // 这一档故意取 **L = −V**（`{0, −0.928477, −0.371391}` = 上面那个 V 取反）：
        // 它同时踩中两件事 —— `NdotL = −0.928 < 0` 要早退，而**没有早退时**
        // `H = normalize(V + L) = normalize(0)` = NaN。取别的背面方向（例如 `{0,−1,0}`）
        // 只满足第一条，NaN 护栏就变成一条没人走的分支。
        {"背面 归零（NaN 护栏）", {0.0f, 0.928477f, 0.371391f}, {0.0f, -0.928477f, -0.371391f},
            {0.72f, 0.31f, 0.18f}, 0.5f, 0.4f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpBrdfTimesNoL;
        c.a.nrm = n;
        c.b.nrm = r.v;
        c.b.pos = r.l;
        c.a.rad = r.albedo;
        c.a.pdf = r.metallic;
        c.a.weightSum = r.roughness;
        const Vec3f ln = norm3(r.l);
        const Vec3f vn = norm3(r.v);
        const Vec3f want = cpuBrdfTimesNoL(n, vn, ln, r.albedo, r.metallic, r.roughness);
        c.expected = scalarExpected4(want[0], want[1], want[2], dot3(n, ln));
        // 阳性锚点：非背面的三档必须给出**非零**且**互不相同**的 b.x，否则"BRDF 恒 0"
        // 这种整体失效能让上面所有逐档期望恒真。
        if (dot3(n, ln) > 0.0f && std::string(r.name).find("归零") == std::string::npos)
            REQUIRE(want[0] > 0.0f);
        cases.push_back(c);
    }
    // 🔴 反向锚点（M22 的独立红点）：背面那档的期望**必须**恰为 0，而它的 NdotL **必须**为负。
    // 只判"输出 0"会被"实现里也写了早退所以恒 0"糊过去；把 NdotL 一起交回，
    // 就同时钉住了"早退的条件是 NdotL <= 0"而不是"某个别的原因让它为 0"。
    {
        // `back = -v`：既让 `dot(N, L) = -0.928 < 0`（真背面，不是掠射的 0），
        // 又让 `normalize(V + L) = normalize(0)` —— 早退删掉时这一档给 NaN 而不是 0。
        const Vec3f back = norm3(Vec3f{0.0f, -0.928477f, -0.371391f});
        REQUIRE(dot3(n, back) < 0.0f);
        REQUIRE(dot3(v, back) < -0.99f);  // 前提自证：它确实是 V 的反向（NaN 护栏才踩得到）
        REQUIRE(cpuBrdfTimesNoL(n, norm3(v), back, {0.72f, 0.31f, 0.18f}, 0.5f, 0.4f)[0] == 0.0f);
    }
    // 🔴 金属/粗糙的**方向性**判据（不是"互不相同"那么弱）：
    //  · 金属度拉满 ⟹ 漫反射项消失，b 的色度必须**等于 F0 = albedo** 的方向；
    //  · 同一几何下，金属档的 b 与纯漫档的 b **必须**不同（M20 的红点）。
    {
        const Vec3f albedo{0.72f, 0.31f, 0.18f};
        const Vec3f l{0.0f, 1.0f, 0.0f};
        const Vec3f die = cpuBrdfTimesNoL(n, norm3(v), l, albedo, 0.0f, 0.5f);
        const Vec3f metal = cpuBrdfTimesNoL(n, norm3(v), l, albedo, 1.0f, 0.5f);
        REQUIRE(die[0] > 0.0f);
        REQUIRE(metal[0] > 0.0f);
        // 金属面没有漫反射项 ⟹ 逐通道比例应当由 GGX 决定，与 dielectric 的比例**不同**。
        const float ratioDie = die[1] / die[0];
        const float ratioMetal = metal[1] / metal[0];
        REQUIRE(std::abs(ratioDie - ratioMetal) > 1e-3f);
    }
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：材质相似 = 规格 §2.8 的三条判据（三个子判据分别钉）") {
    // 被测 = `restirGiAreMaterialsSimilar` + `restirGiSpecularF0` + `restirGiCompareRelativeDifference`
    // （引擎真模块）。期望值出处 = `cpuAreMaterialsSimilar`（本文件的独立第二实现，按规格契约手写）。
    // 🔴 三条子判据在 op18 里**分别**交回，所以"整体恒真/恒假"与"某一半写反"分得开；
    //    [4..7] 的亮度输出又钉住 `restirGiSpecularF0` 的 `lerp(0.04, albedo, metallic)` 真的算了。
    struct Row {
        const char* name;
        Vec3f albedoA;
        float metallicA;
        float roughnessA;
        Vec3f albedoB;
        float metallicB;
        float roughnessB;
    };
    const Row rows[] = {
        // 1. 两侧材质完全相同 → 全真。
        {"完全相同", {0.5f, 0.4f, 0.3f}, 0.3f, 0.4f, {0.5f, 0.4f, 0.3f}, 0.3f, 0.4f},
        // 2. roughness 0.2 vs 0.8（同 albedo、同 metallic）→ 只有 roughness 假。
        //    |0.2−0.8| = 0.6 > 0.5·0.8 = 0.4
        {"粗糙度 0.2 vs 0.8", {0.5f, 0.4f, 0.3f}, 0.0f, 0.2f, {0.5f, 0.4f, 0.3f}, 0.0f, 0.8f},
        // 3. roughness 0.4 vs 0.6 → 相对差在 0.5 内（|0.2| ≤ 0.5·0.6 = 0.3）→ 全真。
        {"粗糙度 0.4 vs 0.6", {0.5f, 0.4f, 0.3f}, 0.0f, 0.4f, {0.5f, 0.4f, 0.3f}, 0.0f, 0.6f},
        // 4. 同 albedo {1,1,1}、同 roughness、metallic 0 vs 1 → 只有 specularF0 假。
        //    F0 = 0.04 vs 1.0，亮度差 0.96 > 0.25
        {"金属度 0 vs 1（F0 差 0.96）", {1.0f, 1.0f, 1.0f}, 0.0f, 0.4f,
            {1.0f, 1.0f, 1.0f}, 1.0f, 0.4f},
        // 5. albedo {0.2}、同 roughness、metallic 0 vs 1 → specularF0 真。
        //    F0 = 0.04 vs 0.2，亮度差 0.16 ≤ 0.25
        {"金属度 0 vs 1（F0 差 0.16）", {0.2f, 0.2f, 0.2f}, 0.0f, 0.4f,
            {0.2f, 0.2f, 0.2f}, 1.0f, 0.4f},
        // 6. 同 roughness、metallic=0，albedo 亮度 0.1 vs 0.5 → 只有 albedo 假（0.4 > 0.25）。
        {"albedo 亮度 0.1 vs 0.5", {0.1f, 0.1f, 0.1f}, 0.0f, 0.4f,
            {0.5f, 0.5f, 0.5f}, 0.0f, 0.4f},
        // 7. 同 roughness、metallic=0，albedo 亮度 0.1 vs 0.3 → albedo 真（0.2 ≤ 0.25）。
        {"albedo 亮度 0.1 vs 0.3", {0.1f, 0.1f, 0.1f}, 0.0f, 0.4f,
            {0.3f, 0.3f, 0.3f}, 0.0f, 0.4f},
        // 8. 🔴 **标准比亮度，不比逐通道**：{1,0,0} vs {0,0,1}，metallic=0、同 roughness。
        //    亮度 0.2126 vs 0.0722，差 0.1404 ≤ 0.25 ⟹ 相似。旧的逐通道 0.1 近似会拒
        //    （|1−0| > 0.1），这一档就是它回来的回归锚点。
        {"红 vs 蓝（亮度 0.2126 vs 0.0722）", {1.0f, 0.0f, 0.0f}, 0.0f, 0.4f,
            {0.0f, 0.0f, 1.0f}, 0.0f, 0.4f},
    };

    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpMaterialSimilar;
        c.a.rad = r.albedoA;   // 本 op 复用为 albedo
        c.a.pdf = r.metallicA; // 本 op 复用为 metallic
        c.a.weightSum = r.roughnessA;
        c.b.rad = r.albedoB;
        c.b.pdf = r.metallicB;
        c.b.weightSum = r.roughnessB;
        c.expected = materialSimilarExpected(cpuAreMaterialsSimilar(
            r.albedoA, r.metallicA, r.roughnessA, r.albedoB, r.metallicB, r.roughnessB));
        cases.push_back(c);
    }

    // 🔴 阳性锚点 + 可分辨性自证：整体恒真 / 整体恒假都必须在中间档露馅，
    //    且三个子判据**各自**至少出现一次 true 和一次 false。
    REQUIRE(cases[0].expected[0] == 1.0f);   // 至少一条 similar=true
    REQUIRE(cases[1].expected[0] == 0.0f);   // 至少一条 similar=false
    // roughness：case0 真 / case1 假
    REQUIRE(cases[0].expected[1] == 1.0f);
    REQUIRE(cases[1].expected[1] == 0.0f);
    REQUIRE(cases[2].expected[1] == 1.0f);   // 0.4 vs 0.6 在相对差内
    // specularF0：case0 真 / case3 假 / case4 真
    REQUIRE(cases[0].expected[2] == 1.0f);
    REQUIRE(cases[3].expected[2] == 0.0f);
    REQUIRE(cases[4].expected[2] == 1.0f);
    // albedo：case0 真 / case5 假 / case6 真
    REQUIRE(cases[0].expected[3] == 1.0f);
    REQUIRE(cases[5].expected[3] == 0.0f);
    REQUIRE(cases[6].expected[3] == 1.0f);
    // 🔴 case7 的回归锚点自证：旧逐通道近似**确实会拒**这一对，而标准亮度判据收。
    REQUIRE(std::abs(1.0f - 0.0f) > kMaterialAlbedoThreshold);  // 逐通道：拒
    REQUIRE(cases[7].expected[3] == 1.0f);                     // 亮度：收
    REQUIRE(cases[7].expected[0] == 1.0f);
    // [4..7] 的期望必须真的随输入变（否则"只判 bool、F0 helper 根本没被调用"也能全绿）。
    REQUIRE(std::abs(cases[3].expected[4] - 0.04f) < 1e-6f);  // metallic=0 ⟹ F0 = 0.04
    REQUIRE(std::abs(cases[3].expected[5] - 1.0f) < 1e-6f);   // metallic=1、albedo=1 ⟹ F0 = 1
    REQUIRE(std::abs(cases[5].expected[6] - 0.1f) < 1e-6f);
    REQUIRE(std::abs(cases[5].expected[7] - 0.5f) < 1e-6f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：surface2 的 12+12 bit 材质往返（有效/哨兵/金属度/粗糙度边界）") {
    // 被测 = `restirGiPackSurface0/1/2` + `restirGiUnpackSurface` + `restirGiPackMetalRough`
    // 的真设备侧实现（CPU 期望出处 = `cpuSurfaceMaterialRoundtrip`，按通道契约手写）。
    // 🔴 量化是设计的一部分：容差 = 3e-4（> 半格 1.22e-4），不是 1e-5。拿 1e-5 卡会让
    //    "12-bit 打包"这件事本身变成失败原因，那不是被测对象的缺陷。
    struct Row {
        const char* name;
        Vec3f albedo;
        float metallic;
        float roughness;
        bool valid;
    };
    const Row rows[] = {
        {"valid 往返", {0.72f, 0.31f, 0.18f}, 0.6f, 0.42f, true},
        // invalid：packSurface2 写 `-1.0` 哨兵 ⟹ unpack 出 valid=0 与零材质
        // （albedo/metallic 为 0，roughness 经构造点下限 = 0.03）。
        {"invalid 哨兵", {0.9f, 0.8f, 0.7f}, 0.9f, 0.9f, false},
        {"metallic=0", {0.5f, 0.4f, 0.3f}, 0.0f, 0.5f, true},
        {"metallic=1", {0.5f, 0.4f, 0.3f}, 1.0f, 0.5f, true},
        {"roughness=0.03 下限", {0.5f, 0.4f, 0.3f}, 0.2f, 0.03f, true},
        {"roughness=1.0 上限", {0.5f, 0.4f, 0.3f}, 0.2f, 1.0f, true},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpSurfaceMaterial;
        c.a.rad = r.albedo;      // 本 op 复用为 albedo
        c.a.pdf = r.metallic;    // 本 op 复用为 metallic
        c.a.weightSum = r.roughness;
        c.a.M = r.valid ? 1.0f : 0.0f;  // 本 op 复用为 valid
        c.expected = surfaceMaterialExpected(cpuSurfaceMaterialRoundtrip(
            r.albedo, r.metallic, r.roughness, r.valid));
        c.absTol = kPackTolerance;
        cases.push_back(c);
    }
    // 🔴 阳性锚点 + 可分辨性自证：valid/invalid、金属度两端、粗糙度两端各自都有正反两档，
    //    否则"整体恒 0 / 整体恒 1"或"打包通道全错"也能全绿。
    REQUIRE(cases[0].expected[5] == 1.0f);   // 至少一条 valid
    REQUIRE(cases[1].expected[5] == 0.0f);   // 至少一条 invalid
    REQUIRE(cases[1].expected[0] == 0.0f);   // 无效表面的 albedo = 0（哨兵解出来）
    REQUIRE(cases[1].expected[3] == 0.0f);   // 无效表面的 metallic = 0
    REQUIRE(std::abs(cases[1].expected[4] - kMinRoughness) < 1e-6f);  // roughness 下限
    REQUIRE(cases[0].expected[6] == 1.0f);   // 跑到本分支（同一哨兵每一档都写）
    REQUIRE(cases[2].expected[3] == 0.0f);   // metallic=0 档
    REQUIRE(cases[3].expected[3] == 1.0f);   // metallic=1 档
    REQUIRE(std::abs(cases[4].expected[4] - kMinRoughness) < kPackQuantum);  // 0.03 档
    REQUIRE(cases[5].expected[4] == 1.0f);   // 1.0 档逐位可表示
    // 量化误差必须在一格以内（这条把"pack 其实没做 / unpack 直接返回原值"与"量化正常"分开：
    // 前者误差是 0 但通道语义错，后者落在半格；真正的通道错（高低 12 位互换）差 1 量级）。
    REQUIRE(std::abs(cases[0].expected[3] - 0.6f) < 0.5f * kPackQuantum + 1e-6f);
    REQUIRE(std::abs(cases[0].expected[4] - 0.42f) < 0.5f * kPackQuantum + 1e-6f);
    // albedo 不量化：原样回来（与上面量化项形成对照，防止"连 albedo 也被塞进 12-bit"）。
    REQUIRE(cases[0].expected[0] == 0.72f);
    REQUIRE(cases[0].expected[1] == 0.31f);
    REQUIRE(cases[0].expected[2] == 0.18f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：DI 灯采样契约（点光线性衰减 / 方向光远处点 / target 过 BRDF）") {
    // 被测 = `rtgi_di_light.slang` 的三条纯函数（引擎真模块）。期望值出处 =
    // `cpuDiSamplePoint` / `cpuDiSampleDirectional` / `cpuDiTarget`（独立第二实现）。
    // 🔴 Stage 1 只测纯函数；不接图、不读灯 buffer。
    struct Row {
        const char* name;
        CpuDiLight light;
        Vec3f P;
        Vec3f N;
        Vec3f V;
        Vec3f albedo;
        float metallic;
        float roughness;
    };
    const Row rows[] = {
        // 点光：dist=2 / range=10 ⟹ atten = 0.8 ⟹ radiance = 10·0.8 = 8。
        {"点光 range 内", {{0.0f, 2.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光：dist=20 / range=5 ⟹ atten = 0 ⟹ radiance = 0，target 也 0。
        {"点光 range 外", {{0.0f, 20.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 5.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光：dist == range ⟹ max(0, 0) = 0（边界归零，不是负值）。
        {"点光 range 边界", {{0.0f, 5.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 5.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 方向光：position = P + (0,1,0)·1e7，normal = dir（照射向），radiance 原样。
        {"方向光", {{}, {0.0f, -1.0f, 0.0f}, {3.0f, 2.0f, 1.0f}, 0.0f, 0u},
            {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.5f, 0.5f, 0.5f}, 0.0f, 0.5f},
        // target 背面：灯在接收面下方、N 朝上 ⟹ cos = 0 ⟹ target = 0，
        // 而 sample.radiance 仍非零（区分“目标为 0”与“样本为 0”）。
        {"点光背面 target=0", {{0.0f, -2.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
        // 点光距离变化：dist=8 / range=10 ⟹ atten = 0.2（与第 1 档同方向、同 BRDF）。
        {"点光远距离（线性衰减）", {{0.0f, 8.0f, 0.0f}, {}, {10.0f, 10.0f, 10.0f}, 10.0f, 1u},
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
            {0.8f, 0.8f, 0.8f}, 0.0f, 0.5f},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpDiLight;
        c.a.pos = r.light.position;
        c.a.nrm = r.light.direction;
        c.a.rad = r.light.radiance;
        c.a.pdf = r.light.range;
        c.a.weightSum = static_cast<float>(r.light.type);
        c.b.pos = r.P;
        c.b.nrm = r.N;
        c.b.rad = r.V;
        c.b.pdf = r.albedo[0];
        c.b.weightSum = r.albedo[1];
        c.b.reserved30 = r.albedo[2];
        c.a.M = r.metallic;
        c.a.age = r.roughness;
        const CpuDiSample sample = r.light.type == 0u
            ? cpuDiSampleDirectional(r.light, r.P)
            : cpuDiSamplePoint(r.light, r.P);
        const float target = cpuDiTarget(sample, r.P, norm3(r.N), norm3(r.V),
            r.albedo, r.metallic, r.roughness);
        c.expected = diLightExpected(sample, target);
        cases.push_back(c);
    }
    // 🔴 阳性锚点 + 可分辨性：点光/方向光各至少一条非零；range 外与背面各一条 target=0；
    //    所有档 solidAnglePdf 必须是 1（两条都是 delta 光）。
    REQUIRE(cases[0].expected[6] > 0.0f);   // 点光 radiance 非零
    REQUIRE(cases[3].expected[6] > 0.0f);   // 方向光 radiance 非零
    REQUIRE(cases[1].expected[10] == 0.0f); // range 外 target = 0
    REQUIRE(cases[2].expected[10] == 0.0f); // range 边界 target = 0
    REQUIRE(cases[4].expected[6] > 0.0f);   // 背面：样本非零……
    REQUIRE(cases[4].expected[10] == 0.0f); // ……但 target = 0（cos 判据在承重）
    for (const Case& c : cases)
        REQUIRE(c.expected[9] == 1.0f);
    // 方向光的远处点与法向：position = P + (0,1,0)·1e7、normal = dir。
    REQUIRE(std::abs(cases[3].expected[0] - 1.0f) < 1e-3f);
    REQUIRE(std::abs(cases[3].expected[1] - 1.0e7f) < 1.0f);
    REQUIRE(std::abs(cases[3].expected[4] + 1.0f) < 1e-6f);
    // 点光法向指向接收面：灯在 +y，normal = (0,-1,0)。
    REQUIRE(std::abs(cases[0].expected[4] + 1.0f) < 1e-6f);
    // 距离变化必须是**线性衰减**：第 1 档 atten 0.8、第 6 档 0.2 ⟹ target 比 = 4。
    // 若误抄成 flux/d²，这个比会是 16（8²/2²）。这条就是灯模型的回归锚点。
    REQUIRE(cases[0].expected[10] > 0.0f);
    const float ratio = cases[0].expected[10] / cases[5].expected[10];
    REQUIRE(std::abs(ratio - 4.0f) < 1e-3f);
    // [11] = “跑到本分支”的哨兵。
    for (const Case& c : cases)
        REQUIRE(c.expected[11] == 1.0f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：DI reservoir 按规格 §2.4 的通道布局编码 + 可见性复用（**真模块** Stage 4c-2）") {
    // 被测 = `rtgi_di_reservoir.slang` 的 encode/decode/combine/finalize/storeVisibility/
    // reuseVisibility（引擎真模块）。期望值出处 = 上面 `DiResSpec` 一族（按规格 §2.4
    // 的通道表手写，不抄 shader）。
    // 🔴 这一条钉三件事：① 两张 RGBA32_UINT 的通道布局（第一张 = 样本身份与权重、
    //    第二张 = 可见性证据）；② 三个**本仓自己定**的口径——可见性 8 位、M/age/距离不压位、
    //    **没有有效位**（有效性解码后现算）；③ 可见性复用条件（age ∈ (0,4] 且 |dist| < 16）。
    const DiResSpec base{/*lightIndex=*/3u, /*u=*/0.25f, /*v=*/0.75f, /*weightSum=*/2.5f,
        /*M=*/16.0f, /*targetPdf=*/0.4f, /*visX=*/0.0f, /*visY=*/1.0f, /*visZ=*/0.5f,
        /*distX=*/-7, /*distY=*/9, /*age=*/3u};

    const auto setBase = [](Case& c, const DiResSpec& r) {
        c.a.pdf = static_cast<float>(r.lightIndex);
        c.a.pos = {r.u, r.v, 0.0f};
        c.a.weightSum = r.weightSum;
        c.a.M = r.M;
        c.a.nrm = {r.targetPdf, r.visX, r.visY};
        c.a.rad = {static_cast<float>(r.distX), static_cast<float>(r.distY), r.visZ};
        c.a.age = static_cast<float>(r.age);
    };
    const auto setIncoming = [](Case& c, const DiResSpec& r) {
        c.b.pdf = static_cast<float>(r.lightIndex);
        c.b.pos = {r.u, r.v, r.M};
        c.b.weightSum = r.weightSum;
        c.b.nrm = {r.targetPdf, r.visX, r.visY};
        c.b.rad = {r.visZ, static_cast<float>(r.distX), static_cast<float>(r.distY)};
        c.b.reserved30 = static_cast<float>(r.age);
    };
    // pack 子模式的期望向量（槽序见测试 shader 文件头 op21）：重量 / 目标密度落在第一张的
    // x、y（无损位），样本身份落在 z、w，证据落在第二张。
    const auto packExpected = [](const DiPackedBits& b) {
        return std::array<float, kOutFloats>{static_cast<float>(b.lightIndex),
            static_cast<float>(b.lightIndexHighBit), static_cast<float>(b.uvLow),
            static_cast<float>(b.uvHigh), b.weightSum, b.targetPdf, static_cast<float>(b.visR),
            static_cast<float>(b.visG), static_cast<float>(b.visB), static_cast<float>(b.M),
            static_cast<float>(b.distX), static_cast<float>(b.distY),
            static_cast<float>(b.age), 1.0f, b.valid ? 1.0f : 0.0f, 1.0f};
    };

    std::vector<Case> cases;
    // ── sub 0：pack 的通道布局（C++ 按 §2.4 的通道表独立算）──
    {
        // ① 常规槽：可见性 (0, 1, 0.5) 的 8-bit 量化值 = (0, 255, 127)。
        Case c;
        c.name = "pack 通道布局（vis 8-bit / 灯下标无有效位）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, base);
        const DiPackedBits b = cpuDiPackBits(base);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    {
        // ② **不压位**：M 20000（旧 14 位口径会变 16383）、age 1000（旧 8 位口径变 255）、
        //    屏幕距离 −300 / +300（旧 8 位口径钳到 ±127）。
        DiResSpec wide = base;
        wide.M = 20000.0f;
        wide.age = 1000u;
        wide.distX = -300;
        wide.distY = 300;
        Case c;
        c.name = "pack 不压位（M/age/距离都按 32 位或 int16）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, wide);
        const DiPackedBits b = cpuDiPackBits(wide);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    {
        // ③ 被 kill 的 reservoir（weightSum = 0 = `StoreVisibility(discard=true)` 的形态）：
        //    有效性是**现算**的判据 ⟹ [14] = 0（旧布局靠一枚 valid 位，那种写法已删除）。
        DiResSpec killed = base;
        killed.weightSum = 0.0f;
        Case c;
        c.name = "pack 现算有效性（weightSum=0 ⟹ 无效）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPack);
        setBase(c, killed);
        const DiPackedBits b = cpuDiPackBits(killed);
        c.expected = packExpected(b);
        cases.push_back(c);
    }
    // ── sub 1：unpack（手工组装两张字）──
    {
        const DiUnpackInput in{/*uvLow=*/0x1234u, /*uvHigh=*/0xABCDu, /*lightIndex=*/5u,
            /*weightSum=*/1.25f, /*targetPdf=*/0.5f, /*visR=*/255u, /*visG=*/0u,
            /*visB=*/68u, /*M=*/400u, /*distX=*/-300, /*distY=*/1000, /*age=*/200u};
        const DiResSpec u = cpuDiUnpack(in);
        Case c;
        c.name = "unpack（int16 符号扩展 + 8-bit 可见性 + uint32 M/age）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResUnpack);
        c.a.pos = {static_cast<float>(in.uvLow), static_cast<float>(in.uvHigh),
            static_cast<float>(in.lightIndex)};
        c.a.nrm = {in.weightSum, in.targetPdf, static_cast<float>(in.visR)};
        c.a.rad = {static_cast<float>(in.visG), static_cast<float>(in.visB),
            static_cast<float>(in.M)};
        c.a.pdf = static_cast<float>(in.distX);
        c.a.weightSum = static_cast<float>(in.distY);
        c.a.M = static_cast<float>(in.age);
        // 旧协议的 validBit 槽不再被解码消费（有效性不是位），但仍要写（哨兵要求）。
        c.a.age = 0.0f;
        c.expected = {static_cast<float>(u.lightIndex), u.u, u.v, u.weightSum, u.M, u.targetPdf,
            u.visX, u.visY, u.visZ, static_cast<float>(u.distX), static_cast<float>(u.distY),
            static_cast<float>(u.age), 1.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 2：combine 不选中 / 选中（可见性三件套拷贝）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, 0.0f, 0.0f, /*weightSum=*/0.05f, /*M=*/1.0f,
            /*targetPdf=*/9.0f, /*visX=*/1.0f, /*visY=*/0.0f, /*visZ=*/0.0f, /*distX=*/2,
            /*distY=*/3, /*age=*/7u};
        const auto [r, selected] = cpuDiCombine(base, inc, 0.99f, 0.01f);
        Case c;
        c.name = "combine 不选中（M/weightSum 累加，可见性不动）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResCombine);
        c.random = 0.99f;
        c.targetPdf = 0.01f;
        setBase(c, base);
        setIncoming(c, inc);
        c.expected = {static_cast<float>(r.lightIndex), r.weightSum, r.M, r.targetPdf,
            static_cast<float>(r.distX), static_cast<float>(r.distY), static_cast<float>(r.age),
            r.visX, r.visY, r.visZ, selected ? 1.0f : 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f, /*weightSum=*/1.5f,
            /*M=*/8.0f, /*targetPdf=*/2.0f, /*visX=*/1.0f, /*visY=*/0.0f, /*visZ=*/0.0f,
            /*distX=*/4, /*distY=*/-5, /*age=*/7u};
        const auto [r, selected] = cpuDiCombine(base, inc, 0.0f, 3.5f);
        Case c;
        c.name = "combine 选中（可见性/距离/年龄一起拷）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResCombine);
        c.random = 0.0f;
        c.targetPdf = 3.5f;
        setBase(c, base);
        setIncoming(c, inc);
        c.expected = {static_cast<float>(r.lightIndex), r.weightSum, r.M, r.targetPdf,
            static_cast<float>(r.distX), static_cast<float>(r.distY), static_cast<float>(r.age),
            r.visX, r.visY, r.visZ, selected ? 1.0f : 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 3：朴素 finalize ──
    {
        const DiResSpec r = cpuDiFinalize(base);
        Case c;
        c.name = "finalize 闭式";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResFinalize);
        setBase(c, base);
        c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    // ── sub 4：spatial 自证（同一 finalized reservoir 合并两次 → weightSum 回到原值、M 翻倍）──
    {
        const DiResSpec r = cpuDiSpatialSame(base);
        Case c;
        c.name = "spatial 自证：同一 finalized reservoir 合并两次";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResSpatialSame);
        setBase(c, base);
        c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        REQUIRE(std::abs(r.weightSum - base.weightSum) < 1e-5f);
        REQUIRE(std::abs(r.M - 2.0f * base.M) < 1e-5f);
        cases.push_back(c);
    }
    // ── sub 5：storeVisibility（量化 + 清零 + discard 两档）──
    const auto addStoreCase = [&](const char* name, float vx, float vy, float vz, bool discard) {
        const DiResSpec r = cpuDiStoreVisibility(base, vx, vy, vz, discard);
        Case c;
        c.name = name;
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResStoreVisibility);
        setBase(c, base);
        c.b.rad = {vx, vy, vz};
        c.b.pdf = discard ? 1.0f : 0.0f;
        c.expected = {r.visX, r.visY, r.visZ, static_cast<float>(r.distX),
            static_cast<float>(r.distY), static_cast<float>(r.age), r.weightSum,
            static_cast<float>(r.lightIndex), r.M, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    };
    addStoreCase("store 可见性（0/1/0.5 量化，age/dist 归零）", 0.0f, 1.0f, 0.5f, false);
    addStoreCase("store 全 0 + discard（kill 样本、保留 M）", 0.0f, 0.0f, 0.0f, true);
    addStoreCase("store 全 0 + 不 discard（样本保留）", 0.0f, 0.0f, 0.0f, false);
    // ── sub 6：reuse 条件边界 ──
    const auto addReuseCase = [&](const char* name, uint32_t age, int32_t dx, int32_t dy,
                                  uint32_t maxAge, float maxDist) {
        DiResSpec r = base;
        r.age = age;
        r.distX = dx;
        r.distY = dy;
        const auto [out, ok] = cpuDiReuseVisibility(r, maxAge, maxDist);
        Case c;
        c.name = name;
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResReuseVisibility);
        c.random = static_cast<float>(maxAge);
        c.targetPdf = maxDist;
        setBase(c, r);
        c.expected = {ok ? 1.0f : 0.0f, out.visX, out.visY, out.visZ, 1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    };
    addReuseCase("reuse age=0 拒", 0u, 3, 4, 4u, 16.0f);
    addReuseCase("reuse age=1 收", 1u, 3, 4, 4u, 16.0f);
    addReuseCase("reuse age=4 收（上界）", 4u, 3, 4, 4u, 16.0f);
    addReuseCase("reuse age=5 拒（超龄）", 5u, 3, 4, 4u, 16.0f);
    addReuseCase("reuse dist=(9,9) 收（len 12.7 < 16）", 2u, 9, 9, 4u, 16.0f);
    addReuseCase("reuse dist=(16,0) 拒（len 16 不 < 16）", 2u, 16, 0, 4u, 16.0f);
    addReuseCase("reuse 负距离 (符号扩展)", 2u, -9, -9, 4u, 16.0f);
    // ── sub 7：bias-corrected finalize（选中/不选中/piSum=0/pi=0）──
    {
        const float piSum0 = base.targetPdf * base.M + 0.3f * 8.0f;
        const auto addBiasCase = [&](const char* name, float pi, float piSum) {
            const DiResSpec r = cpuDiFinalizeBiasCorrected(base, pi, piSum);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResBiasCorrected);
            c.random = pi;
            c.targetPdf = piSum;
            setBase(c, base);
            c.expected = {r.weightSum, r.M, r.targetPdf, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        };
        addBiasCase("bias-corrected 不选中", base.targetPdf, piSum0);
        addBiasCase("bias-corrected 选中（pi=temporalP）", 0.3f, piSum0);
        addBiasCase("bias-corrected piSum=0", 0.3f, 0.0f);
        addBiasCase("bias-corrected pi=0", 0.0f, piSum0);
    }

    // 🔴 阳性锚点 + 可分辨性（索引按上面 push 顺序）：
    //   [0]=pack 通道布局、[1]=pack 不压位、[2]=pack 现算有效性、[3]=unpack、
    //   [4]=combine 不选中、[5]=combine 选中、[6]=finalize、[7]=spatial、
    //   [8..10]=store、[11..17]=reuse、[18..21]=bias。
    // ── 三条"本仓自己定的口径"各有一条**能真红**的锚点（旧布局的读法写在括号里）──
    REQUIRE(cases[0].expected[1] == 0.0f);    // 灯下标字的 bit31 恒 0：**没有有效位**
                                             // （旧布局对有效 reservoir 恒 1 ⟹ 塞回位就红）
    REQUIRE(cases[0].expected[8] == 127.0f);  // 可见性 **8-bit**：0.5 ⟹ 127（6-bit 口径 31）
    REQUIRE(cases[0].expected[7] == 255.0f);  // 1.0 ⟹ 255（6-bit 口径 63）
    REQUIRE(cases[1].expected[9] == 20000.0f);  // **M 不压 14 位**（旧口径 16383）
    REQUIRE(cases[1].expected[12] == 1000.0f);  // age 不压 8 位（旧口径 255）
    REQUIRE(cases[1].expected[10] == -300.0f);  // 距离 int16（旧口径钳到 −127）
    REQUIRE(cases[1].expected[11] == 300.0f);
    // 有效性 = 解码后**现算**的判据：同一条 pack 路径，[14] 跟着三条判据走（没有位可查）。
    REQUIRE(cases[0].expected[14] == 1.0f);
    REQUIRE(cases[2].expected[14] == 0.0f);   // weightSum=0 ⟹ 无效
    // unpack：int16 符号扩展（−300 / +1000）+ uint32 的 M/age 各自原值回来 + 8-bit 可见性。
    REQUIRE(cases[3].expected[9] == -300.0f);
    REQUIRE(cases[3].expected[10] == 1000.0f);
    REQUIRE(cases[3].expected[4] == 400.0f);  // M
    REQUIRE(cases[3].expected[11] == 200.0f); // age
    REQUIRE(cases[3].expected[6] == 1.0f);    // vis.x = 255/255
    REQUIRE(cases[3].expected[8] == cpuDiVisibilityFromByte(68u));  // vis.z = 68/255
    // combine / finalize / spatial / store / reuse / bias：语义不变（索引比旧表右移一格）。
    REQUIRE(cases[5].expected[10] == 1.0f);  // combine 选中
    REQUIRE(cases[4].expected[10] == 0.0f);  // combine 不选中
    REQUIRE(cases[5].expected[4] == 4.0f);   // 选中 ⟹ dist.x 拷 incoming
    REQUIRE(cases[5].expected[5] == -5.0f);  // dist.y
    REQUIRE(cases[5].expected[6] == 7.0f);   // age
    REQUIRE(cases[5].expected[7] == 1.0f);   // vis.x（incoming）
    REQUIRE(cases[4].expected[4] == -7.0f);  // 不选中 ⟹ dist 保留 base
    REQUIRE(cases[9].expected[7] == 0.0f);   // store+discard: lightIndex=0
    REQUIRE(cases[9].expected[6] == 0.0f);   // store+discard: weightSum=0
    REQUIRE(cases[9].expected[8] == base.M); // …但 M 保留
    REQUIRE(cases[10].expected[7] == static_cast<float>(base.lightIndex));  // 不 discard 保留样本
    REQUIRE(cases[11].expected[0] == 0.0f);  // reuse age=0 拒
    REQUIRE(cases[12].expected[0] == 1.0f);  // reuse age=1 收
    REQUIRE(cases[13].expected[0] == 1.0f);  // reuse age=4 收
    REQUIRE(cases[14].expected[0] == 0.0f);  // reuse age=5 拒
    REQUIRE(cases[15].expected[0] == 1.0f);  // dist 12.7 < 16
    REQUIRE(cases[16].expected[0] == 0.0f);  // dist 16 不 < 16
    REQUIRE(cases[17].expected[0] == 1.0f);  // 负距离符号扩展后 len 仍 12.7
    REQUIRE(cases[17].expected[2] == base.visY);  // 命中交回可见性（vis.y = 1）
    REQUIRE(cases[18].expected[0] > 0.0f);   // bias 不选中
    REQUIRE(cases[19].expected[0] > 0.0f);   // bias 选中
    REQUIRE(std::abs(cases[18].expected[0] - cases[19].expected[0]) > 1e-4f);
    REQUIRE(cases[20].expected[0] == 0.0f);  // piSum=0
    REQUIRE(cases[21].expected[0] == 0.0f);  // pi=0

    // ── sub 8：permutation sampling（4×4 块内双射）──
    // 16 个 rnd 扫一遍固定 pos（双射 + 偏移范围），再验两条标准已知值。
    constexpr int32_t kPermPosX = 5;
    constexpr int32_t kPermPosY = 7;
    std::vector<std::pair<int32_t, int32_t>> permuted;
    for (uint32_t rnd = 0u; rnd < 16u; ++rnd) {
        const auto [mx, my] = cpuDiApplyPermutation(kPermPosX, kPermPosY, rnd);
        permuted.push_back({mx, my});
        Case c;
        c.name = "permutation rnd=" + std::to_string(rnd);
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResPermutation);
        c.random = static_cast<float>(rnd);
        c.a.pos = {static_cast<float>(kPermPosX), static_cast<float>(kPermPosY), 0.0f};
        c.expected = {static_cast<float>(mx), static_cast<float>(my), 1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }
    {
        // 标准已知值：pos=(0,0), rnd=0 → (3,3)；rnd=1 → (1,3)。
        const auto addKnown = [&](uint32_t rnd, int32_t ex, int32_t ey) {
            const auto [mx, my] = cpuDiApplyPermutation(0, 0, rnd);
            REQUIRE(mx == ex);
            REQUIRE(my == ey);
            Case c;
            c.name = "permutation 已知值 pos=(0,0) rnd=" + std::to_string(rnd);
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResPermutation);
            c.random = static_cast<float>(rnd);
            c.a.pos = {0.0f, 0.0f, 0.0f};
            c.expected = {static_cast<float>(mx), static_cast<float>(my), 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        };
        addKnown(0u, 3, 3);
        addKnown(1u, 1, 3);
    }
    // 双射 + 偏移范围（镜像侧断言；每一条 GPU case 又逐值对拍 shader 真模块）。
    {
        std::set<std::pair<int32_t, int32_t>> unique(permuted.begin(), permuted.end());
        REQUIRE(unique.size() == permuted.size());
        for (const auto& [mx, my] : permuted) {
            REQUIRE(std::abs(mx - kPermPosX) <= 3);
            REQUIRE(std::abs(my - kPermPosY) <= 3);
        }
    }
    // ── sub 9：boiling 判据边界 ──
    const auto addBoilCase = [&](const char* name, float weight, float average, float strength,
                                 bool want) {
        // 期望值出处 = 独立镜像；`want` 是对判据的**意图**，两者不一致说明镜像写错。
        const bool got = cpuDiShouldBoil(weight, average, strength);
        REQUIRE(got == want);
        Case c;
        c.name = name;
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResBoiling);
        c.random = weight;
        c.targetPdf = average;
        c.a.pdf = strength;
        c.expected = {got ? 1.0f : 0.0f, weight, average, cpuDiBoilingMultiplier(strength),
            1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    };
    addBoilCase("boiling weight=0 永不沸", 0.0f, 10.0f, 0.2f, false);
    addBoilCase("boiling group 全零 / weight>0 沸", 5.0f, 0.0f, 0.2f, true);
    addBoilCase("boiling weight == 41·avg 不沸", 41.0f, 1.0f, 0.2f, false);
    addBoilCase("boiling weight > 41·avg 沸", 41.5f, 1.0f, 0.2f, true);
    addBoilCase("boiling strength=0 clamp 到 1e-6", 2000.0f, 0.0001f, 0.0f, true);
    addBoilCase("boiling strength=2 clamp 到 1（不沸）", 1.0f, 1.0f, 2.0f, false);
    addBoilCase("boiling strength=2 clamp 到 1（沸）", 2.0f, 1.0f, 2.0f, true);
    // ── sub 10：bias-corrected 同值自证（pi = targetPdf、piSum = targetPdf·M）──
    {
        DiResSpec naive = cpuDiFinalize(base);
        DiResSpec bc = cpuDiFinalizeBiasCorrected(base, base.targetPdf, base.targetPdf * base.M);
        REQUIRE(std::abs(naive.weightSum - bc.weightSum)
            <= 1e-6f * std::max(1.0f, std::abs(naive.weightSum)));
        Case c;
        c.name = "bias 同值自证（与朴素 finalize 相等）";
        c.op = kOpDiReservoir;
        c.selectedTargetPdf = static_cast<float>(kDiResBiasSame);
        setBase(c, base);
        c.expected = {naive.weightSum, bc.weightSum, 1.0f, naive.M, 1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
        cases.push_back(c);
    }

    // ── sub 11：diMFactor（= 规格 §4.3 的 `MFactor`）──
    {
        struct Row {
            const char* name;
            float q0, q1;
        };
        const Row rows[] = {
            {"MFactor q0=0 → 1", 0.0f, 5.0f},
            {"MFactor q1==q0 → 1", 2.0f, 2.0f},
            {"MFactor q1=0 → 0", 2.0f, 0.0f},
            {"MFactor ratio=0.5 → 0.5^8", 2.0f, 1.0f},
            {"MFactor q0<0 → 1", -1.0f, 5.0f},
        };
        for (const Row& row : rows) {
            Case c;
            c.name = row.name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResMFactor);
            c.random = row.q0;
            c.targetPdf = row.q1;
            c.expected = {cpuDiMFactor(row.q0, row.q1), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        }
    }
    // ── sub 12：diPairwiseMisWeight（= 规格 §4.3 的 `Balance`）──
    {
        struct Row {
            const char* name;
            float w0, w1, m0, m1;
        };
        const Row rows[] = {
            {"pairwise balance=0 → 0", 0.0f, 0.0f, 1.0f, 1.0f},
            {"pairwise m0·w0=0 → 0", 1.0f, 0.0f, 0.0f, 1.0f},
            {"pairwise 对称 → 0.5", 1.0f, 1.0f, 1.0f, 1.0f},
            {"pairwise 非对称 (6/7)", 2.0f, 1.0f, 3.0f, 1.0f},
        };
        for (const Row& row : rows) {
            Case c;
            c.name = row.name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResPairwiseWeight);
            c.random = row.w0;
            c.targetPdf = row.w1;
            c.numerator = row.m0;
            c.a.pdf = row.m1;
            c.expected = {cpuDiPairwiseMisWeight(row.w0, row.w1, row.m0, row.m1), 1.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        }
    }
    // ── sub 13：diReservoirStream（选中/不选中，M 用 sampleM，canonicalWeight 不拷）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f,
            /*weightSum=*/1.5f, /*M=*/8.0f, /*targetPdf=*/2.0f, /*visX=*/1.0f,
            /*visY=*/0.0f, /*visZ=*/0.0f, /*distX=*/4, /*distY=*/-5, /*age=*/7u};
        const auto addStream = [&](const char* name, float random, float targetPdf,
                                   float normalization, float sampleM) {
            const auto st = cpuDiStream(base, inc, random, targetPdf, normalization, sampleM);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResStream);
            c.random = random;
            c.targetPdf = targetPdf;
            c.numerator = normalization;
            c.denominator = sampleM;
            setBase(c, base);
            setIncoming(c, inc);
            c.expected = {static_cast<float>(st.r.lightIndex), st.r.weightSum, st.r.M,
                st.r.targetPdf, static_cast<float>(st.r.distX),
                static_cast<float>(st.r.distY), static_cast<float>(st.r.age), st.r.visX,
                st.r.visY, st.r.visZ, st.selected ? 1.0f : 0.0f, st.r.canonicalWeight, 1.0f,
                0.0f, 0.0f, 1.0f};
            cases.push_back(c);
        };
        // 选中：random=0 ⟹ 选中 incoming；M 增 += sampleM(3)，不是 incoming.M(8)。
        addStream("stream 选中（M 用 sampleM）", 0.0f, 3.5f, 1.2f, 3.0f);
        // 不选中：weightSum/M 仍累加，样本属性保留 base。
        addStream("stream 不选中", 0.99f, 0.01f, 0.05f, 1.0f);
        REQUIRE(std::abs(cases[cases.size() - 2].expected[2] - (base.M + 3.0f)) < 1e-6f);
        REQUIRE(cases[cases.size() - 2].expected[10] == 1.0f);
        REQUIRE(cases[cases.size() - 1].expected[10] == 0.0f);
        REQUIRE(cases[cases.size() - 2].expected[11] == 0.0f);  // canonicalWeight 未从 incoming 拷
    }
    // ── sub 14：pairwise 两步序列（canonical + 1 neighbor）──
    {
        const DiResSpec inc{/*lightIndex=*/11u, /*u=*/0.5f, /*v=*/0.25f,
            /*weightSum=*/1.5f, /*M=*/8.0f, /*targetPdf=*/2.0f, /*visX=*/1.0f,
            /*visY=*/0.0f, /*visZ=*/0.0f, /*distX=*/4, /*distY=*/-5, /*age=*/7u};
        const auto addPairwise = [&](const char* name, float nn, float nc, float cn, float cc,
                                     uint32_t numSpatial, float random) {
            DiResSpec state{};
            const auto mid = cpuDiStreamNeighborWithPairwiseMIS(state, random, inc, nn, nc, cn, cc,
                numSpatial, base.M);
            DiResSpec seed = mid.r;
            if (numSpatial == 0u)
                seed.canonicalWeight = 1.0f;
            // 与 shader 同一派生：`frac(random * 0.6180339887 + 0.5)`（< 1 ⟹ frac 即本体）。
            const float secondRandom = random * 0.6180339887f + 0.5f;
            const auto canon = cpuDiStreamCanonicalWithPairwiseStep(seed, secondRandom, base);
            DiResSpec fin = canon.r;
            if (numSpatial == 0u)
                fin.canonicalWeight = seed.canonicalWeight;
            const DiResSpec out = cpuDiFinalizePairwise(fin, numSpatial);
            Case c;
            c.name = name;
            c.op = kOpDiReservoir;
            c.selectedTargetPdf = static_cast<float>(kDiResPairwiseSeq);
            c.random = random;
            c.targetPdf = nn;
            c.numerator = nc;
            c.denominator = cn;
            setBase(c, base);
            setIncoming(c, inc);
            c.a.pos = {cc, static_cast<float>(numSpatial), 0.0f};
            c.expected = {static_cast<float>(out.lightIndex), out.weightSum, out.M, out.targetPdf,
                static_cast<float>(out.distX), static_cast<float>(out.distY),
                static_cast<float>(out.age), out.visX, out.visY, out.visZ, 0.0f,
                out.canonicalWeight, 1.0f, 0.0f, 0.0f, 1.0f};
            cases.push_back(c);
            return out;
        };
        const DiResSpec a = addPairwise("pairwise 两步（canonical + 1 neighbor）", 3.0f, 2.5f,
            1.5f, 0.4f, 1u, 0.3f);
        const DiResSpec b = addPairwise("pairwise 两步（换 nn ⟹ 结果不同）", 30.0f, 2.5f,
            1.5f, 0.4f, 1u, 0.3f);
        // 阳性锚点 + 可分辨性：canonicalWeight 确实被累加；换 nn 结果必须变。
        REQUIRE(a.canonicalWeight > 0.0f);
        REQUIRE(std::abs(a.weightSum - b.weightSum) > 1e-6f);
    }

    for (const Case& c : cases)
        REQUIRE(c.expected[15] == 1.0f);
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：表面匹配 = 规格 §3.2 的线性视深相对差（法向 / 深度 / 零阈值）") {
    // 被测 = `restirGiIsValidNeighbor` + `restirGiCompareRelativeDifference`（引擎真模块）。
    // 期望值出处 = 规格 §3.2 的两条式：
    //   `dot(theirNorm, ourNorm) >= normalThreshold`
    //   `threshold <= 0 || |ref − cand| <= threshold · max(ref, cand)`
    // 🔴 这里钉的是**规格口径**，不是旧的世界距离代理：视深是 view-space z（clip.w），
    //    两帧之间用 `prevViewProj * P` 的 `.w` 作为 expectedPrevLinearDepth。
    constexpr float kNormalThresholdDefault = 0.6f;
    constexpr float kDepthThresholdDefault = 0.1f;

    struct Row {
        const char* name;
        std::array<float, 3> ourNrm;
        std::array<float, 3> theirNrm;
        float ourDepth;
        float theirDepth;
        float normalThreshold;
        float depthThreshold;
        bool wantRelative;
        bool wantValid;
    };
    const Row rows[] = {
        {"法向/深度全同", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        // 不用恰好 0.6 的向量：归一化后的浮点误差会让 `>=` 在边界上随机翻面。
        // 标准是 `>=`，这里取 0.61 明确在阈值之上；边界语义由 `below` 那条反向锚点守。
        {"法向高于阈值（0.61）", {1.0f, 0.0f, 0.0f}, {0.61f, 0.792401f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        {"法向低于阈值", {1.0f, 0.0f, 0.0f}, {0.5f, 0.8660254f, 0.0f}, 10.0f, 10.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, false},
        {"视深在 10% 内", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 10.9f,
            kNormalThresholdDefault, kDepthThresholdDefault, true, true},
        {"视深超 10%", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 12.0f,
            kNormalThresholdDefault, kDepthThresholdDefault, false, false},
        {"零阈值 = 关判据", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 1000.0f,
            kNormalThresholdDefault, 0.0f, true, true},
        {"负阈值 = 关判据", {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, 10.0f, 1000.0f,
            kNormalThresholdDefault, -0.5f, true, true},
    };

    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpValidNeighbor;
        c.a.nrm = r.ourNrm;
        c.b.nrm = r.theirNrm;
        c.a.pdf = r.ourDepth;      // 本 op 复用为 ourDepth
        c.b.pdf = r.theirDepth;    // 本 op 复用为 theirDepth
        c.a.weightSum = r.normalThreshold;
        c.b.weightSum = r.depthThreshold;
        const float dotN = r.ourNrm[0] * r.theirNrm[0] + r.ourNrm[1] * r.theirNrm[1]
            + r.ourNrm[2] * r.theirNrm[2];
        c.expected = scalarExpected(r.wantValid ? 1.0f : 0.0f, r.wantRelative ? 1.0f : 0.0f, dotN);
        cases.push_back(c);
    }
    // 阳性锚点 + 可分辨性自证：all-true / all-false 两种整体失效都必须在中间档露馅。
    REQUIRE(cases[0].expected[0] == 1.0f);
    REQUIRE(cases[2].expected[0] == 0.0f);
    REQUIRE(cases[3].expected[0] == 1.0f);
    REQUIRE(cases[4].expected[0] == 0.0f);
    REQUIRE(cases[3].expected[1] == 1.0f);
    REQUIRE(cases[4].expected[1] == 0.0f);
    REQUIRE(cases[5].expected[1] == 1.0f);  // 零阈值那条 = 标准"恒真"
    REQUIRE(cases[6].expected[1] == 1.0f);  // 负阈值同上
    runCases(cases);
}

TEST_CASE("restir gi shader 代数：沸腾过滤判据（阈值 / 权重口径 / avg>0 半边）") {
    // 🔴 本用例是 `restirGiShouldBoil` + `restirGiBoilingWeight` 这两条**引擎真模块**里纯函数
    // 的唯一设备端判据（CPU 那份镜像在 `tests/test_restir_gi.cppm`，它不会因为 .slang 改错而红
    // —— 那正是本文件存在的理由，见它文件头）。
    // 期望值出处 = 规格 §3.5 的算式 `w > avg · (10/clamp(s,1e-6,1) − 9)`（**严格大于**）+
    // 默认 strength 0.2 ⟹ 41 倍（§3.5 的 `strength = 0.2 ⟹ 阈值 41 倍`）。41 是手推的，不是从 shader 抄的。
    // 输入用 radiance = (1,1,1) ⟹ lum = 1（Rec.709 三系数之和），于是 w **就是** weightSum，
    // 阈值边界可以精确摆位（不需要在期望值里重算一遍亮度）。
    constexpr float kStrength = 0.2f;
    auto lumOnes = [](float w) { return w; };   // radiance=(1,1,1) ⟹ lum = 1（见上面那条）

    struct Row {
        const char* name;
        float w;        // = weightSum（radiance 恒 (1,1,1)）
        float avg;      // 组内非零权重平均
        float strength;
        bool want;
    };
    const Row rows[] = {
        // 阈值边界：判据是**严格大于**，恰好 41 倍必须留（`>=` 的变异在这里红）。
        {"恰 41 倍不清", 41.0f, 1.0f, kStrength, false},
        {"41.0001 倍清", 41.0001f, 1.0f, kStrength, true},
        {"远低于阈值", 0.5f, 1.0f, kStrength, false},
        // avg = 0（整组皆空）⟹ 一条都不清。⚠ 这一档同时被输出 [2] 钉：那一格**恒**拿 avg=0
        // 去调判据，所以"`averageNonzeroWeight > 0` 那半条被删"在这里红（删了它 [2] 从 0 变 1，
        // 而 [0] 完全不变 —— 只钉 [0] 的写法对这条半边是瞎的）。
        {"avg=0 不动", 1e30f, 0.0f, kStrength, false},
        // strength = 1 ⟹ multiplier = 1（最严档：高于平均就清）。
        {"s=1 高于平均就清", 1.0001f, 1.0f, 1.0f, true},
        // clamp 的**上界**：s = 2 不 clamp 会算出 10/2 − 9 = **−4** ⟹ 任何正权重都被清
        // （整条链被清空）。clamp 到 1 之后与 s=1 同档 ⟹ 低于平均的那条必须留。
        {"s=2 被 clamp（低于平均不清）", 0.5f, 1.0f, 2.0f, false},
        // clamp 的**下界**：s = 0 ⟹ 1e-6 ⟹ 阈值 ≈ 1e7 倍 ⟹ 1e6 倍仍然留（"关"不走这条路，
        // 走 push 的 boilingEnabled=0；本条钉的是那个下界真的兜住了除零）。
        {"s=0 被 clamp 到 1e-6", 1e6f, 1.0f, 0.0f, false},
    };
    std::vector<Case> cases;
    for (const Row& r : rows) {
        Case c;
        c.name = r.name;
        c.op = kOpBoiling;
        c.a.rad = {1.0f, 1.0f, 1.0f};
        c.a.weightSum = r.w;
        c.a.pdf = r.avg;        // 本 op 复用为 averageNonzeroWeight
        c.a.M = r.strength;     // 本 op 复用为 strength
        // [0] 判据、[1] 引擎自己算的权重 w、[2] avg 传 0 时的判据（恒 0）、[3] 跑到标记。
        c.expected = scalarExpected(r.want ? 1.0f : 0.0f, lumOnes(r.w), 0.0f);
        cases.push_back(c);
    }
    // 🔴 阳性锚点 + 可分辨性自证（少了这几条，"判据恒 false"这种整体失效也能全绿）：
    //  ① 边界两侧必须**一个 0 一个 1**（否则阈值不在 41 上，或压根没生效）。
    REQUIRE(cases[0].expected[0] == 0.0f);
    REQUIRE(cases[1].expected[0] == 1.0f);
    //  ② 权重那一格必须**非零且随输入变**（否则 `restirGiBoilingWeight` 整个没被调用也测不出）。
    REQUIRE(cases[0].expected[1] == 41.0f);
    REQUIRE(cases[2].expected[1] == 0.5f);
    //  ③ avg=0 那档的 [0] 必须是 0（它就是"删掉 avg>0 半边"的靶）。
    REQUIRE(cases[3].expected[0] == 0.0f);
    REQUIRE(cases[3].expected[1] > 0.0f);   // 权重本身非零 ⟹ [0]=0 只可能来自那条 guard
    runCases(cases);
}

}  // TEST_SUITE("gpu")
