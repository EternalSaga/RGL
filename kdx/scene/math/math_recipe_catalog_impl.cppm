module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe_catalog 的实现分区（`math_recipe_catalog:impl`）：外部子系统 recipe 目录
// 扩展注册表 + 合并缓存（登记序拼接）+ 按 id / 门牌查表；接口 BMI（math_recipe_catalog.cppm）
// 只留纯值类型与声明。
//
// ## 为什么内建表为空
//
// 编译器只认识图与 MathRecipe 机制，不认识任何具体子系统的 recipe / 边界 / 归约语义；
// 目录内容全部由子系统经 `registerMathRecipeCatalogExtension` 显式登记（启动期固定相位，
// 无全局构造自注册）。合并缓存（recipes / boundaryOps / reductionOps）在每次登记/注销后
// 按注册序重建，查询返回缓存 span（登记定稿后稳定）；注销后目录恢复为空。
//
// ## 契约
//
// 判据 = 对应子系统测试（全表校验器 / 引用存在 / 门牌序 / 清理恢复）与 `rules_math_view`
// 的 `@recipe-data` 对账。

module math_recipe_catalog:impl;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;

namespace Knodax {
namespace {

/** 一条已登记 recipe 目录扩展（存 span；表数据由调用方保活）。 */
struct RecipeCatalogExtensionEntry {
	std::string_view id;
	std::span<const MathRecipeDecl> recipes;
	std::span<const BoundaryOpSpec> boundaryOps;
	std::span<const MathReductionOpSpec> reductionOps;
};

/** 目录扩展注册表 + 合并缓存（函数内 static = 无全局构造顺序问题）。 */
struct RecipeCatalogRegistry {
	std::vector<RecipeCatalogExtensionEntry> entries;
	std::vector<MathRecipeDecl> recipes;
	std::vector<BoundaryOpSpec> boundaryOps;
	std::vector<MathReductionOpSpec> reductionOps;
};

/** 进程级扩展注册表单例。 */
RecipeCatalogRegistry& registry() {
	static RecipeCatalogRegistry instance;
	return instance;
}

/** 把一段 range（std::array / std::span）追加进 vector。 */
template <typename T, typename Range>
void appendRange(std::vector<T>& out, const Range& range) {
	out.insert(out.end(), range.begin(), range.end());
}

/** 按注册序重建三张合并缓存表（登记/注销后调用）。 */
void rebuildMergedCatalogs(RecipeCatalogRegistry& reg) {
	reg.recipes.clear();
	reg.boundaryOps.clear();
	reg.reductionOps.clear();
	for (const RecipeCatalogExtensionEntry& entry : reg.entries) {
		appendRange(reg.recipes, entry.recipes);
		appendRange(reg.boundaryOps, entry.boundaryOps);
		appendRange(reg.reductionOps, entry.reductionOps);
	}
}

}  // namespace

/** 登记扩展（登记键为空/重复都抛 std::runtime_error；声明/契约见主接口）。 */
void registerMathRecipeCatalogExtension(MathRecipeCatalogExtensionDesc desc) {
	if (desc.id.empty())
		throw std::runtime_error("math_recipe_catalog: recipe catalog extension id is empty");
	auto& reg = registry();
	for (const auto& entry : reg.entries)
		if (entry.id == desc.id)
			throw std::runtime_error("math_recipe_catalog: duplicate recipe catalog extension '"
				+ std::string{desc.id} + "'");
	reg.entries.push_back(RecipeCatalogExtensionEntry{.id = desc.id,
		.recipes = desc.recipes, .boundaryOps = desc.boundaryOps,
		.reductionOps = desc.reductionOps});
	rebuildMergedCatalogs(reg);
}

/** 注销扩展（按登记键；未登记 = 无操作；重建合并缓存）。 */
void unregisterMathRecipeCatalogExtension(std::string_view id) {
	auto& reg = registry();
	const auto it = std::ranges::find_if(reg.entries,
		[&](const RecipeCatalogExtensionEntry& entry) { return entry.id == id; });
	if (it == reg.entries.end())
		return;
	reg.entries.erase(it);
	rebuildMergedCatalogs(reg);
}

std::span<const MathRecipeDecl> mathRecipeDecls() { return registry().recipes; }

const MathRecipeDecl* findMathRecipeDecl(std::string_view id) {
	for (const MathRecipeDecl& decl : registry().recipes)
		if (decl.recipe.id == id)
			return &decl;
	return nullptr;
}

const MathRecipeDecl* mathRecipeDeclById(RecipeId id) {
	const auto raw = static_cast<uint32_t>(id);
	const auto& recipes = registry().recipes;
	if (raw == 0u || raw > recipes.size())
		return nullptr;
	return &recipes[raw - 1u];
}

std::span<const BoundaryOpSpec> boundaryOpDecls() { return registry().boundaryOps; }

const BoundaryOpSpec* findBoundaryOpDecl(std::string_view id) {
	for (const BoundaryOpSpec& spec : registry().boundaryOps)
		if (spec.id == id)
			return &spec;
	return nullptr;
}

std::span<const MathReductionOpSpec> mathReductionOpDecls() {
	return registry().reductionOps;
}

const MathReductionOpSpec* findMathReductionOpDecl(std::string_view passState) {
	for (const MathReductionOpSpec& spec : registry().reductionOps)
		if (spec.passState == passState)
			return &spec;
	return nullptr;
}

}  // namespace Knodax
