module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe_catalog 的实现分区（`math_recipe_catalog:impl`）：BoundaryOpSpec 注册表 +
// rcas recipe 静态声明表 + 按 id / 门牌查表；接口 BMI（math_recipe_catalog.cppm）只留
// 纯值类型与声明。
//
// ## 名字单一来源
//
// 表数据里的 pass state / 视图名全部取 `render_graph` 契约常量与 `pass_vocabulary`
// 单源，不抄字符串字面量（名字漂一处 = 「recipe 说 A、图说 B」的静默错）。
// 数据只存 id/名字引用：op 引用 math_ops 名、边界引用 BoundaryOpSpec id、固定梯度引用
// manifest 行 id、参数引用注册表参数名——签名/默认值/源码锚各自真相源单处。
//
// ## 解析锚（Python 检查器 `rules_math_view` 的机器面）
//
// `@recipe-data.begin/end` 之间的常量表是唯一机器面；`tools/checks/rules_math_view.py`
// 解析这两段并与 math_ops.json / upscale_grad_manifest.lua / math_view_catalog /
// 参数注册表对账。改数据不改标记 = 检查器解析不到而报错（不会静默变绿）。

module math_recipe_catalog:impl;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import render_graph;       // kUpscale*/kTraining*/kTonemap 契约常量
import pass_vocabulary;    // kUpscaleRcasState / kTrainingRcasAdjointState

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
const std::array<MathRecipeBinding, 7> kRcasBindings{{
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleDefaultExposureName},
		.usage = RecipeEdgeUsage::sampleRead, .direction = RecipeEdgeDirection::input,
		.external = true},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image, .viewName = kTrainingDlossName},
		.usage = RecipeEdgeUsage::sampleRead, .direction = RecipeEdgeDirection::input},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled1Name},
		.usage = RecipeEdgeUsage::sampleRead, .direction = RecipeEdgeDirection::input,
		.phase = RecipeEdgePhase::phaseA},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kUpscaleInternalUpscaled2Name},
		.usage = RecipeEdgeUsage::sampleRead, .direction = RecipeEdgeDirection::input,
		.phase = RecipeEdgePhase::phaseB},
	{.edge = MathEdgeRef{.kind = MathResourceKind::buffer,
			.viewName = kUpscaleParamBufferName},
		.usage = RecipeEdgeUsage::storageRead, .direction = RecipeEdgeDirection::input},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingRcasDinputName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output},
	{.edge = MathEdgeRef{.kind = MathResourceKind::image,
			.viewName = kTrainingDparamsPartialName},
		.usage = RecipeEdgeUsage::storageImageWrite,
		.direction = RecipeEdgeDirection::output},
}};

const std::array<std::string_view, 7> kRcasMathOps{{
	"upscaleApproxReciprocalDeriv",
	"upscaleRcasLuma2",
	"upscaleRcasNoiseResidual",
	"upscaleRcasNoiseFactor",
	"upscaleRcasRingLobe",
	"upscaleRcasResolve",
	"upscaleRcasFilterColors",
}};

const std::array<std::string_view, 5> kRcasBoundaryIds{{
	"rcas.store_ste",
	"rcas.bitcast_config",
	"rcas.exposure_fallback",
	"rcas.finite_or_zero",
	"rcas.fixed_order_reduction",
}};

const std::array<std::string_view, 6> kRcasGradIds{{
	"grad_51",
	"grad_52",
	"grad_53",
	"grad_54",
	"grad_55",
	"grad_58",
}};

const std::array<std::string_view, 1> kRcasParamRefs{{
	"sharpness",
}};

const std::array<MathRecipeDecl, 1> kRecipeDecls{{
	{.id = RecipeId{1},
		.recipe = MathRecipe{
			.id = "rcas",
			.forwardPassState = kUpscaleRcasState,
			.adjointPassState = kTrainingRcasAdjointState,
			.workgroup = {16u, 16u, 1u},
			.adjointSizeFrom = kTrainingRcasDinputName,
			.adjointAnchorPass = kTonemapState,
			.bindings = kRcasBindings,
			.mathOps = kRcasMathOps,
			.boundaryOpIds = kRcasBoundaryIds,
			.gradManifestIds = kRcasGradIds,
			.paramRefs = kRcasParamRefs,
			.adjoint = MathRecipeAdjoint{
				.kind = RecipeAdjointKind::autoBwdThinWrapper,
				.wrapperEntry = "trainingRcasFilter",
				.sourceModule = "kdx/shaders/training_rcas_adjoint.comp.slang",
				.note = "静态薄包装 trainingRcasFilter 调 [Differentiable] upscaleRcasFilterColors"
					"（规避 Slang 2026.16 imported 函数 bwd_diff 丢导 bug）；不运行期生成 shader",
			},
		}},
}};
// @recipe-data.end recipes

}  // namespace

std::span<const MathRecipeDecl> mathRecipeDecls() { return kRecipeDecls; }

const MathRecipeDecl* findMathRecipeDecl(std::string_view id) {
	for (const MathRecipeDecl& decl : kRecipeDecls)
		if (decl.recipe.id == id)
			return &decl;
	return nullptr;
}

const MathRecipeDecl* mathRecipeDeclById(RecipeId id) {
	const auto raw = static_cast<uint32_t>(id);
	if (raw == 0u || raw > kRecipeDecls.size())
		return nullptr;
	return &kRecipeDecls[raw - 1u];
}

std::vector<std::pair<std::string_view, RecipeId>> mathRecipeIdVocabulary() {
	std::vector<std::pair<std::string_view, RecipeId>> out;
	for (const MathRecipeDecl& decl : kRecipeDecls)
		out.emplace_back(decl.recipe.id, decl.id);
	return out;
}

std::span<const BoundaryOpSpec> boundaryOpDecls() { return kBoundaryOps; }

const BoundaryOpSpec* findBoundaryOpDecl(std::string_view id) {
	for (const BoundaryOpSpec& spec : kBoundaryOps)
		if (spec.id == id)
			return &spec;
	return nullptr;
}

}  // namespace Knodax
