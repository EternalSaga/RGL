module;
#include <doctest/doctest.h>
#include <cstddef>  // offsetof（宏不经 BMI 传递）
#include <sstream>
#include <string>

// compute push 契约的字节布局回归——被测对象 = kdx/generated/compute_push_types_generated.cppm
// （compute-push 反射管线的产物，kdxbase 成员）。生成物只读，本文件只在测试侧建立断言。
//
// ## 为什么值得钉（这一刀买的东西）
//
// 替换前，evssm / izb 的 push 布局是**手抄进 C++ 的镜像 struct**，配一组
// `static_assert(offsetof(MomentsPush, mapSize) == 0, …)`。那组 assert 量的是**手抄的 C++ struct
// 本身**，不是 shader ⟹ 它是关于 C++ 侧的同义反复：shader 把 `mapSize` 与 `cols` 换序而 C++ 没跟着
// 动时，三条 assert 全过，C++ 写 mapSize@0 而 shader 读 mapSize@4 —— 静默。EVSSM/IZB 又只在
// shadow.lua 开门时构造，症状落在渲染上（mask 几何错位 / 矩图糊），离真因三跳。
//
// 现在布局由反射派生，"C++ 与 shader 一致"这一层由生成物自带的 sizeof/offsetof assert 在编译期兜底
// （那份 assert 量的是编译器实查的 shader 布局）。**本文件负责的是生成物看不见的另一层**：生成物
// 只说"shader 里是这样"，不说"shader 里**该**是那样"。期望值出处 = 下面逐条注明的 shader 源码字段
// 声明序 + scalar block layout（逐字段紧排、所有类型对齐 4、零 padding）手算。若哪天反射管线本身
// 坏了（丢 flag 退回 std140、判别子捞进真 ConstantBuffer、模板渲染漏字段），生成物会忠实地跟着坏，
// 而本文件红。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//
//   ① **改 shader 字段顺序**：把 `evssm_moments.comp.slang` 的 `mapSize` 与 `cols` 换序 →
//      `just reflect` → 本文件「compute push struct 名单」用例**必须红**（EvssmMomentsPush 的
//      mapSize 期望 @0 实得 @4）。这正是旧的同义反复 assert 抓不到的那种变异——它当时全绿。
//      （同时产品代码也会红：`{mapSize, cols, exponent}` 按位置发字段，值会串位但编得过，
//      所以**只有本文件**能把它拦在测试里。）
//   ② **把某枚 shader 从管线名单里删掉**（cmake/KdxReflection.cmake 的
//      kdx_reflect_compute_push 参数表少一行）→ 「总数锚」用例**必须红**（少一枚 = 计数少一）。
//      （计数值本身随管线加 shader 而涨，改管线名单时**同步改那条期望值**，别拿旧数当判据。）
//      同一条也覆盖"某枚 shader 哪天把 push constant 删了"：工具端的 selectivity 自检会先
//      让 just reflect 直接失败，而名单层面的漏登记只有这条锚看得见。
//   ③ **把 meshlet_cull.comp.slang 加进那条名单**（造第二个 MeshletCullPush 真相源）→
//      「反向用例」与「总数锚」**双双红**（实测：`export struct` 数 8→9 与 `static_assert(sizeof(`
//      数 9→10 各红一条，`MeshletCullPush` 那条红一条）。⚠ 实测还有一层更早的表现：两个模块
//      导出同名 `Knodax::MeshletCullPush` 会让 clang 22 在部分 TU 上直接编译失败（实录 =
//      test_render_list_light.cppm 优化器段错误 exit 135）⟹ 这条变异的真话是「先编不过，
//      编得过也测不过」，两种都拦得住，但别把它读成"只有断言在拦"。
//   ④ **改 shader 字段名**（izb_create 的 `pixelW` 改名）→ 本文件不红，**产品代码编译失败**
//      ——那是这一刀真正的产品（布局第一次有出处），写在这里是为了别让后来人误以为 ④ 归本文件管。
//      实测：`kdx/izb_shadow_impl.cppm:295: error: no member named 'pixelW' in 'Knodax::IzbCreatePush'`。
//
// ## 为什么"总数"与"反向"两条要读产物文本而不是写 C++ 断言
//
// C++ 里探测"某个名字存不存在"是**硬错误**而不是 SFINAE（`requires { typename Knodax::X; }` 里 X
// 不依赖模板参数 ⟹ 名字查找失败发生在概念定义点，直接编译失败，实测 clang 22 报 "no type named
// 'Absent' in namespace"）。所以"生成物里恰好 9 个 struct""生成物里没有 MeshletCullPush"这两条
// 在类型层面写不出来，只能数产物文本里的 `export struct`。路径经 tests/CMakeLists.txt 的
// KDX_COMPUTE_PUSH_CPPM 传入（生成物是**已提交文件**，源树路径稳定）。

export module test_compute_push_layout;
import kdxglm;

import kdxstd;
import file_io;
import compute_push_types_generated;

namespace Knodax {

namespace {

// 读生成物文本。失败返回空串——调用方**必须**先 REQUIRE 它非空再判内容：把"读不到"与"内容里没有"
// 混成同一个结果，反向用例就恒真（假绿）。
// 阶段 3B-1：`upscale_rcas.comp.slang` 迁参数缓冲后无 push constant，从 compute-push 名单移除
// （57 枚）。
std::string readProduct() {
	return Knodax::file_io::readText(KDX_COMPUTE_PUSH_CPPM).value_or("");
}

// 统计非重叠出现次数（数量锚点用；std::ranges 没有现成计数子串的东西，就地手写一个，
// 不复用被测机制）。
size_t countOccurrences(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1))
		++n;
	return n;
}

}  // namespace

TEST_CASE("compute push struct 名单：sizeof 与逐字段 offsetof（期望值 = shader 声明序手算）") {
	// ── cull.comp.slang `struct CullPush { float4 planes[6]; uint sequenceCount; }` ──
	// scalar layout：float4 = 16B、数组紧排 ⟹ planes @0 占 96B，sequenceCount @96，总 100。
	// 100 ≤ maxPushDataSize 且不是 16 的倍数——push 区没有"必须补齐到 16"的规矩（VkPushData 是
	// 任意字节数），所以"总尺寸是 4 的倍数"才是这里的 scalar 指纹，16 的倍数不是。
	CHECK(sizeof(CullPush) == 100);
	CHECK(offsetof(CullPush, planes) == 0);
	CHECK(offsetof(CullPush, sequenceCount) == 96);
	CHECK(sizeof(glm::vec4) * 6 == 96);  // planes 的宽度 = 期望偏移的唯一算式

	// ── env_prefilter.comp.slang `struct EnvPrefilterPush { uint level; uint mipLevels; uint
	// faceSize; uint srcFaceSize; uint srcBaseMip; }`（5×u32 scalar 布局 = 20B；后两枚 2026-10-18
	// 随逐样本 LOD 加入，期望值按 shader 字段序逐个 +4 手算，不是抄生成物）──
	CHECK(sizeof(EnvPrefilterPush) == 20);
	CHECK(offsetof(EnvPrefilterPush, level) == 0);
	CHECK(offsetof(EnvPrefilterPush, mipLevels) == 4);
	CHECK(offsetof(EnvPrefilterPush, faceSize) == 8);
	CHECK(offsetof(EnvPrefilterPush, srcFaceSize) == 12);
	CHECK(offsetof(EnvPrefilterPush, srcBaseMip) == 16);

	// ── evssm_downsample.comp.slang `struct EvssmDownPush { uint level; uint cols; uint baseTileTexels; }` ──
	CHECK(sizeof(EvssmDownPush) == 12);
	CHECK(offsetof(EvssmDownPush, level) == 0);
	CHECK(offsetof(EvssmDownPush, cols) == 4);
	CHECK(offsetof(EvssmDownPush, baseTileTexels) == 8);

	// ── evssm_moments.comp.slang `struct EvssmMomentsPush { uint mapSize; uint cols; float exponent; }` ──
	// 🔴 变异红线 ① 的落点：换序 mapSize/cols 后这两条会互相指错（mapSize 期望 @0 实得 @4）。
	CHECK(sizeof(EvssmMomentsPush) == 12);
	CHECK(offsetof(EvssmMomentsPush, mapSize) == 0);
	CHECK(offsetof(EvssmMomentsPush, cols) == 4);
	CHECK(offsetof(EvssmMomentsPush, exponent) == 8);

	// ── point_evssm_moments.comp.slang `struct PointEvssmMomentsPush { uint faceRes; uint cols;
	//      uint atlasSize; uint tileCount; float exponent; uint pad0; uint pad1; uint pad2; }`
	//      （I2 Phase 3b）──
	// 期望值 = 声明序 + scalar layout（八格 4B 紧排 0..28，总 32）手算，不抄生成物。
	// 🔴 与 EvssmMomentsPush（12B、exponent 在 @8）**同族不同形**：谁把方向光那枚的构造体
	// 照抄过来，tileCount/exponent 的偏移当场红；pad0..2 是 shader 侧真字段（32B 对齐）。
	CHECK(sizeof(PointEvssmMomentsPush) == 32);
	CHECK(offsetof(PointEvssmMomentsPush, faceRes) == 0);
	CHECK(offsetof(PointEvssmMomentsPush, cols) == 4);
	CHECK(offsetof(PointEvssmMomentsPush, atlasSize) == 8);
	CHECK(offsetof(PointEvssmMomentsPush, tileCount) == 12);
	CHECK(offsetof(PointEvssmMomentsPush, exponent) == 16);
	CHECK(offsetof(PointEvssmMomentsPush, pad0) == 20);
	CHECK(offsetof(PointEvssmMomentsPush, pad1) == 24);
	CHECK(offsetof(PointEvssmMomentsPush, pad2) == 28);

	// ── stream_fanout.comp.slang `struct FanoutPush { uint sequenceCount; }` ──
	CHECK(sizeof(FanoutPush) == 4);
	CHECK(offsetof(FanoutPush, sequenceCount) == 0);

	// ── izb_create.comp.slang `struct IzbCreatePush { float4 invVPM[4]; float4 lightVP[4];
	//       int pixelW; int pixelH; int gridDim; float emptyDepth; }` ──
	// float4[4] = 4×16 = 64B（列主序 mat4 的内存同构体），两段矩阵 @0/@64，四个标量 @128/132/136/140。
	CHECK(sizeof(IzbCreatePush) == 144);
	CHECK(offsetof(IzbCreatePush, invVPM) == 0);
	CHECK(offsetof(IzbCreatePush, lightVP) == 64);
	CHECK(offsetof(IzbCreatePush, pixelW) == 128);
	CHECK(offsetof(IzbCreatePush, pixelH) == 132);
	CHECK(offsetof(IzbCreatePush, gridDim) == 136);
	CHECK(offsetof(IzbCreatePush, emptyDepth) == 140);
	// 矩阵段宽度的独立算式：手写版当年把 invVPM 写成 glm::mat4，生成物是 std::array<glm::vec4, 4>
	// ——两者必须同宽，否则 izb_shadow_impl 的逐列赋值会静默少拷一列而 sizeof 仍"对"。
	CHECK(sizeof(std::array<glm::vec4, 4>) == sizeof(glm::mat4));

	// ── izb_prime.comp.slang `struct IzbPrimePush { int gridDim; int pixelTotal; int _pad0; int _pad1; }` ──
	// 补齐位是 shader 侧的**真字段**（不是 C 侧 padding），所以它们进生成物、也进本断言：
	// 删掉 _pad0 = 后面所有字段整体上移，这条比 sizeof 更早点名。
	CHECK(sizeof(IzbPrimePush) == 16);
	CHECK(offsetof(IzbPrimePush, gridDim) == 0);
	CHECK(offsetof(IzbPrimePush, pixelTotal) == 4);
	CHECK(offsetof(IzbPrimePush, _pad0) == 8);
	CHECK(offsetof(IzbPrimePush, _pad1) == 12);

	// ── mip_gen.comp.slang `struct MipGenPush { uint srcMip; uint dstWidth; uint dstHeight; }` ──
	CHECK(sizeof(MipGenPush) == 12);
	CHECK(offsetof(MipGenPush, srcMip) == 0);
	CHECK(offsetof(MipGenPush, dstWidth) == 4);
	CHECK(offsetof(MipGenPush, dstHeight) == 8);

	// ── rtgi_probe.comp.slang `struct RtgiProbePush { uint pixelWidth; uint pixelHeight;
	//      float tMax; uint rayFlags; }`（RTGI 批 2 刀 4 探针）── 期望值 = 声明序 + scalar
	//      layout（逐字段紧排、对齐 4、零 padding）手算，不抄生成物。
	CHECK(sizeof(RtgiProbePush) == 16);
	CHECK(offsetof(RtgiProbePush, pixelWidth) == 0);
	CHECK(offsetof(RtgiProbePush, pixelHeight) == 4);
	CHECK(offsetof(RtgiProbePush, tMax) == 8);
	CHECK(offsetof(RtgiProbePush, rayFlags) == 12);

	// ── rtgi_surface_probe.comp.slang `struct RtgiSurfaceProbePush { uint probeCount;
	//      uint instanceCount; float tMax; uint rayFlags; }`（RTGI 表面探针阶段 1 播种 pass）──
	// 期望值 = 声明序 + scalar layout（四字段紧排 0/4/8/12，总 16）手算，不抄生成物。
	// 🔴 与 RtgiProbePush **同尺寸不同语义**（pixelWidth×pixelHeight → probeCount×instanceCount）：
	// 两枚 struct 的字段名互抄，本用例的 offsetof 名字当场红；tMax 同格 @8 是巧合，
	// rayFlags @12 两边同——分辨力在**字段名**与"两枚 uint 在前、float 居三"的序上。
	CHECK(sizeof(RtgiSurfaceProbePush) == 16);
	CHECK(offsetof(RtgiSurfaceProbePush, probeCount) == 0);
	CHECK(offsetof(RtgiSurfaceProbePush, instanceCount) == 4);
	CHECK(offsetof(RtgiSurfaceProbePush, tMax) == 8);
	CHECK(offsetof(RtgiSurfaceProbePush, rayFlags) == 12);

	// ── rtgi_probe_grid.comp.slang `struct RtgiProbeGridPush`（W-C2b 加多弹射修正段：
	//      fieldIteration + 网格几何 origin/extent/res）──
	// 期望值 = 声明序 + scalar layout（逐字段紧排、对齐 4、零 padding）手算，不抄生成物：
	// envIntensity 已从 push 移除（天空表建表时乘一次，shader 不再消费）；基准段止于
	// maskRejectIndex @44，其后 fieldIteration @80、fieldOrigin @84、fieldExtent @96、
	// fieldRes @108（uint3 = 3×4B）、probeBase @120（分块 dispatch 起点），struct 124B。
	// 🔴 上界判据是**设备契约**：Vulkan 只保证 maxPushConstantsSize ≥ 128，本 struct 必须
	// 不超过它（再加字段先想清楚还有没有地方放，不许假设本机能跑就到处能跑）。
	CHECK(sizeof(RtgiProbeGridPush) == 124);
	CHECK(sizeof(RtgiProbeGridPush) <= 128u);
	CHECK(offsetof(RtgiProbeGridPush, fieldIteration) == 80);
	CHECK(offsetof(RtgiProbeGridPush, fieldOrigin) == 84);
	CHECK(offsetof(RtgiProbeGridPush, fieldExtent) == 96);
	CHECK(offsetof(RtgiProbeGridPush, fieldRes) == 108);
	CHECK(offsetof(RtgiProbeGridPush, probeBase) == 120);

	// ── rt_gt.trace.slang `struct RtGtTracePush { uint rayCount; float tMax; uint rayFlags; }`
	//      （RTGI GT 刀 6-A，**名单里唯一非 compute 的一枚**：RT pipeline 的 raygen 入口）──
	// 期望值同样 = 声明序 + scalar layout 手算（三字段紧排 0/4/8，总 12），不抄生成物。
	// 🔴 本条不是 RtgiProbePush 的复制粘贴：两枚 struct **字段数不同**（rayCount 单值 vs
	// pixelWidth×pixelHeight），所以 sizeof 12 vs 16 是两条独立读数；而 `tMax`/`rayFlags` 的
	// **偏移量差 4**（8/12 vs 4/8）恰好是"字段序被抄错"时唯一会响的地方——两条都留着才有分辨力。
	// 变异红线：把 rt_gt.trace.slang 从 compute-push 名单里摘掉 → 生成物没有 RtGtTracePush
	// → 本用例连编译都过不了（同时下方总数锚 11→10 红）。
	CHECK(sizeof(RtGtTracePush) == 12);
	CHECK(offsetof(RtGtTracePush, rayCount) == 0);
	CHECK(offsetof(RtGtTracePush, tMax) == 4);
	CHECK(offsetof(RtGtTracePush, rayFlags) == 8);

	// ── rt_gt_sky.trace.slang `struct RtGtSkyPush { uint probeCount; uint sampleCount;
	//      uint selfCheck; float tMax; }`（GT 刀 6-B，探针天空项）──
	// 期望值 = 声明序 + scalar layout 手算：四个 4B 字段紧排 0/4/8/12，总 16。
	// 与 RtGtTracePush 的区别（12B / tMax 在偏移 4）正是"两枚 push 各自的字段序"独立性的锚点：
	// 谁把两枚 struct 的字段互抄，sizeof 或 tMax 偏移当场红。
	CHECK(sizeof(RtGtSkyPush) == 16);
	CHECK(offsetof(RtGtSkyPush, probeCount) == 0);
	CHECK(offsetof(RtGtSkyPush, sampleCount) == 4);
	CHECK(offsetof(RtGtSkyPush, selfCheck) == 8);
	CHECK(offsetof(RtGtSkyPush, tMax) == 12);

	// ── rt_gt_bounce.trace.slang `struct RtGtBouncePush { uint probeCount; uint sampleCount;
	//      uint instanceCount; float tMax; }`（GT 刀 6-C，命中面项）──
	// 期望值 = 声明序 + scalar layout 手算：四个 4B 字段紧排 0/4/8/12，总 16。
	CHECK(sizeof(RtGtBouncePush) == 16);
	CHECK(offsetof(RtGtBouncePush, probeCount) == 0);
	CHECK(offsetof(RtGtBouncePush, sampleCount) == 4);
	CHECK(offsetof(RtGtBouncePush, instanceCount) == 8);
	CHECK(offsetof(RtGtBouncePush, tMax) == 12);

	// ── rt_gt_pixel.trace.slang `struct RtGtPixelPush { uint pixelCount; uint skySampleCount;
	//      uint bounceSampleCount; uint instanceCount; float tMax; uint pixelOffset; }`
	//      （GT 逐像素 direct；pixelOffset = 分块 dispatch 的块首）──
	// 期望值 = 声明序 + scalar layout 手算：六个 4B 字段紧排 0/4/8/12/16/20，总 24。
	// 与 RtGtBouncePush（四个字段、tMax 在 12）差两个中间字段 ⟹ 谁把两枚 push 互抄，sizeof
	// 或 tMax/pixelOffset 偏移当场红。
	CHECK(sizeof(RtGtPixelPush) == 24);
	CHECK(offsetof(RtGtPixelPush, pixelCount) == 0);
	CHECK(offsetof(RtGtPixelPush, skySampleCount) == 4);
	CHECK(offsetof(RtGtPixelPush, bounceSampleCount) == 8);
	CHECK(offsetof(RtGtPixelPush, instanceCount) == 12);
	CHECK(offsetof(RtGtPixelPush, tMax) == 16);
	CHECK(offsetof(RtGtPixelPush, pixelOffset) == 20);

	// ── rt_gt_probe_direct.trace.slang `struct RtGtProbeDirectPush { uint pairCount;
	//      uint normalCount; uint skySampleCount; uint bounceSampleCount; uint instanceCount;
	//      float tMax; }`（GT 同探针 direct，2a）──
	// 期望值 = 声明序 + scalar layout 手算：六个 4B 字段紧排 0/4/8/12/16/20，总 24。
	// 与 RtGtPixelPush **同尺寸不同语义**（pixelCount→pairCount、pixelOffset→normalCount 挪到
	// 第 2 格、无 pixelOffset）⟹ 谁把两枚 push 互抄，字段名/偏移当场红（tMax 同格 16 是巧合，
	// 由 normalCount==4 钉住顺序）。
	CHECK(sizeof(RtGtProbeDirectPush) == 24);
	CHECK(offsetof(RtGtProbeDirectPush, pairCount) == 0);
	CHECK(offsetof(RtGtProbeDirectPush, normalCount) == 4);
	CHECK(offsetof(RtGtProbeDirectPush, skySampleCount) == 8);
	CHECK(offsetof(RtGtProbeDirectPush, bounceSampleCount) == 12);
	CHECK(offsetof(RtGtProbeDirectPush, instanceCount) == 16);
	CHECK(offsetof(RtGtProbeDirectPush, tMax) == 20);
}

TEST_CASE("GtaoTracePush 布局：16B 两枚 uint2（outExtent/fullExtent）") {
	// 期望值出处 = kdx/shaders/gtao_trace.comp.slang（docs/ssgi_gtao_plan.md 阶段 2 批 2A）：
	//   struct GtaoTracePush { uint2 outExtent; uint2 fullExtent; };
	// scalar layout = 两枚 uvec2 紧排 @0/@8，总 16（无 padding）。
	CHECK(sizeof(GtaoTracePush) == 16);
	CHECK(offsetof(GtaoTracePush, outExtent) == 0);
	CHECK(offsetof(GtaoTracePush, fullExtent) == 8);
}

TEST_CASE("SsgiTracePush 布局：24B（outExtent/fullExtent/frameIndex/pad）") {
	// 期望值出处 = kdx/shaders/ssgi_trace.comp.slang（docs/ssgi_gtao_plan.md 阶段 3/4）：
	//   struct SsgiTracePush { uint2 outExtent; uint2 fullExtent; uint frameIndex; uint pad; };
	// scalar layout = 两枚 uvec2 紧排 @0/@8，再两格 uint @16/@20，总 24（无 padding）。
	CHECK(sizeof(SsgiTracePush) == 24);
	CHECK(offsetof(SsgiTracePush, outExtent) == 0);
	CHECK(offsetof(SsgiTracePush, fullExtent) == 8);
	CHECK(offsetof(SsgiTracePush, frameIndex) == 16);
	CHECK(offsetof(SsgiTracePush, pad) == 20);
}

TEST_CASE("SsgiTemporalPush 布局：24B（halfExtent/fullExtent/historyValid/pad）") {
	// 期望值出处 = kdx/shaders/ssgi_temporal.comp.slang（docs/ssgi_gtao_plan.md 阶段 4 批 4B）：
	//   struct SsgiTemporalPush { uint2 halfExtent; uint2 fullExtent; uint historyValid; uint pad; };
	// scalar layout = 两枚 uvec2 @0/@8，historyValid @16、pad @20，总 24。
	CHECK(sizeof(SsgiTemporalPush) == 24);
	CHECK(offsetof(SsgiTemporalPush, halfExtent) == 0);
	CHECK(offsetof(SsgiTemporalPush, fullExtent) == 8);
	CHECK(offsetof(SsgiTemporalPush, historyValid) == 16);
	CHECK(offsetof(SsgiTemporalPush, pad) == 20);
}

TEST_CASE("SsgiSpatialPush 布局：16B（halfExtent/pad）") {
	// 期望值出处 = kdx/shaders/ssgi_spatial.comp.slang（docs/ssgi_gtao_plan.md 阶段 4 批 4B）：
	//   struct SsgiSpatialPush { uint2 halfExtent; uint2 pad; };
	// scalar layout = 两枚 uvec2 @0/@8，总 16。
	CHECK(sizeof(SsgiSpatialPush) == 16);
	CHECK(offsetof(SsgiSpatialPush, halfExtent) == 0);
	CHECK(offsetof(SsgiSpatialPush, pad) == 8);
}

TEST_CASE("DiTileCullPush 布局：24B 三枚 uint2（fullExtent/tileCount/hiZMip4Extent）") {
	// 期望值出处 = kdx/shaders/di_tile_cull.comp.slang（docs/raster_di_plan.md 阶段 1 批 1B-1）：
	//   struct DiTileCullPush { uint2 fullExtent; uint2 tileCount; uint2 hiZMip4Extent; };
	// scalar layout = 三枚 uvec2 紧排 @0/@8/@16，总 24（无 padding）。与 GtaoTracePush /
	// SsgiTracePush（两枚 uint2 = 16B）**不同尺寸**，照抄那两枚的构造体会少填 hiZMip4Extent。
	CHECK(sizeof(DiTileCullPush) == 24);
	CHECK(offsetof(DiTileCullPush, fullExtent) == 0);
	CHECK(offsetof(DiTileCullPush, tileCount) == 8);
	CHECK(offsetof(DiTileCullPush, hiZMip4Extent) == 16);
}

TEST_CASE("StaticPointShadowBakePush 布局：32B（float3+float + float + 3×uint）") {
	// 期望值出处 = kdx/shaders/static_point_shadow_bake.comp.slang
	// （docs/raster_di_plan.md 阶段 2 批 2A）：
	//   struct StaticPointShadowBakePush { float3 lightPos; float range; float tMin;
	//       uint atlasRes; uint layerOffsetWords; uint skipInstance; };
	// scalar layout：float3 = 12B、range @12、tMin @16、三个 uint @20/@24/@28，总 32。
	CHECK(sizeof(StaticPointShadowBakePush) == 32);
	CHECK(offsetof(StaticPointShadowBakePush, lightPos) == 0);
	CHECK(offsetof(StaticPointShadowBakePush, range) == 12);
	CHECK(offsetof(StaticPointShadowBakePush, tMin) == 16);
	CHECK(offsetof(StaticPointShadowBakePush, atlasRes) == 20);
	CHECK(offsetof(StaticPointShadowBakePush, layerOffsetWords) == 24);
	CHECK(offsetof(StaticPointShadowBakePush, skipInstance) == 28);
}

TEST_CASE("MaterialDebugPush 布局：16B 四格零 padding（width/height/view/pad）") {
	// 期望值出处 = kdx/shaders/material_debug.comp.slang：
	//   struct MaterialDebugPush { uint width; uint height; uint view; uint pad; };
	// scalar layout = 四格 4B 紧排 0/4/8/12，总 16（无 padding）。
	CHECK(sizeof(MaterialDebugPush) == 16);
	CHECK(offsetof(MaterialDebugPush, width) == 0);
	CHECK(offsetof(MaterialDebugPush, height) == 4);
	CHECK(offsetof(MaterialDebugPush, view) == 8);
	CHECK(offsetof(MaterialDebugPush, pad) == 12);
}

TEST_CASE("TrainingAccumAdjointPush 布局：pass7 标量子集 68B scalar 紧排（3B-2b-2b）") {
	// 期望值出处 = kdx/shaders/training_accum_adjoint.comp.slang：
	//   uint width/height（0/4）→ int2 renderSize(8) / upscaleSize(16) /
	//   previousFrameUpscaleSize(24) / maxRenderSize(32) → float2 jitterOffset(40) /
	//   downscaleFactor(48) → float deltaPreExposure(56) / frameIndex(60) /
	//   jitterPhaseCount(64)，总 68B（scalar layout 所有标量/向量 4 对齐、零 padding）。
	CHECK(sizeof(TrainingAccumAdjointPush) == 68);
	CHECK(offsetof(TrainingAccumAdjointPush, width) == 0);
	CHECK(offsetof(TrainingAccumAdjointPush, height) == 4);
	CHECK(offsetof(TrainingAccumAdjointPush, renderSize) == 8);
	CHECK(offsetof(TrainingAccumAdjointPush, upscaleSize) == 16);
	CHECK(offsetof(TrainingAccumAdjointPush, previousFrameUpscaleSize) == 24);
	CHECK(offsetof(TrainingAccumAdjointPush, maxRenderSize) == 32);
	CHECK(offsetof(TrainingAccumAdjointPush, jitterOffset) == 40);
	CHECK(offsetof(TrainingAccumAdjointPush, downscaleFactor) == 48);
	CHECK(offsetof(TrainingAccumAdjointPush, deltaPreExposure) == 56);
	CHECK(offsetof(TrainingAccumAdjointPush, frameIndex) == 60);
	CHECK(offsetof(TrainingAccumAdjointPush, jitterPhaseCount) == 64);
}

TEST_CASE("TrainingAccumLrAdjointPush 布局：pass7 LR 转置 40B scalar 紧排（3B-2b-2c）") {
	// 期望值出处 = kdx/shaders/training_accum_lr_adjoint.comp.slang：
	//   uint width/height（0/4）→ int2 renderSize(8)/upscaleSize(16)/maxRenderSize(24) →
	//   float2 jitterOffset(32)，总 40B。
	CHECK(sizeof(TrainingAccumLrAdjointPush) == 40);
	CHECK(offsetof(TrainingAccumLrAdjointPush, width) == 0);
	CHECK(offsetof(TrainingAccumLrAdjointPush, height) == 4);
	CHECK(offsetof(TrainingAccumLrAdjointPush, renderSize) == 8);
	CHECK(offsetof(TrainingAccumLrAdjointPush, upscaleSize) == 16);
	CHECK(offsetof(TrainingAccumLrAdjointPush, maxRenderSize) == 24);
	CHECK(offsetof(TrainingAccumLrAdjointPush, jitterOffset) == 32);
}

TEST_CASE("TrainingInstabilityAdjointPush 布局：pass6 adjoint 52B scalar 紧排（3B-2b-2d）") {
	// 期望值出处 = kdx/shaders/training_instability_adjoint.comp.slang：
	//   uint width; uint height; int2 renderSize; int2 previousFrameRenderSize;
	//   int2 maxRenderSize; float2 jitterOffset; float2 previousFrameJitterOffset;
	//   float deltaPreExposure;
	CHECK(sizeof(TrainingInstabilityAdjointPush) == 52);
	CHECK(offsetof(TrainingInstabilityAdjointPush, width) == 0);
	CHECK(offsetof(TrainingInstabilityAdjointPush, height) == 4);
	CHECK(offsetof(TrainingInstabilityAdjointPush, renderSize) == 8);
	CHECK(offsetof(TrainingInstabilityAdjointPush, previousFrameRenderSize) == 16);
	CHECK(offsetof(TrainingInstabilityAdjointPush, maxRenderSize) == 24);
	CHECK(offsetof(TrainingInstabilityAdjointPush, jitterOffset) == 32);
	CHECK(offsetof(TrainingInstabilityAdjointPush, previousFrameJitterOffset) == 40);
	CHECK(offsetof(TrainingInstabilityAdjointPush, deltaPreExposure) == 48);
}

TEST_CASE("TrainingReactivityAdjointPush 布局：pass5 重放 60B scalar 紧排（3B-2b-2c）") {
	// 期望值出处 = kdx/shaders/training_reactivity_adjoint.comp.slang：
	//   uint width/height（0/4）→ int2 renderSize(8)/previousFrameRenderSize(16)/
	//   maxRenderSize(24) → float4 deviceToViewDepth(32) → float2 jitterOffset(48) →
	//   float viewSpaceToMetersFactor(56)，总 60B。
	CHECK(sizeof(TrainingReactivityAdjointPush) == 60);
	CHECK(offsetof(TrainingReactivityAdjointPush, width) == 0);
	CHECK(offsetof(TrainingReactivityAdjointPush, height) == 4);
	CHECK(offsetof(TrainingReactivityAdjointPush, renderSize) == 8);
	CHECK(offsetof(TrainingReactivityAdjointPush, previousFrameRenderSize) == 16);
	CHECK(offsetof(TrainingReactivityAdjointPush, maxRenderSize) == 24);
	CHECK(offsetof(TrainingReactivityAdjointPush, deviceToViewDepth) == 32);
	CHECK(offsetof(TrainingReactivityAdjointPush, jitterOffset) == 48);
	CHECK(offsetof(TrainingReactivityAdjointPush, viewSpaceToMetersFactor) == 56);
}

TEST_CASE("TrainingDparamsReducePush 布局：16B 四格（width/height/renderWidth/renderHeight）") {
	// 期望值出处 = kdx/shaders/training_dparams_reduce.comp.slang：
	//   uint width/height（0/4 = 输出分辨率块网格）→ uint renderWidth/renderHeight（8/12 =
	//   reactivity 块网格，3B-2b-2c 追加）。16B。
	CHECK(sizeof(TrainingDparamsReducePush) == 16);
	CHECK(offsetof(TrainingDparamsReducePush, width) == 0);
	CHECK(offsetof(TrainingDparamsReducePush, height) == 4);
	CHECK(offsetof(TrainingDparamsReducePush, renderWidth) == 8);
	CHECK(offsetof(TrainingDparamsReducePush, renderHeight) == 12);
}

TEST_CASE("TrainingTemporalPrevOut{Clear,Adjoint,Finalize}Push 布局（切片 3a：8B / 24B / 16B）") {
	// 期望值出处 = kdx/shaders/training_temporal_prev_out_{clear,adjoint,finalize}.comp.slang：
	// clear: width@0/height@4（8B）；adjoint: width/height/velocityWidth/velocityHeight/
	// temporalActive@0..16 + temporalWeight@20（24B）；finalize: width/height/temporalActive@0..8
	// + temporalWeight@12（16B）。
	CHECK(sizeof(TrainingTemporalPrevOutClearPush) == 8);
	CHECK(offsetof(TrainingTemporalPrevOutClearPush, width) == 0);
	CHECK(offsetof(TrainingTemporalPrevOutClearPush, height) == 4);
	CHECK(sizeof(TrainingTemporalPrevOutAdjointPush) == 24);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, width) == 0);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, height) == 4);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, velocityWidth) == 8);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, velocityHeight) == 12);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, temporalActive) == 16);
	CHECK(offsetof(TrainingTemporalPrevOutAdjointPush, temporalWeight) == 20);
	CHECK(sizeof(TrainingTemporalPrevOutFinalizePush) == 16);
	CHECK(offsetof(TrainingTemporalPrevOutFinalizePush, width) == 0);
	CHECK(offsetof(TrainingTemporalPrevOutFinalizePush, height) == 4);
	CHECK(offsetof(TrainingTemporalPrevOutFinalizePush, temporalActive) == 8);
	CHECK(offsetof(TrainingTemporalPrevOutFinalizePush, temporalWeight) == 12);
}

TEST_CASE("数量锚点：生成物里恰好 71 个 struct（漏登记一枚 shader / 漏一枚 push 契约都红）") {
	// 🔴 先钉"读到了真文件"，再钉总数——空文本上的 count==8 是假绿，而"文件读不到"恰恰是
	// 路径写错、生成物被删这类真事故的样子。
	const std::string text = readProduct();
	INFO("path = " << KDX_COMPUTE_PUSH_CPPM);
	REQUIRE(!text.empty());
	// 38 = kdx/generated/compute_push_types_generated.cppm 里的 struct 数（名单真相源 =
	// cmake/KdxReflection.cmake 的 kdx_reflect_compute_push 参数表）。下面只列到能说明"哪些族
	// 的 push 在这里对账"的程度，枚数本身由下面的 CHECK 钉住：
	//  · 管线族：Cull / EnvPrefilter / EvssmDown / EvssmMoments / Fanout / IzbCreate /
	//    IzbPrime / MipGen；
	//  · RTGI + ReSTIR GI 生产段与去噪尾：RtgiProbe / RtgiProbeGrid / RtgiSurfaceProbe /
	//    RtgiAtrous / RtgiUpsample / RtgiDenoisePack / RtgiDenoiseTemporal / RtgiDenoiseUnpack /
	//    RestirInit / RestirResolve / RestirTemporal / RestirSpatial；
	//  · RT pipeline 的 raygen：RtGtTrace / RtGtSky / RtGtBounce / RtGtPixel / RtGtProbeDirect；
	//  · ReSTIR DI：RtgiDiInitial / RtgiDiTemporal / RtgiDiSpatial / RtgiDiFinal；
	//  · 后处理 compute 链：Water / TransmissionCopy / BloomPrefilter / BloomBlur / BloomApply。
	// 2026-12-08 退役的 legacy 生产段（trace / temporal / skynee / history_fix）四枚已删除。
	// 🔴 各枚之间"同偏移不同名/不同型"的风险由下面各自的 TEST_CASE 钉住，本清单不重复。
	//  第 27/29 枚 = rtgi_denoise_pack / rtgi_denoise_temporal / rtgi_denoise_unpack 的三枚 push
	//   （denoise 形状去噪尾；各四格、各 16B）。第二刀起**三枚不再同形**：
	//   · pack 的 @8/@12 从 pad0/pad1 **换名成 fullW/fullH**（本 pass 要读全分辨率 G-buffer，
	//     「按哪张图 dispatch」与「G-buffer 有多大」是两件事）；
	//   · temporal 的 @8 是 `historyValid`（首帧/换代帧置 0），@12 才是 pad0；
	//   · unpack 仍是 halfW/halfH/pad0/pad1（它只搬半分辨率，没有全分辨率可读）。
	//   🔴 三枚**同尺寸**（互抄编得过），而 @8 那一格在三个地方分别叫 fullW / historyValid /
	//   pad0 ——照抄别枚的构造体填本枚，全分辨率尺寸会被当 pad 丢掉、越界守卫拿到 0
	//   （`tid.x >= 0u` 恒假 ⟹ 整张图静默不写），或把尺寸数当布尔用（恒真）。下面那三条按名字
	//   offsetof 的用例就是这三把锁。
	// ⚠ 序号注：原第 34/35 枚是 vendor 去噪尾的 adapter / external_unpack 两枚 push，
	//   该路径 2026-11-20 已删除（`just reflect` 后生成物少两枚），下面序号相应前移两格。
	// 第 30 枚 = rtgi_di_initial.comp.slang 的 RtgiDiInitialPush（ReSTIR DI Stage 4b）：
	// 四格全 uint；第 33 枚 = rtgi_di_temporal.comp.slang 的 RtgiDiTemporalPush
	// （fullW/fullH/frameIndex/maxHistoryLength/historyValid —— @12 与 initial 的 maxLights
	// 同格不同义，@16 是换代判据的布尔；⚠ 原本末尾还有三格，都已随各自的机制删除：
	// 沸腾过滤两格（2026-11-13）与 Stage 4c-3a 追加的 `enablePermutationSampling`
	// （2026-11-14：字段从来没有消费者 ⟹ 反向锚点在 `tests/test_restir_gi.cppm`，
	// shader / 节点体 / 生成物三处都不许再出现这个名字）。32B → 24B → **20B**）；第 32 枚 =
	// rtgi_di_spatial.comp.slang 的
	// RtgiDiSpatialPush（fullW/fullH/frameIndex/neighborCount + **float neighborRadius** 在 @16
	// + **biasCorrectionMode** 在 @20 —— 与 temporal 的 @12/@16 同格不同义，串一位 = 半径恒 0 /
	// mode 恒 Basic；24B）。⚠ 2026-11-13 删掉 disocclusion boost / discountNaiveSamples 三条
	// 字段后**布局真的变了**：biasCorrectionMode 从 @32 前移到 @20，尺寸 36B → 24B（生成物的
	// static_assert 跟着 `just reflect` 走；这里只记"为什么"）。第 33 枚 =
	// rtgi_di_final.comp.slang 的 RtgiDiFinalPush（fullW/fullH/historyValid/float historyWeight
	// + 2026-12-27 末尾 `uint frameIndex` 五格；20B）。⚠ 2026-11-13 删掉
	// `enableVisibilityShortcut` 一格后 12B → 8B；直出时域累积加回两格（首帧/换代判据 +
	// 灯位置信权重）→ 16B；策略变体多 SSP 逐帧旋转加 frameIndex → 20B（前四格偏移不变；
	// 生成物的 static_assert 跟着 `just reflect` 走；这里只记"为什么"）。
	// "少登记/漏编译"会让节点体按名查不到 push 布局。
	// 变异红线 ②：那条名单少一行 → 这里少一 → 红。
	// P2 自发光烘焙新增第 35 枚 `RtgiEmissiveProbePush`（rtgi_emissive_probe.comp.slang）。
	// I2 Phase 3b 新增第 36 枚 `PointEvssmMomentsPush`（point_evssm_moments.comp.slang）。
	// VFX 粒子（docs/粒子特效_plan.md §4.2）新增两枚：`VfxSpawnPush` / `VfxSimPush`。
	// 批 1B 共享 Hi-Z 深度金字塔新增两枚：`HiZInitPush` / `HiZDownPush`
	// （hi_z_init / hi_z_downsample.comp.slang，2026-12 批 1B）。
	// 批 2A GTAO 新增一枚：`GtaoTracePush`（gtao_trace.comp.slang）。
	// 批 3A SSGI 新增一枚：`SsgiTracePush`（ssgi_trace.comp.slang）。
	// 阶段 4 批 4B 新增两枚：`SsgiTemporalPush`（ssgi_temporal.comp.slang）与
	// `SsgiSpatialPush`（ssgi_spatial.comp.slang）。
	// 批 1B-1 光栅直接光 Tiled 剔除新增一枚：`DiTileCullPush`（di_tile_cull.comp.slang）。
	// 阶段 2 批 2A 静态点光八面体阴影烘焙新增一枚：`StaticPointShadowBakePush`
	// （static_point_shadow_bake.comp.slang）。
	// 阶段 3B-2a 训练 loss 段新增三枚（TrainingGtUploadPush / TrainingLossPush /
	// TrainingLossReducePush，均 8B = 2×uint）。
	// 阶段 3B-2b-1 再增两枚：TrainingRcasAdjointPush / TrainingDparamsReducePush（同 8B）。
	// 阶段 3B-2b-2b 再增一枚：TrainingAccumAdjointPush（前向 pass7 push 标量子集 68B）。
	// 阶段 3B-2b-2c 再增两枚：TrainingAccumLrAdjointPush（40B）/
	// TrainingReactivityAdjointPush（60B）；TrainingDparamsReducePush 扩到 16B。
	// 阶段 4 切片 2 再增两枚：TrainingLossTemporalPush（20B）/ TrainingTemporalDlossPush（16B）；
	// TrainingLossReducePush 扩到 16B（temporalActive/temporalWeight）。
	// 阶段 4 切片 3a 再增三枚：TrainingTemporalPrevOutClearPush（8B）/
	// TrainingTemporalPrevOutAdjointPush（24B）/ TrainingTemporalPrevOutFinalizePush（16B）。
	CHECK(countOccurrences(text, "export struct ") == 71);
	// 每个 struct 都得带尺寸 assert（模板按 size>0 才发；一条 size 静默变 0 = 那一枚的布局
	// 从此没有编译期守卫，而总数仍是 10）。
	CHECK(countOccurrences(text, "static_assert(sizeof(") == 71);
}

TEST_CASE("RtgiAtrousPush 布局：末格之后零 padding，step 在第 5 格（与 trace/temporal 的第 6 格分家）") {
	// 落点与理由逐字同 `RestirTemporalPush` 那条（生成物才量得到 shader）。本枚的**独有**风险 =
	// 前三枚 push（trace/temporal/atrous）**共享前四格的名字与偏移**（atrous 没有 frameIndex，
	// 从 halfW 起）——谁把 atrous 的构造体照 temporal 抄（把 frameIndex 放第 0 格），前五格里
	// 只有第 5 格分家（trace=tMax / temporal=historyValid / atrous=step），互不抄的钉法与
	// 上面那条同构：**各按自己的字段名 offsetof**。
	// ⚠ 本枚**不写** `sizeof == 某个数`：尺寸与偏移的唯一来源是生成物（它自带 sizeof/offsetof
	//   的 static_assert），测试里再抄一个数就是第二份真相，而 shader 加一格时它会**静默变旧**。
	//   下面的钉法只依赖生成物自身的名字与相邻关系（末格 + 一格 = sizeof ⟺ 中间无 padding）。
	CHECK(offsetof(RtgiAtrousPush, halfW) == 0);   // 首格 = 0 是偏移的**基准**，不是抄来的数
	CHECK(offsetof(RtgiAtrousPush, halfH) == 4);
	CHECK(offsetof(RtgiAtrousPush, fullW) == 8);
	CHECK(offsetof(RtgiAtrousPush, fullH) == 12);
	// 🔴 step @16：三条 à-trous pass 的全部差别就这一个数（1/2/4）。它与 temporal 的
	// historyValid 同偏移不同名——照抄构造体不会崩，只会让三轮全跑 step=0（钳边后 = 每轮
	// 只采中心 = 恒等滤波，画面"能动"但去噪静默不存在）。本 assert 按名字量 ⟹ 抄了编不过。
	CHECK(offsetof(RtgiAtrousPush, step) == 16);
	// 🔴 第 6 格 `outAlphaViewZ` @20（递归那一刀 2026-11-15 把这一格从保留位升成**语义位**：
	// 门开档第 0 轮的输出 `.a` 透传 viewZ，因为那张图 = 下一帧 temporal 的颜色历史）。
	// 布局没变（同偏移同尺寸、仍是 32B 零 padding），变的只是名字——而名字正是本条按名 offsetof
	// 的意义：谁把别的 push 的构造体照抄过来（那边 @20 是 frameIndex / pad0），编不过。
	CHECK(offsetof(RtgiAtrousPush, outAlphaViewZ) == 20);
	// 🔴 第 7 格 `copyOnly` @24（M3 缩核 2026-11-16 把这格从保留位升成**语义位**：门开档
	// 第 2 轮退化为逐字节拷贝）。布局没变（同偏移同尺寸、仍是 32B 零 padding），变的只是名字
	// ——而名字正是本条按名 offsetof 的意义：谁把别的 push 的构造体照抄过来，编不过。
	// 与上一格 `outAlphaViewZ` 同一条纪律：**同宽、相邻、语义位**，串一位 = 把"拷贝档"当
	// ".a 档"用（画面照动，只是 denoise 臂静默不滤波）。
	CHECK(offsetof(RtgiAtrousPush, copyOnly) == 24);
	// 🔴 第 8 格 `lumaSigmaCalibrated` @28（σ_l 尺度标定 2026-11-16 把这格从保留位升成**语义位**：
	// denoise 尾吃 K=0.25 的标定档，legacy 尾/出厂档恒吃 1.0）。布局没变（同偏移同尺寸、仍是 32B 零
	// padding），变的只是名字——名字正是本条按名 offsetof 的意义：谁把别的 push 的构造体照抄过来
	// （那边 @28 是 pad0 / pad1），编不过。
	// 与上一格 `copyOnly` **同宽、相邻、都是语义位**：串一位 = 把"拷贝档"当"σ_l 档"用。
	CHECK(offsetof(RtgiAtrousPush, lumaSigmaCalibrated) == 28);
	// 🔴 第 9 格 `sigmaLumaK`（float @32，2026-11-17：σ_l 的亮度系数 K 从 shader 的
	//   `kSigmaLumaKLegacy = 1.0` 搬进配置 `rtgi.denoise.sigma_luma`）。
	//   ⚠ 本处**不写**任何字面偏移/尺寸：布局的唯一来源是生成物（`just reflect` 产出，
	//   它自带的 sizeof/offsetof static_assert 就是判据），这里再抄一个 `32` 就是第二份真相。
	//   钉的是**结构关系**：它是末格、紧跟在 `lumaSigmaCalibrated` 之后、中间无 padding
	//   （⟹ sizeof 恰等于末格偏移 + 一格）。谁在中间插一格或改尺寸，这三条之一立刻红。
	CHECK(offsetof(RtgiAtrousPush, sigmaLumaK)
		== offsetof(RtgiAtrousPush, lumaSigmaCalibrated) + 4);
	CHECK(sizeof(RtgiAtrousPush) == offsetof(RtgiAtrousPush, sigmaLumaK) + 4);
	// ⚠ 2026-11-19 噪点批曾在**末槽**追加过第 10 格 `normalRoughAware`（法向门吃不吃粗糙度），
	//   2026-11-20 B′ **已撤**：那枚位门不住浮点重排（σ 一旦成运行时值，`/(2σ²)` 折不成倒数，
	//   门关 / legacy 两枚逐位截图锚各漂 38 / 43 个 1-LSB 像素），粗糙度感知改成**按臂出编译期
	//   变体**（`kdx_shader_defined` + 节点体 `atrousSpvPath`）。所以"末格 = `sigmaLumaK`、36B"
	//   是 B′ 的现场，不是忘了改：想在这里加门位 = 把 B′ 退回第一版，先读
	//   `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` 那条。
	// 🔴 与其余 rtgi push **不同尺寸**（本枚多出的这一格是 float，而那几枚到 32B 为止）：
	// 照抄别枚的构造体填本枚 ⟹ 少填一格编不过，多填也编不过。
	CHECK(sizeof(RtgiAtrousPush) != sizeof(RtgiUpsamplePush));
	// 🔴 **本枚没有 frameIndex**（纯逐帧、无时间输入）：`halfW` 因此落在 @0（带时域的 push
	// 都以 frameIndex 开头、尺寸字段后移一格）⟹ 照抄带时域那族构造体会字段名对不上而编不过，
	// 而不是悄悄把帧号当宽度用。
	CHECK(offsetof(RtgiAtrousPush, halfW) == 0);
}

TEST_CASE("RtgiUpsamplePush 布局：32B 零 padding，downscale 在第 5 格（与 atrous 的 step 同格不同名）") {
	// 落点与理由逐字同 `RtgiAtrousPush` 那条（生成物才量得到 shader）。本枚独有风险 =
	// `downscale` 与 atrous 的 `step` **同偏移（16）不同名**，而两者语义差一个量级的关系
	// （step = 1/2/4 逐轮；downscale = 2 恒定）：照抄构造体不会崩，只会让半→全的坐标映射用
	// 错的倍数（症状 = GI 相对表面整体缩放/错位）。本 assert 按名字量 ⟹ 抄了编不过。
	CHECK(sizeof(RtgiUpsamplePush) == 32);
	CHECK(offsetof(RtgiUpsamplePush, fullW) == 0);
	CHECK(offsetof(RtgiUpsamplePush, fullH) == 4);
	CHECK(offsetof(RtgiUpsamplePush, halfW) == 8);
	CHECK(offsetof(RtgiUpsamplePush, halfH) == 12);
	CHECK(offsetof(RtgiUpsamplePush, downscale) == 16);
	CHECK(offsetof(RtgiUpsamplePush, pad0) == 20);
	CHECK(offsetof(RtgiUpsamplePush, pad1) == 24);
	CHECK(offsetof(RtgiUpsamplePush, pad2) == 28);
	// 前四格与 atrous **同名**（halfW/halfH/fullW/fullH）但**顺序不同**：本枚按
	// fullW/fullH/halfW/halfH 排，atrous 按 halfW/halfH/fullW/halfH。互抄 ⟹ 半/全尺寸互换，
	// dispatch 守卫按全分辨率当半分辨率跑（组数翻倍，尾部线程早退恰好掩盖一半，症状是"边缘一圈
	// 没上采样"或越界写）。两条同名字段的偏移**必须不同**，这两条断言就是那把锁。
	CHECK(offsetof(RtgiUpsamplePush, fullW) != offsetof(RtgiAtrousPush, fullW));
	CHECK(offsetof(RtgiUpsamplePush, halfW) != offsetof(RtgiAtrousPush, halfW));
	// 🔴 `downscale`（本枚 @16）与 `step`（atrous @16）**同偏移不同名**：各按自己的名字
	// offsetof 才编得过，抄构造体时字段名对不上 = 编译失败（而不是运行时把 2 当 step 用）。
	CHECK(offsetof(RtgiAtrousPush, step) == 16);
}

TEST_CASE("RtgiDenoise*Push 三枚布局：pack/unpack 同尺寸**不**可互抄（只能靠名字分辨），temporal 已分家") {
	// 落点与理由逐字同 `RtgiUpsamplePush` 那条（生成物才量得到 shader）。本用例的**独有**风险 =
	// pack 与 unpack 前四格**同偏移不同名**，而第 3/4 格在三个地方**分别叫**：pack = fullW/fullH
	// （第二刀起要读全分辨率 G-buffer）、temporal = historyValid + 帽子两枚 + γ、
	// unpack = pad0/pad1。`RtgiAtrousPush` 的 @8/@12 也叫 fullW/fullH。照抄别枚的构造体填本枚
	// 在 C++ 侧**编得过**（字段名全在、只是含义错），所以分辨力只在"各按自己的名字 offsetof"上
	// （债-118 说的"位置聚合初始化"那个无机器判据的洞，在本枚的对策是**消费点必须用指定初始化**）。
	//   P1.5 起 pack 从 16B 长到 20B（末格 = 同一族的第五枚 `hitdist_meter_scale`），
	//   ⚠ 2026-11-18 P2a 第 2 步再长到 **24B**（末格 = 分通道档档位），unpack 也从 16B 长到 20B
	//   （两枚保留格升成真字段 + 同一枚档位）⟹ 那两枚一度是 24 / 20；P3（2026-11-18）起
	//   temporal 是 **36**（末两格 = 置信度加成 + 哪一路的身份位），pack/unpack 没动；
	//   **P4a（2026-11-19）pack 再长到 28B**（末格 = 湿面能力组门位），unpack 仍 20B ⟹
	//   pack 比 unpack 多**两格**（米刻度 + 湿面门）。守卫因此从"名字对不对"升级成
	//   "名字 + 尺寸一起对"（下面那条 pack↔unpack 的关系钉的是**差两格**）。
	// P4c（2026-11-19）起 8 格 / 32B（第七格 wetSpecFilter 是 P4a、第八格 wetFarWeight 是 P4c）；
	// **P4d（2026-11-19）起 9 格 / 36B**（末格 = 第九格 `wetFarEnd`，float = 那条地板的衰减终点）。
	CHECK(sizeof(RtgiDenoisePackPush) == 24);
	CHECK(offsetof(RtgiDenoisePackPush, halfW) == 0);
	CHECK(offsetof(RtgiDenoisePackPush, halfH) == 4);
	// 🔴 pack 的 @8/@12 是**真字段** fullW/fullH（第一刀那两枚 pad 已换名）：本 pass 现在读
	// depth/normal/metalrough 三张全分辨率图，只给一对尺寸的话，尾部一列会按错的口径 clamp
	// （而那种错在 radiance 上是恒等的、看不出来）。
	CHECK(offsetof(RtgiDenoisePackPush, fullW) == 8);
	CHECK(offsetof(RtgiDenoisePackPush, fullH) == 12);
	// 🔴 P1.5 起这一格是末格；**P2a 第 2 步起它后面还有一格档位**（见下面那两条），所以这里只钉
	// "它还在 @16 且与末格相邻"，末格那条判据交给下面那条 sizeof（两枚不同型的格子挨在一起，
	// 串一位的现场见下面那条 P2a 注释）。
	CHECK(offsetof(RtgiDenoisePackPush, hitDistMeterScale) == 16);
	// P2a 第 2 步（2026-11-18）：pack 的**末格** = 分通道档档位（它决定第五张输出
	// `rtgi_denoise_radiance_spec` 写不写）。⚠ 它与上面那枚米刻度**相邻且不同型**（float 之后紧跟
	// uint）：串一位 = 把 1.0 的位模式当门用（非零 ⟹ 恒真 ⟹ 门关档也去写那张别名槽，把 diffuse
	// 那一路的 radiance 盖成 specular），或把档位当米刻度用（s 变成 1e-44 那一类 ⟹ 整屏判成
	// "命中无穷远"）。末格 + 一格 = sizeof，同时钉住"它是末格"。
	CHECK(offsetof(RtgiDenoisePackPush, splitTail)
		== offsetof(RtgiDenoisePackPush, hitDistMeterScale) + 4);
	// 债-204：原 P4a 三格已删，splitTail 重新是末格（按名 + 相邻 + 末格 = sizeof）。
	CHECK(sizeof(RtgiDenoisePackPush) == offsetof(RtgiDenoisePackPush, splitTail) + 4);
	// temporal：@8 是**门**（historyValid），@12 起是三格 **float**（帽子两枚 + γ，2026-11-17
	// 从 shader 的 `static const` 搬进配置 `rtgi.denoise`）。原来的 `pad0` 已让位给它们。
	CHECK(offsetof(RtgiDenoiseTemporalPush, halfW) == 0);
	CHECK(offsetof(RtgiDenoiseTemporalPush, halfH) == 4);
	CHECK(offsetof(RtgiDenoiseTemporalPush, historyValid) == 8);
	// 🔴 三枚 float **同型相邻**：串一位 = 拿 γ 当帽子用（画面照动、VVL 照静默），而节点体
	//   那侧是指定初始化（`.slowHistory = denoise.slowHistory`）⟹ 改名/换序当场编不过。
	//   本处的钉法全部**由生成物自身派生**（不写死 12/16/20：抄数字 = 第二份布局真相）；
	//   三格**存在性**不需要断言——下面的按名 offsetof 编不过 = 名字没了的形态。
	CHECK(offsetof(RtgiDenoiseTemporalPush, slowHistory)
		== offsetof(RtgiDenoiseTemporalPush, historyValid) + 4);
	CHECK(offsetof(RtgiDenoiseTemporalPush, fastHistory)
		== offsetof(RtgiDenoiseTemporalPush, slowHistory) + 4);
	CHECK(offsetof(RtgiDenoiseTemporalPush, clipGamma)
		== offsetof(RtgiDenoiseTemporalPush, fastHistory) + 4);
	// P2a 第 2 步：分通道档档位（前六格一格不许动，同 resolve / pack 那两条依据）。
	// ⚠ 它与上面那枚 `clipGamma` **相邻且不同型**（float 之后紧跟 uint）：串一位 = 把 2.0 的
	//   位模式当门用（非零 ⟹ 恒真 = 无条件按方差解释矩），或把档位当 γ 用（γ 变成一个巨大的
	//   非规格化数 ⟹ 快历史裁剪的界塌掉）。
	CHECK(offsetof(RtgiDenoiseTemporalPush, splitTail)
		== offsetof(RtgiDenoiseTemporalPush, clipGamma) + 4);
	// 🔴 P3（2026-11-18）起 `splitTail` **不再是末格**（后面追加了 `confidenceExtra` 与
	//   `specPath` 两格）。原来那条 `sizeof == offsetof(splitTail) + 4` 因此**必须改掉**——
	//   留着它就变成"末格必须是 splitTail"的假判据（P2a 那次红过同型形态，见下面那条 ⚠）。
	//   末格判据交给下面 `specPath` 那两条（按名 + 相邻 + 末格 = sizeof）。
	// P3 第七格 `confidenceExtra`（float）紧跟 `splitTail`（uint）：两格**不同型相邻**，
	// 串一位 = 把帽子加成的数当门用（非零 ⟹ 恒真 = 门关档也无条件按新式解释深度判据），
	// 或把档位加成当 float 用。
	CHECK(offsetof(RtgiDenoiseTemporalPush, confidenceExtra)
		== offsetof(RtgiDenoiseTemporalPush, splitTail) + 4);
	// unpack：P2a 第 2 步起 20B。原来那两枚保留格（pad0/pad1）升成了**真字段**
	// （fullW/fullH + splitTail）—— 依据就是文件里那句"接 demodulation 时这里是第一格"。
	// 🔴 前四格仍是同一对尺寸（半在前、全在后），第五格才是档位：把 splitTail 与 fullW 串位
	//   = 拿 1280 当门用（恒真）而材质取点变成 (1,1) 那一格 ⟹ 整屏乘错材质。
	// 债-204：原 P3 第八格 `specPath` 已删，`confidenceExtra` 重新是末格。
	CHECK(sizeof(RtgiDenoiseTemporalPush) == offsetof(RtgiDenoiseTemporalPush, confidenceExtra) + 4);
	CHECK(sizeof(RtgiDenoiseTemporalPush) == 32);
	// unpack：P2a 第 2 步起 20B。
	CHECK(offsetof(RtgiDenoiseUnpackPush, halfW) == 0);
	CHECK(offsetof(RtgiDenoiseUnpackPush, halfH) == 4);
	CHECK(offsetof(RtgiDenoiseUnpackPush, fullW) == 8);
	CHECK(offsetof(RtgiDenoiseUnpackPush, fullH) == 12);
	CHECK(offsetof(RtgiDenoiseUnpackPush, splitTail) == 16);
	// 🔴 **同偏移不同名**（@8：pack=fullW / temporal=historyValid / unpack=fullW /
	// atrous=fullW）：各按自己的名字 offsetof ⟹ 抄构造体时字段名对不上 = 当场编不过。
	// pack ↔ unpack 前四格**同形**是刻意的（同一对尺寸），分辨力不能靠尺寸、只能靠名字；
	// 而两枚 unpack/pack 自 P2a 起已经分家（unpack 多一格档位），旧注释里"同尺寸四格"
	// 那句话对 unpack 不再成立 —— 名字仍是唯一防线。
	// temporal 自 2026-11-17 起**已经分家**（末三格 = 配置来的 float：两条帽子
	// + γ），把它的三格照抄进 pack/unpack 现在**编不过**——守卫从"名字对不对"升级成"编不编得过"。
	// 末格 + 一格 = sizeof ⟹ 中间没有 padding。`clipGamma` **不是末格**（它后面还有
	// `splitTail` / `confidenceExtra` 两格），所以这里钉的是"γ 之后隔**两格**就是 sizeof"：
	// 将来再插一格，这里红；把 `splitTail` 挪到 γ **前面**，上面那条按名相邻断言红。
	// ⚠ 旧版本这条写的是 `sizeof == offsetof(clipGamma) + 4`，P2a 之后它变成"末格必须是 γ"
	//   的假判据（当场红，见 2026-11-18 第 2 步未收尾时的那次红），别再抄回去。
	CHECK(sizeof(RtgiDenoiseTemporalPush) == offsetof(RtgiDenoiseTemporalPush, clipGamma) + 12);
	// 🔴 债-204 之后三枚的尺寸又分家：pack 24（多一枚 float 米刻度）、temporal 32（多两枚
	// float 帽子加成）、unpack 20。尺寸不等**不是**"抄不错"的保证 —— 同偏移同型不同名照样能
	// 串（历史上 pack @24 uint 湿面门 vs temporal @24 uint splitTail 就是一例）。
	// 真正的机器判据只剩**按名 offsetof**：下面这几条。
	// doctest 不吃 `&&`（Expression Too Complex，本文件已有多处注释写这条）。
	// pack 那侧的 24 由上面那条 `CHECK(sizeof(RtgiDenoisePackPush) == 24)` 钉，此处不重复。
	CHECK(sizeof(RtgiDenoiseTemporalPush) == 32);
	CHECK(sizeof(RtgiDenoiseTemporalPush) != sizeof(RtgiDenoiseUnpackPush));
	// 🔴 P1.5 起 pack 比 unpack **多一格**（@16 float 米刻度）；P2a 第 2 步两枚**各加了一格
	// 档位** ⟹ 现在是 **24 / 20 = 差一格**。这格差**不是**"可以互抄"：pack @16 是 float 米刻度、
	// @20 才是 uint 档位，而 unpack @16 就是那枚 uint 档位 —— **同一个偏移在两边两种解释**。
	// 把 pack 的构造体照抄进 unpack = 把 `1.0f` 的位模式（0x3F800000 ≠ 0）当门用 ⟹ **恒真**
	// ⟹ 门关档也走重建分支（出厂画面当场长出双乘 albedo 的暗边，而那正是本档要抓的反面）。
	// 抓它的手段只剩"各按自己的字段名填"：上面两条按名 offsetof 编不过 = 唯一机器判据。
	CHECK(sizeof(RtgiDenoisePackPush) == sizeof(RtgiDenoiseUnpackPush) + 4);
	// 🔴 与 `RtgiAtrousPush` 的**同偏移不同名**（@8 这边叫 fullW、temporal 那边叫 historyValid）。
	// ⚠ atrous 是 36B（末格 `sigmaLumaK` @32），pack/unpack 分别是 24/20 —— 尺寸不同**不**构成
	//   防线（同偏移同型不同名照样能串）。唯一机器判据 = 下面两条按名断言（字段名不存在即编不过）。
	CHECK(offsetof(RtgiDenoisePackPush, halfW) == offsetof(RtgiAtrousPush, halfW));
	// 🔴 pack 的 fullW 与 atrous 的 fullW **同偏移同义**（都是本帧渲染网格宽），而 temporal 在
	// 同一个偏移上放的是**门**——这条 CHECK 钉的是"同偏移不等于同含义"，别拿它当"可以互抄"的依据。
	CHECK(offsetof(RtgiDenoisePackPush, fullW) == offsetof(RtgiAtrousPush, fullW));
	CHECK(offsetof(RtgiDenoiseTemporalPush, historyValid) == offsetof(RtgiDenoisePackPush, fullW));

}

TEST_CASE("RestirTemporalPush 布局：32B 零 padding，窗长是末格") {
	// 前六格 = 帧号/四枚尺寸/historyValid（重投影口径），末两格 = tMax 与窗长。
	CHECK(offsetof(RestirTemporalPush, frameIndex) == 0);
	CHECK(offsetof(RestirTemporalPush, halfW) == 4);
	CHECK(offsetof(RestirTemporalPush, historyValid) == 20);
	// 🔴 `tMax`（float）紧贴在 historyValid（uint）之后。两者**同宽相邻**：
	// 串一位 = 把 1 当 1.4e-45 用（历史永远"有效"）或把 1000.0f 的位模式当布尔用，
	// 两种都不报错、不崩、不 VVL 响。按**名字**查（改名 = 编译不过，正是我们要的形态）。
	CHECK(offsetof(RestirTemporalPush, tMax) == 24);

	// ── 第 8 格 `historyWindow`（第 4 刀：配置 `rtgi.restir_history` 经 push 进 shader）──
	// 🔴 它**必须**排在末尾：shader 里那个 `kMaxHistoryLength` 常量已删（两份真相 = 本刀要消掉
	//   的东西），窗长只能从 push 进来。放末尾 ⟹ 前七格偏移一格未动（改的是尺寸，不是布局）。
	//   反过来，插在 historyValid 与 tMax 之间会让 `tMax` 从 24 漂到 28，而 CPU 侧照抄的
	//   构造体不会报错 —— 那正是本用例上面几行反复钉的那类静默错。
	//   ⚠ 它现在是**末格**（第 8 格）：沸腾过滤那两格 2026-11-13 已删除，本枚从 40B 缩回 32B，
	//   而前八格一格未动（`historyWindow == 28` 就是这条的读数）。
	CHECK(offsetof(RestirTemporalPush, historyWindow) == 28);
	// 与 `tMax` 同宽相邻（串一位 = 把 20 当 2.8e-44 用 ⟹ 窗长恒 0 = 静默退化成 k4n）
	CHECK(offsetof(RestirTemporalPush, historyWindow)
		== offsetof(RestirTemporalPush, tMax) + 4);
	// ── 尺寸：沸腾过滤两格删除后的形态（2026-11-13）──
	// 沸腾过滤两格删除后本枚缩回 32B，而**前八格偏移一格未动**（`tMax == 24`、
	// `historyWindow == 28` 就是这句话的读数）。
	CHECK(sizeof(RestirTemporalPush) == 32);
}

TEST_CASE("RestirSpatialPush 布局：32B 零 padding，末两格是邻居图案，且与 RestirTemporalPush 在第五格之后**分家**") {
	// 本枚的全部风险都集中在"它比 temporal 少一格"这件事上：前五格与 `RestirTemporalPush`
	// **同名同序**（frameIndex / 四枚尺寸），第六格那边是 `historyValid`、这边直接是 `tMax`。
	// 照抄 temporal 的构造体（把 historyValid 也带上）不会编译失败——shader 侧那六个字段
	// 全都在，只是多一个——而 CPU 侧写出的 28B 与 shader 读的 24B 不一致，
	// `tMax` 会落到 shader 没有的偏移上 ⟹ 天空样本的可见性远界与 Jacobian 的距离一起错，
	// 画面只是"天空复用得差一点"。所以这里按名字逐格钉，并**显式断言分家**。
	// 2026-11-10 起末尾追加两格（`neighborCount` @24 / `neighborRadius` @28）：追加在**末尾**
	// 是"前五格偏移逐字不变"的唯一保证，而这两格自身的新风险见下面那组交叉断言。
	CHECK(sizeof(RestirSpatialPush) == 32);
	CHECK(offsetof(RestirSpatialPush, frameIndex) == offsetof(RestirTemporalPush, frameIndex));
	CHECK(offsetof(RestirSpatialPush, halfW) == offsetof(RestirTemporalPush, halfW));
	CHECK(offsetof(RestirSpatialPush, halfH) == offsetof(RestirTemporalPush, halfH));
	CHECK(offsetof(RestirSpatialPush, fullW) == offsetof(RestirTemporalPush, fullW));
	CHECK(offsetof(RestirSpatialPush, fullH) == offsetof(RestirTemporalPush, fullH));
	// 🔴 分家的那一格：本枚的 tMax 在 20，temporal 的在 24（那边第 20 格是 historyValid）。
	CHECK(offsetof(RestirSpatialPush, tMax) == 20);
	CHECK(offsetof(RestirSpatialPush, tMax) != offsetof(RestirTemporalPush, tMax));
	CHECK(offsetof(RestirSpatialPush, tMax) == offsetof(RestirTemporalPush, historyValid));
	// 🔴 末两格**相邻且不同类型**（uint 紧跟 float 的反面：这里 float 紧跟 uint）：串一位 =
	//   把样本数 2 当 2.8e-45 的 float 用（半径恒 0 ⟹ 每个邻居都落回本像素自己、同一条
	//   reservoir 被 `Combine` 两次），或把 32.0f 的位模式当样本数用（天文数字次循环）。
	//   两种都不报错，只是画面"糊了一点"或"卡了一下"。按名字量 ⟹ 照抄构造体填错编不过。
	CHECK(offsetof(RestirSpatialPush, neighborCount) == 24);
	CHECK(offsetof(RestirSpatialPush, neighborRadius) == 28);
	// 反向半边：这两格**不许**与前面任何一格同偏移（同偏移 = 有一格其实没进布局，
	// 而 sizeof 仍可能是 32 —— 只钉 sizeof 与逐格偏移的"和"抓不到"两格叠在同一格上"）。
	CHECK(offsetof(RestirSpatialPush, neighborCount) != offsetof(RestirSpatialPush, tMax));
	CHECK(offsetof(RestirSpatialPush, neighborRadius) != offsetof(RestirSpatialPush, neighborCount));
	// 与 temporal 交叉：本枚比它少一格 `historyValid`，所以到这里两枚**同偏移不同名**：
	// 本枚 @24 = `neighborCount`(uint) 对 temporal @24 = `tMax`(float)；本枚 @28 =
	// `neighborRadius`(float) 对 temporal @28 = `historyWindow`(uint)。两对都是
	// **同偏移、不同类型** ⟹ 照抄 temporal 的构造体填本枚，uint 位会装进 float 槽
	//（2 变成 2.8e-45），编得过而半径恒 0。按名字 offsetof ⟹ 抄了编不过；这两条交叉断言
	// 钉的是"两枚到这里已经彻底分家"，而 sizeof 差恰为 8（少一格）。
	CHECK(offsetof(RestirSpatialPush, neighborCount) == offsetof(RestirTemporalPush, tMax));
	CHECK(offsetof(RestirSpatialPush, neighborRadius) == offsetof(RestirTemporalPush, historyWindow));
	// ⚠ 这一条原来是"neighborRadius 不与 temporal 的 `boilingStrength` 同偏移"；那格已删除
	// （2026-11-13）⟹ 改钉"它只与 temporal 的 `historyWindow` 同偏移，与 `tMax` 不同"——同一件事
	// 的正面表述（下面那条 `==` 就是它），所以这里不再重复。
	CHECK(offsetof(RestirSpatialPush, neighborRadius) != offsetof(RestirTemporalPush, tMax));
	// ⚠ 尺寸差原来是 8（temporal 多 `historyWindow` + 沸腾两格、spatial 多末两格）；沸腾两格删除
	//   之后两枚**同尺寸**（都是 8 格 32B），而"同尺寸"恰恰是最容易互抄构造体的形态 ⟹ 上面那组
	//   **同偏移不同类型**的交叉断言是这里唯一的守卫，别把它当冗余删掉。
	CHECK(sizeof(RestirSpatialPush) == sizeof(RestirTemporalPush));
}

TEST_CASE("RestirResolvePush 布局：72B 零 padding，sun 段逐格有序") {
	// 第 5 刀：本枚从 4 格长到 13 格（+ tMax + A 格的七格）。此前它**没有**专属用例
	//（只有上面枚数清单里那一行 + 生成物自带的 static_assert），加长之后风险变了性质：
	//  ① 前四格（四枚尺寸）一格不许动 —— `halfW` 与 `fullW` 串位 = 半→全纹素换算整体偏一格
	//    （链上其余 pass 反复点名的那条对齐红线），而"追加在末尾"是"门关时算术逐位不变"的
	//    全部依据，所以这里逐格钉死偏移，不只是钉 sizeof。
	//  ② 🔴 `sunSolidAngle`(float) 与 `sunEnabled`(uint) **相邻同宽**：串一位 = 把 9e-6 sr 的
	//    位模式当布尔用（非零 ⟹ 恒真）= 静默给每个像素补一份 A 格的光，而画面只是"亮了一点"。
	//    这条是天空亮格 NEE 在 push 侧唯一的守卫（填载荷的函数 = `skyNeeSunPayload`）。
	//  ③ sun 段逐格有序（见下面那组 offsetof）：字段序分家不算编译错，但它意味着"填进去的
	//    是不是同一个东西"没有机器保证 —— 而不一致时的症状正是双计/漏计。
	// P1（真 hitDist）：60B / 15 格；P1.5（米刻度）：64B / 16 格。⚠ 两枚新格都追加在**末尾**（同 ① 那条依据：前 14 格
	// 一格不许动，否则"门关时算术逐位不变"失去构造性保证）。它与 `splitSpecular` 是**相邻同宽的
	// 两枚门位**（都是 uint）——串一位 = 自研尾拿到"把 fixed2 当 specular 写"而外部尾拿到"不写
	// hitdist"，两臂同时错、而两臂都还有画面。这条风险与上面 ② 是同一条，只是换了两位。
	// A3c：末尾追加 `instanceCount`（@68，uint）→ 72B / 18 格。前 17 格偏移逐位不变。
	CHECK(sizeof(RestirResolvePush) == 72);
	CHECK(offsetof(RestirResolvePush, halfW) == 0);
	CHECK(offsetof(RestirResolvePush, halfH) == 4);
	CHECK(offsetof(RestirResolvePush, fullW) == 8);
	CHECK(offsetof(RestirResolvePush, fullH) == 12);
	CHECK(offsetof(RestirResolvePush, tMax) == 16);
	CHECK(offsetof(RestirResolvePush, sunDirX) == 20);
	CHECK(offsetof(RestirResolvePush, sunDirY) == 24);
	CHECK(offsetof(RestirResolvePush, sunDirZ) == 28);
	CHECK(offsetof(RestirResolvePush, sunR) == 32);
	CHECK(offsetof(RestirResolvePush, sunG) == 36);
	CHECK(offsetof(RestirResolvePush, sunB) == 40);
	CHECK(offsetof(RestirResolvePush, sunSolidAngle) == 44);
	CHECK(offsetof(RestirResolvePush, sunEnabled) == 48);
	CHECK(offsetof(RestirResolvePush, splitSpecular) == 52);
	// P1：两枚门位相邻且各占一格（串位 = 两臂的门同时错，见上面那条 ⚠）。
	CHECK(offsetof(RestirResolvePush, outHitDist) == 56);
	// P1.5：米刻度是 float、紧跟在两枚 uint 门位之后 —— 与上面那条"两枚门位相邻同宽"是同一条
	// 风险的另一半：串一位 = 把 0.01 的位模式当门用（非零 ⟹ 恒真 = 外部臂无条件归一化 /
	// 无条件写 hitdist），或反过来把门位当米刻度用（f 塌掉，整屏判成命中无穷远）。
	CHECK(offsetof(RestirResolvePush, hitDistMeterScale) == 60);
	// P2a（分通道档）：第三枚门位 `splitTail` 追加在**最末**（同 ① 那条依据），sizeof 跟着 +4。
	// 🔴 它与 `splitSpecular`/`outHitDist` 是**三枚同宽相邻的门位**（@52/@56/@64，中间隔着
	//   一格 float）：串一位 = 自研尾拿到"把 fixed2 当 specular 写"、外部臂拿到"无条件写矩"，
	//   两条臂同时错而两条臂都还有画面 —— 与上面那条 ⚠ 同一条风险，只是又加了一位。
	CHECK(offsetof(RestirResolvePush, splitTail) == 64);
	// A3c：`instanceCount` 追加在**最末**（同 ① 那条依据：前 17 格偏移一格不许动）。
	CHECK(offsetof(RestirResolvePush, instanceCount) == 68);
	CHECK(sizeof(RestirResolvePush) == offsetof(RestirResolvePush, instanceCount) + 4);
	CHECK(offsetof(RestirResolvePush, outHitDist) == offsetof(RestirResolvePush, splitSpecular) + 4);
}

TEST_CASE("反向用例：生成物里没有 MeshletCullPush（同一个 push 契约只准有一个真相源）") {
	// meshlet_cull.comp.slang 的 push（`cullPush` → MeshletCullPush）已由 meshlet_cull_schema.lua
	// 那条 slang 管线产出（generated/meshlet_cull_types_generated.cppm）。compute-push 管线的名单里
	// 刻意不列它——列了就等于给同一份布局开两个生成来源，两边哪天漂了没人能判哪份对。
	// 变异红线 ③：把它加进名单 → 本用例与总数锚双双红。
	const std::string text = readProduct();
	REQUIRE(!text.empty());
	// 反向用例的输入形态必须**能**违反这条契约：先证明这份文本确实是那份生成物（里面有别的
	// struct），否则"没有 MeshletCullPush"在一份空文件上也成立。
	REQUIRE(text.find("export struct CullPush") != std::string::npos);
	CHECK(text.find("MeshletCullPush") == std::string::npos);
}


TEST_CASE("C2c 镜面探针三枚 push 布局：124B / 12B / 24B，关键字段位置与 push 上限") {
	// 期望值出处 = kdx/shaders/rtgi_specular_probe.comp.slang / _box.comp.slang /
	// _prefilter.comp.slang 的 struct 声明序（标量 4B 紧排，零 padding）。
	// envIntensity 已从 push 移除（天空表建表时乘一次）；probeBase @120 用于分批 dispatch。
	CHECK(sizeof(RtgiSpecularProbePush) == 124);
	CHECK(sizeof(RtgiSpecularProbePush) <= 128u);
	CHECK(offsetof(RtgiSpecularProbePush, probeCount) == 0);
	CHECK(offsetof(RtgiSpecularProbePush, faceSize) == 4);
	CHECK(offsetof(RtgiSpecularProbePush, raysPerTexel) == 8);
	CHECK(offsetof(RtgiSpecularProbePush, instanceCount) == 12);
	CHECK(offsetof(RtgiSpecularProbePush, maskRejectIndex) == 16);
	CHECK(offsetof(RtgiSpecularProbePush, skyMissIndex) == 20);
	CHECK(offsetof(RtgiSpecularProbePush, fallbackIndex) == 24);
	CHECK(offsetof(RtgiSpecularProbePush, rayFlags) == 28);
	CHECK(offsetof(RtgiSpecularProbePush, tMax) == 32);
	CHECK(offsetof(RtgiSpecularProbePush, fieldReady) == 36);
	CHECK(offsetof(RtgiSpecularProbePush, skyBaseCount) == 40);
	CHECK(offsetof(RtgiSpecularProbePush, skyCellsPerBase) == 44);
	CHECK(offsetof(RtgiSpecularProbePush, sunDirection) == 48);
	CHECK(offsetof(RtgiSpecularProbePush, sunColor) == 60);
	CHECK(offsetof(RtgiSpecularProbePush, ambient) == 72);
	CHECK(offsetof(RtgiSpecularProbePush, fieldOrigin) == 84);
	CHECK(offsetof(RtgiSpecularProbePush, fieldExtent) == 96);
	CHECK(offsetof(RtgiSpecularProbePush, fieldRes) == 108);
	CHECK(offsetof(RtgiSpecularProbePush, probeBase) == 120);
	CHECK(sizeof(RtgiSpecularBoxPush) == 12);
	CHECK(offsetof(RtgiSpecularBoxPush, srcSize) == 0);
	CHECK(offsetof(RtgiSpecularBoxPush, dstSize) == 4);
	CHECK(offsetof(RtgiSpecularBoxPush, pad0) == 8);
	CHECK(sizeof(RtgiSpecularPrefilterPush) == 24);
	CHECK(offsetof(RtgiSpecularPrefilterPush, level) == 0);
	CHECK(offsetof(RtgiSpecularPrefilterPush, mipLevels) == 4);
	CHECK(offsetof(RtgiSpecularPrefilterPush, faceSize) == 8);
	CHECK(offsetof(RtgiSpecularPrefilterPush, srcFaceSize) == 12);
	CHECK(offsetof(RtgiSpecularPrefilterPush, srcBaseMip) == 16);
	CHECK(offsetof(RtgiSpecularPrefilterPush, sampleCount) == 20);
}

}  // namespace Knodax
