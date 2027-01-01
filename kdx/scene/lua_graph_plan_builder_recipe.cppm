/**
 * lua_graph_plan_builder:recipe —— 从 `math_recipe_catalog` 单源材料化伴随 pass
 * （`GraphPlan::materialize_recipe_adjoint` + `graphPlanRecipeIds`）。
 *
 * ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
 * `:materialize` 管「一条强类型视图规格 → 一个 `RgAttachmentDesc`」；本分区管「一条 pass 级
 * MathRecipe → 一条伴随 pass 的 op 排队」（走既有 builder 原语 `new_pass` / 边方法 /
 * `insert_before`，再交 `applyFeaturePlan`）。两者输入契约与失效形态不同轴（附件规格错 vs
 * recipe 前置/backprop/幂等拒绝）；同时把 `math_recipe` / `math_recipe_catalog` 的 import
 * 关在实现分区里，主接口 import 闭包保持既有基线（不涨）。
 */
module lua_graph_plan_builder:recipe;

import lua_graph_plan_builder;  // clang 不给分区实现单元隐式 import 主接口——必须显式
import kdxstd;
import render_graph;            // RgPassKind / RgUsage / RgLoadOp / RgStoreOp / RgAttachmentKind
import render_graph_features;   // RgRefusalCode
import math_view;               // RecipeId / MathEdgeRef / MathResourceKind
import math_recipe;             // MathRecipe / decideRecipeMaterialize
import math_recipe_catalog;     // recipe 声明表 + 门牌词表
import lua.embed;               // Borrowed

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

/** 附件种类是否与 recipe 边 kind 相容（image 不能指向 buffer/AS；buffer 只能指 buffer）。 */
bool attachmentKindMatches(const RgAttachmentDesc& attachment, MathResourceKind kind) {
	if (kind == MathResourceKind::image)
		return attachment.kind != RgAttachmentKind::buffer
			&& attachment.kind != RgAttachmentKind::accelerationStructure;
	if (kind == MathResourceKind::buffer)
		return attachment.kind == RgAttachmentKind::buffer;
	return false;
}

/**
 * 前置检查（不改图）：前向 pass / 锚点 pass / 非 external 绑定的图附件 / sizeFrom 视图。
 * @param plan 当前 plan 视图
 * @param recipe 待材料化 recipe
 * @return 空串 = 齐备；否则第一条缺失说明（含缺什么）
 */
std::string missingPrerequisite(const GraphPlan& plan, const MathRecipe& recipe) {
	if (!plan.has_pass(recipe.forwardPassState))
		return "forward pass '" + std::string{recipe.forwardPassState} + "' not in graph";
	if (!plan.has_pass(recipe.adjointAnchorPass))
		return "anchor pass '" + std::string{recipe.adjointAnchorPass} + "' not in graph";
	for (const MathRecipeBinding& binding : recipe.bindings) {
		if (binding.external)
			continue;
		const RgAttachmentDesc* attachment = plan.findAttachment(binding.edge.viewName);
		if (attachment == nullptr)
			return "view '" + std::string{binding.edge.viewName} + "' not in graph";
		if (!attachmentKindMatches(*attachment, binding.edge.kind))
			return "view '" + std::string{binding.edge.viewName}
				+ "' kind does not match recipe edge kind";
	}
	const RgAttachmentDesc* sizeFrom = plan.findAttachment(recipe.adjointSizeFrom);
	if (sizeFrom == nullptr)
		return "sizeFrom view '" + std::string{recipe.adjointSizeFrom} + "' not in graph";
	if (sizeFrom->kind == RgAttachmentKind::buffer
		|| sizeFrom->kind == RgAttachmentKind::accelerationStructure)
		return "sizeFrom view '" + std::string{recipe.adjointSizeFrom} + "' is not an image";
	return {};
}

/** 按 recipe 的绑定顺序，把非 external 绑定依次挂到 pass builder 上。 */
void wireRecipeBindings(PassBuilder& pass, const MathRecipe& recipe) {
	for (const MathRecipeBinding& binding : recipe.bindings) {
		if (binding.external)
			continue;
		if (binding.direction == RecipeEdgeDirection::input) {
			pass.input(binding.edge.viewName, graphUsageOf(binding.usage));
		} else {
			pass.output(binding.edge.viewName, graphUsageOf(binding.usage), RgLoadOp::load,
				RgStoreOp::store);
		}
	}
}

}  // namespace

void GraphPlan::materialize_recipe_adjoint(RecipeId recipeId) {
	const MathRecipeDecl* decl = mathRecipeDeclById(recipeId);
	if (decl == nullptr) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_recipe_adjoint: unknown RecipeId");
		return;
	}
	const MathRecipe& recipe = decl->recipe;
	if (!isValidMathRecipe(recipe)) {
		refuseOnce(RgRefusalCode::invalidEdit,
			"GraphPlan.materialize_recipe_adjoint: recipe '" + std::string{recipe.id}
				+ "' declaration is invalid");
		return;
	}
	const bool passPresent = has_pass(recipe.adjointPassState);
	const std::string missing = missingPrerequisite(*this, recipe);
	const RecipeMaterializeAction action
		= decideRecipeMaterialize(backprop(), passPresent, missing.empty());
	switch (action) {
	case RecipeMaterializeAction::append:
		break;
	case RecipeMaterializeAction::noopAlreadyPresent:
		return;
	case RecipeMaterializeAction::refuseNotBackprop:
		refuseOnce(RgRefusalCode::missingRole,
			"GraphPlan.materialize_recipe_adjoint: recipe '" + std::string{recipe.id}
				+ "' requires backprop=true (inference graph)");
		return;
	case RecipeMaterializeAction::refuseMissingPrerequisite:
		refuseOnce(RgRefusalCode::missingRole,
			"GraphPlan.materialize_recipe_adjoint: recipe '" + std::string{recipe.id}
				+ "' missing prerequisite: " + missing);
		return;
	}
	Borrowed<PassBuilder> pass = new_pass(recipe.adjointPassState, RgPassKind::compute);
	pass.p->state(recipe.adjointPassState);
	pass.p->workgroup(recipe.workgroup[0], recipe.workgroup[1], recipe.workgroup[2]);
	pass.p->size_from(recipe.adjointSizeFrom);
	wireRecipeBindings(*pass.p, recipe);
	insert_before(pass, recipe.adjointAnchorPass);
}

/** `graphPlanRecipeIds` 定义（接口注释见 lua_graph_plan_builder.cppm）。 */
std::vector<NamedRecipeId> graphPlanRecipeIds() {
	std::vector<NamedRecipeId> out;
	for (const auto& [name, id] : mathRecipeIdVocabulary())
		out.push_back(NamedRecipeId{.name = name, .id = id});
	return out;
}

}  // namespace Knodax
