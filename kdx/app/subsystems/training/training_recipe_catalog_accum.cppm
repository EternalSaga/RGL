module;
// This file is part of the Knodax training subsystem.
//
// training_recipe_catalog_accum —— pass7（accumulate_sharpen）的**双伴随** MathRecipe
// （`accum` = 高分辨率重放局部梯度 + velocity 参数梯度；`accum_lr` = 低分辨率输入确定性
// gather 转置）+ 它们的边界适配器声明表（训练自持数据，零设备）。
//
// ## 拆的判据（职责边界，不是文件余量）
//
// pass7 同一前向有**两条**独立伴随 pass（`training_accum_adjoint` 写 HR 局部梯度与
// velocity 块部分和；`training_accum_lr_adjoint` 把 HR 局部梯度确定性转置成 LR mask/luma
// 邻接），`accum_lr` 消费 `accum` 产出的局部梯度视图（依赖由编译器端口 DAG 派生）。
// 它与 pass5/pass6 的遮罩 seed 链（`training_recipe_catalog_mask`）在**端口形态、
// 相位对数（1 对 vs 2 对）、边界适配器集合与参数引用**上不同轴；单文件装全部 recipe +
// BoundaryOpSpec 会越过 500 代码行上限 ⟹ 按职责拆成 mask / accum 两份数据文件（先例 =
// `training_view_catalog`）；顶层 `training_recipe_catalog` 按 rcas → mask → accum 拼表。
//
// ## 动态链头色输入（`colorInput`）
//
// 手写臂读的 `colorInput` 是前向 `upscale_prepare_inputs` 的色输入边（图事实解析，不硬编码
// 场景附件名）。recipe 用 `RecipeBindingSource::chainColorInput` + 角色占位名
// `kRecipeChainColorInputRole` 声明这条边，由 materializer/编译器按当前图解出色链头。
//
// ## 声明形状（P4-B1）
//
// 端口带 shaderBinding/role/phaseRole/phaseGroup；`g_historyInternal` 相位对 phaseRole =
// opposite（读相反相位历史），显式 `edgePolicy = historyDetach`（K=1 stop-grad；
// `accum.history_detach` 边界 id 挂在相位对 phaseA 端口；相位对两端 policy 一致）；
// op/端口归属派生边界/梯度/参数清单（无 recipe 级平铺清单）；sizeFrom 由
// `primaryOutputBinding` 决定。
//
// ## 未来挂载点（K>1 / alpha 消费）
//
// `new_locks`（`upscale_accumulate_sharpen` 写出的 r8 锁帧）当前未进 recipe 端口；未来
// K>1 / alpha 消费需要时在此增端口（若跨越帧则该端口同样标 `edgePolicy = historyDetach`），
// 不提前实现 K>1。

export module training_recipe_catalog_accum;

import kdxstd;
import math_view;
import math_recipe_catalog;
import training_pass_states;  // kTrainingAccumAdjointState / kTrainingAccumLrAdjointState
import pass_vocabulary;      // kUpscaleAccumulateSharpenState
import render_graph;         // kUpscale*Name 契约常量
import training_graph_attachments;  // kTraining*Name 名字单源（Stage 5 自 contracts 迁入训练）

namespace Knodax {
namespace {

// @recipe-data.begin boundaryOps
const std::array<BoundaryOpSpec, 6> kTrainingAccumBoundaryOps{{
	{.id = "accum.store_ste", .kind = BoundaryOpKind::imageStoreQuant,
		.forwardBehavior = "写 internalUpscaledColor rgba16_sfloat 与 newLocks r8（RGB 输出种子链）",
		.backwardProxy = "存储量化 STE",
		.sourceFile = "kdx/shaders/upscale_accumulate_sharpen.comp.slang",
		.sourceAnchor = "g_internalUpscaledUav[pxHrPos] = float4(data.fHistoryColor, data.fLock);"},
	{.id = "accum.exposure_fallback", .kind = BoundaryOpKind::branchFallback,
		.forwardBehavior = "exposure(): 1×1 曝光读 0 回落 1.0（重放同式）",
		.backwardProxy = "所走分支/stop-grad（0 分支常数）",
		.sourceFile = "kdx/shaders/training_accum_adjoint.comp.slang",
		.sourceAnchor = "if (value == 0.0)"},
	{.id = "accum.finite_or_zero", .kind = BoundaryOpKind::singularityGuard,
		.forwardBehavior = "局部导数出口（dmaskLocal/dlumaLocal/velocityFactor）前向有限",
		.backwardProxy = "非有限局部导数按 stop-grad 0（只影响 non-finite）",
		.sourceFile = "kdx/shaders/training_accum_adjoint.comp.slang",
		.sourceAnchor = "return (isnan(v) || isinf(v)) ? 0.0 : v;"},
	{.id = "accum.fixed_order_reduction", .kind = BoundaryOpKind::fixedOrderReduction,
		.forwardBehavior = "accumPartial 块内 groupshared 固定 stride 128→1 归约，thread0 写固定槽位",
		.backwardProxy = "非可导归约（确定性顺序）",
		.sourceFile = "kdx/shaders/training_accum_adjoint.comp.slang",
		.sourceAnchor = "for (uint stride = 128u; stride > 0u; stride >>= 1u)"},
	{.id = "accum.quantize_gate", .kind = BoundaryOpKind::roundFloor,
		.forwardBehavior = "computeAccumulationQuantizeGate: round(accumulation*100)>1 量化门",
		.backwardProxy = "no_diff(round) stop-grad（门导数 0，开门时值导数保留）",
		.sourceFile = "kdx/shaders/upscale_math_accumulate.slang",
		.sourceAnchor = "float(no_diff(round(accumulation * kAccumulationQuantizeScale)) > 1.0);"},
	{.id = "accum.history_detach", .kind = BoundaryOpKind::historyDetach,
		.forwardBehavior = "前向 4×4 Lanczos2 重投影历史采样（上帧 internal_upscaled 相位）",
		.backwardProxy = "K=1 historyDetach：adjoint 把历史纹理读当常数（跨帧邻接留 TBPTT）",
		.sourceFile = "kdx/shaders/training_accum_adjoint.comp.slang",
		.sourceAnchor = "float4 historySample(float2 uv, int2 textureSize)"},
}};
// @recipe-data.end boundaryOps

// @recipe-data.begin recipes
const std::array<std::string_view, 1> kAccumExposureGrads{{ "grad_58" }};
const std::array<std::string_view, 1> kAccumExposureBounds{{ "accum.exposure_fallback" }};
const std::array<std::string_view, 1> kAccumDilatedMotionGrads{{ "grad_34" }};
const std::array<std::string_view, 3> kAccumHistoryGrads{{
	"grad_35", "grad_36", "grad_38" }};
const std::array<std::string_view, 1> kAccumHistoryBounds{{ "accum.history_detach" }};
const std::array<std::string_view, 2> kAccumPartialGrads{{ "grad_40", "grad_50" }};
const std::array<std::string_view, 3> kAccumPartialBounds{{
	"accum.store_ste", "accum.finite_or_zero", "accum.fixed_order_reduction" }};
const std::array<std::string_view, 1> kAccumDmaskLocalGrads{{ "grad_48" }};
const std::array<std::string_view, 1> kAccumHrUvGrads{{ "grad_46" }};
const std::array<std::string_view, 1> kAccumPrepareColorGrads{{ "grad_42" }};
const std::array<std::string_view, 1> kAccumLanczosGrads{{ "grad_41" }};
const std::array<std::string_view, 1> kAccumMaxKernelGrads{{ "grad_43" }};
const std::array<std::string_view, 1> kAccumKernelBiasWeightGrads{{ "grad_44" }};
const std::array<std::string_view, 1> kAccumVelocityParams{{ "velocity_factor" }};
const std::array<std::string_view, 1> kAccumKernelBiasGrads{{ "grad_47" }};
const std::array<std::string_view, 2> kAccumBoxSampleGrads{{ "grad_37", "grad_45" }};
const std::array<std::string_view, 1> kAccumQuantizeBounds{{ "accum.quantize_gate" }};
const std::array<std::string_view, 1> kAccumQuantizeGrads{{ "grad_39" }};
const std::array<std::string_view, 1> kAccumRectifyGrads{{ "grad_49" }};

const std::array<MathRecipePort, 14> kAccumPorts{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kUpscaleDefaultExposureName},
		.role = RecipePortRole::externalSlot,
		.externalSlot = RecipeExternalSlot::exposure,
		.shaderBinding = "g_inputExposure",
		.boundaryOpIds = kAccumExposureBounds,
		.gradManifestIds = kAccumExposureGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingRcasDinputName},
		.shaderBinding = "g_dseed"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDilatedReactiveMasksName},
		.shaderBinding = "g_dilatedReactiveMasks"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDilatedMotionVectorsName},
		.shaderBinding = "g_dilatedMotionVectors",
		.gradManifestIds = kAccumDilatedMotionGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleFarthestDepthMip1Name},
		.shaderBinding = "g_farthestDepthMip1"},
	// 逻辑视图键（catalog 对 `upscale_intermediate_fp16x1` 的双角色别名之一，见
	// math_view_catalog_impl：pass7 adjoint 读的是 lumaInstability 角色）；materializer
	// 经 catalog `spec.name` 映回物理图附件 `upscale_intermediate_fp16x1`。
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = "upscale_intermediate_fp16x1.lumaInstability"},
		.shaderBinding = "g_lumaInstability"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kRecipeChainColorInputRole},
		.source = RecipeBindingSource::chainColorInput,
		.shaderBinding = "g_inputColor"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled1Name},
		.phase = RecipeEdgePhase::phaseA,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::opposite,
		.phaseGroup = RecipePhaseGroup::internalUpscaled,
		.shaderBinding = "g_historyInternal",
		.boundaryOpIds = kAccumHistoryBounds,
		.gradManifestIds = kAccumHistoryGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled2Name},
		.phase = RecipeEdgePhase::phaseB,
		.edgePolicy = RecipeEdgePolicy::historyDetach,
		.phaseRole = RecipePhaseRole::opposite,
		.phaseGroup = RecipePhaseGroup::internalUpscaled,
		.shaderBinding = "g_historyInternal"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::buffer, .viewName = kUpscaleParamBufferName},
		.usage = RecipeEdgeUsage::storageRead,
		.role = RecipePortRole::paramBuffer,
		.shaderBinding = "g_trainableParams"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingAccumPartialName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_accumPartial",
		.boundaryOpIds = kAccumPartialBounds,
		.gradManifestIds = kAccumPartialGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingAccumDmaskLocalName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dmaskLocal",
		.gradManifestIds = kAccumDmaskLocalGrads},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingAccumDlumaLocalName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dlumaLocal"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kRecipeSamplerRoleName},
		.role = RecipePortRole::sampler,
		.samplerRole = RecipeSamplerRole::linearClamp,
		.shaderBinding = "g_linearClampSampler"},
}};

const std::array<MathRecipeOp, 13> kAccumOps{{
	{.name = "computeHrUv", .gradManifestIds = kAccumHrUvGrads},
	{.name = "computeLrUvJittered"},
	{.name = "computeReprojectedHrUv"},
	{.name = "upscalePrepareColor", .gradManifestIds = kAccumPrepareColorGrads},
	{.name = "lanczos2Resample", .gradManifestIds = kAccumLanczosGrads},
	{.name = "computeMaxKernelWeight", .gradManifestIds = kAccumMaxKernelGrads},
	{.name = "computeKernelBiasWeight",
		.gradManifestIds = kAccumKernelBiasWeightGrads,
		.paramRefs = kAccumVelocityParams},
	{.name = "computeKernelBias", .gradManifestIds = kAccumKernelBiasGrads},
	{.name = "computeUpsampledBoxSampleWeight", .gradManifestIds = kAccumBoxSampleGrads},
	{.name = "normalizeInitialUpsampleSample"},
	{.name = "computeAccumulationQuantizeGate",
		.boundaryOpIds = kAccumQuantizeBounds,
		.gradManifestIds = kAccumQuantizeGrads},
	{.name = "unexposeHistoryColor"},
	{.name = "rectifyReactiveFactor", .gradManifestIds = kAccumRectifyGrads},
}};

const std::array<std::string_view, 1> kAccumLrHrUvGrads{{ "grad_46" }};
const std::array<std::string_view, 1> kAccumLrHrUvBounds{{ "transpose.window_bounds" }};
const std::array<std::string_view, 1> kAccumLrLrUvGrads{{ "grad_56" }};
const std::array<std::string_view, 1> kAccumLrLrUvBounds{{ "transpose.bilinear_weight" }};

const std::array<MathRecipePort, 4> kAccumLrPorts{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingAccumDmaskLocalName},
		.shaderBinding = "g_dmaskLocal"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingAccumDlumaLocalName},
		.shaderBinding = "g_dlumaLocal"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingAccumDmaskName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dmask"},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingAccumDlumaName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output,
		.shaderBinding = "g_dluma"},
}};

const std::array<MathRecipeOp, 2> kAccumLrOps{{
	{.name = "computeHrUv",
		.boundaryOpIds = kAccumLrHrUvBounds,
		.gradManifestIds = kAccumLrHrUvGrads},
	{.name = "computeLrUvJittered",
		.boundaryOpIds = kAccumLrLrUvBounds,
		.gradManifestIds = kAccumLrLrUvGrads},
}};

const std::array<MathRecipeDecl, 2> kTrainingAccumRecipeDecls{{
	{.id = RecipeId{4},
		.recipe = MathRecipe{
			.id = "accum",
			.forwardPassState = kUpscaleAccumulateSharpenState,
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_accumPartial",
			.ports = kAccumPorts,
			.ops = kAccumOps,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.adjointPassState = kTrainingAccumAdjointState,
				.wrapperEntry = "trainingAccumReplay",
				.sourceModule = "kdx/shaders/training_accum_adjoint.comp.slang",
				.note = "静态薄包装 trainingAccumReplay 调 [Differentiable] upscale_math_accumulate "
					"叶子（velocityFactor + 采样后 mask/luma 为 bwd_diff 可微输入）；不运行期生成 shader",
			},
		}},
	{.id = RecipeId{5},
		.recipe = MathRecipe{
			.id = "accum_lr",
			.forwardPassState = kUpscaleAccumulateSharpenState,
			.mode = MathRecipeMode::autogradFunction,
			.primaryOutputBinding = "g_dmask",
			.ports = kAccumLrPorts,
			.ops = kAccumLrOps,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::manualEntry,
				.adjointPassState = kTrainingAccumLrAdjointState,
				.entry = "main",
				.sourceModule = "kdx/shaders/training_accum_lr_adjoint.comp.slang",
				.note = "手写确定性 gather 转置（硬件双线性采样的精确转置，无 bwd_diff）；"
					"不运行期生成 shader",
			},
		}},
}};
// @recipe-data.end recipes

}  // namespace

/**
 * 本数据模块的边界适配器表（pass7 accum 的 STE/曝光/有限归零/归约/量化门/历史 detach）。
 * @return 边界声明 span
 */
export std::span<const BoundaryOpSpec> trainingAccumBoundaryOps() {
	return kTrainingAccumBoundaryOps;
}

/**
 * 本数据模块的 recipe 声明表（门牌 4 accum / 5 accum_lr）。
 * @return recipe 声明 span
 */
export std::span<const MathRecipeDecl> trainingAccumRecipeDecls() {
	return kTrainingAccumRecipeDecls;
}

}  // namespace Knodax
