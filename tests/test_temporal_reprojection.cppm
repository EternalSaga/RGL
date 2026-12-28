module;
#include <doctest/doctest.h>
#include <vulkan/vulkan.h>  // VK_QUEUE_FAMILY_IGNORED（kdxvk 不含宏）
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_temporal_reprojection —— `TemporalReprojection` 共享纯数学（阶段 A）的 CPU 契约 +
 * 设备端逐位探针。
 *
 * ## 两层判据，缺一都有洞
 *
 *  ① **CPU 源树契约**（无设备）：helper 零 binding / 不 import scene；`mulReprojection` 与
 *     y 翻转两行与 `scene.slang` 的 `mulM` / `uvFromClip` **逐字相同**；每个迁移消费者
 *     import 并调用共享 helper，旧内联式子消失；阈值/量化/历史策略仍在消费者原位。
 *     只有它 = 函数体写错没人知道（源树只看"谁调用谁"）。
 *  ② **设备端探针**（`TEST_SUITE("gpu")`）：`tests/shaders/temporal_reprojection.comp.slang`
 *     import **真 helper**，对同一组合成输入算出全部共享事实，与 C++ 参考实现**逐位**对拍
 *     （V15）。只有它 = 产品把式子抄回 pass 里照样绿（探针不读消费者）。
 *
 * ## 期望值独立于实现
 *
 * C++ 参考 `reference()` 是按**契约公式**重写的第二实现（列组合 / y 翻转 / w 判点 / 原始差量），
 * 不调用、不解析 helper 源码。乘法项用 `volatile` 暂存：本仓测试 TU 默认 `-ffp-contract=fast`，
 * 不挡住 FMA 收缩的话，这条对拍会变成"测两个编译器的融合策略"而不是 helper。探针 SPV 实测
 * **无 `OpFma`**（`spirv-dis` 核对），两侧都是"逐项乘、左结合加"。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *  M1 `reprojectionUv` 的 y 翻转 `(1.0 - ndc.y) * 0.5` 改成 `(1.0 + ndc.y) * 0.5`
 *     → GPU 用例红（实测 24 条 `gotBits == wantBits` 断言，槽 [4..5] 与 [23..24] 等）；
 *     CPU 源树契约的「与 `scene.slang::uvFromClip` 逐字相同」也会红（按构造，未单独实跑）。
 *  M2 `mulReprojection` 的列序 `c1`/`c2` 互换 → GPU 用例 [0..3] / [19..22] 红
 *     （列向量不同，交换后结果不同）。
 *  M3 `baseSpaceUv` 的 `prevUv - …` 改成 `prevUv + …` → GPU 用例 [9..10] 红。
 *  M4 `prevClipFromWorld` 的嵌套改成 `motion · (prevViewProj · P)`（交换结合序）
 *     → GPU 用例 [0..3] 红（motion 含平移，两序不等价）。
 *
 * 实测记录（变异 + 还原后的基线复跑）→ 交付报告；还原只准 `cp f.bak f`，不许 `git checkout --`。
 */

export module test_temporal_reprojection;

import kdxstd;
import kdxvk;
import test_support;
import test_device_primitives;

namespace Knodax::testing::temporal_reprojection {

using testing::gpu::Fixture;
using testing::gpu::makeImage;
using testing::gpu::readImage;
using testing::gpu::writeImage;

// ── 源树读取（与 test_restir_gi 同款：路径拼空时 ifstream 静默给空串）────────────────────────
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

std::string lineWithToken(const std::string& text, std::string_view token)
{
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);)
    {
        if (line.find(token) == std::string::npos)
            continue;
        const size_t b = line.find_first_not_of(" \t\r");
        const size_t e = line.find_last_not_of(" \t\r");
        return b == std::string::npos ? std::string{} : line.substr(b, e - b + 1);
    }
    return {};
}

// ── ① CPU 源树契约 ─────────────────────────────────────────────────────────────────────────

TEST_CASE("TemporalReprojection 契约：零 binding / 不 import scene / 与 scene 的 mulM、y 翻转逐字同源")
{
    const std::string helper = readShader("temporal_reprojection.slang");
    REQUIRE_MESSAGE(!helper.empty(), "读不到 temporal_reprojection.slang（路径空 = 后面所有判据静默）");
    CHECK(helper.find("import scene;") == std::string::npos);
    CHECK(helper.find("[[vk::binding") == std::string::npos);
    CHECK(helper.find("ConstantBuffer<") == std::string::npos);
    CHECK(helper.find("Texture2D") == std::string::npos);

    // scene.slang 的 mulM / uvFromClip 是既有单一来源：helper 的对应行必须逐字相同
    //（"等价但写法不同"就是换 FP 形态，阶段 A 不认）。
    const std::string scene = readShader("scene.slang");
    REQUIRE_MESSAGE(!scene.empty(), "读不到 scene.slang");
    const std::string helperMul = lineWithToken(helper, "return m.c0 * v.x");
    REQUIRE_MESSAGE(!helperMul.empty(), "helper 里找不到列组合那一行");
    CHECK_MESSAGE(helperMul == lineWithToken(scene, "return m.c0 * v.x"),
        "列组合与 scene.slang::mulM 不再是同一行：\n  helper: " << helperMul
            << "\n  scene : " << lineWithToken(scene, "return m.c0 * v.x"));
    const std::string helperUv = lineWithToken(helper, "return float2(ndc.x * 0.5 + 0.5");
    REQUIRE_MESSAGE(!helperUv.empty(), "helper 里找不到 uv 那一行");
    CHECK_MESSAGE(helperUv == lineWithToken(scene, "return float2(ndc.x * 0.5 + 0.5"),
        "y 翻转与 scene.slang::uvFromClip 不再是同一行");

    // 策略/历史不进契约（阈值、置信度、年龄、裁剪、各 pass 的常数都不许长进来）。
    for (const char* banned : {"history", "confidence", "clamp(", "saturate(", "kRestir",
             "kDenoise", "kTaa", "denoiseHalfSampleUv(", "denoiseHalfTexelAt("})
        CHECK_MESSAGE(countAll(helper, banned) == 0,
            "helper 里出现策略/历史符号 `" << std::string(banned) << "` ⟹ 契约在变胖，它不属于重投影纯数学");
}

void checkConsumer(const char* file, const std::vector<const char*>& calls,
    const std::vector<const char*>& gone)
{
    const std::string src = readShader(file);
    REQUIRE_MESSAGE(!src.empty(), "读不到 " << file);
    INFO("consumer " << file);
    for (const char* needle : calls)
        CHECK_MESSAGE(countAll(src, needle) >= 1,
            "缺共享 helper 调用 `" << std::string(needle) << "`");
    for (const char* needle : gone)
        CHECK_MESSAGE(countAll(src, needle) == 0,
            "旧内联重投影式子还在：`" << std::string(needle) << "` ⟹ 第二份真相没删干净");
    CHECK_MESSAGE(countAll(src, "import temporal_reprojection;") == 1,
        "没有（或重复）import temporal_reprojection");
}

TEST_CASE("每个迁移消费者 import 共享 helper，旧内联重投影式子已消失")
{
    checkConsumer("taa.frag.slang",
        {"mulReprojection(", "reprojectionUv(prevClip)", "baseSpaceUv("},
        {"mulM(readTaaMotion(", "mulM(readTaaPrevViewProj(", "uvFromClip(prevClip)",
            "prevUv - readTaaPrevContentShift().xy * texel"});
    checkConsumer("restir_temporal.comp.slang",
        {"prevClipFromWorld(", "reprojectionUv(", "prevViewDepth(", "depthRefUsable(",
            "prevUvInFrame(", "worldPointDelta(", "viewDepthRel(", "prevWorldPos("},
        {"mulM(readTaaPrevViewProj(", "mulM(readTaaMotion(", "prevNdc"});
    checkConsumer("rtgi_di_temporal.comp.slang",
        {"prevClipFromWorld(", "reprojectionUv(", "depthRefUsable(", "prevUvInFrame(",
            "prevViewDepth("},
        {"mulM(readTaaPrevViewProj(", "mulM(readTaaMotion(", "prevNdc"});
    checkConsumer("rtgi_di_final.comp.slang",
        {"prevClipFromWorld(", "reprojectionUv(", "depthRefUsable(", "prevUvInFrame(",
            "prevViewDepth(", "normalDot("},
        {"mulM(readTaaPrevViewProj(", "mulM(readTaaMotion(", "prevNdc"});
    checkConsumer("rtgi_denoise_pack.comp.slang",
        {"prevClipFromWorld(", "prevViewDepth(",
            "prevUvFromMotion(denoiseHalfSampleUv(px, halfSize), mvUV)"},
        {"mulM(readTaaPrevViewProj(", "mulM(readTaaMotion(",
            "denoiseHalfSampleUv(px, halfSize) + mvUV"});
    checkConsumer("rtgi_denoise_temporal.comp.slang",
        {"prevUvFromMotion(denoiseHalfSampleUv(px, halfSize), mv)",
            "prevViewDepthFromMotionZ(viewZCur, mvZ)",
            "prevViewDepthFromMotionZ(viewZCur, mvSample.z)", "normalDot("},
        {"const float2 prevUv = denoiseHalfSampleUv(px, halfSize) + mv;",
            "const float prevViewZExpected = viewZCur + mvZ;",
            "const float prevViewZExpected = viewZCur + mvSample.z;"});
    checkConsumer("velocity.frag.slang",
        {"mulReprojection(", "reprojectionUv(prevClip)"},
        {"mulM(readTaaMotion(", "mulM(readTaaPrevViewProj(", "uvFromClip(prevClip)"});
}

TEST_CASE("消费者自己的阈值 / 量化 / 历史策略仍在原位（迁移只搬数学）")
{
    const std::string taa = readShader("taa.frag.slang");
    const std::string restir = readShader("restir_temporal.comp.slang");
    const std::string denT = readShader("rtgi_denoise_temporal.comp.slang");
    const std::string vel = readShader("velocity.frag.slang");
    REQUIRE_MESSAGE(!taa.empty(), "读不到 taa.frag.slang");
    REQUIRE_MESSAGE(!restir.empty(), "读不到 restir_temporal.comp.slang");
    REQUIRE_MESSAGE(!denT.empty(), "读不到 rtgi_denoise_temporal.comp.slang");
    REQUIRE_MESSAGE(!vel.empty(), "读不到 velocity.frag.slang");
    // TAA：天空阈值、半纹出画容差、诊断码都还是它自己的策略。
    CHECK(countAll(taa, "depth < 1.0") == 1);
    CHECK(countAll(taa, "outTol") >= 1);
    // ReSTIR：表面匹配阈值仍是自己的。
    CHECK(countAll(restir, "kNormalThreshold") >= 1);
    CHECK(countAll(restir, "kDepthThreshold") >= 1);
    // 降噪尾：样本点口径与 floor 量化不许被"顺手统一"。
    CHECK(countAll(denT, "denoiseHalfSampleUv(px, halfSize)") == 1);
    CHECK(countAll(denT, "denoiseHalfTexelAt(prevUv, halfSize)") == 1);
    CHECK(countAll(denT, "kDenoiseDepthRelTol") >= 1);
    CHECK(countAll(denT, "kDenoiseNormalThreshold") >= 1);
    // velocity：天空阈值与它不同（0.9999 vs TAA 的 1.0）——统一它 = 行为改动。
    CHECK(countAll(vel, "depth < 0.9999") == 1);
}

TEST_CASE("y 翻转：helper 的 (1−y)·0.5 与 ReSTIR/DI 迁移前的 0.5−y·0.5 逐位等价")
{
    // 迁移只允许"同一个数换一种写法"。这条把两种写法在 round-to-nearest 下逐位相同这件事
    // 变成机器判据（乘 2 的幂不改变舍入）：任一写法被改成非等价代数形，这里先红。
    int mismatches = 0;
    int signFlips = 0;  // 阳性锚：把减号换加号必须能被这组输入抓到（否则判据无区分力）
    float firstBad = 0.0f;
    const auto checkOne = [&](float y) {
        volatile float a = (1.0f - y) * 0.5f;
        volatile float b = 0.5f - y * 0.5f;
        volatile float wrong = (1.0f + y) * 0.5f;
        if (std::bit_cast<uint32_t>(static_cast<float>(a))
            != std::bit_cast<uint32_t>(static_cast<float>(b)))
        {
            ++mismatches;
            firstBad = y;
        }
        if (std::bit_cast<uint32_t>(static_cast<float>(a))
            != std::bit_cast<uint32_t>(static_cast<float>(wrong)))
            ++signFlips;
    };
    Lcg rng(20261223u);  // 写死种子：失败可重放
    for (int i = 0; i < 20000; ++i)
        checkOne(static_cast<float>(rng.uniform(-64.0, 64.0)));
    constexpr std::array<float, 7> kEdges{0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 1e-30f, 1e30f};
    for (const float y : kEdges)
        checkOne(y);
    CHECK_MESSAGE(mismatches == 0,
        mismatches << " 组不等价（首个反例 y = " << firstBad << "）⟹ 这不是同一个数的两种写法");
    CHECK_MESSAGE(signFlips > 0, "这组输入分不出 (1−y) 与 (1+y) ⟹ 上面的等价判据没有区分力");
}

// ── ② 设备端探针：协议（与 tests/shaders/temporal_reprojection.comp.slang 同步）────────────
constexpr uint32_t kInFloats = 60;
constexpr uint32_t kOutFloats = 27;
constexpr float kSentinel = -12345.5f;

using In = std::array<float, kInFloats>;
using Out = std::array<float, kOutFloats>;
using Cols = std::array<std::array<float, 4>, 4>;

struct ReproCase
{
    In in{};
    Out expected{};
};

// 独立的契约参考实现：逐项乘、左结合加；volatile 挡住 FMA 收缩（文件头那条理由）。
std::array<float, 4> colMul(const Cols& m, const std::array<float, 4>& v)
{
    std::array<float, 4> r{};
    for (int i = 0; i < 4; ++i)
    {
        volatile float t0 = m[0][static_cast<size_t>(i)] * v[0];
        volatile float t1 = m[1][static_cast<size_t>(i)] * v[1];
        volatile float t2 = m[2][static_cast<size_t>(i)] * v[2];
        volatile float t3 = m[3][static_cast<size_t>(i)] * v[3];
        volatile float s01 = t0 + t1;
        volatile float s012 = s01 + t2;
        r[static_cast<size_t>(i)] = s012 + t3;
    }
    return r;
}

std::array<float, 2> uvOf(const std::array<float, 4>& clip)
{
    const float nx = clip[0] / clip[3];
    const float ny = clip[1] / clip[3];
    volatile float px = nx * 0.5f;  // volatile：挡住 `nx*0.5 + 0.5` 被收缩成 FMA
    return {px + 0.5f, (1.0f - ny) * 0.5f};
}

float flag(bool b)
{
    return b ? 1.0f : 0.0f;
}

Out reference(const In& in)
{
    Cols prev{}, motion{};
    for (size_t c = 0; c < 4; ++c)
        for (size_t i = 0; i < 4; ++i)
        {
            prev[c][i] = in[c * 4 + i];
            motion[c][i] = in[16 + c * 4 + i];
        }
    const std::array<float, 4> p{in[32], in[33], in[34], 1.0f};
    const std::array<float, 2> contentShift{in[35], in[36]};
    const std::array<float, 2> texel{in[37], in[38]};
    const std::array<float, 2> sampleUv{in[39], in[40]};
    const std::array<float, 2> motionUv{in[41], in[42]};
    const float viewZ = in[43];
    const float mvZ = in[44];
    const std::array<float, 3> nA{in[45], in[46], in[47]};
    const std::array<float, 3> nB{in[48], in[49], in[50]};
    const std::array<float, 3> prevPos{in[51], in[52], in[53]};
    const std::array<float, 3> curPos{in[54], in[55], in[56]};

    Out o{};
    const std::array<float, 4> clipM = colMul(prev, colMul(motion, p));
    const std::array<float, 2> uvM = uvOf(clipM);
    for (size_t i = 0; i < 4; ++i)
        o[i] = clipM[i];
    o[4] = uvM[0];
    o[5] = uvM[1];
    o[6] = clipM[3];
    o[7] = flag(clipM[3] > 0.0f);
    o[8] = flag(uvM[0] >= 0.0f && uvM[0] <= 1.0f && uvM[1] >= 0.0f && uvM[1] <= 1.0f);
    volatile float shiftX = contentShift[0] * texel[0];  // volatile：挡住 mul-sub 收缩成 FMA
    volatile float shiftY = contentShift[1] * texel[1];
    o[9] = uvM[0] - shiftX;
    o[10] = uvM[1] - shiftY;
    o[11] = sampleUv[0] + motionUv[0];
    o[12] = sampleUv[1] + motionUv[1];
    o[13] = viewZ + mvZ;
    o[14] = prevPos[0] - curPos[0];
    o[15] = prevPos[1] - curPos[1];
    o[16] = prevPos[2] - curPos[2];
    const float curDepth = in[58];
    o[17] = std::abs(in[57] - curDepth) / std::max(curDepth, 1e-6f);
    volatile float d0 = nA[0] * nB[0];
    volatile float d1 = nA[1] * nB[1];
    volatile float d2 = nA[2] * nB[2];
    o[18] = (d0 + d1) + d2;

    const std::array<float, 4> clipN = colMul(prev, p);
    const std::array<float, 2> uvN = uvOf(clipN);
    for (size_t i = 0; i < 4; ++i)
        o[19 + i] = clipN[i];
    o[23] = uvN[0];
    o[24] = uvN[1];
    o[25] = clipN[3];
    o[26] = flag(clipN[3] > 0.0f);
    return o;
}

void put4(In& in, size_t o, const std::array<float, 4>& v)
{
    for (size_t i = 0; i < 4; ++i)
        in[o + i] = v[i];
}

In baseInput()
{
    In in{};
    put4(in, 0, {1.25f, 0.0f, 0.0f, 0.10f});    // prevViewProj c0
    put4(in, 4, {0.0f, 1.5f, 0.0f, -0.05f});    // c1
    put4(in, 8, {0.0f, 0.0f, 2.0f, 0.50f});     // c2
    put4(in, 12, {0.25f, -0.75f, 3.0f, 6.0f});  // c3
    put4(in, 16, {0.8f, -0.6f, 0.0f, 0.0f});    // motion c0
    put4(in, 20, {0.6f, 0.8f, 0.0f, 0.0f});     // c1
    put4(in, 24, {0.0f, 0.0f, 1.0f, 0.0f});     // c2
    put4(in, 28, {1.0f, -2.0f, 0.5f, 1.0f});    // c3（含平移 ⟹ 交换结合序必分家）
    in[32] = 1.5f;
    in[33] = -0.5f;
    in[34] = 2.0f;
    in[35] = 3.0f;   // contentShiftPrev.x
    in[36] = -2.0f;  // contentShiftPrev.y
    in[37] = 1.0f / 1280.0f;
    in[38] = 1.0f / 720.0f;
    in[39] = 0.4f;
    in[40] = 0.6f;
    in[41] = 0.025f;
    in[42] = -0.0125f;
    in[43] = 4.0f;   // viewZ
    in[44] = -0.75f; // mvZ
    in[45] = 0.6f;   // normal A
    in[46] = 0.8f;
    in[47] = 0.0f;
    in[48] = 0.8f;   // normal B
    in[49] = 0.6f;
    in[50] = 0.0f;
    in[51] = 2.0f;   // prevPos
    in[52] = 3.0f;
    in[53] = -1.0f;
    in[54] = 0.5f;   // curPos
    in[55] = -1.0f;
    in[56] = 2.5f;
    in[57] = 7.5f;   // prevDepth
    in[58] = 6.0f;   // curDepth
    return in;
}

std::vector<ReproCase> makeCases()
{
    std::vector<In> ins;
    ins.push_back(baseInput());

    In behind = baseInput();  // prevClip.w < 0：depthRefUsable 假、uv 无意义但仍逐位钉住
    put4(behind, 12, {0.25f, -0.75f, 3.0f, -3.0f});
    ins.push_back(behind);

    In edge0 = baseInput();  // uv 恰在 (0,1)：inFrame 的含端点边界
    put4(edge0, 0, {1.0f, 0.0f, 0.0f, 0.0f});
    put4(edge0, 4, {0.0f, 1.0f, 0.0f, 0.0f});
    put4(edge0, 8, {0.0f, 0.0f, 1.0f, 0.0f});
    put4(edge0, 12, {0.0f, 0.0f, 0.0f, 1.0f});
    put4(edge0, 16, {1.0f, 0.0f, 0.0f, 0.0f});
    put4(edge0, 20, {0.0f, 1.0f, 0.0f, 0.0f});
    put4(edge0, 24, {0.0f, 0.0f, 1.0f, 0.0f});
    put4(edge0, 28, {0.0f, 0.0f, 0.0f, 1.0f});
    edge0[32] = -1.0f;
    edge0[33] = 1.0f;
    edge0[34] = 0.5f;
    ins.push_back(edge0);

    In edge1 = edge0;  // uv 恰在 (1,0)
    edge1[32] = 1.0f;
    edge1[33] = -1.0f;
    ins.push_back(edge1);

    In outside = edge0;  // uv 越界：inFrame 假
    outside[32] = -1.5f;
    outside[33] = 1.5f;
    ins.push_back(outside);

    In zeroShift = baseInput();  // 零内容位移：baseSpaceUv 必须恰好等于 prevUv
    zeroShift[35] = 0.0f;
    zeroShift[36] = 0.0f;
    ins.push_back(zeroShift);

    In depthEdge = baseInput();  // curDepth = 0：viewDepthRel 的 max 下限；负 prevDepth 保符号
    depthEdge[57] = -2.0f;
    depthEdge[58] = 0.0f;
    ins.push_back(depthEdge);

    In negNormal = baseInput();  // normalDot 负值（方向判量化）
    negNormal[45] = 0.0f;
    negNormal[46] = 0.0f;
    negNormal[47] = 1.0f;
    negNormal[48] = 0.0f;
    negNormal[49] = 0.0f;
    negNormal[50] = -1.0f;
    ins.push_back(negNormal);

    std::vector<ReproCase> cases;
    cases.reserve(ins.size());
    for (const In& in : ins)
    {
        ReproCase c{};
        c.in = in;
        c.expected = reference(in);
        cases.push_back(c);
    }
    return cases;
}

// 设备脚手架：输入/输出各一张 R32_SFLOAT storage image，每 case 一个线程。
std::vector<float> runCases(const std::vector<ReproCase>& cases)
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

    std::ifstream f(KDX_TEST_SHADER_DIR "/temporal_reprojection.comp.spv",
        std::ios::binary | std::ios::ate);
    REQUIRE_MESSAGE(f.is_open(), "打不开 temporal_reprojection.comp.spv（测试 SPV 缺失 = 失败，不 skip）");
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
TEST_CASE("TemporalReprojection 设备端逐位：共享事实与独立 C++ 契约实现一致")
{
    runCases(makeCases());
}
}  // TEST_SUITE("gpu")

}  // namespace Knodax::testing::temporal_reprojection
