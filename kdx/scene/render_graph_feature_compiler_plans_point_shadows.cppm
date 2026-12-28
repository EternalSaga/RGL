module;
#include <fmt/format.h>
export module render_graph_feature_compiler:plans_point_shadows;

import render_graph_feature_compiler;  // RgFeaturePlan（本分区导出 plan 声明）
import :helpers;                       // deferredLightAnchor / featureRefusal / hasPass / hasAttachment
import kdxstd;
import render_graph;                   // RgPassDesc / RgAttachmentDesc / RgPassAttachment
import render_graph_features;          // RgRefusalCode
import pass_vocabulary;                // kPointShadow* / kPointEvssm* 名字常量

// 点光阴影的 plan 分区（下一批渲染图收口第 3 刀；I2 Phase 1c 起的四档共用体在此）。
//
// ## 为什么是一条独立缝（判据 = 职责边界，不是文件余量）
//
// 四档 point_shadows 共用同一条 `point_shadow` 全屏 pass；evssm/hybrid 两档还额外把
// 「face 深度图集 graphics pass + 矩链 compute pass」两枚模块自有图节点接在它之前。
// 这条「一条全屏 pass + 两枚共享同一数据层的节点」的形状只属于点光阴影，与通用链
// （velocity / taa / ssr…）或方向光阴影（`planShadowEvssm`）的失效形态不同轴。
// 触发点 = `:plans` 473/500 代码行：再加一整段点光 EVSSM 接线就撞线，按硬规矩拆而不是压注释。

namespace Knodax {

namespace {

/**
 * point_shadow 的**共用计划体**（I2 Phase 1c：off 之外四档同形的前半）：一附件 + 一全屏 pass +
 * light 输入 +（透明段在场时）transparent 输入。`featureId` 只进两条拒绝的文案，图形态一字节不差
 * ——所以 `.rt` 的拒绝消息（既有的图哈希锚）与它逐字相同，新档各自点名自己的实现 id。
 */
RgFeaturePlan planPointShadow(const RgGraphDesc& desc, std::string_view featureId) {
	RgFeaturePlan plan;
	if (hasPass(desc, kPointShadowPassName))
		return plan;  // 幂等：已接好 = 成功，无 op
	// 锚点 + G-buffer 契约 = `deferredLightAnchor`（内联重写那一份已收口；两条 refusal 的
	// code / anchor / message 逐字不变，feature id 由调用方给）。
	const auto lightIdx = deferredLightAnchor(desc, plan, featureId);
	if (!lightIdx)
		return plan;
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = std::string{kPointShadowName},
			.kind = RgAttachmentKind::offscreen,
			.format = std::string{kPointShadowFormat}}});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kPointShadowPassName},
			.kind = RgPassKind::drawLight, .state = std::string{kPointShadowState},
			.outputs = {RgPassAttachment{.attachment = std::string{kPointShadowName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store,
				.clear = RgClearValue{{1.0f, 1.0f, 1.0f, 1.0f}, 1.0f}}},
			.inputs = {
				RgPassAttachment{.attachment = std::string{kGBufferPositionName},
					.usage = RgUsage::sampleRead},
				RgPassAttachment{.attachment = std::string{kGBufferNormalName},
					.usage = RgUsage::sampleRead}}},
		.anchor = desc.passes[*lightIdx].name});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = desc.passes[*lightIdx].name,
		.input = RgPassAttachment{.attachment = std::string{kPointShadowName},
			.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
			.storeOp = RgStoreOp::store}});
	// P2b：透明段也要采它（transparent.frag 的 transmission 分支把 pointVisibility 交给
	// shadeLights 的点光分支）——保留这条 legacy 图边以维持既有图形态/布局查询；P2-I I1 起
	// 真实可见度经 storage buffer binding 63 读取，由 `Renderer::pointVisibilityPassPre` 发
	// RAW/WAR buffer 屏障（图边不再代表数据依赖）。
	// 只在透明段存在时追加：没有透明段就没有消费者（点光 pass 本身不要求透明段）。
	for (const auto& pass : desc.passes)
		if (pass.drawSource == "transparent")
			plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
				.targetPass = pass.name,
				.input = RgPassAttachment{.attachment = std::string{kPointShadowName},
					.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}});
	return plan;
}

/**
 * evssm/hybrid 的图扩展：在 point_shadow 之前接两枚节点。
 *
 * 形状：两枚图属 RT 附件（`point_evssm_depth` depthOffscreen + `point_evssm_moments` 多 mip
 * offscreen，规格由共享工厂按策略参数单源给）→ `point_evssm_face`（graphics，depthWrite）→
 * `point_evssm_moments`（compute，读 depth、写 moments）→ `point_shadow` 补 moments
 * sampleRead 输入。两个 insert 都锚在 `point_shadow` 上：先插 face、再插 moments ⟹ 执行序
 * face → moments → point_shadow（applyFeaturePlan 逐 op 作用于演进中的图）。
 *
 * 图产布局链/barrier 与 face 的 depth beginRendering 条目；节点体拿 `GraphicsPassTargets`
 * 的解析深度目标录制（不再自己 ensure / 自转布局）。
 * @param desc 当前工作图（只读；point_shadow 已由 planPointShadow 声明）
 * @param plan 已含 point shadow 前半的计划（本函数追加后返回同一份）
 * @param input 计划输入（点光 EVSSM 策略：`pointEvssmMaxLights`/`pointEvssmFaceResolution`）
 * @param featureId 实现 id（拒绝文案用）
 * @return 计划（失败时 plan.refusal 已填）
 */
RgFeaturePlan appendPointEvssmGraph(const RgGraphDesc& desc, RgFeaturePlan plan,
	const RgPlanInput& input, std::string_view featureId) {
	const bool hasFace = hasPass(desc, kPointEvssmFaceState);
	const bool hasMoments = hasPass(desc, kPointEvssmMomentsState);
	if (hasFace && hasMoments)
		return plan;  // 幂等：两枚节点都在 = 已接好
	if (hasFace != hasMoments) {
		// 半截图 = 上一次落图没有原子完成（或有人手改了图）。不猜缺的那一半，点名拒绝。
		plan.refusal = featureRefusal(RgRefusalCode::invalidEdit, std::string{featureId},
			std::string{kPointShadowPassName},
			fmt::format("点光 EVSSM 节点只落了一半（face={} moments={}）——图不是本计划落的，拒绝补全",
				hasFace, hasMoments));
		return plan;
	}
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = pointEvssmDepthAttachmentDesc(input.pointEvssmMaxLights,
			input.pointEvssmFaceResolution)});
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = pointEvssmMomentsAttachmentDesc(input.pointEvssmMaxLights,
			input.pointEvssmFaceResolution)});
	// face 深度图集（graphics 节点体）：depthWrite 产出边由图标出布局转换与 beginRendering
	// 的 depth 条目（节点体经 GraphicsPassTargets 拿解析好的 view/layout/load-clear/store）。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kPointEvssmFaceState},
			.kind = RgPassKind::graphics, .state = std::string{kPointEvssmFaceState},
			.outputs = {RgPassAttachment{
				.attachment = std::string{kPointEvssmDepthAttachment},
				.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}}},
		.anchor = std::string{kPointShadowPassName}});
	// 矩链（compute 节点体，bodyOwned）：读深度图集、写矩图。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = std::string{kPointEvssmMomentsState},
			.kind = RgPassKind::compute, .state = std::string{kPointEvssmMomentsState},
			.compute = RgComputeDesc{
				// schema 占位：bodyOwned 档不消费 workgroup。
				.workgroup = {1u, 1u, 1u},
				.dispatch = RgComputeDispatch::bodyOwned},
			.outputs = {RgPassAttachment{
				.attachment = std::string{kPointEvssmMomentsAttachment},
				.usage = RgUsage::storageImageWrite}},
			.inputs = {RgPassAttachment{
				.attachment = std::string{kPointEvssmDepthAttachment},
				.usage = RgUsage::sampleRead}}},
		.anchor = std::string{kPointShadowPassName}});
	// 消费者边：point_shadow 的 EVSSM 变体确实采矩图（binding 15）。图看见它才会把
	// write→read 记成共享；也正因这条边，矩图附件不是"零使用"。
	plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = std::string{kPointShadowPassName},
		.input = RgPassAttachment{
			.attachment = std::string{kPointEvssmMomentsAttachment},
			.usage = RgUsage::sampleRead}});
	return plan;
}

}  // namespace

// 四档 wrapper 定义在匿名 namespace 之外（:plans 的主接口消费它们作静态表项）：
// 同 `planShadowIzb` 的理由，内部链接的定义不满足跨分区的名字查找。

/** point_shadows = rt：旧 RT 档（图哈希锚；拒绝文案逐字不变）。 */
RgFeaturePlan planPointShadowRt(const RgGraphDesc& desc, const RgPlanInput&) {
	return planPointShadow(desc, "point_shadows.rt");
}

/** point_shadows = rt_ssp：RT 多 SSP 档（图面同 rt）。 */
RgFeaturePlan planPointShadowRtSsp(const RgGraphDesc& desc, const RgPlanInput&) {
	return planPointShadow(desc, "point_shadows.rt_ssp");
}

/** point_shadows = evssm：point_shadow 前半 + face 深度图集 + 矩链两枚图节点。 */
RgFeaturePlan planPointShadowEvssm(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan = planPointShadow(desc, "point_shadows.evssm");
	if (plan.refusal.refused())
		return plan;
	return appendPointEvssmGraph(desc, std::move(plan), input, "point_shadows.evssm");
}

/** point_shadows = hybrid：近 RT 多 SSP / 远 EVSSM；图面同 evssm（EVSSM 层两枚节点）。 */
RgFeaturePlan planPointShadowHybrid(const RgGraphDesc& desc, const RgPlanInput& input) {
	RgFeaturePlan plan = planPointShadow(desc, "point_shadows.hybrid");
	if (plan.refusal.refused())
		return plan;
	return appendPointEvssmGraph(desc, std::move(plan), input, "point_shadows.hybrid");
}

}  // namespace Knodax
