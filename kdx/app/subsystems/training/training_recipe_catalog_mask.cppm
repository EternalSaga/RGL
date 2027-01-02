module;
// This file is part of the Knodax training subsystem.
//
// training_recipe_catalog_mask —— pass5（reactivity）/ pass6（instability）两条**遮罩链**
// MathRecipe + 它们与 pass7 低分辨率转置共用的边界适配器声明表（训练自持数据，零设备）。
//
// ## 拆的判据（职责边界，不是文件余量）
//
// 训练反向的 pass5/pass6 是一组**遮罩 seed 链**（pass7 LR 转置先写 `training_accum_dmask`，
// pass6 adjoint 把 `training_accum_dluma` 转置成 `training_instability_dmask`，pass5 重放
// 把两条 mask 邻接贡献固定顺序相加作 4 旋钮参数梯度的 seed）；pass7 的 `accum` /
// `accum_lr` 是**颜色+低分辨率邻接链**（HR 局部梯度 + 确定性 gather 转置）。两组的前置依赖、
// 阶段相位对数量与边界适配器集合不同轴，且单文件装全部 4 条 recipe + 17 条 BoundaryOpSpec
// 会越过 500 代码行上限 ⟹ 按职责拆成 mask / accum 两份数据文件（先例 =
// `training_view_catalog` / `math_view_catalog:training`）；顶层 `training_recipe_catalog`
// 按 rcas → mask → accum 声明序拼成扩展表的单一视图。
//
// ## 声明形状（P4-B1 + P4-C）
//
// 端口带 shaderBinding/role/phaseRole/phaseGroup，op 带边界/梯度/参数归属；前置依赖/反向
// 边/相位槽选择由 `graph_compiler_recipe` 从端口生产消费关系与反射元数据派生。
// historyDetach 显式边策略（P4-C）：`reactivity.g_accumulationSrv` 与
// `instability.g_lumaHistorySrv` 两对相位读标 `edgePolicy = historyDetach`（K=1
// stop-grad）；对应边界 id 挂相位对 phaseA 端口，相位对两端 policy 一致。不标
// `g_currentLuma`（当前帧 luma，不在历史名单）。
//
// ## 解析锚（Python 检查器 `rules_math_view` 的机器面）
//
// `@recipe-data.begin/end` 之间的常量表是唯一机器面；`rules_math_view` 解析三份训练
// 数据文件的标记区并与 math_ops.json / upscale_grad_manifest.lua / math_view_catalog /
// 参数注册表 / 反射执行元数据对账。改数据不改标记 = 检查器解析不到而报错（不会静默变绿）。

export module training_recipe_catalog_mask;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import training_pass_states;  // kTrainingReactivityAdjointState / kTrainingInstabilityAdjointState
import pass_vocabulary;      // kUpscalePrepareReactivityState / kUpscaleLumaInstabilityState
import render_graph;         // kUpscale*Name 契约常量
import training_graph_attachments;  // kTraining*Name 名字单源（Stage 5 自 contracts 迁入训练）

namespace Knodax {
namespace {

// @recipe-data.begin boundaryOps
const std::array<BoundaryOpSpec, 13> kTrainingMaskBoundaryOps{{
	{.id = "reactivity.store_ste", .kind = BoundaryOpKind::imageStoreQuant,
		.forwardBehavior = "写 dilated reactive mask rgba8_unorm + new_locks/accumulation r8_unorm",
		.backwardProxy = "存储量化 STE（训练重放视同恒等）",
		.sourceFile = "kdx/shaders/upscale_prepare_reactivity.comp.slang",
		.sourceAnchor = "g_dilatedReactiveMasks[pxPos] = output;"},
	{.id = "reactivity.exposure_fallback", .kind = BoundaryOpKind::branchFallback,
		.forwardBehavior = "exposure(): 1×1 曝光读 0 回落 1.0",
		.backwardProxy = "所走分支/stop-grad（0 分支常数）",
		.sourceFile = "kdx/shaders/upscale_prepare_reactivity.comp.slang",
		.sourceAnchor = "if (value == 0.0)"},
	{.id = "reactivity.finite_or_zero", .kind = BoundaryOpKind::singularityGuard,
		.forwardBehavior = "重放局部导数出口前向有限",
		.backwardProxy = "非有限局部导数按 stop-grad 0（只影响 non-finite）",
		.sourceFile = "kdx/shaders/training_reactivity_adjoint.comp.slang",
		.sourceAnchor = "return (isnan(v) || isinf(v)) ? 0.0 : v;"},
	{.id = "reactivity.fixed_order_reduction", .kind = BoundaryOpKind::fixedOrderReduction,
		.forwardBehavior = "reactivityPartial 块内 groupshared 固定 stride 128→1 归约，thread0 写固定槽位",
		.backwardProxy = "非可导归约（确定性顺序）",
		.sourceFile = "kdx/shaders/training_reactivity_adjoint.comp.slang",
		.sourceAnchor = "for (uint stride = 128u; stride > 0u; stride >>= 1u)"},
	{.id = "reactivity.quantize_gate", .kind = BoundaryOpKind::roundFloor,
		.forwardBehavior = "upscaleUpdateAccumulationPure 的 round(accumulation*100) 量化门",
		.backwardProxy = "no_diff(round) stop-grad（门导数 0，开门时值导数保留）",
		.sourceFile = "kdx/shaders/upscale_math_reactivity.slang",
		.sourceAnchor = "accumulation *= (no_diff(round(accumulation * kAccumulationQuantizeScale)) > 1.0) ? 1.0 : 0.0;"},
	{.id = "reactivity.history_detach", .kind = BoundaryOpKind::historyDetach,
		.forwardBehavior = "前向同相位上帧 accumulation 采样（重放 prevAccum）",
		.backwardProxy = "K=1 historyDetach：adjoint 把上帧 accumulation 读当常数（跨帧邻接留 TBPTT）",
		.sourceFile = "kdx/shaders/training_reactivity_adjoint.comp.slang",
		.sourceAnchor = "prevAccum = saturate(g_accumulationSrv.SampleLevel(g_linearClampSampler, reprojectedUvHw, 0.0));"},
	{.id = "instability.store_ste", .kind = BoundaryOpKind::imageStoreQuant,
		.forwardBehavior = "写 lumaHistory rgba16_sfloat 与 lumaInstability r16_sfloat（门外也写零）",
		.backwardProxy = "存储量化 STE",
		.sourceFile = "kdx/shaders/upscale_luma_instability.comp.slang",
		.sourceAnchor = "g_lumaInstability[pxPos] = data.lumaInstabilityFactor;"},
	{.id = "instability.exposure_fallback", .kind = BoundaryOpKind::branchFallback,
		.forwardBehavior = "exposure(): 1×1 曝光读 0 回落 1.0（重放同式）",
		.backwardProxy = "所走分支/stop-grad（0 分支常数）",
		.sourceFile = "kdx/shaders/training_instability_adjoint.comp.slang",
		.sourceAnchor = "if (value == 0.0)"},
	{.id = "instability.finite_or_zero", .kind = BoundaryOpKind::singularityGuard,
		.forwardBehavior = "mask 邻接贡献出口前向有限",
		.backwardProxy = "非有限局部导数按 stop-grad 0（只影响 non-finite）",
		.sourceFile = "kdx/shaders/training_instability_adjoint.comp.slang",
		.sourceAnchor = "return (isnan(v) || isinf(v)) ? 0.0 : v;"},
	{.id = "instability.sign_gate", .kind = BoundaryOpKind::roundFloor,
		.forwardBehavior = "同号谓词 no_diff(sign(diffs0)) == no_diff(sign(diffs1)) 与分段常数判据",
		.backwardProxy = "no_diff(sign) stop-grad；比较门/分段常数 stop-grad",
		.sourceFile = "kdx/shaders/upscale_math_instability.slang",
		.sourceAnchor = "if (no_diff(sign(diffs0)) == no_diff(sign(diffs1)))"},
	{.id = "instability.history_detach", .kind = BoundaryOpKind::historyDetach,
		.forwardBehavior = "前向 lumaHistory 相位 srv 重投影采样（重放 lumaHistory）",
		.backwardProxy = "K=1 historyDetach：adjoint 把 lumaHistory 读当常数（跨帧邻接留 TBPTT）",
		.sourceFile = "kdx/shaders/training_instability_adjoint.comp.slang",
		.sourceAnchor = "= sampleLumaHistory(reprojectedUvHw) * push.deltaPreExposure * exposureValue;"},
	{.id = "transpose.bilinear_weight", .kind = BoundaryOpKind::imageSampleBilinear,
		.forwardBehavior = "前向硬件 linearClamp 双线性采样（2×2 footprint + clamp-to-edge 合并）",
		.backwardProxy = "bilinearTranspose（确定性 gather 转置；权重/坐标常数）",
		.sourceFile = "kdx/shaders/training_math_transpose.slang",
		.sourceAnchor = "float bilinearWeightToTexel(float2 uv, int2 texSize, int2 q)"},
	{.id = "transpose.window_bounds", .kind = BoundaryOpKind::roundFloor,
		.forwardBehavior = "转置单轴保守窗口（clampedLo/Hi 解 pLo/pHi，floor/ceil + 左右各 1 margin）",
		.backwardProxy = "整数 floor/ceil/clamp 索引 stop-grad（窗口只多不少）",
		.sourceFile = "kdx/shaders/training_math_transpose.slang",
		.sourceAnchor = "void axisWindow(float q, float shift, float render, float upscale, float maxRender,"},
}};
// @recipe-data.end boundaryOps

// @recipe-data.begin recipes
const std::array<std::string_view, 2> kReactivityExternalGrads{{ "grad_20", "grad_58" }};
const std::array<std::string_view, 1> kReactivityExternalBounds{{
	"reactivity.exposure_fallback" }};
const std::array<std::string_view, 1> kReactivityPartialGrads{{ "grad_29" }};
const std::array<std::string_view, 3> kReactivityPartialBounds{{
	"reactivity.store_ste", "reactivity.finite_or_zero",
	"reactivity.fixed_order_reduction" }};
const std::array<std::string_view, 2> kDisocclusionGrads{{ "grad_22", "grad_26" }};
const std::array<std::string_view, 2> kMotionDivGrads{{ "grad_23", "grad_25" }};
const std::array<std::string_view, 1> kUpdateAccumBounds{{ "reactivity.quantize_gate" }};
const std::array<std::string_view, 1> kReactivityHistoryBounds{{
	"reactivity.history_detach" }};
const std::array<std::string_view, 1> kUpdateAccumGrads{{ "grad_27" }};
const std::array<std::string_view, 2> kUpdateAccumParams{{
	"accumulation_added_per_frame", "min_disocclusion_accumulation" }};
const std::array<std::string_view, 3> kReactiveShadingGrads{{
	"grad_21", "grad_24", "grad_28" }};
const std::array<std::string_view, 2> kReactiveShadingParams{{
	"reactiveness_scale", "shading_change_scale" }};

const std::array<MathRecipePort, 12> kReactivityPorts{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDefaultReactivityMaskName},
		.role = RecipePortRole::externalSlot,
		.externalSlot = RecipeExternalSlot::reactivityMask,
		.shaderBinding = "g_inputReactiveMask",
		.boundaryOpIds = kReactivityExternalBounds,
		.gradManifestIds = kReactivityExternalGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingAccumDmaskName},
		.shaderBinding = "g_accumDmask"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingInstabilityDmaskName},
		.shaderBinding = "g_instabilityDmask"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleReconstructedPrevNearestDepthName},
		.shaderBinding = "g_reconstructedPrevNearestDepth"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDilatedMotionVectorsName},
		.shaderBinding = "g_dilatedMotionVectors"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleDilatedDepthName},
		.shaderBinding = "g_dilatedDepth"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleShadingChangeName},
		.shaderBinding = "g_shadingChange"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleAccumulation1Name},
		.phase = RecipeEdgePhase::phaseA,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::accumulation,
		.shaderBinding = "g_accumulationSrv",
		.boundaryOpIds = kReactivityHistoryBounds},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleAccumulation2Name},
		.phase = RecipeEdgePhase::phaseB,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::accumulation,
		.shaderBinding = "g_accumulationSrv"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::buffer, .viewName = kUpscaleParamBufferName},
		.usage = RecipeEdgeUsage::storageRead,
		.role = RecipePortRole::paramBuffer,
		.shaderBinding = "g_trainableParams"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingReactivityPartialName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_reactivityPartial",
		.boundaryOpIds = kReactivityPartialBounds,
		.gradManifestIds = kReactivityPartialGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kRecipeSamplerRoleName},
		.role = RecipePortRole::sampler,
		.samplerRole = RecipeSamplerRole::linearClamp,
		.shaderBinding = "g_linearClampSampler"},
}};

const std::array<MathRecipeOp, 4> kReactivityOps{{
	{.name = "upscaleDisocclusionSaturate", .gradManifestIds = kDisocclusionGrads},
	{.name = "upscaleMotionDivergenceFactor", .gradManifestIds = kMotionDivGrads},
	{.name = "upscaleUpdateAccumulationPure",
		.boundaryOpIds = kUpdateAccumBounds,
		.gradManifestIds = kUpdateAccumGrads,
		.paramRefs = kUpdateAccumParams},
	{.name = "upscaleReactiveShadingChange",
		.gradManifestIds = kReactiveShadingGrads,
		.paramRefs = kReactiveShadingParams},
}};

const std::array<std::string_view, 1> kInstabilityExposureGrads{{ "grad_58" }};
const std::array<std::string_view, 1> kInstabilityExposureBounds{{
	"instability.exposure_fallback" }};
const std::array<std::string_view, 2> kInstabilityDmaskGrads{{ "grad_30", "grad_33" }};
const std::array<std::string_view, 2> kInstabilityDmaskBounds{{
	"instability.store_ste", "instability.finite_or_zero" }};
const std::array<std::string_view, 1> kInstabilityFactorBounds{{ "instability.sign_gate" }};
const std::array<std::string_view, 1> kInstabilityHistoryBounds{{
	"instability.history_detach" }};
const std::array<std::string_view, 1> kInstabilityFactorGrads{{ "grad_31" }};
const std::array<std::string_view, 2> kInstabilityWeightedBounds{{
	"transpose.bilinear_weight", "transpose.window_bounds" }};
const std::array<std::string_view, 1> kInstabilityWeightedGrads{{ "grad_32" }};

const std::array<MathRecipePort, 10> kInstabilityPorts{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleDefaultExposureName},
		.role = RecipePortRole::externalSlot,
		.externalSlot = RecipeExternalSlot::exposure,
		.shaderBinding = "g_inputExposure",
		.boundaryOpIds = kInstabilityExposureBounds,
		.gradManifestIds = kInstabilityExposureGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingAccumDlumaName},
		.shaderBinding = "g_dseed"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDilatedReactiveMasksName},
		.shaderBinding = "g_dilatedReactiveMasks"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDilatedMotionVectorsName},
		.shaderBinding = "g_dilatedMotionVectors"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleLumaHistory1Name},
		.phase = RecipeEdgePhase::phaseA,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::lumaHistory,
		.shaderBinding = "g_lumaHistorySrv",
		.boundaryOpIds = kInstabilityHistoryBounds},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleLumaHistory2Name},
		.phase = RecipeEdgePhase::phaseB,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::lumaHistory,
		.shaderBinding = "g_lumaHistorySrv"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleLuma1Name},
		.phase = RecipeEdgePhase::phaseA,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::currentLuma,
		.shaderBinding = "g_currentLuma"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleLuma2Name},
		.phase = RecipeEdgePhase::phaseB,
		.phaseRole = RecipePhaseRole::current,
		.phaseGroup = RecipePhaseGroup::currentLuma,
		.shaderBinding = "g_currentLuma"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingInstabilityDmaskName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dmask",
		.boundaryOpIds = kInstabilityDmaskBounds,
		.gradManifestIds = kInstabilityDmaskGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kRecipeSamplerRoleName},
		.role = RecipePortRole::sampler,
		.samplerRole = RecipeSamplerRole::linearClamp,
		.shaderBinding = "g_linearClampSampler"},
}};

const std::array<MathRecipeOp, 2> kInstabilityOps{{
	{.name = "computeLumaInstabilityFactor",
		.boundaryOpIds = kInstabilityFactorBounds,
		.gradManifestIds = kInstabilityFactorGrads},
	{.name = "upscaleLumaInstabilityWeightedFactor",
		.boundaryOpIds = kInstabilityWeightedBounds,
		.gradManifestIds = kInstabilityWeightedGrads},
}};

const std::array<MathRecipeDecl, 2> kTrainingMaskRecipeDecls{{
	{.id = RecipeId{2},
		.recipe = MathRecipe{
			.id = "reactivity",
			.forwardPassState = kUpscalePrepareReactivityState,
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_reactivityPartial",
			.ports = kReactivityPorts,
			.ops = kReactivityOps,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.adjointPassState = kTrainingReactivityAdjointState,
				.wrapperEntry = "trainingReactivityReplay",
				.sourceModule = "kdx/shaders/training_reactivity_adjoint.comp.slang",
				.note = "静态薄包装 trainingReactivityReplay 调 [Differentiable] "
					"upscaleReactiveShadingChange/upscaleUpdateAccumulationPure（4 旋钮为 "
					"bwd_diff 可微输入）；不运行期生成 shader",
			},
		}},
	{.id = RecipeId{3},
		.recipe = MathRecipe{
			.id = "instability",
			.forwardPassState = kUpscaleLumaInstabilityState,
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_dmask",
			.ports = kInstabilityPorts,
			.ops = kInstabilityOps,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.adjointPassState = kTrainingInstabilityAdjointState,
				.wrapperEntry = "trainingInstabilityWeightedReplay",
				.sourceModule = "kdx/shaders/training_instability_adjoint.comp.slang",
				.note = "静态薄包装 trainingInstabilityWeightedReplay 调 [Differentiable] "
					"upscaleLumaInstabilityWeightedFactor（采样 mask 4 通道为 bwd_diff 可微输入；"
					"factor/速度由非可微壳层重放）；不运行期生成 shader",
			},
		}},
}};
// @recipe-data.end recipes

}  // namespace

/**
 * 本数据模块的边界适配器表（pass5 reactivity + pass6 instability + 共享转置边界）。
 * @return 边界声明 span
 */
export std::span<const BoundaryOpSpec> trainingMaskBoundaryOps() {
	return kTrainingMaskBoundaryOps;
}

/**
 * 本数据模块的 recipe 声明表（门牌 2 reactivity / 3 instability）。
 * @return recipe 声明 span
 */
export std::span<const MathRecipeDecl> trainingMaskRecipeDecls() {
	return kTrainingMaskRecipeDecls;
}

}  // namespace Knodax
