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

TEST_CASE("数量锚点：生成物里恰好 21 个 struct（漏登记一枚 shader / 漏一枚 push 契约都红）") {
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
	// 变异红线 ②：那条名单少一行 → 这里少一 → 红。
	CHECK(countOccurrences(text, "export struct ") == 26);
	// 每个 struct 都得带尺寸 assert（模板按 size>0 才发；一条 size 静默变 0 = 那一枚的布局
	// 从此没有编译期守卫，而总数仍是 10）。
	CHECK(countOccurrences(text, "static_assert(sizeof(") == 26);
}

TEST_CASE("RtgiAtrousPush 布局：32B 零 padding，step 在第 5 格（与 trace/temporal 的第 6 格分家）") {
	// 落点与理由逐字同 `RtgiTemporalPush` 那条（生成物才量得到 shader）。本枚的**独有**风险 =
	// 前三枚 push（trace/temporal/atrous）**共享前四格的名字与偏移**（atrous 没有 frameIndex，
	// 从 halfW 起）——谁把 atrous 的构造体照 temporal 抄（把 frameIndex 放第 0 格），前五格里
	// 只有第 5 格分家（trace=tMax / temporal=historyValid / atrous=step），互不抄的钉法与
	// 上面那条同构：**各按自己的字段名 offsetof**。
	CHECK(sizeof(RtgiAtrousPush) == 32);
	CHECK(offsetof(RtgiAtrousPush, halfW) == 0);
	CHECK(offsetof(RtgiAtrousPush, halfH) == 4);
	CHECK(offsetof(RtgiAtrousPush, fullW) == 8);
	CHECK(offsetof(RtgiAtrousPush, fullH) == 12);
	// 🔴 step @16：三条 à-trous pass 的全部差别就这一个数（1/2/4）。它与 temporal 的
	// historyValid 同偏移不同名——照抄构造体不会崩，只会让三轮全跑 step=0（钳边后 = 每轮
	// 只采中心 = 恒等滤波，画面"能动"但去噪静默不存在）。本 assert 按名字量 ⟹ 抄了编不过。
	CHECK(offsetof(RtgiAtrousPush, step) == 16);
	CHECK(offsetof(RtgiAtrousPush, pad0) == 20);
	CHECK(offsetof(RtgiAtrousPush, pad1) == 24);
	CHECK(offsetof(RtgiAtrousPush, pad2) == 28);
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
