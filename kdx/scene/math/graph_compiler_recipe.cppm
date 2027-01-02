module;
// This file is part of the Knodax math view declaration layer.
//
// graph_compiler_recipe —— MathRecipe 的**纯值图编译器**（kdxscene，零设备、零 Vulkan/Slang）。
//
// ## 公共入口定位
//
// 本模块是 `kdxsub_graph_compiler` 共享库的对外公共入口之一（与 `graph_compiler` /
// `graph_compiler_plans` 并列）：只暴露中性的 MathRecipe 编译/打包机制（纯值类型 +
// 纯函数），不承载任何具体子系统的 recipe 数据或特性语义；子系统（例如训练）可经公共
// 入口消费本机制，不再直接 import 编译器实现分区。
//
// ## 为什么单独一个模块（拆的判据 = 职责边界，不是文件余量）
//
// recipe 只做 PyTorch 式前向声明（端口 + op 归属 + 静态反向内核身份）；「反向 pass 怎么落图、
// shader 入口/workgroup 是多少、binding 号/来源角色是什么、push 字节从哪个规范上下文取、
// pass 顺序与派生前置是什么」全部由本编译器从：
//   图视图（pass/附件/链头色输入）+ recipe 目录 + 反射执行元数据（compute_exec_metadata）
//   + compute_bindings_generated + 规范帧常量上下文（upscale_push_context）+ upscaleParitySlots 单源
// 推导成纯值 `RgComputeExecutionDesc`。落图仍由 lua_graph_plan_builder_recipe 走既有
// RgEditOp 通路；本模块不碰设备、不 import kdxframe。
//
// ## 硬拒绝（不静默兜底）
//
// 缺反射元数据 / 缺 binding 或重复覆盖 / 缺 push 字段来源 / 类型不符 / workgroup 非法 /
// 缺导数入口 / 缺主输出 / 缺生产者 / 端口依赖成环 → 结构化 `MathRecipeCompileRefusal`，
// 不回落手写表、不留默认值。

export module graph_compiler_recipe;

import kdxstd;
export import math_view;  // MathRecipe 声明层类型 + ComputePushFieldKind / UpscalePushSourceKind

namespace Knodax {

/** 主输出附件 extent 分类（决定通用节点体更新哪个共享运行期 extent 字段）。 */
export enum class RgComputeExtentBase : uint8_t {
	render = 0,
	swapchain = 1,
	fixed = 2,
};

/** 图视图里的一个附件（最小纯查询面；物理附件名 + 资源种类 + extent 基准分类）。 */
export struct MathRecipeGraphAttachment {
	std::string_view name;
	MathResourceKind kind = MathResourceKind::image;
	RgComputeExtentBase extentBase = RgComputeExtentBase::render;
};

/**
 * 纯值图视图（沿用 GraphPlan 的查询面；不 import lua.embed / 不持设备）：
 * 附件表、pass state 名集合、链头色输入解析结果（图事实；失败 = 空串）。
 */
export struct MathRecipeGraphView {
	std::span<const MathRecipeGraphAttachment> attachments;
	std::span<const std::string_view> passes;
	std::string_view chainColorInput;
};

/** 编译拒绝码（结构化；调用方按 code 归因，不解析消息）。 */
export enum class MathRecipeCompileError : uint8_t {
	none = 0,
	invalidRecipe,
	missingDerivativeEntry,
	reflectionMissing,
	workgroupInvalid,
	missingRole,
	missingBinding,
	duplicateBinding,
	bindingMismatch,
	missingPushSource,
	pushTypeMismatch,
	sizeFromInvalid,
	missingProducer,
	dependencyCycle,
};

/** 结构化拒绝（首条即根因；message 点名 recipe 与具体字段）。 */
export struct MathRecipeCompileRefusal {
	MathRecipeCompileError code = MathRecipeCompileError::none;
	std::string message;
};

/** binding 行的来源角色（按反射顺序；号来自 compute_bindings_generated）。 */
export enum class RgComputeBindingRole : uint8_t {
	graphAttachment = 0,  ///< 图附件（catalogView / chainColorInput）
	phasePair = 1,        ///< 相位槽组（phaseGroup + phaseRole；奇偶各选一相）
	externalSlot = 2,     ///< 外部固定槽角色（不画图边）
	paramBuffer = 3,      ///< 参数缓冲（图边 + 角色解析）
	sampler = 4,          ///< 采样器（不画图边）
};

/** 执行描述的一条 binding：号/名/角色/图附件名/相位两相选择/读写方向。 */
export struct RgComputeBindingDesc {
	uint32_t binding = 0;
	std::string name;
	RgComputeBindingRole role = RgComputeBindingRole::graphAttachment;
	std::string viewName;       ///< 图附件物理名 / 外部槽/采样器角色视图名
	std::string phaseViewEven;  ///< 相位对：偶相位选中的物理图附件
	std::string phaseViewOdd;   ///< 相位对：奇相位选中的物理图附件
	RecipePhaseGroup phaseGroup = RecipePhaseGroup::none;
	RecipePhaseRole phaseRole = RecipePhaseRole::none;
	RecipeExternalSlot externalSlot = RecipeExternalSlot::none;
	RecipeSamplerRole samplerRole = RecipeSamplerRole::none;
	bool writable = false;
	bool readable = false;
};

/** push 字段来源行：反射 name/offset/size/typeKind → 规范上下文键（dispatch / 帧常量）。 */
export struct RgComputePushFieldSource {
	std::string name;
	uint32_t offset = 0;
	uint32_t size = 0;
	ComputePushFieldKind typeKind = ComputePushFieldKind::Other;
	UpscalePushSourceKind sourceKind = UpscalePushSourceKind::frameConstant;
	std::string sourceKey;
	uint32_t frameOffset = 0;  ///< 规范帧常量在 UpscaleConstants 内的字节偏移（编译器由规范表派生）
	bool padding = false;
};

/** 一条图边（按端口声明顺序；external/sampler 不产图边）。 */
export struct RgRecipeEdgeDesc {
	RecipeEdgeDirection direction = RecipeEdgeDirection::input;
	MathResourceKind kind = MathResourceKind::image;
	RecipeEdgeUsage usage = RecipeEdgeUsage::sampleRead;
	RecipeEdgePolicy edgePolicy = RecipeEdgePolicy::normal;  ///< 显式边策略（historyDetach）
	std::string attachment;
};

/** 一条反向 pass 的纯值执行描述（不含设备句柄，可无 GPU 单测）。 */
export struct RgComputeExecutionDesc {
	std::string recipeId;
	std::string passState;
	std::string forwardPassState;
	std::string shaderKey;  ///< basename（compute_bindings / exec metadata 键）
	std::string entry;
	uint32_t pushSize = 0;  ///< 反射 push struct 字节数（通用体按它准备零初始化字节缓冲）
	std::string spvPath;    ///< `generated_shaders/<stem>.spv`
	std::array<uint32_t, 3> workgroup{};
	std::string sizeFromAttachment;
	RgComputeExtentBase primaryExtentBase = RgComputeExtentBase::render;
	std::string anchorPass;
	MathRecipeMode mode = MathRecipeMode::autogradFunction;
	RecipeAdjointKind adjointKind = RecipeAdjointKind::autoBwdThinWrapper;
	std::string adjointSourceModule;
	std::string adjointEntry;
	std::string adjointWrapperEntry;
	std::vector<RgComputeBindingDesc> bindings;  ///< 反射顺序
	std::vector<RgComputePushFieldSource> pushFields;  ///< 反射 offset 顺序
	std::vector<RgRecipeEdgeDesc> edges;  ///< 端口声明顺序
	std::vector<std::string> prerequisitePassStates;  ///< 由端口生产/消费关系派生
};

/** 单条 recipe 编译结果。 */
export struct MathRecipeCompileResult {
	bool ok = false;
	MathRecipeCompileRefusal refusal{};
	RgComputeExecutionDesc desc{};
};

/** 整套反向段的逆拓扑编译结果（orderedRecipeIds 顺序 = 落图顺序）。 */
export struct MathRecipeBackwardPlan {
	bool ok = false;
	MathRecipeCompileRefusal refusal{};
	std::vector<std::string> orderedRecipeIds;
	std::vector<RgComputeExecutionDesc> descs;
};

/** MathRecipe 反向段统一插入锚点（由图计划锚点给出；recipe 不再逐条手写）。 */
export std::string_view mathRecipeAdjointAnchorPass();

/**
 * 编译单条 recipe 的反向执行描述。
 * @param recipe 待编译 recipe
 * @param catalog 全部 recipe 目录（用于按输出/输入视图匹配派生前置 pass）
 * @param graph 当前纯值图视图
 * @return 成功 = desc；失败 = 结构化 refusal
 */
export MathRecipeCompileResult compileMathRecipeAdjoint(const MathRecipe& recipe,
	std::span<const MathRecipe> catalog, const MathRecipeGraphView& graph);

/**
 * 按图视图选活跃 recipe（前向 pass 在图的）→ 按端口生产/消费关系建 DAG → 逆拓扑 + 稳定
 * 次序（同层按 catalog 顺序）排序并编译每条描述。
 * 缺生产者 / 成环 = 结构化拒绝。
 * @param recipes 全部 recipe 目录
 * @param graph 当前纯值图视图
 * @return 逆拓扑编译结果
 */
export MathRecipeBackwardPlan compileMathRecipeBackwardPlan(std::span<const MathRecipe> recipes,
	const MathRecipeGraphView& graph);

/**
 * 编译全部目录 recipe 的反向段（目录单源 = math_recipe_catalog；输入 = 当前图视图）。
 * 供运行期装配按图事实一次展开全部活跃 recipe 反向 pass（不按 recipe id 手抄表）。
 * @param graph 当前纯值图视图
 * @return 逆拓扑编译结果
 */
export MathRecipeBackwardPlan compileMathRecipeBackwardPlanForGraphView(
	const MathRecipeGraphView& graph);

/**
 * 校验一份执行描述的 push 写入计划（纯值零设备；构造期/单测可跑）：
 * padding 跳过；dispatch width/height 必须 Uint32/4B 且 sourceKey 对应；frameConstant
 * 必须 sourceKey 非空、typeKind 尺寸与字段 size 一致且 frameOffset+size 不越出
 * constantsBytesSize；所有字段 offset+size 不越出 desc.pushSize。失败 = false + error 点名。
 * @param desc 执行描述
 * @param constantsBytesSize 规范帧常量块字节数（= sizeof(UpscaleConstants)）
 * @param error 失败原因（成功为空）
 * @return true = 计划可用
 */
export bool validateRecipePushPlan(const RgComputeExecutionDesc& desc, uint32_t constantsBytesSize,
	std::string& error);

/**
 * 按反射字段表把 push 字节写进 out（先清零含 padding）：width/height 取本次 dispatch
 * extent，frameConstant 按 frameOffset 从 constantsBytes 取字节。plan 非法/out 尺寸不符 =
 * false + error（不静默零填）。
 * @param desc 执行描述
 * @param constantsBytes 规范帧常量块字节视图
 * @param width dispatch 宽（像素）
 * @param height dispatch 高（像素）
 * @param out 目标字节缓冲（尺寸必须 == desc.pushSize）
 * @param error 失败原因
 * @return true = 写入成功
 */
export bool packRecipePushBytes(const RgComputeExecutionDesc& desc,
	std::span<const uint8_t> constantsBytes, uint32_t width, uint32_t height,
	std::span<uint8_t> out, std::string& error);

}  // namespace Knodax
