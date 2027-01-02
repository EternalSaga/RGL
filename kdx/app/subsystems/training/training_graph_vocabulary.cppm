module;
/**
 * training_graph_vocabulary —— 训练子系统自持的 Lua 图词表（Stage 3，债-242）。
 *
 * `lua_graph_vocabulary.gen.cppm` 只生成中性的图内建词表；训练相关的附件/pass 名、
 * compute pass state 与特性 id 由本模块声明，经 `RgGraphExtensionDesc::vocabulary`
 * 在启动期注册给图编译器，Lua plan prelude 运行期追加进 `rg.name` / `rg.state` /
 * `rg.feature`。`tools/lua_graph_api.py` 的数据档 lint 也解析本文件与
 * `training_pass_states` 的标记块（防止训练词表回潮进生成物或裸字面量漏网）。
 */
export module training_graph_vocabulary;

import kdxstd;
import render_graph_features;
import training_pass_states;
import training_graph_attachments;  // kTraining*Name 名字单源（Stage 5 自 contracts 迁入训练）

namespace Knodax {

/** 训练图特性 id（目录实现入口；plan 脚本/节点 schema/兜底共用单源）。 */
export inline constexpr std::string_view kTrainingGraphFeatureId = "upscale.train";

namespace {

// @lua-graph-extension-vocabulary names
/** 训练图附件与 pass 名（顺序 = 原 `kRgNameVocabulary` 表尾训练段声明序）。 */
constexpr std::array<std::string_view, 41> kTrainingGraphNames{{
	kTrainingGtName,
	kTrainingDlossName,
	kTrainingLossPartialName,
	kTrainingLossReadoutName,
	kTrainingRcasDinputName,
	kTrainingDparamsPartialName,
	kTrainingAccumPartialName,
	kTrainingDparamsReadoutName,
	kTrainingAccumDmaskLocalName,
	kTrainingAccumDlumaLocalName,
	kTrainingAccumDmaskName,
	kTrainingAccumDlumaName,
	kTrainingReactivityPartialName,
	kTrainingInstabilityDmaskName,
	kTrainingGtBufferName,
	kTrainingLossScalarBufferName,
	kTrainingDparamsBufferName,
	kTrainingGtUploadPassName,
	kTrainingLossPassName,
	kTrainingLossReducePassName,
	kTrainingRcasAdjointPassName,
	kTrainingAccumAdjointPassName,
	kTrainingAccumLrAdjointPassName,
	kTrainingReactivityAdjointPassName,
	kTrainingInstabilityAdjointPassName,
	kTrainingDparamsReducePassName,
	kTrainingPrevOutName,
	kTrainingPrevGtName,
	kTrainingVelocityName,
	kTrainingTemporalDiffName,
	kTrainingPrevGtBufferName,
	kTrainingVelocityBufferName,
	kTrainingPrevGtUploadPassName,
	kTrainingVelocityUploadPassName,
	kTrainingTemporalDlossPassName,
	kTrainingPrevOutCommitPassName,
	kTrainingPrevOutDgradName,
	kTrainingPrevOutDgradAccumName,
	kTrainingTemporalPrevOutClearPassName,
	kTrainingTemporalPrevOutAdjointPassName,
	kTrainingTemporalPrevOutFinalizePassName,
}};

// @lua-graph-extension-vocabulary features
/** 训练扩展声明的图特性 id 词表。 */
constexpr std::array<std::string_view, 1> kTrainingGraphFeatures{{
	kTrainingGraphFeatureId,
}};

}  // namespace

/**
 * 构造训练图扩展的词表视图（静态数组，运行期只读；调用方为已注册扩展）。
 * @return 名字 / compute state / 特性 id 三段词表
 */
export RgGraphExtensionVocabulary trainingGraphExtensionVocabulary() {
	return RgGraphExtensionVocabulary{
		.names = kTrainingGraphNames,
		.computePassStates = kTrainingComputePassStates,
		.featureIds = kTrainingGraphFeatures,
	};
}

}  // namespace Knodax
