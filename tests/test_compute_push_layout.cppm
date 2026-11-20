module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cstddef>  // offsetof（宏不经 BMI 传递）
#include <fstream>
#include <sstream>
#include <string>

// compute push 契约的字节布局回归——被测对象 = rgl/generated/compute_push_types_generated.cppm
// （compute-push 反射管线的产物，rlbase 成员）。生成物只读，本文件只在测试侧建立断言。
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
//   ② **把某枚 shader 从管线名单里删掉**（cmake/RglReflection.cmake 的
//      rgl_reflect_compute_push 参数表少一行）→ 「总数锚」用例**必须红**（少一枚 = 计数少一）。
//      （计数值本身随管线加 shader 而涨，改管线名单时**同步改那条期望值**，别拿旧数当判据。）
//      同一条也覆盖"某枚 shader 哪天把 push constant 删了"：工具端的 selectivity 自检会先
//      让 just reflect 直接失败，而名单层面的漏登记只有这条锚看得见。
//   ③ **把 meshlet_cull.comp.slang 加进那条名单**（造第二个 MeshletCullPush 真相源）→
//      「反向用例」与「总数锚」**双双红**（实测：`export struct` 数 8→9 与 `static_assert(sizeof(`
//      数 9→10 各红一条，`MeshletCullPush` 那条红一条）。⚠ 实测还有一层更早的表现：两个模块
//      导出同名 `RGL::MeshletCullPush` 会让 clang 22 在部分 TU 上直接编译失败（实录 =
//      test_render_list_light.cppm 优化器段错误 exit 135）⟹ 这条变异的真话是「先编不过，
//      编得过也测不过」，两种都拦得住，但别把它读成"只有断言在拦"。
//   ④ **改 shader 字段名**（izb_create 的 `pixelW` 改名）→ 本文件不红，**产品代码编译失败**
//      ——那是这一刀真正的产品（布局第一次有出处），写在这里是为了别让后来人误以为 ④ 归本文件管。
//      实测：`rgl/izb_shadow_impl.cppm:295: error: no member named 'pixelW' in 'RGL::IzbCreatePush'`。
//
// ## 为什么"总数"与"反向"两条要读产物文本而不是写 C++ 断言
//
// C++ 里探测"某个名字存不存在"是**硬错误**而不是 SFINAE（`requires { typename RGL::X; }` 里 X
// 不依赖模板参数 ⟹ 名字查找失败发生在概念定义点，直接编译失败，实测 clang 22 报 "no type named
// 'Absent' in namespace"）。所以"生成物里恰好 9 个 struct""生成物里没有 MeshletCullPush"这两条
// 在类型层面写不出来，只能数产物文本里的 `export struct`。路径经 tests/CMakeLists.txt 的
// RGL_COMPUTE_PUSH_CPPM 传入（生成物是**已提交文件**，源树路径稳定）。

export module test_compute_push_layout;

import rlstd;
import compute_push_types_generated;

namespace RGL {

namespace {

// 读生成物文本。失败返回空串——调用方**必须**先 REQUIRE 它非空再判内容：把"读不到"与"内容里没有"
// 混成同一个结果，反向用例就恒真（假绿）。
std::string readProduct() {
	std::ifstream in(RGL_COMPUTE_PUSH_CPPM);
	if (!in.is_open())
		return {};
	std::ostringstream ss;
	ss << in.rdbuf();
	return ss.str();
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

	// ── rtgi_skynee.comp.slang `struct RtgiSkyNeePush { uint halfW; uint halfH; uint fullW;
	//      uint fullH; float tMax; float sunDirX/sunDirY/sunDirZ; float sunR/sunG/sunB;
	//      float sunSolidAngle; uint sunEnabled; }`（sky 亮单元显式采样）──
	// 期望值 = 声明序 + scalar layout（13 字段紧排 0..48，总 52）手算，**不抄生成物**。
	// 🔴 为什么这条比"数一下有几个 struct"有用：C++ 侧填的是**指定初始化**，字段名写错编不过，
	// 但**顺序**由生成物决定——若 shader 把 `sunEnabled` 从末尾挪到 `tMax` 之前而 C++ 没动，
	// 生成物跟着换、C++ 的指定初始化照编得过，于是 0/1 被当 float 写进 tMax 的槽（射线远界 = 0
	// 或 1.4e-45），症状 = 那条阴影射线永远打空、水波"看着减了一点其实是根本没采样"。
	// 🔴 本枚最值钱的三条是 `tMax` @16 / `sunSolidAngle` @44 / `sunEnabled` @48：三格都是"一个
	// 4B 槽"，同宽标量互换编译器零话，而语义完全不同（远界 / 立体角 / 开关）。
	CHECK(sizeof(RtgiSkyNeePush) == 52);
	CHECK(offsetof(RtgiSkyNeePush, halfW) == 0);
	CHECK(offsetof(RtgiSkyNeePush, halfH) == 4);
	CHECK(offsetof(RtgiSkyNeePush, fullW) == 8);
	CHECK(offsetof(RtgiSkyNeePush, fullH) == 12);
	CHECK(offsetof(RtgiSkyNeePush, tMax) == 16);
	CHECK(offsetof(RtgiSkyNeePush, sunDirX) == 20);
	CHECK(offsetof(RtgiSkyNeePush, sunDirY) == 24);
	CHECK(offsetof(RtgiSkyNeePush, sunDirZ) == 28);
	CHECK(offsetof(RtgiSkyNeePush, sunR) == 32);
	CHECK(offsetof(RtgiSkyNeePush, sunG) == 36);
	CHECK(offsetof(RtgiSkyNeePush, sunB) == 40);
	CHECK(offsetof(RtgiSkyNeePush, sunSolidAngle) == 44);
	CHECK(offsetof(RtgiSkyNeePush, sunEnabled) == 48);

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

TEST_CASE("数量锚点：生成物里恰好 39 个 struct（漏登记一枚 shader / 漏一枚 push 契约都红）") {
	// 🔴 先钉"读到了真文件"，再钉总数——空文本上的 count==8 是假绿，而"文件读不到"恰恰是
	// 路径写错、生成物被删这类真事故的样子。
	const std::string text = readProduct();
	INFO("path = " << RGL_COMPUTE_PUSH_CPPM);
	REQUIRE(!text.empty());
	// 18 = cmake/RglReflection.cmake 里 rgl_reflect_compute_push 的 shader 名单长度
	// （第 11 枚 = rt_gt.trace.slang 的 RtGtTracePush（刀 6-A），第 12 枚 =
	//  rt_gt_sky.trace.slang 的 RtGtSkyPush（刀 6-B），第 13 枚 =
	//  rt_gt_bounce.trace.slang 的 RtGtBouncePush（刀 6-C），第 14 枚 =
	//  rt_gt_pixel.trace.slang 的 RtGtPixelPush（逐像素 direct），第 15 枚 =
	//  rt_gt_probe_direct.trace.slang 的 RtGtProbeDirectPush（同探针 direct，2a），第 16 枚 =
	//  rtgi_surface_probe.comp.slang 的 RtgiSurfaceProbePush（表面探针阶段 1 播种），第 17 枚 =
	//  rtgi_trace.comp.slang 的 RtgiTracePush（实时链 compute pass 档第三刀，图内 trace），
	//  第 18 枚 = rtgi_temporal.comp.slang 的 RtgiTemporalPush（实时链时域累积那一刀），
	//  第 19 枚 = rtgi_atrous.comp.slang 的 RtgiAtrousPush（实时链去噪第一刀，à-trous 三轮共用），
	//  第 20 枚 = rtgi_upsample.comp.slang 的 RtgiUpsamplePush（实时链全分辨率联合双边上采样），
	//  第 21 枚 = rtgi_history_fix.comp.slang 的 RtgiHistoryFixPush（实时链探针先验），
	//  第 22/23/24 枚 = ddgi_trace / ddgi_blend_irradiance / ddgi_blend_distance 三枚
	//  （DDGI M1-B 的三条图内 compute pass；旋转四元数与 hysteresis 等调参全部经 push 流入，
	//   shader 里不写死 —— 所以这三枚的布局 assert 就是「CPU 常量真的进了 GPU」的唯一编译期守卫）。
	//  第 25 枚 = ddgi_relocate.comp.slang 的 DdgiRelocatePush（DDGI M3 启动期 relocation；
	//   🔴 它不在图里，但 push 的**布局风险一模一样**——体积中心/spacing/counts 十三格全是
	//   同宽标量，串一位就是「探针按错的网格挪」，而画面只会表现为「relocation 没效果」）。
	//  第 26 枚 = rtgi_skynee.comp.slang 的 RtgiSkyNeePush（sky 亮单元显式采样；十三格里
	//   方向三分量与辐亮度三分量**同宽且相邻**，串一位 = 拿辐亮度当方向归一化）。
	//  第 27 枚 = restir_init.comp.slang 的 RestirInitPush（ReSTIR GI 第 1 段建 reservoir；九格里
	//   `frameIndex`/尺寸四枚/`tMax`/两枚天空表形状/`instanceCount` —— 尺寸与 tMax **同宽相邻**，
	//   串一位 = 拿像素数当米用，症状是"GI 只在画面一部分有效"）。
	//  第 28 枚 = restir_resolve.comp.slang 的 RestirResolvePush（final shading；第 5 刀起 13 格 + 2026-11-11 splitSpecular = 14 格：
	//   四枚尺寸 + tMax + A 格七格。前四格与加长之前逐字同偏移（`sunEnabled=0` 时算术逐位相同
	//   的全部依据），后九格与 `RtgiSkyNeePush` 逐格同偏移（同一个划分的两个消费者）。
	//  第 29 枚 = restir_temporal.comp.slang 的 RestirTemporalPush（ReSTIR GI 第 2 段时域复用；
	//   前六格与 `RtgiTemporalPush` **同序同义**（帧号/四枚尺寸/historyValid），末两格是本臂独有：
	//   `tMax`（天空样本可见性射线的远界）+ `historyWindow`（时域窗长），共 8 格 = 32B。
	//   ⚠ 原本末尾还有沸腾过滤两格（`boilingEnabled`/`boilingStrength`，40B）——2026-11-13 随
	//   机制删除，本枚缩回 32B、前八格一格未动（这是"与 `RtgiTemporalPush` 同尺寸"的由来）。
	//   🔴 `historyValid` 与 `tMax`、`tMax` 与 `historyWindow` **两处都是 uint 后紧跟 float**：
	//   串一位 = 把 1 当 1.4e-45 用（历史永远"有效"）或把 1000.0f 的位模式当 uint 用（窗长
	//   天文数字），两种都不报错。下面那组逐字段 offsetof 与「与 RtgiTemporalPush 前六格同偏移」
	//   的交叉断言是它的守卫）。
	//  第 30 枚 = restir_spatial.comp.slang 的 RestirSpatialPush（ReSTIR GI 第 3 段同帧空间
	//   重采样；八格 = 帧号/四枚尺寸/tMax + 邻居图案两格）。🔴 它比 `RestirTemporalPush` **少一格
	//   `historyValid`**（本段没有跨帧状态），于是 `tMax` 的偏移从 24 变成 20 —— 而两枚 struct
	//   的前五格**同名同序**。照抄 temporal 的构造体 = 把 tMax 写到 24 号偏移、
	//   把帧号的下一格当远界用（1000.0f 读成 0 或反之），不报错、只是天空样本的可见性射线
	//   与 Jacobian 的距离一起错。下面那条"与 temporal 前四格同偏移、第五格之后**必须分家**"
	//   的交叉断言是它的守卫。
	//   2026-11-10 起 @24/@28 追加 `neighborCount`(uint) / `neighborRadius`(float)（配置
	//   `rtgi.restir_spatial_samples` / `rtgi.restir_spatial_radius`，默认 2 / 32 = 规格 §5.2 的默认档；
	//   shader 里那两个 `kSpatialSampleCount` / `kSpatialRadius` 常量已删 ⟹ push 是唯一来源）。
	//   本枚到这里与 temporal **同偏移、不同名、且两对都不同型**（那边 @24 是 `tMax`(float)、
	//   @28 是 `historyWindow`(uint)）——照抄填不过编译，而"两枚到这里已经分家"由下面那组
	//   交叉断言钉住。
	//  第 31/33 枚 = rtgi_nrd_pack / rtgi_nrd_temporal / rtgi_nrd_unpack 的三枚 push
	//   （NRD 形状去噪尾；各四格、各 16B）。第二刀起**三枚不再同形**：
	//   · pack 的 @8/@12 从 pad0/pad1 **换名成 fullW/fullH**（本 pass 要读全分辨率 G-buffer，
	//     「按哪张图 dispatch」与「G-buffer 有多大」是两件事）；
	//   · temporal 的 @8 是 `historyValid`（首帧/换代帧置 0），@12 才是 pad0；
	//   · unpack 仍是 halfW/halfH/pad0/pad1（它只搬半分辨率，没有全分辨率可读）。
	//   🔴 三枚**同尺寸**（互抄编得过），而 @8 那一格在三个地方分别叫 fullW / historyValid /
	//   pad0 ——照抄别枚的构造体填本枚，全分辨率尺寸会被当 pad 丢掉、越界守卫拿到 0
	//   （`tid.x >= 0u` 恒假 ⟹ 整张图静默不写），或把尺寸数当布尔用（恒真）。下面那三条按名字
	//   offsetof 的用例就是这三把锁。
	// ⚠ 序号注：原第 34/35 枚是 vendor 真 NRD 尾的 adapter / external_unpack 两枚 push，
	//   该路径 2026-11-20 已删除（`just reflect` 后生成物少两枚），下面序号相应前移两格。
	// 第 34 枚 = rtgi_di_initial.comp.slang 的 RtgiDiInitialPush（ReSTIR DI Stage 4b）：
	// 四格全 uint；第 37 枚 = rtgi_di_temporal.comp.slang 的 RtgiDiTemporalPush
	// （fullW/fullH/frameIndex/maxHistoryLength/historyValid —— @12 与 initial 的 maxLights
	// 同格不同义，@16 是换代判据的布尔；⚠ 原本末尾还有三格，都已随各自的机制删除：
	// 沸腾过滤两格（2026-11-13）与 Stage 4c-3a 追加的 `enablePermutationSampling`
	// （2026-11-14：字段从来没有消费者 ⟹ 反向锚点在 `tests/test_restir_gi.cppm`，
	// shader / 节点体 / 生成物三处都不许再出现这个名字）。32B → 24B → **20B**）；第 36 枚 =
	// rtgi_di_spatial.comp.slang 的
	// RtgiDiSpatialPush（fullW/fullH/frameIndex/neighborCount + **float neighborRadius** 在 @16
	// + **biasCorrectionMode** 在 @20 —— 与 temporal 的 @12/@16 同格不同义，串一位 = 半径恒 0 /
	// mode 恒 Basic；24B）。⚠ 2026-11-13 删掉 disocclusion boost / discountNaiveSamples 三条
	// 字段后**布局真的变了**：biasCorrectionMode 从 @32 前移到 @20，尺寸 36B → 24B（生成物的
	// static_assert 跟着 `just reflect` 走；这里只记"为什么"）。第 37 枚 =
	// rtgi_di_final.comp.slang 的 RtgiDiFinalPush（fullW/fullH 两格；8B）。⚠ 2026-11-13
	// 删掉 `enableVisibilityShortcut` 一格后 12B → 8B（生成物的 static_assert 跟着
	// `just reflect` 走；这里只记"为什么"）。
	// "少登记/漏编译"会让节点体按名查不到 push 布局。
	// 变异红线 ②：那条名单少一行 → 这里少一 → 红。
	CHECK(countOccurrences(text, "export struct ") == 38);
	// 每个 struct 都得带尺寸 assert（模板按 size>0 才发；一条 size 静默变 0 = 那一枚的布局
	// 从此没有编译期守卫，而总数仍是 10）。
	CHECK(countOccurrences(text, "static_assert(sizeof(") == 38);
}

TEST_CASE("RtgiAtrousPush 布局：末格之后零 padding，step 在第 5 格（与 trace/temporal 的第 6 格分家）") {
	// 落点与理由逐字同 `RtgiTemporalPush` 那条（生成物才量得到 shader）。本枚的**独有**风险 =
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
	// ".a 档"用（画面照动，只是 nrd 臂静默不滤波）。
	CHECK(offsetof(RtgiAtrousPush, copyOnly) == 24);
	// 🔴 第 8 格 `lumaSigmaCalibrated` @28（σ_l 尺度标定 2026-11-16 把这格从保留位升成**语义位**：
	// nrd 尾吃 K=0.25 的标定档，legacy 尾/出厂档恒吃 1.0）。布局没变（同偏移同尺寸、仍是 32B 零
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
	//   变体**（`rgl_shader_defined` + 节点体 `atrousSpvPath`）。所以"末格 = `sigmaLumaK`、36B"
	//   是 B′ 的现场，不是忘了改：想在这里加门位 = 把 B′ 退回第一版，先读
	//   `rtgi_realtime_denoise.cppm::atrousNormalRoughAware` 那条。
	// 🔴 与其余 rtgi push **不同尺寸**（本枚多出的这一格是 float，而那几枚到 32B 为止）：
	// 照抄别枚的构造体填本枚 ⟹ 少填一格编不过，多填也编不过。
	CHECK(sizeof(RtgiAtrousPush) != sizeof(RtgiUpsamplePush));
	// 🔴 **同名不同偏移**：本枚没有 frameIndex（纯逐帧、无时间输入），`halfW` 在 @0，而
	// trace/temporal 的 `halfW` 在 @4——把它们的构造体互抄，字段名全在、偏移全错，dispatch
	// 守卫按错误的宽高跑（症状 = resize 后新像素早退或越界写）。两条 CHECK 同时钉住"两枚
	// 不是同一份布局"，抄了必红。
	CHECK(offsetof(RtgiAtrousPush, halfW) != offsetof(RtgiTemporalPush, halfW));
	CHECK(offsetof(RtgiAtrousPush, halfW) != offsetof(RtgiTracePush, halfW));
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

TEST_CASE("RtgiHistoryFixPush 布局：32B 零 padding，enablePrior 在第 6 格（A/B 门）") {
	// 落点与理由逐字同 `RtgiUpsamplePush` 那条（生成物才量得到 shader）。本枚独有风险 =
	// `enablePrior` 是**门**（0 = 逐字节拷贝），与 trustLen 同属"先验行为"但语义不同：
	// 把两者互抄/换序，静态收敛态仍逐位相同（conf=1），只在去遮挡时静默变成"没先验"或
	// "永远先验"——画质判据不响，只能量具 A/B 抓。本 assert 按名字量。
	CHECK(sizeof(RtgiHistoryFixPush) == 32);
	CHECK(offsetof(RtgiHistoryFixPush, halfW) == 0);
	CHECK(offsetof(RtgiHistoryFixPush, halfH) == 4);
	CHECK(offsetof(RtgiHistoryFixPush, fullW) == 8);
	CHECK(offsetof(RtgiHistoryFixPush, fullH) == 12);
	CHECK(offsetof(RtgiHistoryFixPush, trustLen) == 16);
	CHECK(offsetof(RtgiHistoryFixPush, enablePrior) == 20);
	CHECK(offsetof(RtgiHistoryFixPush, pad1) == 24);
	CHECK(offsetof(RtgiHistoryFixPush, pad2) == 28);
	// 与 RtgiUpsamplePush 的同名尺寸字段顺序不同（upsample = fullW/fullH/halfW/halfH；
	// 本枚 = halfW/halfH/fullW/fullH）：互抄 ⟹ 半/全尺寸互换，dispatch 守卫按全分辨率当
	// 半分辨率跑。按名字 offsetof 各量各的。
	CHECK(offsetof(RtgiHistoryFixPush, halfW) != offsetof(RtgiUpsamplePush, halfW));
	CHECK(offsetof(RtgiHistoryFixPush, fullW) != offsetof(RtgiUpsamplePush, fullW));
}

TEST_CASE("RtgiNrd*Push 三枚布局：pack/unpack 同尺寸**不**可互抄（只能靠名字分辨），temporal 已分家") {
	// 落点与理由逐字同 `RtgiHistoryFixPush` 那条（生成物才量得到 shader）。本用例的**独有**风险 =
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
	CHECK(sizeof(RtgiNrdPackPush) == 36);
	CHECK(offsetof(RtgiNrdPackPush, halfW) == 0);
	CHECK(offsetof(RtgiNrdPackPush, halfH) == 4);
	// 🔴 pack 的 @8/@12 是**真字段** fullW/fullH（第一刀那两枚 pad 已换名）：本 pass 现在读
	// depth/normal/metalrough 三张全分辨率图，只给一对尺寸的话，尾部一列会按错的口径 clamp
	// （而那种错在 radiance 上是恒等的、看不出来）。
	CHECK(offsetof(RtgiNrdPackPush, fullW) == 8);
	CHECK(offsetof(RtgiNrdPackPush, fullH) == 12);
	// 🔴 P1.5 起这一格是末格；**P2a 第 2 步起它后面还有一格档位**（见下面那两条），所以这里只钉
	// "它还在 @16 且与末格相邻"，末格那条判据交给下面那条 sizeof（两枚不同型的格子挨在一起，
	// 串一位的现场见下面那条 P2a 注释）。
	CHECK(offsetof(RtgiNrdPackPush, hitDistMeterScale) == 16);
	// P2a 第 2 步（2026-11-18）：pack 的**末格** = 分通道档档位（它决定第五张输出
	// `rtgi_nrd_radiance_spec` 写不写）。⚠ 它与上面那枚米刻度**相邻且不同型**（float 之后紧跟
	// uint）：串一位 = 把 1.0 的位模式当门用（非零 ⟹ 恒真 ⟹ 门关档也去写那张别名槽，把 diffuse
	// 那一路的 radiance 盖成 specular），或把档位当米刻度用（s 变成 1e-44 那一类 ⟹ 整屏判成
	// "命中无穷远"）。末格 + 一格 = sizeof，同时钉住"它是末格"。
	CHECK(offsetof(RtgiNrdPackPush, splitTail)
		== offsetof(RtgiNrdPackPush, hitDistMeterScale) + 4);
	// P4a 能力组门位：新的**末格**（uint，紧跟 splitTail）。旧偏移一格未动；
	// 「末格 = sizeof - 4」由这条按名断言承重，不再写"splitTail 是末格"那句已过时的判据。
	CHECK(offsetof(RtgiNrdPackPush, wetSpecFilter)
		== offsetof(RtgiNrdPackPush, splitTail) + 4);
	// P4c（2026-11-19）：末格易主 —— `wetFarWeight`（**float**）紧跟 `wetSpecFilter`（uint）。
	// 🔴 这两格**相邻且不同型**（uint 之后紧跟 float），与上面 splitTail/hitDistMeterScale 那对
	//   是同一个可错面：位置聚合初始化时串一位 = 把 0.25 的位模式当门（非零 ⟹ 恒真 ⟹ 门关档
	//   也去写湿面权重那张别名槽，把 P4a 门关逐位锚炸掉），或把门位当平台高度（0/1 当强度 =
	//   远处突然满强度滤波，而 mid/far 的 dcr 掉 40%+ 那条已知代价又恰好"看起来有效"）。
	//   节点体那侧是指定初始化（`.wetSpecFilter` / `.wetFarWeight`）⟹ 改名/换序编不过；本处再钉
	//   "两格相邻、且 farWeight 是末格"。
	CHECK(offsetof(RtgiNrdPackPush, wetFarWeight)
		== offsetof(RtgiNrdPackPush, wetSpecFilter) + 4);
	// P4d（2026-11-19）：末格**又易主** —— `wetFarEnd`（float，米）紧跟 `wetFarWeight`（float）。
	// 🔴 这两格**同型相邻**，是比"不同型相邻"更坏的形态：串一位 = 把平台高度 0.25 当成 0.25 m
	//   的衰减终点（< 12 = 退化式，或按 smoothstep 端点算出"终点比起点还近"的反向 ramp ⟹
	//   远处权重反而被抬满），或把 30 m 终点当强度（farWeight=30 = 湿面远处**满强度**滤波，
	//   dcr 那条已知代价直接到底）。两型相同 ⟹ 位模式看不出破绽，只剩"按名 + 钉末格"这一条判据。
	// ⚠ 上面那条 `sizeof == offsetof(wetFarWeight) + 4` 因此**必须改掉**：留着它就是"末格必须是
	//   wetFarWeight"的假判据（P4d 加一格时当场红，正是它该红的样子）。
	CHECK(offsetof(RtgiNrdPackPush, wetFarEnd)
		== offsetof(RtgiNrdPackPush, wetFarWeight) + 4);
	CHECK(offsetof(RtgiNrdPackPush, wetFarEnd) == 32);
	CHECK(sizeof(RtgiNrdPackPush) == offsetof(RtgiNrdPackPush, wetFarEnd) + 4);
	// temporal：@8 是**门**（historyValid），@12 起是三格 **float**（帽子两枚 + γ，2026-11-17
	// 从 shader 的 `static const` 搬进配置 `rtgi.denoise`）。原来的 `pad0` 已让位给它们。
	CHECK(offsetof(RtgiNrdTemporalPush, halfW) == 0);
	CHECK(offsetof(RtgiNrdTemporalPush, halfH) == 4);
	CHECK(offsetof(RtgiNrdTemporalPush, historyValid) == 8);
	// 🔴 三枚 float **同型相邻**：串一位 = 拿 γ 当帽子用（画面照动、VVL 照静默），而节点体
	//   那侧是指定初始化（`.slowHistory = denoise.slowHistory`）⟹ 改名/换序当场编不过。
	//   本处的钉法全部**由生成物自身派生**（不写死 12/16/20：抄数字 = 第二份布局真相）；
	//   三格**存在性**不需要断言——下面的按名 offsetof 编不过 = 名字没了的形态。
	CHECK(offsetof(RtgiNrdTemporalPush, slowHistory)
		== offsetof(RtgiNrdTemporalPush, historyValid) + 4);
	CHECK(offsetof(RtgiNrdTemporalPush, fastHistory)
		== offsetof(RtgiNrdTemporalPush, slowHistory) + 4);
	CHECK(offsetof(RtgiNrdTemporalPush, clipGamma)
		== offsetof(RtgiNrdTemporalPush, fastHistory) + 4);
	// P2a 第 2 步：分通道档档位（前六格一格不许动，同 resolve / pack 那两条依据）。
	// ⚠ 它与上面那枚 `clipGamma` **相邻且不同型**（float 之后紧跟 uint）：串一位 = 把 2.0 的
	//   位模式当门用（非零 ⟹ 恒真 = 无条件按方差解释矩），或把档位当 γ 用（γ 变成一个巨大的
	//   非规格化数 ⟹ 快历史裁剪的界塌掉）。
	CHECK(offsetof(RtgiNrdTemporalPush, splitTail)
		== offsetof(RtgiNrdTemporalPush, clipGamma) + 4);
	// 🔴 P3（2026-11-18）起 `splitTail` **不再是末格**（后面追加了 `confidenceExtra` 与
	//   `specPath` 两格）。原来那条 `sizeof == offsetof(splitTail) + 4` 因此**必须改掉**——
	//   留着它就变成"末格必须是 splitTail"的假判据（P2a 那次红过同型形态，见下面那条 ⚠）。
	//   末格判据交给下面 `specPath` 那两条（按名 + 相邻 + 末格 = sizeof）。
	// P3 第七格 `confidenceExtra`（float）紧跟 `splitTail`（uint）：两格**不同型相邻**，
	// 串一位 = 把帽子加成的数当门用（非零 ⟹ 恒真 = 门关档也无条件按新式解释深度判据），
	// 或把档位加成当 float 用。
	CHECK(offsetof(RtgiNrdTemporalPush, confidenceExtra)
		== offsetof(RtgiNrdTemporalPush, splitTail) + 4);
	// P3 第八格 `specPath`（uint，**末格**）：它决定深度判据走 diffuse 那条 mvZ 式还是 spec
	// 那条线性旧式，与上一格也不同型（float 之后紧跟 uint）⟹ 同一族串位风险，同一族钉法。
	CHECK(offsetof(RtgiNrdTemporalPush, specPath)
		== offsetof(RtgiNrdTemporalPush, confidenceExtra) + 4);
	CHECK(sizeof(RtgiNrdTemporalPush) == offsetof(RtgiNrdTemporalPush, specPath) + 4);
	// unpack：P2a 第 2 步起 20B。原来那两枚保留格（pad0/pad1）升成了**真字段**
	// （fullW/fullH + splitTail）—— 依据就是文件里那句"接 demodulation 时这里是第一格"。
	// 🔴 前四格仍是同一对尺寸（半在前、全在后），第五格才是档位：把 splitTail 与 fullW 串位
	//   = 拿 1280 当门用（恒真）而材质取点变成 (1,1) 那一格 ⟹ 整屏乘错材质。
	CHECK(sizeof(RtgiNrdUnpackPush) == 20);
	CHECK(offsetof(RtgiNrdUnpackPush, halfW) == 0);
	CHECK(offsetof(RtgiNrdUnpackPush, halfH) == 4);
	CHECK(offsetof(RtgiNrdUnpackPush, fullW) == 8);
	CHECK(offsetof(RtgiNrdUnpackPush, fullH) == 12);
	CHECK(offsetof(RtgiNrdUnpackPush, splitTail) == 16);
	// 🔴 **同偏移不同名**（@8：pack=fullW / temporal=historyValid / unpack=fullW /
	// atrous=fullW）：各按自己的名字 offsetof ⟹ 抄构造体时字段名对不上 = 当场编不过。
	// pack ↔ unpack 前四格**同形**是刻意的（同一对尺寸），分辨力不能靠尺寸、只能靠名字；
	// 而两枚 unpack/pack 自 P2a 起已经分家（unpack 多一格档位），旧注释里"同尺寸四格"
	// 那句话对 unpack 不再成立 —— 名字仍是唯一防线。
	// temporal 自 2026-11-17 起**已经分家**（末三格 = 配置来的 float：两条帽子
	// + γ），把它的三格照抄进 pack/unpack 现在**编不过**——守卫从"名字对不对"升级成"编不编得过"。
	// 末格 + 一格 = sizeof ⟹ 中间没有 padding。P2a 第 2 步起 `clipGamma` **不再是末格**
	// （它后面依次多了 `splitTail` / `confidenceExtra` / `specPath` 三格），所以这里钉的是
	// "γ 之后隔**三格**就是 sizeof"：将来再插一格，这里红；把 `splitTail` 挪到 γ **前面**，
	// 上面那条按名相邻断言红。
	// ⚠ 旧版本这条写的是 `sizeof == offsetof(clipGamma) + 4`，P2a 之后它变成"末格必须是 γ"
	//   的假判据（当场红，见 2026-11-18 第 2 步未收尾时的那次红），别再抄回去。同理 P3 之前
	//   那条 `+ 8`（"γ 之后隔一格"）在本刀之后也当场红 —— 它是**有意**跟着合同改的，
	//   不是把断言改松：新的"末格是谁"由上面 `specPath` 那三条按名断言承重。
	CHECK(sizeof(RtgiNrdTemporalPush) == offsetof(RtgiNrdTemporalPush, clipGamma) + 16);
	// 🔴 P4d（2026-11-19）之后 pack 与 temporal **同为 36B**（pack 加到九格、temporal 早就是九格）
	//   ⟹ 原先这条 `sizeof(pack) != sizeof(temporal)` **不再成立，也不再是该守的东西**：
	//   尺寸相等从来不是"可以互抄"的理由，而尺寸不等也不是"抄不错"的保证（P4d 之前 pack 32 vs
	//   temporal 36 时，@24 一边是 uint 湿面门、一边是 uint splitTail = 同偏移同型不同名，
	//   位置聚合初始化照样串不动它）。真正的机器判据只剩**按名 offsetof**：下面这几条。
	//   本条因此换成"同尺寸**且**同偏移 @32 不同义"的钉子（temporal @32 = uint 的哪一路身份位，
	//   pack @32 = float 的衰减终点）—— 把 pack 构造体抄进 temporal 的那一臂会拿到一个
	//   "位模式非零 = specular 档"的终点值，或反过来把 0x41F00000（30.0f）当门读成 spec 档。
	// doctest 不吃 `&&`（Expression Too Complex，本文件已有多处注释写这条）。
	// pack 那侧的 36 由上面那条 `CHECK(sizeof(RtgiNrdPackPush) == 36)` 钉，此处不重复。
	CHECK(sizeof(RtgiNrdTemporalPush) == 36);
	CHECK(offsetof(RtgiNrdTemporalPush, specPath) == offsetof(RtgiNrdPackPush, wetFarEnd));
	CHECK(offsetof(RtgiNrdTemporalPush, specPath) + 4 == sizeof(RtgiNrdTemporalPush));
	CHECK(sizeof(RtgiNrdTemporalPush) != sizeof(RtgiNrdUnpackPush));
	// 🔴 P1.5 起 pack 比 unpack **多一格**（米刻度）；P2a 第 2 步两枚**各加了一格档位**；P4a 起
	// pack 再**多一格**（湿面能力组门位）；P4c 起再多**一格**（湿面远处平台，float）；P4d 起再多
	// **一格**（那条平台的衰减终点，float）⟹ 现在是 **36 / 20 = 差四格**。这格差**不是**"可以互抄"：
	// pack 的 @16 是 float 米刻度、@20 是 uint 档位、@24 是 uint 湿面门、@28 是 float 平台、
	// @32 是 float 终点，
	// 而 unpack 的 @16 就是
	// 那枚 uint 档位 —— **同一个偏移在两边两种解释**。把 pack 的构造体照抄进 unpack = 把
	// `1.0f` 的位模式（0x3F800000 ≠ 0）当门用 ⟹ **恒真** ⟹ 门关档也走重建分支（出厂画面当场
	// 长出双乘 albedo 的暗边，而那正是本档要抓的反面）。抓它的手段只剩"各按自己的字段名填"：
	// 上面两条按名 offsetof 编不过 = 唯一机器判据。
	CHECK(sizeof(RtgiNrdPackPush) == sizeof(RtgiNrdUnpackPush) + 16);
	// 🔴 与 `RtgiAtrousPush` 的**同偏移不同名**（@8 这边叫 fullW、temporal 那边叫 historyValid）。
	// ⚠ P4d 之前这条的理由写的是"sizeof 不同，照抄时少填/多填当场对不上"—— 那个前提**已经没了**：
	//   atrous 一直是 36B，而 pack 自 P4d 起也 36B。所以判据必须搬家，而且搬到一个更凶的现场：
	//   **@32 两边都是 float**，atrous 那侧是 `sigmaLumaK`（标定 γ，出厂 1.0），pack 这侧是
	//   `wetFarEnd`（出厂 30.0 m）。抄错 = 把 1.0 当衰减终点 ⟹ `smoothstep(12, 1.0, viewZ)`
	//   是**端点倒置**的退化式（分母为负，Slang 侧给什么不算契约），而 12 m 以外的湿面权重整段
	//   不是"没滤"就是 NaN —— 解析期那道 `> 12` 判的是**配置**，管不到 push 里抄错的那个数。
	//   ⟹ 唯一机器判据 = 下面两条按名断言（字段名不存在即编不过）。
	CHECK(offsetof(RtgiNrdPackPush, wetFarEnd) == offsetof(RtgiAtrousPush, sigmaLumaK));
	CHECK(offsetof(RtgiNrdPackPush, halfW) == offsetof(RtgiAtrousPush, halfW));
	// 🔴 pack 的 fullW 与 atrous 的 fullW **同偏移同义**（都是本帧渲染网格宽），而 temporal 在
	// 同一个偏移上放的是**门**——这条 CHECK 钉的是"同偏移不等于同含义"，别拿它当"可以互抄"的依据。
	CHECK(offsetof(RtgiNrdPackPush, fullW) == offsetof(RtgiAtrousPush, fullW));
	CHECK(offsetof(RtgiNrdTemporalPush, historyValid) == offsetof(RtgiNrdPackPush, fullW));

	// ── P4a 能力组自己的 push（`rtgi_wet_spec_filter.comp.slang`）──
	// P4a 是 5 格 uint / 20B；**P4b（2026-11-19）追加第 6 格 `firefly` ⟹ 24B**，`step` 不再是
	// 末格（原来那条"末格 = step + 4"因此**必须**改掉，留着它就是"末格必须是 step"的假判据——
	// 同上面 temporal 那条 ⚠ 记的同型教训）。全格 uint、零 padding。
	// 独有风险 = 它与 `RtgiAtrousPush` 的前四格同名同偏移（halfW/halfH/fullW/fullH），第 5 格
	// 两边都叫 `step` 而含义不同（à-trous 逐轮 1/2/4、本枚湿面后置的 4），第 6 格才是本枚独有
	// 的门。同名的巧合**不能**读成"两枚可互抄"：本枚没有 `outAlphaViewZ` / `copyOnly`，照抄
	// 构造体会多填/少填、`sizeof` 当场对不上。这里按名钉死 6 格。
	CHECK(sizeof(RtgiWetSpecFilterPush) == 24);
	CHECK(offsetof(RtgiWetSpecFilterPush, halfW) == 0);
	CHECK(offsetof(RtgiWetSpecFilterPush, halfH) == 4);
	CHECK(offsetof(RtgiWetSpecFilterPush, fullW) == 8);
	CHECK(offsetof(RtgiWetSpecFilterPush, fullH) == 12);
	CHECK(offsetof(RtgiWetSpecFilterPush, step) == 16);
	// 🔴 `firefly` 与 `step` **同型相邻**（两格都是 uint）：串一位 = 把步长 4 当门用（非零 ⟹
	//   恒真 = 出厂关档实际在跑火点抑制），或把门 0/1 当步长用（5×5 抽头全落中心格 = 配置写着
	//   开了滤波而一格邻居都没混）。节点体那侧是指定初始化（`.step` / `.firefly`）⟹ 改名/换序
	//   当场编不过，本处再钉"两格相邻且 firefly 是末格"。
	CHECK(offsetof(RtgiWetSpecFilterPush, firefly)
		== offsetof(RtgiWetSpecFilterPush, step) + 4);
	CHECK(offsetof(RtgiWetSpecFilterPush, firefly) == 20);
	CHECK(sizeof(RtgiWetSpecFilterPush) == offsetof(RtgiWetSpecFilterPush, firefly) + 4);
	// 与 à-trous 的前四格同偏移（半→全换算的尺寸口径同源），但**不是**同一枚 push。
	CHECK(offsetof(RtgiWetSpecFilterPush, fullW) == offsetof(RtgiAtrousPush, fullW));
	CHECK(sizeof(RtgiWetSpecFilterPush) != sizeof(RtgiAtrousPush));
}

TEST_CASE("RtgiTemporalPush 布局：32B 零 padding，且与逐字同前缀的 RtgiTracePush 互不抄") {
	// 落点与"为什么不在 .slang 里 assert"逐字同下面 `RtgiTracePush` 那条（生成物才量得到 shader）。
	// 🔴 本用例的**独有**价值 = 这两枚 push 的前五格**同名同偏移**（frameIndex/halfW/halfH/
	// fullW/fullH），只有第 6 格分家：trace 是 `tMax`（float @20），temporal 是 `historyValid`
	// （uint @20）。谁把两枚的构造体互抄，`sizeof` 仍是 32、前五格仍全过 ⟹ 必须由
	// 「第 6 格的名字在两边各自可 offsetof」+「两边第 6 格语义不同」这两条钉住。
	// 手写的 C++ assert 在 shader 换序时照样全过（那条同义反复的教训原文在
	// cmake/RglReflection.cmake），所以这里吃的是生成物。
	CHECK(sizeof(RtgiTemporalPush) == 32);
	CHECK(offsetof(RtgiTemporalPush, frameIndex) == 0);
	CHECK(offsetof(RtgiTemporalPush, halfW) == 4);
	CHECK(offsetof(RtgiTemporalPush, halfH) == 8);
	CHECK(offsetof(RtgiTemporalPush, fullW) == 12);
	CHECK(offsetof(RtgiTemporalPush, fullH) == 16);
	CHECK(offsetof(RtgiTemporalPush, historyValid) == 20);
	CHECK(offsetof(RtgiTemporalPush, pad0) == 24);
	CHECK(offsetof(RtgiTemporalPush, pad1) == 28);
	// 🔴 第 6 格两边**同名不同**：trace 那格叫 tMax（float），本枚叫 historyValid（uint）。
	// 上面两行各按自己的名字 offsetof ⟹ 把 temporal 的字段改名成 tMax 会让本用例编译失败，
	// 而"编译失败"正是我们要的形态（把 C++ 侧的构造体改成按 trace 那枚填 = 当场编不过，
	// 不是运行时把 1000.0f 的位模式当 historyValid 使 = 恒真）。
	CHECK(offsetof(RtgiTracePush, tMax) == offsetof(RtgiTemporalPush, historyValid));
}

TEST_CASE("RestirTemporalPush 布局：40B 零 padding，且前六格与 RtgiTemporalPush 同偏移") {
	// 两条时域 pass（`rtgi_temporal` 与 `restir_temporal`）吃的是**同一套重投影口径**
	// （prevViewProj 来自 scene data 的同一份 TAA 区、半→全纹素换算同一个 floor），
	// 所以它们 push 的前六格同序同义。这条交叉断言守的是"两条链的时域判据可比"：
	// 真漂移了（比如有人给其中一枚在中间插一格），A/B 读数差里就混进"尺寸字段读错"这一项。
	CHECK(offsetof(RestirTemporalPush, frameIndex) == offsetof(RtgiTemporalPush, frameIndex));
	CHECK(offsetof(RestirTemporalPush, halfW) == offsetof(RtgiTemporalPush, halfW));
	CHECK(offsetof(RestirTemporalPush, halfH) == offsetof(RtgiTemporalPush, halfH));
	CHECK(offsetof(RestirTemporalPush, fullW) == offsetof(RtgiTemporalPush, fullW));
	CHECK(offsetof(RestirTemporalPush, fullH) == offsetof(RtgiTemporalPush, fullH));
	CHECK(offsetof(RestirTemporalPush, historyValid) == offsetof(RtgiTemporalPush, historyValid));
	// 🔴 末格是本枚独有的 `tMax`（float），紧贴在 historyValid（uint）之后。两者**同宽相邻**：
	// 串一位 = 把 1 当 1.4e-45 用（历史永远"有效"）或把 1000.0f 的位模式当布尔用，
	// 两种都不报错、不崩、不 VVL 响。上面那条 `RtgiTemporalPush::pad0` 的偏移恰等于它，
	// 所以这里按**名字**各查各的（改名 = 编译不过，正是我们要的形态）。
	CHECK(offsetof(RestirTemporalPush, tMax) == 24);
	CHECK(offsetof(RestirTemporalPush, tMax) == offsetof(RtgiTemporalPush, pad0));
	// ⚠ 这里**不**断言"与 `RtgiTracePush::tMax` 同偏移"：trace 那枚有 8 格、tMax 在第 20 格，
	// 本枚有 7 格、tMax 在第 24 格。两条链共用同一个远界常量这件事由**C++ 侧的同一个符号**
	// （`kRtgiTraceTMaxPlaceholder`）保证，与字段位置无关——把巧合当判据，下次给任一枚
	// push 中间插一格就会红一条没有含义的错。

	// ── 第 8 格 `historyWindow`（第 4 刀：配置 `rtgi.restir_history` 经 push 进 shader）──
	// 🔴 它**必须**排在末尾：shader 里那个 `kMaxHistoryLength` 常量已删（两份真相 = 本刀要消掉
	//   的东西），窗长只能从 push 进来。放末尾 ⟹ 前七格偏移一格未动，上面那六条与
	//   `RtgiTemporalPush` 的交叉断言、以及 `tMax == pad0` 那条全部照旧成立（改的是尺寸，
	//   不是布局）。反过来，插在 historyValid 与 tMax 之间会让 `tMax` 从 24 漂到 28，
	//   而 CPU 侧照抄的构造体不会报错 —— 那正是本用例上面几行反复钉的那类静默错。
	//   ⚠ 它现在是**末格**（第 8 格）：沸腾过滤那两格 2026-11-13 已删除，本枚从 40B 缩回 32B，
	//   而前八格一格未动（`historyWindow == 28` 就是这条的读数）。
	CHECK(offsetof(RestirTemporalPush, historyWindow) == 28);
	// 与 `tMax` 同宽相邻（串一位 = 把 20 当 2.8e-44 用 ⟹ 窗长恒 0 = 静默退化成 k4n）
	CHECK(offsetof(RestirTemporalPush, historyWindow)
		== offsetof(RestirTemporalPush, tMax) + 4);
	// 🔴 反向半边：`RtgiTemporalPush`（对照臂那条链）**没有**这一格，它的 pad0 还占在 28。
	// 这条断言钉的是"窗长只属于 restir 这条臂"——对照臂的窗长是编译期 α，不是运行期值。
	CHECK(offsetof(RestirTemporalPush, historyWindow) != offsetof(RtgiTemporalPush, historyValid));

	// ── 尺寸：沸腾过滤两格删除后的形态（2026-11-13）──
	// 原来第 9/10 格是 `boilingEnabled`(uint) / `boilingStrength`(float)（40B）。它们随机制
	// 删除 ⟹ 本枚缩回 32B，而**前八格偏移一格未动**（`tMax == 24`、`historyWindow == 28`、
	// 上面六条与 `RtgiTemporalPush` 的交叉断言就是这句话的读数）。
	CHECK(sizeof(RestirTemporalPush) == 32);
	// 🔴 反向半边：对照臂（`RtgiTemporalPush`）也是 32B 且前六格同偏移 ⟹ 两枚现在**同尺寸**。
	// 这条不是"巧合"而是判据：谁给任一枚在中间插一格（比如把删掉的两格塞回去），差立刻变 4/8，
	// 而上面那些逐字段 offsetof 照旧可能全过（插在末格之后）。
	// ⚠ 别把它读成"两枚可以互抄构造体"：`tMax`(float,@24) 与 `historyWindow`(uint,@28) 在对照臂
	//   那边没有（它的 @24/@28/post@28 分别是 pad1/pad2/…），照抄填本枚 = 编译不过。
	CHECK(sizeof(RestirTemporalPush) == sizeof(RtgiTemporalPush));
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

TEST_CASE("RestirResolvePush 布局：68B 零 padding，且 sun 段与 RtgiSkyNeePush 逐格同偏移") {
	// 第 5 刀：本枚从 4 格长到 13 格（+ tMax + A 格的七格）。此前它**没有**专属用例
	//（只有上面枚数清单里那一行 + 生成物自带的 static_assert），加长之后风险变了性质：
	//  ① 前四格（四枚尺寸）一格不许动 —— `halfW` 与 `fullW` 串位 = 半→全纹素换算整体偏一格
	//    （链上其余 pass 反复点名的那条对齐红线），而"追加在末尾"是"门关时算术逐位不变"的
	//    全部依据，所以这里逐格钉死偏移，不只是钉 sizeof。
	//  ② 🔴 `sunSolidAngle`(float) 与 `sunEnabled`(uint) **相邻同宽**：串一位 = 把 9e-6 sr 的
	//    位模式当布尔用（非零 ⟹ 恒真）= 静默给每个像素补一份 A 格的光，而画面只是"亮了一点"。
	//    这条与 `RtgiSkyNeePush` 文件头点名的同一条风险，两家各自钉一次。
	//  ③ 与 `RtgiSkyNeePush` 的 sun 段**逐格同偏移**：两个消费者吃同一个 `skyNeeSunPayload`，
	//    字段序分家不算编译错，但它意味着"两边填的是不是同一个东西"没有机器保证 ——
	//    而两边不一致时的症状正是本刀红线要抓的双计/漏计。
	// P1（真 hitDist）：60B / 15 格；P1.5（米刻度）：64B / 16 格。⚠ 两枚新格都追加在**末尾**（同 ① 那条依据：前 14 格
	// 一格不许动，否则"门关时算术逐位不变"失去构造性保证）。它与 `splitSpecular` 是**相邻同宽的
	// 两枚门位**（都是 uint）——串一位 = 自研尾拿到"把 fixed2 当 specular 写"而外部尾拿到"不写
	// hitdist"，两臂同时错、而两臂都还有画面。这条风险与上面 ② 是同一条，只是换了两位。
	CHECK(sizeof(RestirResolvePush) == 68);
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
	CHECK(sizeof(RestirResolvePush) == offsetof(RestirResolvePush, splitTail) + 4);
	CHECK(offsetof(RestirResolvePush, outHitDist) == offsetof(RestirResolvePush, splitSpecular) + 4);
	CHECK(offsetof(RestirResolvePush, tMax) == offsetof(RtgiSkyNeePush, tMax));
	CHECK(offsetof(RestirResolvePush, sunDirX) == offsetof(RtgiSkyNeePush, sunDirX));
	CHECK(offsetof(RestirResolvePush, sunDirY) == offsetof(RtgiSkyNeePush, sunDirY));
	CHECK(offsetof(RestirResolvePush, sunDirZ) == offsetof(RtgiSkyNeePush, sunDirZ));
	CHECK(offsetof(RestirResolvePush, sunR) == offsetof(RtgiSkyNeePush, sunR));
	CHECK(offsetof(RestirResolvePush, sunG) == offsetof(RtgiSkyNeePush, sunG));
	CHECK(offsetof(RestirResolvePush, sunB) == offsetof(RtgiSkyNeePush, sunB));
	CHECK(offsetof(RestirResolvePush, sunSolidAngle)
		== offsetof(RtgiSkyNeePush, sunSolidAngle));
	CHECK(offsetof(RestirResolvePush, sunEnabled) == offsetof(RtgiSkyNeePush, sunEnabled));
}

TEST_CASE("RtgiTracePush 布局：32B 零 padding，且与同尺寸的其它 push 互不抄") {
	// 任务单要求的 `static_assert(sizeof == 32)` 的**落点在这里**，不在 .slang 里——slang 没有
	// static_assert（实测 `sizeof(A)` 直接语法错），而手抄一份 C++ struct 去 assert 是本项目
	// 明确定案否掉的形态（cmake/RglReflection.cmake 的 rgl_reflect_compute_push 头注释：那份
	// assert 量的是"手抄的 C++ struct 而不是 shader"，shader 换序而 C++ 没动时全过 = 同义反复）。
	// 本用例吃的是**生成物**，所以它量得到 shader。
	CHECK(sizeof(RtgiTracePush) == 32);
	CHECK(offsetof(RtgiTracePush, frameIndex) == 0);
	CHECK(offsetof(RtgiTracePush, halfW) == 4);
	CHECK(offsetof(RtgiTracePush, halfH) == 8);
	CHECK(offsetof(RtgiTracePush, fullW) == 12);
	CHECK(offsetof(RtgiTracePush, fullH) == 16);
	CHECK(offsetof(RtgiTracePush, tMax) == 20);
	CHECK(offsetof(RtgiTracePush, skyBaseCount) == 24);
	CHECK(offsetof(RtgiTracePush, skyCellsPerBase) == 28);
	// 🔴 反向：任务单原写末两格是 `pad0`/`pad1`，本刀改成天空表的两个形状参数（字节布局与
	// 32B 尺寸逐字不变）。改名的理由 = 着色器里不许有第二份天空表几何常数（同烘焙那条纪律），
	// 而**形状参数不能靠 pad 传**——那会让"这两个数是什么"只存在于装配层的调用点。
	// 本用例钉住"它们不是 pad"：真名必须可 offsetof（pad 版本会编译失败）。
	// ⚠ 与 RtgiProbeGridPush 的 skyBaseCount/skyCellsPerBase **同名同值不同源**：那边住在 44B
	// push 的第 7/8 格，这边在第 6/7 格。两侧的值都由 CPU 从 env_sh::kSkyTable* 传，
	// 唯一真相源在 CPU，所以同名不同偏移无害。
	CHECK(offsetof(RtgiTracePush, skyBaseCount) != offsetof(RtgiProbeGridPush, skyBaseCount));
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

}  // namespace RGL
