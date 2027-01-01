module;
#include <doctest/doctest.h>
#include <cstdint>
#include <ios>               // std::hex / std::dec（替代原 <fstream> 的传递包含）
#include <initializer_list>  // 花括号初始化列表（import 不带进来，GMF 自己 include）
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// compute binding 接口表（kdx/generated/compute_bindings_generated.cppm）与它的查表/解析
// 机制（shader.cppm 的 resolveComputeBinding / computeShaderKey / resolveComputeBindings）
// 的回归。产物只读，本文件只在测试侧建立断言。
//
// ## 为什么值得钉（这一刀买的东西）
//
// 改前，七处 compute shader object 的调用点写的是 **binding 号字面量**：
// `{0, HeapSlot{headSlot}}, {1, HeapSlot{nodesSlot}}, {2, HeapSlot{depthSlot}}`。
// 而号是 shader 侧 `[[vk::binding(N)]]` 的声明。两边手抄 ⟹ 改一边时**没有任何东西会响**：
// 无编译错、无反射校验、无 VVL 报错，只是往错的堆槽读数据（症状落在渲染上，离真因三跳）。
// 这与 descriptorSlots 当初立项的理由同形。
//
// 现在调用点写名字，号查构建期接口表。本文件钉的是这张表的**内容**与解析的**判据**：
// 表只说"shader 里是这样"，不说"shader 里**该**是那样"——期望值出处 = 下面逐条注明的
// shader 源码行（逐条打开 `kdx/shaders/*.comp.slang` 读 `[[vk::binding(N)]]` 实参），
// **不抄生成物、不抄记忆**。若反射管线本身坏了（判别子捞进 push constant、漏一枚 shader、
// 排序漂了），生成物会忠实地跟着坏，而本文件红。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//
//   ① **改 shader 的 binding 号但不重新 `just reflect`**：把 `izb_prime.comp.slang` 的
//      `primed` 从 `[[vk::binding(3)]]` 改成 7 → 不 reflect → **构建被 reflection_check 的
//      SHA1 守卫 FATAL 拦下**（本文件根本跑不到）。这条红的是护栏，不是本文件——写在这里
//      是为了别让后来人把"测试没红"读成"没生效"。
//   ② **改 shader 的 binding 号并重新 reflect**：同上改 3→7 → 接口表跟着变 → 本文件
//      「八个调用点」用例**必须红**（`primed` 期望 3 实得 7）。同一条覆盖"改名"：改名后
//      表里查不到那个名字，`REQUIRE(got.has_value())` 红。
//   ③ **把某枚 shader 从管线名单里摘掉**（cmake/KdxReflection.cmake 的
//      kdx_reflect_compute_access 参数表少一行）→ 「覆盖锚点」用例**必须红**（29 → 28）。
//      产品侧同时红：构造那枚 shader object 时抛"shader 不在接口表里"（表是承重的，不是装饰）。
//   ④ **把判别子写错**（比如不再按 descriptor-table-slot 过滤，push 也收进来）→
//      「覆盖锚点」里的**逐枚条数**断言红（每枚都多一条 push）。同一条也覆盖"过滤过宽把
//      别的模块的全局量捞进来"。
//   ⑤ **调用点名字打错一个字母**（`"head"` → `"headX"`）→ 本文件不红（本文件测表，不测
//      调用点字面量），**启动即抛**并点名 shader + 错名 + 合法名清单。写在这里是为了说明
//      这条的落点在运行期，不在本文件；它的单元等价形态 = 下面「三类报错各自可归因」的 ②。
//   ⑥ **方向编码坏掉**（B2-2 加的 writable/readable：`accessToFlags` 把 `none` 也编成
//      readable，或把 `readWrite` 编成只读）→ 「八个调用点」里逐条的 writable/readable 断言
//      **必须红**（期望值出处 = 同一行的声明类型，不是生成物）；`none` 那条另由
//      「none 编码锚点」独立守——两个方向不对称的失效面不该共用一条断言。
//
// ## 为什么这些用例能在 `just test`（无 GPU 无窗口）里跑
//
// 解析逻辑是**纯函数**（不碰 VkDevice、不读 SPV、不做运行期反射——SPV 不持有名字，
// 名字→号只能查构建期产物）。所以三类报错的消息本体也在无设备子集里可测，不必等真设备。

export module test_compute_bindings;

import kdxstd;
import file_io;
import compute_bindings_generated;
import shader;  // resolveComputeBinding / computeShaderKey / resolveComputeBindings（纯函数）

namespace Knodax {

namespace {

/// 子串包含判定（报错消息断言用）。不复用任何被测机制。
bool contains(const std::string& haystack, std::string_view needle) {
	return haystack.find(needle) != std::string::npos;
}

/// 跑一次解析并取异常消息；**没抛返回空串**——调用方必须先 REQUIRE 它非空再判内容，
/// 否则"没抛"会被读成"抛了一条空消息"（假绿）。
std::string throwMessage(
	const std::string& spvPath, std::span<const std::pair<std::string_view, HeapSlot>> named) {
	try {
		(void)resolveComputeBindings(spvPath, named);
		return {};
	} catch (const std::runtime_error& e) {
		return e.what();
	}
}

}  // namespace

TEST_CASE("阳性锚点：izb_create 的 head/nodes/depthTex（期望值 = shader 源码逐行）") {
	// 出处 = kdx/shaders/izb_create.comp.slang:30-32：
	//   [[vk::binding(0)]] RWByteAddressBuffer head;
	//   [[vk::binding(1)]] RWByteAddressBuffer nodes;
	//   [[vk::binding(2)]] Texture2D<float>   depthTex;
	// 🔴 这三条是"名字键"整刀的语义地基：名字→号一旦串位，堆槽就喂错 buffer。
	const auto head = resolveComputeBinding("izb_create.comp.slang", "head");
	REQUIRE(head.has_value());
	CHECK(*head == 0);

	const auto nodes = resolveComputeBinding("izb_create.comp.slang", "nodes");
	REQUIRE(nodes.has_value());
	CHECK(*nodes == 1);

	const auto depth = resolveComputeBinding("izb_create.comp.slang", "depthTex");
	REQUIRE(depth.has_value());
	CHECK(*depth == 2);

	// push constant **不入表**（heap 下由 vkCmdPushDataEXT 自动供给，没有映射条目可映射）。
	// 出处 = 同文件 :34 `[[vk::push_constant]] IzbCreatePush push;`
	CHECK_FALSE(resolveComputeBinding("izb_create.comp.slang", "push").has_value());

	// 🔴 方向（B2-2 加的第二个问题）：同一批源码行读声明类型 —— RW* = 会写，Texture2D = 只读。
	// hazard 判据（compute_access_log）吃的就是这两个 bool，方向错 = 漏报或误报 hazard。
	const auto rows = computeBindings("izb_create.comp.slang");
	auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("head").writable);
	CHECK(find("head").readable);      // RWByteAddressBuffer（:30）
	CHECK(find("nodes").writable);     // RWByteAddressBuffer（:31）
	CHECK_FALSE(find("depthTex").writable);
	CHECK(find("depthTex").readable);  // Texture2D（:32）只读
}

TEST_CASE("阳性锚点：八个调用点用到的每个名字都解析到 shader 里的那个号（含方向）") {
	// 这张表 = 「调用点写的名字」与「shader 里的号 + 读写方向」的对应关系本体（= 改前手抄的那些
	// 字面量）。号与名字逐条出处见行尾注释（打开 shader 读 `[[vk::binding(N)]]` 实参）；方向的
	// 出处 = **同一行的声明类型**（`RW*` → writable，`readonly` / `StructuredBuffer` / `Texture2D`
	// → 只读），🔴 不抄 compute_access.json、不抄生成物。
	struct Expect {
		std::string_view shader;
		std::string_view name;
		uint32_t binding;
		bool writable;
		bool readable;
	};
	static constexpr Expect kExpects[] = {
		// izb_create.comp.slang:30-32（izb_shadow_impl.cppm 的 createShader）
		{"izb_create.comp.slang", "head", 0, true, true},        // RWByteAddressBuffer
		{"izb_create.comp.slang", "nodes", 1, true, true},       // RWByteAddressBuffer
		{"izb_create.comp.slang", "depthTex", 2, false, true},   // Texture2D<float>
		// izb_prime.comp.slang:19-21（izb_shadow_impl.cppm 的 primeShader）
		// 🔴 primed 是 3 不是 2：跳号是 shader 侧真形态，手抄时最容易"顺手写 2"
		{"izb_prime.comp.slang", "head", 0, false, true},        // ByteAddressBuffer（只读！）
		{"izb_prime.comp.slang", "nodes", 1, false, true},       // ByteAddressBuffer
		{"izb_prime.comp.slang", "primed", 3, true, true},       // RWByteAddressBuffer
		// evssm_moments.comp.slang:23-24（evssm_shadow_impl.cppm 的 momentsShader）
		{"evssm_moments.comp.slang", "shadowDepth", 0, false, true},  // Texture2D<float>
		{"evssm_moments.comp.slang", "moments", 1, true, true},       // RWTexture2D<float4>
		// evssm_downsample.comp.slang:20-21（evssm_shadow_impl.cppm 的 downShaders）
		{"evssm_downsample.comp.slang", "mipSrc", 0, true, true},     // RWTexture2D（读侧也 RW）
		{"evssm_downsample.comp.slang", "mipDst", 1, true, true},     // RWTexture2D
		// point_evssm_moments.comp.slang（I2 Phase 3b，point_evssm_shadow_impl.cppm 的 momentsShader）
		{"point_evssm_moments.comp.slang", "pointEvssmDepth", 0, false, true},  // Texture2D<float>
		{"point_evssm_moments.comp.slang", "pointEvssmMomentsMip0", 1, true, true},  // RWTexture2D<float4>
		{"point_evssm_moments.comp.slang", "pointShadowFaces", 74, false, false},  // ConstantBuffer（none）
		// rtgi_di_final.comp.slang（I2 Phase 3c）：point_shadow_evssm 的 EVSSM 采样面。
		// 无条件 import（反射表按无 -DPOINT_SHADOW_POLICY 的编译生成）⟹ 名字必须在表里，
		// 否则策略变体按名字烘 mapping 时启动即抛。
		{"rtgi_di_final.comp.slang", "pointEvssmMoments", 15, false, true},  // Texture2D<float4>
		{"rtgi_di_final.comp.slang", "pointEvssmSampler", 16, false, false},  // SamplerState（none）
		// cull.comp.slang:43-48（gpu_cull_impl.cppm 的 cullShader）
		{"cull.comp.slang", "cullTable", 0, false, true},        // readonly ByteAddressBuffer
		{"cull.comp.slang", "sequences", 2, true, true},         // RWByteAddressBuffer
		{"cull.comp.slang", "countBuf", 4, true, true},          // RWByteAddressBuffer
		// scene_tables.slang:27（cull / meshlet_cull 都经 import scene_tables 拿到它）
		{"cull.comp.slang", "objectMatrixTable", 23, false, true},       // StructuredBuffer
		{"meshlet_cull.comp.slang", "objectMatrixTable", 23, false, true},
		// stream_fanout.comp.slang:20-25（gpu_cull_impl.cppm 的 fanoutShader）
		// ⚠ 与 cull.comp.slang 同名的两个 binding 号**不同**（sequences 在 cull 是 2、
		// 在 fanout 是 1）——这正是"按 shader 分表"而不是全局一张名字表的原因。
		// ⚠ 方向也**不同**：sequences 在 cull 是 RW、在 fanout 是只读 ⟹ hazard 的写侧唯一。
		{"stream_fanout.comp.slang", "cullTable", 0, false, true},  // readonly ByteAddressBuffer
		{"stream_fanout.comp.slang", "sequences", 1, false, true},  // ByteAddressBuffer（只读）
		{"stream_fanout.comp.slang", "streams", 2, true, true},     // RWByteAddressBuffer
		// meshlet_cull.comp.slang:34-39（meshlet_cull_service_impl.cppm 的 cullShader）
		{"meshlet_cull.comp.slang", "cullItems", 0, false, true},       // readonly ByteAddressBuffer
		{"meshlet_cull.comp.slang", "clusters", 1, false, true},        // readonly ByteAddressBuffer
		{"meshlet_cull.comp.slang", "clusterVisible", 4, true, true},   // RWByteAddressBuffer
		// rtgi_probe.comp.slang:37-39（rtgi_probe_impl.cppm 的探针 shader object，RTGI 批 2 刀 4）
		// g_tlas 的声明类型是 RaytracingAccelerationStructure（**不是** ByteAddressBuffer，
		// 所以 R7 那条"新增裸字节缓冲即 ERROR"不拦它）；只读。g_hits 是全表里唯一由探针写的
		// RWStructuredBuffer ⟹ hazard 的写侧唯一。
		{"rtgi_probe.comp.slang", "g_tlas", 0, false, true},  // RaytracingAccelerationStructure
		{"rtgi_probe.comp.slang", "g_rays", 1, false, true},  // StructuredBuffer<RtgiProbeRay>
		{"rtgi_probe.comp.slang", "g_hits", 2, true, true},   // RWStructuredBuffer<RtgiProbeHit>
		// rtgi_surface_probe.comp.slang（RTGI 表面探针阶段 1：播种 pass，rtgi_surface_probe_impl.cppm）
		// g_rays **复用**刀 4 的射线契约、g_instances **复用**刀 5 M1 的实例几何表（都只读）；
		// g_hits 是本 pass 私有的 RWStructuredBuffer<RtgiSurfaceProbeHit>。
		{"rtgi_surface_probe.comp.slang", "g_tlas", 0, false, true},
		{"rtgi_surface_probe.comp.slang", "g_rays", 1, false, true},
		{"rtgi_surface_probe.comp.slang", "g_instances", 2, false, true},
		{"rtgi_surface_probe.comp.slang", "g_hits", 3, true, true},
	};
	for (const auto& e : kExpects) {
		INFO("shader=" << e.shader << " name=" << e.name);
		const auto got = resolveComputeBinding(e.shader, e.name);
		REQUIRE(got.has_value());
		CHECK(*got == e.binding);
		// 方向按 (shader, name) 回查生成物（resolveComputeBinding 只回答号）。
		bool seen = false;
		for (const auto& b : computeBindings(e.shader)) {
			if (b.name != e.name)
				continue;
			seen = true;
			INFO("方向断言：writable/readable");
			CHECK(b.writable == e.writable);
			CHECK(b.readable == e.readable);
		}
		CHECK(seen);
	}
}

TEST_CASE("none 编码锚点：CB 型参数两个方向 bool 都 false（判据里必须跳过）") {
	// 出处 = scene.slang 的 `[[vk::constant_buffer]]` 区（sceneHeader / sceneIrradiance / …）：
	// 它们是 descriptor-table-slot 型（所以**入表**），但 getResourceAccess() 给 none
	// ⟹ writable/readable 两个都 false。hazard 判据的第 ③ 条靠这两个 false 跳过它们；
	// 若编码把 none 误编成 readable，每个 UBO 槽都会与别人的写槽撞出一条假 hazard。
	static constexpr std::string_view kNoneParams[] = {
		"sceneHeader", "sceneIrradiance", "sceneShadowViewProj", "sceneShadowParams",
		"sceneTaa", "sceneSsr", "sceneWet", "pointShadowFaces",
	};
	for (std::string_view shader : {"cull.comp.slang", "meshlet_cull.comp.slang"}) {
		for (std::string_view name : kNoneParams) {
			INFO("shader=" << shader << " name=" << name);
			bool seen = false;
			for (const auto& b : computeBindings(shader)) {
				if (b.name != name)
					continue;
				seen = true;
				CHECK_FALSE(b.writable);
				CHECK_FALSE(b.readable);
			}
			CHECK(seen);  // 不在表里 = 判别子漂了，也算红（别把"查不到"读成"跳过了"）
		}
	}
	// 反向的一半：同表里真读真写的参数必须**不是**双 false（否则上面那条恒真）。
	for (const auto& b : computeBindings("cull.comp.slang"))
		if (b.name == "sequences") {
			CHECK(b.writable);
			CHECK(b.readable);
		}
}

TEST_CASE("反向用例：不存在的名字 / 不存在的 shader → nullopt（区分「没找到」与「坏掉了」）") {
	// 差一个字母（变异 ⑤ 的形态）：必须是 nullopt，**不是** 0——兜底成 0 = 静默读 head 槽
	CHECK_FALSE(resolveComputeBinding("izb_create.comp.slang", "headX").has_value());
	CHECK_FALSE(resolveComputeBinding("izb_create.comp.slang", "").has_value());
	// 大小写敏感：shader 里没有 "Head"
	CHECK_FALSE(resolveComputeBinding("izb_create.comp.slang", "Head").has_value());
	// 不存在的 shader：查不到而不是"空表里查不到"混成一种可读回形态
	CHECK_FALSE(resolveComputeBinding("nope.comp.slang", "head").has_value());
	CHECK(computeBindings("nope.comp.slang").empty());

	// 🔴 名字在**别的** shader 里存在，不代表在本 shader 里存在（查错 shader 的实现会过掉
	// 上面所有用例）：primed 只在 izb_prime（=3），izb_create 里没有。
	CHECK(resolveComputeBinding("izb_prime.comp.slang", "primed").has_value());
	CHECK_FALSE(resolveComputeBinding("izb_create.comp.slang", "primed").has_value());
	// 同名的两个 binding 必须各自解析到各自的号（cull=2 / fanout=1）
	CHECK(*resolveComputeBinding("cull.comp.slang", "sequences") == 2);
	CHECK(*resolveComputeBinding("stream_fanout.comp.slang", "sequences") == 1);
}

TEST_CASE("rtgi_atrous 的 binding 名→号：RtgiAtrous 三个实例烘映射吃的就是这 8 个键") {
	// 判据本体 = `rtgi_realtime_denoise.cppm` 里 `RtgiAtrous` 的那张 bindings 列表（三个实例同一张）。
	// 🔴 两处独有：
	//  · `g_out` = 5 且方向 = **写**，且**只有它**是写——三条 pass 各写各的图（A/B/diffuse），
	//    谁把 g_prev 也标成写，ComputeAccessLog 会派生出"两个写者同槽"的 hazard 而执行器照录
	//    ⟹ 这里按号+方向钉死，别指望运行期出声；
	//  · `g_m1` = 0 与 `g_prev` = 4 在 round 0 **同槽不同名**（都指 accum 的采样描述符，节点体
	//    映射表兑现）——本表只钉"shader 侧声明了 7 枚、号各是什么"，同槽是装配事实不是布局事实。
	//    2026-11-16 起 `g_len` = 6 也是同槽事实的另一例：**门关**档它恒与 `g_m1` 同槽（那一档
	//    根本没有 `rtgi_denoise_len` 这张图），门开档才各指各的（判点见 test_restir_gi 的 σ_l 锚 ①）。
	// 反向半边：scene 随 import 声明的 22/27/30 等**未被引用**（octDecode 是纯函数）⟹ 不进
	// SPV、产品侧不烘 mapping（同其余节点体那条纪律；表里有名字 ≠ 必须映射）。
	// 2026-11-19 噪点批多第 8 键 `g_metalrough` = 7（中心格粗糙度 → 共享核法向门 σ_eff）。
	// 🔴 它在**所有臂**都进 mapping（节点体那侧），而读不读由 push 位 `normalRoughAware` 决定
	// ——与 `g_len`（门关档图根本不在、只能别名到 `g_m1`）不同，所以这里**没有**"门关少一条"的形态。
	for (const std::string name : {"g_m1", "g_m2", "g_depth", "g_normal", "g_prev", "g_out", "g_len",
		"g_metalrough"})
		CHECK_MESSAGE(resolveComputeBinding("rtgi_atrous.comp.slang", name).has_value(),
			"rtgi_atrous 缺 binding 名：", name);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_m1") == 0);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_m2") == 1);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_depth") == 2);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_normal") == 3);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_prev") == 4);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_out") == 5);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_len") == 6);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_metalrough") == 7);
	CHECK(resolveComputeBinding("rtgi_atrous.comp.slang", "g_signal").has_value() == false);
	CHECK(resolveComputeBinding("rtgi_atrous.comp.slang", "g_accum").has_value() == false);
}

TEST_CASE("rtgi_upsample 的 binding 名→号：RtgiUpsample 烘映射吃的就是这 5 个键") {
	// 判据本体 = `rtgi_realtime_denoise.cppm` 里 `RtgiUpsample` 的那张 bindings 列表。
	// 🔴 独有风险 = 输入输出的**方向**：`g_out` = 3 且是写，前三枚是读；把 `g_diffuse` 标成写
	// （或把 g_out 标成读）⟹ ComputeAccessLog 派生错 hazard，执行器照录、画面静默不对。
	// 另一条 = `g_diffuse`（半分辨率输入）与 `rtgi.slang` 的 binding 52（全分辨率输出）是
	// **两张图**：本 pass 读前者写后者，消费者读后者；弄反 = 半分辨率图像直接被放大两次
	// （柔化叠加）或全分辨率图没人写（GI 恒黑）。本表钉住"本 pass 的输入叫 g_diffuse"。
	// 第 5 键 `g_metalrough` = 4（2026-11-19 噪点批：法向门 σ_eff 吃查询像素自己的粗糙度）。
	// 与 à-trous 那枚同源同名，但**号不同**（4 vs 7）—— 各按自己 shader 的声明面，互抄必红。
	for (const std::string name : {"g_diffuse", "g_depth", "g_normal", "g_out", "g_metalrough"})
		CHECK_MESSAGE(resolveComputeBinding("rtgi_upsample.comp.slang", name).has_value(),
			"rtgi_upsample 缺 binding 名：", name);
	CHECK(*resolveComputeBinding("rtgi_upsample.comp.slang", "g_diffuse") == 0);
	CHECK(*resolveComputeBinding("rtgi_upsample.comp.slang", "g_depth") == 1);
	CHECK(*resolveComputeBinding("rtgi_upsample.comp.slang", "g_normal") == 2);
	CHECK(*resolveComputeBinding("rtgi_upsample.comp.slang", "g_out") == 3);
	CHECK(*resolveComputeBinding("rtgi_upsample.comp.slang", "g_metalrough") == 4);
	CHECK(*resolveComputeBinding("rtgi_atrous.comp.slang", "g_metalrough") == 7);
	// 反向半边：链上别的图不在这条 pass 的声明面里（错接成 accum/accum2 会在启动期抛
	// "shader 不在接口表里"，但那条消息不点名"接错了哪张图"——这条钉的是本 pass 只要 diffuse）。
	CHECK(resolveComputeBinding("rtgi_upsample.comp.slang", "g_accum").has_value() == false);
	CHECK(resolveComputeBinding("rtgi_upsample.comp.slang", "g_prev").has_value() == false);
}

TEST_CASE("rtgi_denoise_pack / rtgi_denoise_temporal 的绑定面：23 键 / 15 键，四张输出与四张输入**同序**") {
	// 判据本体 = `rtgi_denoise_impl.cppm` 里 `RtgiDenoisePack` / `RtgiDenoiseTemporal` 的那两张 bindings 列表。
	// 🔴 为什么本刀要新加这一条（而不是只把上面的枚数从 28 改成 29）：pack 的映射键从第一刀的
	//   2 个涨到 16 个（第四刀 g_velocity、P1 g_hitdist、P2a 两枚、**P3 两枚 + sceneTaa**），
	//   temporal 涨到 14 个（第六刀 g_historyLen / g_outLen，M2 加 g_historyFast / g_outFast，
	//   **P3 加 g_viewZ**），而**节点体是按名字查接口表烘 mapping 的**——名字漂了
	//   只在门开时启动期抛（要真设备、且默认门关根本走不到）。这里不跑 GPU 就能抓到。
	// 🔴 本用例的**独有**判据 = pack 的四张输出与 temporal 的四张输入**同序同名位**：
	//   `kRtgiDenoisePackOutputNames` 那张表同时喂 pack 的 storage 槽与 temporal 的 sampled 槽，
	//   而 shader 侧的 binding 号是**各自独立声明**的。shader 里把 guides1 与 motion 的号对调
	//   （C++ 侧两张表都照旧、图侧也照旧）⟹ 只有这里会红，而现场是"roughness 通道当法向用"
	//   这种画面能动、没人说话的错。
	const auto pack = computeBindings("rtgi_denoise_pack.comp.slang");
	// 23 条 = 15 条真资源（第四刀加了 g_velocity、P1 加了 g_hitdist、P2a 第 2 步加了
	// g_specular / g_outRadianceSpec、**P3 加了 g_outViewZ / g_history**、**P4a 加了
	// g_outWetWeight**）+ `import scene` 带出的 ConstantBuffer
	// （22/27/28/29/30/31/32/35/56/73/74）。
	// ⚠ 本 pass 真吃 sceneHeader(22) 与 **sceneTaa(30)**（P3 起 `readTaaPrevViewProj` 有读者），
	//   其余是**声明面**而非存活面（逐字同 restir_spatial 那条的理由：死代码消除后 SPV 里没有，
	//   表里照列，所以不能在这里断言"没有 sceneTaa"）。"sceneTaa 真的被映射了"那条判据在
	//   `tests/test_restir_gi.cppm` 的「P3 真 mvZ 与历史置信度源树契约」③（本表看不得出映射）。
	REQUIRE(pack.size() == 23);
	const std::array<std::pair<std::string_view, uint32_t>, 13> wantPack{{
		{"g_fixed", 0}, {"g_depth", 1}, {"g_normal", 2}, {"g_metalrough", 3},
		{"g_velocity", 4},
		{"g_outRadiance", 5}, {"g_outGuides0", 6}, {"g_outGuides1", 7}, {"g_outMotion", 8},
		// P1（真 hitDist）：resolve 交的原始米制命中距离（`.x`）。9 号排在四张输出**之后**，
		// 与 shader 的声明序一致；本表是**按位**比的（下面那个循环用 `pack` 的查找而不是 b[i]，
		// 但这里 22 条的整体数与 9 号这一格都在承重）。
		{"g_hitdist", 9},
		// P3（同门）：本帧线性视深的**输出** + 上一帧历史的**输入**。同样排在既有条目**之后**，
		// 且 12 是写、13 是读（下面两组方向判据各点名一次）。
		{"g_outViewZ", 12}, {"g_history", 13},
		{"sceneHeader", 22}}};
	for (const auto& [name, number] : wantPack) {
		const auto it = std::ranges::find(pack, name, &RgComputeBinding::name);
		REQUIRE_MESSAGE(it != pack.end(), "rtgi_denoise_pack 缺 binding 名：" << name);
		CHECK(it->binding == number);
	}
	// 读写方向：四张 out 是写、四张输入是读。方向错 = 图侧 barrier 发射错（VVL 会响，
	// 但这里不跑 GPU 就能抓到）。
	// ⚠ 对**写**侧只断 `writable` 而**不**断 `!readable`：反射把 `RWTexture2D` 报成 readWrite
	//   （writable 与 readable 同时为真，逐字同 restir_spatial 那条的钉法），断 `!readable`
	//   红的是宏的口径而不是实现。读侧反过来断——`Texture2D` 的 writable 恒 false，那条才咬得住。
	for (std::string_view w : {"g_outRadiance", "g_outGuides0", "g_outGuides1", "g_outMotion",
	         // P3：本帧线性视深（门关档同样别名到 radiance 的存储槽、一次都不写）。
	         "g_outViewZ"}) {
		const auto it = std::ranges::find(pack, w, &RgComputeBinding::name);
		REQUIRE(it != pack.end());
		CHECK(it->writable);
	}
	// 🔴 `g_hitdist` 必须是**纯读**：pack 归一化之后写的是 radiance，不回写那张附件。它写回去的
	//   现场是"同一张图两条写者"（resolve + pack），图侧的 storageImageWrite 边只有一条 ⟹
	//   barrier 少一次，而画面上看到的是"hitDist 每帧漂"。
	for (std::string_view r : {"g_fixed", "g_depth", "g_normal", "g_metalrough", "g_velocity",
	         "g_hitdist",
	         // P3：上一帧历史必须**纯读**（写者是帧末那条 commit blit；pack 写回去 = 同一张图两条
	         // 写者，与上面 g_hitdist 那条同一种错）。
	         "g_history"}) {
		const auto it = std::ranges::find(pack, r, &RgComputeBinding::name);
		REQUIRE(it != pack.end());
		CHECK(it->readable);
		CHECK_FALSE(it->writable);
	}
	// 🔴 反向半边：第一刀那个**单数**的 `g_out` 不许回来。它回来了而 C++ 侧仍按四张烘 ⟹
	//   启动期抛"binding 名 'g_outRadiance' 不在接口表里"（响亮）；反过来 shader 留着 g_out 而
	//   又新加四张，就是两条写者打同一张图（不响亮）。这条钉的是"本刀的声明面只有一种形态"。
	CHECK(resolveComputeBinding("rtgi_denoise_pack.comp.slang", "g_out").has_value() == false);

	// ── temporal：15 条（第三刀起 6/7/8 = 二阶矩、第六刀起 9/10 = 慢历史帧数、
	//    M2 起 11/12 = 快历史、P3 起 13 = 本帧线性视深、**债-215 起 14 = 上一帧法向**）、
	//    **不 import scene** ──
	const auto tmp = computeBindings("rtgi_denoise_temporal.comp.slang");
	REQUIRE(tmp.size() == 15);
	const std::array<std::pair<std::string_view, uint32_t>, 15> wantTemporal{{
		{"g_radiance", 0}, {"g_guides0", 1}, {"g_guides1", 2}, {"g_motion", 3},
		{"g_history", 4}, {"g_out", 5},
		// 第三刀新增三枚：本帧二阶矩 / 上一帧二阶矩 / 二阶矩输出。
		{"g_moments", 6}, {"g_history2", 7}, {"g_out2", 8},
		// 第六刀新增两枚：上一帧的历史长度 / 本帧的历史长度。
		{"g_historyLen", 9}, {"g_outLen", 10},
		// M2 新增两枚：上一帧的快历史（`.rgb`=C_f、`.a`=A_f）/ 本帧的快历史。
		{"g_historyFast", 11}, {"g_outFast", 12},
		// P3 新增一枚：pack 交过来的**本帧线性视深**（分通道档的两条深度判据 + 历史 `.a` 的载荷）。
		// 号排在全部既有条目**之后**，同 pack 那两条的依据：旧号位一格不许动。
		{"g_viewZ", 13},
		// 债-215：上一帧法向快照（rtgi_denoise_guides1_hist），历史侧去遮挡判据读它。
		{"g_historyNormals", 14}}};
	for (const auto& [name, number] : wantTemporal) {
		const auto it = std::ranges::find(tmp, name, &RgComputeBinding::name);
		REQUIRE_MESSAGE(it != tmp.end(), "rtgi_denoise_temporal 缺 binding 名：" << name);
		CHECK(it->binding == number);
	}
	// 🔴 与 pack 的四张输出**同序**（0..3 ↔ 4..7 的相对次序一致）：这条就是上面说的那个对调洞。
	for (size_t i = 0; i < 4; ++i) {
		const auto p = std::ranges::find(pack, wantPack[i + 4].first, &RgComputeBinding::name);
		const auto t = std::ranges::find(tmp, wantTemporal[i].first, &RgComputeBinding::name);
		REQUIRE(p != pack.end());
		REQUIRE(t != tmp.end());
		INFO("pack[" << p->name << "]=" << p->binding << " temporal[" << t->name << "]="
			<< t->binding << " 的相对次序必须一致（i=" << i << "）");
		CHECK(p->binding - 4 == t->binding);
	}
	// 🔴 本 pass **不 import scene**（viewZ 由 pack 交过来、重投影吃的是 pack 已换算成 UV 的位移）
	// ⟹ 表里一条 scene 段都不许有。多一条而节点体不映射它不红（`resolveComputeBindings` 只咬
	// "映射了表里没有的名字"），但节点体的 mapping 表就少了一条**该映射的**而没人发现。
	// ⚠ 判据落进一个 bool 再交给 CHECK_MESSAGE：doctest 的表达式分解只吃**单个**二元比较，
	//   `a && b && c` 直接 static_assert "Expression Too Complex"（不是判据红，是宏用错）。
	const auto isSceneSegment = [](std::string_view n) {
		return n == "sceneHeader" || n == "sceneTaa" || n == "rtgiParams";
	};
	for (const auto& e : tmp)
		CHECK_MESSAGE(!isSceneSegment(e.name), "rtgi_denoise_temporal 不该 import scene：" << e.name);
	// 历史是**读**、accum 是**写**（对调 = 图侧 barrier 反了 + 帧末 commit 写一张没人读的图）。
	// ⚠ 先落局部量再比：doctest 的 CHECK 吃不下 `find(...)->member` 这种形态（"Expression Too
	//   Complex"），而把它写成三元/函数调用只是把判据写得更难读，不值得。
	const auto hist = *std::ranges::find(tmp, "g_history", &RgComputeBinding::name);
	const auto accum = *std::ranges::find(tmp, "g_out", &RgComputeBinding::name);
	CHECK(hist.readable);
	CHECK_FALSE(hist.writable);
	CHECK(accum.writable);

	// ── 第三刀：二阶矩那一条（6/7/8）──
	// 🔴 三条**必须成对**：`g_moments`（本帧 fixed2）与 `g_history2`（上一帧 accum2）是读、
	//   `g_out2`（accum2）是写。方向错 = 图侧 barrier 发射错 + 帧末 commit2 写一张没人读的图。
	const auto moments = *std::ranges::find(tmp, "g_moments", &RgComputeBinding::name);
	const auto hist2 = *std::ranges::find(tmp, "g_history2", &RgComputeBinding::name);
	const auto accum2 = *std::ranges::find(tmp, "g_out2", &RgComputeBinding::name);
	CHECK(moments.readable);
	CHECK_FALSE(moments.writable);
	CHECK(hist2.readable);
	CHECK_FALSE(hist2.writable);
	CHECK(accum2.writable);
	// ── M2：快历史那一条（11/12）──
	// 🔴 两条**必须成对**且方向与 9/10 一致（读历史 = 采样、写输出 = storage）。
	//   本对的存在理由不是"多两枚绑定"，而是它**只在这张表里可见**：`g_historyFast` 若被烘到
	//   `hist_len` 的槽（节点体那侧的下标错位），`.a` 会读到 0 ⟹ 3×3 统计恒空 ⟹ 裁剪原样返回
	//   ⟹ clamp-to-fast 静默退化成"没接"，而 alpha=1/32 照旧生效（只剩加长帽子的坏处）。
	//   运行期没有任何一条断言会红，图侧也照编（两张图同格式同 extent）。
	const auto histFast = *std::ranges::find(tmp, "g_historyFast", &RgComputeBinding::name);
	const auto outFast = *std::ranges::find(tmp, "g_outFast", &RgComputeBinding::name);
	CHECK(histFast.readable);
	CHECK_FALSE(histFast.writable);
	CHECK(outFast.writable);
	CHECK(histFast.binding == 11);
	CHECK(outFast.binding == 12);

	// ── 第六刀：history length 那一条（9/10）──
	// 🔴 两条**必须成对**：`g_historyLen`（上一帧的帧数 A_s）是读、`g_outLen`（本帧的帧数）是写。
	//   方向错 = 图侧 barrier 发射错 + 帧末 commit_len 写一张没人读的图。
	const auto histLen = *std::ranges::find(tmp, "g_historyLen", &RgComputeBinding::name);
	const auto outLen = *std::ranges::find(tmp, "g_outLen", &RgComputeBinding::name);
	CHECK(histLen.readable);
	CHECK_FALSE(histLen.writable);
	CHECK(outLen.writable);
	// 号必须是**紧接二阶矩那一条**的 9/10（号本身不承重，承重的是这两枚在表里存在、且节点体
	// 按名字查得到它们——节点体的 mapping 就是按名字烘的，号查这张表）。
	CHECK(histLen.binding == 9);
	CHECK(outLen.binding == 10);

	// 🔴 快历史与慢历史是**两条不同的**图：两张输出若被指到同一个 storage 槽，绑定表看不出来
	//   （名字都在、号也对），但**号**必须是 12 而不是复用 5/8/10 —— 上面那两条号断言 + 下面
	//   的 writableCount==4 一起钉住"四条写者四张不同的图"（数量这一层只能钉到"没共用号"）。
	CHECK(histFast.binding != histLen.binding);
	CHECK(outFast.binding != outLen.binding);

	// 🔴 **本 pass 恰好四条写者**（accum / accum2 / len / fast）。多一条 = 有人给某张输入加了写档，
	// 现场是"读前置"编译期拒（响亮）；少一条 = accum2 / len / fast 漏接，而那条**不响亮**（画面照动、
	// compile 照过、VVL 照静默，只是本刀什么都没修）。这条按数量钉住"四条输出都接上了"；
	// 它与上面那四条**按名**的断言不重复：名字全在但两张输出共用一个号，只有数量这条会红。
	size_t writableCount = 0;
	for (const auto& e : tmp)
		if (e.writable)
			++writableCount;
	CHECK(writableCount == 4);
	// 🔴 四条历史**成对存在**（hist / hist2 / hist_len / hist_fast）：shader 里两条矩与两条帧数
	//   计数共用同一个 `if` 块，少一张历史就没有可混的东西。节点体那侧的换代判据按
	//   `kRtgiDenoiseHistNames` **四**枚一起读，这张表少一条就是启动期"binding 名不在接口表里"（响亮）
	//   —— 这条钉的是"别只加一条"（M2 只加一条 = 有界来源但没有跨帧存档，界每帧重算）。
	// ⚠ 判据吃的是**名字集合**而不是"以 g_history 开头计数"：后者会把 `g_historyFast` 记成一枚
	//   而漏掉 `g_outFast`，两枚本来就一个读一个写，不是一套。
	size_t historyCount = 0;
	for (const auto& e : tmp)
		if (e.name == "g_history" || e.name == "g_history2" || e.name == "g_historyLen"
			|| e.name == "g_historyFast")
			++historyCount;
	CHECK(historyCount == 4);
}

TEST_CASE("A3d-1 material_debug 的绑定面：6 条实资源（号/方向）+ scene 声明面可查") {
	// 期望值出处 = kdx/shaders/material_debug.comp.slang：
	//   g_albedo(0)/g_metalrough(1)/g_position(2)/g_depth(3) 只读，g_materialDebug(4) RW，
	//   material_surface 的 g_materialSurfaceExtTable(54) 只读。
	const auto b = computeBindings("material_debug.comp.slang");
	REQUIRE_FALSE(b.empty());
	auto find = [&](std::string_view name) {
		for (const auto& e : b)
			if (e.name == name)
				return e;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_albedo").binding == 0u);
	CHECK(find("g_albedo").readable);
	CHECK_FALSE(find("g_albedo").writable);
	CHECK(find("g_metalrough").binding == 1u);
	CHECK(find("g_position").binding == 2u);
	CHECK(find("g_depth").binding == 3u);
	CHECK(find("g_materialDebug").binding == 4u);
	CHECK(find("g_materialDebug").writable);
	CHECK(find("g_materialDebug").readable);
	CHECK(find("g_materialSurfaceExtTable").binding == 54u);
	CHECK(find("g_materialSurfaceExtTable").readable);
	CHECK_FALSE(find("g_materialSurfaceExtTable").writable);
	// import scene 的声明面（ConstantBuffer，none 方向）仍进表（与 restir_* 同口径）。
	CHECK(find("sceneHeader").binding == 22u);
	CHECK_FALSE(find("sceneHeader").readable);
	CHECK_FALSE(find("sceneHeader").writable);
}

TEST_CASE("gtao_trace 的 binding 名→号：g_depth/g_hiZ/g_normal/g_aoOut 四枚 + scene 声明面") {
	// 出处 = kdx/shaders/gtao_trace.comp.slang（docs/ssgi_gtao_plan.md 阶段 2 批 2A）：
	//   [[vk::binding(0)]] g_depth / (1) g_hiZ / (2) g_normal / (3) g_aoOut；
	//   import scene 带出 sceneHeader(22) / sceneSsr(31) 等声明面（与其它 compute 同口径）。
	// 变异红线：改 shader 的 binding 号并 reflect → 本用例红；把 g_aoOut 标成只读 →
	// writable 断言红（compute_access_log / 节点体映射读的就是这两个方向）。
	for (const std::string name : {"g_depth", "g_hiZ", "g_normal", "g_aoOut"})
		CHECK_MESSAGE(resolveComputeBinding("gtao_trace.comp.slang", name).has_value(),
			"gtao_trace 缺 binding 名：", name);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "g_depth") == 0u);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "g_hiZ") == 1u);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "g_normal") == 2u);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "g_aoOut") == 3u);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "sceneHeader") == 22u);
	CHECK(*resolveComputeBinding("gtao_trace.comp.slang", "sceneSsr") == 31u);
	const auto rows = computeBindings("gtao_trace.comp.slang");
	const auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_aoOut").writable);
	CHECK_FALSE(find("g_depth").writable);
	CHECK_FALSE(find("g_hiZ").writable);
	CHECK_FALSE(find("g_normal").writable);
	CHECK_FALSE(find("g_aoOut").binding == 0u);  // 反向：别把输出当输入 0 号
}

TEST_CASE("ssgi_trace 的 binding 名→号：g_sceneHdr/g_depth/g_hiZ/g_normal/g_ssgiOut + 场声明面") {
	// 出处 = kdx/shaders/ssgi_trace.comp.slang（docs/ssgi_gtao_plan.md 阶段 3 批 3A）：
	//   [[vk::binding(0)]] g_sceneHdr / (1) g_depth / (2) g_hiZ / (3) g_normal / (4) g_ssgiOut；
	//   import rtgi_volume_field 带出 36..45 / 64..72（统一场景辐亮度场 miss 回落）。
	for (const std::string name : {"g_sceneHdr", "g_depth", "g_hiZ", "g_normal", "g_ssgiOut"})
		CHECK_MESSAGE(resolveComputeBinding("ssgi_trace.comp.slang", name).has_value(),
			"ssgi_trace 缺 binding 名：", name);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "g_sceneHdr") == 0u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "g_depth") == 1u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "g_hiZ") == 2u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "g_normal") == 3u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "g_ssgiOut") == 4u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "sceneHeader") == 22u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "sceneSsr") == 31u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "rtgiGrid0") == 36u);
	CHECK(*resolveComputeBinding("ssgi_trace.comp.slang", "rtgiEmissiveGrid8") == 72u);
	const auto rows = computeBindings("ssgi_trace.comp.slang");
	const auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_ssgiOut").writable);
	CHECK_FALSE(find("g_sceneHdr").writable);
	CHECK_FALSE(find("g_depth").writable);
	CHECK_FALSE(find("g_hiZ").writable);
	CHECK_FALSE(find("g_normal").writable);
}

TEST_CASE("ssgi_temporal 的 binding 名→号：8 张纹理 + sceneHeader/sceneTaa 声明面") {
	// 出处 = kdx/shaders/ssgi_temporal.comp.slang（docs/ssgi_gtao_plan.md 阶段 4 批 4B）：
	//   [[vk::binding(0)]] g_ssgiRaw / (1) g_depth / (2) g_normal / (3) g_velocity /
	//   (4) g_ssgiHist / (5) g_ssgiGuideHist / (6) g_ssgiTempOut / (7) g_ssgiGuideOut；
	//   import scene 带出 sceneHeader(22) / sceneTaa(30)。
	for (const std::string name : {"g_ssgiRaw", "g_depth", "g_normal", "g_velocity", "g_ssgiHist",
	         "g_ssgiGuideHist", "g_ssgiTempOut", "g_ssgiGuideOut"})
		CHECK_MESSAGE(resolveComputeBinding("ssgi_temporal.comp.slang", name).has_value(),
			"ssgi_temporal 缺 binding 名：", name);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_ssgiRaw") == 0u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_depth") == 1u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_normal") == 2u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_velocity") == 3u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_ssgiHist") == 4u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_ssgiGuideHist") == 5u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_ssgiTempOut") == 6u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "g_ssgiGuideOut") == 7u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "sceneHeader") == 22u);
	CHECK(*resolveComputeBinding("ssgi_temporal.comp.slang", "sceneTaa") == 30u);
	const auto rows = computeBindings("ssgi_temporal.comp.slang");
	const auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_ssgiTempOut").writable);
	CHECK(find("g_ssgiGuideOut").writable);
	CHECK_FALSE(find("g_ssgiRaw").writable);
	CHECK_FALSE(find("g_ssgiHist").writable);
	CHECK_FALSE(find("g_ssgiGuideHist").writable);
}

TEST_CASE("ssgi_spatial 的 binding 名→号：g_ssgiTemp/g_ssgiGuide/g_ssgiFilteredOut") {
	// 出处 = kdx/shaders/ssgi_spatial.comp.slang（docs/ssgi_gtao_plan.md 阶段 4 批 4B）：
	//   [[vk::binding(0)]] g_ssgiTemp / (1) g_ssgiGuide / (2) g_ssgiFilteredOut。
	CHECK(*resolveComputeBinding("ssgi_spatial.comp.slang", "g_ssgiTemp") == 0u);
	CHECK(*resolveComputeBinding("ssgi_spatial.comp.slang", "g_ssgiGuide") == 1u);
	CHECK(*resolveComputeBinding("ssgi_spatial.comp.slang", "g_ssgiFilteredOut") == 2u);
	const auto rows = computeBindings("ssgi_spatial.comp.slang");
	REQUIRE(rows.size() == 3u);
	CHECK(rows[2].writable);
	CHECK_FALSE(rows[0].writable);
	CHECK_FALSE(rows[1].writable);
}

TEST_CASE("空集合守卫 + 覆盖锚点：表里恰好 68 枚 shader，逐枚非空、按号升序") {
	const auto shaders = computeShaderNames();
	// 🔴 先断非空再遍历：空集合上的 for 断言恒真（假绿）。这条同时是"管线整条没跑"的探针。
	REQUIRE_FALSE(shaders.empty());
	REQUIRE(shaders.size() == 68u);
	// 覆盖锚点：57 = 当前 compute-access 管线名单长度（cmake/KdxReflection.cmake 的
	// kdx_reflect_compute_access 参数；**名单本身是真相源**，这里的数只是它的读数：
	// 2026-12-08 legacy RTGI 生产段退役后从 29 减少 4 枚（rtgi_trace / rtgi_temporal /
	// rtgi_skynee / rtgi_history_fix），G1 加 bloom 三枚（bloom_prefilter / bloom_blur /
	// bloom_apply），之后又陆续加入 rtgi_emissive_probe / rtgi_upsample / rtgi_surface_probe /
	// rtgi_di_* 等，VFX 粒子加 vfx_spawn / vfx_simulate 两枚，阶段 3 小步 C 加自家上采样
	// 8 个 pass 的占位 shader（upscale_prepare_inputs / luma_pyramid /
	// shading_change_pyramid / shading_change / prepare_reactivity / luma_instability /
	// accumulate_sharpen / rcas），阶段 3B-2a 加 dev-only 训练 loss 段 3 条 compute
	// （training_gt_upload / training_loss / training_loss_reduce），阶段 3B-2b-1 再加
	// rcas adjoint 与 dParams 归约两枚（training_rcas_adjoint / training_dparams_reduce），
	// 阶段 3B-2b-2b 加 pass7 adjoint（training_accum_adjoint），阶段 3B-2b-2c 再加
	// pass7 LR 转置与 pass5 4 旋钮 adjoint（training_accum_lr_adjoint /
	// training_reactivity_adjoint），阶段 3B-2b-2d 再加 pass6 图内 adjoint
	// （training_instability_adjoint）；阶段 4 切片 2/3a 再加 loss_temporal / temporal_dloss
	// 与时间维 warp 转置 adjoint 三 pass（training_temporal_prev_out_clear / _adjoint /
	// _finalize）。
	// 各调用点涉及的 shader 都必须在表里：摘掉一枚 → 这里红（变异 ③）；产品侧同时抛
	// "shader 不在接口表里"。节点体 `makeMappedCompute` 是按**文件名**查接口表的，
	// 登记与门无关（门关时"登记了但没人调"）。

	std::string joined;
	for (unsigned i = 0; i < shaders.size(); ++i) {
		INFO("shader[" << i << "]=" << shaders[i]);
		CHECK_FALSE(shaders[i].empty());
		// 键必须是 basename 且以 .slang 结尾——computeShaderKey 的产物形态，两边对不上就查不到
		CHECK(shaders[i].ends_with(".slang"));
		CHECK(shaders[i].find('/') == std::string_view::npos);
		// shader 名升序 = 产物确定性排序的钉子（不排序 = 每次 reflect 一份假 diff）
		if (i > 0)
			CHECK(shaders[i - 1] < shaders[i]);

		const auto bindings = computeBindings(shaders[i]);
		// 十枚全都有 descriptor-table-slot 参数（push constant 不收）；某枚变空 = 判别子漂了
		// 或 shader 把 binding 全删了，两种都该出声。
		REQUIRE_FALSE(bindings.empty());
		for (unsigned j = 0; j < bindings.size(); ++j) {
			CHECK_FALSE(bindings[j].name.empty());
			if (j > 0) {
				CHECK(bindings[j - 1].binding < bindings[j].binding);  // 严格升序（同 shader 内号唯一）
				CHECK(bindings[j - 1].name != bindings[j].name);
			}
			// push constant 不入表：判别子写错的最直接形态就是收进 "push"
			CHECK(bindings[j].name != "push");
		}
		joined += shaders[i];
		joined += ' ';
	}
	// 表里必须认得这些（= 各调用点涉及的 shader）。少一枚 = 调用点启动即抛。
	for (std::string_view need : {"izb_create.comp.slang", "izb_prime.comp.slang",
	         "evssm_moments.comp.slang", "evssm_downsample.comp.slang",
	         "point_evssm_moments.comp.slang", "cull.comp.slang", "gtao_trace.comp.slang",
	         "ssgi_trace.comp.slang", "ssgi_temporal.comp.slang", "ssgi_spatial.comp.slang",
	         "di_tile_cull.comp.slang",
	         "static_point_shadow_bake.comp.slang",
	         "stream_fanout.comp.slang", "meshlet_cull.comp.slang", "rtgi_probe.comp.slang",
	         "rtgi_surface_probe.comp.slang", "rtgi_di_initial.comp.slang",
	         "rtgi_di_temporal.comp.slang", "rtgi_di_spatial.comp.slang",
	         "rtgi_di_final.comp.slang", "material_debug.comp.slang",
	         "training_accum_adjoint.comp.slang",
	         "training_accum_lr_adjoint.comp.slang",
	         "training_instability_adjoint.comp.slang",
	         "training_reactivity_adjoint.comp.slang",
	         "training_loss_temporal.comp.slang",
	         "training_temporal_dloss.comp.slang",
	         "training_temporal_prev_out_clear.comp.slang",
	         "training_temporal_prev_out_adjoint.comp.slang",
	         "training_temporal_prev_out_finalize.comp.slang"})
		CHECK(contains(joined, need));
}

TEST_CASE("training_temporal_prev_out_{clear,adjoint,finalize} 的 binding 名→号（切片 3a）") {
	// 出处 = kdx/shaders/training_temporal_prev_out_{clear,adjoint,finalize}.comp.slang。
	// clear：g_accum @0；adjoint：diff/velocity/readout @0..2 + g_accum @3；
	// finalize：g_accum @0 + g_lossReadout @1 + g_dgrad @2。
	CHECK(*resolveComputeBinding("training_temporal_prev_out_clear.comp.slang", "g_accum") == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_temporalDiff") == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_velocity") == 1u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_lossReadout") == 2u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_accum") == 3u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_accum") == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_lossReadout") == 1u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_dgrad") == 2u);
	const auto bindings = computeBindings("training_temporal_prev_out_finalize.comp.slang");
	REQUIRE(bindings.size() == 3u);
	CHECK(bindings[2].name == "g_dgrad");
	CHECK(bindings[2].writable);
}

TEST_CASE("training_instability_adjoint / training_reactivity_adjoint 的 binding 名→号（3B-2b-2d）") {
	// 出处 = kdx/shaders/training_instability_adjoint.comp.slang（0..7）与
	// training_reactivity_adjoint.comp.slang（新增 10 = g_instabilityDmask）。
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_inputExposure") == 0u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dilatedReactiveMasks") == 1u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dilatedMotionVectors") == 2u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_lumaHistorySrv") == 3u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_currentLuma") == 4u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dseed") == 5u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dmask") == 6u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_linearClampSampler") == 7u);
	CHECK(*resolveComputeBinding("training_reactivity_adjoint.comp.slang", "g_instabilityDmask") == 10u);
}

TEST_CASE("di_tile_cull 的 binding 名→号：g_hiZ/g_diTileOut + scene/light 声明面") {
	// 出处 = kdx/shaders/di_tile_cull.comp.slang（docs/raster_di_plan.md 阶段 1 批 1B-1）：
	//   [[vk::binding(0)]] g_hiZ / (1) g_diTileOut；
	//   import scene 带出 sceneHeader(22)；import lights 带出 lightArray(24) 与
	//   diTileLightBuffer(81)（声明面，本 pass 不读）。
	CHECK(*resolveComputeBinding("di_tile_cull.comp.slang", "g_hiZ") == 0u);
	CHECK(*resolveComputeBinding("di_tile_cull.comp.slang", "g_diTileOut") == 1u);
	CHECK(*resolveComputeBinding("di_tile_cull.comp.slang", "sceneHeader") == 22u);
	CHECK(*resolveComputeBinding("di_tile_cull.comp.slang", "lightArray") == 24u);
	CHECK(*resolveComputeBinding("di_tile_cull.comp.slang", "diTileLightBuffer") == 81u);
	const auto rows = computeBindings("di_tile_cull.comp.slang");
	const auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_diTileOut").writable);
	CHECK_FALSE(find("g_hiZ").writable);
	CHECK_FALSE(find("lightArray").writable);
	CHECK_FALSE(find("diTileLightBuffer").writable);
}

TEST_CASE("static_point_shadow_bake 的 binding 名→号：g_tlas/g_outPackedDepth + 图集声明面") {
	// 出处 = kdx/shaders/static_point_shadow_bake.comp.slang（docs/raster_di_plan.md 阶段 2 批 2A）：
	//   [[vk::binding(0)]] g_tlas / (1) g_outPackedDepth；
	//   import static_point_shadow 带出图集声明面 82/83/84（本 pass 不读，仅复用八面体映射）。
	CHECK(*resolveComputeBinding("static_point_shadow_bake.comp.slang", "g_tlas") == 0u);
	CHECK(*resolveComputeBinding("static_point_shadow_bake.comp.slang", "g_outPackedDepth") == 1u);
	CHECK(*resolveComputeBinding("static_point_shadow_bake.comp.slang", "staticPointShadowAtlas") == 82u);
	CHECK(*resolveComputeBinding("static_point_shadow_bake.comp.slang", "staticPointShadowSampler") == 83u);
	CHECK(*resolveComputeBinding("static_point_shadow_bake.comp.slang", "staticPointShadowMeta") == 84u);
	const auto rows = computeBindings("static_point_shadow_bake.comp.slang");
	const auto find = [&](std::string_view name) {
		for (const auto& b : rows)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(find("g_outPackedDepth").writable);
	CHECK(find("g_outPackedDepth").readable);
	CHECK_FALSE(find("g_tlas").writable);
	CHECK_FALSE(find("staticPointShadowAtlas").writable);
	CHECK_FALSE(find("staticPointShadowSampler").writable);
	CHECK_FALSE(find("staticPointShadowSampler").readable);
}

TEST_CASE("restir_spatial 的绑定面：15 条、号升序（12 空号已让给 metalrough）、**没有 sceneTaa(30)**") {
	// 存在理由（不是洁癖）：本段的设计主张是"**同帧**邻居 ⟹ 不重投影 ⟹ 不吃上一帧矩阵"。
	// 少一条输出 = 那条通道指到别的图的 storage 槽（画面照动、compile 照过、VVL 照静默）。
	//
	// 🔴 **这张表是"声明面"而不是"SPV 存活面"**：`import scene` 声明的 24/27/28/29/30/31/32/35/74
	//   等 ConstantBuffer 即使被死代码消除（`spirv-dis` 里只剩 sceneHeader=22），表里照列
	//   —— 所以**不能**在这里断言"没有 sceneTaa"（那是拿 SPV 的语义要求这张表，会红一条
	//   没有含义的错；先例 = temporal 节点体那条"未被引用即被死代码消除 ⟹ 不给它们烘 mapping"）。
	//   "本段不重投影"这条主张的机器落点在 `tests/test_restir_gi.cppm` 的源树契约
	//   （`readTaaPrevViewProj(` 与 `g_hist` 都必须不出现），不在这里。
	// 号写死而**不查生成物**：查它就是恒真断言（本项目「单一来源不承重、访问路径必须消费
	// 那个来源」那条反的形态）——这里判的是"shader 侧的号与我声明的一致"。
	const auto b = computeBindings("restir_spatial.comp.slang");
	REQUIRE(b.size() == 27);   // 16 条真资源 + 11 条 scene 声明 ConstantBuffer
	const std::array<std::pair<std::string_view, uint32_t>, 16> want{{
		{"g_depth", 0}, {"g_normal", 1},
		{"g_src0", 2}, {"g_src1", 3}, {"g_src2", 4}, {"g_srcMeta", 5},
		{"g_out0", 6}, {"g_out1", 7}, {"g_out2", 8}, {"g_outMeta", 9},
		{"g_tlas", 10}, {"g_albedo", 11},
		{"g_metalrough", 12},
		{"g_neighborOffsets", 13},
		{"g_position", 14},  // A3c：objectIndex 来源（gbuffer_position.w）
		{"sceneHeader", 22}}};
	for (unsigned i = 0; i < want.size(); ++i) {
		INFO("binding[" << i << "]=" << b[i].name << "@" << b[i].binding);
		CHECK(b[i].name == want[i].first);
		CHECK(b[i].binding == want[i].second);
	}
	const auto named = [&](std::string_view n) {
		return std::ranges::find(b, n, &RgComputeBinding::name);
	};
	// 🔴 反向半边（这条才是本段的判据）：本 shader **不许声明任何 `g_hist*`**。
	// 上面那 14 条是"我声明了什么"，这一条是"我**没有**声明什么"——跨帧输入一旦进来，
	// 本段"结构上不可能产生运动瞬态"这条论证就作废，而画面只会表现为"收敛快了一点"。
	for (const auto& e : b)
		CHECK(e.name.substr(0, 6) != "g_hist");
	// 读写方向：四条 out 是写、四条 src 是读（方向错 = 图侧 barrier 发射错，VVL 会响，
	// 但这里不跑 GPU 就能抓到）。ConstantBuffer（sceneHeader）两个都 false，不参与。
	for (std::string_view w : {"g_out0", "g_out1", "g_out2", "g_outMeta"}) {
		const auto it = named(w);
		REQUIRE(it != b.end());
		CHECK(it->writable);
	}
	for (std::string_view r : {"g_depth", "g_normal", "g_albedo", "g_metalrough",
	         "g_src0", "g_src1", "g_src2", "g_srcMeta", "g_neighborOffsets"}) {
		const auto it = named(r);
		REQUIRE(it != b.end());
		CHECK(it->readable);
		CHECK_FALSE(it->writable);  // 🔴 偏移表是**只读**的：写成可写 = 图侧会给它发一条
		// 不该有的 barrier，而它是节点体自有的常量 buffer、不在图里（VVL 报布局不符）。
	}
}

TEST_CASE("restir_resolve 的绑定面：22 条真资源 + scene 声明的 ConstantBuffer，normal/tlas/albedo/metalrough 是读") {
	// 第 5 刀：本枚从 7 条长到 10 条（+ g_normal=7 + g_tlas=8 + sceneHeader=22）。
	// 标准 BRDF final（2026-11-11）：再长到 12 条（+ g_albedo=9 + g_metalrough=10）——
	// final 侧要按接收点材质把 reservoir 里的入射辐亮度换成出射辐亮度。
	// 存在理由与 `restir_spatial` 那条同型：一条 compute pass 的绑定面由 shader 的
	// `[[vk::binding]]` 与节点体的映射表**两条独立的路**决定，这里钉的是 shader 那一侧的号。
	// 🔴 号写死而**不查生成物**：查它就是恒真断言（本项目「单一来源不承重、访问路径必须消费
	// 那个来源」那条反的形态）——这里判的是"shader 侧的号与我声明的一致"。
	// ⚠ **这张表是声明面而不是 SPV 存活面**：`import scene` 声明的 27/28/29/30/31/32/35/74 即使
	//   被死代码消除（`spirv-dis` 里只剩 sceneHeader=22），表里照列 ⟹ **不许**在这里断言
	//   "没有 sceneTaa"（那是拿 SPV 的语义要求这张表，会红一条没有含义的错）。
	//   "resolve 不吃跨帧矩阵"这条主张的机器落点在 `tests/test_restir_gi.cppm` 的源树契约。
	const auto b = computeBindings("restir_resolve.comp.slang");
	REQUIRE(b.size() == 33);   // 22 条真资源（含 final MIS 的 init 四张 + P1 的 hitdist
	                           // + P2a/P2b 的两张方差 + A3c g_position / MASK 重打三件套；
	                           // 透射/MASK 判定改读 g_instances 热字段后移除 g_colors(21)）
	                           // + 11 条 scene* ConstantBuffer + rtgiParams
	const std::array<std::pair<std::string_view, uint32_t>, 22> want{{
		{"g_depth", 0},
		{"g_reservoir0", 1}, {"g_reservoir1", 2}, {"g_reservoir2", 3},
		{"g_out", 4}, {"g_out2", 5},
		{"g_variance", 6},
		{"g_normal", 7},    // 第 5 刀：NEE 的 cosθ
		{"g_tlas", 8},      // 第 5 刀：NEE 的那一根阴影射线（与 trace/init 同一枚 TLAS）
		{"g_albedo", 9},    // 标准 BRDF final：接收点材质（出射 radiance 要用它，不能再让
		{"g_metalrough", 10},  //   消费者乘 albedo/π——两条路都乘 = 双乘 albedo）
		// 标准 final MIS 的 initial sample reservoir（本仓来源 = restir_init 的四张）。
		{"g_initial0", 11}, {"g_initial1", 12}, {"g_initial2", 13}, {"g_initialMeta", 14},
		// P1（真 hitDist）：第三条输出。**无条件声明** ⟹ 门关档它也在表里（节点体那时把它别名到
		// `rtgi_fixed` 的槽，靠 push 位 `outHitDist` 保证一次都不写）。这条存在的理由 = 它是
		// "resolve 是 hitDist 的写者"这件事在 shader 侧的唯一声明面（图侧那条边另有测试钉）。
		{"g_outHitDist", 15},
		// P2a（分通道档）：第四条输出 = 搬出 `g_out2` 的矩。**同上一条完全同形**（无条件声明
		// + 门关档别名到 `rtgi_fixed2` 的槽 + 靠 push 位 `splitTail` 一次都不写），所以这里也
		// **不**按门分叉：SPV 恒声明，mapping 恒覆盖。
		{"g_out3", 16},
		{"g_position", 17},   // A3c：objectIndex 来源
		// A3c：final visibility / NEE 的 MASK alpha-test 重打（与 init/烘焙同一批槽）。
		{"g_instances", 18}, {"g_masks", 19}, {"g_textures", 20},
		{"sceneHeader", 22}}};  // 第 5 刀：worldFromDepth 的 skyInvVP
	for (unsigned i = 0; i < want.size(); ++i) {
		INFO("binding[" << i << "]=" << b[i].name << "@" << b[i].binding);
		CHECK(b[i].name == want[i].first);
		CHECK(b[i].binding == want[i].second);
	}
	// 读写方向：两条 out 是写，其余是读。🔴 新加的两条**必须是纯读**——NEE 只采样法向、
	// 只追射线，写 G-buffer 或写 TLAS 都不是这一项该做的事（方向错 = 图侧 barrier 发射错）。
	for (std::string_view w : {"g_out", "g_out2", "g_outHitDist", "g_out3"}) {
		const auto it = std::ranges::find(b, w, &RgComputeBinding::name);
		REQUIRE(it != b.end());
		CHECK(it->writable);
	}
	for (std::string_view r : {"g_depth", "g_reservoir0", "g_reservoir1", "g_reservoir2",
	         "g_variance", "g_normal", "g_tlas", "g_albedo", "g_metalrough",
	         "g_initial0", "g_initial1", "g_initial2", "g_initialMeta",
	         "g_instances", "g_masks", "g_textures"}) {
		const auto it = std::ranges::find(b, r, &RgComputeBinding::name);
		REQUIRE(it != b.end());
		CHECK(it->readable);
		CHECK_FALSE(it->writable);
	}
	// ConstantBuffer（sceneHeader 那一族）两个方向都 false：它不是"读写一张图"，
	// 生成物那里就是 {false,false}，这里跟着钉一次（漂了说明反射的判别子动了）。
	for (const auto& e : b)
		if (e.name.substr(0, 5) == "scene") {
			// ⚠ 两条分开写：doctest 的 `CHECK_FALSE(a || b)` 直接静态断言"Expression Too Complex"
			CHECK_FALSE(e.readable);
			CHECK_FALSE(e.writable);
		}
}

TEST_CASE("restir_init 的绑定面：体场 rtgiGrid0..8 (36..44) 只读 + rtgiGridSampler(45) 进表") {
	// W-C3b：restir_init import rtgi_volume_field，命中面环境改读烘焙体场 F_k。
	// 期望值出处 = kdx/shaders/rtgi_volume_field.slang 的 `[[vk::binding(36..45)]]` 声明
	// （逐条打开 shader 读实参，不抄生成物）。9 枚 Texture3D 是只读；sampler 是 none（两个方向 false）。
	// 表里另有 64..72（同模块声明的自发光场）：本 pass 不调用 → SPIR-V DCE → 产品映射不烘，
	// 但反射表是**声明面**（同 `import scene` 的 28..32 先例），所以总数 = 旧 28 + 19。
	const auto b = computeBindings("restir_init.comp.slang");
	// 52 → 53：lights.slang 新增 binding 81 `diTileLightBuffer`（Tiled 光源剔除列表，
	// docs/raster_di_plan.md 阶段 1 批 1B-1），import lights 的声明面多一条。
	REQUIRE(b.size() == 53);
	for (uint32_t i = 0; i < 9; ++i) {
		const std::string name = "rtgiGrid" + std::to_string(i);
		const auto it = std::ranges::find(b, name, &RgComputeBinding::name);
		REQUIRE_MESSAGE(it != b.end(), "restir_init 缺体场 binding 名：" << name);
		INFO("binding=" << name);
		CHECK(it->binding == 36u + i);
		CHECK(it->readable);
		CHECK_FALSE(it->writable);
	}
	const auto sampler = std::ranges::find(b, "rtgiGridSampler", &RgComputeBinding::name);
	REQUIRE(sampler != b.end());
	CHECK(sampler->binding == 45u);
	CHECK_FALSE(sampler->writable);
	CHECK_FALSE(sampler->readable);
	// 回落路径的两条输入（灯数组 + 未遮挡天空 SH）仍在声明面，且号不变（旧路径不走丢）。
	CHECK(resolveComputeBinding("restir_init.comp.slang", "lightArray") == 24u);
	CHECK(resolveComputeBinding("restir_init.comp.slang", "sceneIrradiance") == 27u);
	CHECK(resolveComputeBinding("restir_init.comp.slang", "rtgiParams") == 35u);
}

TEST_CASE("rtgi_probe_grid 的湿面参数 binding：g_wet 在 17、只读 StructuredBuffer") {
	// A3c 收尾：烘焙命中面湿面调制参数快照（`RtgiProbeGridWet`，schema 生成物 48B）。
	// 期望值出处 = kdx/shaders/rtgi_hit_path.slang 的 `[[vk::binding(17)]]` 声明（C2c-1 随
	// 共享命中路径搬出；`rtgi_probe_grid.comp.slang` import 它带入同一张绑定表）。
	// 为什么不进 push：`RtgiProbeGridPush` 现 124B（Vulkan 最小上限 128B，test_compute_push_layout 钉）。
	CHECK(resolveComputeBinding("rtgi_probe_grid.comp.slang", "g_wet") == 17u);
	const auto b = computeBindings("rtgi_probe_grid.comp.slang");
	const auto it = std::ranges::find(b, std::string_view{"g_wet"}, &RgComputeBinding::name);
	REQUIRE(it != b.end());
	CHECK(it->binding == 17u);
	CHECK(it->readable);
	CHECK_FALSE(it->writable);
}

TEST_CASE("compute sampler 槽解析：water 的 envSamplerL → binding 5，错名/重复可归因") {
	// 水面 E3（2026-12-19）：反射采样预滤波环境 cubemap 需要独立 sampler heap 映射。
	// 名字 → 号仍走 compute binding 接口表；槽号由调用方给，解析只负责校验名字并绑定号。
	const std::vector<std::pair<std::string_view, HeapSamplerSlot>> named{
		{"envSamplerL", HeapSamplerSlot{17}}};
	const auto resolved = resolveComputeSamplerBindings("generated_shaders/water.comp.spv", named);
	REQUIRE(resolved.size() == 1);
	CHECK(resolved[0].first == 5);
	CHECK(resolved[0].second.slot == 17);
	// 水面引用的资源/cubemap/SSR/灯绑定号钉一次（改 shader 契约必须同步 C++ 调用点语义）。
	CHECK(resolveComputeBinding("water.comp.slang", "envMapL") == 4u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneSsr") == 31u);
	CHECK(resolveComputeBinding("water.comp.slang", "lightArray") == 24u);
	// C3d：水面镜面场查询（specular_field.slang 经 pbr/直接 import 带入）绑定 75..80。
	CHECK(resolveComputeBinding("water.comp.slang", "sceneSpecularAtlas") == 75u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneSpecularSampler") == 76u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneFieldHeader") == 77u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneFieldProbes") == 78u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneFieldFallback") == 79u);
	CHECK(resolveComputeBinding("water.comp.slang", "sceneSpecularAtlas1") == 80u);
	CHECK(resolveComputeBinding("water.comp.slang", "rtgiParams") == 35u);

	const auto messageOf = [](const std::vector<std::pair<std::string_view, HeapSamplerSlot>>& names) {
		try {
			(void)resolveComputeSamplerBindings("generated_shaders/water.comp.spv", names);
			return std::string{};
		} catch (const std::runtime_error& e) {
			return std::string{e.what()};
		}
	};
	const auto wrong = messageOf({{"envSamplerX", HeapSamplerSlot{1}}});
	REQUIRE_FALSE(wrong.empty());
	CHECK(wrong.find("envSamplerX") != std::string::npos);
	CHECK(wrong.find("envSamplerL(5)") != std::string::npos);
	const auto twice = messageOf({{"envSamplerL", HeapSamplerSlot{1}},
		{"envSamplerL", HeapSamplerSlot{2}}});
	REQUIRE_FALSE(twice.empty());
	CHECK(twice.find("传了两次") != std::string::npos);
}

TEST_CASE("computeShaderKey：spvPath → 接口表键（basename + .spv 换 .slang）") {
	CHECK(computeShaderKey("generated_shaders/izb_create.comp.spv") == "izb_create.comp.slang");
	CHECK(computeShaderKey("izb_prime.comp.spv") == "izb_prime.comp.slang");
	CHECK(computeShaderKey("build/kdx/generated_shaders/cull.comp.spv") == "cull.comp.slang");
	// 不以 .spv 结尾时**不猜**：照拼，键查不到 → 调用方抛"不在表里"并原样点名（可归因）
	CHECK(computeShaderKey("weird.spv.txt") == "weird.spv.txt.slang");
}

TEST_CASE("三类报错各自可归因（resolveComputeBindings 无设备可测）") {
	const std::vector<std::pair<std::string_view, HeapSlot>> oneHead{
		{"head", HeapSlot{7}}};

	// ── 正向：解析结果 = (号, 槽) 且顺序 = 调用点给的顺序 ──
	const std::vector<std::pair<std::string_view, HeapSlot>> named{
		{"nodes", HeapSlot{11}}, {"head", HeapSlot{5}}};
	const auto resolved = resolveComputeBindings("generated_shaders/izb_create.comp.spv", named);
	REQUIRE(resolved.size() == 2);
	CHECK(resolved[0].first == 1);  // nodes → 1
	CHECK(resolved[0].second.slot == 11);
	CHECK(resolved[1].first == 0);  // head → 0
	CHECK(resolved[1].second.slot == 5);

	// ── ① shader 不在表里：消息点名 shader + 列出表里有哪些 shader ──
	const auto msg1 = throwMessage("generated_shaders/nope.comp.spv", oneHead);
	REQUIRE_FALSE(msg1.empty());
	CHECK(contains(msg1, "nope.comp.slang"));        // 推导出的键原样出现
	CHECK(contains(msg1, "izb_create.comp.slang"));  // 合法 shader 清单
	CHECK(contains(msg1, "不在 compute binding 接口表里"));

	// ── ② 名字不在该 shader 里：点名 shader + 错名 + 该 shader 全部合法名（带号）──
	const std::vector<std::pair<std::string_view, HeapSlot>> wrongName{
		{"headX", HeapSlot{7}}};
	const auto msg2 = throwMessage("generated_shaders/izb_create.comp.spv", wrongName);
	REQUIRE_FALSE(msg2.empty());
	CHECK(contains(msg2, "izb_create.comp.slang"));
	CHECK(contains(msg2, "headX"));
	CHECK(contains(msg2, "head(0)"));      // 合法名清单带号 = 不用再去开 shader
	CHECK(contains(msg2, "nodes(1)"));
	CHECK(contains(msg2, "depthTex(2)"));
	// 反向的一半：别的 shader 的合法名不该出现在本 shader 的清单里
	CHECK_FALSE(contains(msg2, "primed(3)"));
	// ── ③ 同一个名字传两次：点名 shader + 名字 + 两个堆槽 ──
	const std::vector<std::pair<std::string_view, HeapSlot>> twice{
		{"head", HeapSlot{5}}, {"head", HeapSlot{9}}};
	const auto msg3 = throwMessage("generated_shaders/izb_create.comp.spv", twice);
	REQUIRE_FALSE(msg3.empty());
	CHECK(contains(msg3, "izb_create.comp.slang"));
	CHECK(contains(msg3, "head"));
	CHECK(contains(msg3, "传了两次"));
	CHECK(contains(msg3, " 5 "));
	CHECK(contains(msg3, "9"));
	// 三条消息两两不同 = 三类错误可从日志一眼分开（可归因的最低要求）
	CHECK(msg1 != msg2);
	CHECK(msg2 != msg3);
	CHECK(msg1 != msg3);
}

// ═══════════════════════════════════════════════════════════════════════════
// B′（RTGI 去噪尾的粗糙度感知法向门 = **按臂出编译期产物**）在本文件里的三组判点。
//
// ## 背景（一句话）
// `rtgi_atrous` / `rtgi_upsample` 各有**两枚 SPV**（同一份 `.slang`，2026-11-22 起由
// `kdx_shader_specialize` 的 `-specialize <策略类型>` 出，产物名沿用旧宏名后缀 =
// `_KDX_NORMAL_ROUGH_OFF` 的那枚 = 门关 / legacy 两枚逐位截图锚吃的产物）。节点体按
// `splitTail` 选一枚。为什么不能用运行时门（第一版的形态，实测漏出 38 / 43 个 1-LSB 像素）→
// `kdx/shaders/rtgi_atrous_kernel.slang` 文件头「为什么必须按臂出两份编译产物」。
//
// ## 本文件测哪三面（都不碰设备 ⟹ `just test` 里跑）
//  ① **键**：变体名必须落回主源的表项（否则启动即抛"shader 不在接口表里"）。
//  ② **少映射**：`resolveComputeBindings` 只咬"映射了表里没有的名字"，**反向不响**。
//     ⚠ 2026-11-22 起这**不再是**两臂的形态（`g_metalrough` 恒声明 + 恒烘）——它留着是因为
//     `g_len` 那类"SPV 声明了、图里没有 ⟹ 别名一个槽"的臂仍需这条性质，且将来有人"顺手"加
//     "表里有而未映射就报错"的校验会静默改掉它（那条校验本身没有真判据：SPV 声明了却不映射 =
//     VVL 在启动时炸，比表侧断言更近）。
//  ③ **产物面**：两枚产物的**声明集**（必须相同 = 接口不随臂变，泛型的前提）与**除法数**
//     关系（OFF 少一枚 = σ 仍是编译期常量）。这一组读的是 `just build` 的产物
//     （`KDX_ENGINE_SHADER_DIR`），所以缺文件 = **FAIL 不 SKIP**（跳过会被读成"产物对过账"）。
//
// ## 🔴 变异红线声明（哪个变异让我红）
//   · 节点体选路写死交付枚 → ③ 的存在性 REQUIRE 不红，红的是截图锚 + `test_restir_gi`
//     的源树锚；本文件的 ③ 钉的是"两枚产物各长什么样"，写死选路不改变产物。
//   · 把 OFF 臂的 σ 换成运行时表达式（= 退回第一版）→ **③ 的除法数关系当场红**
//     （OFF 的 OpFDiv 从 3 变 4，与交付枚相等）。这是本组用例的主要靶。
//   · 交付臂的 `g_metalrough` 声明改名/挪号 → ①②与上面「rtgi_atrous 的 binding 名→号」一起红。
//   · 两臂声明面重新分叉（把 OFF 臂的 `g_metalrough` 又拿掉）→ **③ 的"声明集相同"当场红**。
//   · 拿掉 `kdx_shader_specialize` 那两行（不再产 OFF 枚）→ ③ 的存在性 REQUIRE 红（文件没了）。
//   · 变体后缀规则坏掉（`_<后缀>` 不再被切）→ ① 红 + 门关/legacy 两档启动即抛。
// ═══════════════════════════════════════════════════════════════════════════

namespace {

/**
 * 读一枚 SPV 产物（整读成 word 流）。**不**复用 `loadShaderSpv`：那条走的是**运行期相对 CWD**
 * 的路径口径（引擎在 build/kdx 下跑），本用例要的是"构建目录里那枚文件"，用测试侧的绝对路径
 * 宏拼出来最直白；复用会把"读哪份产物"这件事藏进被测机制里。
 */
std::vector<uint32_t> readSpvWords(const std::string& path) {
	std::error_code ec;
	const auto bytes = std::filesystem::file_size(path, ec);
	if (ec || bytes % sizeof(uint32_t) != 0)
		return {};
	std::vector<uint32_t> words(bytes / sizeof(uint32_t));
	Knodax::file_io::Reader in{path};
	if (!in.readExact(std::as_writable_bytes(std::span{words})))
		return {};
	return words;
}

/** SPIR-V 逐指令走一遍，对每条指令调用 f(opcode, 指令首字指针)；f 返回 false = 提前停。魔数不对/截断 = false。 */
template <class F>
bool forEachSpvInstruction(const std::vector<uint32_t>& spv, F&& f) {
	if (spv.size() < 5 || spv[0] != 0x07230203u)
		return false;
	std::size_t i = 5;  // 头 = magic / version / generator / bound / schema
	while (i < spv.size()) {
		const uint32_t word = spv[i];
		const auto wc = static_cast<std::size_t>(word >> 16);
		if (wc == 0 || i + wc > spv.size())
			return false;  // 截断 / 坏字流：宁可可归因地失败，不许半路读出假数
		if (!f(static_cast<uint16_t>(word & 0xFFFFu), &spv[i]))
			return false;
		i += wc;
	}
	return true;
}

/// 对一枚 SPV 的**全部字节**算 FNV-1a 64（offset basis 0xcbf29ce484222325、prime 1099511628211）。
/// 读入不重排字序 ⟹ 与直接扫文件原始字节等价；重录常量用同式的 stdlib 脚本（或本文件失败
/// 消息里打出来的实际值）。
/// 只当"哪怕动了一个字节"的**探测器**，不当密码学主张。
/// 🔴 为什么要有它（原判据的洞，2026-11-20 变异 M11 实测）：本用例原本只判"声明集 ⊆"与
///   "除法数差一枚"这两件**关系**性质。把门关臂里 `rtgiAtrousEdgeWeight` 那条常量式的 `2.0`
///   改成 `2.0001` ⟹ 声明集不变、除法数不变 ⟹ 原判据**全绿**，而那枚 OFF 产物的 sha256 从
///   `63c6092080fe` 漂到 `7e3ed4834694`（门关 / legacy 两枚逐位截图锚当场红）。也就是说
///   同一件事原来只能靠 5 分钟一轮的 GPU 截图发现，钉住字节之后在 `just test` 里毫秒级红。
uint64_t fnv1a64Bytes(const std::vector<uint32_t>& words) {
	uint64_t h = 14695981039346656037ull;
	for (const uint32_t w : words) {
		for (int byte = 0; byte < 4; ++byte) {
			h ^= (w >> (byte * 8)) & 0xFFu;
			h *= 1099511628211ull;
		}
	}
	return h;
}

/// OpFDiv 的 opcode = **136**。数一条指令流里的**真除法**。
/// 🔴 号不是抄注释抄来的：2026-11-20 实测这一版判据**原本是坏的** —— 它写的是 42，而 42 =
///   `OpConstantFalse`（本仓产物里 0 条），于是 `countSpvFDiv` 恒 0、下面的
///   `REQUIRE(onDiv > 0)` 直接红（跑法：`./build/tests/kdx_tests -tc="B′ 产物面*"`）。
///   136 这个数取自 `<spirv/unified1/spirv.hpp>`（本机 /usr/include），并且**用 `spirv-dis`
///   对同一枚产物反查过指令名与条数**（atrous OFF 3 条 / ON 4 条、upsample OFF 5 条 / ON 6 条）。
///   ⚠ 判据工具自己不核数，就会把"读不出来"当成"没有"——本仓「判据工具自检」那条纪律的又一例。
int countSpvFDiv(const std::vector<uint32_t>& spv) {
	int n = 0;
	const bool ok = forEachSpvInstruction(spv, [&](uint16_t op, const uint32_t*) {
		if (op == 136)
			++n;
		return true;
	});
	return ok ? n : -1;
}

}  // namespace

TEST_CASE("computeShaderKey 认得 kdx_shader_defined 的变体后缀（B′ 两臂共用同一份源文件表项）") {
	// 正向：B′ 的两枚 OFF 产物名 → 主源键（表只按源文件建，反射那趟不带任何 -D）。
	CHECK(computeShaderKey("generated_shaders/rtgi_atrous.comp_KDX_NORMAL_ROUGH_OFF.spv")
		== "rtgi_atrous.comp.slang");
	CHECK(computeShaderKey("build/kdx/generated_shaders/rtgi_upsample.comp_KDX_NORMAL_ROUGH_OFF.spv")
		== "rtgi_upsample.comp.slang");
	// 别的既有变体命名同源（light.frag 的 IZB / meshlet 的 DEBUG_OFFSET）：图形管线侧不查这张表，
	// 但**命名约定是同一套**，规则必须一起吃下它们（否则将来谁给 compute 出变体就踩坑）。
	CHECK(computeShaderKey("generated_shaders/light.frag_IZB_CONSUME.spv") == "light.frag.slang");
	CHECK(computeShaderKey("generated_shaders/meshlet.mesh_MESHLET_DEBUG_OFFSET.spv")
		== "meshlet.mesh.slang");
	// 🔴 反向半边（规则的边界）：**stem 里的下划线不许被切**——它们在最后一个 `.` 之前。
	//   这条不钉住的话，"切后缀"很容易被人写成"切第一个 `_`"，那会把
	//   `rtgi_denoise_temporal` 切成 `rtgi`（查不到表 = 启动炸）而 `shadow_meshlet.mesh` 切错方向。
	CHECK(computeShaderKey("generated_shaders/rtgi_denoise_temporal.comp.spv")
		== "rtgi_denoise_temporal.comp.slang");
	CHECK(computeShaderKey("generated_shaders/shadow_meshlet.mesh.spv")
		== "shadow_meshlet.mesh.slang");
	// 段首就是 `_` = stage 被切空 ⟹ **不切**，照原样交给"不在表里"那条报错去点名（可归因）。
	// 🔴 2026-11-20 实测这条原本写错了形态：它给的是 `rtgi_atrous.comp_.spv`（`_` 在**串尾**、
	//   stage 段整个不存在），那不是"段首就是 `_`"，实现把它折回主源名 `rtgi_atrous.comp.slang`
	//   （`under > dot + 1` 为真 → 切掉空 stage）。真形态是 `_` **紧跟点号**：
	CHECK(computeShaderKey("generated_shaders/rtgi_atrous._OFF.spv") == "rtgi_atrous._OFF.slang");
	// 顺手把上面那个"串尾空 stage"的实际行为也钉住（它不在生产路径上：登记名总是带 DEFINE 段；
	// 但它是 `resize(under)` 的边界，将来改这段规则时得知道自己动了它）。
	CHECK(computeShaderKey("generated_shaders/rtgi_atrous.comp_.spv") == "rtgi_atrous.comp.slang");
	// 表里真的有这两枚主源（变体名查的就是这两枚）：键对了但表里没有 = 依然启动炸，先钉住表。
	CHECK(resolveComputeBinding("rtgi_atrous.comp.slang", "g_metalrough").has_value());
	CHECK(resolveComputeBinding("rtgi_upsample.comp.slang", "g_metalrough").has_value());
}

TEST_CASE("少映射不咬：只烘本枚 SPV 声明的一个子集必须正常返回（resolver 的性质）") {
	// 同一份接口表下，烘一个**子集**必须正常返回（`g_len` 那条"声明了但图里没有 ⟹ 别名"的臂靠
	// 这条性质活着；2026-11-22 起两臂都烘 metalrough，所以它不再是 B′ 的形态前提）。
	// 反过来（名字不在表里）仍要抛。
	const std::vector<std::pair<std::string_view, HeapSlot>> offArmAtrous{
		{"g_m1", HeapSlot{1}}, {"g_m2", HeapSlot{2}}, {"g_depth", HeapSlot{3}},
		{"g_normal", HeapSlot{4}}, {"g_prev", HeapSlot{5}}, {"g_out", HeapSlot{6}},
		{"g_len", HeapSlot{7}}};
	// 键 = OFF 变体名（走的是上一条那条规则）
	const auto resolved = resolveComputeBindings(
		"generated_shaders/rtgi_atrous.comp_KDX_NORMAL_ROUGH_OFF.spv", offArmAtrous);
	REQUIRE(resolved.size() == 7);
	CHECK(resolved[6].first == 6);  // g_len → 号 6（查的是表，不是手抄）
	// 交付臂多烘一条也必须解析得到 7（同一张表、同一个名字）
	const std::vector<std::pair<std::string_view, HeapSlot>> deliveryArm{
		{"g_metalrough", HeapSlot{8}}};
	const auto extra = resolveComputeBindings("generated_shaders/rtgi_atrous.comp.spv", deliveryArm);
	REQUIRE(extra.size() == 1);
	CHECK(extra[0].first == 7);
	// 对照：烘一个表里没有的名字仍然抛（"少烘安全 / 多烘可归因"这条纪律没被放宽）
	const std::vector<std::pair<std::string_view, HeapSlot>> bogus{
		{"g_metalrough2", HeapSlot{9}}};
	CHECK_FALSE(throwMessage("generated_shaders/rtgi_atrous.comp_KDX_NORMAL_ROUGH_OFF.spv", bogus)
		.empty());
}

TEST_CASE("B′ 产物面：两枚 SPV 的声明集与除法数关系（读 just build 的产物，无设备）") {
	// 🔴 缺产物 = FAIL，不 SKIP（本文件其余用例不需要产物，所以这里必须自己说清楚前置）。
	const std::string dir = KDX_ENGINE_SHADER_DIR;
	// 第三/四列 = 门关臂产物的已核字节指纹（Linux 同时接受两版已核编译器：slangc 2026.16
	// 与 2026.22.1；Windows：Vulkan SDK 1.4.357.0 自带 slangc 2026.13.1 实测，第四列 0 表示
	// 无第二已知值）。**字节指纹绑编译器版本**、跨版本不可比；任何第三值都 FAIL。重录口径
	// 见 `fnv1a64Bytes` 的注释。**加/换值的前提**：先证明新产物与上一版的**指令流逐条相同**
	// （2026-11-22 那次换泛型特化：体差只有两处 `gl_GlobalInvocationID` 的 load 被 CSE 掉，
	// 算术一条没动），再复核两枚逐位截图锚。
	//
	// 2026-12-31 系统 slang 2026.22.1（Linux 默认系统优先后）与 2026.16 FetchContent 回退
	// 两版并存的读数：
	//   2026.16 FNV：atrous 0x4404eec140d9a202 / upsample 0xc93db4aead953fc3；
	//   2026.22.1 FNV：atrous 0x662914e161c9f57b / upsample 0x7b40034b4239c165。
	//   `spirv-dis` 操作码直方图对账：两枚的算术/类型/控制流 opcode 计数**逐项相同**
	//   （OpFDiv 3 / 5、OpSelectionMerge 11 / 15 等），唯一差异是 2026.22.1 把部分
	//   函数局部量提升为 SSA：OpVariable/OpStore/OpLoad 减少并多出 OpPhi
	//   （atrous 18→11 var / 18→4 store / 41→28 load / +9 phi；upsample 17→8 / 22→4 /
	//   42→24 / +11 phi）。无前向数值改动；`just gates` 的 rtgi-gate-on 画面基线复核通过。
	struct PassRow {
		std::string_view stem;
		uint32_t extraBinding;  // 交付态多声明的 binding = g_metalrough
		uint32_t extraFDiv;     // 交付态比 OFF 多几次 OpFDiv（atrous: σ_eff 1 + 相对深度 3；upsample: σ_eff 1）
		uint64_t offBytesFnv;     // 门关臂那枚 SPV 的字节指纹（版本 A）
		uint64_t offBytesFnvAlt;  // 第二版已核指纹（Linux 2026.22.1；0 = 无第二版）
	};
#if defined(_WIN32)
	const PassRow passes[] = {
		{"rtgi_atrous", 7u, 4u, 0x8a2a8e51d4c46581ull, 0ull},
		{"rtgi_upsample", 4u, 1u, 0x6c60a84deede096full, 0ull}};
#else
	const PassRow passes[] = {
		{"rtgi_atrous", 7u, 4u, 0x4404eec140d9a202ull, 0x662914e161c9f57bull},
		{"rtgi_upsample", 4u, 1u, 0xc93db4aead953fc3ull, 0x7b40034b4239c165ull}};
#endif
	for (const auto& [stem, extraBinding, extraFDiv, offBytesFnv, offBytesFnvAlt] : passes) {
		const std::string delivery = dir + "/" + std::string{stem} + ".comp.spv";
		const std::string offArm = dir + "/" + std::string{stem}
			+ ".comp_KDX_NORMAL_ROUGH_OFF.spv";
		const auto onSpv = readSpvWords(delivery);
		const auto offSpv = readSpvWords(offArm);
		REQUIRE_MESSAGE(!onSpv.empty(), "读不到交付态产物 " << delivery << "（先 just build）");
		REQUIRE_MESSAGE(!offSpv.empty(), "读不到 OFF 态产物 " << offArm
			<< "（先 just build；这枚是门关 / legacy 两枚逐位锚吃的那份，没了它们就没有逐位保证）");
		// ── ⓪ 门关臂产物的字节指纹：逐位那一档的产物字节必须钉死（只接受两版已核值）──
		//    显式记录前提：换泛型特化那次实测"指令流逐条相同"，字节变的是接口与 load 顺序。
		const uint64_t actualFnv = fnv1a64Bytes(offSpv);
		const bool fnvMatches = actualFnv == offBytesFnv
			|| (offBytesFnvAlt != 0ull && actualFnv == offBytesFnvAlt);
		CHECK_MESSAGE(fnvMatches, stem
			<< " 的门关臂产物字节变了（实际 0x" << std::hex << actualFnv << std::dec
			<< "，期望已核指纹 0x" << std::hex << offBytesFnv
			<< "（第二已核指纹 0x" << offBytesFnvAlt << "）" << std::dec
			<< "）。这一枚是门关 / legacy 两枚逐位截图锚吃的产物，动一个字节那两枚锚就红；"
			   "先查是不是有人往 `EdgeStopBaseline` 的那两个实现体里改了东西（数值也算）");
		// ── ① 交付臂必须声明那条粗糙度图；OFF 臂**允许**没有它（Slang 对未使用的全局资源做 DCE）──
		// 🔴 2026-11-22 实测：泛型特化版里 OFF 臂的 `g_metalrough` 声明被整条 DCE 掉（源码恒声明、
		//    反射表恒含它，但那份 SPV 的接口里没有）。这不是分叉：节点体现**无条件**烘 mapping
		//    （layout 来自反射表），OFF 臂不读它 ⟹ 多烘一条无害；而"靠 DCE 才不读"这件事绝不
		//    能反过来依赖（少烘一条、DCE 一旦不生效 = 启动期读未绑定描述符）。
		const auto on = spvDeclaredBindings(onSpv);
		const auto off = spvDeclaredBindings(offSpv);
		REQUIRE(on.has_value());
		REQUIRE(off.has_value());
		CHECK_MESSAGE(on->contains(extraBinding),
			stem << " 的交付态没声明 binding " << extraBinding << "（g_metalrough 被删 = 粗糙度感知失效）");
		for (const uint32_t b : *off)
			CHECK_MESSAGE(on->contains(b), stem << " 的 OFF 态声明了交付态没有的 binding " << b
				<< "（两臂的声明面必须同向；OFF ⊆ 交付是 DCE 意义上唯一可能的关系）");
		// ── ② 除法数：交付态比 OFF 多 `extraFDiv` 次真除法 ──
		// 实测（2026-11-20，本机 RADV STRIX_HALO，slangc 2026.16 产物）：atrous 3 ↔ 7
		// （σ_eff 1 + 相对深度 3）、upsample 5 ↔ 6（σ_eff 1；它不吃本核的相对深度）。
		// 钉的是**关系**而不是绝对数（改 σ / σ_rel 的数值不动关系；只有"运行时值"渗进 OFF 支
		// 或相对深度代理没接上才会动它）。
		const int onDiv = countSpvFDiv(onSpv);
		const int offDiv = countSpvFDiv(offSpv);
		// 🔴 两条分开写：doctest 对 `a && b` 直接静态断言"Expression Too Complex"（本文件
		//   另一处也写过这条坑），而这条本身就是"判据工具自检"的阳性锚点。
		REQUIRE_MESSAGE(onDiv > 0, stem << " 的交付态 OpFDiv 计数 ≤ 0（=" << onDiv
			<< "）：计数坏在**判据自己身上**，下面的关系断言会在假数上恒真");
		REQUIRE_MESSAGE(offDiv > 0, stem << " 的 OFF 态 OpFDiv 计数 ≤ 0（=" << offDiv
			<< "）：同上，阳性锚点先过");
		CHECK_MESSAGE(offDiv + int(extraFDiv) == onDiv, stem << " 的两态除法数不是『交付态恰多 "
			<< extraFDiv << " 次』：OFF=" << offDiv << " / 交付=" << onDiv
			<< " —— 差 = σ_eff 那一处 `/(2σ²)`"
			<< (std::string_view{stem} == "rtgi_atrous" ? " + 相对深度代理 3 次（两个 1/max + 一个 /max）" : "（upsample 不吃相对深度核）")
			<< "。**OFF 变多 = 运行时值渗进逐位档**（门关 38 / legacy 43 个 1-LSB 像素那笔账的原点）；"
		       "变少 = 交付态的粗糙度感知或相对深度代理没接上，画质判据那半白做");
	}
}


TEST_CASE("C2c 镜面探针 shader 绑定面：共享命中模式 + raw/box/prefilter 关键号") {
	const auto probe = computeBindings("rtgi_specular_probe.comp.slang");
	auto findProbe = [&](std::string_view name) {
		for (const auto& b : probe)
			if (b.name == name)
				return b;
		return RgComputeBinding{.name = "", .binding = 0, .writable = false, .readable = false};
	};
	CHECK(findProbe("g_specularAtlas").binding == 18u);
	CHECK(findProbe("g_specularAtlas").writable);
	CHECK(findProbe("g_probeFlags").binding == 19u);
	CHECK(findProbe("g_probeFlags").writable);
	CHECK(findProbe("g_probes").binding == 20u);
	CHECK_FALSE(findProbe("g_probes").writable);
	CHECK(findProbe("g_probeFlags").readable);
	if (probe.size() == 36u) {
		for (uint32_t i = 0; i < 9u; ++i)
			CHECK(findProbe(std::string("g_fieldGrid") + std::to_string(i)).binding == 36u + i);
		CHECK(findProbe("g_fieldSampler").binding == 45u);
	}
	for (uint32_t i = 0; i < 3u; ++i) {
		const auto b = computeBindings(i == 0u ? "rtgi_specular_box.comp.slang"
			: i == 1u ? "rtgi_specular_prefilter.comp.slang" : "");
		if (!b.empty())
			REQUIRE(b.size() == 3u);
	}
	CHECK(resolveComputeBinding("rtgi_specular_box.comp.slang", "g_boxSrc") == 0u);
	CHECK(resolveComputeBinding("rtgi_specular_box.comp.slang", "g_boxDst") == 1u);
	CHECK(resolveComputeBinding("rtgi_specular_box.comp.slang", "g_boxSampler") == 2u);
	CHECK(resolveComputeBinding("rtgi_specular_prefilter.comp.slang", "g_prefilterSrc") == 0u);
	CHECK(resolveComputeBinding("rtgi_specular_prefilter.comp.slang", "g_prefilterDst") == 1u);
	CHECK(resolveComputeBinding("rtgi_specular_prefilter.comp.slang", "g_prefilterSampler") == 2u);
}

}  // namespace Knodax
