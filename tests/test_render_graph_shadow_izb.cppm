module;
/**
 * test_render_graph_shadow_izb —— `shadow.izb` 落图（下一批渲染图收口第 2 刀）
 *
 * ## 被测契约（四句话）
 *
 *  1. `shadow.izb` 现在是**有 plan 的实现**：plan 追加 `izb_head` / `izb_nodes` / `izb_mask`
 *     三枚 buffer 附件 + 在 deferred light pass 之前插 `izb_create`（compute，bodyOwned；
 *     读 depth、写 head/nodes）+ `izb_mask`（graphics；读 head/nodes、写 mask）+ 给 light
 *     补一条 mask storageRead 输入。
 *  2. 位置由**图的依赖**表达：create 在 depth 写者之后（它读 depth）、mask 在 create 之后
 *     （读 head/nodes）、两者都在 light 之前（light 读 mask）。
 *  3. `izb=false` **不落**两条 pass 与三枚附件（同一份 plan 只对生效档执行）。
 *  4. plan 幂等；缺 light = `missingAnchor`、缺 depth = `missingRole`（结构化拒绝）。
 *
 * ## 期望值出处（不抄实现返回值）
 *
 * pass/附件名来自 `pass_vocabulary` 的单一来源常量；「create 读 depth、mask 读 head/nodes、
 * light 读 mask」是本刀契约本身（IZB 从深度建链、mask 消费链、light.frag 无条件 Load mask），
 * 不是实现恰好这样写。拒绝码/锚点按 `RgRefusal` 的接口语义断言。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  1. plan 不插 pass（只 append 附件）→ 组 1 的 pass 找不到红。
 *  2. 去掉 light 的 mask 输入边 → 组 1 的消费者断言红。
 *  3. create 的 depth 输入删掉 → 组 1 的「depth 写者之后」断言红。
 *  4. plan 锚错 pass（插在 light 之后）→ 组 1 的位置断言红。
 *  5. mask 不在 create 之后（插序反过来）→ 组 1 的 create < mask 断言红。
 *  6. catalog 给关档也挂计划（或 plan 不看生效档）→ 组 2 红。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <string>
#include <string_view>
#include <vector>

export module test_render_graph_shadow_izb;

import kdxstd;
import kdxvk;
import vkerror;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_config;
import runtime_config;
import shadow_config;
import pass_vocabulary;  // kIzbCreateState / kIzbMaskState / kIzb*Attachment / kDeferredLightState
import izb_service;      // registerIzbGraphAttachments（与生产同一登记口径）
import izb_shadow;       // kIzb*Attachment 再导出

namespace Knodax {
namespace {

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

std::string configPath(std::string_view file) {
#ifdef KDX_TEST_CONFIG_DIR
	return std::string{KDX_TEST_CONFIG_DIR} + "/" + std::string{file};
#else
	return "configs/" + std::string{file};
#endif
}

RuntimeConfig productionRuntime() {
	auto loaded = loadRuntimeConfig(configPath("runtime.lua"));
	REQUIRE(loaded.has_value());
	return *loaded;
}

ShadowConfig productionShadow() {
	auto loaded = loadShadowConfig(configPath("shadow.lua"));
	REQUIRE(loaded.has_value());
	return *loaded;
}

/**
 * 仓库配置 + 指定 izb 开关的终图。三枚 IZB buffer 用生产登记口径注册（图编译要求名字
 * 已注册且字节 >0；写上界对账也走同一函数）。
 */
RgGraphAssemblyResult assembleWithIzb(bool izbOn, ShadowMode mode = ShadowMode::csm) {
	// 与生产同一条注册面（注册表进程级、幂等；单独跑本用例也不依赖别的用例先注册）。
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	registerIzbGraphAttachments(vk::Extent2D{1280u, 720u}, 512u);
	auto selection = loadRenderGraphConfig(configPath("render_graph.lua"));
	REQUIRE(selection.has_value());
	ShadowConfig shadow = productionShadow();
	shadow.mode = mode;
	shadow.izb = izbOn;
	RgGraphAssemblyContext context{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(),
		.capability = allCapabilities(),
		.runtime = productionRuntime(),
		.shadow = shadow,
		.diagnosticsPicking = false};
	const RgGraphState state
		= builtinIntent(context.runtime, context.shadow, context.diagnosticsPicking, false, false,
			false, false, selection->key());
	auto assembled = assembleGraph(context, state, /*includeMeshletCull=*/false, {});
	if (!assembled.has_value())
		FAIL("assembleGraph 拒绝：" << assembled.error().message);
	return std::move(*assembled);
}

/** 按 (kind, state) 找 pass 下标（找不到 = nullopt）。 */
std::optional<size_t> passIndex(const std::vector<RgPassPlan>& passes, RgPassKind kind,
	std::string_view state) {
	for (size_t i = 0; i < passes.size(); ++i)
		if (passes[i].kind == kind && passes[i].state == state)
			return i;
	return std::nullopt;
}

/** 按名找附件 slot（找不到 = nullopt）。 */
std::optional<RgAttachmentSlot> attachmentSlot(const CompiledRenderGraph& graph,
	std::string_view name) {
	for (size_t i = 0; i < graph.attachments.size(); ++i)
		if (graph.attachments[i].name == name)
			return static_cast<RgAttachmentSlot>(i);
	return std::nullopt;
}

bool hasAttachmentRef(const RgPassDesc& pass, std::string_view name, RgUsage usage) {
	return std::ranges::any_of(pass.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == name && in.usage == usage;
	});
}

bool hasOutputRef(const RgPassDesc& pass, std::string_view name, RgUsage usage) {
	return std::ranges::any_of(pass.outputs, [&](const RgPassAttachment& out) {
		return out.attachment == name && out.usage == usage;
	});
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：izb 档的图形态（附件 / 两条 pass / 边 / 位置 / plan-only）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("shadow.izb 落图：create 与 mask 都在 light 之前、create 在 mask 之前；边与附件正确") {
	const RgGraphAssemblyResult a = assembleWithIzb(true);
	const auto createIdx = passIndex(a.graph.passes, RgPassKind::compute, kIzbCreateState);
	REQUIRE_MESSAGE(createIdx.has_value(), "shadow.izb 生效却没有 izb_create compute pass");
	const auto maskIdx = passIndex(a.graph.passes, RgPassKind::graphics, kIzbMaskState);
	REQUIRE_MESSAGE(maskIdx.has_value(), "shadow.izb 生效却没有 izb_mask graphics pass");
	const auto lightIdx = passIndex(a.graph.passes, RgPassKind::drawLight, kDeferredLightState);
	REQUIRE(lightIdx.has_value());
	const auto depthIdx = std::ranges::find_if(a.graph.attachments, [](const auto& att) {
		return att.kind == RgAttachmentKind::depth;
	});
	REQUIRE(depthIdx != a.graph.attachments.end());

	// 位置：create 读 depth（在 depth 写者之后）→ mask 读 create 的产物 → light 读 mask。
	CHECK(*createIdx < *maskIdx);
	CHECK(*maskIdx < *lightIdx);

	// create：bodyOwned、无 sizeFrom；输入 depth sampleRead；输出 head/nodes storageWrite。
	const RgPassPlan& create = a.graph.passes[*createIdx];
	CHECK(create.computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(create.computeSizeSource == kRgNoAttachment);
	const RgPassDesc& createDesc = a.desc.passes[*createIdx];
	CHECK(hasAttachmentRef(createDesc, kDepthName, RgUsage::sampleRead));
	CHECK(hasOutputRef(createDesc, kIzbHeadAttachment, RgUsage::storageWrite));
	CHECK(hasOutputRef(createDesc, kIzbNodesAttachment, RgUsage::storageWrite));

	// mask：graphics 档，零颜色/深度条目（节点体自己开合 render pass）。
	const RgPassPlan& mask = a.graph.passes[*maskIdx];
	CHECK(mask.kind == RgPassKind::graphics);
	CHECK(mask.colors.empty());
	CHECK_FALSE(mask.depth.has_value());
	CHECK_FALSE(mask.blitTarget.has_value());
	const RgPassDesc& maskDesc = a.desc.passes[*maskIdx];
	CHECK(hasAttachmentRef(maskDesc, kIzbHeadAttachment, RgUsage::storageRead));
	CHECK(hasAttachmentRef(maskDesc, kIzbNodesAttachment, RgUsage::storageRead));
	CHECK(hasOutputRef(maskDesc, kIzbMaskAttachment, RgUsage::storageWrite));

	// light：mask 的消费者（light.frag 无条件绑定并 Load）。
	CHECK(hasAttachmentRef(a.desc.passes[*lightIdx], kIzbMaskAttachment, RgUsage::storageRead));

	// 附件：三枚 buffer 档（图不分配、不进布局链）。
	for (const std::string_view name : {kIzbHeadAttachment, kIzbNodesAttachment,
		     kIzbMaskAttachment}) {
		INFO("attachment = " << name);
		const auto slot = attachmentSlot(a.graph, name);
		REQUIRE(slot.has_value());
		CHECK(a.graph.attachments[*slot].kind == RgAttachmentKind::buffer);
		// plan-only：buffer 结构性不进任何 pass 的 barrier 计划。
		for (const auto& pass : a.graph.passes)
			for (const auto& barrier : pass.barriers)
				CHECK(barrier.attachment != *slot);
	}
}

TEST_CASE("shadow.izb 的 plan 幂等：同一份 desc 再 adopt = 空拒绝、图不重复长") {
	const RgGraphAssemblyResult a = assembleWithIzb(true);
	RgGraphDesc copy = a.desc;
	ShadowConfig shadow = productionShadow();
	shadow.izb = true;
	const RgGraphState state = builtinIntent(productionRuntime(), shadow, false);
	const auto refusal = adoptFeature(copy, builtinFeatureCatalog(), state, a.resolution,
		"shadow.izb");
	CHECK_FALSE(refusal.refused());
	CHECK(copy.attachments.size() == a.desc.attachments.size());
	CHECK(copy.passes.size() == a.desc.passes.size());
	uint32_t create = 0, mask = 0;
	for (const auto& p : copy.passes) {
		if (p.state == kIzbCreateState)
			++create;
		if (p.state == kIzbMaskState)
			++mask;
	}
	CHECK(create == 1);
	CHECK(mask == 1);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：izb 关档不落
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("izb=false：图里既没有 izb_create / izb_mask pass 也没有三枚附件") {
	const RgGraphAssemblyResult a = assembleWithIzb(false);
	CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::compute, kIzbCreateState).has_value());
	CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::graphics, kIzbMaskState).has_value());
	for (const std::string_view name : {kIzbHeadAttachment, kIzbNodesAttachment,
		     kIzbMaskAttachment})
		CHECK_FALSE(attachmentSlot(a.graph, name).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：catalog 申报 + plan 拒绝面（纯值，不起设备）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("catalog：shadow.izb = graphPass、无图外工作、逐名申报两条 pass 与三枚附件") {
	const auto catalog = builtinFeatureCatalog();
	const RgImplementationDesc* impl = catalog.implementation("shadow.izb");
	REQUIRE(impl != nullptr);
	CHECK(impl->executionMode == RgExecutionMode::graphPass);
	CHECK(impl->offGraphWork.empty());
	for (const std::string_view name : {kIzbCreateState, kIzbMaskState})
		CHECK(std::ranges::find(impl->providesPasses, name) != impl->providesPasses.end());
	for (const std::string_view name : {kIzbHeadAttachment, kIzbNodesAttachment,
		     kIzbMaskAttachment})
		CHECK(std::ranges::find(impl->providesAttachments, name)
			!= impl->providesAttachments.end());
}

TEST_CASE("planShadowIzb 拒绝面：无 light = missingAnchor；无 depth = missingRole") {
	// 无 deferred light pass。
	RgGraphDesc noLight;
	noLight.passes.push_back(RgPassDesc{
		.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque"});
	const auto noLightPlan = planShadowIzb(noLight, RgPlanInput{});
	CHECK(noLightPlan.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(noLightPlan.refusal.feature == "shadow.izb");
	CHECK(noLightPlan.refusal.anchor == kDeferredLightState);

	// 有 light + G-buffer 契约，但没有 depth 附件。
	RgGraphDesc noDepth;
	noDepth.attachments.push_back(
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain});
	for (const auto& gb : kGBufferAttachments)
		noDepth.attachments.push_back(RgAttachmentDesc{
			.name = std::string{gb.name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{gb.format}});
	noDepth.passes.push_back(RgPassDesc{.name = "light", .kind = RgPassKind::drawLight,
		.state = std::string{kDeferredLightState}});
	const auto noDepthPlan = planShadowIzb(noDepth, RgPlanInput{});
	CHECK(noDepthPlan.refusal.code == RgRefusalCode::missingRole);
	CHECK(noDepthPlan.refusal.feature == "shadow.izb");
	CHECK(noDepthPlan.refusal.anchor == kDepthName);
}

}  // namespace Knodax
