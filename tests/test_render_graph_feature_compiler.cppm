module;
/**
 * test_render_graph_feature_compiler —— S1 特性契约（plan/ops）的等价性与拒绝面
 *
 * 被测 = rgl/scene/render_graph_feature_compiler.cppm + :impl：
 *   ① 简单特性的 plan/ops 结果与旧装饰器**逐字段**相同（迁移不改图形态）；
 *   ② adoptFeature / adoptIntentSlot 的生效判定与结构化拒绝；
 *   ③ applyFeaturePlan 的锚点/名字/引用校验（每种 op 都有真实拒绝路径）。
 *
 * 纯 CPU：不建 VkDevice，不启动引擎。
 */
#include <doctest/doctest.h>
export module test_render_graph_feature_compiler;

import rlstd;
import rlvk;  // vk::ImageLayout（S2c：depth → SRO barrier 断言）
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import runtime_config;
import shadow_config;

namespace RGL {
namespace {

/** 与 main:graph 同形的 base（deferred + 无条件 shadow）。 */
RgGraphDesc baseGraph() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	decorateShadowPass(desc, 4096u);
	return desc;
}

/** 测试夹具：目录 + 意图 + 解析报告 + 能力快照。 */
struct Fixture {
	RgFeatureCatalog catalog;
	RgGraphState state;
	RgCapability capability;
	RgResolutionReport report;
};

/** 所有能力都可用。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** S3c：默认 RuntimeConfig 的 restir/nrd 门是开的，造「无 RTGI 图」要显式关成合法组合。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestir = false;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiNrdShape = false;
	runtime.rtgiNrdSplitTail = false;
	runtime.rtgiSkyNee = false;
	return runtime;
}

/** 按配置造夹具。 */
Fixture makeFixture(const RuntimeConfig& runtime, const ShadowConfig& shadow) {
	Fixture fixture;
	fixture.catalog = builtinFeatureCatalog();
	fixture.state = builtinIntent(runtime, shadow);
	fixture.capability = allCapabilities();
	fixture.report = resolve(fixture.state, fixture.catalog, fixture.capability);
	return fixture;
}

/** 附件逐字段相等。 */
void checkSameAttachment(const RgAttachmentDesc& a, const RgAttachmentDesc& b, size_t i) {
	CHECK_MESSAGE(a.name == b.name, "attachment[" << i << "] name");
	CHECK_MESSAGE(a.kind == b.kind, "attachment[" << i << "] kind");
	CHECK_MESSAGE(a.format == b.format, "attachment[" << i << "] format");
	CHECK_MESSAGE(a.extent == b.extent, "attachment[" << i << "] extent");
	CHECK_MESSAGE(a.extentScale == b.extentScale, "attachment[" << i << "] extentScale");
	CHECK_MESSAGE(a.history == b.history, "attachment[" << i << "] history");
	CHECK_MESSAGE(a.storageImage == b.storageImage, "attachment[" << i << "] storageImage");
}

/** pass 内一条附件引用逐字段相等。 */
void checkSamePassAttachment(const RgPassAttachment& a, const RgPassAttachment& b,
	const char* list, size_t i) {
	CHECK_MESSAGE(a.attachment == b.attachment, list << "[" << i << "] attachment");
	CHECK_MESSAGE(a.usage == b.usage, list << "[" << i << "] usage");
	CHECK_MESSAGE(a.loadOp == b.loadOp, list << "[" << i << "] loadOp");
	CHECK_MESSAGE(a.storeOp == b.storeOp, list << "[" << i << "] storeOp");
	CHECK_MESSAGE(a.clear.color == b.clear.color, list << "[" << i << "] clear.color");
	CHECK_MESSAGE(a.clear.depth == b.clear.depth, list << "[" << i << "] clear.depth");
}

/** pass 逐字段相等。 */
void checkSamePass(const RgPassDesc& a, const RgPassDesc& b, size_t i) {
	CHECK_MESSAGE(a.name == b.name, "pass[" << i << "] name");
	CHECK_MESSAGE(a.kind == b.kind, "pass[" << i << "] kind");
	CHECK_MESSAGE(a.state == b.state, "pass[" << i << "] state");
	CHECK_MESSAGE(a.drawSource == b.drawSource, "pass[" << i << "] drawSource");
	CHECK_MESSAGE(a.viewport == b.viewport, "pass[" << i << "] viewport");
	CHECK_MESSAGE(a.compute.workgroup == b.compute.workgroup, "pass[" << i << "] workgroup");
	CHECK_MESSAGE(a.compute.sizeFrom == b.compute.sizeFrom, "pass[" << i << "] sizeFrom");
	REQUIRE_MESSAGE(a.outputs.size() == b.outputs.size(), "pass[" << i << "] outputs size");
	for (size_t j = 0; j < a.outputs.size(); ++j)
		checkSamePassAttachment(a.outputs[j], b.outputs[j], "outputs", j);
	REQUIRE_MESSAGE(a.inputs.size() == b.inputs.size(), "pass[" << i << "] inputs size");
	for (size_t j = 0; j < a.inputs.size(); ++j)
		checkSamePassAttachment(a.inputs[j], b.inputs[j], "inputs", j);
}

/** 图逐字段相等（迁移等价判据）。 */
void checkSameGraph(const RgGraphDesc& expected, const RgGraphDesc& actual) {
	REQUIRE(expected.attachments.size() == actual.attachments.size());
	for (size_t i = 0; i < expected.attachments.size(); ++i)
		checkSameAttachment(expected.attachments[i], actual.attachments[i], i);
	REQUIRE(expected.passes.size() == actual.passes.size());
	for (size_t i = 0; i < expected.passes.size(); ++i)
		checkSamePass(expected.passes[i], actual.passes[i], i);
}

/** 用 plan/ops 落一枚特性到图。 */
RgRefusal applyPlanned(RgGraphDesc& desc, std::string_view feature) {
	const auto planFn = featurePlanFunction(feature);
	REQUIRE(planFn != nullptr);
	const RgPlanInput input{};  // 简单特性不读 activeFeatures（S3a 起 plan 函数统一吃它）
	RgFeaturePlan plan = planFn(desc, input);
	return applyFeaturePlan(desc, plan);
}

/** 某 pass 是否有一条指定附件的输入。 */
bool hasInput(const RgPassDesc& pass, std::string_view attachment) {
	return std::ranges::any_of(pass.inputs,
		[&](const RgPassAttachment& in) { return in.attachment == attachment; });
}

/** 按名字找 pass。 */
const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	const auto it = std::ranges::find_if(desc.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
	return it == desc.passes.end() ? nullptr : &*it;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：plan/ops 与旧装饰器逐字段等价
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("plan/ops 等价：velocity 与 decorateVelocityPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decorateVelocityPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "velocity").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：velocity_skinned 与 decorateVelocitySkinnedPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decorateVelocityPass(legacy));
	REQUIRE(decorateVelocitySkinnedPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "velocity").refused() == false);
	CHECK(applyPlanned(planned, "velocity_skinned").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：contact_shadow 的 ss/rt 两档各自与旧装饰器相同") {
	{
		RgGraphDesc legacy = baseGraph();
		REQUIRE(decorateContactShadowPass(legacy, /*wantsDepthInput=*/true));
		RgGraphDesc planned = baseGraph();
		CHECK(applyPlanned(planned, "contact_shadow.ss").refused() == false);
		checkSameGraph(legacy, planned);
		const auto* pass = findPass(planned, kContactShadowPassName);
		REQUIRE(pass != nullptr);
		CHECK(hasInput(*pass, kDepthName));  // ss 档的档相关输入
	}
	{
		RgGraphDesc legacy = baseGraph();
		REQUIRE(decorateContactShadowPass(legacy, /*wantsDepthInput=*/false));
		RgGraphDesc planned = baseGraph();
		CHECK(applyPlanned(planned, "contact_shadow.rt").refused() == false);
		checkSameGraph(legacy, planned);
		const auto* pass = findPass(planned, kContactShadowPassName);
		REQUIRE(pass != nullptr);
		CHECK_FALSE(hasInput(*pass, kDepthName));  // rt 档不采深度
	}
}

TEST_CASE("plan/ops 等价：point_shadows 与 decoratePointShadowPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decoratePointShadowPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "point_shadows.rt").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：ssr 与 decorateSsrPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decorateSsrPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "ssr").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：taa 与 decorateTaaPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decorateTaaPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "aa.taa").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：ao_apply 与 decorateAoApplyPass 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(decorateAoApplyPass(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "ao_apply").refused() == false);
	checkSameGraph(legacy, planned);
}

TEST_CASE("plan/ops 等价：rtao 与 applyRtaoChannel 逐字段相同") {
	RgGraphDesc legacy = baseGraph();
	REQUIRE(applyRtaoChannel(legacy));

	RgGraphDesc planned = baseGraph();
	CHECK(applyPlanned(planned, "ao.rtao").refused() == false);
	checkSameGraph(legacy, planned);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：adoptFeature / adoptIntentSlot
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("adoptIntentSlot：组切换只换意图，落图走同一入口") {
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	shadow.contactShadow = ContactShadowMode::rayTraced;
	auto fixture = makeFixture(runtime, shadow);

	RgGraphDesc desc = baseGraph();
	CHECK(adoptIntentSlot(desc, fixture.catalog, fixture.state, fixture.report,
		"contact_shadow").refused() == false);
	CHECK(findPass(desc, kContactShadowPassName) != nullptr);

	// 换成 ss 档：同一条入口，落出来的是带 depth 输入的版本。
	shadow.contactShadow = ContactShadowMode::screenSpace;
	fixture = makeFixture(runtime, shadow);
	RgGraphDesc ss = baseGraph();
	CHECK(adoptIntentSlot(ss, fixture.catalog, fixture.state, fixture.report,
		"contact_shadow").refused() == false);
	const auto* pass = findPass(ss, kContactShadowPassName);
	REQUIRE(pass != nullptr);
	CHECK(hasInput(*pass, kDepthName));
}

TEST_CASE("adoptFeature：未生效 / 未迁移 / 缺锚点各有结构化拒绝") {
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	auto fixture = makeFixture(runtime, shadow);

	RgGraphDesc desc = baseGraph();
	// 未开启（默认 ssr=false）→ featureNotActive。
	CHECK(adoptFeature(desc, fixture.catalog, fixture.state, fixture.report, "ssr").code
		== RgRefusalCode::featureNotActive);

	// 已生效但还没迁移到 plan/ops → legacyNotPlanned（gi.baked 仍是旧链）。
	CHECK(adoptFeature(desc, fixture.catalog, fixture.state, fixture.report, "gi.baked").code
		== RgRefusalCode::legacyNotPlanned);

	// 缺 deferred light 的自定义图 → missingAnchor。
	RgGraphDesc noLight;
	noLight.attachments = {RgAttachmentDesc{.name = "swapchain",
		.kind = RgAttachmentKind::swapchain}};
	noLight.passes.push_back(RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh,
		.state = "opaque", .drawSource = "opaque",
		.outputs = {RgPassAttachment{.attachment = "swapchain",
			.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
			.storeOp = RgStoreOp::store}}});
	runtime = baseRuntime();
	shadow = ShadowConfig{};
	shadow.pointShadows = PointShadowMode::rt;
	fixture = makeFixture(runtime, shadow);
	CHECK(adoptIntentSlot(noLight, fixture.catalog, fixture.state, fixture.report,
		"point_shadows").code == RgRefusalCode::missingAnchor);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：applyFeaturePlan 的拒绝面
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("applyFeaturePlan：缺锚点 / 重名 / 缺引用 / 重复读边都拒绝") {
	RgGraphDesc desc = baseGraph();

	RgFeaturePlan missingAnchor;
	missingAnchor.ops.push_back(RgEditOp{.kind = RgEditOpKind::insertPassBefore,
		.pass = RgPassDesc{.name = "x", .kind = RgPassKind::drawLight, .state = "taa"},
		.anchor = "no_such_pass"});
	CHECK(applyFeaturePlan(desc, missingAnchor).code == RgRefusalCode::missingAnchor);

	RgFeaturePlan collision;
	collision.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
		.attachment = RgAttachmentDesc{.name = "depth",
			.kind = RgAttachmentKind::depth}});
	CHECK(applyFeaturePlan(desc, collision).code == RgRefusalCode::nameCollision);

	RgFeaturePlan missingRole;
	missingRole.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = "tonemap",
		.input = RgPassAttachment{.attachment = "no_such_attachment",
			.usage = RgUsage::sampleRead}});
	CHECK(applyFeaturePlan(desc, missingRole).code == RgRefusalCode::missingRole);

	RgFeaturePlan patchMissing;
	patchMissing.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
		.targetPass = "geometry", .targetAttachment = "no_such_output",
		.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::store});
	CHECK(applyFeaturePlan(desc, patchMissing).code == RgRefusalCode::missingRole);

	RgFeaturePlan redirectMissing;
	redirectMissing.ops.push_back(RgEditOp{.kind = RgEditOpKind::redirectInput,
		.targetPass = "tonemap", .fromAttachment = "no_such_input",
		.toAttachment = std::string{kSceneHdrName}, .usage = RgUsage::sampleRead});
	CHECK(applyFeaturePlan(desc, redirectMissing).code == RgRefusalCode::missingRole);

	// 反向半边：合法 appendInput 不改别的字段（证明上面的拒绝不是「逢调必拒」）。
	RgFeaturePlan ok;
	ok.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendInput,
		.targetPass = "tonemap",
		.input = RgPassAttachment{.attachment = "ao", .usage = RgUsage::sampleRead}});
	// tonemap 已经采了 ao，重复读边 = nameCollision；换一条未被引用的附件不可能（契约表都在用），
	// 所以这里用 layer 自带的 light 输入做阳性：给 light 追加一条已声明但未读的附件也不存在。
	// 阳性锚点放在等价用例里（applyPlanned 成功 = 合法 op 能落），本用例只钉拒绝面。
	CHECK(applyFeaturePlan(desc, ok).code == RgRefusalCode::nameCollision);
}

TEST_CASE("editOpName：每种 op 都有非空名字") {
	const std::array<RgEditOpKind, 8> kinds{RgEditOpKind::appendAttachment,
		RgEditOpKind::insertPassBefore, RgEditOpKind::insertPassAfter, RgEditOpKind::appendPass,
		RgEditOpKind::redirectInput, RgEditOpKind::appendInput, RgEditOpKind::patchStoreOp,
		RgEditOpKind::replacePassIdentity};
	for (const auto kind : kinds)
		CHECK_FALSE(editOpName(kind).empty());
}

TEST_CASE("compileFeatures：拓扑序应用 plan/ops，A→B→A 回到同一张图") {
	RuntimeConfig runtimeA = baseRuntime();
	ShadowConfig shadowA;
	const auto fixtureA = makeFixture(runtimeA, shadowA);
	const RgGraphDesc base = baseGraph();
	const auto planA1 = compileFeatures(base, fixtureA.catalog, fixtureA.state,
		fixtureA.capability);
	REQUIRE_FALSE(planA1.refusal.refused());
	CHECK(planA1.applied.empty());
	checkSameGraph(base, planA1.desc);

	RuntimeConfig runtimeB = baseRuntime();
	ShadowConfig shadowB;
	runtimeB.ssrEnabled = true;
	runtimeB.aa = AaMode::taa;
	runtimeB.velocityField = true;
	runtimeB.velocityObjectMotion = true;
	runtimeB.aoMode = AoMode::rtao;
	shadowB.contactShadow = ContactShadowMode::screenSpace;
	shadowB.pointShadows = PointShadowMode::rt;
	const auto fixtureB = makeFixture(runtimeB, shadowB);
	const auto planB = compileFeatures(base, fixtureB.catalog, fixtureB.state,
		fixtureB.capability);
	REQUIRE_FALSE(planB.refusal.refused());
	CHECK(planB.desc.passes.size() > planA1.desc.passes.size());

	const auto indexOf = [](const std::vector<std::string>& applied, std::string_view id) {
		for (size_t i = 0; i < applied.size(); ++i)
			if (applied[i] == id)
				return i;
		return applied.size();
	};
	CHECK(indexOf(planB.applied, "ao.rtao") < indexOf(planB.applied, "ssr"));
	CHECK(indexOf(planB.applied, "ssr") < indexOf(planB.applied, "velocity"));
	CHECK(indexOf(planB.applied, "velocity") < indexOf(planB.applied, "velocity_skinned"));
	CHECK(indexOf(planB.applied, "velocity_skinned") < indexOf(planB.applied, "aa.taa"));

	// withdraw = 同一份 base + 状态 A 重算；不是反向补丁。
	const auto planA2 = compileFeatures(base, fixtureA.catalog, fixtureA.state,
		fixtureA.capability);
	REQUIRE_FALSE(planA2.refusal.refused());
	checkSameGraph(planA1.desc, planA2.desc);
}

TEST_CASE("compileFeatures：与手工迁移序逐字段相同（拓扑序 = 旧装饰器序）") {
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	runtime.ssrEnabled = true;
	runtime.aa = AaMode::taa;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.aoMode = AoMode::rtao;
	shadow.contactShadow = ContactShadowMode::screenSpace;
	shadow.pointShadows = PointShadowMode::rt;
	const auto fixture = makeFixture(runtime, shadow);
	const RgGraphDesc base = baseGraph();
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());

	RgGraphDesc hand = base;
	for (const auto* id : {"ao.rtao", "contact_shadow.ss", "point_shadows.rt", "ssr",
			"velocity", "velocity_skinned", "aa.taa"})
		CHECK(applyPlanned(hand, id).refused() == false);
	checkSameGraph(hand, compiled.desc);
}

TEST_CASE("compileFeatures：after/before 有环 = orderConflict，不动 base") {
	auto fixture = makeFixture(baseRuntime(), ShadowConfig{});
	const auto enable = [&](std::string_view id) {
		const auto it = std::ranges::find_if(fixture.state.orthogonal,
			[&](const RgFeatureState& feature) { return feature.id == id; });
		REQUIRE(it != fixture.state.orthogonal.end());
		it->enabled = true;
	};
	enable("ssr");
	enable("velocity");
	auto findImpl = [&](std::string_view id) -> RgImplementationDesc& {
		const auto it = std::ranges::find_if(fixture.catalog.implementations,
			[&](const RgImplementationDesc& impl) { return impl.id == id; });
		REQUIRE(it != fixture.catalog.implementations.end());
		return *it;
	};
	findImpl("ssr").after = {"velocity"};  // velocity.after = {"ssr"} 已在目录
	const RgGraphDesc base = baseGraph();
	const auto result = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	CHECK(result.refusal.code == RgRefusalCode::orderConflict);
	checkSameGraph(base, result.desc);
	CHECK(result.applied.empty());
}

TEST_CASE("compileFeatures：已迁移特性不可用 = 拒绝，不静默跳过") {
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	shadow.pointShadows = PointShadowMode::rt;
	auto fixture = makeFixture(runtime, shadow);
	fixture.capability.set(RgCapabilityKey::rayTracing, false);
	fixture.capability.set(RgCapabilityKey::accelerationStructure, false);
	const RgGraphDesc base = baseGraph();
	const auto result = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	CHECK(result.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(result.refusal.feature == "point_shadows.rt");
	checkSameGraph(base, result.desc);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：S2c 图外消费者（aa.fsr）从特性层到图编译器的整条声明链
// ═══════════════════════════════════════════════════════════════════════════

/** 编译产物按名字找 pass；找不到即返回 size（判红）。 */
// 内部链接：同名 helper 在 test_render_graph 里也有一份。MSVC ABI 的 mangling 不编码
// 模块归属，模块级 external 符号在 lld-link 下会撞 duplicate symbol。
static size_t compiledPassIndex(const CompiledRenderGraph& graph, std::string_view name) {
	for (size_t i = 0; i < graph.passes.size(); ++i)
		if (graph.passes[i].name == name)
			return i;
	return graph.passes.size();
}

/** tonemap 之前（含它自己）depth 最后一次布局转换的目标；nullopt = 全程没有。 */
std::optional<vk::ImageLayout> depthLayoutBeforeTonemap(const CompiledRenderGraph& graph,
	std::string_view tonemapName) {
	const size_t toneIdx = compiledPassIndex(graph, tonemapName);
	if (toneIdx == graph.passes.size())
		return std::nullopt;
	size_t depthSlot = kRgNoAttachment;
	for (size_t i = 0; i < graph.attachments.size(); ++i)
		if (graph.attachments[i].name == kDepthName)
			depthSlot = static_cast<RgAttachmentSlot>(i);
	if (depthSlot == kRgNoAttachment)
		return std::nullopt;
	std::optional<vk::ImageLayout> layout;
	for (size_t i = 0; i <= toneIdx; ++i)
		for (const auto& barrier : graph.passes[i].barriers)
			if (barrier.attachment == depthSlot)
				layout = barrier.newLayout;
	return layout;
}

TEST_CASE("S2c 特性层：aa=fsr 收集 fsr_upscale，编译后 tonemap 前 depth 为 SRO；aa=off 为空") {
	RuntimeConfig runtime = baseRuntime();
	ShadowConfig shadow;
	runtime.velocityField = true;
	// velocity.object_motion=false = 债-213 复现臂（没有 velocity_skinned 给 tonemap 顺手加边）。
	runtime.velocityObjectMotion = false;
	runtime.aa = AaMode::fsr;
	const auto fsrFixture = makeFixture(runtime, shadow);
	const auto result = compileFeatures(baseGraph(), fsrFixture.catalog, fsrFixture.state,
		fsrFixture.capability);
	REQUIRE_FALSE(result.refusal.refused());
	REQUIRE(result.externalConsumers.size() == 1);
	CHECK(result.externalConsumers[0].name == "fsr_upscale");
	CHECK(result.externalConsumers[0].anchorState == "tonemap");
	CHECK(result.externalConsumers[0].readAnchorColorInput);

	const auto compiled = compileRenderGraph(result.desc, result.externalConsumers);
	if (!compiled.has_value())
		MESSAGE(compiled.error().describe());
	REQUIRE(compiled.has_value());
	CHECK(depthLayoutBeforeTonemap(*compiled, "tonemap") ==
		vk::ImageLayout::eShaderReadOnlyOptimal);

	// aa=off 时没有任何图外声明，图也不因缺声明而拒（缺声明 = 没有这条需求）。
	RuntimeConfig offRuntime = baseRuntime();
	offRuntime.velocityField = true;
	offRuntime.velocityObjectMotion = false;
	const auto offFixture = makeFixture(offRuntime, shadow);
	const auto offResult = compileFeatures(baseGraph(), offFixture.catalog, offFixture.state,
		offFixture.capability);
	REQUIRE_FALSE(offResult.refusal.refused());
	CHECK(offResult.externalConsumers.empty());
	const auto offCompiled = compileRenderGraph(offResult.desc, offResult.externalConsumers);
	REQUIRE(offCompiled.has_value());
	// 反向锚点：出厂 off 档不因 S2c 改动而多出一条 depth SRO（velocity 那条仍照旧）。
	CHECK(depthLayoutBeforeTonemap(*offCompiled, "tonemap").has_value());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：S3c —— 非法选择拒绝 + 目录驱动的次序不变量
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3c compileFeatures：sky_nee 而 realtime 假 = 整份拒绝，base 不动") {
	auto runtime = baseRuntime();
	runtime.rtgiSkyNee = true;  // 唯一非法项：它蕴含 gi.realtime
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto base = baseGraph();
	const auto result = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE(result.refusal.refused());
	CHECK(result.refusal.code == RgRefusalCode::missingFeature);
	CHECK(result.refusal.feature == "rtgi.sky_nee");
	CHECK(result.refusal.anchor == "gi.realtime");
	CHECK(result.refusal.message.find("gi.realtime") != std::string::npos);
	checkSameGraph(base, result.desc);
	CHECK(result.applied.empty());
}

TEST_CASE("S3c checkAdoptionOrder：taa 已落图时再 adoptFeature(ssr) = orderConflict") {
	auto runtime = baseRuntime();
	runtime.ssrEnabled = true;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.aa = AaMode::taa;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto base = baseGraph();

	// 正向：base 上先落 ssr（taa 不在图里）必须成功。
	RgGraphDesc early = base;
	CHECK_FALSE(adoptFeature(early, fixture.catalog, fixture.state,
		fixture.report, "ssr").refused());

	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	REQUIRE(findPass(compiled.desc, "taa") != nullptr);  // 前置守卫：错序用例有对象可撞
	RgGraphDesc late = compiled.desc;
	const RgRefusal refusal = adoptFeature(late, fixture.catalog, fixture.state,
		fixture.report, "ssr");
	CHECK(refusal.code == RgRefusalCode::orderConflict);
	CHECK(refusal.feature == "ssr");
	CHECK(refusal.anchor == "aa.taa");
	CHECK(refusal.message.find("taa") != std::string::npos);
	checkSameGraph(compiled.desc, late);  // 拒绝 = 图一个字节不动
}

TEST_CASE("S3c checkAdoptionOrder：DI 已落图时再落 trace = orderConflict（after 反向）") {
	auto runtime = baseRuntime();
	runtime.rtgiRealtime = true;
	runtime.rtgiEnabled = true;
	runtime.rtgiDi = true;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	RgGraphDesc desc = baseGraph();
	REQUIRE_FALSE(adoptFeature(desc, fixture.catalog, fixture.state,
		fixture.report, "rtgi.di").refused());  // 先造出 DI 已落图的形态
	REQUIRE(findPass(desc, "rtgi_di_initial") != nullptr);
	const RgRefusal refusal = adoptFeature(desc, fixture.catalog, fixture.state,
		fixture.report, "gi.realtime");
	CHECK(refusal.code == RgRefusalCode::orderConflict);
	CHECK(refusal.feature == "gi.realtime");
	CHECK(refusal.anchor == "rtgi.di");
	CHECK(refusal.message.find("rtgi_di") != std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：S1b —— picking plan 等价/拒绝 + shadow 恒无 plan
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S1b planDiagnosticsPicking 与 decoratePickingPass 逐字段相同") {
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decoratePickingPass(legacy));
	const auto plan = planDiagnosticsPicking(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 2);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[1].kind == RgEditOpKind::insertPassAfter);
	RgGraphDesc planned = base;
	CHECK_FALSE(applyFeaturePlan(planned, plan).refused());
	checkSameGraph(legacy, planned);
}

TEST_CASE("S1b picking：无 opaque+depth 锚点 / 锚点 depth 附件名缺失各一条拒绝") {
	RgGraphDesc noAnchor;
	noAnchor.passes.push_back(RgPassDesc{.name = "opaque", .kind = RgPassKind::drawMesh,
		.drawSource = "opaque"});  // 有 opaque drawMesh，但没有 depthWrite 输出
	const auto missingAnchor = planDiagnosticsPicking(noAnchor, RgPlanInput{});
	CHECK(missingAnchor.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(missingAnchor.refusal.feature == "diagnostics.picking");
	CHECK(missingAnchor.refusal.anchor == "opaque+depth");

	RgGraphDesc noDepthName = noAnchor;
	noDepthName.passes.front().outputs.push_back(RgPassAttachment{
		.attachment = "", .usage = RgUsage::depthWrite, .loadOp = RgLoadOp::clear,
		.storeOp = RgStoreOp::store});
	const auto missingRole = planDiagnosticsPicking(noDepthName, RgPlanInput{});
	CHECK(missingRole.refusal.code == RgRefusalCode::missingRole);
	CHECK(missingRole.refusal.feature == "diagnostics.picking");
	CHECK(missingRole.refusal.anchor == "depth");
}

TEST_CASE("S1b shadow 四档恒无 plan：查表 null，adopt 返回 legacyNotPlanned") {
	for (const auto* id : {"shadow.none", "shadow.csm", "shadow.pcss", "shadow.evssm"})
		CHECK(featurePlanFunction(id) == nullptr);

	const auto fixture = makeFixture(baseRuntime(), ShadowConfig{});  // 默认 hard = shadow.csm
	RgGraphDesc desc = baseGraph();
	CHECK(adoptFeature(desc, fixture.catalog, fixture.state, fixture.report, "shadow.csm").code
		== RgRefusalCode::legacyNotPlanned);
	checkSameGraph(baseGraph(), desc);
}

}  // namespace RGL