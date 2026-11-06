module;
/**
 * test_rtgi_params —— RTGI 探针网格参数区（scene data 尾区 @790016，5×vec4）
 * + fillRtgiParams 填值契约（纯 CPU、无设备）。阶段 3 起本区多第五个 vec4 = surfaceParams
 * （x = 表面探针消费门，yzw = 渲染原点 − RT 原点），(b)/(d) 与新增用例一起钉它。
 *
 * ## 钉什么
 *
 * (a) **布局**：契约 `RtgiParamsBlock` 的四个字段偏移（本文件手抄镜像 0/16/32/48）+
 *     区宽 == sizeof（子范围描述符 range 必须等于契约宽）+ 区基址与前一区（簇区间表）的
 *     256 台阶关系。抓的是「字段序换 / 区宽改 / 区搬家没同步」。
 * (b) **填值**：`grid = (consume, resX, resY, resZ)`、`origin = aabbMin − 渲染原点`（double
 *     域做差后收窄）、`extent = aabbMax − aabbMin`、`aoParams.x = aoMode`（AO 通道编码）、
 *     `aoParams.y = directGt`（🔴 debug-only 门 rtgi.direct_gt）、
 *     `aoParams.z = realtimeConsume`（实时单帧消费门）、`aoParams.w = kRtgiSignalScale`；逐位。
 * (c) **相对坐标**：origin = 0（出厂 + 门关）⟹ origin 逐位 == aabbMin；远工作点
 *     （1e6）下 origin 是**小量**且逐位精确（不许先在 float 里做差）。
 * (d) **门关形态**：consume = false ⟹ grid.x 恰为 +0，其余分量仍写真实 res（shader 按
 *     grid.x 早退，res/origin 不参与物理含义，但保持可读）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *
 *   ① RtgiParamsBlock 字段序/类型改（如 grid ↔ origin 互换）→ 编译期 static_assert 红。
 *   ② 区宽改成 48/56 或 kSceneDataRtgiOffset 漂 → 编译期 static_assert 红。
 *   ③ fillRtgiParams 改成「绝对坐标直接写」（不减 origin）→ (b)/(c) 红。
 *   ④ 减法先在 float 里做（`float(aabbMin) − float(origin)`）→ (c) 的远工作点阳性对照红。
 *   ⑤ consume / aoMode 写反或漏写 → (b)/(d) 红。
 *   ⑤b aoParams 的三枚独立位（x=aoMode / y=directGt / z=realtimeConsume）串位或漏写
 *      → 「aoParams 三枚独立位」用例红（三条臂各只置一枚 ⟹ 任意互换/合并必错其中一条；
 *      两条臂分不出「把 z 也写进 x」这种三合一，所以三条都要在）。
 *   ⑤d aoParams.w 漏写 / 写死 0 → 「aoParams 三枚独立位」的 w 断言红（三臂都要求它 == 常量，
 *      门关臂也不例外）。⚠ **已知覆盖缺口**：把 `fillRtgiParams` 里的 `kRtgiSignalScale` 换成
 *      字面量 0.5f 本测试**不红**（两者今天同值，断言分不出"消费来源"与"抄一份"）——抓到它的
 *      是变异自检（改 `kRtgiSignalScale` = 0.25 ⟹ 本测试当场红，而 shader 侧跟着常量走、画面
 *      仍"看着对"）。留这条缺口是刻意的：在测试里再抄一份 0.5f 当镜像 = 给同一个数开第三个
 *      真相源，比它要防的错更贵。
 *   ⑤c surfaceParams：门位漏写 / yzw 先在 float 里做差 / 门关写了脏值 → 「surfaceParams」
 *      用例红（consume 两臂 + 远工作点 double 域做差的逐位期望）。
 *   ⑦ surfaceParams 字段挪位/删掉（RtgiParamsBlock 第五个 vec4）→ 编译期 static_assert 红
 *      （手抄镜像 64 与 offsetof 对不上）+ 区宽 5×vec4 assert 红。
 *   ⑥ writeSceneStaging 用错基址 → 本测试**不红**（与 test_wet_params 同款已知覆盖缺口：
 *      单测复刻结构、不调用真实 memcpy）；端到端护栏 = `just shot` 门关锚（出厂逐位）
 *      + RTGI 档截图（GI 亮度差）。
 */
#include <doctest/doctest.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <glm/glm.hpp>

export module test_rtgi_params;

import rlstd;
import render_list;      // fillRtgiParams（可测接缝）
import frame_draw_list;  // FrameDrawList / SceneFrameData.rtgi*
import scene_context;    // RtgiGridTuning
import scene_data;       // kSceneDataRtgiOffset / kSceneDataRtgiBytes
import render_graph;     // kRtgiSignalScale（aoParams.w 的**唯一来源**，断言吃它而不是抄 0.5f）
import scene_forward_types_generated;  // RtgiParamsBlock（契约生成物）
import rtgi_bake;  // RtgiGridParams / gridProbePosition（格点定义真相源）

namespace RGL {
namespace {

// scene.slang `RtgiParamsBlock` 的 struct 字段偏移（手抄镜像：改 shader 字段序必须同步改这里）
constexpr uint32_t kSlangGridFieldOffset = 0u;
constexpr uint32_t kSlangOriginFieldOffset = 16u;
constexpr uint32_t kSlangExtentFieldOffset = 32u;
constexpr uint32_t kSlangAoParamsFieldOffset = 48u;
constexpr uint32_t kSlangSurfaceParamsFieldOffset = 64u;

static_assert(kSlangGridFieldOffset == offsetof(RtgiParamsBlock, grid),
	"scene.slang RtgiParamsBlock.grid offset drifted from hand-copied mirror");
static_assert(kSlangOriginFieldOffset == offsetof(RtgiParamsBlock, origin),
	"scene.slang RtgiParamsBlock.origin offset drifted from hand-copied mirror");
static_assert(kSlangExtentFieldOffset == offsetof(RtgiParamsBlock, extent),
	"scene.slang RtgiParamsBlock.extent offset drifted from hand-copied mirror");
static_assert(kSlangAoParamsFieldOffset == offsetof(RtgiParamsBlock, aoParams),
	"scene.slang RtgiParamsBlock.aoParams offset drifted from hand-copied mirror");
static_assert(kSlangSurfaceParamsFieldOffset == offsetof(RtgiParamsBlock, surfaceParams),
	"scene.slang RtgiParamsBlock.surfaceParams offset drifted from hand-copied mirror");
static_assert(sizeof(RtgiParamsBlock) == kSceneDataRtgiBytes,
	"RtgiParamsBlock width drifted from kSceneDataRtgiBytes (sub-range descriptor range)");
static_assert(kSceneDataRtgiBytes == 5u * sizeof(glm::vec4),
	"RTGI region must be exactly 5×vec4（阶段 3 起含 surfaceParams）");
// 尾区相邻不变式：RTGI 区 = 簇区间表尾按 256 取整后的下一格，且它就是 buffer 尾。
static_assert(kSceneDataRtgiOffset % kSceneRegionAlign == 0,
	"RTGI region base must be 256B aligned (VUID-12350/12351)");
static_assert(alignUp(kSceneDataClusterRangeOffset + kSceneDataClusterRangeBytes,
				 kSceneRegionAlign) == kSceneDataRtgiOffset,
	"RTGI region must follow the cluster-range region at the next 256 step");
static_assert(kSceneDataBytes == kSceneDataRtgiOffset + kSceneDataRtgiBytes,
	"scene data buffer tail must be the RTGI region");

/// 非退化 tuning（各分量互不相等、都不是 0/1 的巧合值 ⟹ 串位必改变可观察字节）。
RtgiGridTuning probeTuning(bool consume) {
	RtgiGridTuning t;
	t.aabbMin = glm::dvec3{-3.5, 3.5, -4.5};
	t.aabbMax = glm::dvec3{2.5, 5.5, 1.5};
	t.res = glm::uvec3{8u, 4u, 8u};
	t.consume = consume;
	return t;
}

}  // namespace

TEST_CASE("RTGI 参数区：Contract 布局 / 区宽 / 尾区相邻关系（变异①②）") {
	// 运行期复核（static_assert 已钉；这里保持可读的读数，失败信息带值）
	CHECK(offsetof(RtgiParamsBlock, grid) == 0u);
	CHECK(offsetof(RtgiParamsBlock, origin) == 16u);
	CHECK(offsetof(RtgiParamsBlock, extent) == 32u);
	CHECK(offsetof(RtgiParamsBlock, aoParams) == 48u);
	CHECK(offsetof(RtgiParamsBlock, surfaceParams) == 64u);
	CHECK(sizeof(RtgiParamsBlock) == 80u);
	CHECK(kSceneDataRtgiOffset == 790016u);
	CHECK(kSceneDataBytes == 790096u);
}

TEST_CASE("fillRtgiParams：绝对 AABB − 渲染原点 → 相对 origin（double 域做差）") {
	FrameDrawList list;
	const auto t = probeTuning(true);
	fillRtgiParams(list, t, glm::dvec3{1.25, 0.75, -0.5}, 1.0f, false);
	const auto& sd = list.sceneData;
	CHECK(sd.rtgiGrid.x == 1.0f);
	CHECK(sd.rtgiGrid.y == 8.0f);
	CHECK(sd.rtgiGrid.z == 4.0f);
	CHECK(sd.rtgiGrid.w == 8.0f);
	// min − origin = (−4.75, 2.75, −4.0)
	CHECK(sd.rtgiOrigin.x == -4.75f);
	CHECK(sd.rtgiOrigin.y == 2.75f);
	CHECK(sd.rtgiOrigin.z == -4.0f);
	CHECK(sd.rtgiOrigin.w == 0.0f);
	// max − min = (6, 2, 6)
	CHECK(sd.rtgiExtent.x == 6.0f);
	CHECK(sd.rtgiExtent.y == 2.0f);
	CHECK(sd.rtgiExtent.z == 6.0f);
	CHECK(sd.rtgiExtent.w == 0.0f);
	// x = AO 通道编码（本臂传 1.0f = ssao）；它不参与 origin/extent 的算术，
	// 断它只为钉「本函数确实写了这一位，且写的是入参」。
	CHECK(sd.rtgiAoParams.x == 1.0f);
}

TEST_CASE("fillRtgiParams：origin = 0（出厂 + 门关）⟹ origin 逐位 == aabbMin") {
	FrameDrawList list;
	const auto t = probeTuning(true);
	fillRtgiParams(list, t, glm::dvec3{0.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiOrigin.x == static_cast<float>(t.aabbMin.x));
	CHECK(list.sceneData.rtgiOrigin.y == static_cast<float>(t.aabbMin.y));
	CHECK(list.sceneData.rtgiOrigin.z == static_cast<float>(t.aabbMin.z));
}

TEST_CASE("fillRtgiParams：远工作点（1e6）下 origin 是小量且逐位精确（变异④）") {
	FrameDrawList list;
	auto t = probeTuning(true);
	// 1e6 附近、double 精确可表示的整数量（float 也有 1e6 的 ULP=0.0625，先在 float 里
	// 做差会丢低位数 ⟹ 下面的「恰为大数」对照要能分辨两种实现）。
	t.aabbMin = glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0};
	t.aabbMax = glm::dvec3{1'000'006.0, 1'000'002.0, 1'000'006.0};
	fillRtgiParams(list, t, glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiOrigin.x == 0.0f);
	CHECK(list.sceneData.rtgiOrigin.y == 0.0f);
	CHECK(list.sceneData.rtgiOrigin.z == 0.0f);
	// 阳性对照：不先减 origin 的实现会写出 1e6（float 输不出 0）
	CHECK(list.sceneData.rtgiOrigin.x != 1'000'000.0f);
	CHECK(list.sceneData.rtgiExtent.x == 6.0f);
	CHECK(list.sceneData.rtgiExtent.y == 2.0f);
	CHECK(list.sceneData.rtgiExtent.z == 6.0f);
}

TEST_CASE("fillRtgiParams：consume=false 落 grid.x == +0，res 仍为真实值（门关形态，变异⑤）") {
	FrameDrawList list;
	fillRtgiParams(list, probeTuning(false), glm::dvec3{1.0, 2.0, 3.0}, 1.0f, false);
	CHECK(list.sceneData.rtgiGrid.x == 0.0f);
	CHECK(std::signbit(list.sceneData.rtgiGrid.x) == false);  // 恰为 +0（不是 -0）
	CHECK(list.sceneData.rtgiGrid.y == 8.0f);
	CHECK(list.sceneData.rtgiGrid.z == 4.0f);
	CHECK(list.sceneData.rtgiGrid.w == 8.0f);
	CHECK(list.sceneData.rtgiAoParams.x == 1.0f);
	CHECK(list.sceneData.rtgiAoParams.y == 0.0f);
	CHECK(list.sceneData.rtgiAoParams.z == 0.0f);
	// w **不是** 0：它是常量缩放，与门无关（门关也写，尾区字节因此仍可预测）。
	CHECK(list.sceneData.rtgiAoParams.w == kRtgiSignalScale);
}

TEST_CASE("fillRtgiParams：aoParams 三枚独立位 x/y/z + w 恒为缩放常量（变异⑤b/⑤d）") {
	// 三条臂各只置一枚非零 ⟹ 「都写 x」「x↔y」「y↔z」「把 z 也写进 x」四种串位必错其中一条；
	// 两条臂分不出三合一，所以三条都在。语义：
	//   x = **AO 通道编码**（1 = SSAO / 2 = RTAO，唯一产地 `aoModeSceneValue`；决定 shader 侧
	//       的施加点：1 乘 IBL 漫反射、2 乘 GI 间接漫反射）
	//   y = 🔴 debug-only rtgi.direct_gt（GI 改采 binding 47）
	//   z = 实时消费门（GI 改采 binding 52 的 rtgi_signal 并乘 π）
	//   w = kRtgiSignalScale（半→全 uv 换算，消费者不在 shader 里写死）
	// 🔴 x 用**两值**（1/2）而不是 0/1：臂 b 写 2 而 y 写 1 ⟹ 「x↔y 互换」在这条臂上读出
	// {1,2,0,w} ≠ {2,1,0,w} 当场红；若 x 也只有 0/1，两值互换在「两个都真」之外**分不出来**。
	FrameDrawList a;
	fillRtgiParams(a, probeTuning(true), glm::dvec3{0.0}, /*aoMode=*/1.0f, /*directGt=*/false);
	CHECK(a.sceneData.rtgiAoParams == glm::vec4{1.0f, 0.0f, 0.0f, kRtgiSignalScale});
	FrameDrawList b;
	fillRtgiParams(b, probeTuning(true), glm::dvec3{0.0}, /*aoMode=*/2.0f, /*directGt=*/true);
	CHECK(b.sceneData.rtgiAoParams == glm::vec4{2.0f, 1.0f, 0.0f, kRtgiSignalScale});
	// 实时臂：只有 z = 1（x/y 必须仍是 0 —— 门开消费**不**顺带选 AO 通道或打开 direct-GT）。
	FrameDrawList c;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = true;
		fillRtgiParams(c, t, glm::dvec3{0.0}, 0.0f, false);
	}
	CHECK(c.sceneData.rtgiAoParams == glm::vec4{0.0f, 0.0f, 1.0f, kRtgiSignalScale});
	// 反向对照：realtimeConsume = false 时 z 恰为 +0（不是 -0 / 不是脏值）——门关逐位不变的
	// 机器形态就是这一枚位。
	FrameDrawList off;
	{
		auto t = probeTuning(true);
		t.realtimeConsume = false;
		fillRtgiParams(off, t, glm::dvec3{0.0}, 1.0f, false);
	}
	CHECK(off.sceneData.rtgiAoParams.z == 0.0f);
	CHECK(std::signbit(off.sceneData.rtgiAoParams.z) == false);
	// 缩放常量本身（改了它 = 半分辨率口径变了，消费者与装饰器同时跟着走；这里钉住当前值）
	CHECK(kRtgiSignalScale == 0.5f);
}

TEST_CASE("fillRtgiParams：surfaceParams 门关写零 / 门开 yzw = 渲染原点 − RT 原点（double 域，变异⑤c）") {
	// 门关臂：surfaceConsume = false ⟹ **整枚 vec4 恰为 0**（哪怕 rtOrigin 是非零脏值——
	// 「门关不写脏值」钉的是「门关路径的 scene data 字节可预测」；只钉 x 会放过 yzw 漏写 0）。
	FrameDrawList off;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = false;
		t.rtOrigin = glm::dvec3{7.5, -3.25, 11.0};
		fillRtgiParams(off, t, glm::dvec3{1.0, 2.0, 3.0}, 1.0f, false);
	}
	CHECK(off.sceneData.rtgiSurfaceParams == glm::vec4{0.0f, 0.0f, 0.0f, 0.0f});
	// 门开臂：x = 1，yzw = origin − rtOrigin 逐位（小工作点，期望值闭式手算）。
	FrameDrawList on;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = true;
		t.rtOrigin = glm::dvec3{0.5, -0.25, 2.0};
		fillRtgiParams(on, t, glm::dvec3{1.25, 0.75, -0.5}, 1.0f, false);
	}
	CHECK(on.sceneData.rtgiSurfaceParams.x == 1.0f);
	CHECK(on.sceneData.rtgiSurfaceParams.y == 0.75f);   // 1.25 − 0.5
	CHECK(on.sceneData.rtgiSurfaceParams.z == 1.0f);    // 0.75 − (−0.25)
	CHECK(on.sceneData.rtgiSurfaceParams.w == -2.5f);   // −0.5 − 2.0
	// 远工作点阳性对照（变异④同族）：1e6 附近的差是小量，先在 float 里做差会被吃光。
	FrameDrawList far;
	{
		auto t = probeTuning(true);
		t.surfaceConsume = true;
		t.rtOrigin = glm::dvec3{1'000'000.0, 1'000'000.0, 1'000'000.0};
		fillRtgiParams(far, t, glm::dvec3{1'000'000.5, 1'000'000.25, 999'999.5}, 1.0f, false);
	}
	CHECK(far.sceneData.rtgiSurfaceParams.y == 0.5f);
	CHECK(far.sceneData.rtgiSurfaceParams.z == 0.25f);
	CHECK(far.sceneData.rtgiSurfaceParams.w == -0.5f);
	// 串位对照：surfaceParams 与 aoParams/grid 互不侵犯（consume 两枚位各写各的）。
	// aoParams 的 w = 常量（与门无关），z 在 realtimeConsume = false 时恰为 0；
	// x = 本臂传入的 AO 通道编码（1 = ssao），它**不随** surfaceConsume / 远原点变。
	CHECK(far.sceneData.rtgiGrid.x == 1.0f);
	CHECK(far.sceneData.rtgiAoParams == glm::vec4{1.0f, 0.0f, 0.0f, kRtgiSignalScale});
}

TEST_CASE("RTGI 网格采样坐标：含两端点格点 → 3D 纹理纹素中心（shader uvw 公式的 CPU 镜像）") {
	// shader 侧（light.frag rtgiIrradiance）：
	//   t = saturate((P − origin) / extent)；uvw = (t·(res − 1) + 0.5) / res
	// 这里用**同一个式子**（独立手写，不调用 shader）验证：第 i 个格点的世界坐标恰映射到
	// 第 i 个纹素的中心（uvw·res − 0.5 == i）。格点定义（含两端点）来自 rtgi_bake 的纯函数。
	RtgiGridParams p;
	p.aabbMin = glm::dvec3{-3.5, 3.5, -4.5};
	p.aabbMax = glm::dvec3{2.5, 5.5, 1.5};
	p.resX = 8;
	p.resY = 4;
	p.resZ = 8;
	const glm::dvec3 lo = p.aabbMin;
	const glm::dvec3 ext = p.aabbMax - p.aabbMin;
	const auto uvwOf = [&](const glm::dvec3& pos) {
		const glm::dvec3 t = glm::clamp((pos - lo) / ext, glm::dvec3{0.0}, glm::dvec3{1.0});
		const glm::dvec3 res{static_cast<double>(p.resX), static_cast<double>(p.resY),
			static_cast<double>(p.resZ)};
		return (t * (res - glm::dvec3{1.0}) + glm::dvec3{0.5}) / res;
	};
	for (uint32_t iy = 0; iy < p.resY; ++iy) {
		for (uint32_t ix : {0u, 1u, 3u, 7u}) {
			const glm::dvec3 pos = gridProbePosition(p, ix, iy, 0u);
			const glm::dvec3 uvw = uvwOf(pos);
			// uvw·res − 0.5 = 纹素下标（浮点容差 1e-9；double 域）
			CHECK(std::abs(uvw.x * p.resX - 0.5 - static_cast<double>(ix)) < 1e-9);
			CHECK(std::abs(uvw.y * p.resY - 0.5 - static_cast<double>(iy)) < 1e-9);
			CHECK(std::abs(uvw.z * p.resZ - 0.5 - 0.0) < 1e-9);
			// 采样坐标必须落在 [0,1]（共享 sampler 的 REPEAT 到不了这里）
			CHECK(uvw.x >= 0.0);
			CHECK(uvw.x <= 1.0);
			CHECK(uvw.y >= 0.0);
			CHECK(uvw.y <= 1.0);
			CHECK(uvw.z >= 0.0);
			CHECK(uvw.z <= 1.0);
		}
	}
	// 阳性对照：盒外位置被 saturate 到边缘纹素中心（不是越界 wrap）
	const glm::dvec3 outside = uvwOf(p.aabbMin - glm::dvec3{10.0});
	CHECK(std::abs(outside.x * p.resX - 0.5) < 1e-9);
	// 反向：中点（第 0.5 格间距）落在两个纹素中心之间（三线性真的在插值，不是最近邻）
	const glm::dvec3 mid = uvwOf(gridProbePosition(p, 0u, 0u, 0u)
		+ (gridProbePosition(p, 1u, 0u, 0u) - gridProbePosition(p, 0u, 0u, 0u)) * 0.5);
	CHECK(std::abs(mid.x * p.resX - 0.5 - 0.5) < 1e-9);
}

}  // namespace RGL
