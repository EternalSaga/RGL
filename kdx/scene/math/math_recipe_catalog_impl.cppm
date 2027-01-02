module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe_catalog 的实现分区（`math_recipe_catalog:impl`）：rcas 参考臂的 BoundaryOpSpec
// 注册表 + rcas recipe 静态声明表 + 全表按 id / 门牌查表；接口 BMI（math_recipe_catalog.cppm）
// 只留纯值类型与声明。
//
// ## 分区布局（拆的判据 = 职责边界，不是文件余量）
//
//  · 本文件（`:impl`）：rcas 参考臂（pass8）+ 全表合并查表；
//  · `:training_mask`（pass5 reactivity / pass6 instability 遮罩 seed 链 + 共享转置边界）；
//  · `:training_accum`（pass7 accum / accum_lr 双伴随 + 它们的前置依赖）。
// 两训练分区的 recipe 与边界声明表在第一次查表时随本文件拼成连续表（`mathRecipeDecls()` /
// `boundaryOpDecls()` 仍返回单一 span，门牌序 = rcas(1) → reactivity(2) → instability(3) →
// accum(4) → accum_lr(5)）；接口不 re-export 分区（先例 = `math_view_catalog:training`）。
//
// ## 声明形状（P4-B1：PyTorch 式端口 + op 归属，派生字段退场）
//
// recipe 只声明：前向端口（含 shaderBinding/role/phaseRole/phaseGroup）+ 有序 op（归属
// 边界/梯度行/参数）+ adjoint 内核身份（adjointPassState/sourceModule/kind/entry/
// wrapperEntry 单处常量）+ primaryOutputBinding。workgroup/sizeFrom/anchor/前置依赖/
// 反向边表/游离边界与梯度/参数平铺清单全部由 `math_recipe_compiler` 从图视图 + 反射元数据
// + 归属并集派生；正向/反向图边顺序 = 端口声明顺序。
//
// ## 解析锚（Python 检查器 `rules_math_view` 的机器面）
//
// `@recipe-data.begin/end` 之间的常量表是唯一机器面（三份目录文件的边界/recipe 标记区 +
// 本文件的 `lossReductionOps` 标记区一起解析）；`tools/checks/rules_math_view.py` 解析并与
// math_ops.json / upscale_grad_manifest.lua / math_view_catalog / 参数注册表 / 反射执行
// 元数据对账。改数据不改标记 = 检查器解析不到而报错（不会静默变绿）。

module math_recipe_catalog:impl;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import :training_mask;   // 兄弟实现分区：pass5/6 遮罩 seed 链 recipe + 边界 + 共享转置边界
import :training_accum;  // 兄弟实现分区：pass7 accum / accum_lr 双伴随 recipe + 边界
import render_graph;       // kUpscale*/kTraining*PassName*/kTonemap 契约常量（训练 state 等价名暂用 PassName，Stage 4 迁出时换 training_pass_states）
import pass_vocabulary;    // kUpscaleRcasState

// 兄弟实现分区暴露的 accessor（非 export：模块内 linkage；接口不 re-export 分区）。
namespace Knodax {
/** `:training_mask` 分区的边界适配器表（pass5/6 + 共享转置）。 */
std::span<const BoundaryOpSpec> trainingMaskBoundaryOps();
/** `:training_mask` 分区的 recipe 声明表（reactivity / instability）。 */
std::span<const MathRecipeDecl> trainingMaskRecipeDecls();
/** `:training_accum` 分区的边界适配器表（pass7 双伴随）。 */
std::span<const BoundaryOpSpec> trainingAccumBoundaryOps();
/** `:training_accum` 分区的 recipe 声明表（accum / accum_lr）。 */
std::span<const MathRecipeDecl> trainingAccumRecipeDecls();
}  // namespace Knodax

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
				.adjointPassState = kTrainingRcasAdjointPassName,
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
	{.passState = kTrainingLossPassName,
		.sourceFile = "kdx/shaders/training_loss.comp.slang",
		.sourceAnchor = "const float invNormalizer = 1.0 / (3.0 * float(push.width) * float(push.height));",
		.role = MathReductionOpRole::loss,
		.note = "L2 占位 loss + dL/dout；块内 groupshared 固定 stride 128→1 归约（第一段固定顺序）"},
	{.passState = kTrainingLossReducePassName,
		.sourceFile = "kdx/shaders/training_loss_reduce.comp.slang",
		.sourceAnchor = "g_lossScalar[0] = scalar;",
		.role = MathReductionOpRole::lossReduce,
		.note = "单线程固定遍历顺序二段归约（无 float 原子；l2/l2_temporal 共用）"},
	{.passState = kTrainingDparamsReducePassName,
		.sourceFile = "kdx/shaders/training_dparams_reduce.comp.slang",
		.sourceAnchor = "grads.velocityFactor = gAcc.x + accumVelocity;",
		.role = MathReductionOpRole::dparamsReduce,
		.note = "固定遍历顺序三段归约 rcas→accum→reactivity（无 float 原子；合字段顺序写死）"},
}};
// @recipe-data.end lossReductionOps

/** 把一段 range（std::array / std::span）追加进 vector（分区表拼连续表的唯一写法）。 */
template <typename T, typename Range>
void appendSpan(std::vector<T>& out, const Range& range) {
	out.insert(out.end(), range.begin(), range.end());
}

/** 全表（rcas → training_mask → training_accum）连续数组：首次查表时拼一次。 */
const std::vector<BoundaryOpSpec>& allBoundaryOps() {
	static const std::vector<BoundaryOpSpec> ops = [] {
		std::vector<BoundaryOpSpec> out;
		appendSpan(out, kBoundaryOps);
		appendSpan(out, trainingMaskBoundaryOps());
		appendSpan(out, trainingAccumBoundaryOps());
		return out;
	}();
	return ops;
}

/** 全表（rcas → training_mask → training_accum）recipe 声明连续数组（门牌序 = 声明序）。 */
const std::vector<MathRecipeDecl>& allRecipeDecls() {
	static const std::vector<MathRecipeDecl> decls = [] {
		std::vector<MathRecipeDecl> out;
		appendSpan(out, kRecipeDecls);
		appendSpan(out, trainingMaskRecipeDecls());
		appendSpan(out, trainingAccumRecipeDecls());
		return out;
	}();
	return decls;
}

}  // namespace

std::span<const MathRecipeDecl> mathRecipeDecls() { return allRecipeDecls(); }

const MathRecipeDecl* findMathRecipeDecl(std::string_view id) {
	for (const MathRecipeDecl& decl : allRecipeDecls())
		if (decl.recipe.id == id)
			return &decl;
	return nullptr;
}

const MathRecipeDecl* mathRecipeDeclById(RecipeId id) {
	const auto raw = static_cast<uint32_t>(id);
	if (raw == 0u || raw > allRecipeDecls().size())
		return nullptr;
	return &allRecipeDecls()[raw - 1u];
}

std::span<const BoundaryOpSpec> boundaryOpDecls() { return allBoundaryOps(); }

const BoundaryOpSpec* findBoundaryOpDecl(std::string_view id) {
	for (const BoundaryOpSpec& spec : allBoundaryOps())
		if (spec.id == id)
			return &spec;
	return nullptr;
}

std::span<const MathReductionOpSpec> mathReductionOpDecls() { return kLossReductionOps; }

const MathReductionOpSpec* findMathReductionOpDecl(std::string_view passState) {
	for (const MathReductionOpSpec& spec : kLossReductionOps)
		if (spec.passState == passState)
			return &spec;
	return nullptr;
}

}  // namespace Knodax
