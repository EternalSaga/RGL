module;
#include <doctest/doctest.h>
#include <array>
#include <string_view>

/**
 * test_training_raw_readback —— 训练自持附件名常量与原始回读 debug 白名单末十四枚的绑定
 * （Stage 5 债-242；`test_training_` 前缀 ⟹ `KDX_TRAINING=OFF` 自动排除，OFF 核心源码
 * `frame_capture_impl` / `test_raw_image` 不再引用训练常量）。
 *
 * ## 被测 / 期望值出处
 *  1. `kRawReadbackOptionalAttachments[20..33]`（训练 14 枚）逐项与
 *     `training_graph_attachments` 的 `kTraining*Name` 同源（原 `frame_capture_impl` 的
 *     `debugWhitelistNamesBound` 训练段 + `trainingFormatsBound` / `sensitivityGradFormatsBound`
 *     语义搬到 ON 测试；名字/格式改一处这里红）。
 *  2. 训练计算 pass 名常量与 `training_pass_states` 的 `kTraining*State` 同值（Stage 5
 *     附件模块不 import state 表以守闭包，一致性由本用例钉死）。
 *
 * ## 变异红线
 *  M1. 改 `kRawReadbackOptionalAttachments` 任一枚训练名或改 `kTraining*Name` → 绑定断言红；
 *  M2. 改 `kTrainingGtFormat` 或容器不认 rgba16_sfloat/rgba32_sfloat/r32_sfloat 字节数 → 格式断言红；
 *  M3. 改 pass 名字面量之一（与 `training_pass_states` 不一致）→ 两表对账红。
 */
export module test_training_raw_readback;

import kdxstd;
import raw_image;
import render_graph;  // kUpscaleFormat / rawImageFormatBytes 旁证
import training_graph_attachments;
import training_pass_states;

namespace Knodax {
namespace {

/** 末十四枚白名单（索引 20..33）期望顺序 = 训练附件名常量（独立于 raw_image 数组本体）。 */
const std::array<std::string_view, 14> kTrainingWhitelistNames{kTrainingGtName,
	kTrainingDlossName, kTrainingLossReadoutName, kTrainingDparamsReadoutName,
	kTrainingInstabilityDmaskName, kTrainingPrevOutName, kTrainingPrevGtName,
	kTrainingVelocityName, kTrainingPrevOutDgradName, kTrainingRcasDinputName,
	kTrainingAccumDmaskLocalName, kTrainingAccumDlumaLocalName, kTrainingAccumDmaskName,
	kTrainingAccumDlumaName};

}  // namespace

TEST_CASE("training_raw_readback: 白名单 20..33 与训练附件名常量/格式逐项绑定") {
	REQUIRE(kRawReadbackOptionalAttachments.size() == 34);
	for (std::size_t i = 0; i < kTrainingWhitelistNames.size(); ++i) {
		CHECK(kRawReadbackOptionalAttachments[20 + i] == kTrainingWhitelistNames[i]);
		CHECK_FALSE(kTrainingWhitelistNames[i].empty());
	}
	// 原 frame_capture_impl::trainingFormatsBound 语义：GT 档 rgba32_sfloat 16B/px；
	// prev_out 走 rgba16_sfloat 8B/px（与原注释/容器字节数一致）。
	CHECK(kTrainingGtFormat == "rgba32_sfloat");
	CHECK(rawImageFormatBytes(kTrainingGtFormat) == 16u);
	CHECK(rawImageFormatBytes("rgba16_sfloat") == 8u);
	// 原 sensitivityGradFormatsBound 语义：邻接/贡献图三枚 rgba32_sfloat（16）+
	// luma 伴随两枚 r32_sfloat（4）。
	CHECK(kRawReadbackOptionalAttachments[29] == kTrainingRcasDinputName);
	CHECK(kRawReadbackOptionalAttachments[30] == kTrainingAccumDmaskLocalName);
	CHECK(kRawReadbackOptionalAttachments[31] == kTrainingAccumDlumaLocalName);
	CHECK(kRawReadbackOptionalAttachments[32] == kTrainingAccumDmaskName);
	CHECK(kRawReadbackOptionalAttachments[33] == kTrainingAccumDlumaName);
	CHECK(rawImageFormatBytes("rgba32_sfloat") == 16u);
	CHECK(rawImageFormatBytes("r32_sfloat") == 4u);
	CHECK(kUpscaleFormat == "rgba16_sfloat");
	CHECK(rawImageFormatBytes(kUpscaleFormat) == 8u);
}

TEST_CASE("training_raw_readback: 训练 pass 名常量与 training_pass_states 同值") {
	const std::array<std::pair<std::string_view, std::string_view>, 15> pairs{{
		{kTrainingGtUploadPassName, kTrainingGtUploadState},
		{kTrainingLossPassName, kTrainingLossState},
		{kTrainingLossReducePassName, kTrainingLossReduceState},
		{kTrainingRcasAdjointPassName, kTrainingRcasAdjointState},
		{kTrainingAccumAdjointPassName, kTrainingAccumAdjointState},
		{kTrainingAccumLrAdjointPassName, kTrainingAccumLrAdjointState},
		{kTrainingReactivityAdjointPassName, kTrainingReactivityAdjointState},
		{kTrainingInstabilityAdjointPassName, kTrainingInstabilityAdjointState},
		{kTrainingDparamsReducePassName, kTrainingDparamsReduceState},
		{kTrainingPrevGtUploadPassName, kTrainingPrevGtUploadState},
		{kTrainingVelocityUploadPassName, kTrainingVelocityUploadState},
		{kTrainingTemporalDlossPassName, kTrainingTemporalDlossState},
		{kTrainingTemporalPrevOutClearPassName, kTrainingTemporalPrevOutClearState},
		{kTrainingTemporalPrevOutAdjointPassName, kTrainingTemporalPrevOutAdjointState},
		{kTrainingTemporalPrevOutFinalizePassName, kTrainingTemporalPrevOutFinalizeState},
	}};
	for (const auto& [passName, stateName] : pairs)
		CHECK(passName == stateName);
	// 帧末 blit commit 不是 compute state：字面量单源在这里钉住。
	CHECK(kTrainingPrevOutCommitPassName == "training_prev_out_commit");
}

}  // namespace Knodax
