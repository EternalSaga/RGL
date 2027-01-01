module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe —— pass 级 **MathRecipe** 声明层的纯值类型 + 校验器（kdxbase，零设备、
// 零 Vulkan/Slang 依赖）。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// math_view 回答「一条边/一个 op/一个边界适配器怎么声明」；MathRecipe 回答「一个 pass 的
// 有序 op 引用 + 输入输出视图绑定 + 边界适配 + adjoint 政策怎么成套声明」。前者是**零件**，
// 后者是**装配单**——失效形态不同轴（零件非法 vs 装配单引用了不存在的零件/相位只画了单边/
// 手动入口与 adjointEntry 不一致）。recipe 只声明不复制签名/默认值/源码锚：op 走 math_ops
// 名引用、梯度口径走 `upscale_grad_manifest.lua` 行 id 引用、参数走注册表参数名引用、
// 边界走 BoundaryOpSpec id 引用；前向/反向节点仍经既有 Lua `GraphPlan` 通路落图。
//
// ## 契约
//
// 判据 = tests/test_math_recipe.cppm（正反锚：必填/唯一/枚举/引用合法、manual ⇔ entry、
// 双相位边必须成对、外部槽口径、materialize 幂等/拒绝面）。校验器实现住实现分区
// `math_recipe:impl`（接口瘦身）。

export module math_recipe;

import kdxstd;
import math_view;

namespace Knodax {

/** recipe 图边的使用档（materializer 映射到图 usage）。 */
export enum class RecipeEdgeUsage : uint8_t {
	sampleRead = 0,        ///< image sampleRead（load/store）
	storageRead = 1,       ///< buffer storageRead
	storageImageWrite = 2, ///< image storageImageWrite（load/store）
};

/** 图边方向（输入 / 输出；顺序 = materializer 画边顺序）。 */
export enum class RecipeEdgeDirection : uint8_t { input = 0, output = 1 };

/**
 * 相位别名成员标记：single = 非相位边；phaseA / phaseB 必须成对出现（静态图两相都画边，
 * 不允许只画单相——单相边 = 节点体按相位状态绑定时另一相缺边）。
 */
export enum class RecipeEdgePhase : uint8_t { single = 0, phaseA = 1, phaseB = 2 };

/** 一条 recipe 视图绑定：catalog viewName + 用途/方向/相位 + external 槽口径。 */
export struct MathRecipeBinding {
	MathEdgeRef edge{};  ///< kind + catalog viewName + sliceMask
	RecipeEdgeUsage usage = RecipeEdgeUsage::sampleRead;  ///< 图 usage 档
	RecipeEdgeDirection direction = RecipeEdgeDirection::input;  ///< 输入 / 输出
	RecipeEdgePhase phase = RecipeEdgePhase::single;  ///< 相位别名成员
	bool external = false;  ///< external 槽（如 exposure）：声明存在但不画图边
};

/** adjoint 政策档（不运行期生成 shader/SPV）。 */
export enum class RecipeAdjointKind : uint8_t {
	autoBwdThinWrapper = 0,  ///< `[Differentiable]` 叶子 + 静态薄包装 `bwd_diff` 入口
	manualEntry = 1,         ///< 手写伴随入口（`entry` 必填）
	nonDiff = 2,             ///< 不可微（无伴随入口）
};

/** recipe 的 adjoint 政策/入口声明。 */
export struct MathRecipeAdjoint {
	RecipeAdjointKind kind = RecipeAdjointKind::autoBwdThinWrapper;  ///< 政策档
	std::string_view entry;         ///< manualEntry 档必填；其余档必须空
	std::string_view wrapperEntry;  ///< autoBwdThinWrapper 档必填（静态薄包装入口名）；其余档必须空
	std::string_view sourceModule;  ///< 伴随 shader 模块（仓库相对路径；非空）
	std::string_view note;          ///< 口径说明（非空；不运行期生成 shader）
};

/**
 * 一个 pass 的 MathRecipe：有序 op 引用 + 视图绑定 + 边界适配引用 + adjoint 政策。
 * 字段只存 id/名字引用（mathOps 名 / BoundaryOpSpec id / manifest 行 id / 参数名），
 * 不复制签名/默认值/源码锚（各自真相源单处）。
 */
export struct MathRecipe {
	std::string_view id;                 ///< recipe 唯一 id（catalog 查找键）
	std::string_view forwardPassState;   ///< 前向 pass state 名（契约常量）
	std::string_view adjointPassState;   ///< 伴随 pass state 名（图 pass name/state 同源）
	std::array<uint16_t, 3> workgroup{}; ///< 伴随 pass 工作组分（三轴 >= 1）
	std::string_view adjointSizeFrom;    ///< dispatch sizeFrom 视图绑定名（catalog viewName）
	std::string_view adjointAnchorPass;  ///< 插入锚点 pass 名（insert_before）
	std::span<const MathRecipeBinding> bindings;  ///< 输入/输出视图绑定（顺序 = 画边顺序）
	std::span<const std::string_view> mathOps;    ///< 有序 op 引用（math_ops 名）
	std::span<const std::string_view> boundaryOpIds;  ///< 边界适配器 id 引用
	std::span<const std::string_view> gradManifestIds;  ///< 固定梯度 manifest 行 id 引用
	std::span<const std::string_view> paramRefs;  ///< 参数注册表参数名引用
	MathRecipeAdjoint adjoint{};  ///< adjoint 政策/入口声明
};

/** materialize 决策（幂等/拒绝面的纯值判据）。 */
export enum class RecipeMaterializeAction : uint8_t {
	append = 0,                    ///< 追加伴随 pass
	noopAlreadyPresent = 1,        ///< 同名 pass 已在图里（幂等）
	refuseNotBackprop = 2,         ///< backprop=false（推断图不追加）
	refuseMissingPrerequisite = 3, ///< 缺前置视图/pass/锚
};

/**
 * 单条 recipe 视图绑定合法性：edge 合法；枚举值域合法；external 档必须输入且非相位边
 * 且非 storage image；相位边只能是 image sampleRead 输入且非 external；相位 A/B 由
 * recipe 级配对判据检查。
 * @param binding 待判绑定
 * @return true = 合法
 */
export bool isValidMathRecipeBinding(const MathRecipeBinding& binding);

/**
 * adjoint 声明合法性：kind 值域合法；sourceModule/note 非空；manualEntry ⇔ entry 非空、
 * autoBwdThinWrapper ⇔ wrapperEntry 非空，其余档两者必须空。
 * @param adjoint 待判声明
 * @return true = 合法
 */
export bool isValidMathRecipeAdjoint(const MathRecipeAdjoint& adjoint);

/**
 * 单条 recipe 合法性：必填字段非空（id/forwardPassState/adjointPassState/adjointSizeFrom/
 * adjointAnchorPass）；workgroup 三轴 >= 1；bindings/mathOps/boundaryOpIds/gradManifestIds
 * 非空；各清单逐项非空且清单内唯一；绑定无重复（direction, usage, viewName）；相位别名
 * phaseA/phaseB 成对（计数相等，不允许只画单相）；adjoint 声明合法。
 * @param recipe 待判 recipe
 * @return true = 合法
 */
export bool isValidMathRecipe(const MathRecipe& recipe);

/**
 * recipe 集合合法性：每条 recipe 合法且 id 唯一（无重复 recipe）。
 * @param recipes 待判集合
 * @return true = 合法
 */
export bool isValidMathRecipeSet(std::span<const MathRecipe> recipes);

/**
 * materialize 决策（幂等/拒绝面）：backprop=false 优先拒绝；同名 pass 已在图 = 幂等 no-op；
 * 前置不满足 = 拒绝；否则 append。
 * @param backprop 图级反向开关
 * @param passPresent 伴随 pass 是否已在图里/待落图
 * @param prerequisitesOk 前置视图/pass/锚是否齐备
 * @return 决策
 */
export RecipeMaterializeAction decideRecipeMaterialize(bool backprop, bool passPresent,
	bool prerequisitesOk);

}  // namespace Knodax
