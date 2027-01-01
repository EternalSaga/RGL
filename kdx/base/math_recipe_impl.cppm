module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe 的实现分区（`math_recipe:impl`）：校验器本体、归属并集派生与 materialize 决策；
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

/** 图边使用档与方向是否相容。 */
bool usageMatchesDirection(const MathRecipePort& port) {
	if (port.direction == RecipeEdgeDirection::output)
		return port.usage == RecipeEdgeUsage::storageImageWrite;
	return port.usage == RecipeEdgeUsage::sampleRead
		|| port.usage == RecipeEdgeUsage::storageRead;
}

/** 图边用途与资源种类是否相容。 */
bool usageMatchesKind(const MathRecipePort& port) {
	switch (port.edge.kind) {
	case MathResourceKind::image:
		return port.usage != RecipeEdgeUsage::storageRead;
	case MathResourceKind::buffer:
		return port.usage == RecipeEdgeUsage::storageRead
			&& port.direction == RecipeEdgeDirection::input;
	case MathResourceKind::param:
		return false;
	}
	return false;
}

/** graphView 角色的语义（原图边绑定口径 + 相位/角色一致性）。 */
bool validGraphViewSemantics(const MathRecipePort& port) {
	if (port.externalSlot != RecipeExternalSlot::none
		|| port.samplerRole != RecipeSamplerRole::none)
		return false;
	if (!usageMatchesDirection(port) || !usageMatchesKind(port))
		return false;
	const bool phased = port.phase != RecipeEdgePhase::single;
	if (phased) {
		if (port.direction != RecipeEdgeDirection::input
			|| port.usage != RecipeEdgeUsage::sampleRead
			|| port.edge.kind != MathResourceKind::image
			|| port.phaseRole == RecipePhaseRole::none
			|| port.phaseGroup == RecipePhaseGroup::none)
			return false;
	} else if (port.phaseRole != RecipePhaseRole::none
		|| port.phaseGroup != RecipePhaseGroup::none) {
		return false;
	}
	if (port.source != RecipeBindingSource::chainColorInput)
		return port.edge.viewName != kRecipeChainColorInputRole
			&& port.edge.viewName != kRecipeSamplerRoleName;
	return !phased && port.direction == RecipeEdgeDirection::input
		&& port.usage == RecipeEdgeUsage::sampleRead
		&& port.edge.kind == MathResourceKind::image
		&& port.edge.viewName == kRecipeChainColorInputRole;
}

/** paramBuffer 角色语义（图边 = buffer storageRead 输入、非相位、catalogView）。 */
bool validParamBufferSemantics(const MathRecipePort& port) {
	return port.externalSlot == RecipeExternalSlot::none
		&& port.samplerRole == RecipeSamplerRole::none
		&& port.source == RecipeBindingSource::catalogView
		&& port.edge.kind == MathResourceKind::buffer
		&& port.direction == RecipeEdgeDirection::input
		&& port.usage == RecipeEdgeUsage::storageRead
		&& port.phase == RecipeEdgePhase::single
		&& port.phaseRole == RecipePhaseRole::none
		&& port.phaseGroup == RecipePhaseGroup::none
		&& port.edge.viewName != kRecipeChainColorInputRole
		&& port.edge.viewName != kRecipeSamplerRoleName;
}

/** externalSlot 角色语义（非图边外部固定槽；viewName 由目录/角色解析器核对）。 */
bool validExternalSlotSemantics(const MathRecipePort& port) {
	return port.externalSlot != RecipeExternalSlot::none
		&& port.samplerRole == RecipeSamplerRole::none
		&& port.source == RecipeBindingSource::catalogView
		&& port.edge.kind == MathResourceKind::image
		&& port.direction == RecipeEdgeDirection::input
		&& port.usage == RecipeEdgeUsage::sampleRead
		&& port.phase == RecipeEdgePhase::single
		&& port.phaseRole == RecipePhaseRole::none
		&& port.phaseGroup == RecipePhaseGroup::none
		&& port.edge.viewName != kRecipeChainColorInputRole
		&& port.edge.viewName != kRecipeSamplerRoleName;
}

/** sampler 角色语义（非图边采样器端口；viewName 恰是角色占位名）。 */
bool validSamplerSemantics(const MathRecipePort& port) {
	return port.externalSlot == RecipeExternalSlot::none
		&& port.samplerRole != RecipeSamplerRole::none
		&& port.source == RecipeBindingSource::catalogView
		&& port.edge.kind == MathResourceKind::image
		&& port.direction == RecipeEdgeDirection::input
		&& port.usage == RecipeEdgeUsage::sampleRead
		&& port.phase == RecipeEdgePhase::single
		&& port.phaseRole == RecipePhaseRole::none
		&& port.phaseGroup == RecipePhaseGroup::none
		&& port.edge.viewName == kRecipeSamplerRoleName;
}

/** 显式边策略语义：normal 恒合法；historyDetach 只允许历史相位读（graphView + input +
 *  sampleRead + image + catalogView 的相位对）。 */
bool edgePolicySemantics(const MathRecipePort& port) {
	if (port.edgePolicy == RecipeEdgePolicy::normal)
		return true;
	if (port.edgePolicy != RecipeEdgePolicy::historyDetach)
		return false;
	return port.role == RecipePortRole::graphView
		&& port.direction == RecipeEdgeDirection::input
		&& port.usage == RecipeEdgeUsage::sampleRead
		&& port.edge.kind == MathResourceKind::image
		&& port.source == RecipeBindingSource::catalogView
		&& port.phase != RecipeEdgePhase::single
		&& port.phaseRole != RecipePhaseRole::none
		&& port.phaseGroup != RecipePhaseGroup::none
		&& port.externalSlot == RecipeExternalSlot::none
		&& port.samplerRole == RecipeSamplerRole::none;
}

/** 端口枚举值域 + 角色语义组合判据。 */
bool validPortSemantics(const MathRecipePort& port) {
	if (!inEnumRange(port.usage, RecipeEdgeUsage::storageImageWrite)
		|| !inEnumRange(port.direction, RecipeEdgeDirection::output)
		|| !inEnumRange(port.phase, RecipeEdgePhase::phaseB)
		|| !inEnumRange(port.edgePolicy, RecipeEdgePolicy::historyDetach)
		|| !inEnumRange(port.phaseRole, RecipePhaseRole::opposite)
		|| !inEnumRange(port.phaseGroup, RecipePhaseGroup::currentLuma)
		|| !inEnumRange(port.source, RecipeBindingSource::chainColorInput)
		|| !inEnumRange(port.role, RecipePortRole::sampler)
		|| !inEnumRange(port.externalSlot, RecipeExternalSlot::reactivityMask)
		|| !inEnumRange(port.samplerRole, RecipeSamplerRole::linearClamp))
		return false;
	if (port.shaderBinding.empty() || !isValidMathEdgeRef(port.edge))
		return false;
	if (!uniqueNonEmptyNames(port.boundaryOpIds, false)
		|| !uniqueNonEmptyNames(port.gradManifestIds, false))
		return false;
	if (!edgePolicySemantics(port))
		return false;
	switch (port.role) {
	case RecipePortRole::graphView: return validGraphViewSemantics(port);
	case RecipePortRole::paramBuffer: return validParamBufferSemantics(port);
	case RecipePortRole::externalSlot: return validExternalSlotSemantics(port);
	case RecipePortRole::sampler: return validSamplerSemantics(port);
	}
	return false;
}

/** 绑定重复判据：同 (direction, usage, viewName) 不允许出现两次。 */
bool duplicatePort(const MathRecipe& recipe) {
	for (size_t i = 0; i < recipe.ports.size(); ++i) {
		for (size_t j = i + 1; j < recipe.ports.size(); ++j) {
			const MathRecipePort& a = recipe.ports[i];
			const MathRecipePort& b = recipe.ports[j];
			if (a.direction == b.direction && a.usage == b.usage
				&& a.edge.viewName == b.edge.viewName)
				return true;
		}
	}
	return false;
}

/** 视图族前缀：`*_1`（phaseA）/ `*_2`（phaseB）去掉末字符；后缀不符 = 空串。 */
std::string_view phaseFamilyPrefix(std::string_view viewName, char suffix) {
	if (viewName.size() < 3 || viewName.back() != suffix)
		return {};
	const std::string_view prefix = viewName.substr(0, viewName.size() - 1);
	if (prefix.back() != '_')
		return {};
	return prefix;
}

/** 单端口覆盖：非相位端口（phaseRole/phaseGroup 必须 none）。 */
bool singlePortCoverageValid(const MathRecipePort& port) {
	return port.phase == RecipeEdgePhase::single
		&& port.phaseRole == RecipePhaseRole::none
		&& port.phaseGroup == RecipePhaseGroup::none;
}

/** 相位对覆盖：紧邻同族 phaseA/phaseB、共享 phaseRole/phaseGroup/edgePolicy 且同族前缀不重复。 */
bool phasePairCoverageValid(const MathRecipePort& a, const MathRecipePort& b,
	std::vector<std::string_view>& seenPrefixes) {
	if (a.phase != RecipeEdgePhase::phaseA || b.phase != RecipeEdgePhase::phaseB)
		return false;
	if (a.phaseRole == RecipePhaseRole::none || a.phaseRole != b.phaseRole
		|| a.phaseGroup == RecipePhaseGroup::none || a.phaseGroup != b.phaseGroup
		|| a.edgePolicy != b.edgePolicy)
		return false;
	const std::string_view prefixA = phaseFamilyPrefix(a.edge.viewName, '1');
	const std::string_view prefixB = phaseFamilyPrefix(b.edge.viewName, '2');
	if (prefixA.empty() || prefixA != prefixB)
		return false;
	for (std::string_view prior : seenPrefixes)
		if (prior == prefixA)
			return false;
	seenPrefixes.push_back(prefixA);
	return true;
}

/** 从一个起点收集同 shaderBinding 的端口下标组。 */
std::vector<size_t> bindingGroupIndices(std::span<const MathRecipePort> ports, size_t i) {
	std::vector<size_t> group{ i };
	for (size_t j = i + 1; j < ports.size(); ++j)
		if (ports[j].shaderBinding == ports[i].shaderBinding)
			group.push_back(j);
	return group;
}

/** 校验 i 处覆盖组并标记 consumed；失败返回 false。 */
bool validateCoverageGroup(std::span<const MathRecipePort> ports, size_t i,
	const std::vector<size_t>& group, std::vector<uint8_t>& consumed,
	std::vector<std::string_view>& seenPrefixes) {
	if (group.size() == 1u) {
		if (!singlePortCoverageValid(ports[i]))
			return false;
		consumed[i] = 1u;
		return true;
	}
	if (group.size() != 2u || group[1] != i + 1
		|| !phasePairCoverageValid(ports[i], ports[i + 1], seenPrefixes))
		return false;
	consumed[i] = 1u;
	consumed[i + 1] = 1u;
	return true;
}

/**
 * shaderBinding 覆盖唯一性 + 相位族配对（同一 shaderBinding 只能被一个端口覆盖，或被
 * 一对紧邻同族 phaseA/phaseB 端口共享；同族前缀不得重复）。
 */
bool portCoverageValid(std::span<const MathRecipePort> ports) {
	std::vector<uint8_t> consumed(ports.size(), 0u);
	std::vector<std::string_view> seenPrefixes;
	for (size_t i = 0; i < ports.size(); ++i)
		if (consumed[i] == 0u
			&& !validateCoverageGroup(ports, i, bindingGroupIndices(ports, i), consumed,
				seenPrefixes))
			return false;
	return true;
}

/** primaryOutputBinding 恰命中一个输出端口，且它的 shaderBinding 是单端口覆盖。 */
bool primaryOutputValid(const MathRecipe& recipe) {
	if (recipe.primaryOutputBinding.empty())
		return false;
	size_t hits = 0;
	for (const MathRecipePort& port : recipe.ports)
		if (port.direction == RecipeEdgeDirection::output
			&& port.shaderBinding == recipe.primaryOutputBinding)
			++hits;
	if (hits != 1u)
		return false;
	for (const MathRecipePort& port : recipe.ports)
		if (port.shaderBinding == recipe.primaryOutputBinding)
			if (port.phase != RecipeEdgePhase::single)
				return false;
	return true;
}

/** 归属并集派生（op → 端口；去重 + 字典序）。 */
using ListOfSpans = std::vector<std::span<const std::string_view>>;
/** 归属并集派生（op → 端口；去重 + 字典序）。 */
std::vector<std::string_view> deriveUnion(const ListOfSpans& opSpans,
	const ListOfSpans& portSpans) {
	std::vector<std::string_view> out;
	const auto append = [&out](std::span<const std::string_view> items) {
		for (std::string_view item : items)
			out.push_back(item);
	};
	for (const auto& span : opSpans)
		append(span);
	for (const auto& span : portSpans)
		append(span);
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

}  // namespace

bool isValidMathRecipePort(const MathRecipePort& port) {
	return validPortSemantics(port);
}

bool isValidMathRecipeOp(const MathRecipeOp& op) {
	return !op.name.empty() && uniqueNonEmptyNames(op.boundaryOpIds, false)
		&& uniqueNonEmptyNames(op.gradManifestIds, false)
		&& uniqueNonEmptyNames(op.paramRefs, false);
}

bool isValidMathRecipeAdjoint(const MathRecipeAdjoint& adjoint) {
	if (!inEnumRange(adjoint.kind, RecipeAdjointKind::nonDiff))
		return false;
	if (adjoint.adjointPassState.empty() || adjoint.sourceModule.empty()
		|| adjoint.note.empty())
		return false;
	if (adjoint.kind == RecipeAdjointKind::manualEntry)
		return !adjoint.entry.empty() && adjoint.wrapperEntry.empty();
	if (adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper)
		return adjoint.entry.empty() && !adjoint.wrapperEntry.empty();
	return adjoint.entry.empty() && adjoint.wrapperEntry.empty();
}

/** recipe 头部字段 / 模式 / adjoint 政策自洽。 */
bool recipeHeaderValid(const MathRecipe& recipe) {
	if (recipe.id.empty() || recipe.forwardPassState.empty()
		|| recipe.primaryOutputBinding.empty())
		return false;
	if (!inEnumRange(recipe.mode, MathRecipeMode::autogradFunction)
		|| !isValidMathRecipeAdjoint(recipe.adjoint))
		return false;
	return recipe.mode != MathRecipeMode::autogradFunction
		|| recipe.adjoint.kind != RecipeAdjointKind::nonDiff;
}

/** 端口声明完备 + shaderBinding 覆盖 + 主输出唯一。 */
bool portsValid(const MathRecipe& recipe) {
	if (recipe.ports.empty())
		return false;
	for (const MathRecipePort& port : recipe.ports)
		if (!isValidMathRecipePort(port))
			return false;
	return !duplicatePort(recipe) && portCoverageValid(recipe.ports)
		&& primaryOutputValid(recipe);
}

/** op 声明完备 + name 唯一。 */
bool opsValid(const MathRecipe& recipe) {
	if (recipe.ops.empty())
		return false;
	for (const MathRecipeOp& op : recipe.ops)
		if (!isValidMathRecipeOp(op))
			return false;
	for (size_t i = 0; i < recipe.ops.size(); ++i)
		for (size_t j = i + 1; j < recipe.ops.size(); ++j)
			if (recipe.ops[i].name == recipe.ops[j].name)
				return false;
	return true;
}

bool isValidMathRecipe(const MathRecipe& recipe) {
	if (!recipeHeaderValid(recipe) || !portsValid(recipe) || !opsValid(recipe))
		return false;
	return !mathRecipeBoundaryOpIds(recipe).empty()
		&& !mathRecipeGradManifestIds(recipe).empty();
}

bool isValidMathRecipeSet(std::span<const MathRecipe> recipes) {
	for (size_t i = 0; i < recipes.size(); ++i) {
		if (!isValidMathRecipe(recipes[i]))
			return false;
		for (size_t j = i + 1; j < recipes.size(); ++j)
			if (recipes[i].id == recipes[j].id
				|| recipes[i].adjoint.adjointPassState
					== recipes[j].adjoint.adjointPassState)
				return false;
	}
	return true;
}

std::vector<std::string_view> mathRecipeBoundaryOpIds(const MathRecipe& recipe) {
	ListOfSpans ops;
	ops.reserve(recipe.ops.size());
	for (const MathRecipeOp& op : recipe.ops)
		ops.push_back(op.boundaryOpIds);
	ListOfSpans ports;
	ports.reserve(recipe.ports.size());
	for (const MathRecipePort& port : recipe.ports)
		ports.push_back(port.boundaryOpIds);
	return deriveUnion(ops, ports);
}

std::vector<std::string_view> mathRecipeGradManifestIds(const MathRecipe& recipe) {
	ListOfSpans ops;
	ops.reserve(recipe.ops.size());
	for (const MathRecipeOp& op : recipe.ops)
		ops.push_back(op.gradManifestIds);
	ListOfSpans ports;
	ports.reserve(recipe.ports.size());
	for (const MathRecipePort& port : recipe.ports)
		ports.push_back(port.gradManifestIds);
	return deriveUnion(ops, ports);
}

std::vector<std::string_view> mathRecipeParamRefs(const MathRecipe& recipe) {
	ListOfSpans ops;
	ops.reserve(recipe.ops.size());
	for (const MathRecipeOp& op : recipe.ops)
		ops.push_back(op.paramRefs);
	static const std::vector<std::span<const std::string_view>> kNoPortParams;
	return deriveUnion(ops, kNoPortParams);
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

bool isValidMathReductionOpSpec(const MathReductionOpSpec& spec) {
	if (!inEnumRange(spec.role, MathReductionOpRole::dparamsReduce))
		return false;
	return !spec.passState.empty() && !spec.sourceFile.empty()
		&& !spec.sourceAnchor.empty() && !spec.note.empty();
}

bool isValidMathReductionOpSet(std::span<const MathReductionOpSpec> specs) {
	if (specs.empty())
		return false;
	for (size_t i = 0; i < specs.size(); ++i) {
		if (!isValidMathReductionOpSpec(specs[i]))
			return false;
		for (size_t j = i + 1; j < specs.size(); ++j)
			if (specs[i].passState == specs[j].passState)
				return false;
	}
	return true;
}

}  // namespace Knodax
