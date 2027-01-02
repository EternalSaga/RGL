module;
#include <doctest/doctest.h>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 训练 compute binding 接口表（kdx/generated/training_compute_bindings_generated.cppm）与
// 运行时 extraTables 查表路径的回归（Stage 6，债-242）。
//
// ## 为什么单独成文件（拆的判据 = 归属）
//
// Stage 6 把训练 14 枚 compute shader 的 binding 名→号表按归属拆到 kdxsub_training 的
// training_compute_bindings_generated（唯一符号前缀 TrainingCompute）；基础表
// compute_bindings_generated 不再含训练条目，但 `shader.cppm` 的 resolve* / makeMappedCompute
// 通过末尾可选参数 extraTables 显式接收训练表（基础表 → extraTables 按表序查）。
// 本文件钉两面：① 训练表内容（期望值出处 = 训练 .comp.slang 源码的 [[vk::binding(N)]]，
// 不抄生成物）；② extraTables 查表行为的正反锚（无 extra 报 unknown / 带 extra 通过）。
//
// ## 变异红线声明（哪个变异让我红）
//   ① shader 改训练 binding 号但不重新 just reflect → reflection_check SHA1 守卫 FATAL；
//   ② 改号并 reflect → 下面逐条 binding 断言红；
//   ③ 从 KDX_TRAINING_COMPUTE_SHADERS 摘掉训练 shader → 覆盖锚点 14 枚红；
//   ④ extraTables 查表接错（始终只看基础表）→ 带 extra 的解析用例红；无 extra 用例反而全绿
//      ——所以两组必须成对保留。
//
// 本文件为 ON 专属（tests/CMakeLists.txt 按 test_training_ 前缀在 OFF 排除）。
export module test_training_compute_bindings;

import kdxstd;
import training_compute_bindings_generated;
import shader;  // resolveComputeBinding / resolveComputeBindings（纯函数；extraTables 参数）

namespace Knodax {

namespace {

/// 子串包含判定（报错消息断言用）。不复用任何被测机制。
bool contains(const std::string& haystack, std::string_view needle) {
	return haystack.find(needle) != std::string::npos;
}

/// 跑一次解析并取异常消息；**没抛返回空串**——调用方必须先 REQUIRE 非空再判内容（防假绿）。
std::string throwMessage(const std::string& spvPath,
	std::span<const std::pair<std::string_view, HeapSlot>> named,
	std::span<const RgComputeShaderBindings> extraTables = {}) {
	try {
		(void)resolveComputeBindings(spvPath, named, extraTables);
		return {};
	} catch (const std::runtime_error& e) {
		return e.what();
	}
}

}  // namespace

TEST_CASE("训练表覆盖锚点：恰好 14 枚训练 shader，逐枚非空、按名升序、binding 号升序") {
	const auto shaders = trainingComputeShaderNames();
	REQUIRE_FALSE(shaders.empty());
	REQUIRE(shaders.size() == 14u);
	for (unsigned i = 0; i < shaders.size(); ++i) {
		INFO("training shader[" << i << "]=" << shaders[i]);
		CHECK(shaders[i].starts_with("training_"));
		CHECK(shaders[i].ends_with(".comp.slang"));
		CHECK(shaders[i].find('/') == std::string_view::npos);
		if (i > 0)
			CHECK(shaders[i - 1] < shaders[i]);
		const auto bindings = trainingComputeBindings(shaders[i]);
		REQUIRE_FALSE(bindings.empty());
		for (unsigned j = 0; j < bindings.size(); ++j) {
			CHECK_FALSE(bindings[j].name.empty());
			CHECK(bindings[j].name != "push");
			if (j > 0) {
				CHECK(bindings[j - 1].binding < bindings[j].binding);
				CHECK(bindings[j - 1].name != bindings[j].name);
			}
		}
	}
	// 表里必须认得两条代表性训练 pass（摘掉/改名 = 调用点启动即抛）。
	std::string joined;
	for (const auto& s : shaders) {
		joined += s;
		joined += ' ';
	}
	CHECK(contains(joined, "training_gt_upload.comp.slang"));
	CHECK(contains(joined, "training_temporal_prev_out_finalize.comp.slang"));
}

TEST_CASE("training_temporal_prev_out_{clear,adjoint,finalize} 的 binding 名→号（切片 3a）") {
	// 出处 = kdx/shaders/training_temporal_prev_out_{clear,adjoint,finalize}.comp.slang。
	// clear：g_accum @0；adjoint：diff/velocity/readout @0..2 + g_accum @3；
	// finalize：g_accum @0 + g_lossReadout @1 + g_dgrad @2。
	const auto rows = trainingComputeBindingTableRows();
	CHECK(*resolveComputeBinding("training_temporal_prev_out_clear.comp.slang", "g_accum", rows) == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_temporalDiff", rows) == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_velocity", rows) == 1u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_lossReadout", rows) == 2u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_adjoint.comp.slang", "g_accum", rows) == 3u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_accum", rows) == 0u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_lossReadout", rows) == 1u);
	CHECK(*resolveComputeBinding("training_temporal_prev_out_finalize.comp.slang", "g_dgrad", rows) == 2u);
	const auto bindings = trainingComputeBindings("training_temporal_prev_out_finalize.comp.slang");
	REQUIRE(bindings.size() == 3u);
	CHECK(bindings[2].name == "g_dgrad");
	CHECK(bindings[2].writable);
}

TEST_CASE("training_instability_adjoint / training_reactivity_adjoint 的 binding 名→号（3B-2b-2d）") {
	// 出处 = kdx/shaders/training_instability_adjoint.comp.slang（0..7）与
	// training_reactivity_adjoint.comp.slang（新增 10 = g_instabilityDmask）。
	const auto rows = trainingComputeBindingTableRows();
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_inputExposure", rows) == 0u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dilatedReactiveMasks", rows) == 1u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dilatedMotionVectors", rows) == 2u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_lumaHistorySrv", rows) == 3u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_currentLuma", rows) == 4u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dseed", rows) == 5u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_dmask", rows) == 6u);
	CHECK(*resolveComputeBinding("training_instability_adjoint.comp.slang", "g_linearClampSampler", rows) == 7u);
	CHECK(*resolveComputeBinding("training_reactivity_adjoint.comp.slang", "g_instabilityDmask", rows) == 10u);
}

TEST_CASE("extraTables 查表正反锚：训练 shader 无 extra 报 unknown、带 extra 解析成功") {
	const auto rows = trainingComputeBindingTableRows();
	// 无 extra：基础表不含训练 shader（归属拆分后的硬事实）——不存在的 shader 必须抛。
	const std::vector<std::pair<std::string_view, HeapSlot>> gtBindings{
		{"g_gtBuffer", HeapSlot{4}}};
	const std::string noExtra = throwMessage(
		"generated_shaders/training_gt_upload.comp.spv", gtBindings);
	REQUIRE(!noExtra.empty());
	CHECK(contains(noExtra, "不在 compute binding 接口表里"));
	CHECK_FALSE(resolveComputeBinding("training_gt_upload.comp.slang", "g_gtBuffer").has_value());

	// 带 extra：按名字解析出 shader 里的号（g_gtBuffer @0 / g_gtImage @1）。
	const auto resolved = resolveComputeBindings(
		"generated_shaders/training_gt_upload.comp.spv", gtBindings, rows);
	REQUIRE(resolved.size() == 1u);
	CHECK(resolved[0].first == 0u);
	CHECK(resolved[0].second.slot == 4u);
	CHECK(*resolveComputeBinding("training_gt_upload.comp.slang", "g_gtImage", rows) == 1u);

	// 基础 shader 仍走基础表（extra 不改变既有行为；无 extra 也照常解析）。
	CHECK(contains(throwMessage("generated_shaders/izb_create.comp.spv",
		std::span<const std::pair<std::string_view, HeapSlot>>{},
		rows), "不在 compute binding 接口表里") == false);
	const std::vector<std::pair<std::string_view, HeapSlot>> izbNamed{{"head", HeapSlot{1}}};
	const auto izb = resolveComputeBindings("generated_shaders/izb_create.comp.spv", izbNamed);
	REQUIRE(izb.size() == 1u);
	CHECK(izb[0].first == 0u);
}

TEST_CASE("extraTables 反向用例：未知 binding 名 / 重复名仍点名抛出（不被 extra 放宽）") {
	const auto rows = trainingComputeBindingTableRows();
	const std::vector<std::pair<std::string_view, HeapSlot>> unknownName{
		{"g_notThere", HeapSlot{1}}};
	const std::string unknownMsg = throwMessage(
		"generated_shaders/training_gt_upload.comp.spv", unknownName, rows);
	REQUIRE(!unknownMsg.empty());
	CHECK(contains(unknownMsg, "不在 shader"));
	CHECK(contains(unknownMsg, "g_notThere"));
	// 合法名清单来自训练表（extraTables 路径真的被用在第二条报错上，不只是存在性检查）。
	CHECK(contains(unknownMsg, "g_gtBuffer(0)"));

	const std::vector<std::pair<std::string_view, HeapSlot>> dupName{
		{"g_gtBuffer", HeapSlot{1}}, {"g_gtBuffer", HeapSlot{2}}};
	const std::string dupMsg = throwMessage(
		"generated_shaders/training_gt_upload.comp.spv", dupName, rows);
	REQUIRE(!dupMsg.empty());
	CHECK(contains(dupMsg, "传了两次"));
}

}  // namespace Knodax
