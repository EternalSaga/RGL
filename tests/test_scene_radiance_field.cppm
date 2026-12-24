module;
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>  // VK_QUEUE_FAMILY_IGNORED（rlvk 不含宏）
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_scene_radiance_field —— 统一场景辐亮度场（W-C1）的纯契约判据 + 设备端逐位探针。
 *
 * ## 三层判据，缺一都有洞
 *
 *  ① **源树契约**（无设备）：`rgl/shaders/scene_radiance_field.slang` 零 binding / 零 import /
 *     不重定义既有场类型（RtgiProbeGridCell / RtgiSkyCell / RtgiSkyBaseFace / ray 类型）/
 *     头部 16 个标量字段与探针 8 个标量字段逐名在场且无多余字段 / 常量锚点逐值。
 *     uvw 与 `rtgi_volume_field.slang` 的坐标式文本逐字相同（那条是有 binding 的既有链，
 *     这里是无 binding 版本；语义由下面的设备探针验）。
 *  ② **反射生成物**（无设备）：`scene_radiance_field_types_generated` 的 sizeof/offsetof
 *     与手算闭式（4B 标量紧排）一致、常量值与手写字面量一致。期望值不抄 schema。
 *  ③ **设备端探针**（`TEST_SUITE("gpu")`）：`tests/shaders/scene_radiance_field.comp.slang`
 *     import **真模块**，对每组合成输入算 uvw / 三线性抽头 / 探针下标，与测试里独立重写的
 *     契约参考实现逐位对拍。只有 ① = 公式写错没人知道；只有 ③ = 布局漂了没有读数。
 *
 * ## 期望值独立于实现
 *
 * 参考实现按文件头契约公式重写，不调用 C++ 生成物里的任何函数（生成物只有 struct/常量）。
 * 用例向量全是二进制可精确表示的值（res 整数、t ∈ {0, 0.5, 1}、uvw 取 1/16 的倍数），
 * 让 mul/add 与 FMA 收缩给出同一读数。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *  M1 `scene_radiance_field.slang::sceneRadianceFieldUvw` 的 `res - 1.0` 改成 `res`
 *     → 设备探针 uvw 槽红（区间内 case 期望非半格值）。
 *  M2 `sceneRadianceFieldTap` 的 x/y 权重对调（w100 ↔ w010 交换）
 *     → 设备探针权重槽红（res=(8,4,2) 的混合 case）。
 *  M3 `kSceneRadianceFieldFlagSunInSkySH` 的 32u 改成 33u → 源树常量用例红。
 *  M4 `scene_radiance_field_schema.lua` 的 `version` offset 4 改成 8 → `just reflect` 直接
 *     [FAIL]（validateSlangVertexLayout 与 .slang 实查偏移不等），不会生成错位结构体。
 *
 * 实测记录（变异 + 还原后基线复跑）→ 交付报告；还原只准 `cp f.bak f`，不许 `git checkout --`。
 */

export module test_scene_radiance_field;

import rlstd;
import rlvk;
import test_support;
import test_device_primitives;
import scene_radiance_field_types_generated;

using namespace RGL;

namespace RGL::testing::scene_radiance_field {

using testing::gpu::Fixture;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

// ── 源树读取（同 test_material_lobes：路径拼空时 ifstream 静默给空串）────────────────
std::string readShader(const std::string& file)
{
    std::ifstream in(std::string(RGL_SHADER_SRC_DIR) + "/" + file);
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

// `struct <name> { … };` 的体内文本；找不到（或被调名是别的 struct 的前缀）返回空。
std::string structBody(const std::string& code, const std::string& name)
{
    const std::string head = "struct " + name;
    size_t p = code.find(head);
    while (p != std::string::npos && p + head.size() < code.size()
        && !std::isspace(static_cast<unsigned char>(code[p + head.size()])))
        p = code.find(head, p + 1);
    if (p == std::string::npos)
        return {};
    const size_t open = code.find('{', p);
    const size_t close = code.find("};", open);
    if (open == std::string::npos || close == std::string::npos)
        return {};
    return code.substr(open + 1, close - open - 1);
}

// `static const uint <名> = <十进制>u?;` → 名→值（与 rules_reflection 面 3 同一书写面）。
std::map<std::string, uint32_t> shaderConsts(const std::string& code)
{
    std::map<std::string, uint32_t> out;
    const std::string key = "static const uint ";
    size_t pos = 0;
    while ((pos = code.find(key, pos)) != std::string::npos)
    {
        const size_t nameStart = pos + key.size();
        const size_t eq = code.find('=', nameStart);
        const size_t semi = code.find(';', eq);
        if (eq == std::string::npos || semi == std::string::npos)
            break;
        const std::string name = code.substr(nameStart, code.find(' ', nameStart) - nameStart);
        std::string value = code.substr(eq + 1, semi - eq - 1);
        value.erase(std::remove_if(value.begin(), value.end(),
                        [](unsigned char c) { return std::isspace(c) != 0 || c == 'u'; }),
            value.end());
        out[name] = static_cast<uint32_t>(std::stoul(value));
        pos = semi;
    }
    return out;
}

// ── ① 源树契约 ─────────────────────────────────────────────────────────────────────
TEST_CASE("SceneRadianceField 契约：零 binding / 零 import / 不重定义既有场类型")
{
    const std::string src = readShader("scene_radiance_field.slang");
    REQUIRE_MESSAGE(!src.empty(), "读不到 scene_radiance_field.slang（路径空 = 后面所有判据静默）");
    const std::string code = stripComments(src);

    // 纯契约：一条 import / 一条绑定 / 一个资源类型都不许有。
    CHECK(countAll(code, "import ") == 0);
    for (const char* banned : {"[[vk::binding", "ConstantBuffer<", "Texture2D", "Texture3D",
             "SamplerState", "StructuredBuffer", "RWTexture", "ByteAddressBuffer"})
        CHECK_MESSAGE(countAll(code, banned) == 0, "纯契约模块里出现资源形态 `" << banned << "`");

    // 不 import scene、不读 RtgiParamsBlock（网格几何是参数，不是本模块的真相源）。
    for (const char* banned : {"import scene", "RtgiParamsBlock", "readRtgiParams"})
        CHECK_MESSAGE(countAll(code, banned) == 0, "出现场景耦合 `" << banned << "`");

    // 不重定义既有契约：漫反射 cell / 天空表 / ray 类型全部复用。
    for (const char* banned : {"struct RtgiProbeGridCell", "struct RtgiSkyCell",
             "struct RtgiSkyBaseFace", "struct RtgiProbeGridColor",
             "struct RtgiProbeGridInstance", "struct RtgiEmissiveSample", "RayDesc",
             "RaytracingAccelerationStructure", "rayQuery"})
        CHECK_MESSAGE(countAll(code, banned) == 0, "重定义了既有类型 `" << banned << "`");

    // 必需的契约面在场：两个 schema struct + 非 schema tap + 三个纯函数。
    for (const char* need : {"struct SceneRadianceFieldHeader", "struct SceneSpecularProbe\n",
             "struct SceneRadianceFieldTap", "float3 sceneRadianceFieldUvw(",
             "SceneRadianceFieldTap sceneRadianceFieldTap(",
             "uint sceneRadianceFieldProbeIndex(",
             "float3 sceneRadianceFieldCubeFaceDir(",
             "bool sceneRadianceFieldCovers(",
             "float sceneSpecularRoughnessToLod(",
             "uint sceneSpecularProbeBaseLayer(",
             "uint sceneSpecularProbeFaceLayer("})
        CHECK_MESSAGE(countAll(code, need) == 1, "缺契约声明 `" << need << "`");
}

TEST_CASE("SceneRadianceField 头部/探针：全 4B 标量、字段逐名且无多余字段")
{
    const std::string src = readShader("scene_radiance_field.slang");
    REQUIRE_MESSAGE(!src.empty(), "读不到 scene_radiance_field.slang");
    const std::string code = stripComments(src);

    const std::string header = structBody(code, "SceneRadianceFieldHeader");
    REQUIRE_MESSAGE(!header.empty(), "解析不到 SceneRadianceFieldHeader 的字段体");
    const char* headerFields[] = {"magic", "version", "flags", "bounceCount",
        "diffuseProbeCount", "specularProbeCount", "specularFaceSize", "specularMipCount",
        "specularAtlasLayers", "skyFallbackMode", "units", "envIntensity", "specularAtlasProbes",
        "reserved1", "reserved2", "reserved3"};
    for (const char* f : headerFields)
        CHECK_MESSAGE(countAll(header, std::string(f) + ";") == 1, "头部字段 `" << f << "` 不在场");
    // 16 个字段 = 16 个分号：多一个 = 有人加了字段却没进 schema/测试。
    CHECK(countAll(header, ";") == 16);
    CHECK(countAll(header, "float3") == 0);  // 全标量：vec 的尺寸对齐是编译器口径
    CHECK(countAll(header, "float4") == 0);
    // 网格几何不在这里抄第二份（origin/extent/res 是 uvw/tap 的参数）。
    CHECK(countAll(header, "origin") == 0);
    CHECK(countAll(header, "extent") == 0);

    const std::string probe = structBody(code, "SceneSpecularProbe");
    REQUIRE_MESSAGE(!probe.empty(), "解析不到 SceneSpecularProbe 的字段体");
    const char* probeFields[] = {"posX", "posY", "posZ", "radius", "atlasLayer", "flags",
        "pad0", "pad1"};
    for (const char* f : probeFields)
        CHECK_MESSAGE(countAll(probe, std::string(f) + ";") == 1, "探针字段 `" << f << "` 不在场");
    CHECK(countAll(probe, ";") == 8);
    CHECK(countAll(probe, "float3") == 0);

    // 非 schema 的 tap：int3 base + 8 个权重，角序 x 最快。
    const std::string tap = structBody(code, "SceneRadianceFieldTap");
    REQUIRE_MESSAGE(!tap.empty(), "解析不到 SceneRadianceFieldTap 的字段体");
    CHECK(countAll(tap, "int3 base;") == 1);
    for (const char* w : {"w000", "w100", "w010", "w110", "w001", "w101", "w011", "w111"})
        CHECK_MESSAGE(countAll(tap, std::string(w) + ";") == 1, "缺权重 `" << w << "`");
    CHECK(countAll(tap, ";") == 9);
}

TEST_CASE("SceneRadianceField 常量锚点：与 schema/生成物同一组手写字面量")
{
    const std::string src = readShader("scene_radiance_field.slang");
    REQUIRE_MESSAGE(!src.empty(), "读不到 scene_radiance_field.slang");
    const std::map<std::string, uint32_t> c = shaderConsts(stripComments(src));

    const std::map<std::string, uint32_t> want{
        {"kSceneRadianceFieldMagic", 0x31465253u},  // 'SRF1' 小端
        {"kSceneRadianceFieldVersion", 3u},
        {"kSceneSpecularCubeFaceCount", 6u},
        {"kSceneRadianceFieldFlagDiffuse", 1u << 0},
        {"kSceneRadianceFieldFlagSpecular", 1u << 1},
        {"kSceneRadianceFieldFlagSkyFallbackSkybox", 1u << 2},
        {"kSceneRadianceFieldFlagSkyFallbackSkyTable", 1u << 3},
        {"kSceneRadianceFieldFlagIncludesDirect", 1u << 4},
        {"kSceneRadianceFieldFlagSunInSkySH", 1u << 5},
        {"kSceneRadianceFieldFlagEnvIntensityAtBake", 1u << 6},
        {"kSceneRadianceFieldSkyFallbackNone", 0u},
        {"kSceneRadianceFieldSkyFallbackSkybox", 1u},
        {"kSceneRadianceFieldSkyFallbackSkyTable", 2u},
        {"kSceneRadianceFieldUnitsRadianceProjection", 0u},
        {"kSceneRadianceFieldUnitsIrradianceReserved", 1u},
        {"kSceneSpecularProbeFlagValid", 1u << 0},
        {"kSceneSpecularProbeFlagFellBackToSkybox", 1u << 1},
    };
    for (const auto& [name, value] : want)
    {
        const auto it = c.find(name);
        REQUIRE_MESSAGE(it != c.end(), "shader 缺常量锚点 " << name);
        CHECK_MESSAGE(it->second == value, name << " = " << it->second << "，期望 " << value);
    }
}

TEST_CASE("SceneRadianceField uvw 与 rtgi_volume_field 的坐标口径逐字同式")
{
    const std::string field = readShader("scene_radiance_field.slang");
    const std::string volume = readShader("rtgi_volume_field.slang");
    REQUIRE_MESSAGE(!field.empty(), "读不到 scene_radiance_field.slang");
    REQUIRE_MESSAGE(!volume.empty(), "读不到 rtgi_volume_field.slang");
    // 坐标换算的唯一闭式：改一处必须两处同改（语义另由设备探针验）。
    const std::string expr = "(t * (res - float3(1.0, 1.0, 1.0)) + float3(0.5, 0.5, 0.5)) / res";
    CHECK(countAll(stripComments(field), expr) == 1);
    CHECK(countAll(stripComments(volume), expr) == 1);
}

// ── ② 反射生成物：期望值 = 「4B 标量紧排」的闭式算术，不抄 schema ───────────────────
TEST_CASE("SceneRadianceField 生成物：sizeof/offsetof 与手算闭式一致")
{
    // 头部 = 16 个 4B 标量 → 第 i 个字段偏移 4i，总 64B。
    CHECK(sizeof(SceneRadianceFieldHeader) == 64);
    CHECK(offsetof(SceneRadianceFieldHeader, magic) == 0);
    CHECK(offsetof(SceneRadianceFieldHeader, version) == 4);
    CHECK(offsetof(SceneRadianceFieldHeader, flags) == 8);
    CHECK(offsetof(SceneRadianceFieldHeader, bounceCount) == 12);
    CHECK(offsetof(SceneRadianceFieldHeader, diffuseProbeCount) == 16);
    CHECK(offsetof(SceneRadianceFieldHeader, specularProbeCount) == 20);
    CHECK(offsetof(SceneRadianceFieldHeader, specularFaceSize) == 24);
    CHECK(offsetof(SceneRadianceFieldHeader, specularMipCount) == 28);
    CHECK(offsetof(SceneRadianceFieldHeader, specularAtlasLayers) == 32);
    CHECK(offsetof(SceneRadianceFieldHeader, skyFallbackMode) == 36);
    CHECK(offsetof(SceneRadianceFieldHeader, units) == 40);
    CHECK(offsetof(SceneRadianceFieldHeader, envIntensity) == 44);
    CHECK(offsetof(SceneRadianceFieldHeader, specularAtlasProbes) == 48);
    CHECK(offsetof(SceneRadianceFieldHeader, reserved1) == 52);
    CHECK(offsetof(SceneRadianceFieldHeader, reserved2) == 56);
    CHECK(offsetof(SceneRadianceFieldHeader, reserved3) == 60);

    // 镜面探针 = 8 个 4B 标量 → 32B。
    CHECK(sizeof(SceneSpecularProbe) == 32);
    CHECK(offsetof(SceneSpecularProbe, posX) == 0);
    CHECK(offsetof(SceneSpecularProbe, posY) == 4);
    CHECK(offsetof(SceneSpecularProbe, posZ) == 8);
    CHECK(offsetof(SceneSpecularProbe, radius) == 12);
    CHECK(offsetof(SceneSpecularProbe, atlasLayer) == 16);
    CHECK(offsetof(SceneSpecularProbe, flags) == 20);
    CHECK(offsetof(SceneSpecularProbe, pad0) == 24);
    CHECK(offsetof(SceneSpecularProbe, pad1) == 28);

    // 生成物常量 = schema 声明；与 shader 锚点的一致性由 ① 的另一半钉住。
    CHECK(kSceneRadianceFieldMagic == 0x31465253u);
    CHECK(kSceneRadianceFieldVersion == 3u);
    CHECK(kSceneSpecularCubeFaceCount == 6u);
    CHECK(kSceneRadianceFieldFlagDiffuse == 1u);
    CHECK(kSceneRadianceFieldFlagSpecular == 2u);
    CHECK(kSceneRadianceFieldFlagSkyFallbackSkybox == 4u);
    CHECK(kSceneRadianceFieldFlagSkyFallbackSkyTable == 8u);
    CHECK(kSceneRadianceFieldFlagIncludesDirect == 16u);
    CHECK(kSceneRadianceFieldFlagSunInSkySH == 32u);
    CHECK(kSceneRadianceFieldFlagEnvIntensityAtBake == 64u);
    CHECK(kSceneRadianceFieldSkyFallbackNone == 0u);
    CHECK(kSceneRadianceFieldSkyFallbackSkybox == 1u);
    CHECK(kSceneRadianceFieldSkyFallbackSkyTable == 2u);
    CHECK(kSceneRadianceFieldUnitsRadianceProjection == 0u);
    CHECK(kSceneRadianceFieldUnitsIrradianceReserved == 1u);
    CHECK(kSceneSpecularProbeFlagValid == 1u);
    CHECK(kSceneSpecularProbeFlagFellBackToSkybox == 2u);
}

// ── ③ 设备端探针：协议（与 tests/shaders/scene_radiance_field.comp.slang 同步）────────
constexpr uint32_t kInFloats = 15;
constexpr uint32_t kOutFloats = 27;
constexpr float kSentinel = -12345.5f;

using In = std::array<float, kInFloats>;
using Out = std::array<float, kOutFloats>;

struct FieldCase
{
    In in{};
    Out expected{};
};

struct RefTap
{
    int base[3]{};
    float w[8]{};
    uint32_t index = 0;
};

// 独立契约参考：纯 float 实现，按 scene_radiance_field.slang 文件头的公式重写。
void refUvw(const In& in, float out[3])
{
    for (int a = 0; a < 3; ++a)
    {
        const float ext = std::max(in[static_cast<size_t>(6 + a)], 1e-6f);
        const float t = std::min(
            std::max((in[static_cast<size_t>(a)] - in[static_cast<size_t>(3 + a)]) / ext, 0.0f), 1.0f);
        out[a] = (t * (in[static_cast<size_t>(9 + a)] - 1.0f) + 0.5f)
            / in[static_cast<size_t>(9 + a)];
    }
}

RefTap refTap(const float uvw[3], const In& in)
{
    float n[3], hi[3], g[3], lo[3], f[3];
    for (int a = 0; a < 3; ++a)
    {
        const float r = in[static_cast<size_t>(9 + a)];
        n[a] = r > 1.0f ? r : 1.0f;
        hi[a] = n[a] - 1.0f;
        g[a] = std::min(std::max(uvw[a] * n[a] - 0.5f, 0.0f), hi[a]);
        lo[a] = std::min(std::floor(g[a]), std::max(hi[a] - 1.0f, 0.0f));
        f[a] = g[a] - lo[a];
    }
    RefTap t{};
    for (int a = 0; a < 3; ++a)
        t.base[a] = static_cast<int>(lo[a]);
    const float iu = 1.0f - f[0];
    const float iv = 1.0f - f[1];
    const float iw = 1.0f - f[2];
    t.w[0] = iu * iv * iw;
    t.w[1] = f[0] * iv * iw;
    t.w[2] = iu * f[1] * iw;
    t.w[3] = f[0] * f[1] * iw;
    t.w[4] = iu * iv * f[2];
    t.w[5] = f[0] * iv * f[2];
    t.w[6] = iu * f[1] * f[2];
    t.w[7] = f[0] * f[1] * f[2];
    const uint32_t rx = static_cast<uint32_t>(n[0]);
    const uint32_t ry = static_cast<uint32_t>(n[1]);
    t.index = (static_cast<uint32_t>(t.base[2]) * ry + static_cast<uint32_t>(t.base[1])) * rx
        + static_cast<uint32_t>(t.base[0]);
    return t;
}

void writeTap(Out& o, size_t base, const RefTap& t)
{
    for (int a = 0; a < 3; ++a)
        o[base + static_cast<size_t>(a)] = static_cast<float>(t.base[a]);
    for (int i = 0; i < 8; ++i)
        o[base + 3 + static_cast<size_t>(i)] = t.w[i];
    o[base + 11] = static_cast<float>(t.index);
}

Out reference(const In& in)
{
    Out o{};
    float uvw[3];
    refUvw(in, uvw);
    for (int a = 0; a < 3; ++a)
        o[static_cast<size_t>(a)] = uvw[a];
    writeTap(o, 3, refTap(uvw, in));
    const float explicitUvw[3] = {in[12], in[13], in[14]};
    writeTap(o, 15, refTap(explicitUvw, in));
    return o;
}

In baseIn()
{
    In in{};
    in[0] = in[1] = in[2] = 0.5f;      // P
    in[3] = in[4] = in[5] = 0.0f;      // origin
    in[6] = in[7] = in[8] = 1.0f;      // extent
    in[9] = in[10] = in[11] = 4.0f;    // res
    in[12] = in[13] = in[14] = 0.5f;   // uvwExplicit
    return in;
}

std::vector<FieldCase> makeCases()
{
    std::vector<In> ins;
    ins.push_back(baseIn());

    In pLow = baseIn();  // P = 0 → t = 0；显式 uvw = 0 → 下角
    pLow[0] = pLow[1] = pLow[2] = 0.0f;
    pLow[12] = pLow[13] = pLow[14] = 0.0f;
    ins.push_back(pLow);

    In pHigh = baseIn();  // P = 1 → t = 1；显式 uvw = 1 → 上角
    pHigh[0] = pHigh[1] = pHigh[2] = 1.0f;
    pHigh[12] = pHigh[13] = pHigh[14] = 1.0f;
    ins.push_back(pHigh);

    In pOutside = baseIn();  // saturate 两端：负 → 0，>1 → 1
    pOutside[0] = pOutside[1] = pOutside[2] = -1.0f;
    pOutside[12] = pOutside[13] = pOutside[14] = 2.0f;
    ins.push_back(pOutside);

    In degenerate = baseIn();  // res = 1×1×1：单探针退化
    degenerate[9] = degenerate[10] = degenerate[11] = 1.0f;
    ins.push_back(degenerate);

    In res2 = baseIn();  // res = 2×2×2：f = 0.5，八角各 0.125
    res2[9] = res2[10] = res2[11] = 2.0f;
    ins.push_back(res2);

    In res2Mixed = res2;  // 显式 uvw = (0.75, 0.25, 0.5) → base (1,0,0)、f (0,0,0.5)
    res2Mixed[0] = 0.25f;
    res2Mixed[1] = 0.75f;
    res2Mixed[2] = 1.0f;
    res2Mixed[12] = 0.75f;
    res2Mixed[13] = 0.25f;
    res2Mixed[14] = 0.5f;
    ins.push_back(res2Mixed);

    In aniso = baseIn();  // res = 8×4×2：非立方格
    aniso[9] = 8.0f;
    aniso[10] = 4.0f;
    aniso[11] = 2.0f;
    ins.push_back(aniso);

    In anisoEdge = aniso;  // 上边界：g 被钳到 hi，base = hi−1、f = 1
    anisoEdge[0] = anisoEdge[1] = anisoEdge[2] = 1.0f;
    anisoEdge[12] = 0.9375f;
    anisoEdge[13] = 0.875f;
    anisoEdge[14] = 0.75f;
    ins.push_back(anisoEdge);

    In anisoMixed = aniso;  // 混合 f：base (2,2,0)、f (0.75, 0, 1)
    anisoMixed[12] = 0.40625f;
    anisoMixed[13] = 0.625f;
    anisoMixed[14] = 0.75f;
    ins.push_back(anisoMixed);

    In texelCenter = baseIn();  // 恰好落在纹素中心：g 为整数、f = 0
    texelCenter[12] = texelCenter[13] = texelCenter[14] = 0.375f;
    ins.push_back(texelCenter);

    In cornerTexel = baseIn();  // 第一个纹素中心
    cornerTexel[12] = cornerTexel[13] = cornerTexel[14] = 0.125f;
    ins.push_back(cornerTexel);

    std::vector<FieldCase> cases;
    cases.reserve(ins.size());
    for (const In& in : ins)
    {
        FieldCase c{};
        c.in = in;
        c.expected = reference(in);
        cases.push_back(c);
    }
    return cases;
}

TEST_CASE("探针参考实现自检：闭式锚点先钉住 reference()，防止参考与 shader 一起错")
{
    const std::vector<FieldCase> cases = makeCases();
    REQUIRE(cases.size() == 12);
    // case 0：res 4、P 与 uvw 都在格心 → uvw 0.5、base (1,1,1)、八角各 0.125、下标 21。
    const Out& c0 = cases[0].expected;
    CHECK(c0[0] == 0.5f);
    CHECK(c0[2] == 0.5f);
    CHECK(c0[3] == 1.0f);
    CHECK(c0[5] == 1.0f);
    CHECK(c0[6] == 0.125f);
    CHECK(c0[13] == 0.125f);
    CHECK(c0[14] == 21.0f);  // (1·4 + 1)·4 + 1
    // 退化 res = 1：单探针、权重全给 w000、下标 0。
    const Out& cd = cases[4].expected;
    CHECK(cd[3] == 0.0f);
    CHECK(cd[6] == 1.0f);
    CHECK(cd[14] == 0.0f);
    // res = 2、uvw = 0.5：八角各 0.125（不是中心权重）。
    const Out& c2 = cases[5].expected;
    CHECK(c2[6] == 0.125f);
    CHECK(c2[13] == 0.125f);
    // 显式 uvw = 1、res = 4：base 2、w111 = 1、下标 (2·4+2)·4+2 = 42。
    const Out& cu = cases[2].expected;
    CHECK(cu[15] == 2.0f);
    CHECK(cu[25] == 1.0f);
    CHECK(cu[26] == 42.0f);
    // 每个 case 的权重和 = 1（精确算术；本用例向量都是二进制精确值）。
    for (const FieldCase& c : cases)
    {
        float sumA = 0.0f;
        float sumB = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            sumA += c.expected[6 + static_cast<size_t>(i)];
            sumB += c.expected[18 + static_cast<size_t>(i)];
        }
        CHECK_MESSAGE(std::abs(sumA - 1.0f) < 1e-6f, "tapA 权重和 " << sumA);
        CHECK_MESSAGE(std::abs(sumB - 1.0f) < 1e-6f, "tapB 权重和 " << sumB);
    }
}

std::vector<float> runCases(const std::vector<FieldCase>& cases)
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
    pi.maxSets = 1;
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

    std::ifstream f(RGL_TEST_SHADER_DIR "/scene_radiance_field.comp.spv",
        std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(),
        "打不开 scene_radiance_field.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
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

// ── ④ C2c-0 镜面纯函数设备端探针（协议 = tests/shaders/scene_radiance_field_math.comp.slang）
constexpr uint32_t kMathInFloats = 16;
constexpr uint32_t kMathOutFloats = 7;
constexpr float kMathSentinel = -12345.5f;

using MathIn = std::array<float, kMathInFloats>;
using MathOut = std::array<float, kMathOutFloats>;

struct MathCase
{
    MathIn in{};
    MathOut expected{};
};

// 独立契约参考：按 scene_radiance_field.slang 注释里的公式重写，不调用生成物/被测 shader。
MathOut mathReference(const MathIn& in)
{
    MathOut o{};
    const float px = in[0], py = in[1], pz = in[2];
    const float ox = in[3], oy = in[4], oz = in[5];
    const float ex = in[6], ey = in[7], ez = in[8];
    o[0] = (px >= ox && py >= oy && pz >= oz && px <= ox + ex && py <= oy + ey
               && pz <= oz + ez)
        ? 1.0f
        : 0.0f;
    const float rough = std::min(std::max(in[9], 0.0f), 1.0f);
    const uint32_t mips = static_cast<uint32_t>(in[10]);
    o[1] = rough * static_cast<float>(mips > 1u ? mips - 1u : 0u);

    const uint32_t face = static_cast<uint32_t>(in[12]);
    const uint32_t x = static_cast<uint32_t>(in[13]);
    const uint32_t y = static_cast<uint32_t>(in[14]);
    const uint32_t size = std::max(static_cast<uint32_t>(in[15]), 1u);
    const float s = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 1.0f;
    const float t = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(size) - 1.0f;
    switch (face)
    {
    case 0: o[2] = 1.0f; o[3] = -t; o[4] = -s; break;
    case 1: o[2] = -1.0f; o[3] = -t; o[4] = s; break;
    case 2: o[2] = s; o[3] = 1.0f; o[4] = t; break;
    case 3: o[2] = s; o[3] = -1.0f; o[4] = -t; break;
    case 4: o[2] = s; o[3] = -t; o[4] = 1.0f; break;
    default: o[2] = -s; o[3] = -t; o[4] = -1.0f; break;
    }
    const uint32_t probe = static_cast<uint32_t>(in[11]);
    o[5] = static_cast<float>(probe * 6u);
    o[6] = static_cast<float>(probe * 6u + face);
    return o;
}

MathIn mathBaseIn()
{
    MathIn in{};
    in[0] = in[1] = in[2] = 0.5f;   // P
    in[3] = in[4] = in[5] = 0.0f;   // origin
    in[6] = in[7] = in[8] = 1.0f;   // extent
    in[9] = 0.5f;                   // roughness
    in[10] = 5.0f;                  // mipCount
    in[11] = 3.0f;                  // probeIndex
    in[12] = 0.0f;                  // face
    in[13] = 0.0f;                  // x
    in[14] = 0.0f;                  // y
    in[15] = 2.0f;                  // size
    return in;
}

std::vector<MathCase> makeMathCases()
{
    std::vector<MathIn> ins;
    // 六个面 × 四个尺寸/偏中心 texel（覆盖面序、方向符号与 (s,t) 手性）。
    const float sizes[4] = {1.0f, 2.0f, 4.0f, 8.0f};
    const float xs[4] = {0.0f, 1.0f, 2.0f, 7.0f};
    const float ys[4] = {0.0f, 0.0f, 1.0f, 6.0f};
    for (uint32_t face = 0; face < 6; ++face)
        for (int k = 0; k < 4; ++k)
        {
            MathIn in = mathBaseIn();
            in[12] = static_cast<float>(face);
            in[13] = xs[k];
            in[14] = ys[k];
            in[15] = sizes[k];
            ins.push_back(in);
        }
    // 覆盖判据：边界内/上/外、非零 origin。
    {
        MathIn onMin = mathBaseIn();
        onMin[0] = onMin[1] = onMin[2] = 0.0f;
        ins.push_back(onMin);
        MathIn onMax = mathBaseIn();
        onMax[0] = onMax[1] = onMax[2] = 1.0f;
        ins.push_back(onMax);
        MathIn outNeg = mathBaseIn();
        outNeg[0] = -0.001f;
        ins.push_back(outNeg);
        MathIn outY = mathBaseIn();
        outY[1] = 1.001f;
        ins.push_back(outY);
        MathIn outZ = mathBaseIn();
        outZ[2] = 2.0f;
        ins.push_back(outZ);
        MathIn shifted = mathBaseIn();
        shifted[0] = 2.0f; shifted[1] = 3.0f; shifted[2] = 3.0f;
        shifted[3] = -2.0f; shifted[4] = 1.0f; shifted[5] = -3.0f;
        shifted[6] = 4.0f; shifted[7] = 2.0f; shifted[8] = 6.0f;
        ins.push_back(shifted);
        MathIn shiftedOut = shifted;
        shiftedOut[0] = 2.01f;
        ins.push_back(shiftedOut);
    }
    // roughness→lod：上下钳位、0/1 退化边界。
    {
        MathIn neg = mathBaseIn();
        neg[9] = -0.5f;
        ins.push_back(neg);
        MathIn zero = mathBaseIn();
        zero[9] = 0.0f;
        ins.push_back(zero);
        MathIn quarter = mathBaseIn();
        quarter[9] = 0.25f;
        quarter[10] = 9.0f;
        ins.push_back(quarter);
        MathIn one = mathBaseIn();
        one[9] = 1.0f;
        one[10] = 2.0f;
        ins.push_back(one);
        MathIn over = mathBaseIn();
        over[9] = 2.0f;
        ins.push_back(over);
        MathIn zeroMips = mathBaseIn();
        zeroMips[10] = 0.0f;
        ins.push_back(zeroMips);
        MathIn oneMip = mathBaseIn();
        oneMip[10] = 1.0f;
        ins.push_back(oneMip);
    }
    // 层号公式：0/1/255 探针与 0/5 面。
    for (uint32_t probe : {0u, 1u, 255u})
        for (uint32_t face : {0u, 5u})
        {
            MathIn in = mathBaseIn();
            in[11] = static_cast<float>(probe);
            in[12] = static_cast<float>(face);
            ins.push_back(in);
        }
    std::vector<MathCase> cases;
    cases.reserve(ins.size());
    for (const MathIn& in : ins)
    {
        MathCase c{};
        c.in = in;
        c.expected = mathReference(in);
        cases.push_back(c);
    }
    return cases;
}

TEST_CASE("镜面纯函数参考实现自检：闭式锚点先钉住 reference()")
{
    const std::vector<MathCase> cases = makeMathCases();
    REQUIRE(cases.size() > 30);
    // 面 0 + size 2, x=0,y=0：s=t=-0.5 → +X:(1,0.5,0.5)。
    MathIn in = mathBaseIn();
    in[12] = 0.0f; in[13] = 0.0f; in[14] = 0.0f; in[15] = 2.0f;
    const MathOut o = mathReference(in);
    CHECK(o[0] == 1.0f);
    CHECK(o[1] == 2.0f);  // 0.5 × (5−1)
    CHECK(o[2] == 1.0f);
    CHECK(o[3] == 0.5f);
    CHECK(o[4] == 0.5f);
    CHECK(o[5] == 18.0f); // 3×6
    CHECK(o[6] == 18.0f);
    // −Y 面中心：size 1 → s=t=0 → (0,−1,0)。
    in = mathBaseIn();
    in[12] = 3.0f; in[15] = 1.0f; in[11] = 0.0f;
    const MathOut oy = mathReference(in);
    CHECK(oy[2] == 0.0f);
    CHECK(oy[3] == -1.0f);
    CHECK(oy[4] == 0.0f);
    CHECK(oy[5] == 0.0f);
    CHECK(oy[6] == 3.0f);
    // 覆盖边界：上边界算内、越界一点算外。
    in = mathBaseIn();
    in[0] = in[1] = in[2] = 1.0f;
    CHECK(mathReference(in)[0] == 1.0f);
    in[0] = 1.001f;
    CHECK(mathReference(in)[0] == 0.0f);
}

std::vector<float> runMathCases(const std::vector<MathCase>& cases)
{
    REQUIRE_MESSAGE(!cases.empty(), "空 case 集（哨兵断言会恒真）");
    const Fixture fx;
    const uint32_t n = static_cast<uint32_t>(cases.size());

    std::vector<float> input(static_cast<size_t>(n) * kMathInFloats);
    std::vector<float> sentinel(static_cast<size_t>(n) * kMathOutFloats, kMathSentinel);
    for (uint32_t i = 0; i < n; ++i)
    {
        std::memcpy(input.data() + static_cast<size_t>(i) * kMathInFloats, cases[i].in.data(),
            kMathInFloats * sizeof(float));
        for (uint32_t slot = 0; slot < kMathOutFloats; ++slot)
            REQUIRE_MESSAGE(cases[i].expected[slot] != kMathSentinel,
                "case[" << i << "] 槽 " << slot << " 的期望值 = 哨兵 ⟹ 该槽的未写锚点会静默失效");
    }
    const auto toBytes = [](const std::vector<float>& v) {
        std::vector<uint8_t> bytes(v.size() * sizeof(float));
        std::memcpy(bytes.data(), v.data(), bytes.size());
        return bytes;
    };
    auto inImg = makeImage(fx, vk::Format::eR32Sfloat, n * kMathInFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    auto outImg = makeImage(fx, vk::Format::eR32Sfloat, n * kMathOutFloats, 1,
        vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferDst
            | vk::ImageUsageFlagBits::eTransferSrc);
    writeImage(fx, inImg, toBytes(input));
    writeImage(fx, outImg, toBytes(sentinel));

    const auto primed = readImage(fx, outImg);
    REQUIRE(primed.size() == sentinel.size() * sizeof(float));
    for (size_t i = 0; i < sentinel.size(); ++i)
    {
        float got = 0.0f;
        std::memcpy(&got, primed.data() + i * sizeof(float), sizeof(float));
        REQUIRE_MESSAGE(got == kMathSentinel,
            "哨兵未生效：输出槽 " << i << " 读到 " << got << "（应为 " << kMathSentinel << "）");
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
    pi.maxSets = 1;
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

    std::ifstream f(RGL_TEST_SHADER_DIR "/scene_radiance_field_math.comp.spv",
        std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(),
        "打不开 scene_radiance_field_math.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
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
        cmd.dispatch(n, 1, 1);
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
        if (v == kMathSentinel)
            ++unwritten;
    CHECK_MESSAGE(unwritten == 0, unwritten << " 个输出槽仍是哨兵 ⟹ compute 未写目标");

    MESSAGE("设备 " << fx.deviceName() << "，镜面纯函数 case 数 " << n);
    for (uint32_t i = 0; i < n; ++i)
    {
        INFO("math case[" << i << "]");
        for (uint32_t slot = 0; slot < kMathOutFloats; ++slot)
        {
            const float got = result[static_cast<size_t>(i) * kMathOutFloats + slot];
            const float want = cases[i].expected[slot];
            INFO("output slot " << slot);
            CHECK_MESSAGE(got != kMathSentinel, "该槽仍是哨兵 ⟹ shader 没写它");
            if (slot == 0u || slot == 5u || slot == 6u)
                CHECK_MESSAGE(got == want, "精确槽不符：got " << got << " want " << want);
            else
                CHECK_MESSAGE(std::abs(got - want) <= 1e-6f,
                    "浮点槽不符：got " << got << " want " << want);
        }
    }
    return result;
}

TEST_SUITE("gpu") {
TEST_CASE("SceneRadianceField 设备端逐位：真 shader 模块与独立 C++ 契约实现一致")
{
    runCases(makeCases());
}

TEST_CASE("SceneRadianceField 镜面纯函数设备端：覆盖/lod/面方向/层号")
{
    runMathCases(makeMathCases());
}
}  // TEST_SUITE("gpu")

}  // namespace RGL::testing::scene_radiance_field
