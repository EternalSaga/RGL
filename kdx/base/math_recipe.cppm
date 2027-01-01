module;
// This file is part of the Knodax math view declaration layer.
//
// math_recipe —— pass 级 **MathRecipe** 声明层的纯值类型 + 校验器（kdxbase，零设备、
// 零 Vulkan/Slang 依赖）。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// math_view 回答「一条边/一个 op/一个边界适配器怎么声明」；MathRecipe 回答「一个 pass 的
// PyTorch 式前向模块声明：端口（含 shaderBinding/角色/相位）+ 有序 op 归属 + 静态反向内核
// 身份怎么成套声明」。前端端口同时服务反向契约：编译器按 shaderBinding 对照反射 binding
// 表解析号码、按 phaseRole/phaseGroup 走 upscaleParitySlots 单源选相位槽、按角色词表解析
// 采样器/外部槽/参数缓冲；recipe 不再手写 workgroup/sizeFrom/anchor/前置依赖/反向边表。
//
// ## 契约
//
// 判据 = tests/test_math_recipe.cppm（正反锚：必填/唯一/枚举/角色/phaseRole/shaderBinding
// 覆盖/相位族配对、派生归属并集、materialize 幂等/拒绝面）。校验器实现住实现分区
// `math_recipe:impl`（接口瘦身）。

export module math_recipe;

import kdxstd;
export import math_view;

namespace Knodax {

/** materialize 决策（幂等/拒绝面的纯值判据）。 */
export enum class RecipeMaterializeAction : uint8_t {
	append = 0,                    ///< 追加伴随 pass
	noopAlreadyPresent = 1,        ///< 同名 pass 已在图里（幂等）
	refuseNotBackprop = 2,         ///< backprop=false（推断图不追加）
	refuseMissingPrerequisite = 3, ///< 缺前置视图/pass/锚
};

/**
 * 单条端口合法性：edge 合法；枚举值域合法（usage/direction/phase/edgePolicy/phaseRole/
 * phaseGroup/source/role/externalSlot/samplerRole）；shaderBinding 非空；
 *  · graphView：图边 usage↔direction/kind 相容；source/相位语义（相位边只能 image
 *    sampleRead 输入且 phaseRole/phaseGroup 非 none；`chainColorInput` 只能 image sampleRead
 *    输入、非相位、用角色占位名）；catalogView 不得用角色占位名；
 *  · edgePolicy=historyDetach：只允许 graphView + input + sampleRead + image + catalogView
 *    的相位对（非输出/paramBuffer/externalSlot/sampler/storage/chainColorInput）；
 *  · paramBuffer：buffer storageRead 输入、非相位、catalogView、非占位名；
 *  · externalSlot：image sampleRead 输入、非相位、source catalogView、externalSlot 非 none；
 *  · sampler：image sampleRead 输入、非相位、source catalogView、viewName 恰是
 *    `kRecipeSamplerRoleName`、samplerRole 非 none；
 *  · boundaryOpIds / gradManifestIds 逐项非空（空清单合法）。
 * @param port 待判端口
 * @return true = 合法
 */
export bool isValidMathRecipePort(const MathRecipePort& port);

/**
 * op 声明合法性：name 非空；boundaryOpIds / gradManifestIds / paramRefs 逐项非空（可空）。
 * @param op 待判 op
 * @return true = 合法
 */
export bool isValidMathRecipeOp(const MathRecipeOp& op);

/**
 * adjoint 声明合法性：kind 值域合法；adjointPassState/sourceModule/note 非空；
 * manualEntry ⇔ entry 非空、autoBwdThinWrapper ⇔ wrapperEntry 非空，其余档两者必须空。
 * @param adjoint 待判声明
 * @return true = 合法
 */
export bool isValidMathRecipeAdjoint(const MathRecipeAdjoint& adjoint);

/**
 * 单条 recipe 合法性：必填字段非空（id/forwardPassState/primaryOutputBinding/adjoint）；
 * mode 值域合法；autogradFunction 模式要求 adjoint.kind 非 nonDiff；ports/ops 非空；
 * 端口逐项合法；shaderBinding 覆盖唯一（单个端口，或紧邻同族 phaseA/phaseB 两端口共享
 * 同一 shaderBinding 且 phaseRole/phaseGroup 相同非 none 且 edgePolicy 一致；同
 * shaderBinding 不得出现第三种覆盖）；绑定无重复（direction, usage, viewName）；
 * primaryOutputBinding 恰命中一个输出端口且该 shaderBinding 为单端口覆盖；op 逐项合法且
 * name 唯一；边界/梯度/参数归属并集非空。
 * @param recipe 待判 recipe
 * @return true = 合法
 */
export bool isValidMathRecipe(const MathRecipe& recipe);

/**
 * recipe 集合合法性：每条 recipe 合法；id 唯一；adjoint.adjointPassState 唯一（同一伴随
 * pass 不得由两条 recipe 声明——一前向多伴随用不同伴随 pass 的独立 recipe 表达）。
 * @param recipes 待判集合
 * @return true = 合法
 */
export bool isValidMathRecipeSet(std::span<const MathRecipe> recipes);

/**
 * 端口归属的边界适配器 id 并集（op + 端口；去重 + 字典序，写进 recipe 的派生只读面）。
 * @param recipe 待查 recipe
 * @return 排好序的 id 列表
 */
export std::vector<std::string_view> mathRecipeBoundaryOpIds(const MathRecipe& recipe);

/**
 * 端口/op 归属的固定梯度 manifest 行 id 并集（去重 + 字典序）。
 * @param recipe 待查 recipe
 * @return 排好序的 id 列表
 */
export std::vector<std::string_view> mathRecipeGradManifestIds(const MathRecipe& recipe);

/**
 * 端口/op 归属的参数注册表参数名并集（去重 + 字典序）。
 * @param recipe 待查 recipe
 * @return 排好序的参数名列表
 */
export std::vector<std::string_view> mathRecipeParamRefs(const MathRecipe& recipe);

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

/** loss/reduction 专用节点的角色封闭词表（固定顺序归约语义；不重写节点体）。 */
export enum class MathReductionOpRole : uint8_t {
	loss = 0,          ///< 逐像素 loss + dL/dout（training_loss）
	lossReduce = 1,    ///< loss 固定顺序二段归约（training_loss_reduce）
	dparamsReduce = 2, ///< dParams 固定顺序三段归约（training_dparams_reduce）
};

/**
 * loss/reduction 专用节点声明（声明保留，不重写专用节点体、不新增 recipe）。
 * 只登记节点身份 + 源码锚 + 固定顺序归约语义 note；语义事实仍以 shader 源码/专用节点体为准。
 */
export struct MathReductionOpSpec {
	std::string_view passState;   ///< 已知契约常量（pass_vocabulary 的 compute pass state）
	std::string_view sourceFile;  ///< 源码文件（仓库相对路径）
	std::string_view sourceAnchor; ///< 源码中必须出现的片段（≥1 次）
	MathReductionOpRole role = MathReductionOpRole::loss;  ///< 角色封闭词表
	std::string_view note;        ///< 非空口径说明（含固定顺序归约语义）
};

/**
 * 单条 loss/reduction 声明合法性：passState/sourceFile/sourceAnchor/note 非空；role 值域合法。
 * @param spec 待判声明
 * @return true = 合法
 */
export bool isValidMathReductionOpSpec(const MathReductionOpSpec& spec);

/**
 * loss/reduction 声明集合合法性：非空；每条合法；passState 唯一（同一 pass 不得重复声明）。
 * @param specs 待判集合
 * @return true = 合法
 */
export bool isValidMathReductionOpSet(std::span<const MathReductionOpSpec> specs);

}  // namespace Knodax
