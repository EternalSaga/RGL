/**
 * lua_graph_plan_builder:recipe —— 从 `math_recipe_catalog` + `graph_compiler_recipe` 单源
 * 一次展开全部活跃 recipe 反向 pass（`GraphPlan::materialize_recipe_adjoints`）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 * `:materialize` 管「一条强类型视图规格 → 一个 `RgAttachmentDesc`」；本分区管「按当前图
 * 活跃前向 pass 编译整套反向段 → 逐条伴随 pass 的 op 排队」（走既有 builder 原语
 * `new_pass` / 边方法 / `insert_before`，再交 `applyFeaturePlan`）。两者输入契约与失效形态
 * 不同轴（附件规格错 vs recipe 编译/前置/backprop/幂等拒绝）；同时把 `math_recipe` /
 * `math_recipe_catalog` / `graph_compiler_recipe` 的 import 关在实现分区里。
 *
 * ## P4-B2：唯一生产路径（Lua 不再枚举 recipe id/开关）
 * 不按 recipe id / pass state 手抄表：编译器按图视图选活跃 recipe、逆拓扑排序并产
 * `RgComputeExecutionDesc`；本分区只把 desc 逐项翻成既有 `PassBuilder` 原语（同名/同边序/
 * 同锚点）。幂等/拒绝面按 `decideRecipeMaterialize` 的现有语义逐条判定，但整份先判定再落
 * op：任一条前置不满足/非 backprop = 整份拒绝不落半份图。
 */

module lua_graph_plan_builder:recipe;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import render_graph;            // RgPassKind / RgUsage / RgLoadOp / RgStoreOp / RgAttachmentKind
import render_graph_features;   // RgRefusalCode
import math_view;               // MathEdgeRef / MathResourceKind
import math_recipe;             // MathRecipe / decideRecipeMaterialize
import math_recipe_catalog;     // recipe 声明表 + 门牌词表
import graph_compiler_recipe;    // 纯值反向执行描述推导
import math_view_catalog;       // 逻辑视图 → 物理图附件（spec.name）映射
import pass_vocabulary;         // kUpscalePrepareInputsState（动态色链头图事实解析）

namespace Knodax {
namespace {

/** recipe 图边用途档 → 图 usage（枚举一一映射；穷尽 switch）。 */
RgUsage graphUsageOf(RecipeEdgeUsage usage) {
	switch (usage) {
	case RecipeEdgeUsage::sampleRead: return RgUsage::sampleRead;
	case RecipeEdgeUsage::storageRead: return RgUsage::storageRead;
	case RecipeEdgeUsage::storageImageWrite: return RgUsage::storageImageWrite;
	}
	return RgUsage::sampleRead;
}

/**
 * recipe 视图绑定名 → 图附件名：catalog 的**逻辑视图**经 `spec.name` 映回物理图附件
 * （多逻辑视图别名如 `upscale_intermediate_fp16x1.lumaInstability` → 物理名）。
 * 不在 catalog 的原样返回。
 */
std::string_view graphAttachmentName(std::string_view viewName) {
	if (const ImageViewDecl* image = findImageViewDecl(viewName))
		return image->spec.name;
	if (const BufferViewDecl* buffer = findBufferViewDecl(viewName))
		return buffer->spec.name;
	return viewName;
}

/** 图附件 kind → 数学资源种类。 */
MathResourceKind mathKindOf(RgAttachmentKind kind) {
	if (kind == RgAttachmentKind::buffer)
		return MathResourceKind::buffer;
	return MathResourceKind::image;
}

/** 图附件 extent 基准 → 执行描述 extent 分类。 */
RgComputeExtentBase extentBaseOf(RgAttachmentExtentBase base) {
	switch (base) {
	case RgAttachmentExtentBase::render: return RgComputeExtentBase::render;
	case RgAttachmentExtentBase::swapchain: return RgComputeExtentBase::swapchain;
	}
	return RgComputeExtentBase::render;
}

/**
 * 从当前 GraphPlan 构造最小纯查询面（只收集 recipe 端口/前向/伴随/锚点会问到的附件与
 * pass，不碰设备/不复制整图）。
 */
MathRecipeGraphView buildGraphView(const GraphPlan& plan,
	std::span<const MathRecipe> catalog, std::span<const MathRecipeDecl> decls,
	std::vector<MathRecipeGraphAttachment>& attachments,
	std::vector<std::string_view>& passes, std::string& chainColor) {
	const auto addAttachment = [&](std::string_view name) {
		const RgAttachmentDesc* desc = plan.findAttachment(name);
		if (desc == nullptr)
			return;
		for (const auto& att : attachments)
			if (att.name == name)
				return;
		attachments.push_back(MathRecipeGraphAttachment{.name = desc->name,
			.kind = mathKindOf(desc->kind), .extentBase = extentBaseOf(desc->extentBase)});
	};
	for (const MathRecipeDecl& decl : decls) {
		for (const MathRecipePort& port : decl.recipe.ports) {
			if (port.role == RecipePortRole::externalSlot
				|| port.role == RecipePortRole::sampler)
				continue;
			if (port.role == RecipePortRole::graphView
				&& port.source == RecipeBindingSource::chainColorInput)
				continue;
			addAttachment(graphAttachmentName(port.edge.viewName));
		}
	}
	const auto addPass = [&](std::string_view pass) {
		if (!plan.has_pass(pass))
			return;
		for (std::string_view prior : passes)
			if (prior == pass)
				return;
		passes.push_back(pass);
	};
	for (const MathRecipe& recipe : catalog) {
		addPass(recipe.forwardPassState);
		addPass(recipe.adjoint.adjointPassState);
	}
	addPass(mathRecipeAdjointAnchorPass());
	const auto color = plan.color_input(kUpscalePrepareInputsState);
	if (color.is_ok()) {
		chainColor = std::string{color.value()};
		addAttachment(chainColor);
	}
	return MathRecipeGraphView{.attachments = attachments, .passes = passes,
		.chainColorInput = chainColor};
}

/** 编译拒绝码 → 图拒绝码（不改既有拒绝面：缺前置/missingRole vs 非法声明 invalidEdit）。 */
RgRefusalCode refusalCodeOf(MathRecipeCompileError code) {
	switch (code) {
	case MathRecipeCompileError::invalidRecipe:
	case MathRecipeCompileError::missingDerivativeEntry:
	case MathRecipeCompileError::reflectionMissing:
	case MathRecipeCompileError::missingPushSource:
	case MathRecipeCompileError::pushTypeMismatch:
	case MathRecipeCompileError::workgroupInvalid:
	case MathRecipeCompileError::duplicateBinding:
		return RgRefusalCode::invalidEdit;
	default:
		return RgRefusalCode::missingRole;
	}
}

/** 某 pass 是否已存在（图里或本计划已判定 append 的 pending 集）。 */
bool passPresentIn(const GraphPlan& plan, std::span<const std::string> pending,
	std::string_view pass) {
	if (plan.has_pass(pass))
		return true;
	return std::ranges::any_of(pending, [&](const std::string& name) { return name == pass; });
}

/** 派生前置 pass 的首条缺失说明（图里 + pending 集都算满足）。 */
std::string missingPrerequisite(const GraphPlan& plan, const RgComputeExecutionDesc& desc,
	std::span<const std::string> pending) {
	for (const std::string& prerequisite : desc.prerequisitePassStates)
		if (!passPresentIn(plan, pending, prerequisite))
			return "prerequisite pass '" + prerequisite + "' not in graph";
	return {};
}

/** 一条 desc 的 pass builder 落图（既有 builder 原语；同名/同边序/同锚点）。 */
void emitAdjointPass(GraphPlan& plan, const RgComputeExecutionDesc& desc) {
	Borrowed<PassBuilder> pass = plan.new_pass(desc.passState, RgPassKind::compute);
	pass.p->state(desc.passState);
	pass.p->workgroup(desc.workgroup[0], desc.workgroup[1], desc.workgroup[2]);
	pass.p->size_from(desc.sizeFromAttachment);
	for (const RgRecipeEdgeDesc& edge : desc.edges) {
		if (edge.direction == RecipeEdgeDirection::input) {
			pass.p->input(edge.attachment, graphUsageOf(edge.usage));
		} else {
			pass.p->output(edge.attachment, graphUsageOf(edge.usage), RgLoadOp::load, RgStoreOp::store);
		}
	}
	plan.insert_before(pass, desc.anchorPass);
}

}  // namespace

void GraphPlan::materialize_recipe_adjoints() {
	const auto decls = mathRecipeDecls();
	std::vector<MathRecipe> catalog;
	catalog.reserve(decls.size());
	for (const MathRecipeDecl& item : decls)
		catalog.push_back(item.recipe);
	if (!isValidMathRecipeSet(catalog)) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_recipe_adjoints: recipe catalog declaration is invalid");
		return;
	}
	std::vector<MathRecipeGraphAttachment> attachments;
	std::vector<std::string_view> passes;
	std::string chainColor;
	const MathRecipeGraphView view
		= buildGraphView(*this, catalog, decls, attachments, passes, chainColor);
	const MathRecipeBackwardPlan compiled = compileMathRecipeBackwardPlan(catalog, view);
	if (!compiled.ok) {
		refuseOnce(refusalCodeOf(compiled.refusal.code), compiled.refusal.message);
		return;
	}
	// 先逐条判定（模拟 pending pass 集），任一条拒绝 = 整份不落 op。
	std::vector<RecipeMaterializeAction> actions;
	std::vector<std::string> pending;
	actions.reserve(compiled.descs.size());
	for (const RgComputeExecutionDesc& desc : compiled.descs) {
		const bool passPresent = passPresentIn(*this, pending, desc.passState);
		const std::string missing = missingPrerequisite(*this, desc, pending);
		const RecipeMaterializeAction action
			= decideRecipeMaterialize(backprop(), passPresent, missing.empty());
		if (action == RecipeMaterializeAction::refuseNotBackprop) {
			refuseOnce(RgRefusalCode::missingRole,
				"GraphPlan.materialize_recipe_adjoints: recipe '" + desc.recipeId
					+ "' requires backprop=true (inference graph)");
			return;
		}
		if (action == RecipeMaterializeAction::refuseMissingPrerequisite) {
			refuseOnce(RgRefusalCode::missingRole,
				"GraphPlan.materialize_recipe_adjoints: recipe '" + desc.recipeId
					+ "' missing prerequisite: " + missing);
			return;
		}
		actions.push_back(action);
		if (action == RecipeMaterializeAction::append)
			pending.push_back(desc.passState);
	}
	for (size_t i = 0; i < compiled.descs.size(); ++i)
		if (actions[i] == RecipeMaterializeAction::append)
			emitAdjointPass(*this, compiled.descs[i]);
}

}  // namespace Knodax
