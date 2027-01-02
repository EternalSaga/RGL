module;
// This file is part of the Knodax math view declaration layer.
//
// graph_compiler_recipe 的实现分区（`graph_compiler_recipe:impl`）：图视图解析 + 反射元数据/
// binding 表/push 规范上下文校验 + 端口依赖 DAG 逆拓扑排序；接口 BMI 只留纯值类型与声明。
module graph_compiler_recipe:impl;

import kdxstd;
import math_view;
import math_recipe;
import graph_compiler_recipe;
import render_graph;               // kUpscaleDefaultExposureName / kUpscaleDefaultReactivityMaskName
import pass_vocabulary;            // kTonemapState（反向段插入锚点）/ kUpscalePrepareInputsState
import compute_bindings_generated; // binding 名 → 号 + 读写方向
import compute_exec_metadata_generated;  // shader 键 → entry/stage/numthreads/push 字段
import upscale_push_context;       // 规范帧常量上下文 + push 来源解析
import upscale_types;              // UpscaleBinding / UpscaleParitySlots 枚举
import upscale_params;             // upscaleParitySlots（相位槽单源）
import :graph;                     // 共享图视图解析（兄弟实现分区）

namespace Knodax {
namespace {

/** 路径取 basename（shader 键）。 */
std::string_view basenameOf(std::string_view path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

/** shader 键 → generated_shaders/<stem>.spv 路径。 */
std::string spvPathFor(std::string_view shaderKey) {
	std::string out = "generated_shaders/";
	const std::string_view stem = shaderKey.ends_with(".slang")
		? shaderKey.substr(0, shaderKey.size() - 6) : shaderKey;
	out.append(stem);
	out += ".spv";
	return out;
}

/** 相位槽组 + phaseRole + 奇偶 → upscaleParitySlots 单源槽 id。 */
int32_t phaseSlotFor(RecipePhaseGroup group, RecipePhaseRole role, bool odd) {
	const UpscaleParitySlots slots = upscaleParitySlots(odd);
	switch (group) {
	case RecipePhaseGroup::internalUpscaled:
		return role == RecipePhaseRole::current ? slots.internalUpscaledUav
												: slots.internalUpscaledSrv;
	case RecipePhaseGroup::accumulation:
		return role == RecipePhaseRole::current ? slots.accumulationSrv : slots.accumulationUav;
	case RecipePhaseGroup::lumaHistory:
		return role == RecipePhaseRole::current ? slots.lumaHistorySrv : slots.lumaHistoryUav;
	case RecipePhaseGroup::currentLuma:
		return role == RecipePhaseRole::current ? slots.currentLumaSrv : slots.previousLumaSrv;
	case RecipePhaseGroup::none:
		return -1;
	}
	return -1;
}

/** 相位槽组 → phaseA/phaseB 对应的 UpscaleBinding 枚举值。 */
int32_t phaseEnumFor(RecipePhaseGroup group, bool phaseB) {
	switch (group) {
	case RecipePhaseGroup::internalUpscaled:
		return static_cast<int32_t>(phaseB ? UpscaleBinding::internalUpscaledColor2
										   : UpscaleBinding::internalUpscaledColor1);
	case RecipePhaseGroup::accumulation:
		return static_cast<int32_t>(phaseB ? UpscaleBinding::accumulation2
										   : UpscaleBinding::accumulation1);
	case RecipePhaseGroup::lumaHistory:
		return static_cast<int32_t>(phaseB ? UpscaleBinding::lumaHistory2
										   : UpscaleBinding::lumaHistory1);
	case RecipePhaseGroup::currentLuma:
		return static_cast<int32_t>(phaseB ? UpscaleBinding::luma2 : UpscaleBinding::luma1);
	case RecipePhaseGroup::none:
		return -1;
	}
	return -1;
}

/** 某一奇偶相位下相位对选中的物理图附件名。 */
bool selectPhaseView(const MathRecipePort& a, std::string_view viewA, std::string_view viewB,
	bool odd, std::string& out) {
	const int32_t picked = phaseSlotFor(a.phaseGroup, a.phaseRole, odd);
	if (picked < 0)
		return false;
	if (picked == phaseEnumFor(a.phaseGroup, false)) {
		out = viewA;
		return true;
	}
	if (picked == phaseEnumFor(a.phaseGroup, true)) {
		out = viewB;
		return true;
	}
	return false;
}

/** shader 键是否在 compute_bindings_generated 的 shader 表里。 */
bool bindingShaderExists(std::string_view shaderKey) {
	return std::ranges::any_of(computeShaderNames(),
		[&](std::string_view name) { return name == shaderKey; });
}

/** 外部槽端口的 viewName 必须等于对应契约常量。 */
bool validateExternalSlotView(const MathRecipePort& port, std::string& error) {
	if (port.externalSlot == RecipeExternalSlot::exposure) {
		if (port.edge.viewName != kUpscaleDefaultExposureName) {
			error = "external exposure port must name kUpscaleDefaultExposureName";
			return false;
		}
		return true;
	}
	if (port.externalSlot == RecipeExternalSlot::reactivityMask) {
		if (port.edge.viewName != kUpscaleDefaultReactivityMaskName) {
			error = "external reactivityMask port must name kUpscaleDefaultReactivityMaskName";
			return false;
		}
		return true;
	}
	error = "external slot port has role=none";
	return false;
}

/** 单条端口 → 图边描述（external/sampler 返回 true + 空 out）。 */
bool edgeDescForPort(const MathRecipePort& port, const MathRecipeGraphView& graph,
	std::string& out, std::string& error) {
	if (port.role == RecipePortRole::externalSlot || port.role == RecipePortRole::sampler)
		return true;
	if (!detail::resolveEdgeAttachment(port, graph, out, error))
		return false;
	const MathRecipeGraphAttachment* att = detail::findGraphAttachment(graph, out);
	if (att == nullptr) {
		error = "view '" + out + "' not in graph";
		return false;
	}
	if (att->kind != port.edge.kind) {
		error = "view '" + out + "' kind does not match recipe edge kind";
		return false;
	}
	return true;
}

/** 图边（按端口顺序）+ 主输出 → sizeFrom 校验。 */
bool fillEdgesAndSizeFrom(const MathRecipe& recipe, const MathRecipeGraphView& graph,
	RgComputeExecutionDesc& desc, MathRecipeCompileRefusal& refusal) {
	const std::string prefix = "recipe '" + std::string{recipe.id} + "': ";
	for (const MathRecipePort& port : recipe.ports) {
		std::string attachment;
		std::string error;
		if (!edgeDescForPort(port, graph, attachment, error)) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::missingRole, prefix + error);
			return false;
		}
		if (port.role == RecipePortRole::externalSlot || port.role == RecipePortRole::sampler)
			continue;
		desc.edges.push_back(RgRecipeEdgeDesc{.direction = port.direction, .kind = port.edge.kind,
			.usage = port.usage, .edgePolicy = port.edgePolicy, .attachment = attachment});
	}
	const MathRecipePort* primary = nullptr;
	for (const MathRecipePort& port : recipe.ports)
		if (port.direction == RecipeEdgeDirection::output
			&& port.shaderBinding == recipe.primaryOutputBinding)
			primary = &port;
	if (primary == nullptr) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::sizeFromInvalid,
			prefix + "primary output not found");
		return false;
	}
	std::string sizeFrom;
	std::string error;
	if (!edgeDescForPort(*primary, graph, sizeFrom, error)) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::missingRole, prefix + error);
		return false;
	}
	desc.sizeFromAttachment = sizeFrom;
	const MathRecipeGraphAttachment* primaryAtt = detail::findGraphAttachment(graph, sizeFrom);
	if (primaryAtt == nullptr) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::missingRole,
			prefix + "primary output view '" + sizeFrom + "' not in graph");
		return false;
	}
	desc.primaryExtentBase = primaryAtt->extentBase;
	return true;
}

/** 反射元数据的入口/workgroup/pushSize 校验。 */
bool fillShaderMeta(const MathRecipe& recipe, RgComputeExecutionDesc& desc,
	MathRecipeCompileRefusal& refusal) {
	const std::string prefix = "recipe '" + std::string{recipe.id} + "': ";
	const ComputeShaderExecMeta* meta = findComputeShaderExecMeta(desc.shaderKey);
	if (meta == nullptr) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::reflectionMissing,
			prefix + "no compute exec metadata for shader '" + desc.shaderKey + "'");
		return false;
	}
	desc.entry = std::string{meta->entry};
	if (!meta->hasThreadGroup) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::workgroupInvalid,
			prefix + "shader '" + desc.shaderKey + "' is not compute [numthreads]");
		return false;
	}
	desc.workgroup = {meta->threadGroup[0], meta->threadGroup[1], meta->threadGroup[2]};
	desc.pushSize = meta->pushSize;
	if (desc.pushSize == 0u) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::workgroupInvalid,
			prefix + "shader '" + desc.shaderKey + "' pushSize == 0");
		return false;
	}
	for (uint32_t axis : desc.workgroup)
		if (axis == 0u) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::workgroupInvalid,
				prefix + "workgroup axis == 0");
			return false;
		}
	return true;
}

/** 单条反射 push 字段 → 来源行（dispatch/规范帧常量 + 常量偏移）。 */
bool appendPushField(const ComputePushField& field, const std::string& prefix,
	RgComputeExecutionDesc& desc, MathRecipeCompileRefusal& refusal) {
	UpscalePushSourceKind sourceKind = UpscalePushSourceKind::frameConstant;
	std::string_view sourceKey;
	std::string_view pushError;
	if (!resolveUpscalePushFieldSource(field.name, field.typeKind, sourceKind, sourceKey,
			pushError)) {
		const bool unknown = field.name != "width" && field.name != "height"
			&& findUpscaleCanonicalPushField(field.name) == nullptr;
		refusal = detail::compilerRefuse(unknown ? MathRecipeCompileError::missingPushSource
								 : MathRecipeCompileError::pushTypeMismatch,
			prefix + "push field '" + std::string{field.name} + "': "
				+ std::string{pushError});
		return false;
	}
	uint32_t frameOffset = 0;
	if (sourceKind == UpscalePushSourceKind::frameConstant) {
		const UpscaleCanonicalPushField* canonical = findUpscaleCanonicalPushField(sourceKey);
		if (canonical == nullptr || canonical->size != field.size) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::pushTypeMismatch,
				prefix + "push field '" + std::string{field.name}
					+ "' size does not match canonical frame constant");
			return false;
		}
		frameOffset = canonical->offset;
	}
	desc.pushFields.push_back(RgComputePushFieldSource{.name = std::string{field.name},
		.offset = field.offset, .size = field.size, .typeKind = field.typeKind,
		.sourceKind = sourceKind, .sourceKey = std::string{sourceKey},
		.frameOffset = frameOffset, .padding = field.padding});
	return true;
}

/** 反射元数据（entry/workgroup）+ push 字段来源表。 */
bool fillReflectionAndPush(const MathRecipe& recipe, RgComputeExecutionDesc& desc,
	MathRecipeCompileRefusal& refusal) {
	const std::string prefix = "recipe '" + std::string{recipe.id} + "': ";
	if (!fillShaderMeta(recipe, desc, refusal))
		return false;
	const ComputeShaderExecMeta* meta = findComputeShaderExecMeta(desc.shaderKey);
	for (const ComputePushField& field : meta->pushFields)
		if (!appendPushField(field, prefix, desc, refusal))
			return false;
	return true;
}

/** 相位对 binding 行。 */
bool fillPhasePairRow(const RgComputeBinding& binding,
	const std::vector<const MathRecipePort*>& group, const MathRecipeGraphView& graph,
	RgComputeBindingDesc& row, std::string& error) {
	if (group[0]->phase != RecipeEdgePhase::phaseA
		|| group[1]->phase != RecipeEdgePhase::phaseB) {
		error = "phase pair binding '" + row.name + "' must be phaseA then phaseB";
		return false;
	}
	std::string viewA;
	std::string viewB;
	if (!detail::resolveEdgeAttachment(*group[0], graph, viewA, error)
		|| !detail::resolveEdgeAttachment(*group[1], graph, viewB, error))
		return false;
	if (!selectPhaseView(*group[0], viewA, viewB, false, row.phaseViewEven)
		|| !selectPhaseView(*group[0], viewA, viewB, true, row.phaseViewOdd)) {
		error = "phase slot resolution failed for binding '" + row.name + "'";
		return false;
	}
	row.role = RgComputeBindingRole::phasePair;
	row.viewName = viewA;
	row.phaseGroup = group[0]->phaseGroup;
	row.phaseRole = group[0]->phaseRole;
	if (binding.writable || !binding.readable) {
		error = "phase pair binding '" + row.name + "' must be readable input";
		return false;
	}
	return true;
}

/** externalSlot 单端口 binding 行。 */
bool fillExternalBindingRow(const MathRecipePort& port, const RgComputeBinding& binding,
	RgComputeBindingDesc& row, std::string& error) {
	if (!validateExternalSlotView(port, error))
		return false;
	row.role = RgComputeBindingRole::externalSlot;
	row.viewName = std::string{port.edge.viewName};
	row.externalSlot = port.externalSlot;
	if (binding.writable || !binding.readable) {
		error = "external slot binding '" + row.name + "' must be read-only";
		return false;
	}
	return true;
}

/** 图边/参数缓冲单端口 binding 行。 */
bool fillGraphBindingRow(const MathRecipePort& port, const RgComputeBinding& binding,
	const MathRecipeGraphView& graph, RgComputeBindingDesc& row, std::string& error) {
	std::string attachment;
	if (!detail::resolveEdgeAttachment(port, graph, attachment, error))
		return false;
	row.role = port.role == RecipePortRole::paramBuffer
		? RgComputeBindingRole::paramBuffer : RgComputeBindingRole::graphAttachment;
	row.viewName = attachment;
	if (port.direction == RecipeEdgeDirection::output) {
		if (!binding.writable) {
			error = "output binding '" + row.name + "' is not writable in reflection";
			return false;
		}
		return true;
	}
	if (binding.writable || !binding.readable) {
		error = "input binding '" + row.name + "' must be readable and not writable";
		return false;
	}
	return true;
}

/** 非相位单端口 binding 行。 */
bool fillSingleBindingRow(const MathRecipePort& port, const RgComputeBinding& binding,
	const MathRecipeGraphView& graph, RgComputeBindingDesc& row, std::string& error) {
	if (port.role == RecipePortRole::externalSlot)
		return fillExternalBindingRow(port, binding, row, error);
	if (port.role == RecipePortRole::sampler) {
		row.role = RgComputeBindingRole::sampler;
		row.viewName = std::string{port.edge.viewName};
		row.samplerRole = port.samplerRole;
		if (binding.writable || binding.readable) {
			error = "sampler binding '" + row.name + "' must have no resource access";
			return false;
		}
		return true;
	}
	return fillGraphBindingRow(port, binding, graph, row, error);
}

/** 单条 binding 行的角色/相位/写读方向校验。 */
bool fillBindingRow(const RgComputeBinding& binding,
	const std::vector<const MathRecipePort*>& group, const MathRecipeGraphView& graph,
	RgComputeBindingDesc& row, std::string& error) {
	row.binding = binding.binding;
	row.name = std::string{binding.name};
	row.writable = binding.writable;
	row.readable = binding.readable;
	if (group.size() == 2u)
		return fillPhasePairRow(binding, group, graph, row, error);
	return fillSingleBindingRow(*group[0], binding, graph, row, error);
}

/** 端口 shaderBinding 反向覆盖（recipe 有而 shader 没有 / 重复覆盖）。 */
bool checkPortBindingCoverage(const MathRecipe& recipe, std::span<const RgComputeBinding> bindings,
	const std::string& prefix, MathRecipeCompileRefusal& refusal) {
	for (size_t i = 0; i < recipe.ports.size();) {
		const std::string_view name = recipe.ports[i].shaderBinding;
		size_t j = i + 1;
		while (j < recipe.ports.size() && recipe.ports[j].shaderBinding == name)
			++j;
		const bool found = std::ranges::any_of(bindings,
			[&](const RgComputeBinding& b) { return b.name == name; });
		if (!found) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::missingBinding,
				prefix + "recipe port shaderBinding '" + std::string{name} + "' not in shader");
			return false;
		}
		if (j - i > 2u) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::duplicateBinding,
				prefix + "shader binding '" + std::string{name} + "' covered twice");
			return false;
		}
		i = j;
	}
	return true;
}

/** 单条反射 binding → 行（端口分组 + 角色/方向校验）。 */
bool fillBindingForReflectionRow(const MathRecipe& recipe, const RgComputeBinding& binding,
	const MathRecipeGraphView& graph, const std::string& prefix,
	RgComputeBindingDesc& row, MathRecipeCompileRefusal& refusal) {
	std::vector<const MathRecipePort*> group;
	for (const MathRecipePort& port : recipe.ports)
		if (port.shaderBinding == binding.name)
			group.push_back(&port);
	if (group.empty()) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::missingBinding,
			prefix + "shader binding '" + std::string{binding.name}
				+ "' not covered by recipe ports");
		return false;
	}
	if (group.size() > 2u) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::duplicateBinding,
			prefix + "shader binding '" + std::string{binding.name} + "' covered by >2 ports");
		return false;
	}
	std::string error;
	if (!fillBindingRow(binding, group, graph, row, error)) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::bindingMismatch, prefix + error);
		return false;
	}
	return true;
}

/** binding 表（反射顺序）+ 端口 shaderBinding 反向覆盖校验。 */
bool fillBindings(const MathRecipe& recipe, const MathRecipeGraphView& graph,
	RgComputeExecutionDesc& desc, MathRecipeCompileRefusal& refusal) {
	const std::string prefix = "recipe '" + std::string{recipe.id} + "': ";
	if (!bindingShaderExists(desc.shaderKey)) {
		refusal = detail::compilerRefuse(MathRecipeCompileError::reflectionMissing,
			prefix + "shader '" + desc.shaderKey + "' not in compute_bindings_generated");
		return false;
	}
	const auto bindings = computeBindings(desc.shaderKey);
	for (const RgComputeBinding& binding : bindings) {
		RgComputeBindingDesc row;
		if (!fillBindingForReflectionRow(recipe, binding, graph, prefix, row, refusal))
			return false;
		desc.bindings.push_back(std::move(row));
	}
	return checkPortBindingCoverage(recipe, bindings, prefix, refusal);
}

/** 某输入视图 producer 的 adjointPassState 追加进派生前置（去重）。 */
void appendProducerPass(const MathRecipe& recipe, std::span<const MathRecipe> catalog,
	const MathRecipeGraphView& graph, std::string_view inputView,
	std::vector<std::string>& prerequisites) {
	for (const MathRecipe& producer : catalog) {
		if (producer.id == recipe.id
			|| !detail::recipeProducesView(producer, inputView, graph))
			continue;
		const std::string pass{producer.adjoint.adjointPassState};
		if (std::ranges::find(prerequisites, pass) == prerequisites.end())
			prerequisites.push_back(pass);
	}
}

/** 派生前置 pass（按输入端口顺序 → 生产该视图的 recipe 的 adjointPassState）。 */
void fillPrerequisites(const MathRecipe& recipe, std::span<const MathRecipe> catalog,
	const MathRecipeGraphView& graph, RgComputeExecutionDesc& desc) {
	for (const MathRecipePort& port : recipe.ports) {
		if (port.direction != RecipeEdgeDirection::input
			|| port.role == RecipePortRole::externalSlot
			|| port.role == RecipePortRole::sampler
			|| (port.role == RecipePortRole::graphView
				&& port.source == RecipeBindingSource::chainColorInput))
			continue;
		std::string inputView;
		std::string err;
		if (!detail::resolveEdgeAttachment(port, graph, inputView, err))
			continue;
		appendProducerPass(recipe, catalog, graph, inputView, desc.prerequisitePassStates);
	}
}

}  // namespace

std::string_view mathRecipeAdjointAnchorPass() { return kTonemapState; }

MathRecipeCompileResult compileMathRecipeAdjoint(const MathRecipe& recipe,
	std::span<const MathRecipe> catalog, const MathRecipeGraphView& graph) {
	MathRecipeCompileResult result;
	const auto fail = [&](MathRecipeCompileError code, std::string message) {
		result.ok = false;
		result.refusal = detail::compilerRefuse(code,
			"recipe '" + std::string{recipe.id} + "': " + std::move(message));
		return result;
	};
	if (recipe.adjoint.kind == RecipeAdjointKind::manualEntry && recipe.adjoint.entry.empty())
		return fail(MathRecipeCompileError::missingDerivativeEntry,
			"manualEntry adjoint requires non-empty entry");
	if (recipe.adjoint.kind == RecipeAdjointKind::autoBwdThinWrapper
		&& recipe.adjoint.wrapperEntry.empty())
		return fail(MathRecipeCompileError::missingDerivativeEntry,
			"autoBwdThinWrapper adjoint requires non-empty wrapperEntry");
	if (!isValidMathRecipe(recipe))
		return fail(MathRecipeCompileError::invalidRecipe, "declaration is invalid");
	if (!detail::graphHasPass(graph, recipe.forwardPassState))
		return fail(MathRecipeCompileError::missingRole,
			"forward pass '" + std::string{recipe.forwardPassState} + "' not in graph");
	const std::string_view anchor = mathRecipeAdjointAnchorPass();
	if (!detail::graphHasPass(graph, anchor))
		return fail(MathRecipeCompileError::missingRole,
			"anchor pass '" + std::string{anchor} + "' not in graph");
	RgComputeExecutionDesc desc;
	desc.recipeId = std::string{recipe.id};
	desc.passState = std::string{recipe.adjoint.adjointPassState};
	desc.forwardPassState = std::string{recipe.forwardPassState};
	desc.shaderKey = std::string{basenameOf(recipe.adjoint.sourceModule)};
	desc.spvPath = spvPathFor(desc.shaderKey);
	desc.anchorPass = std::string{anchor};
	desc.mode = recipe.mode;
	desc.adjointKind = recipe.adjoint.kind;
	desc.adjointSourceModule = std::string{recipe.adjoint.sourceModule};
	desc.adjointEntry = std::string{recipe.adjoint.entry};
	desc.adjointWrapperEntry = std::string{recipe.adjoint.wrapperEntry};
	if (!fillEdgesAndSizeFrom(recipe, graph, desc, result.refusal))
		return result;
	if (!fillReflectionAndPush(recipe, desc, result.refusal))
		return result;
	if (!fillBindings(recipe, graph, desc, result.refusal))
		return result;
	fillPrerequisites(recipe, catalog, graph, desc);
	result.ok = true;
	result.desc = std::move(desc);
	return result;
}

}  // namespace Knodax
