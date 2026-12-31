module render_graph_feature_compiler:plans_upscale_own;

import render_graph_feature_compiler;  // RgFeaturePlan / planUpscaleOwn 声明
import :helpers;                       // featureRefusal / hasPass / hasAttachment / sampledColorInput
import kdxstd;
import kdxvk;                          // vk::DescriptorType / vk::ImageUsageFlagBits / vk::ImageLayout
import render_graph;                   // RgPassDesc / RgAttachmentDesc / upscaleOutAttachmentDesc
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kUpscale*State（8 条）/ kTonemapState / kDepthName / kVelocityName
import upscale_types;                  // UpscaleBinding / UpscalePass / UpscaleExtentRule / ...
import upscale_tables;                 // 23 资源表 / 8 pass 绑定表 / 15 动作表（数据单源）

// 自家上采样实现（阶段 3 `upscale.fsr_own`）的**图内骨架 plan 分区**。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 与阶段 1 的单节点 `planUpscale`（1 附件 + 1 bodyOwned 黑盒节点）不同：本 plan 产出
// 「23 个图属附件 + 8 条按 vendor 调度序串联的 bodyOwned compute pass + tonemap redirect」。
// 它的形状契约由**数据模块** `upscale_tables`（资源格式/extent 规则/mip/history/绑定表）
// 驱动，与黑盒 plan 的锚点/拒绝面相似但产出多两个数量级；塞进 `render_graph_feature_compiler:plans_upscale` 会让
// 「阶段 1 黑盒接线的逐字不变」与「阶段 3 8 pass 骨架」混在同一个 diff 里（阶段 1 行为
// 必须逐字不变、不被本刀触碰）。独立分区让下一小步（节点体/执行）只改这一处。
//
// ## 生产 owner（阶段 3A）
//
// `aa.fsr` 前向形状的生产 owner 已迁到 Lua（`kdx/data/plans/upscale_own_plan.lua`，对象
// builder + 生成 `rg.*` 常量，由 `LuaPlanProvider` 装载）；本 C++ 实现只保留为测试 oracle
// （`test_upscale_own_graph` / `tests/test_upscale_plan_lua.cppm` 对拍），不再进生产静态表。
// 两边形状逐字段等价，任一侧改动 = 对拍红。
//
// ## 形状
//
//  · 幂等：图里已有 `upscale_prepare_inputs` pass = 空 ops；
//  · 与 vendor 黑盒互斥：图里已有 `upscale` pass 或 `upscale_out` 附件 = `orderConflict`
//    拒绝（两实现不能混在同一张图里；本 plan 只在显式调用时产出完整替换图）；
//  · 锚点同阶段 1：tonemap 缺 = `missingAnchor`；tonemap 当前色输入 / depth / velocity
//    任一缺 = `missingRole`；
//  · 附件 = 22 枚表驱动（`upscale_tables` 的资源表逐行派生格式/extent/extentBase/
//    mipLevels/history；`upscaledOutput` 行走既有 `upscaleOutAttachmentDesc()` 单源）+ 8 组
//    绑定边的 union/ping-pong 声明；
//  · pass = 8 条 `RgPassKind::compute`（dispatch=bodyOwned，workgroup 取表的 threadGroup*），
//    按 vendor 顺序依次插在 tonemap 之前；末尾把 tonemap 旧色输入 redirect 到 `upscale_out`。
//
// ## 读/写角色裁决（union 覆盖 ping-pong 相位；图不引入 parity 字段）
//
//  · 3 组 ping-pong（accumulation_1/2、luma_history_1/2、internal_upscaled_1/2）：
//    对两枚槽各声明一次 `storageImageReadWrite`（outputs 侧；一次引用 = 读+写），节点体
//    按相位绑 srv/uav；reader 侧（rcas 读 internalUpscaled、luma_pyramid 读 luma1/2 等）
//    对两枚槽各声明 `sampleRead`（union 覆盖相位选择）；
//  · 其余 in-graph 资源按 vendor srv/uav 表：srv → `sampleRead`（采样视图/SRO 布局），
//    uav → `storageImageWrite`（storage 视图/eGeneral 布局）；
//  · 外部输入（inputExposure / inputReactiveMask / inputTransparencyAndCompositionMask）
//    经图外/缺省 1×1 槽由节点体绑定，**不进图边**（阶段 0 契约「默认 1×1/LUT 可模块私有」；
//    图只声明图内生产-消费依赖）。
//  · 1×1 `lanczosLut` / `defaultReactivityMask` / `defaultExposure` 声明为 `reserved=true`
//    图属附件（与 23 资源表一一对应、无 pass 引用不报 never-used 警告；节点体缺省绑定用）。
//  · `aliasable` 资源先按**独立附件**（图模型无别名组；如实记录与 vendor 差别，别名留后续）。
//  · SPD_MIPS：`mipLevels = kUpscaleOwnSpdMipLevels (8)`，描述符链 = 每 mip 一枚
//    STORAGE_IMAGE(General) + 末项全 mip SAMPLED_IMAGE(SRO)（复用矩图/Hi-Z 形态）。
//
// ## clear / discard / reset 承载裁决（录制已接在 `frame/upscale_own` 节点体里）
//
// 图侧 `loadOp`/`storeOp` 只对 colorWrite/depthWrite/transferWrite 生效——compute 的
// `storageImageWrite/ReadWrite` 不进 beginRendering（`planBeginRenderingEntry` 早退），
// 且 15 条动作里「首帧一次 / reset 条件」是动态条件、`RgLoadOp` 是每 pass 静态量 ⟹
// 统一承载 = **节点体在 owning pass 的 dispatch 之前发的 clear 命令**（决策纯逻辑 =
// `upscale_actions::upscaleClearOpsForPass`；清值与 owning pass 见下表）：
//
//  | 动作类（表内 15 条）                  | 条件                  | 承载（owning pass dispatch 前） |
//  | firstExecutionClear (luma1/2)         | 仅首帧 `firstExecution` | `upscale_prepare_inputs` body 前 |
//  | firstExecutionClear (acc1/2)          | 仅首帧 `firstExecution` | `upscale_prepare_reactivity` body 前（该 pass 首次把两枚相位槽以 readWrite 暴露给图） |
//  | resetClear (accumulation 相位槽)      | `resetAccumulation`    | `upscale_prepare_reactivity` body 前（清 SRV 相位槽） |
//  | resetClear (spdMips / frameInfo)      | `resetAccumulation`    | `upscale_luma_pyramid` body 前 |
//  | clearReconstructedDepth (1.0)         | 每帧无条件             | `upscale_prepare_inputs` body 前 |
//  | clearSpdAtomic (0)                    | 每帧无条件             | `upscale_luma_pyramid` body 前 |
//  | clearSpdMips (0)                      | 每帧无条件             | `upscale_luma_pyramid` body 前 |
//  | discardAliasable (5 枚)               | 每帧                   | 无 GPU 命令（vendor VK 后端 discard job 不执行；首次写全幅覆盖） |
//
// 说明：首帧/reset 状态来自 `UpscaleContext`（`firstExecution` / `resetAccumulation`），
// 清值位模式以 A0 dump/`upscale_tables` 为准；图 plan 不落 `loadOp`（避免把动态条件伪装成
// 静态量）、不新增 clear pass；clear 在 GENERAL 布局发并自补 General→General 访问屏障
// （不改图属布局），整数格式走 uint32 清值路径。

namespace Knodax {

namespace {

/**
 * 一条 sampleRead 输入边（compute 采样读；读角色 load/store 不参与图校验，填 load/store 保一致）。
 */
RgPassAttachment sampleIn(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::sampleRead,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
}

/**
 * 一条 storageImageWrite 输出边（compute 节点体写 storage image；loadOp 无执行效果）。
 */
RgPassAttachment writeOut(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::storageImageWrite,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
}

/**
 * 一条 storageImageReadWrite 输出边（ping-pong union：单次引用同时覆盖读+写）。
 */
RgPassAttachment readWriteOut(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name},
		.usage = RgUsage::storageImageReadWrite, .loadOp = RgLoadOp::load,
		.storeOp = RgStoreOp::store};
}

/**
 * 一条 buffer storageRead 输入边（阶段 3B-1：可训练参数缓冲；load/store 占位同读边约定）。
 */
RgPassAttachment storageReadIn(std::string_view name) {
	return RgPassAttachment{.attachment = std::string{name}, .usage = RgUsage::storageRead,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store};
}

/**
 * 一条 appendAttachment op。
 */
RgEditOp appendAttachmentOp(RgAttachmentDesc desc) {
	return RgEditOp{.kind = RgEditOpKind::appendAttachment, .attachment = std::move(desc)};
}

/**
 * 一条 bodyOwned compute pass（workgroup/state 取表；state = pass 名 = 注册表条目名）。
 */
RgPassDesc makeOwnPass(UpscalePass id, std::initializer_list<RgPassAttachment> outputs,
	std::initializer_list<RgPassAttachment> inputs) {
	const auto specs = upscalePassSpecs();
	const UpscalePassSpec& ps = specs[static_cast<size_t>(id)];
	const std::string state{ps.stateName};
	return RgPassDesc{.name = state,
		.kind = RgPassKind::compute, .state = state,
		.compute = RgComputeDesc{
			.workgroup = {ps.threadGroupX, ps.threadGroupY, ps.threadGroupZ},
			.dispatch = RgComputeDispatch::bodyOwned},
		.outputs = outputs, .inputs = inputs};
}

/**
 * 一条插在 tonemap 之前的 pass op。
 */
RgEditOp insertPassOp(RgPassDesc pass, std::string_view anchor) {
	return RgEditOp{.kind = RgEditOpKind::insertPassBefore, .pass = std::move(pass),
		.anchor = std::string{anchor}};
}

/**
 * 找 tonemap pass（锚点；不在 = nullptr）。
 */
const RgPassDesc* findTonemapPass(const RgGraphDesc& desc) {
	for (const auto& pass : desc.passes)
		if (pass.name == kTonemapState)
			return &pass;
	return nullptr;
}

/**
 * 落 23 枚表驱动附件（规格单源 = `render_graph` 的 `upscaleOwnAttachmentDescs()`：plan 与
 * 节点体构造期 ensure 吃同一份）。
 * @return 空值 = 全部落账；否则拒绝消息（规格工厂抛出的未知 binding）
 */
std::optional<std::string> appendOwnAttachments(RgFeaturePlan& plan) {
	for (const auto& attachment : upscaleOwnAttachmentDescs())
		plan.ops.push_back(appendAttachmentOp(attachment.desc));
	// 阶段 3B-1：可训练参数缓冲（buffer 档 resident；尺寸由 owner 经生成契约 sizeof 登记）。
	plan.ops.push_back(appendAttachmentOp(RgAttachmentDesc{
		.name = std::string{kUpscaleParamBufferName}, .kind = RgAttachmentKind::buffer,
		.format = "inherit", .resident = true}));
	return std::nullopt;
}

/**
 * 8 条 pass 按 vendor 调度序插在 tonemap 之前（每次 insertPassBefore(tonemap) 追加在上一段后）。
 */
void appendOwnPasses(RgFeaturePlan& plan, std::string_view anchor, std::string_view colorInput) {
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::prepareInputs,
			{writeOut(kUpscaleDilatedMotionVectorsName), writeOut(kUpscaleDilatedDepthName),
				writeOut(kUpscaleReconstructedPrevNearestDepthName),
				writeOut(kUpscaleIntermediateFp16x1Name), writeOut(kUpscaleLuma1Name),
				writeOut(kUpscaleLuma2Name)},
			{sampleIn(colorInput), sampleIn(kVelocityName), sampleIn(kDepthName)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::lumaPyramid,
			{writeOut(kUpscaleSpdAtomicName), writeOut(kUpscaleFrameInfoName),
				writeOut(kUpscaleSpdMipsName), writeOut(kUpscaleFarthestDepthMip1Name)},
			{sampleIn(kUpscaleLuma1Name), sampleIn(kUpscaleLuma2Name),
				sampleIn(kUpscaleIntermediateFp16x1Name)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::shadingChangePyramid,
			{writeOut(kUpscaleSpdAtomicName), writeOut(kUpscaleSpdMipsName)},
			{sampleIn(kUpscaleLuma1Name), sampleIn(kUpscaleLuma2Name),
				sampleIn(kUpscaleDilatedMotionVectorsName)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::shadingChange,
			{writeOut(kUpscaleShadingChangeName)}, {sampleIn(kUpscaleSpdMipsName)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::prepareReactivity,
			{writeOut(kUpscaleDilatedReactiveMasksName), writeOut(kUpscaleNewLocksName),
				readWriteOut(kUpscaleAccumulation1Name),
				readWriteOut(kUpscaleAccumulation2Name)},
			{sampleIn(kUpscaleReconstructedPrevNearestDepthName),
				sampleIn(kUpscaleDilatedMotionVectorsName),
				sampleIn(kUpscaleDilatedDepthName), sampleIn(kUpscaleShadingChangeName),
				sampleIn(kUpscaleLuma1Name), sampleIn(kUpscaleLuma2Name),
				storageReadIn(kUpscaleParamBufferName)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::lumaInstability,
			{readWriteOut(kUpscaleLumaHistory1Name), readWriteOut(kUpscaleLumaHistory2Name),
				writeOut(kUpscaleIntermediateFp16x1Name)},
			{sampleIn(kUpscaleDilatedReactiveMasksName),
				sampleIn(kUpscaleDilatedMotionVectorsName), sampleIn(kUpscaleLuma1Name),
				sampleIn(kUpscaleLuma2Name)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::accumulateSharpen,
			{readWriteOut(kUpscaleInternalUpscaled1Name),
				readWriteOut(kUpscaleInternalUpscaled2Name), writeOut(kUpscaleNewLocksName)},
			{sampleIn(kUpscaleDilatedReactiveMasksName),
				sampleIn(kUpscaleDilatedMotionVectorsName),
				sampleIn(kUpscaleFarthestDepthMip1Name),
				sampleIn(kUpscaleIntermediateFp16x1Name), sampleIn(colorInput),
				storageReadIn(kUpscaleParamBufferName)}),
		anchor));
	plan.ops.push_back(insertPassOp(
		makeOwnPass(UpscalePass::rcas, {writeOut(kUpscaleOutName)},
			{sampleIn(kUpscaleInternalUpscaled1Name),
				sampleIn(kUpscaleInternalUpscaled2Name),
				storageReadIn(kUpscaleParamBufferName)}),
		anchor));
}

}  // namespace

/**
 * 阶段 3 自家上采样（`upscale.fsr_own`）图内骨架 plan（声明/契约见主接口）。
 *
 * 完整形状/读写角色/clear 承载裁决见文件头；函数体只做「校验 → 按数据表落 22 附件 +
 * upscale_out → 按 vendor 序插 8 条 compute pass → redirect tonemap」。
 */
RgFeaturePlan planUpscaleOwn(const RgGraphDesc& desc, const RgPlanInput&) {
	RgFeaturePlan plan;
	// 幂等：名字是判据（同一份 desc 可能被重编译/trial 跑两次）。
	if (hasPass(desc, kUpscalePrepareInputsState))
		return plan;
	// 与 vendor 黑盒实现互斥：不许在同一张图里混两套 upscale 节点/输出。
	if (hasPass(desc, kUpscaleState) || hasAttachment(desc, kUpscaleOutName)) {
		plan.refusal = featureRefusal(RgRefusalCode::orderConflict, "upscale.fsr_own",
			std::string{kUpscaleState},
			"图里已有 vendor upscale 节点或 upscale_out 附件（两实现互斥，不能混图）");
		return plan;
	}
	const RgPassDesc* tonemap = findTonemapPass(desc);
	if (tonemap == nullptr) {
		plan.refusal = featureRefusal(RgRefusalCode::missingAnchor, "upscale.fsr_own",
			std::string{kTonemapState},
			"图里没有 tonemap pass（upscale.fsr_own 要插在它之前、并 redirect 它的色输入）");
		return plan;
	}
	const auto colorInput = sampledColorInput(desc, tonemap->name);
	if (!colorInput) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "upscale.fsr_own",
			"tonemap color input",
			"tonemap 没有 sampleRead 的色输入（自家 upscale 不知道该从哪张链头取色）");
		return plan;
	}
	if (!hasAttachment(desc, kDepthName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "upscale.fsr_own",
			std::string{kDepthName}, "图里没有 depth 附件（上采样要读深度）");
		return plan;
	}
	if (!hasAttachment(desc, kVelocityName)) {
		plan.refusal = featureRefusal(RgRefusalCode::missingRole, "upscale.fsr_own",
			std::string{kVelocityName}, "图里没有 velocity 附件（时域上采样要读速度场）");
		return plan;
	}
	if (auto error = appendOwnAttachments(plan)) {
		plan.ops.clear();
		plan.refusal = featureRefusal(RgRefusalCode::invalidEdit, "upscale.fsr_own",
			std::string{kUpscalePrepareInputsState}, *error);
		return plan;
	}
	appendOwnPasses(plan, tonemap->name, *colorInput);
	// tonemap 旧色输入 → upscale_out（sampleRead）。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = tonemap->name, .fromAttachment = *colorInput,
		.toAttachment = std::string{kUpscaleOutName}, .usage = RgUsage::sampleRead});
	return plan;
}

}  // namespace Knodax
