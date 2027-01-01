module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe 的实现分区（`math_recipe:impl`）：校验器本体与 materialize 决策；
// 接口 BMI（math_recipe.cppm）只留纯值类型与声明。
module math_recipe:impl;

import kdxstd;
import math_view;
import math_recipe;

namespace Knodax {
namespace {

/** 定长枚举值域判定（拦越界脏值）。 */
template <typename E>
bool inEnumRange(E value, E last) {
	return static_cast<uint8_t>(value) <= static_cast<uint8_t>(last);
}

/** 名字清单：每项非空且清单内唯一。 */
bool uniqueNonEmptyNames(std::span<const std::string_view> names, bool requireNonEmpty) {
	if (requireNonEmpty && names.empty())
		return false;
	for (size_t i = 0; i < names.size(); ++i) {
		if (names[i].empty())
			return false;
		for (size_t j = i + 1; j < names.size(); ++j)
			if (names[i] == names[j])
				return false;
	}
	return true;
}

/** 绑定使用档与方向是否相容（sampleRead/storageRead 只能输入；storageImageWrite 只能输出）。 */
bool usageMatchesDirection(const MathRecipeBinding& binding) {
	if (binding.direction == RecipeEdgeDirection::output)
		return binding.usage == RecipeEdgeUsage::storageImageWrite;
	return binding.usage == RecipeEdgeUsage::sampleRead
		|| binding.usage == RecipeEdgeUsage::storageRead;
}

/** 绑定用途与资源种类是否相容（buffer 读 storageRead；image 读 sampleRead / 写 storageImageWrite）。 */
bool usageMatchesKind(const MathRecipeBinding& binding) {
	switch (binding.edge.kind) {
	case MathResourceKind::image:
		return binding.usage != RecipeEdgeUsage::storageRead;
	case MathResourceKind::buffer:
		return binding.usage == RecipeEdgeUsage::storageRead
			&& binding.direction == RecipeEdgeDirection::input;
	case MathResourceKind::param:
		return false;
	}
	return false;
}

/** 绑定重复判据：同 (direction, usage, viewName) 不允许出现两次。 */
bool duplicateBinding(const MathRecipe& recipe) {
	for (size_t i = 0; i < recipe.bindings.size(); ++i) {
		const MathRecipeBinding& a = recipe.bindings[i];
		for (size_t j = i + 1; j < recipe.bindings.size(); ++j) {
			const MathRecipeBinding& b = recipe.bindings[j];
			if (a.direction == b.direction && a.usage == b.usage
				&& a.edge.viewName == b.edge.viewName)
				return true;
		}
	}
	return false;
}

/** 相位别名成对判据：phaseA 计数必须等于 phaseB 计数（0 也合法 = 无相位边）。 */
bool phasePairsBalanced(std::span<const MathRecipeBinding> bindings) {
	uint32_t countA = 0;
	uint32_t countB = 0;
	for (const MathRecipeBinding& binding : bindings) {
		if (binding.phase == RecipeEdgePhase::phaseA)
			++countA;
		else if (binding.phase == RecipeEdgePhase::phaseB)
			++countB;
	}
	return countA == countB;
}

/** 绑定枚举值域与字段语义。 */
bool validBindingSemantics(const MathRecipeBinding& binding) {
	if (!inEnumRange(binding.usage, RecipeEdgeUsage::storageImageWrite))
		return false;
	if (!inEnumRange(binding.direction, RecipeEdgeDirection::output))
		return false;
	if (!inEnumRange(binding.phase, RecipeEdgePhase::phaseB))
		return false;
	if (!isValidMathEdgeRef(binding.edge))
		return false;
	if (!usageMatchesDirection(binding) || !usageMatchesKind(binding))
		return false;
	if (binding.external) {
		if (binding.direction != RecipeEdgeDirection::input
			|| binding.phase != RecipeEdgePhase::single
			|| binding.usage != RecipeEdgeUsage::sampleRead)
			return false;
	}
	if (binding.phase != RecipeEdgePhase::single) {
		if (binding.external || binding.direction != RecipeEdgeDirection::input
			|| binding.usage != RecipeEdgeUsage::sampleRead
			|| binding.edge.kind != MathResourceKind::image)
			return false;
	}
	return true;
}

}  // namespace

bool isValidMathRecipeBinding(const MathRecipeBinding& binding) {
	return validBindingSemantics(binding);
}

bool isValidMathRecipeAdjoint(const MathRecipeAdjoint& adjoint) {
	if (!inEnumRange(adjoint.kind, RecipeAdjointKind::nonDiff))
		return false;
	if (adjoint.sourceModule.empty() || adjoint.note.empty())
		return false;
	if (adjoint.kind == RecipeAdjointKind::manualEntry)
		return !adjoint.entry.empty() && adjoint.wrapperEntry.empty();
	if (adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper)
		return adjoint.entry.empty() && !adjoint.wrapperEntry.empty();
	return adjoint.entry.empty() && adjoint.wrapperEntry.empty();
}

bool isValidMathRecipe(const MathRecipe& recipe) {
	if (recipe.id.empty() || recipe.forwardPassState.empty()
		|| recipe.adjointPassState.empty() || recipe.adjointSizeFrom.empty()
		|| recipe.adjointAnchorPass.empty())
		return false;
	for (uint16_t axis : recipe.workgroup)
		if (axis == 0u)
			return false;
	if (recipe.bindings.empty() || recipe.mathOps.empty() || recipe.boundaryOpIds.empty()
		|| recipe.gradManifestIds.empty())
		return false;
	for (const MathRecipeBinding& binding : recipe.bindings)
		if (!isValidMathRecipeBinding(binding))
			return false;
	if (duplicateBinding(recipe) || !phasePairsBalanced(recipe.bindings))
		return false;
	if (!uniqueNonEmptyNames(recipe.mathOps, true)
		|| !uniqueNonEmptyNames(recipe.boundaryOpIds, true)
		|| !uniqueNonEmptyNames(recipe.gradManifestIds, true)
		|| !uniqueNonEmptyNames(recipe.paramRefs, false))
		return false;
	return isValidMathRecipeAdjoint(recipe.adjoint);
}

bool isValidMathRecipeSet(std::span<const MathRecipe> recipes) {
	for (size_t i = 0; i < recipes.size(); ++i) {
		if (!isValidMathRecipe(recipes[i]))
			return false;
		for (size_t j = i + 1; j < recipes.size(); ++j)
			if (recipes[i].id == recipes[j].id)
				return false;
	}
	return true;
}

RecipeMaterializeAction decideRecipeMaterialize(bool backprop, bool passPresent,
	bool prerequisitesOk) {
	if (!backprop)
		return RecipeMaterializeAction::refuseNotBackprop;
	if (passPresent)
		return RecipeMaterializeAction::noopAlreadyPresent;
	if (!prerequisitesOk)
		return RecipeMaterializeAction::refuseMissingPrerequisite;
	return RecipeMaterializeAction::append;
}

}  // namespace Knodax
