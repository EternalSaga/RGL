module;
/**
 * test_render_graph_shadow_evssm —— `shadow.evssm` 落图（下一批渲染图收口第 1 刀）
 *
 * ## 被测契约（四句话）
 *
 *  1. `shadow.evssm` 现在是**有 plan 的实现**：plan 追加 `evssm_moments` 附件
 *     （`RgAttachmentKind::externalImage`）+ 在 deferred light pass 之前插一条 bodyOwned
 *     compute pass + 给 light 补一条 `evssm_moments` sampleRead 输入。
 *  2. 位置由**图的依赖**表达：矩 pass 在 shadow 生产者之后（它读 `shadow_map`）、light 之前
 *     （light 读矩图）。图对矩图零 barrier 产物，但必须在矩 pass 之前已为 `shadow_map` 建立
 *     布局转换链（阳性锚点：证明图真的看见了这条依赖）。
 *  3. csm / pcss / none 三档**不落**矩 pass 与附件（同一份 plan 只对 evssm 生效）。
 *  4. plan 幂等；缺 light = `missingAnchor`、缺 shadow_map = `missingRole`（结构化拒绝）。
 *
 * ## 期望值出处（不抄实现返回值）
 *
 * pass/附件名来自 `pass_vocabulary` 的单一来源常量；「矩 pass 读 shadow_map、light 读矩图」是
 * 本刀契约本身（EVSSM 的矩从阴影深度派生、light 的 binding 15 采矩图），不是实现恰好这样写。
 * 拒绝码/锚点按 `RgRefusal` 的接口语义断言。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  1. plan 不插 pass（只 append 附件）→ 组 1 的 pass 找不到红。
 *  2. 去掉 light 的矩图输入边 → 组 1 的消费者断言红。
 *  3. 矩 pass 的 shadow_map 输入删掉 → 组 1 的「shadow 之后」与 shadow_map barrier 断言红。
 *  4. plan 锚错 pass（插在 light 之后）→ 组 1 的位置断言红。
 *  5. catalog 给 csm/pcss 也挂计划（或 plan 不看生效档）→ 组 2 红。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import rlstd 带进来
#include <string>
#include <string_view>
#include <vector>

export module test_render_graph_shadow_evssm;

import rlstd;
import rlvk;
import vkerror;
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import render_graph_config;
import runtime_config;
import shadow_config;
import pass_vocabulary;  // kEvssmMomentsState / kEvssmMomentsAttachment / kDeferredLightState

namespace RGL {
namespace {

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

std::string configPath(std::string_view file) {
#ifdef RGL_TEST_CONFIG_DIR
	return std::string{RGL_TEST_CONFIG_DIR} + "/" + std::string{file};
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
 * 仓库配置 + 指定 shadow.mode 的终图（`includeMeshletCull = true`）。
 * 两个 meshlet buffer 用桩字节注册（同 test_render_graph_lifetime 的理由：buffer 不参与
 * 本用例的任何判据，但图编译要求名字已注册）。
 */
RgGraphAssemblyResult assembleWithShadowMode(ShadowMode mode) {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerBufferAttachment(kMeshletCullItemsAttachment, [] { return vk::DeviceSize{4096}; });
	registerBufferAttachment(kMeshletVisibleFlagsAttachment, [] { return vk::DeviceSize{256}; });
	auto graphConfig = loadRenderGraphConfig(configPath("render_graph.lua"));
	REQUIRE(graphConfig.has_value());
	ShadowConfig shadow = productionShadow();
	shadow.mode = mode;
	RgGraphAssemblyContext context{.baseDesc = std::move(*graphConfig),
		.catalog = builtinFeatureCatalog(),
		.capability = allCapabilities(),
		.runtime = productionRuntime(),
		.shadow = shadow,
		.diagnosticsPicking = false};
	const RgGraphState state
		= builtinIntent(context.runtime, context.shadow, context.diagnosticsPicking);
	auto assembled = assembleGraph(context, state, /*includeMeshletCull=*/true, {});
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

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：evssm 档的图形态（附件 / pass / 边 / 位置 / plan-only）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("shadow.evssm 落图：矩 pass 在 shadow 之后、light 之前；附件/输入输出正确") {
	const RgGraphAssemblyResult a = assembleWithShadowMode(ShadowMode::evssm);
	const auto momentsIdx = passIndex(a.graph.passes, RgPassKind::compute, kEvssmMomentsState);
	REQUIRE_MESSAGE(momentsIdx.has_value(), "shadow.evssm 生效却没有 evssm_moments compute pass");
	const auto lightIdx = passIndex(a.graph.passes, RgPassKind::drawLight, kDeferredLightState);
	REQUIRE(lightIdx.has_value());
	const auto shadowIdx = passIndex(a.graph.passes, RgPassKind::drawMesh, "shadow");
	REQUIRE(shadowIdx.has_value());

	// 位置：shadow 生产者 → 矩派生 → light 消费者（图序即执行序）。
	CHECK(*shadowIdx < *momentsIdx);
	CHECK(*momentsIdx < *lightIdx);

	// compute 声明块：bodyOwned（组数与 dispatch 由节点体决定）。
	const RgPassPlan& moments = a.graph.passes[*momentsIdx];
	CHECK(moments.computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(moments.computeSizeSource == kRgNoAttachment);

	// 附件：模块自有持久图（externalImage）。图不持有尺寸/格式。
	const auto extSlot = attachmentSlot(a.graph, kEvssmMomentsAttachment);
	REQUIRE_MESSAGE(extSlot.has_value(), "evssm_moments 附件不在终图里");
	const RgCompiledAttachment& ext = a.graph.attachments[*extSlot];
	CHECK(ext.kind == RgAttachmentKind::externalImage);
	CHECK(ext.format == "inherit");
	CHECK(ext.aspect == vk::ImageAspectFlags{});
	CHECK_FALSE(ext.resident);  // 本 pass 写它、light 读它：读前置要证明写在前

	// 边：矩 pass 读 shadow_map（保证排在 shadow 之后），写矩图；light 读矩图。
	const RgPassDesc& momentsDesc = a.desc.passes[*momentsIdx];
	CHECK(momentsDesc.inputs.size() == 1);
	CHECK(momentsDesc.inputs[0].attachment == kShadowMapName);
	CHECK(momentsDesc.inputs[0].usage == RgUsage::sampleRead);
	CHECK(momentsDesc.outputs.size() == 1);
	CHECK(momentsDesc.outputs[0].attachment == kEvssmMomentsAttachment);
	CHECK(momentsDesc.outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(hasAttachmentRef(a.desc.passes[*lightIdx], kEvssmMomentsAttachment, RgUsage::sampleRead));

	// plan-only：矩图零 barrier、零渲染条目；阳性锚点 = 图在矩 pass 之前（含）已经为
	// shadow_map 发过布局转换（几何 pass 的 sampleRead 消费阴影图，转换链由此建立）。
	// 矩 pass 自己不必再发一条：同布局读→读跳过，这正是 planBarrier 的幂等口径。
	const auto shadowSlot = attachmentSlot(a.graph, kShadowMapName);
	REQUIRE(shadowSlot.has_value());
	bool shadowMapBarrierBeforeMoments = false;
	for (size_t pi = 0; pi <= *momentsIdx; ++pi)
		for (const auto& barrier : a.graph.passes[pi].barriers)
			if (barrier.attachment == *shadowSlot)
				shadowMapBarrierBeforeMoments = true;
	CHECK_MESSAGE(shadowMapBarrierBeforeMoments,
		"矩 pass 之前没有任何 shadow_map 的布局转换——图的依赖半边失效");
	for (const auto& barrier : moments.barriers)
		CHECK_MESSAGE(barrier.attachment != *extSlot,
			"externalImage 出现在 barrier 计划里（布局归 EvssmShadow）");
	CHECK(moments.colors.empty());
	CHECK_FALSE(moments.depth.has_value());
	CHECK_FALSE(moments.blitTarget.has_value());
}

TEST_CASE("shadow.evssm 的 plan 幂等：同一份 desc 再 adopt = 空拒绝、图不重复长") {
	const RgGraphAssemblyResult a = assembleWithShadowMode(ShadowMode::evssm);
	RgGraphDesc copy = a.desc;
	ShadowConfig shadow = productionShadow();
	shadow.mode = ShadowMode::evssm;
	const RgGraphState state = builtinIntent(productionRuntime(), shadow, false);
	const auto refusal = adoptFeature(copy, builtinFeatureCatalog(), state, a.resolution,
		"shadow.evssm");
	CHECK_FALSE(refusal.refused());
	CHECK(copy.attachments.size() == a.desc.attachments.size());
	CHECK(copy.passes.size() == a.desc.passes.size());
	uint32_t moments = 0;
	for (const auto& p : copy.passes)
		if (p.state == kEvssmMomentsState)
			++moments;
	CHECK(moments == 1);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：非 evssm 三档不落（csm / pcss / none）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("csm / pcss / none 三档：图里既没有 evssm_moments pass 也没有附件") {
	for (const ShadowMode mode : {ShadowMode::none, ShadowMode::csm, ShadowMode::pcss}) {
		INFO("mode=" << static_cast<int>(mode));
		const RgGraphAssemblyResult a = assembleWithShadowMode(mode);
		CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::compute, kEvssmMomentsState)
			                .has_value());
		CHECK_FALSE(attachmentSlot(a.graph, kEvssmMomentsAttachment).has_value());
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：catalog 申报 + plan 拒绝面（纯值，不起设备）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("catalog：shadow.evssm = graphPass、无图外工作、逐名申报矩 pass 与附件") {
	const auto catalog = builtinFeatureCatalog();
	const RgImplementationDesc* impl = catalog.implementation("shadow.evssm");
	REQUIRE(impl != nullptr);
	CHECK(impl->executionMode == RgExecutionMode::graphPass);
	CHECK(impl->offGraphWork.empty());
	CHECK(std::ranges::find(impl->providesPasses, kEvssmMomentsState)
		!= impl->providesPasses.end());
	CHECK(std::ranges::find(impl->providesAttachments, kEvssmMomentsAttachment)
		!= impl->providesAttachments.end());
}

TEST_CASE("planShadowEvssm 拒绝面：无 light = missingAnchor；无 shadow_map = missingRole") {
	// 无 deferred light pass。
	RgGraphDesc noLight;
	noLight.passes.push_back(RgPassDesc{
		.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque"});
	const auto noLightPlan = planShadowEvssm(noLight, RgPlanInput{});
	CHECK(noLightPlan.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(noLightPlan.refusal.feature == "shadow.evssm");
	CHECK(noLightPlan.refusal.anchor == kDeferredLightState);

	// 有 light + G-buffer 契约，但没有 shadow_map。
	RgGraphDesc noShadowMap;
	noShadowMap.attachments.push_back(
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain});
	for (const auto& gb : kGBufferAttachments)
		noShadowMap.attachments.push_back(RgAttachmentDesc{
			.name = std::string{gb.name}, .kind = RgAttachmentKind::offscreen,
			.format = std::string{gb.format}});
	noShadowMap.passes.push_back(RgPassDesc{.name = "light", .kind = RgPassKind::drawLight,
		.state = std::string{kDeferredLightState}});
	const auto noShadowPlan = planShadowEvssm(noShadowMap, RgPlanInput{});
	CHECK(noShadowPlan.refusal.code == RgRefusalCode::missingRole);
	CHECK(noShadowPlan.refusal.feature == "shadow.evssm");
	CHECK(noShadowPlan.refusal.anchor == kShadowMapName);
}

}  // namespace RGL
