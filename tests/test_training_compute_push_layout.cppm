module;
#include <doctest/doctest.h>
#include <cstddef>  // offsetof（宏不经 BMI 传递）
#include <string>
#include <string_view>

// 训练 compute push 契约的字节布局回归——被测对象 =
// kdx/generated/training_compute_push_types_generated.cppm（Stage 6 债-242 自基础
// compute_push_types_generated 按归属拆出，disjoint 名单 = cmake/KdxReflection.cmake 的
// KDX_TRAINING_COMPUTE_SHADERS，编进 kdxsub_training；OFF 构建不编译本测试）。
//
// 期望值出处 = 各训练 .comp.slang 源码字段声明序 + scalar block layout 手算（不抄生成物）；
// 生成物自带 sizeof/offsetof static_assert 锁 shader↔C++，本文件锁 shader 里**该**是那样。
// 基础 57 枚的布局用例仍在 tests/test_compute_push_layout.cppm。
//
// ## 变异红线声明（哪个变异让我红）
//   ① 改训练 shader 字段顺序/尺寸并 just reflect → 对应 TEST_CASE 的 sizeof/offsetof 断言红；
//   ② 把某枚训练 shader 从 KDX_TRAINING_COMPUTE_SHADERS 摘掉 → 数量锚 14 sp 红；
//   ③ 把训练 push 写回基础生成物（重复真相源/同名二义）→ 基础测试数量锚 57 与编译期
//      重复定义一起红。
export module test_training_compute_push_layout;
import kdxglm;

import kdxstd;
import file_io;
import training_compute_push_types_generated;

namespace Knodax {

namespace {

// 读训练生成物文本。失败返回空串——调用方必须先 REQUIRE 非空再判内容（防假绿）。
std::string readProduct() {
	return Knodax::file_io::readText(KDX_TRAINING_COMPUTE_PUSH_CPPM).value_or("");
}

// 统计非重叠出现次数（数量锚点用；不复用被测机制）。
size_t countOccurrences(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1))
		++n;
	return n;
}

}  // namespace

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

TEST_CASE("训练数量锚点：训练生成物里恰好 14 个 struct（漏登记一枚训练 shader 就红）") {
	// 14 = kdx/generated/training_compute_push_types_generated.cppm 的 struct 数
	// （名单真相源 = cmake/KdxReflection.cmake 的 KDX_TRAINING_COMPUTE_SHADERS，与基础
	// 57 枚 disjoint）。先钉读到真文件再钉总数（空文本上的 count==14 是假绿）。
	const std::string text = readProduct();
	INFO("path = " << KDX_TRAINING_COMPUTE_PUSH_CPPM);
	REQUIRE(!text.empty());
	CHECK(countOccurrences(text, "export struct ") == 14);
	CHECK(countOccurrences(text, "static_assert(sizeof(") == 14);
}

}  // namespace Knodax
