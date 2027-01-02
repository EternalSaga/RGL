module;
// This file is part of the Knodax math view declaration layer.
//
// graph_compiler_recipe:graph —— 编译器共享的**图视图解析细节**（兄弟实现分区）：
// 查询附件/pass、逻辑视图→物理图附件、端口→物理附件解析。拆出的判据 = 职责边界
// （「图视图怎么查」vs「怎么编执行描述 / 怎么排 DAG」），避免单文件越过 500 代码行上限；
// 接口不 re-export 分区（只有 :impl / :plan 两个兄弟分区 import）。
export module graph_compiler_recipe:graph;

import kdxstd;
import math_view;
import math_recipe;
import graph_compiler_recipe;
import math_view_catalog;
import pass_vocabulary;

namespace Knodax {
namespace detail {

/** 构造结构化拒绝值。 */
export MathRecipeCompileRefusal compilerRefuse(MathRecipeCompileError code, std::string message) {
	return MathRecipeCompileRefusal{.code = code, .message = std::move(message)};
}

/** 图视图是否含某 pass。 */
export bool graphHasPass(const MathRecipeGraphView& graph, std::string_view pass) {
	return std::ranges::any_of(graph.passes, [&](std::string_view p) { return p == pass; });
}

/** 按名查图视图附件；未命中返回 nullptr。 */
export const MathRecipeGraphAttachment* findGraphAttachment(const MathRecipeGraphView& graph,
	std::string_view name) {
	for (const MathRecipeGraphAttachment& att : graph.attachments)
		if (att.name == name)
			return &att;
	return nullptr;
}

/** 逻辑视图 → 物理图附件名（catalogView 档）；不在 catalog = false。 */
export bool physicalViewName(std::string_view viewName, std::string& out) {
	if (const ImageViewDecl* image = findImageViewDecl(viewName)) {
		out = image->spec.name;
		return true;
	}
	if (const BufferViewDecl* buffer = findBufferViewDecl(viewName)) {
		out = buffer->spec.name;
		return true;
	}
	return false;
}

/** 端口 → 物理图附件名（不画图边的角色端口返回空串）。 */
export bool resolveEdgeAttachment(const MathRecipePort& port, const MathRecipeGraphView& graph,
	std::string& out, std::string& error) {
	out.clear();
	if (port.role == RecipePortRole::externalSlot || port.role == RecipePortRole::sampler)
		return true;
	if (port.role == RecipePortRole::graphView
		&& port.source == RecipeBindingSource::chainColorInput) {
		if (graph.chainColorInput.empty()) {
			error = "chain color input not found (forward pass '"
				+ std::string{kUpscalePrepareInputsState} + "' has no sampleRead color input)";
			return false;
		}
		out = graph.chainColorInput;
		return true;
	}
	if (!physicalViewName(port.edge.viewName, out)) {
		error = "view '" + std::string{port.edge.viewName} + "' not in math_view_catalog";
		return false;
	}
	return true;
}

/** 某 recipe 的输出端口是否产出指定物理视图。 */
export bool recipeProducesView(const MathRecipe& producer, std::string_view inputView,
	const MathRecipeGraphView& graph) {
	for (const MathRecipePort& out : producer.ports) {
		if (out.direction != RecipeEdgeDirection::output
			|| out.role == RecipePortRole::externalSlot
			|| out.role == RecipePortRole::sampler)
			continue;
		std::string outView;
		std::string oerr;
		if (resolveEdgeAttachment(out, graph, outView, oerr) && outView == inputView)
			return true;
	}
	return false;
}

}  // namespace detail
}  // namespace Knodax
