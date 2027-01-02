module;
/**
 * test_render_graph_point_evssm —— 点光 EVSSM 两段入图（下一批渲染图收口第 3 刀）
 *
 * ## 被测契约（五句话）
 *
 *  1. `point_shadows.evssm` / `.hybrid` 在 `point_shadow` 之前落两枚图节点：
 *     `point_evssm_face`（graphics，depthWrite 深度图集）+ `point_evssm_moments`（compute，
 *     bodyOwned，读深度图集、写矩图），并给 `point_shadow` 补一条矩图 sampleRead 输入。
 *  2. 两枚图附件是**图属 RT**：`point_evssm_depth` = depthOffscreen D32（atlas²，默认 sampled
 *     SRO）；`point_evssm_moments` = 多 mip offscreen RGBA16F（每 mip storage General + 全 mip
 *     sampled SRO）。图产 depth→face barrier + beginRendering depth 条目、
 *     depth→moments SRO barrier、moments General→point_shadow SRO barrier。
 *  3. `rt` / `rt_ssp` 两档图里**没有**这两枚节点与附件（旧图形态逐位不变）；`off` 连
 *     `point_shadow` 都没有。
 *  4. plan 幂等；半截图（只有 face 或只有 moments）结构化拒绝；缺 light = `missingAnchor`、
 *     缺 G-buffer = `missingRole`；策略参数（maxLights/faceRes）驱动 atlas/extent/mip 形状。
 *  5. 帧末同步门 = 图事实 ∧ 输入事实（矩链 pass 在终图 ∧ 本帧有灯入选），不判对象在场。
 *
 * ## 期望值出处（不抄实现返回值）
 *
 * pass/附件名来自 `pass_vocabulary` 的单一来源常量；「face 写 depth、矩链读 depth 写 moments、
 * point_shadow 读 moments」是本刀契约本身（point_shadow_evssm 的 binding 15），不是实现恰好这样写。
 *
 * ## 变异红线（哪个变异让我红；答不出 = 摆设）
 *
 *  1. plan 不插 face pass（只插矩链）→ 组 1 的 face 找不到红。
 *  2. 去掉 point_shadow 的矩图输入边 → 组 1 的消费者断言红。
 *  3. 矩链的 depth 输入删掉 → 组 1 的「face 之后」与读前置断言红。
 *  4. 两枚 insert 的顺序反过来 → 组 1 的 face < moments 断言红。
 *  5. evssm plan 漏了 depth/moments 附件（或 kind/描述符链写错）→ 组 1 的附件断言红。
 *  6. rt/rt_ssp 也走扩展（plan 不看档）→ 组 2 红。
 *  7. 门位改成只判图事实（不看灯）或只判灯（不看图事实）→ 组 4 的两条反向用例红。
 *  8. face 的 depthWrite 产出边删掉（图不产 depth beginRendering/barrier）→ 组 1 的图栏红。
 *  9. 策略参数不传给 plan（固定 4/256）→ 策略参数用例红。
 */
#include <doctest/doctest.h>
#include <cstring>  // 假 view 句柄按位造值
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

export module test_render_graph_point_evssm;

import kdxstd;
import file_io;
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
import pass_vocabulary;  // kPointEvssm* / kPointShadowState / kDeferredLightState
import frame_draw_list;  // FrameDrawList（门位测试的输入事实）
import point_evssm_shadow;  // pointEvssmSyncActive / pointShadowHasSelectedLights
import graphics_registry;  // buildGraphicsPassTargets（face depth 目标解析）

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

/** 仓库配置 + 指定 point_shadows 档的终图（policy 可覆盖以验证装配层→plan 透传）。 */
RgGraphAssemblyResult assembleWithPointMode(PointShadowMode mode,
	uint32_t evssmMaxLights = 4, uint32_t evssmFaceRes = 256) {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	auto selection = loadRenderGraphConfig(configPath("render_graph.lua"));
	REQUIRE(selection.has_value());
	ShadowConfig shadow = productionShadow();
	shadow.pointShadows = mode;
	shadow.pointShadowPolicy.evssmMaxLights = evssmMaxLights;
	shadow.pointShadowPolicy.evssmFaceResolution = evssmFaceRes;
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

/** 无设备假 view 句柄（只需非空且按 slot 可区分；同 test_graphics_pass 的 fakeView）。 */
vk::ImageView fakeView(RgAttachmentSlot slot) {
	using Native = vk::ImageView::CType;
	Native raw{};
	const uint64_t id = 0x2000u + static_cast<uint64_t>(slot);
	static_assert(sizeof(id) >= sizeof(raw));
	std::memcpy(&raw, &id, sizeof(raw));
	return vk::ImageView{raw};
}

/** 某 pass 有没有针对某 slot 的目标布局 barrier。 */
bool hasBarrierTo(const RgPassPlan& pass, RgAttachmentSlot slot, vk::ImageLayout layout) {
	return std::ranges::any_of(pass.barriers, [&](const RgBarrierPlan& b) {
		return b.attachment == slot && b.newLayout == layout;
	});
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：evssm 档的图形态（附件 / 两条节点 / 边 / 位置 / plan-only）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("point EVSSM 落图：face → moments → point_shadow → light；边与附件正确") {
	const RgGraphAssemblyResult a = assembleWithPointMode(PointShadowMode::evssm);
	const auto faceIdx = passIndex(a.graph.passes, RgPassKind::graphics, kPointEvssmFaceState);
	REQUIRE_MESSAGE(faceIdx.has_value(), "evssm 档却没有 point_evssm_face graphics pass");
	const auto momentsIdx
		= passIndex(a.graph.passes, RgPassKind::compute, kPointEvssmMomentsState);
	REQUIRE_MESSAGE(momentsIdx.has_value(), "evssm 档却没有 point_evssm_moments compute pass");
	const auto pointIdx = passIndex(a.graph.passes, RgPassKind::drawLight, kPointShadowState);
	REQUIRE(pointIdx.has_value());
	const auto lightIdx = passIndex(a.graph.passes, RgPassKind::drawLight, kDeferredLightState);
	REQUIRE(lightIdx.has_value());

	// 位置：face 写深度图集 → 矩链读它 → point_shadow 读矩图 → light 读 point_shadow。
	CHECK(*faceIdx < *momentsIdx);
	CHECK(*momentsIdx < *pointIdx);
	CHECK(*pointIdx < *lightIdx);

	// face：graphics 档，depth 目标由图声明/解析（无颜色/blit；节点体拿 targets.depth 开整幅
	// 渲染实例，不再自己转布局/开合多实例）。
	const RgPassPlan& face = a.graph.passes[*faceIdx];
	CHECK(face.kind == RgPassKind::graphics);
	CHECK(face.colors.empty());
	REQUIRE(face.depth.has_value());
	const auto depthSlot = attachmentSlot(a.graph, kPointEvssmDepthAttachment);
	REQUIRE(depthSlot.has_value());
	CHECK(face.depth->slot == *depthSlot);
	CHECK(face.depth->layout == vk::ImageLayout::eDepthStencilAttachmentOptimal);
	CHECK(face.depth->loadOp == vk::AttachmentLoadOp::eClear);
	CHECK(face.depth->storeOp == vk::AttachmentStoreOp::eStore);
	CHECK(face.depth->clearValue.depthStencil.depth == doctest::Approx(1.0f));
	CHECK_FALSE(face.blitSource.has_value());
	CHECK_FALSE(face.blitTarget.has_value());
	const RgPassDesc& faceDesc = a.desc.passes[*faceIdx];
	CHECK(hasOutputRef(faceDesc, kPointEvssmDepthAttachment, RgUsage::depthWrite));
	CHECK(faceDesc.inputs.empty());  // 只吃模块状态（选灯/面矩阵在 scene data）
	CHECK_MESSAGE(hasBarrierTo(face, *depthSlot, vk::ImageLayout::eDepthStencilAttachmentOptimal),
		"face pass 前没有 depth 的 DepthAttachmentOptimal barrier");

	// 矩链：bodyOwned、无 sizeFrom；读深度图集、写矩图。
	const RgPassPlan& moments = a.graph.passes[*momentsIdx];
	CHECK(moments.computeDispatch == RgComputeDispatch::bodyOwned);
	CHECK(moments.computeSizeSource == kRgNoAttachment);
	const RgPassDesc& momentsDesc = a.desc.passes[*momentsIdx];
	CHECK(hasAttachmentRef(momentsDesc, kPointEvssmDepthAttachment, RgUsage::sampleRead));
	CHECK(hasOutputRef(momentsDesc, kPointEvssmMomentsAttachment, RgUsage::storageImageWrite));
	const auto momentsSlot = attachmentSlot(a.graph, kPointEvssmMomentsAttachment);
	REQUIRE(momentsSlot.has_value());
	CHECK_MESSAGE(hasBarrierTo(moments, *depthSlot, vk::ImageLayout::eShaderReadOnlyOptimal),
		"moments pass 前没有把 point_evssm_depth 转到 ShaderReadOnly");
	CHECK_MESSAGE(hasBarrierTo(moments, *momentsSlot, vk::ImageLayout::eGeneral),
		"moments pass 前没有把 point_evssm_moments 转到 General");

	// point_shadow：矩图的消费者（point_shadow_evssm 的 binding 15）且图把矩图转 SRO。
	CHECK(hasAttachmentRef(a.desc.passes[*pointIdx], kPointEvssmMomentsAttachment,
		RgUsage::sampleRead));
	CHECK_MESSAGE(hasBarrierTo(a.graph.passes[*pointIdx], *momentsSlot,
					  vk::ImageLayout::eShaderReadOnlyOptimal),
		"point_shadow pass 前没有把 point_evssm_moments 转到 ShaderReadOnly");

	// 附件：图属 depthOffscreen + 多 mip offscreen（默认策略 4 灯 / 256 面 → 5×5 tile 网格、
	// atlas 1280²、8 级 mip）。
	const RgCompiledAttachment& depth = a.graph.attachments[*depthSlot];
	CHECK(depth.kind == RgAttachmentKind::depthOffscreen);
	CHECK(depth.format == "d32_sfloat");
	CHECK(depth.aspect == vk::ImageAspectFlagBits::eDepth);
	CHECK(depth.extent[0] == 1280u);
	CHECK(depth.extent[1] == 1280u);
	CHECK(depth.mipLevels == 1u);
	CHECK(depth.usage == vk::ImageUsageFlags{});
	CHECK(depth.descriptors.empty());  // 默认档 = 一枚全 mip sampled SRO（rtSpecFor）
	CHECK_FALSE(depth.resident);
	const RgCompiledAttachment& momentsAtt = a.graph.attachments[*momentsSlot];
	CHECK(momentsAtt.kind == RgAttachmentKind::offscreen);
	CHECK(momentsAtt.format == "rgba16_sfloat");
	CHECK(momentsAtt.aspect == vk::ImageAspectFlagBits::eColor);
	CHECK(momentsAtt.extent[0] == 1280u);
	CHECK(momentsAtt.extent[1] == 1280u);
	CHECK(momentsAtt.mipLevels == 8u);
	CHECK(momentsAtt.usage
		== (vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled));
	CHECK_FALSE(momentsAtt.resident);
	REQUIRE(momentsAtt.descriptors.size() == 9u);
	for (uint32_t mip = 0; mip < 8u; ++mip) {
		INFO("point moments storage mip=" << mip);
		CHECK(momentsAtt.descriptors[mip].mipLevel == mip);
		CHECK(momentsAtt.descriptors[mip].mipCount == 1u);
		CHECK(momentsAtt.descriptors[mip].type == vk::DescriptorType::eStorageImage);
		CHECK(momentsAtt.descriptors[mip].layout == vk::ImageLayout::eGeneral);
	}
	CHECK(momentsAtt.descriptors[8].mipLevel == 0u);
	CHECK(momentsAtt.descriptors[8].mipCount == 8u);
	CHECK(momentsAtt.descriptors[8].type == vk::DescriptorType::eSampledImage);
	CHECK(momentsAtt.descriptors[8].layout == vk::ImageLayout::eShaderReadOnlyOptimal);

	// 执行器同一条纯映射：face 的 depth 条目能解析成 GraphicsPassTargets::depth（非空 view/
	// 正确 layout/load-store/clear），不再 throw。
	const vk::Rect2D faceRect{{0, 0}, {1280u, 1280u}};
	const GraphicsPassTargets targets = buildGraphicsPassTargets(face, faceRect,
		[](RgAttachmentSlot slot) { return fakeView(slot); });
	REQUIRE(targets.depth.has_value());
	CHECK(targets.depth->view == fakeView(*depthSlot));
	CHECK(targets.depth->layout == vk::ImageLayout::eDepthStencilAttachmentOptimal);
	CHECK(targets.depth->loadOp == vk::AttachmentLoadOp::eClear);
	CHECK(targets.depth->storeOp == vk::AttachmentStoreOp::eStore);
	CHECK(targets.depth->clear.depth == doctest::Approx(1.0f));
}

TEST_CASE("hybrid 档与 evssm 档图形态相同（同一份 plan 扩展）") {
	const RgGraphAssemblyResult evssm = assembleWithPointMode(PointShadowMode::evssm);
	const RgGraphAssemblyResult hybrid = assembleWithPointMode(PointShadowMode::hybrid);
	REQUIRE(evssm.graph.passes.size() == hybrid.graph.passes.size());
	for (size_t i = 0; i < evssm.graph.passes.size(); ++i) {
		CHECK(evssm.graph.passes[i].name == hybrid.graph.passes[i].name);
		CHECK(evssm.graph.passes[i].kind == hybrid.graph.passes[i].kind);
	}
	CHECK(evssm.graph.attachments.size() == hybrid.graph.attachments.size());
}

TEST_CASE("point EVSSM 策略参数透传：maxLights/faceResolution 驱动 atlas/extent/mip") {
	const RgGraphAssemblyResult a = assembleWithPointMode(PointShadowMode::evssm,
		/*evssmMaxLights=*/2, /*evssmFaceRes=*/128);
	const auto depthSlot = attachmentSlot(a.graph, kPointEvssmDepthAttachment);
	const auto momentsSlot = attachmentSlot(a.graph, kPointEvssmMomentsAttachment);
	REQUIRE(depthSlot.has_value());
	REQUIRE(momentsSlot.has_value());
	// layout(2,128): 6×2=12 faces → cols=4；atlas=4×128=512；mipLevels=floor(log2 128)+1=8。
	const RgCompiledAttachment& depth = a.graph.attachments[*depthSlot];
	const RgCompiledAttachment& moments = a.graph.attachments[*momentsSlot];
	CHECK(depth.extent[0] == 512u);
	CHECK(depth.extent[1] == 512u);
	CHECK(moments.extent[0] == 512u);
	CHECK(moments.extent[1] == 512u);
	CHECK(moments.mipLevels == 8u);
	REQUIRE(moments.descriptors.size() == 9u);
	// 对比默认策略 4 灯/256 面是 1280²（证明不是固定值）。
	const RgGraphAssemblyResult def = assembleWithPointMode(PointShadowMode::evssm);
	const auto defSlot = attachmentSlot(def.graph, kPointEvssmMomentsAttachment);
	REQUIRE(defSlot.has_value());
	CHECK(def.graph.attachments[*defSlot].extent[0] == 1280u);
	// 低面边驱动 mip 数：faceRes 64 → mipLevels = floor(log2 64)+1 = 7。
	const RgGraphAssemblyResult low = assembleWithPointMode(PointShadowMode::evssm,
		/*evssmMaxLights=*/1, /*evssmFaceRes=*/64);
	const auto lowSlot = attachmentSlot(low.graph, kPointEvssmMomentsAttachment);
	REQUIRE(lowSlot.has_value());
	CHECK(low.graph.attachments[*lowSlot].extent[0] == 192u);  // cols=3 × 64
	CHECK(low.graph.attachments[*lowSlot].mipLevels == 7u);
	REQUIRE(low.graph.attachments[*lowSlot].descriptors.size() == 8u);
}

TEST_CASE("point EVSSM 的 plan 幂等：同一份 desc 再 adopt = 空拒绝、图不重复长") {
	const RgGraphAssemblyResult a = assembleWithPointMode(PointShadowMode::evssm);
	RgGraphDesc copy = a.desc;
	ShadowConfig shadow = productionShadow();
	shadow.pointShadows = PointShadowMode::evssm;
	const RgGraphState state = builtinIntent(productionRuntime(), shadow, false);
	const auto refusal = adoptFeature(copy, builtinFeatureCatalog(), state, a.resolution,
		"point_shadows.evssm");
	CHECK_FALSE(refusal.refused());
	CHECK(copy.attachments.size() == a.desc.attachments.size());
	CHECK(copy.passes.size() == a.desc.passes.size());
	uint32_t face = 0, moments = 0;
	for (const auto& p : copy.passes) {
		if (p.state == kPointEvssmFaceState)
			++face;
		if (p.state == kPointEvssmMomentsState)
			++moments;
	}
	CHECK(face == 1);
	CHECK(moments == 1);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：rt / rt_ssp 不落；off 连 point_shadow 都没有
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("rt / rt_ssp：旧的 point_shadow 图形态逐位不变，没有 point EVSSM 节点或附件") {
	for (const PointShadowMode mode : {PointShadowMode::rt, PointShadowMode::rtSsp}) {
		INFO("mode=" << pointShadowModeName(mode));
		const RgGraphAssemblyResult a = assembleWithPointMode(mode);
		CHECK(passIndex(a.graph.passes, RgPassKind::drawLight, kPointShadowState).has_value());
		CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::graphics, kPointEvssmFaceState)
			        .has_value());
		CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::compute, kPointEvssmMomentsState)
			        .has_value());
		CHECK_FALSE(attachmentSlot(a.graph, kPointEvssmDepthAttachment).has_value());
		CHECK_FALSE(attachmentSlot(a.graph, kPointEvssmMomentsAttachment).has_value());
	}
}

TEST_CASE("off：图里没有 point_shadow，也没有 point EVSSM 节点") {
	const RgGraphAssemblyResult a = assembleWithPointMode(PointShadowMode::off);
	CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::drawLight, kPointShadowState).has_value());
	CHECK_FALSE(passIndex(a.graph.passes, RgPassKind::graphics, kPointEvssmFaceState).has_value());
	CHECK_FALSE(
		passIndex(a.graph.passes, RgPassKind::compute, kPointEvssmMomentsState).has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：catalog 申报 + plan 拒绝面（纯值，不起设备）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("catalog：point_shadows.evssm/.hybrid 申报 face/moments pass 与两枚附件") {
	const auto catalog = builtinFeatureCatalog();
	for (const char* id : {"point_shadows.evssm", "point_shadows.hybrid"}) {
		INFO("id=" << id);
		const RgImplementationDesc* impl = catalog.implementation(id);
		REQUIRE(impl != nullptr);
		CHECK(impl->executionMode == RgExecutionMode::graphPass);
		for (const std::string_view name : {kPointEvssmFaceState, kPointEvssmMomentsState})
			CHECK(std::ranges::find(impl->providesPasses, name) != impl->providesPasses.end());
		for (const std::string_view name : {kPointEvssmDepthAttachment,
			     kPointEvssmMomentsAttachment})
			CHECK(std::ranges::find(impl->providesAttachments, name)
				!= impl->providesAttachments.end());
	}
}

TEST_CASE("点光 EVSSM plan 拒绝面：缺 light = missingAnchor；缺 G-buffer = missingRole") {
	const auto plan = [](const RgGraphDesc& desc, std::string_view id) {
		const auto fn = featurePlanFunction(id);
		REQUIRE(fn != nullptr);
		return fn(desc, RgPlanInput{});
	};
	// 无 deferred light pass。
	RgGraphDesc noLight;
	noLight.passes.push_back(RgPassDesc{
		.name = "opaque", .kind = RgPassKind::drawMesh, .state = "opaque",
		.drawSource = "opaque"});
	for (const char* id : {"point_shadows.evssm", "point_shadows.hybrid"}) {
		const auto refusal = plan(noLight, id);
		CHECK(refusal.refusal.code == RgRefusalCode::missingAnchor);
		CHECK_MESSAGE(refusal.refusal.feature == id, id);
		CHECK(refusal.refusal.anchor == kDeferredLightState);
	}
	// 有 light，但没有 G-buffer 契约。
	RgGraphDesc noGbuffer;
	noGbuffer.attachments.push_back(
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain});
	noGbuffer.passes.push_back(RgPassDesc{.name = "light", .kind = RgPassKind::drawLight,
		.state = std::string{kDeferredLightState}});
	const auto noG = plan(noGbuffer, "point_shadows.evssm");
	CHECK(noG.refusal.code == RgRefusalCode::missingRole);
	CHECK(noG.refusal.anchor == "gbuffer");
}

TEST_CASE("半截图拒绝：只有 face 没有 moments = invalidEdit（不猜缺的那一半）") {
	const RgGraphAssemblyResult a = assembleWithPointMode(PointShadowMode::evssm);
	RgGraphDesc broken = a.desc;
	const auto it = std::ranges::find_if(broken.passes,
		[](const RgPassDesc& p) { return p.state == kPointEvssmMomentsState; });
	REQUIRE(it != broken.passes.end());
	broken.passes.erase(it);
	ShadowConfig shadow = productionShadow();
	shadow.pointShadows = PointShadowMode::evssm;
	const RgGraphState state = builtinIntent(productionRuntime(), shadow, false);
	const auto refusal = adoptFeature(broken, builtinFeatureCatalog(), state, a.resolution,
		"point_shadows.evssm");
	CHECK(refusal.code == RgRefusalCode::invalidEdit);
	CHECK(refusal.feature == "point_shadows.evssm");
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：帧末同步门 = 图事实 ∧ 输入事实（纯函数）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("pointEvssm 门位：矩链 pass 在终图 ∧ 本帧有灯入选，两个半边缺一即假") {
	std::vector<RgPassPlan> withPass{RgPassPlan{.name = std::string{kPointEvssmMomentsState},
		.kind = RgPassKind::compute, .state = std::string{kPointEvssmMomentsState}}};
	const std::vector<RgPassPlan> withoutPass{RgPassPlan{.name = "light",
		.kind = RgPassKind::drawLight, .state = std::string{kDeferredLightState}}};
	constexpr uint32_t kBudget = 4;
	FrameDrawList noLights{};
	FrameDrawList oneLight{};
	oneLight.sceneData.pointShadowFaces.lightParams[1].w = 1.0f;  // selected 标志
	// 选灯判据本身：预算内的槽才扫（第 1 槽在 4 之内）。
	CHECK_FALSE(pointShadowHasSelectedLights(noLights, kBudget));
	CHECK(pointShadowHasSelectedLights(oneLight, kBudget));
	// 门位四格：只有两半边都成立才为真。
	CHECK_FALSE(pointEvssmSyncActive(withoutPass, noLights, kBudget));
	CHECK_FALSE(pointEvssmSyncActive(withoutPass, oneLight, kBudget));
	CHECK_FALSE(pointEvssmSyncActive(withPass, noLights, kBudget));
	CHECK(pointEvssmSyncActive(withPass, oneLight, kBudget));
	// 灯预算之外的入选不算（扫描范围 = 图集预算）。
	CHECK_FALSE(pointShadowHasSelectedLights(oneLight, 1));
}


// ═══════════════════════════════════════════════════════════════════════════
// 组 5：D2a 源树契约（模块侧不再自管布局/规格/跑通期一次性转移）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("D2a 源树契约：PointEvssmShadow 无本地规格/一次性布局转移/depthLayout/模块全局 barrier") {
	const auto read = [](std::string_view rel) {
		auto text = Knodax::file_io::readText(std::string{KDX_MODULE_SRC_DIR} + "/" + std::string{rel});
		REQUIRE_MESSAGE(text.has_value(), "读不到 " << rel);
		return *text;
	};
	const std::string implSrc = read("frame/renderer/point_evssm_shadow_impl.cppm");
	CHECK(implSrc.find("runOnce") == std::string::npos);
	CHECK(implSrc.find("depthLayout") == std::string::npos);
	CHECK(implSrc.find("depthSpec()") == std::string::npos);
	CHECK(implSrc.find("momentsSpec(mipLevels") == std::string::npos);
	CHECK(implSrc.find("eUndefined") == std::string::npos);
	CHECK(implSrc.find("pointEvssmDepthAttachmentDesc") != std::string::npos);
	CHECK(implSrc.find("pointEvssmMomentsAttachmentDesc") != std::string::npos);
	CHECK(implSrc.find("rtSpecFor") != std::string::npos);
	const std::string bodySrc = read("frame/passes/point_evssm_bodies.cppm");
	CHECK(bodySrc.find("targets.depth") != std::string::npos);
	CHECK(bodySrc.find("eDepthStencilAttachmentOptimal") != std::string::npos);
	CHECK(bodySrc.find("recordFaceDepth") == std::string::npos);
}

}  // namespace Knodax
