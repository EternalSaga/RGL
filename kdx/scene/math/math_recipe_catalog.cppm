module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe_catalog —— pass 级 MathRecipe + BoundaryOpSpec 的**声明目录**（kdxscene，零设备）。
//
// ## 为什么住 kdxscene 而不是 kdxbase（拆的判据 = 依赖方向，不是文件余量）
//
// recipe 表数据里的 pass state / 视图 / 锚点名字全部取 `render_graph` 契约常量、
// `pass_vocabulary`（内置 upscale state）与扩展自持的 state 常量单源。`kdxbase` 不能
// 向上 import kdxscene，也不许把名字另抄一份 ⟹ 目录表住 kdxscene，仅向下消费
// `math_recipe` / `math_view` 纯类型（先例 = `math_view_catalog`）。
//
// ## 目录模型（内建表 + 扩展注册表）
//
// 编译器对具体子系统的 recipe 零假设：内建目录为空；子系统（例如训练反向段）经
// `registerMathRecipeCatalogExtension` 在启动期登记自己的 recipe / BoundaryOpSpec /
// loss-reduction 声明表。查询与门牌按**注册序**拼成连续表（门牌序 = 声明序），
// 注销时重建缓存并恢复空目录。
//
// ## 契约
//
// 判据 = 对应子系统测试（全表校验器通过 / view 引用在 catalog 存在 / op 引用在 math_ops
// 存在 / 边界 id 唯一 / 与图 pass 形状一致性）；Python 检查器 = `rules_math_view` 的
// recipe 对账（解析扩展源文件里的 `@recipe-data` 标记区）。

export module math_recipe_catalog;

import kdxstd;
import math_view;
import math_recipe;

namespace Knodax {

/** 一条 recipe 目录项：目录门牌 + recipe 声明。 */
export struct MathRecipeDecl {
	RecipeId id{};        ///< 会话/FFI 门牌（1 起；0 非法）
	MathRecipe recipe{};  ///< recipe 声明
};

/**
 * 一个外部子系统登记的 recipe 目录扩展描述。
 * `id` 是登记键（非空、唯一）；表数据由调用方保活（目录注册表只存 span，不复制表项）。
 */
export struct MathRecipeCatalogExtensionDesc {
	std::string_view id;                                ///< 扩展唯一 id（非空；重复注册拒绝）
	std::span<const MathRecipeDecl> recipes{};          ///< recipe 声明表（门牌序 = 声明序）
	std::span<const BoundaryOpSpec> boundaryOps{};      ///< 边界适配器声明表
	std::span<const MathReductionOpSpec> reductionOps{};  ///< loss/reduction 专用节点声明表
};

/**
 * 登记一个 recipe 目录扩展（启动期显式调用；登记键为空/重复都抛 std::runtime_error）。
 * @param desc 扩展描述（表数据 span 由调用方保活到注销）
 */
export void registerMathRecipeCatalogExtension(MathRecipeCatalogExtensionDesc desc);

/**
 * 注销一个 recipe 目录扩展（按登记键；未登记 = 无操作）。
 * @param id 原登记键
 */
export void unregisterMathRecipeCatalogExtension(std::string_view id);

/**
 * 全部 recipe 声明（内建为空；扩展表按注册序拼接，门牌序 = 声明序）。
 * @return recipe 声明 span（无扩展时为空）
 */
export std::span<const MathRecipeDecl> mathRecipeDecls();

/**
 * 按 recipe id 名查声明（线性查表）。
 * @param id recipe 唯一名（如 "rcas"）
 * @return 命中项指针；未命中返回 nullptr
 */
export const MathRecipeDecl* findMathRecipeDecl(std::string_view id);

/**
 * 按门牌查 recipe 声明。
 * @param id 门牌（`MathRecipeDecl::id`，1 起）
 * @return 命中项指针；越界/0 返回 nullptr
 */
export const MathRecipeDecl* mathRecipeDeclById(RecipeId id);

/**
 * 全部边界适配器声明表（内建为空；扩展表按注册序拼接）。
 * @return 边界声明 span
 */
export std::span<const BoundaryOpSpec> boundaryOpDecls();

/**
 * 按 id 查边界适配器声明。
 * @param id BoundaryOpSpec::id
 * @return 命中项指针；未命中返回 nullptr
 */
export const BoundaryOpSpec* findBoundaryOpDecl(std::string_view id);

/**
 * 全部保留的 loss/reduction 专用节点声明（内建为空；扩展表按注册序拼接）。
 * @return 声明 span
 */
export std::span<const MathReductionOpSpec> mathReductionOpDecls();

/**
 * 按 passState 名查 loss/reduction 专用节点声明。
 * @param passState 契约 pass state 名
 * @return 命中项指针；未命中返回 nullptr
 */
export const MathReductionOpSpec* findMathReductionOpDecl(std::string_view passState);

}  // namespace Knodax
