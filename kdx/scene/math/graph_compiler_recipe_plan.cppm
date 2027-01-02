module;
// This file is part of the Knodax math view declaration layer.
//
// graph_compiler_recipe:plan —— 编译器的**反向段 DAG 排序**兄弟实现分区（零设备）：
// 按图视图选活跃 recipe → 端口生产/消费关系建依赖 → 逆拓扑 + 稳定次序（同层按 catalog 顺序）
// → 逐条调 compileMathRecipeAdjoint 产 desc。拆出的判据 = 职责边界（多 recipe 图级编排 vs
// 单 recipe 执行描述编译），也避免单文件越过 500 代码行上限。
module graph_compiler_recipe:plan;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;  // 目录单源（默认活跃 recipe 集合）
import graph_compiler_recipe;
import :graph;  // 共享图视图解析（兄弟实现分区）

namespace Knodax {
namespace {

/** 图视图里前向 pass 存在的 recipe 下标（= 活跃集）。 */
std::vector<size_t> activeRecipeIndices(std::span<const MathRecipe> recipes,
	const MathRecipeGraphView& graph) {
	std::vector<size_t> active;
	for (size_t i = 0; i < recipes.size(); ++i)
		if (detail::graphHasPass(graph, recipes[i].forwardPassState))
			active.push_back(i);
	return active;
}

/** 一条输入端口在活跃集里的 producer 下标（去重追加）。 */
void appendInputProducers(size_t ci, std::string_view inputView,
	std::span<const MathRecipe> recipes, const std::vector<size_t>& active,
	const MathRecipeGraphView& graph, std::vector<size_t>& out) {
	for (size_t pi = 0; pi < active.size(); ++pi) {
		if (pi == ci)
			continue;
		if (detail::recipeProducesView(recipes[active[pi]], inputView, graph)
			&& std::ranges::find(out, pi) == out.end())
			out.push_back(pi);
	}
}

/** 建依赖图（producer 索引在前）；缺生产者（不在图也没有 producer）= 拒绝。 */
bool buildPredecessors(std::span<const MathRecipe> recipes,
	const std::vector<size_t>& active, const MathRecipeGraphView& graph,
	std::vector<std::vector<size_t>>& predecessors, MathRecipeCompileRefusal& refusal) {
	predecessors.assign(active.size(), {});
	for (size_t ci = 0; ci < active.size(); ++ci) {
		const MathRecipe& consumer = recipes[active[ci]];
		for (const MathRecipePort& port : consumer.ports) {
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
			const size_t before = predecessors[ci].size();
			appendInputProducers(ci, inputView, recipes, active, graph, predecessors[ci]);
			if (predecessors[ci].size() == before
				&& detail::findGraphAttachment(graph, inputView) == nullptr) {
				refusal = detail::compilerRefuse(MathRecipeCompileError::missingProducer,
					"recipe '" + std::string{consumer.id} + "' input view '" + inputView
						+ "' has no producer recipe and is not in graph");
				return false;
			}
		}
	}
	return true;
}

/** 逆拓扑 + 稳定次序（同层按 catalog 下标）；成环 = 拒绝。 */
bool topoSort(const std::vector<size_t>& active,
	const std::vector<std::vector<size_t>>& predecessors, std::vector<size_t>& order,
	MathRecipeCompileRefusal& refusal) {
	std::vector<uint8_t> emitted(active.size(), 0u);
	order.clear();
	order.reserve(active.size());
	for (size_t step = 0; step < active.size(); ++step) {
		size_t pick = active.size();
		for (size_t ci = 0; ci < active.size(); ++ci) {
			if (emitted[ci] != 0u)
				continue;
			const bool ready = std::ranges::all_of(predecessors[ci],
				[&](size_t pred) { return emitted[pred] != 0u; });
			if (ready && (pick == active.size() || active[ci] < active[pick]))
				pick = ci;
		}
		if (pick == active.size()) {
			refusal = detail::compilerRefuse(MathRecipeCompileError::dependencyCycle,
				"recipe port dependency cycle detected");
			return false;
		}
		emitted[pick] = 1u;
		order.push_back(active[pick]);
	}
	return true;
}

}  // namespace

/** 逆拓扑编译整套反向段（实现见接口声明注释）。 */
MathRecipeBackwardPlan compileMathRecipeBackwardPlan(std::span<const MathRecipe> recipes,
	const MathRecipeGraphView& graph) {
	MathRecipeBackwardPlan plan;
	const auto fail = [&](MathRecipeCompileError code, std::string message) {
		plan.ok = false;
		plan.orderedRecipeIds.clear();
		plan.descs.clear();
		plan.refusal = detail::compilerRefuse(code, std::move(message));
		return plan;
	};
	const std::vector<size_t> active = activeRecipeIndices(recipes, graph);
	std::vector<std::vector<size_t>> predecessors;
	if (!buildPredecessors(recipes, active, graph, predecessors, plan.refusal))
		return fail(plan.refusal.code, plan.refusal.message);
	std::vector<size_t> order;
	if (!topoSort(active, predecessors, order, plan.refusal))
		return fail(plan.refusal.code, plan.refusal.message);
	for (size_t idx : order) {
		MathRecipeCompileResult one = compileMathRecipeAdjoint(recipes[idx], recipes, graph);
		if (!one.ok)
			return fail(one.refusal.code, one.refusal.message);
		plan.orderedRecipeIds.push_back(one.desc.recipeId);
		plan.descs.push_back(std::move(one.desc));
	}
	plan.ok = true;
	return plan;
}

/** 全部目录 recipe 的反向段编译（目录单源；graph 决定活跃集）。 */
MathRecipeBackwardPlan compileMathRecipeBackwardPlanForGraphView(
	const MathRecipeGraphView& graph) {
	const auto decls = mathRecipeDecls();
	std::vector<MathRecipe> catalog;
	catalog.reserve(decls.size());
	for (const MathRecipeDecl& decl : decls)
		catalog.push_back(decl.recipe);
	return compileMathRecipeBackwardPlan(catalog, graph);
}

}  // namespace Knodax
