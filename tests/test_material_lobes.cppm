module;
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>  // VK_QUEUE_FAMILY_IGNORED（kdxvk 不含宏）
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_material_lobes —— `MaterialLobes` 光瓣分账（W-A1）的 CPU 镜像/源树契约 +
 * 设备端逐位探针。
 *
 * ## 两层判据，缺一都有洞
 *
 *  ① **CPU 镜像 + 源树契约**（无设备）：C++ 镜像（`kdx/base/material_lobes.cppm`）的闭式用例
 *     （金属/电介质/玻璃/植被/unlit/水）、边界 clamp、水膜 amount=0 零位恒等；
 *     以及 `.slang` 真相源的契约：零 binding / 不 import scene / 只有一个派生点 /
 *     transmissionF0 单一来源 / 消费者阈值没有搬进来 / 枚举逐值对齐。
 *     只有它 = shader 里的公式写错没人知道（镜像自己也可能同错）。
 *  ② **设备端探针**（`TEST_SUITE("gpu")`）：`tests/shaders/material_lobes.comp.slang`
 *     import **真模块** `kdx/shaders/material_lobes.slang`，对每组合成输入算出全部分账字段，
 *     与测试里**独立重写的契约参考实现**逐位对拍。只有它 = 产品 shader 改坏、镜像碰巧没改
 *     照样绿（镜像与 shader 是两份代码）。
 *
 * ## 期望值独立于实现
 *
 * GPU 侧的 `reference()` 是按契约公式（`docs/渲染共享底座_plan.md` §3 /
 * `docs/ssgi_gtao_plan.md` §5）重写的第二实现，**不调用、不 include C++ 镜像**；探针协议
 * （W-A3b 起每 case 25 入 / 21 出）另覆盖 `surfaceModelFromTag` 的越界回落与非有限水膜守卫；
 * 乘法项用 `volatile` 暂存挡住 `-ffp-contract=fast` 的 FMA 收缩（理由同
 * `test_temporal_reprojection.cppm`）。用例向量全是二进制可精确表示的值
 *（t ∈ {0, 0.5, 1}、二进小数 albedo、零吸收 ⟹ `exp(-0)=1`），让 lerp/FMix 的
 * 各种驱动译法给出同一结果；非零吸收的 Beer–Lambert 行为在 CPU 用例里按数学闭式验。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *  M1 shader `diffuseBase` 的 `(1.0 - m)` 改成 `m` → GPU 用例红（实测 21 条断言失败，
 *     首个 = case[0] 的 diffuse 分量，got 0 want 0x3DA3D70A）。
 *  M2 shader 水膜 roughness 的 `lobeLerp(..., a)` 改成丢 `a`（直接取目标）→ GPU 用例
 *     case[9]（amount=0.5）的 slot 6（specRoughness）与 slot 18（canonical roughness）红；
 *     case[8]（amount=1）不变。
 *  M3 C++ 镜像 `specRoughness` 的下限 0.04 改成 0 → CPU 用例红（实测 2 条：
 *     「电介质 / 金属闭式」的 0.02 != 0.04 与「边界 clamp」的 0 != 0.04）。
 *  M4 把 `iorToF0` 的公式抄回 `transmission.slang` → CPU 源树契约红（按构造，未单独实跑）。
 *  M5（W-A3b）`pbr.slang::shadeLight` 的 `lobes.diffuseBase / 3.14159265` 改回
 *     `lobes.diffuseBase * (1.0 - lobes.specBase) / 3.14159265` → 「A3b 消费者接线」源树契约红
 *     （实测：`CHECK( countAll(pbrCode, "lobes.diffuseBase / 3.14159265") == 1 )` 得 `0 == 1`，
 *     1 例失败 / 55 过；还原后同过滤 56/56 绿，源文件 sha256 与变异前逐位相同）。
 *
 * 实测记录（变异 + 还原后基线复跑）→ 交付报告；还原只准 `cp f.bak f`，不许 `git checkout --`。
 * 还原证明：探针 SPV 的 sha256 与变异前逐位相同（`sha256sum -c`），GPU 探针 1046/1046 复绿。
 */

export module test_material_lobes;
import kdxglm;

import kdxstd;
import kdxvk;
import test_support;
import test_device_primitives;
import material_lobes;
import render_mode;
import asset_table;
import rtgi_probe_grid_types_generated;
import scene_forward_types_generated;  // MaterialClass 枚举本体（material_class 不导出它）

using namespace Knodax;

namespace Knodax::testing::material_lobes {

using testing::gpu::Fixture;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

// ── 源树读取（与 test_temporal_reprojection 同款：路径拼空时 ifstream 静默给空串）────
std::string readShader(const std::string& file)
{
    std::ifstream in(std::string(KDX_SHADER_SRC_DIR) + "/" + file);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int countAll(const std::string& text, const std::string& needle)
{
    int n = 0;
    for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1))
        ++n;
    return n;
}

// 判据只看代码，不看散文：契约检查允许注释里解释消费者策略（那正是该写的地方）。
// 行注释与块注释都剥（简单状态机；被测代码里没有含 "//" 的字符串字面量）。
std::string stripComments(const std::string& text)
{
    std::string out;
    bool block = false;
    for (size_t i = 0; i < text.size();)
    {
        if (block)
        {
            if (text.compare(i, 2, "*/") == 0)
            {
                block = false;
                i += 2;
            }
            else
                ++i;
            continue;
        }
        if (text.compare(i, 2, "//") == 0)
        {
            while (i < text.size() && text[i] != '\n')
                ++i;
            continue;
        }
        if (text.compare(i, 2, "/*") == 0)
        {
            block = true;
            i += 2;
            continue;
        }
        out += text[i];
        ++i;
    }
    return out;
}

// ── ① CPU 源树契约 ─────────────────────────────────────────────────────────────────

TEST_CASE("MaterialLobes 契约：零 binding / 不 import scene / 单一派生点")
{
    const std::string helper = readShader("material_lobes.slang");
    REQUIRE_MESSAGE(!helper.empty(), "读不到 material_lobes.slang（路径空 = 后面所有判据静默）");
    CHECK(helper.find("import scene;") == std::string::npos);
    CHECK(helper.find("[[vk::binding") == std::string::npos);
    CHECK(helper.find("ConstantBuffer<") == std::string::npos);
    CHECK(helper.find("Texture2D") == std::string::npos);
    CHECK(helper.find("SamplerState") == std::string::npos);
    CHECK(helper.find("StructuredBuffer") == std::string::npos);

    // 唯一派生点：一个定义、一次内部调用，没有第二个算光瓣的函数。
    CHECK(countAll(helper, "MaterialLobes deriveMaterialLobes(") == 1);
    CHECK(countAll(helper, "CanonicalMaterial applyWetFilmToCanonical(") == 1);
    CHECK(countAll(helper, "= applyWetFilmToCanonical(") == 1);  // 派生点内部恰好一次
    // 四个显式分支模型各在派生函数里出现（OpaquePbr 是文档化的保守回落，不写分支；
    // 它的枚举值由下面的枚举对账钉住）。分支的行为半边在 CPU/GPU 用例。
    for (const char* m : {"SurfaceModel.TransmissivePbr", "SurfaceModel.Vegetation",
             "SurfaceModel.UnlitEmissive", "SurfaceModel.WaterBody"})
        CHECK_MESSAGE(countAll(helper, m) >= 1, "派生函数里没有模型 `" << m << "` 的分支");
    CHECK(countAll(helper, "OpaquePbr = kSurfaceModelOpaquePbr,") == 1);
}

TEST_CASE("MaterialLobes 契约：transmissionF0 单一来源，消费者阈值没搬进模块")
{
    const std::string helper = readShader("material_lobes.slang");
    const std::string transmission = readShader("transmission.slang");
    REQUIRE_MESSAGE(!helper.empty(), "读不到 material_lobes.slang");
    REQUIRE_MESSAGE(!transmission.empty(), "读不到 transmission.slang");

    // IOR→F0 的唯一算式在 helper；transmission.slang 只转发。
    CHECK(countAll(helper, "(clamped - 1.0) / (clamped + 1.0)") == 1);
    CHECK(countAll(transmission, "(clamped - 1.0) / (clamped + 1.0)") == 0);
    CHECK(countAll(transmission, "import material_lobes;") == 1);
    CHECK(countAll(transmission, "return iorToF0(ior);") == 1);

    // 不透明镜面基仍是字面量 0.04：不许用 iorToF0(1.5) 顶替（两者不是同一个 float）。
    CHECK(countAll(helper, "lobeLerp(float3(0.04), c.albedo, m)") == 1);

    // 消费者阈值/策略不进契约（选了哪条通路、AO 乘哪、裁剪容差都留在消费者）。
    // 只看代码不看注释：注释里解释消费者策略是契约文档的一部分。
    const std::string helperCode = stripComments(helper);
    // 不用 `lerp` 内建：它降成 FMix，而下落在驱动手里（实测 a=1 时差 2 ulp）。
    CHECK(countAll(helperCode, " lerp(") == 0);
    for (const char* banned : {"kNormalThreshold", "kDepthThreshold", "discard",
             "aoTex", "specularAO", "transmission > 0", "0.9999", "readObject",
             "isVegetation()", "rgba16f", "shadowFactor"})
        CHECK_MESSAGE(countAll(helperCode, banned) == 0,
            "模块里出现消费者策略 `" << std::string(banned) << "` ⟹ 契约在变胖");
}

TEST_CASE("MaterialLobes 枚举：C++ 镜像与 shader 锚点逐值一致")
{
    // 先钉 C++ 侧的字面量（期望值独立于自身：写死 0..4，不是互相引用）。
    static_assert(static_cast<uint32_t>(SurfaceModel::OpaquePbr) == 0u);
    static_assert(static_cast<uint32_t>(SurfaceModel::TransmissivePbr) == 1u);
    static_assert(static_cast<uint32_t>(SurfaceModel::Vegetation) == 2u);
    static_assert(static_cast<uint32_t>(SurfaceModel::UnlitEmissive) == 3u);
    static_assert(static_cast<uint32_t>(SurfaceModel::WaterBody) == 4u);

    // shader 侧：锚点字面量与 enum 体同时在场（枚举真的引用锚点，而不是另写一份数字）。
    const std::string helper = readShader("material_lobes.slang");
    REQUIRE_MESSAGE(!helper.empty(), "读不到 material_lobes.slang");
    const auto anchor = [&](const char* name, const char* enumName, uint32_t v) {
        const std::string n = std::to_string(v);
        CHECK_MESSAGE(helper.find("static const uint " + std::string(name) + " = " + n + "u;")
                != std::string::npos,
            "shader 缺锚点 " << name << " = " << n << "u");
        CHECK_MESSAGE(helper.find(std::string(enumName) + " = " + name + ",") != std::string::npos,
            "shader 枚举 " << enumName << " 没有引用锚点 " << name << "（值可能被另写一份）");
    };
    anchor("kSurfaceModelOpaquePbr", "OpaquePbr", static_cast<uint32_t>(SurfaceModel::OpaquePbr));
    anchor("kSurfaceModelTransmissivePbr", "TransmissivePbr",
        static_cast<uint32_t>(SurfaceModel::TransmissivePbr));
    anchor("kSurfaceModelVegetation", "Vegetation", static_cast<uint32_t>(SurfaceModel::Vegetation));
    anchor("kSurfaceModelUnlitEmissive", "UnlitEmissive",
        static_cast<uint32_t>(SurfaceModel::UnlitEmissive));
    anchor("kSurfaceModelWaterBody", "WaterBody", static_cast<uint32_t>(SurfaceModel::WaterBody));
}

// ── ① CPU 镜像闭式用例 ─────────────────────────────────────────────────────────────

CanonicalMaterial baseCanonical()
{
    CanonicalMaterial c;
    c.albedo = {0.5f, 0.25f, 0.125f};
    c.metallic = 0.0f;
    c.roughness = 0.5f;
    c.emissive = {0.75f, 0.5f, 0.25f};
    c.ior = 1.5f;
    c.transmission = 0.0f;
    c.clearcoat = 0.5f;
    c.clearcoatRoughness = 0.5f;
    c.sheenColor = {0.25f, 0.5f, 0.125f};
    c.sheenRoughness = 0.5f;
    return c;
}

WetFilmParams noWet()
{
    return WetFilmParams{};
}

bool allLightLobesZero(const MaterialLobes& l)
{
    return l.diffuseBase == glm::vec3(0.0f) && l.specBase == glm::vec3(0.0f)
        && l.specRoughness == 0.0f && l.clearcoat == 0.0f && l.clearcoatRoughness == 0.0f
        && l.sheenColor == glm::vec3(0.0f) && l.sheenRoughness == 0.0f
        && l.transmission == 0.0f;
}

// 结构逐字段位比较：水膜 no-op 必须是“零位恒等”，不是“近似相等”。
using CanonBits = std::array<uint32_t, 16>;
CanonBits canonBits(const CanonicalMaterial& c)
{
    static_assert(sizeof(CanonicalMaterial) == sizeof(CanonBits),
        "CanonicalMaterial 有 padding 的话 bit_cast 读到的填充位不是语义");
    return std::bit_cast<CanonBits>(c);
}

TEST_CASE("deriveMaterialLobes：电介质 / 金属闭式")
{
    const MaterialLobes d
        = deriveMaterialLobes(baseCanonical(), SurfaceModel::OpaquePbr, noWet());
    CHECK(d.diffuseBase == glm::vec3(0.5f, 0.25f, 0.125f));  // (1−0)(1−0)=1
    CHECK(d.specBase == glm::vec3(0.04f));                    // lerp(0.04, a, 0) = 0.04
    CHECK(d.specRoughness == 0.5f);
    CHECK(d.clearcoat == 0.5f);
    CHECK(d.clearcoatRoughness == 0.5f);
    CHECK(d.sheenColor == glm::vec3(0.25f, 0.5f, 0.125f));
    CHECK(d.sheenRoughness == 0.5f);
    CHECK(d.transmission == 0.0f);
    CHECK(d.wetFilm == 0.0f);

    CanonicalMaterial metal = baseCanonical();
    metal.metallic = 1.0f;
    metal.roughness = 0.02f;  // 低于 0.04 下限
    const MaterialLobes m = deriveMaterialLobes(metal, SurfaceModel::OpaquePbr, noWet());
    CHECK(m.diffuseBase == glm::vec3(0.0f));  // 镜子没有漫反射
    CHECK(m.specBase == metal.albedo);        // lerp(0.04, a, 1) = a
    CHECK(m.specRoughness == 0.04f);          // clamp 下限

    metal.roughness = 2.0f;
    CHECK(deriveMaterialLobes(metal, SurfaceModel::OpaquePbr, noWet()).specRoughness == 1.0f);
}

TEST_CASE("deriveMaterialLobes：玻璃 / 透射闭式（与 transparent.frag 的 effF0 同序）")
{
    CanonicalMaterial glass = baseCanonical();
    glass.metallic = 0.0f;
    glass.transmission = 1.0f;
    glass.ior = 1.5f;
    const MaterialLobes g = deriveMaterialLobes(glass, SurfaceModel::TransmissivePbr, noWet());
    CHECK(g.diffuseBase == glm::vec3(0.0f));  // 1−T = 0
    CHECK(g.transmission == 1.0f);
    // 闭式：T=1 ⟹ specBase = F0(ior)，而不是字面量 0.04。
    const float f = (1.5f - 1.0f) / (1.5f + 1.0f);
    CHECK(g.specBase == glm::vec3(f * f));
    CHECK_MESSAGE(g.specBase.x != 0.04f,
        "iorToF0(1.5) 与字面量 0.04 恰好同值？那本用例失去区分力（契约要求它们是不同的 float）");

    glass.transmission = 0.5f;
    glass.metallic = 0.5f;
    glass.ior = 2.0f;
    const MaterialLobes h = deriveMaterialLobes(glass, SurfaceModel::TransmissivePbr, noWet());
    CHECK(h.transmission == 0.5f);
    CHECK(h.diffuseBase == glass.albedo * 0.5f * 0.5f);
    const glm::vec3 dielectric = glm::vec3(0.04f) * 0.5f + glass.albedo * 0.5f;
    const float f2 = (2.0f - 1.0f) / (2.0f + 1.0f);
    const glm::vec3 want = dielectric * 0.5f + glm::vec3(f2 * f2) * 0.5f;
    CHECK(h.specBase == want);
}

TEST_CASE("deriveMaterialLobes：植被 / unlit / 水面不越界")
{
    CanonicalMaterial veg = baseCanonical();
    veg.metallic = 1.0f;       // 植被强制电介质：必须被忽略
    veg.transmission = 0.5f;   // 透射光瓣不属于植被模型
    const MaterialLobes v = deriveMaterialLobes(veg, SurfaceModel::Vegetation, noWet());
    CHECK(v.diffuseBase == veg.albedo);   // 不用 (1−metallic)
    CHECK(v.specBase == glm::vec3(0.04f));
    CHECK(v.transmission == 0.0f);
    CHECK(v.specRoughness == 0.5f);        // 直接光高光仍要 roughness

    CanonicalMaterial unlit = baseCanonical();
    unlit.clearcoat = 2.0f;
    unlit.transmission = 1.0f;
    const MaterialLobes u = deriveMaterialLobes(unlit, SurfaceModel::UnlitEmissive, noWet());
    CHECK(allLightLobesZero(u));

    const MaterialLobes w = deriveMaterialLobes(unlit, SurfaceModel::WaterBody, noWet());
    CHECK(allLightLobesZero(w));
}

TEST_CASE("applyWetFilmToCanonical：amount=0 零位恒等，且只动 albedo/roughness/ior")
{
    const CanonicalMaterial c = baseCanonical();
    WetFilmParams wet = noWet();
    wet.amount = 0.0f;
    wet.thickness = 2.5f;
    wet.absorption = {1.0f, 2.0f, 3.0f};
    wet.ior = 2.0f;
    wet.roughness = 0.1f;
    CHECK(canonBits(applyWetFilmToCanonical(c, wet)) == canonBits(c));

    wet.amount = -1.0f;  // 负掩膜同样 no-op
    CHECK(canonBits(applyWetFilmToCanonical(c, wet)) == canonBits(c));

    // amount=1、吸收 0：film=exp(0)=1 ⟹ albedo 不变；roughness/ior 取目标值。
    wet.amount = 1.0f;
    wet.absorption = {0.0f, 0.0f, 0.0f};
    wet.thickness = 0.75f;
    wet.ior = 2.0f;
    wet.roughness = 0.25f;
    const CanonicalMaterial w1 = applyWetFilmToCanonical(c, wet);
    CHECK(w1.albedo == c.albedo);
    CHECK(w1.roughness == 0.25f);
    CHECK(w1.ior == 2.0f);
    // 其余 canonical 字段逐位不变（overlay 的作用域是写死的）。
    CHECK(w1.metallic == c.metallic);
    CHECK(w1.transmission == c.transmission);
    CHECK(w1.clearcoat == c.clearcoat);
    CHECK(w1.clearcoatRoughness == c.clearcoatRoughness);
    CHECK(w1.sheenColor == c.sheenColor);
    CHECK(w1.sheenRoughness == c.sheenRoughness);
    CHECK(w1.emissive == c.emissive);

    // amount=0.5：半程插值（精确二进值）。
    wet.amount = 0.5f;
    const CanonicalMaterial h = applyWetFilmToCanonical(c, wet);
    CHECK(h.roughness == 0.375f);  // lerp(0.5, 0.25, 0.5)
    CHECK(h.ior == 1.75f);         // lerp(1.5, 2.0, 0.5)

    // Beer–Lambert：吸收越大越暗，且与闭式 exp 一致（CPU 侧按数学式验，不逐位）。
    WetFilmParams dark = noWet();
    dark.amount = 1.0f;
    dark.thickness = 1.0f;
    dark.absorption = {1.0f, 0.0f, 0.0f};
    const CanonicalMaterial d = applyWetFilmToCanonical(c, dark);
    testing::expectNear(d.albedo.x, c.albedo.x * std::exp(-1.0f), 1e-6);
    CHECK(d.albedo.y == c.albedo.y);  // 该通道吸收 0 ⟹ film=1
    CHECK(d.albedo.z == c.albedo.z);

    // 掩膜：saturate(amount)，越界夹取。
    wet.amount = 2.0f;
    CHECK(deriveMaterialLobes(c, SurfaceModel::OpaquePbr, wet).wetFilm == 1.0f);
    wet.amount = -3.0f;
    CHECK(deriveMaterialLobes(c, SurfaceModel::OpaquePbr, wet).wetFilm == 0.0f);
}

TEST_CASE("applyWetFilmToCanonical：非有限水膜回落中性（NaN/inf 不流进像素）")
{
    const CanonicalMaterial c = baseCanonical();
    WetFilmParams bad = noWet();
    bad.amount = 1.0f;
    bad.thickness = 2.5f;
    bad.absorption = {1.0f, 2.0f, 3.0f};
    bad.ior = 2.0f;
    bad.roughness = 0.1f;
    // 反向锚点：同一组有限值必须真的施加（证明下面的「不变」不是守卫恒真）。
    REQUIRE(canonBits(applyWetFilmToCanonical(c, bad)) != canonBits(c));

    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const auto inf = std::numeric_limits<float>::infinity();
    // 每个字段单独非有限都要回落（不只 amount）：
    for (int field = 0; field < 7; ++field)
    {
        WetFilmParams w = bad;
        if (field == 0) w.amount = nan;
        if (field == 1) w.thickness = inf;
        if (field == 2) w.absorption.x = nan;
        if (field == 3) w.absorption.y = inf;
        if (field == 4) w.absorption.z = nan;
        if (field == 5) w.ior = inf;
        if (field == 6) w.roughness = nan;
        INFO("field " << field);
        CHECK(canonBits(applyWetFilmToCanonical(c, w)) == canonBits(c));
        CHECK(deriveMaterialLobes(c, SurfaceModel::OpaquePbr, w).wetFilm == 0.0f);
    }
    // 守卫是值函数：全有限 = 原样；且 sanitize 幂等。
    const WetFilmParams ok = sanitizeWetFilm(bad);
    CHECK(ok == bad);
    CHECK(sanitizeWetFilm(ok) == ok);
}

TEST_CASE("A3b 消费者接线：同一派生点 / 旧 F0 与旧漫反射公式已删 / 水膜只在 G-buffer 施加")
{
    const std::string pbr = readShader("pbr.slang");
    const std::string light = readShader("light.frag.slang");
    const std::string transparent = readShader("transparent.frag.slang");
    const std::string ssr = readShader("ssr_trace.frag.slang");
    const std::string geom = readShader("deferred_geometry.frag.slang");
    const std::string water = readShader("water.comp.slang");
    const std::string pointShadow = readShader("point_shadow.frag.slang");
    const std::string units = readShader("rtgi_units.slang");
    for (const std::string* t : {&pbr, &light, &transparent, &ssr, &geom, &water, &pointShadow, &units})
        REQUIRE_MESSAGE(!t->empty(), "读不到 shader 源文件（路径空 = 后面判据静默）");

    const std::string pbrCode = stripComments(pbr);
    const std::string lightCode = stripComments(light);
    const std::string transparentCode = stripComments(transparent);
    const std::string ssrCode = stripComments(ssr);
    const std::string geomCode = stripComments(geom);
    const std::string waterCode = stripComments(water);
    const std::string pointShadowCode = stripComments(pointShadow);
    const std::string unitsCode = stripComments(units);

    // ── pbr：唯一派生入口，只读光瓣；旧式一律不剩 ──
    CHECK(countAll(pbrCode, "import material_lobes;") == 1);
    CHECK(countAll(pbrCode, "MaterialLobes deriveObjectLobes(") == 1);
    CHECK(countAll(pbrCode, "deriveMaterialLobes(") == 1);   // 只在该入口体内
    CHECK(countAll(pbrCode, "surfaceModelFromTag(") == 1);   // tag 的唯一读取面
    CHECK(countAll(pbrCode, "noWetFilm()") == 1);            // 水膜恒零（V13）
    CHECK(countAll(pbrCode, "lobes.diffuseBase") >= 2);
    CHECK(countAll(pbrCode, "lobes.specBase") >= 3);
    CHECK(countAll(pbrCode, "lobes.specRoughness") >= 3);
    // 漫反射项只乘 diffuseBase（变异红线：改回再乘一次 (1−metallic) 类因子 ⟹ 本行红）。
    CHECK(countAll(pbrCode, "lobes.diffuseBase / 3.14159265") == 1);
    for (const char* banned : {"f0Override", "lerp(float3(0.04), albedo, metallic)",
             "albedo * (1.0 - metallic)", "hasShadingExt()", "mc.isVegetation()"})
        CHECK_MESSAGE(countAll(pbrCode, banned) == 0, "pbr.slang 仍含旧式 `" << banned << "`");

    // ── rtgi_units：Lambert 出射只乘 diffuseBase，不再知道 metallic ──
    CHECK(countAll(unitsCode, "lambertOutgoing(float3 E, float3 diffuseBase)") == 1);
    CHECK(countAll(unitsCode, "return E / kPi * diffuseBase;") == 1);
    CHECK(countAll(unitsCode, "metallic") == 0);

    // ── light / transparent / ssr：同一条派生路径，且都不吃 per-asset wet ──
    for (const std::string* code : {&lightCode, &transparentCode, &ssrCode})
    {
        CHECK(countAll(*code, "deriveObjectLobes(") >= 1);
        CHECK(countAll(*code, "canonicalFromExt(") >= 1);
        CHECK(countAll(*code, "wetAmount") == 0);
        CHECK(countAll(*code, "wetThickness") == 0);
        CHECK(countAll(*code, "deriveMaterialLobes(") == 0);  // 不经派生点之外的入口
    }
    // 透明：旧 effAlbedo/effF0 与 f0Override 已删；背景 Fresnel 仍走 IOR 的 F0（物理上不同的量）。
    CHECK(countAll(transparentCode, "effAlbedo") == 0);
    CHECK(countAll(transparentCode, "effF0") == 0);
    CHECK(countAll(transparentCode, "f0Override") == 0);
    CHECK(countAll(transparentCode, "transmissionF0(") == 1);
    // SSR：加法 F0 也来自 lobes，不再手算未强制电介质的 lerp。
    CHECK(countAll(ssrCode, "lerp(float3(0.04), albedo, mr.r)") == 0);
    CHECK(countAll(ssrCode, "const float3 F0 = lobes.specBase;") == 1);

    // ── deferred_geometry：水膜唯一施加点 + 只在有膜时 + 不派生 ──
    CHECK(countAll(geomCode, "applyWetFilmToCanonical(") == 1);
    CHECK(countAll(geomCode, "ext.wetAmount > 0.0") == 1);
    CHECK(countAll(geomCode, "deriveMaterialLobes") == 0);
    CHECK(countAll(geomCode, "deriveObjectLobes") == 0);

    // ── water：独立 pass 不派生（WaterBody 全零会杀掉太阳高光）──
    CHECK(countAll(waterCode, "deriveMaterialLobes") == 0);
    CHECK(countAll(waterCode, "deriveObjectLobes") == 0);
    CHECK(countAll(waterCode, "MaterialLobes sunLobes") == 1);
    CHECK(countAll(waterCode, "sunLobes.specBase = float3(shallow.a, shallow.a, shallow.a)") == 1);

    // ── point_shadow：语义是遮挡体透射，不是接收面光瓣 ──
    CHECK(countAll(pointShadowCode, "deriveMaterialLobes") == 0);
    CHECK(countAll(pointShadowCode, "MaterialLobes") == 0);
}

TEST_CASE("deriveMaterialLobes：wet amount=0 时与无 overlay 逐位相同")
{
    const CanonicalMaterial c = baseCanonical();
    WetFilmParams wet = noWet();
    wet.thickness = 2.5f;
    wet.absorption = {1.0f, 2.0f, 3.0f};
    wet.ior = 2.0f;
    wet.roughness = 0.1f;
    const MaterialLobes a = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, wet);
    const MaterialLobes b = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, noWet());
    CHECK(std::bit_cast<uint32_t>(a.diffuseBase.x) == std::bit_cast<uint32_t>(b.diffuseBase.x));
    CHECK(std::bit_cast<uint32_t>(a.diffuseBase.y) == std::bit_cast<uint32_t>(b.diffuseBase.y));
    CHECK(std::bit_cast<uint32_t>(a.diffuseBase.z) == std::bit_cast<uint32_t>(b.diffuseBase.z));
    CHECK(std::bit_cast<uint32_t>(a.specBase.x) == std::bit_cast<uint32_t>(b.specBase.x));
    CHECK(std::bit_cast<uint32_t>(a.specRoughness) == std::bit_cast<uint32_t>(b.specRoughness));
    CHECK(std::bit_cast<uint32_t>(a.clearcoat) == std::bit_cast<uint32_t>(b.clearcoat));
    CHECK(std::bit_cast<uint32_t>(a.sheenColor.x) == std::bit_cast<uint32_t>(b.sheenColor.x));
    CHECK(std::bit_cast<uint32_t>(a.sheenRoughness) == std::bit_cast<uint32_t>(b.sheenRoughness));
    CHECK(std::bit_cast<uint32_t>(a.transmission) == std::bit_cast<uint32_t>(b.transmission));
    CHECK(std::bit_cast<uint32_t>(a.wetFilm) == std::bit_cast<uint32_t>(b.wetFilm));
}

TEST_CASE("deriveMaterialLobes：边界 clamp（0/1 与越界）")
{
    CanonicalMaterial c = baseCanonical();
    c.metallic = -1.0f;         // → 0
    c.transmission = 2.0f;      // → 1
    c.clearcoat = 2.0f;         // → 1
    c.clearcoatRoughness = -1.0f;  // → 0.04
    c.sheenColor = {-1.0f, 2.0f, 0.5f};  // → 0 / 1 / 0.5
    c.sheenRoughness = 2.0f;    // → 1
    c.roughness = -1.0f;        // → 0.04
    const MaterialLobes l = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, noWet());
    CHECK(l.diffuseBase == glm::vec3(0.0f));  // metallic→0? 注意：-1 clamp 成 0，(1−0)=1；但 T=1 ⟹ 0
    CHECK(l.transmission == 1.0f);
    CHECK(l.clearcoat == 1.0f);
    CHECK(l.clearcoatRoughness == 0.04f);
    CHECK(l.sheenColor == glm::vec3(0.0f, 1.0f, 0.5f));
    CHECK(l.sheenRoughness == 1.0f);
    CHECK(l.specRoughness == 0.04f);
    CHECK(l.specBase == glm::vec3(0.04f));  // metallic clamp 到 0

    c = baseCanonical();
    c.metallic = 2.0f;  // → 1
    c.transmission = -2.0f;  // → 0
    const MaterialLobes m = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, noWet());
    CHECK(m.diffuseBase == glm::vec3(0.0f));
    CHECK(m.specBase == c.albedo);
    CHECK(m.transmission == 0.0f);
}

TEST_CASE("resolveSurfaceModel：唯一数值 RenderMode → SurfaceModel 投影（不再读 legacy class）")
{
    CHECK(resolveSurfaceModel(RenderMode::WaterBody) == SurfaceModel::WaterBody);
    CHECK(resolveSurfaceModel(RenderMode::UnlitEmissive) == SurfaceModel::UnlitEmissive);
    CHECK(resolveSurfaceModel(RenderMode::TransmissivePbr) == SurfaceModel::TransmissivePbr);
    CHECK(resolveSurfaceModel(RenderMode::Vegetation) == SurfaceModel::Vegetation);
    CHECK(resolveSurfaceModel(RenderMode::OpaquePbr) == SurfaceModel::OpaquePbr);
    // Light 是发光的光照类别，不是 unlit 表面（自发光在 canonical.emissive）。
    CHECK(resolveSurfaceModel(RenderMode::Light) == SurfaceModel::OpaquePbr);
    // 永不从事实猜测水面：只有显式 RenderMode::WaterBody。
    CHECK(resolveSurfaceModel(RenderMode::TransmissivePbr) != SurfaceModel::WaterBody);
}

TEST_CASE("surfaceModelName/FromName：五个 canonical 名往返；未知/大小写/空串拒绝")
{
    // W-A2 字符串映射（唯一映射表 material_lobes.cppm::surfaceModelName）。
    // 期望值独立于实现：五串逐字写死（sidecar 书写面是契约，改拼写 = 全部资产拒启动）。
    CHECK(surfaceModelName(SurfaceModel::OpaquePbr) == std::string_view("opaque_pbr"));
    CHECK(surfaceModelName(SurfaceModel::TransmissivePbr) == std::string_view("transmissive_pbr"));
    CHECK(surfaceModelName(SurfaceModel::Vegetation) == std::string_view("vegetation"));
    CHECK(surfaceModelName(SurfaceModel::UnlitEmissive) == std::string_view("unlit_emissive"));
    CHECK(surfaceModelName(SurfaceModel::WaterBody) == std::string_view("water_body"));
    // 全表往返（kSurfaceModels 是遍历面：加枚举值漏进清单 = 这里少一条，先由穷尽 switch 兜）
    for (const SurfaceModel m : kSurfaceModels)
    {
        const auto back = surfaceModelFromName(surfaceModelName(m));
        REQUIRE_MESSAGE(back.has_value(),
            "canonical 名反向解析失败: " << std::string(surfaceModelName(m)));
        CHECK(*back == m);
    }
    // 拒绝面：不是五个精确拼写一律 nullopt（不 find、不小写化、不 trim、不猜）
    for (const char* bad : {"", "opaque", "Opaque_Pbr", "OPAQUE_PBR", "water", "vegetation ",
             "transmissive-pbr", "opaque_pbr ", "water_bodyx"})
        CHECK_MESSAGE(!surfaceModelFromName(bad).has_value(), "不该接受 `" << bad << "`");
    // 列表与映射同源（错误消息的「可取值」不是手抄名单）
    CHECK(surfaceModelList()
        == std::string("opaque_pbr/transmissive_pbr/vegetation/unlit_emissive/water_body"));
}


// ── W-A3c：材质传输契约 / 兼容性 / 命中实例表 CPU 判据 ────────────────────────────────

TEST_CASE("W-A3c MaterialCompatibility：行为位与三类光瓣阈值（金属/玻璃/植被/湿膜可分）")
{
    // 电介质不透明：diffuse=albedo, spec=0.04, flags=0。
    CanonicalMaterial d = baseCanonical();
    d.metallic = 0.0f;
    d.clearcoat = 0.0f;
    d.sheenColor = {0.0f, 0.0f, 0.0f};
    d.transmission = 0.0f;
    const MaterialLobes dl = deriveMaterialLobes(d, SurfaceModel::OpaquePbr, noWet());
    const SurfaceMaterial ds = surfaceMaterialFromLobes(dl, SurfaceModel::OpaquePbr);
    const MaterialCompatibility dc = materialCompatibilityOf(ds);
    CHECK(dc.surfaceModel == static_cast<uint32_t>(SurfaceModel::OpaquePbr));
    CHECK(dc.behaviorFlags == 0u);
    CHECK(std::abs(dc.reflectivity - 0.04f) < 1e-6f);
    CHECK(std::abs(dc.diffuseLuma - materialLuminance(d.albedo)) < 1e-6f);

    // 同材质兼容；换到金属后 reflectivity/diffuse 都变，且 surfaceModel 若不同也必须拒。
    CHECK(materialCompatible(dc, dc));
    CanonicalMaterial m = d;
    m.metallic = 1.0f;
    const SurfaceMaterial ms = surfaceMaterialFromLobes(
        deriveMaterialLobes(m, SurfaceModel::OpaquePbr, noWet()), SurfaceModel::OpaquePbr);
    const MaterialCompatibility mc = materialCompatibilityOf(ms);
    CHECK(mc.reflectivity > dc.reflectivity + 0.25f);
    CHECK(mc.diffuseLuma < 1e-6f);
    CHECK_FALSE(materialCompatible(dc, mc));

    // glass（TransmissivePbr）与 opaque 即使 lobes 接近也不能跨模型复用（behaviorFlags/model 差异）。
    CanonicalMaterial g = d;
    g.transmission = 0.5f;
    g.ior = 1.5f;
    const SurfaceMaterial gs = surfaceMaterialFromLobes(
        deriveMaterialLobes(g, SurfaceModel::TransmissivePbr, noWet()), SurfaceModel::TransmissivePbr);
    const MaterialCompatibility gc = materialCompatibilityOf(gs);
    CHECK((gc.behaviorFlags & kMaterialBehaviorTransmission) != 0u);
    CHECK_FALSE(materialCompatible(dc, gc));

    // 植被忽略 metallic，但 flag 标记环境镜面归零策略。
    CanonicalMaterial v = d;
    v.metallic = 1.0f;
    const SurfaceMaterial vs = surfaceMaterialFromLobes(
        deriveMaterialLobes(v, SurfaceModel::Vegetation, noWet()), SurfaceModel::Vegetation);
    const MaterialCompatibility vc = materialCompatibilityOf(vs);
    CHECK(vs.diffuseBase == v.albedo);  // 不是 0（强制电介质）
    CHECK(vs.specBase == glm::vec3(0.04f));
    CHECK((vc.behaviorFlags & kMaterialBehaviorVegetationEnvSpecZero) != 0u);

    // wet_film 在派生后留下 wetFilm 掩膜/flag；干湿两档行为位不同（历史不得混用）。
    WetFilmParams wet = noWet();
    wet.amount = 0.5f;
    wet.thickness = 1.0f;
    wet.absorption = {0.0f, 0.0f, 0.0f};
    wet.ior = 1.5f;
    wet.roughness = 0.2f;
    const SurfaceMaterial ws = surfaceMaterialFromLobes(
        deriveMaterialLobes(d, SurfaceModel::OpaquePbr, wet), SurfaceModel::OpaquePbr);
    const MaterialCompatibility wc = materialCompatibilityOf(ws);
    CHECK((wc.behaviorFlags & kMaterialBehaviorWetFilm) != 0u);
    CHECK_FALSE(materialCompatible(dc, wc));
    CHECK(std::abs(ws.roughness - (0.5f * 0.5f + 0.2f * 0.5f)) < 1e-6f);

    // 阈值边界：relative 容差 0.5，绝对亮度 0.25（0 ≈ 0.2 收，0 ≈ 0.26 拒）。
    MaterialCompatibility a{};
    a.surfaceModel = 0u; a.behaviorFlags = 0u; a.roughness = 0.5f;
    a.reflectivity = 0.04f; a.diffuseLuma = 0.0f;
    MaterialCompatibility b = a;
    b.roughness = 0.75f;
    CHECK(materialCompatible(a, b));  // 0.25 <= 0.5*0.75 = 0.375
    b.roughness = 1.1f;
    CHECK_FALSE(materialCompatible(a, b));  // |0.5-1.1|=0.6 > 0.5*1.1=0.55
}

TEST_CASE("W-A3c 静态命中实例表：MaterialAsset → 派生 lobes 与行为位")
{
    MaterialAsset mat;
    mat.baseColor = glm::vec4{0.5f, 0.25f, 0.125f, 1.0f};
    mat.metallic = 0.0f;
    mat.roughness = 0.5f;
    mat.materialClass = MaterialClass::Pbr;
    const RtgiProbeGridColor opaque = rtgiMaterialRecord(mat);
    CHECK(opaque.r == 0.5f);  // baseColorFactor 保留给旧 GT/纹理 tint
    CHECK(opaque.diffuseR == 0.5f);
    CHECK(opaque.diffuseG == 0.25f);
    CHECK(opaque.diffuseB == 0.125f);
    CHECK(opaque.specR == 0.04f);
    CHECK(opaque.roughness == 0.5f);
    CHECK(opaque.surfaceModel == 0u);
    CHECK(opaque.behaviorFlags == 0u);
    // 命中处重派生所需的 canonical 因子（baseColor/ORM 纹理采样后回到 deriveMaterialLobes）
    CHECK(opaque.metallicFactor == 0.0f);
    CHECK(opaque.roughnessFactor == 0.5f);
    CHECK(opaque.ior == 1.5f);
    CHECK(opaque.wetAmount == 0.0f);

    MaterialAsset metal = mat;
    metal.metallic = 1.0f;
    const RtgiProbeGridColor mr = rtgiMaterialRecord(metal);
    CHECK(mr.diffuseR == 0.0f);
    CHECK(mr.diffuseG == 0.0f);
    CHECK(mr.diffuseB == 0.0f);
    CHECK(mr.specR == 0.5f);
    CHECK(mr.specG == 0.25f);
    CHECK(mr.specB == 0.125f);

    MaterialAsset glass = mat;
    glass.materialExtensions.transmission = 1.0f;
    glass.materialExtensions.ior = 1.5f;
    glass.renderMode = RenderMode::TransmissivePbr;  // 装载边界解析结果（消费点不重新猜测）
    const RtgiProbeGridColor gr = rtgiMaterialRecord(glass);
    CHECK(gr.surfaceModel == static_cast<uint32_t>(SurfaceModel::TransmissivePbr));
    CHECK(gr.transmission == 1.0f);
    CHECK(gr.diffuseR == 0.0f);  // (1−T)=0
    const float gf = (1.5f - 1.0f) / (1.5f + 1.0f);
    CHECK(std::abs(gr.specR - gf * gf) < 1e-6f);  // iorToF0(1.5)
}

TEST_CASE("W-A3c 源树契约：统一派生 / ReSTIR-DI 无旧 PBR 重解 / 命中纹理与 UV 接线")
{
    const std::string transport = readShader("material_transport.slang");
    const std::string surface = readShader("material_surface.slang");
    const std::string gi = readShader("restir_gi.slang");
    const std::string init = readShader("restir_init.comp.slang");
    const std::string temporal = readShader("restir_temporal.comp.slang");
    const std::string spatial = readShader("restir_spatial.comp.slang");
    const std::string resolve = readShader("restir_resolve.comp.slang");
    const std::string probeGrid = readShader("rtgi_probe_grid.comp.slang");
    const std::string hitPath = readShader("rtgi_hit_path.slang");
    const std::string hitMaterial = readShader("rtgi_hit_material.slang");
    const std::string hitLighting = readShader("rtgi_hit_lighting.slang");
    for (const std::string* t : {&transport, &surface, &gi, &init, &temporal, &spatial,
             &resolve, &probeGrid, &hitPath, &hitMaterial, &hitLighting})
        REQUIRE_MESSAGE(!t->empty(), "读不到 A3c shader 源文件");
    auto codeOf = [](const std::string& x) { return stripComments(x); };
    const std::string tc = codeOf(transport);
    const std::string sc = codeOf(surface);
    const std::string gc = codeOf(gi);
    const std::string ic = codeOf(init);
    const std::string trc = codeOf(temporal);
    const std::string spc = codeOf(spatial);
    const std::string rc = codeOf(resolve);
    const std::string pgc = codeOf(probeGrid);
    const std::string hpc = codeOf(hitPath);
    const std::string hmc = codeOf(hitMaterial);
    const std::string hc = codeOf(hitLighting);

    // material_transport 是纯契约：零 binding、不 import scene/lights、不重新派生 lobes。
    CHECK(countAll(tc, "[[vk::binding") == 0);
    CHECK(countAll(tc, "import scene;") == 0);
    CHECK(countAll(tc, "deriveMaterialLobes(") == 0);
    CHECK(countAll(tc, "materialCompatible(") == 1);
    CHECK(countAll(tc, "materialCompatibilityOf(") == 1);
    CHECK(countAll(tc, "kMaterialBehaviorWetFilm") >= 2);
    // material_surface 唯一把 G-buffer+ObjectMaterialExt 折回统一派生点，且 wet=0（不二次施加）。
    CHECK(countAll(sc, "import material_transport;") == 1);
    CHECK(countAll(sc, "import material_lobes;") == 1);
    CHECK(countAll(sc, "deriveMaterialLobes(") == 1);
    CHECK(countAll(sc, "noWetFilm()") == 1);
    CHECK(countAll(sc, "readSurfaceMaterialExt(") == 1);

    // ReSTIR 材质切片只消费 SurfaceMaterial：无旧 PBR 重建/albedo/metallic 字段。
    CHECK(countAll(gc, "import material_transport;") == 1);
    CHECK(countAll(gc, "struct RestirGiMaterial") == 1);
    CHECK(countAll(gc, "float3 diffuseBase;") == 1);
    CHECK(countAll(gc, "float3 specBase;") == 1);
    CHECK(countAll(gc, "return b.diffuse * m.diffuseBase + b.specular;") == 1);
    CHECK(countAll(gc, "const float3 F0 = m.specBase;") == 1);
    CHECK(countAll(gc, "m.albedo") == 0);
    CHECK(countAll(gc, "m.metallic") == 0);
    CHECK(countAll(gc, "restirGiSpecularF0") == 0);
    CHECK(countAll(gc, "restirGiSameSurfaceKey") == 0);
    CHECK(countAll(gc, "MaterialCompatibility restirGiMaterialCompatibilityOf(") == 1);
    CHECK(countAll(gc, "restirGiPackSurface3(") == 1);
    CHECK(countAll(gc, "restirGiUnpackSurface(float4 p, float4 n, float4 m, float4 m2)") == 1);

    // 所有 ReSTIR/DI 接收面都从 G-buffer+ext 走统一派生；历史材质经 4 张图携带。
    for (const std::string* code : {&ic, &trc, &spc, &rc})
    {
        CHECK(countAll(*code, "surfaceMaterialFromExt(") >= 1);
        CHECK(countAll(*code, "restirGiMakeMaterial(") >= 1);
        CHECK(countAll(*code, "RestirGiSurfaceKey") == 0);
        CHECK(countAll(*code, "restirGiSameSurfaceKey") == 0);
    }
    // 三处直接嵌套（init 把 surfaceMaterial 先存局部变量，行为等价）
    CHECK(countAll(trc, "restirGiMakeMaterial(surfaceMaterialFromExt(") == 1);
    CHECK(countAll(spc, "restirGiMakeMaterial(surfaceMaterialFromExt(") == 1);
    CHECK(countAll(rc, "restirGiMakeMaterial(surfaceMaterialFromExt(") == 1);
    CHECK(countAll(trc, "g_histSurfMat2") == 2);
    CHECK(countAll(trc, "restirGiUnpackSurface(") == 1);
    CHECK(countAll(spc, "restirGiSameMaterial(") == 1);
    CHECK(countAll(rc, "restirGiSameMaterial(") == 0);
    CHECK(countAll(rc, "MaterialCompatibility") == 0);
    CHECK(countAll(rc, "const float3 F0 = material.specBase;") == 1);
    CHECK(countAll(rc, "material.diffuseBase") >= 1);

    // A3c-4 + 债-169 收窄：命中/烘焙用共享 rtgiHitUv + baseColor/ORM 纹理。baseColorTexture
    // 一次采样同时供 MASK alpha-test 与命中面 albedo（factor × texel），非 MASK 也必须采样；
    // ORM 供 metallic/roughness 路由。命中材质唯一装配走 `rtgi_hit_material.slang`。
    // C2c-1：命中路径（UV/纹理/radiance）搬进共享 `rtgi_hit_path.slang`；烘焙入口只调它一次。
    CHECK(countAll(hmc, "SurfaceMaterial rtgiHitSurfaceMaterial(") == 1);
    CHECK(countAll(hmc, "float3(rec.r, rec.g, rec.b) * albedoTexel") == 1);
    CHECK(countAll(hmc, "deriveMaterialLobes(") == 1);
    // restir_init 两处命中 UV/纹理采样：次级命中 + 直接光遮挡判据里的 MASK alpha-test。
    CHECK(countAll(ic, "rtgiHitUv(") == 2);
    CHECK(countAll(ic, "g_textures[texId].Load(") == 2);
    CHECK(countAll(ic, "const bool hasBaseTex = m.textureId != 0xFFFFFFFFu;") == 1);
    CHECK(countAll(ic, "hasMaskTex") == 0);
    CHECK(countAll(ic, "baseColorTint") == 0);
    CHECK(countAll(ic, "rtgiHitSurfaceMaterial(hitCol, baseTexel.rgb, ormTexel)") == 1);
    CHECK(countAll(ic, "rtgiHitSurfaceMaterial(") == 1);
    CHECK(countAll(ic, "ormTextureId") >= 1);
    CHECK(countAll(pgc, "import rtgi_hit_path;") == 1);
    CHECK(countAll(pgc, "rtgiHitUv(") == 0);
    CHECK(countAll(pgc, "g_textures[texId].Load(") == 0);
    // rtgi_hit_path 有两处消费（表面命中 + 天空可见性射线 `rtgiRayBlocked`），共用同一份
    // `rtgiHitUv` / 纹理 Load，不另抄第二套 UV/纹理读取。
    CHECK(countAll(hpc, "rtgiHitUv(") == 2);
    CHECK(countAll(hpc, "g_textures[texId].Load(") == 2);
    CHECK(countAll(hpc, "bool rtgiRayBlocked(") == 1);
    CHECK(countAll(hpc, "if (m0.textureId != 0xFFFFFFFFu)") == 1);
    CHECK(countAll(hpc, "m0.isMask != 0u && m0.textureId != 0xFFFFFFFFu") == 0);
    CHECK(countAll(hpc, "if (m.isMask != 0u && m.textureId != 0xFFFFFFFFu)") == 1);
    CHECK(countAll(hpc, "baseColorTint") == 0);
    CHECK(countAll(hpc, "rtgiHitSurfaceMaterial(c, baseTexel.rgb, ormTexel)") == 1);
    CHECK(countAll(hpc, "rtgiHitSurfaceMaterial(") == 1);
    CHECK(countAll(hpc, "ormTextureId") >= 1);
    CHECK(countAll(hpc, "rtgiHitRadiance<RtgiBakeLightVisibility>(s.diffuseBase, s.hitN, s.hitP,") == 1);
    CHECK(countAll(hc, "return diffuseBase * (E / kSh9Pi + ambient);") == 1);
    CHECK(countAll(hc, "return albedo *") == 0);

    // DI 三 pass 也走统一派生，旧 material/albedo/metallic 字段不再存在。
    for (const char* f : {"rtgi_di_initial.comp.slang", "rtgi_di_temporal.comp.slang",
             "rtgi_di_spatial.comp.slang", "rtgi_di_final.comp.slang"})
    {
        const std::string dc = codeOf(readShader(f));
        INFO(f);
        CHECK(countAll(dc, "surfaceMaterialFromExt(") >= 1);
        CHECK(countAll(dc, "restirGiMakeMaterial(surfaceMaterialFromExt(") >= 1);
        CHECK(countAll(dc, "restirGiSameSurfaceKey") == 0);
        if (std::string_view{f} == "rtgi_di_temporal.comp.slang")
        {
            CHECK(countAll(dc, "restirGiUnpackSurface(") == 1);
            CHECK(countAll(dc, "g_histSurf2") == 2);
            CHECK(countAll(dc, "g_histSurf3") == 2);
            CHECK(countAll(dc, "histSurface.material") >= 1);
            CHECK(countAll(dc, "restirGiSameMaterial(") == 1);
        }
        if (std::string_view{f} == "rtgi_di_final.comp.slang")
            CHECK(countAll(dc, "restirGiUnpackSurface(") == 1);
    }
}

// ── A3d-0：V10–V14 纯 CPU/源树契约锚点（A3d-1 专用场景与图像分桶另批）────────────

TEST_CASE("A3d-0 V10–V14：单源光瓣 / 金属零漫反射 / 玻璃 / 水膜分账 / AO 不含镜面")
{
    // V10：同一参数经唯一派生点得到的光瓣逐位一致；SurfaceMaterial 只是派生切片。
    const CanonicalMaterial c = baseCanonical();
    const MaterialLobes a = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, noWet());
    const MaterialLobes b = deriveMaterialLobes(c, SurfaceModel::OpaquePbr, noWet());
    CHECK(std::bit_cast<uint32_t>(a.diffuseBase.x) == std::bit_cast<uint32_t>(b.diffuseBase.x));
    CHECK(std::bit_cast<uint32_t>(a.specBase.x) == std::bit_cast<uint32_t>(b.specBase.x));
    CHECK(std::bit_cast<uint32_t>(a.specRoughness) == std::bit_cast<uint32_t>(b.specRoughness));
    const SurfaceMaterial sm = surfaceMaterialFromLobes(a, SurfaceModel::OpaquePbr);
    CHECK(sm.diffuseBase == a.diffuseBase);
    CHECK(sm.specBase == a.specBase);
    CHECK(sm.roughness == a.specRoughness);
    CHECK(sm.transmission == a.transmission);
    // 唯一派生入口的源树锚：消费者只调 deriveObjectLobes / 统一切片入口。
    const std::string pbrCode = stripComments(readShader("pbr.slang"));
    const std::string lightCode = stripComments(readShader("light.frag.slang"));
    const std::string transparentCode = stripComments(readShader("transparent.frag.slang"));
    const std::string ssrCode = stripComments(readShader("ssr_trace.frag.slang"));
    for (const std::string* code : {&pbrCode, &lightCode, &transparentCode, &ssrCode})
        REQUIRE_MESSAGE(!code->empty(), "读不到 V10 消费者 shader 源");
    CHECK(countAll(pbrCode, "deriveObjectLobes(") == 1);
    for (const std::string* code : {&lightCode, &transparentCode, &ssrCode})
        CHECK(countAll(*code, "deriveObjectLobes(") >= 1);
    CHECK(countAll(pbrCode, "deriveMaterialLobes(") == 1);

    // V11：金属（metallic=1）漫反射贡献为零；Lambert 出射公式唯一来自 rtgi_units。
    CanonicalMaterial metal = baseCanonical();
    metal.metallic = 1.0f;
    const MaterialLobes m = deriveMaterialLobes(metal, SurfaceModel::OpaquePbr, noWet());
    CHECK(m.diffuseBase == glm::vec3(0.0f));
    CHECK(m.specBase == metal.albedo);
    const std::string unitsCode = stripComments(readShader("rtgi_units.slang"));
    REQUIRE_MESSAGE(!unitsCode.empty(), "读不到 rtgi_units.slang");
    CHECK(countAll(unitsCode, "return E / kPi * diffuseBase;") == 1);
    CHECK(countAll(unitsCode, "metallic") == 0);

    // V12：电介质漫反射正常；玻璃 transmission=1 漫反射归零、镜面 F0 走 iorToF0。
    CHECK(deriveMaterialLobes(baseCanonical(), SurfaceModel::OpaquePbr, noWet()).diffuseBase
        == baseCanonical().albedo);
    CanonicalMaterial glass = baseCanonical();
    glass.metallic = 0.0f;
    glass.transmission = 1.0f;
    glass.ior = 1.5f;
    const MaterialLobes g = deriveMaterialLobes(glass, SurfaceModel::TransmissivePbr, noWet());
    CHECK(g.diffuseBase == glm::vec3(0.0f));
    CHECK(g.transmission == 1.0f);
    const float f = (1.5f - 1.0f) / (1.5f + 1.0f);
    CHECK(g.specBase == glm::vec3(f * f));

    // V13：水面零光瓣；wet_film 只经统一 overlay 调制（albedo/roughness/ior），
    // 唯一施加点在 deferred_geometry，透明/水面不吃 per-asset wet。
    const MaterialLobes water = deriveMaterialLobes(baseCanonical(), SurfaceModel::WaterBody,
        noWet());
    CHECK(allLightLobesZero(water));
    WetFilmParams wet = noWet();
    wet.amount = 0.5f;
    wet.roughness = 0.25f;
    const MaterialLobes w = deriveMaterialLobes(baseCanonical(), SurfaceModel::OpaquePbr, wet);
    CHECK(w.diffuseBase == baseCanonical().albedo);  // absorption=0 ⟹ film=1
    CHECK(w.specRoughness == 0.375f);               // 0.5*(1-0.5)+0.25*0.5
    CHECK(w.wetFilm == 0.5f);
    const std::string geomCode = stripComments(readShader("deferred_geometry.frag.slang"));
    REQUIRE_MESSAGE(!geomCode.empty(), "读不到 deferred_geometry.frag.slang");
    CHECK(countAll(geomCode, "applyWetFilmToCanonical(") == 1);
    CHECK(countAll(geomCode, "ext.wetAmount > 0.0") == 1);
    const std::string waterCode = stripComments(readShader("water.comp.slang"));
    REQUIRE_MESSAGE(!waterCode.empty(), "读不到 water.comp.slang");
    CHECK(countAll(transparentCode, "wetAmount") == 0);
    CHECK(countAll(waterCode, "wetAmount") == 0);

    // V14：AO 通道只产可见度（depth/normal/TLAS），不绑定材质/镜面项，镜面 AO 不混入 ao 附件。
    const std::string rtaoCode = stripComments(readShader("rtao.frag.slang"));
    REQUIRE_MESSAGE(!rtaoCode.empty(), "读不到 rtao.frag.slang");
    for (const char* banned : {"MaterialLobes", "deriveMaterialLobes", "deriveObjectLobes",
             "specBase", "specular", "gbuffer_albedo", "gbuffer_metalrough", "wetFilm"})
        CHECK_MESSAGE(countAll(rtaoCode, banned) == 0,
            "rtao.frag.slang 混入材质/镜面项 `" << banned << "`（V14 破坏：ao 附件混镜面）");
    CHECK(countAll(rtaoCode, "normalTex.Load(") == 1);
    CHECK(countAll(rtaoCode, "return 1.0 - float(hits) / float(kRayCount);") == 1);
    // AO 射线走不透明早停快路径：首个命中即终结（AO 只看有无遮挡，不做 MASK 重打）。
    CHECK(rtaoCode.find(
        "RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH") != std::string::npos);
    CHECK(countAll(rtaoCode, "RayQuery<RAY_FLAG_NONE>") == 0);
    CHECK(rtaoCode.find("static const int kRayCount = 2;") != std::string::npos);
    // 主着色侧 AO 只乘 GI 间接漫反射项，不乘环境镜面（C3d：走统一镜面场入口 shadeAmbientResolved）。
    CHECK(countAll(lightCode,
        "shadeAmbientResolved(P, N, V, lobes, model, env, envMapL, envSamplerL);") == 1);
    CHECK(countAll(lightCode, "rtgiDiffuse(P, N, lobes.diffuseBase, input.position.xy) * aoOnGi")
        == 1);
}

TEST_CASE("A3d-1 material_debug shader 源树契约：消费 material_surface 单点派生，不手写 F0/diffuse 公式")
{
    const std::string code = stripComments(readShader("material_debug.comp.slang"));
    REQUIRE_MESSAGE(!code.empty(), "读不到 material_debug.comp.slang 源");
    // 必须走共享派生入口（surfaceMaterialFromExt 内部 = canonicalFromFields → deriveMaterialLobes）。
    CHECK(countAll(code, "import material_surface;") == 1);
    CHECK(countAll(code, "surfaceMaterialFromExt(") == 1);
    CHECK(countAll(code, "readSurfaceMaterialExt(") == 1);
    // 禁止手写第二份材质公式（F0 / lobeLerp / 金属-漫折射分账字面量）。
    for (const char* banned : {"iorToF0(", "lobeLerp(", "deriveMaterialLobes(", "0.04",
             "metallic", "albedo *", "(1.0 -"} ) {
        CHECK_MESSAGE(countAll(code, banned) == 0,
            "material_debug.comp.slang 手写了材质公式片段 `" << banned << "`");
    }
    // 视图编码与天空清零：四种视图常量存在于源（C++ MaterialDebugView 编码 1..4）。
    for (const char* k : {"kMaterialDebugDiffuseBase = 1u", "kMaterialDebugSpecF0 = 2u",
             "kMaterialDebugTransmission = 3u", "kMaterialDebugRoughness = 4u"})
        CHECK(countAll(code, k) >= 1);
    CHECK(countAll(code, "dot(posSample.xyz, posSample.xyz) < 1e-10") == 1);
    CHECK(countAll(code, "float4(0.0, 0.0, 0.0, 0.0)") >= 1);
}

// ── ② 设备端探针：协议（与 tests/shaders/material_lobes.comp.slang 同步）────────────
constexpr uint32_t kInFloats = 25;
constexpr uint32_t kOutFloats = 21;
constexpr float kSentinel = -12345.5f;

using In = std::array<float, kInFloats>;
using Out = std::array<float, kOutFloats>;

struct LobeCase
{
    In in{};
    Out expected{};
};

// 独立契约参考：纯 float 实现，不经过 C++ 镜像（也不 include 它）。
float refSat(float x)
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);  // clamp(x,0,1)
}

float refClamp(float x, float lo, float hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

float refLerp(float x, float y, float a)
{
    volatile float xa = x * (1.0f - a);  // volatile：挡 FMA 收缩
    volatile float ya = y * a;
    return xa + ya;
}

float refF0(float ior)
{
    const float clamped = ior > 1.0f ? ior : 1.0f;
    const float f = (clamped - 1.0f) / (clamped + 1.0f);
    return f * f;
}

Out reference(const In& in)
{
    const float alb = in[0], alb1 = in[1], alb2 = in[2];
    const float metallic = in[3], roughness = in[4];
    const float ior = in[8], transmission = in[9], clearcoat = in[10], ccRough = in[11];
    const float sh0 = in[12], sh1 = in[13], sh2 = in[14], sheenRough = in[15];
    const int model = static_cast<int>(in[16]);
    const float wAmount = in[17], wThick = in[18];
    const float wA0 = in[19], wA1 = in[20], wA2 = in[21];
    const float wIor = in[22], wRough = in[23];

    // 水膜 overlay（与契约同式：有限性守卫先于任何算术，非有限 ⟹ 中性）。
    const bool wetFinite = std::isfinite(wAmount) && std::isfinite(wThick)
        && std::isfinite(wA0) && std::isfinite(wA1) && std::isfinite(wA2)
        && std::isfinite(wIor) && std::isfinite(wRough);
    const float amt = wetFinite ? refSat(wAmount) : 0.0f;
    float ca = alb, cb = alb1, cc = alb2, cr = roughness, ci = ior;
    if (amt > 0.0f)
    {
        const float t = wThick > 0.0f ? wThick : 0.0f;
        const float e0 = std::exp(-(wA0 > 0.0f ? wA0 : 0.0f) * t);
        const float e1 = std::exp(-(wA1 > 0.0f ? wA1 : 0.0f) * t);
        const float e2 = std::exp(-(wA2 > 0.0f ? wA2 : 0.0f) * t);
        ca = refLerp(alb, alb * e0, amt);
        cb = refLerp(alb1, alb1 * e1, amt);
        cc = refLerp(alb2, alb2 * e2, amt);
        cr = refLerp(roughness, refClamp(wRough, 0.04f, 1.0f), amt);
        ci = refLerp(ior, wIor > 1.0f ? wIor : 1.0f, amt);
    }

    Out o{};
    o[14] = amt;  // wetFilm 掩膜（守卫后）
    // 逐对象 tag → 显式模型：0..4 原样，越界回落 0（OpaquePbr）。
    const uint tag = static_cast<uint>(in[24]);
    o[20] = tag <= 4u ? float(tag) : 0.0f;
    o[15] = ca;
    o[16] = cb;
    o[17] = cc;
    o[18] = cr;
    o[19] = ci;

    const float m = refClamp(metallic, 0.0f, 1.0f);
    const float T = refSat(transmission);
    if (model == 3 || model == 4)  // unlit / water：除掩膜外全零
        return o;

    o[6] = refClamp(cr, 0.04f, 1.0f);
    o[7] = refSat(clearcoat);
    o[8] = refClamp(ccRough, 0.04f, 1.0f);
    o[9] = refSat(sh0);
    o[10] = refSat(sh1);
    o[11] = refSat(sh2);
    o[12] = refClamp(sheenRough, 0.04f, 1.0f);

    if (model == 2)  // 植被
    {
        o[0] = ca;
        o[1] = cb;
        o[2] = cc;
        o[3] = 0.04f;
        o[4] = 0.04f;
        o[5] = 0.04f;
        return o;
    }

    o[0] = ca * (1.0f - m) * (1.0f - T);
    o[1] = cb * (1.0f - m) * (1.0f - T);
    o[2] = cc * (1.0f - m) * (1.0f - T);
    o[13] = T;
    const float d0 = refLerp(0.04f, ca, m);
    const float d1 = refLerp(0.04f, cb, m);
    const float d2 = refLerp(0.04f, cc, m);
    if (model == 1)  // 透射：F0(ior) 按 T 外插
    {
        o[3] = refLerp(d0, refF0(ci), T);
        o[4] = refLerp(d1, refF0(ci), T);
        o[5] = refLerp(d2, refF0(ci), T);
    }
    else
    {
        o[3] = d0;
        o[4] = d1;
        o[5] = d2;
    }
    return o;
}

// 向量选择规则（逐位判据的前提）：插值只在「a ∈ {0, 0.5, 1} 且 y−x 可精确表示」时
// 与代数形无关（x·(1−a)+y·a 与 x+(y−x)·a 在乘 2 的幂与精确差下逐位相同）。albedo 取
// 0.04±0.02 这类值让 lerp(0.04, albedo, m) 的差精确；ior 取 1.5（F0 与 0.04 的差由
// Sterbenz 引理精确）。这样任何编译器/驱动的规范形都给出同一读数。
In baseInput()
{
    In in{};
    in[0] = 0.08f;  // 0.08 − 0.04 = 0.04 精确
    in[1] = 0.02f;  // 0.04 − 0.02 = 0.02 精确
    in[2] = 0.08f;
    in[3] = 0.0f;   // metallic
    in[4] = 0.5f;   // roughness
    in[5] = 0.75f;  // emissive（派生不读，仅证明不泄漏）
    in[6] = 0.5f;
    in[7] = 0.25f;
    in[8] = 1.5f;   // ior
    in[9] = 0.0f;   // transmission
    in[10] = 0.5f;  // clearcoat
    in[11] = 0.5f;  // clearcoatRoughness
    in[12] = 0.25f; // sheenColor
    in[13] = 0.5f;
    in[14] = 0.125f;
    in[15] = 0.5f;  // sheenRoughness
    in[16] = 0.0f;  // model = OpaquePbr
    in[24] = 0.0f;  // surfaceModel tag = OpaquePbr
    return in;
}

std::vector<LobeCase> makeCases()
{
    std::vector<In> ins;
    ins.push_back(baseInput());

    In metal = baseInput();
    metal[3] = 1.0f;
    metal[4] = 0.02f;
    ins.push_back(metal);

    In metalRough = metal;
    metalRough[4] = 2.0f;
    ins.push_back(metalRough);

    In glass = baseInput();
    glass[9] = 1.0f;
    glass[16] = 1.0f;
    ins.push_back(glass);

    In halfGlass = glass;
    halfGlass[3] = 0.5f;
    halfGlass[9] = 0.5f;
    halfGlass[8] = 1.5f;  // F0(1.5) 与电介质 F0 的差由 Sterbenz 精确
    ins.push_back(halfGlass);

    In veg = baseInput();
    veg[3] = 1.0f;   // 被忽略
    veg[9] = 0.5f;   // 被忽略
    veg[16] = 2.0f;
    ins.push_back(veg);

    In unlit = baseInput();
    unlit[10] = 2.0f;
    unlit[16] = 3.0f;
    unlit[17] = 1.0f;   // 水膜掩膜仍报事实
    unlit[22] = 2.0f;   // 水膜目标值取差精确的档（见 baseInput 的规则）
    unlit[23] = 0.25f;
    ins.push_back(unlit);

    In water = unlit;
    water[16] = 4.0f;
    ins.push_back(water);

    In wetFull = baseInput();
    wetFull[17] = 1.0f;
    wetFull[18] = 0.75f;
    wetFull[22] = 2.0f;
    wetFull[23] = 0.25f;
    ins.push_back(wetFull);

    In wetHalf = wetFull;
    wetHalf[17] = 0.5f;
    ins.push_back(wetHalf);

    In wetZero = wetFull;  // amount=0：其余水膜字段非零也必须恒等
    wetZero[17] = 0.0f;
    ins.push_back(wetZero);

    In wetNeg = wetFull;
    wetNeg[17] = -1.0f;
    ins.push_back(wetNeg);

    In badTag = baseInput();
    badTag[24] = 7.0f;  // 越界 tag：surfaceModelFromTag 必须回落 OpaquePbr(0)
    ins.push_back(badTag);

    In waterTag = baseInput();
    waterTag[24] = 4.0f;  // 合法 tag 原样映射（不是回落）
    ins.push_back(waterTag);

    In wetNan = wetFull;
    wetNan[17] = std::numeric_limits<float>::quiet_NaN();  // 非有限 ⟹ 守卫回落中性
    ins.push_back(wetNan);

    In clamps = baseInput();
    clamps[3] = -1.0f;
    clamps[4] = -1.0f;
    clamps[8] = 0.5f;
    clamps[9] = 2.0f;
    clamps[10] = 2.0f;
    clamps[11] = -1.0f;
    clamps[12] = -1.0f;
    clamps[13] = 2.0f;
    clamps[15] = 2.0f;
    clamps[16] = 1.0f;
    ins.push_back(clamps);

    std::vector<LobeCase> cases;
    cases.reserve(ins.size());
    for (const In& in : ins)
    {
        LobeCase c{};
        c.in = in;
        c.expected = reference(in);
        cases.push_back(c);
    }
    return cases;
}

TEST_CASE("探针参考实现自检：闭式锚点先钉住 reference()，防止参考与 shader 一起错")
{
    // 这是“期望值独立于实现”的元判据：reference 是手写的第二实现，它自己也要有锚。
    const std::vector<LobeCase> cases = makeCases();
    REQUIRE(cases.size() == 16);  // 原 13 + badTag / waterTag / wetNan
    const Out& c0 = cases[0].expected;
    CHECK(c0[0] == 0.08f);  // diffuse = albedo（电介质、无透射）
    CHECK(c0[1] == 0.02f);
    CHECK(c0[2] == 0.08f);
    CHECK(c0[3] == 0.04f);  // spec = 0.04
    CHECK(c0[6] == 0.5f);
    const Out& cUnlit = cases[6].expected;
    for (uint32_t i = 0; i < 14; ++i)
        CHECK(cUnlit[i] == 0.0f);
    CHECK(cUnlit[14] == 1.0f);  // 掩膜
    const Out& cMetal = cases[1].expected;
    CHECK(cMetal[0] == 0.0f);
    CHECK(cMetal[3] == 0.08f);  // spec = albedo
    CHECK(cMetal[6] == 0.04f);
    // tag 映射：基例 0；越界 7 回落 0；合法 4 原样。三枚一起才区分「映射」与「恒 0」。
    CHECK(cases[0].expected[20] == 0.0f);
    const Out& cBadTag = cases[12].expected;
    CHECK(cBadTag[20] == 0.0f);
    const Out& cWaterTag = cases[13].expected;
    CHECK(cWaterTag[20] == 4.0f);
    // 非有限水膜：守卫后掩膜 = 0，canonical 三个回写字段逐位不变。
    const Out& cWetNan = cases[14].expected;
    CHECK(cWetNan[14] == 0.0f);
    CHECK(cWetNan[15] == cases[0].expected[15]);
    CHECK(cWetNan[16] == cases[0].expected[16]);
    CHECK(cWetNan[17] == cases[0].expected[17]);
    CHECK(cWetNan[18] == cases[0].expected[18]);
    CHECK(cWetNan[19] == cases[0].expected[19]);
}

std::vector<float> runCases(const std::vector<LobeCase>& cases)
{
    REQUIRE_MESSAGE(!cases.empty(), "空 case 集（哨兵断言会恒真）");
    const Fixture fx;
    const uint32_t n = static_cast<uint32_t>(cases.size());

    std::vector<float> input(static_cast<size_t>(n) * kInFloats);
    std::vector<float> sentinel(static_cast<size_t>(n) * kOutFloats, kSentinel);
    for (uint32_t i = 0; i < n; ++i)
    {
        std::memcpy(input.data() + static_cast<size_t>(i) * kInFloats, cases[i].in.data(),
            kInFloats * sizeof(float));
        for (uint32_t slot = 0; slot < kOutFloats; ++slot)
            REQUIRE_MESSAGE(cases[i].expected[slot] != kSentinel,
                "case[" << i << "] 槽 " << slot << " 的期望值 = 哨兵 ⟹ 该槽的未写锚点会静默失效");
    }
    const auto toBytes = [](const std::vector<float>& v) {
        std::vector<uint8_t> bytes(v.size() * sizeof(float));
        std::memcpy(bytes.data(), v.data(), bytes.size());
        return bytes;
    };

    auto inImg = makeImage(fx, vk::Format::eR32Sfloat, n * kInFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    auto outImg = makeImage(fx, vk::Format::eR32Sfloat, n * kOutFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    writeImage(fx, inImg, toBytes(input));
    writeImage(fx, outImg, toBytes(sentinel));

    // 判据 ⓪ 前半：先回读哨兵，再 dispatch。
    const auto primed = readImage(fx, outImg);
    REQUIRE(primed.size() == sentinel.size() * sizeof(float));
    for (size_t i = 0; i < sentinel.size(); ++i)
    {
        float got = 0.0f;
        std::memcpy(&got, primed.data() + i * sizeof(float), sizeof(float));
        REQUIRE_MESSAGE(got == kSentinel,
            "哨兵未生效：输出槽 " << i << " 读到 " << got << "（应为 " << kSentinel << "）");
    }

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
    for (uint32_t i = 0; i < 2u; ++i)
    {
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

    std::ifstream f(KDX_TEST_SHADER_DIR "/material_lobes.comp.spv",
        std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(),
        "打不开 material_lobes.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
    std::vector<char> spvBytes(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    f.read(spvBytes.data(), static_cast<std::streamsize>(spvBytes.size()));
    const std::vector<uint32_t> code(reinterpret_cast<const uint32_t*>(spvBytes.data()),
        reinterpret_cast<const uint32_t*>(spvBytes.data()) + spvBytes.size() / 4);
    vk::ShaderModuleCreateInfo mi{};
    mi.setCode(code);
    const vk::raii::ShaderModule mod(fx.device(), mi);

    vk::PipelineShaderStageCreateInfo st{};
    st.stage = vk::ShaderStageFlagBits::eCompute;
    st.module = *mod;
    st.pName = "main";
    vk::ComputePipelineCreateInfo ci{};
    ci.stage = st;
    ci.layout = *pipeLayout;
    const vk::raii::Pipeline pipe(fx.device(), nullptr, ci);

    const auto barrier = [](const vk::raii::Image& image, vk::PipelineStageFlags2 srcStage,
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
        std::array pre{
            barrier(inImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageRead),
            barrier(outImg.image, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
                vk::AccessFlagBits2::eShaderStorageWrite),
        };
        vk::DependencyInfo dep0{};
        dep0.setImageMemoryBarriers(pre);
        cmd.pipelineBarrier2(dep0);
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipe);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *pipeLayout, 0, *sets[0], {});
        cmd.dispatch(n, 1, 1);  // [numthreads(1,1,1)]
        const auto post = barrier(outImg.image, vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eShaderStorageWrite, vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferRead);
        vk::DependencyInfo dep1{};
        dep1.setImageMemoryBarriers(post);
        cmd.pipelineBarrier2(dep1);
    });

    const auto outBytes = readImage(fx, outImg);
    REQUIRE(outBytes.size() == sentinel.size() * sizeof(float));
    std::vector<float> result(sentinel.size());
    std::memcpy(result.data(), outBytes.data(), outBytes.size());

    int unwritten = 0;
    for (const float v : result)
        if (v == kSentinel)
            ++unwritten;
    CHECK_MESSAGE(unwritten == 0, unwritten << " 个输出槽仍是哨兵 ⟹ compute 未写目标");

    MESSAGE("设备 " << fx.deviceName() << "，case 数 " << n);
    for (uint32_t i = 0; i < n; ++i)
    {
        INFO("case[" << i << "]");
        for (uint32_t slot = 0; slot < kOutFloats; ++slot)
        {
            const float got = result[static_cast<size_t>(i) * kOutFloats + slot];
            const float want = cases[i].expected[slot];
            INFO("output slot " << slot);
            CHECK_MESSAGE(got != kSentinel, "该槽仍是哨兵 ⟹ shader 没写它");
            const uint32_t gotBits = std::bit_cast<uint32_t>(got);
            const uint32_t wantBits = std::bit_cast<uint32_t>(want);
            CHECK_MESSAGE(gotBits == wantBits,
                "逐位不符：got " << got << " (0x" << std::hex << gotBits << ") want " << want
                                 << " (0x" << wantBits << ")" << std::dec);
        }
    }
    return result;
}

TEST_SUITE("gpu") {
TEST_CASE("MaterialLobes 设备端逐位：真 shader 模块与独立 C++ 契约实现一致")
{
    runCases(makeCases());
}
}  // TEST_SUITE("gpu")

}  // namespace Knodax::testing::material_lobes
