module;
// This file is part of the Knodax training subsystem.
//
// training_recipe_catalog_rcas —— 训练反向段的 rcas 参考臂 recipe 目录数据：
// 5 条 `rcas.*` BoundaryOpSpec + `rcas` recipe（前向 `upscale_rcas` / 伴随
// `training_rcas_adjoint`）+ 3 条 loss/reduction 专用节点声明（marker 区放在本文件）。
//
// ## 拆的判据（职责边界，不是文件余量）
//
// rcas 参考臂（pass8）是训练反向链的**入口伴随**（绑定 dloss/双相位 internal_upscaled/
// param_buffer 读 + dinput/dparams_partial 写 + external exposure 槽），与 pass5/6 遮罩
// seed 链、pass7 双伴随在端口形态/相位对数/边界集合上不同轴；单文件装全部训练 recipe
// 会越过 500 代码行上限 ⟹ 按职责拆成 rcas / mask / accum 三份数据模块（先例 =
// math_view_catalog:training）；顶层 `training_recipe_catalog` 按 rcas → mask → accum
// 声明序拼成扩展表的单一视图。
//
// ## 解析锚（Python 检查器 `rules_math_view` 的机器面）
//
// `@recipe-data.begin/end` 之间的常量表是唯一机器面；`rules_math_view` 解析三份数据
// 文件的标记区并与 math_ops.json / upscale_grad_manifest.lua / math_view_catalog /
// 参数注册表 / 反射执行元数据对账。改数据不改标记 = 检查器解析不到而报错（不会静默变绿）。

export module training_recipe_catalog_rcas;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import training_pass_states;  // kTrainingRcasAdjointState / kTrainingLossState 等自持 state
import pass_vocabulary;      // kUpscaleRcasState
import render_graph;         // kUpscale*Name 契约常量
import training_graph_attachments;  // kTraining*Name 名字单源（Stage 5 自 contracts 迁入训练）

namespace Knodax {
namespace {

// @recipe-data.begin boundaryOps
const std::array<BoundaryOpSpec, 5> kBoundaryOps{{
	{.id = "rcas.store_ste",
		.kind = BoundaryOpKind::imageStoreQuant,
		.forwardBehavior = "输出写 upscale_out rgba16_sfloat（alpha=1）",
		.backwardProxy = "STE（存储量化视恒等；种子来自量化后输出）",
		.sourceFile = "kdx/shaders/upscale_rcas.comp.slang",
		.sourceAnchor = "g_upscaledOutput[pos] = float4(color, 1.0);"},
	{.id = "rcas.bitcast_config",
		.kind = BoundaryOpKind::bitCast,
		.forwardBehavior = "asfloat(g_trainableParams[0].rcasConfig[0]) 位精确重解释",
		.backwardProxy = "位重解释仅编码已算出的 float；sharpness 链式法则留主机",
		.sourceFile = "kdx/shaders/training_rcas_adjoint.comp.slang",
		.sourceAnchor = "const float cfg = asfloat(g_trainableParams[0].rcasConfig[0]);"},
	{.id = "rcas.exposure_fallback",
		.kind = BoundaryOpKind::branchFallback,
		.forwardBehavior = "loadExposure(): 1×1 曝光读 0 回落 1.0",
		.backwardProxy = "所走分支/stop-grad（0 分支常数）",
		.sourceFile = "kdx/shaders/training_rcas_adjoint.comp.slang",
		.sourceAnchor = "if (value == 0.0)"},
	{.id = "rcas.finite_or_zero",
		.kind = BoundaryOpKind::singularityGuard,
		.forwardBehavior = "环限幅除法奇点前向有限",
		.backwardProxy = "非有限局部导数按 stop-grad 0（只影响 non-finite）",
		.sourceFile = "kdx/shaders/training_rcas_adjoint.comp.slang",
		.sourceAnchor = "return (isnan(v) || isinf(v)) ? 0.0 : v;"},
	{.id = "rcas.fixed_order_reduction",
		.kind = BoundaryOpKind::fixedOrderReduction,
		.forwardBehavior = "dparams 块内 groupshared 固定 stride 128→1 二段归约，thread0 写固定 3 槽",
		.backwardProxy = "非可导归约（确定性顺序）",
		.sourceFile = "kdx/shaders/training_rcas_adjoint.comp.slang",
		.sourceAnchor = "for (uint stride = 128u; stride > 0u; stride >>= 1u)"},
}};
// @recipe-data.end boundaryOps

// @recipe-data.begin recipes
const std::array<std::string_view, 1> kRcasExposureGrads{{ "grad_58" }};
const std::array<std::string_view, 1> kRcasPhaseGrads{{ "grad_51" }};
const std::array<std::string_view, 1> kRcasDinputGrads{{ "grad_55" }};
const std::array<std::string_view, 1> kRcasReduceBounds{{ "rcas.fixed_order_reduction" }};
const std::array<std::string_view, 1> kRcasApproxGrads{{ "grad_52" }};
const std::array<std::string_view, 1> kRcasRingLobeGrads{{ "grad_53" }};
const std::array<std::string_view, 1> kRcasRingLobeBounds{{ "rcas.finite_or_zero" }};
const std::array<std::string_view, 1> kRcasResolveGrads{{ "grad_54" }};
const std::array<std::string_view, 3> kRcasFilterBounds{{
	"rcas.store_ste", "rcas.bitcast_config", "rcas.exposure_fallback" }};
const std::array<std::string_view, 1> kRcasFilterParams{{ "sharpness" }};

const std::array<MathRecipePort, 7> kRcasPorts{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDefaultExposureName},
		.role = RecipePortRole::externalSlot,
		.externalSlot = RecipeExternalSlot::exposure,
		.shaderBinding = "g_inputExposure",
		.gradManifestIds = kRcasExposureGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingDlossName},
		.shaderBinding = "g_dloss"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled1Name},
		.phase = RecipeEdgePhase::phaseA,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::internalUpscaled,
		.shaderBinding = "g_rcasInput",
		.gradManifestIds = kRcasPhaseGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled2Name},
		.phase = RecipeEdgePhase::phaseB,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::internalUpscaled,
		.shaderBinding = "g_rcasInput"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::buffer,
			.viewName = kUpscaleParamBufferName},
		.usage = RecipeEdgeUsage::storageRead,
		.role = RecipePortRole::paramBuffer,
		.shaderBinding = "g_trainableParams"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingRcasDinputName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dAdjoint",
		.gradManifestIds = kRcasDinputGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingDparamsPartialName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dparamsPartial",
		.boundaryOpIds = kRcasReduceBounds},
}};

const std::array<MathRecipeOp, 7> kRcasOps{{
	{.name = "upscaleApproxReciprocalDeriv", .gradManifestIds = kRcasApproxGrads},
	{.name = "upscaleRcasLuma2"},
	{.name = "upscaleRcasNoiseResidual"},
	{.name = "upscaleRcasNoiseFactor"},
	{.name = "upscaleRcasRingLobe",
		.boundaryOpIds = kRcasRingLobeBounds,
		.gradManifestIds = kRcasRingLobeGrads},
	{.name = "upscaleRcasResolve",
		.gradManifestIds = kRcasResolveGrads},
	{.name = "upscaleRcasFilterColors",
		.boundaryOpIds = kRcasFilterBounds,
		.paramRefs = kRcasFilterParams},
}};

const std::array<MathRecipeDecl, 1> kRecipeDecls{{
	{.id = RecipeId{1},
		.recipe = MathRecipe{
			.id = "rcas",
			.forwardPassState = kUpscaleRcasState,
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_dAdjoint",
			.ports = kRcasPorts,
			.ops = kRcasOps,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.adjointPassState = kTrainingRcasAdjointState,
				.wrapperEntry = "trainingRcasFilter",
				.sourceModule = "kdx/shaders/training_rcas_adjoint.comp.slang",
				.note = "静态薄包装 trainingRcasFilter 调 [Differentiable] upscaleRcasFilterColors"
					"（规避 Slang 2026.16 imported 函数 bwd_diff 丢导 bug）；不运行期生成 shader",
			},
		}},
}};
// @recipe-data.end recipes

// @recipe-data.begin lossReductionOps
const std::array<MathReductionOpSpec, 3> kLossReductionOps{{
	{.passState = kTrainingLossState,
		.sourceFile = "kdx/shaders/training_loss.comp.slang",
		.sourceAnchor = "const float invNormalizer = 1.0 / (3.0 * float(push.width) * float(push.height));",
		.role = MathReductionOpRole::loss,
		.note = "L2 占位 loss + dL/dout；块内 groupshared 固定 stride 128→1 归约（第一段固定顺序）"},
	{.passState = kTrainingLossReduceState,
		.sourceFile = "kdx/shaders/training_loss_reduce.comp.slang",
		.sourceAnchor = "g_lossScalar[0] = scalar;",
		.role = MathReductionOpRole::lossReduce,
		.note = "单线程固定遍历顺序二段归约（无 float 原子；l2/l2_temporal 共用）"},
	{.passState = kTrainingDparamsReduceState,
		.sourceFile = "kdx/shaders/training_dparams_reduce.comp.slang",
		.sourceAnchor = "grads.velocityFactor = gAcc.x + accumVelocity;",
		.role = MathReductionOpRole::dparamsReduce,
		.note = "固定遍历顺序三段归约 rcas→accum→reactivity（无 float 原子；合字段顺序写死）"},
}};
// @recipe-data.end lossReductionOps

}  // namespace

/**
 * 本数据模块的 recipe 声明表（rcas，门牌 1）。
 * @return recipe 声明 span
 */
export std::span<const MathRecipeDecl> trainingRcasRecipeDecls() { return kRecipeDecls; }

/**
 * 本数据模块的边界适配器表（5 条 rcas.*）。
 * @return 边界声明 span
 */
export std::span<const BoundaryOpSpec> trainingRcasBoundaryOps() { return kBoundaryOps; }

/**
 * 本数据模块的 loss/reduction 专用节点声明表（3 条）。
 * @return 声明 span
 */
export std::span<const MathReductionOpSpec> trainingRcasReductionOps() {
	return kLossReductionOps;
}

}  // namespace Knodax
