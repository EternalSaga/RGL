module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe_catalog —— pass 级 MathRecipe + BoundaryOpSpec 的**声明目录**（kdxscene，零设备）。
//
// ## 为什么住 kdxscene 而不是 kdxbase（拆的判据 = 依赖方向，不是文件余量）
//
// recipe 表数据里的 pass state / 视图 / 锚点名字全部取 `render_graph` 契约常量、
// `pass_vocabulary`（内置 upscale state）与 `training_pass_states`（训练自持 state；
// 注：本目录训练段仍暂住 compiler，Stage 4 迁入训练扩展）单源。`kdxbase` 不能向上
// import kdxscene，也不许把名字另抄一份
// ⟹ 目录表住 kdxscene，仅向下消费 `math_recipe` / `math_view` 纯类型（先例 =
// `math_view_catalog`）。
//
// ## 覆盖口径（阶段 3 P3）
//
// · BoundaryOpSpec 注册表 5 条（`rcas.store_ste` / `rcas.bitcast_config` /
//   `rcas.exposure_fallback` / `rcas.finite_or_zero` / `rcas.fixed_order_reduction`）；
// · rcas recipe 1 条（`rcas`）：前向 pass `upscale_rcas`、伴随 pass
//   `training_rcas_adjoint`、16×16×1、sizeFrom `training_rcas_dinput`、insert_before
//   `tonemap`；绑定 = training_dloss + 双相位 internal_upscaled_1/2 + param_buffer 读 +
//   dinput/dparams_partial 写 + external 槽 exposure（不画图边）；op 序列引用 math_ops 7 个
//   纯函数；固定梯度 manifest 行 id 引用 grad_51..55 + grad_58；参数引用 `sharpness`。
// 表数据只存 id/名字引用（不复制签名/默认值/源码锚；各自真相源单处）。
//
// ## 阶段 4 P4-C 收口
//
// · `BoundaryOpSpec` 全表 24 条（含 `reactivity.history_detach` / `instability.history_detach`
//   两条 historyDetach 边界；`accum.history_detach` 保留），3 对历史读端口显式
//   `edgePolicy = historyDetach`（共 6 条边）；
// · `lossReductionOps` 标记区（住 `math_recipe_catalog_impl.cppm`）登记 3 条保留的
//   loss/reduction 专用节点声明（training_loss / training_loss_reduce /
//   training_dparams_reduce），由 `mathReductionOpDecls()` 导出；不重写节点体、不新增 recipe。
//
// ## 契约
//
// 判据 = tests/test_math_recipe_catalog.cppm（全表校验器通过 / view 引用在 catalog 存在 /
// op 引用在 math_ops 存在 / 边界 id 唯一 / 与手写训练图 pass 形状一致性由 test_training_graph
// 双轨对拍覆盖）；Python 检查器 = `rules_math_view` 的 recipe 对账。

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
 * 全部 recipe 声明（声明序 = 门牌序；当前 1 条 rcas）。
 * @return recipe 声明 span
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
 * 全部边界适配器声明表（BoundaryOpSpec）。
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
 * 全部保留的 loss/reduction 专用节点声明（training_loss / training_loss_reduce /
 * training_dparams_reduce；声明保留，不新增 recipe/不改节点体）。
 * @return 声明 span
 */
export std::span<const MathReductionOpSpec> mathReductionOpDecls();

/**
 * 按 passState 名查 loss/reduction 专用节点声明。
 * @param passState 契约 pass state 名（如 "training_loss"）
 * @return 命中项指针；未命中返回 nullptr
 */
export const MathReductionOpSpec* findMathReductionOpDecl(std::string_view passState);

}  // namespace Knodax
