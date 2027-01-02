module;
// This file is part of the Knodax training subsystem.
//
// training_recipe_catalog —— 训练反向段 recipe 目录扩展的**顶层组合**（声明序的唯一落点）。
//
// ## 职责边界
//
// 三份数据模块各自持有同一类数据（rcas 参考臂 / 遮罩 seed 链 / pass7 双伴随），本模块
// 只按固定顺序拼接成 `MathRecipeCatalogExtensionDesc`，经
// `registerMathRecipeCatalogExtension` 在启动期登记进中性目录：
//  · recipes 门牌序 = rcas(1) → reactivity(2) → instability(3) → accum(4) → accum_lr(5)；
//  · boundaryOps 序 = rcas 5 → mask 13 → accum 6（共 24 条）；
//  · reductionOps 序 = loss / loss_reduce / dparams_reduce（3 条）。
// 拼接在首次调用时一次完成（函数内 static，稳定 span 供目录注册表长期持有）。

export module training_recipe_catalog;

import kdxstd;
import math_view;
import math_recipe;
import math_recipe_catalog;
import training_recipe_catalog_rcas;
import training_recipe_catalog_mask;
import training_recipe_catalog_accum;

namespace Knodax {
namespace {

/** 三张目录表的合并结果（函数内 static；注册表只存 span，保活到进程退出）。 */
struct CombinedTrainingCatalogs {
	std::vector<MathRecipeDecl> recipes;
	std::vector<BoundaryOpSpec> boundaryOps;
	std::vector<MathReductionOpSpec> reductionOps;
};

/** 把一段 range（std::array / std::span）追加进 vector。 */
template <typename T, typename Range>
void appendRange(std::vector<T>& out, const Range& range) {
	out.insert(out.end(), range.begin(), range.end());
}

/** 按 rcas → mask → accum 顺序拼成稳定合并表（首次调用构造一次）。 */
const CombinedTrainingCatalogs& combinedTrainingCatalogs() {
	static const CombinedTrainingCatalogs data = [] {
		CombinedTrainingCatalogs out;
		appendRange(out.recipes, trainingRcasRecipeDecls());
		appendRange(out.recipes, trainingMaskRecipeDecls());
		appendRange(out.recipes, trainingAccumRecipeDecls());
		appendRange(out.boundaryOps, trainingRcasBoundaryOps());
		appendRange(out.boundaryOps, trainingMaskBoundaryOps());
		appendRange(out.boundaryOps, trainingAccumBoundaryOps());
		appendRange(out.reductionOps, trainingRcasReductionOps());
		return out;
	}();
	return data;
}

}  // namespace

/**
 * 训练 recipe 目录扩展描述（供启动期登记进 `math_recipe_catalog`）。
 * @return 扩展描述（id="training"；recipes 5 / boundaryOps 24 / reductionOps 3）
 */
export MathRecipeCatalogExtensionDesc trainingRecipeCatalogExtension() {
	const CombinedTrainingCatalogs& data = combinedTrainingCatalogs();
	return MathRecipeCatalogExtensionDesc{.id = "training", .recipes = data.recipes,
		.boundaryOps = data.boundaryOps, .reductionOps = data.reductionOps};
}

}  // namespace Knodax
