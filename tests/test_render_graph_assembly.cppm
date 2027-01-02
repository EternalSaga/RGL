module;
/**
 * test_render_graph_assembly —— S5a 第一刀：启动期图组装搬家（纯 CPU，无设备）
 *
 * 被测 = kdx/scene/render_graph/render_graph_assembly.cppm + :impl 的 `assembleGraph`。
 * 判据（全部不碰 registry / 设备 / 窗口）：
 *   ① 默认配置：reserved 附件在、light/tonemap/shadow pass 在、provenance 无 unknown、
 *      deferredMode=true、applied 含预期实现；
 *   ② aa=taa / ssr / aa=fsr 三组：槽解析、落图 pass、对应附件；
 *   ③ includeMeshletCull=false/true：早图/终图 cull pass 差异；
 *   ④ 同输入两次组装的名字序列逐项相同（确定性）。
 */
#include <doctest/doctest.h>
export module test_render_graph_assembly;

import kdxstd;
import kdxvk;  // vk::DeviceSize（灯 buffer 字节数注册）
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_feature_compiler;  // RgPlanProvider / planWater（水面 plan 的 C++ oracle）
import runtime_config;
import shadow_config;
import offgraph_contract;     // kWorkTlasRefit / kSceneTlasResourceName
import offgraph_sync;         // syncUsageMasks：图屏障掩码与模块词表同源的独立见证
import pass_vocabulary;       // 两张 buffer 附件的契约名（注册表入口由 render_graph 导出）

namespace Knodax {
namespace {

/** 所有能力都可用（测试不读设备）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/**
 * 测试用 plan provider：把 C++ oracle 挂到 water / aa.fsr（两者生产 owner 都是 Lua
 * provider；本文件测装配/次序，不测脚本装载本身）。
 */
class OraclePlanProvider final : public RgPlanProvider {
public:
	RgFeaturePlanFn resolve(std::string_view featureId) const override {
		if (featureId == "water")
			return planWater;
		if (featureId == "aa.fsr")
			return planUpscaleOwn;
		return {};
	}
};

/**
 * 默认 RuntimeConfig 的 restir/denoise 门是开的，而默认 rtgi.realtime=false —— 那是一组非法
 * 组合（正交项要 gi.realtime）。造合法无实时 GI 图要显式关掉它们（同 feature-compiler 夹具）。
 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

RgGraphAssemblyContext makeContext(const RuntimeConfig& runtime, const ShadowConfig& shadow,
	bool diagnosticsPicking = false,
	std::shared_ptr<const RgPlanProvider> planProvider = {}) {
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = runtime, .shadow = shadow, .diagnosticsPicking = diagnosticsPicking,
		.planProvider = std::move(planProvider)};
}

/** 测试用 base provider 包装：在真实 base plan ops 之后追加一枚附件（模拟坏基图声明）。 */
class ExtraAttachmentBaseProvider final : public RgBasePlanProvider {
  public:
	ExtraAttachmentBaseProvider(std::shared_ptr<const RgBasePlanProvider> inner,
		RgAttachmentDesc extra)
		: innerProvider(std::move(inner)), extraAttachment(std::move(extra)) {}
	RgFeaturePlanFn resolve(std::string_view selection) const override {
		auto fn = innerProvider->resolve(selection);
		return [fn, extra = extraAttachment](const RgGraphDesc& desc, const RgPlanInput& input) {
			RgFeaturePlan plan = fn ? fn(desc, input) : RgFeaturePlan{};
			if (!plan.refusal.refused())
				plan.ops.push_back(RgEditOp{
					.kind = RgEditOpKind::appendAttachment, .attachment = extra});
			return plan;
		};
	}

  private:
	std::shared_ptr<const RgBasePlanProvider> innerProvider;
	RgAttachmentDesc extraAttachment;
};

RgGraphState makeState(const RgGraphAssemblyContext& context) {
	return builtinIntent(context.runtime, context.shadow, context.diagnosticsPicking);
}

bool hasPass(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
}

bool hasAttachment(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
}

/** 某 pass 有没有读某附件的 sampleRead 边（测试侧自建，不吃被测查找函数）。 */
bool hasSampleRead(const RgPassDesc& pass, std::string_view attachment) {
	return std::ranges::any_of(pass.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == attachment && in.usage == RgUsage::sampleRead;
	});
}

bool appliedContains(const std::vector<std::string>& applied, std::string_view id) {
	return std::ranges::any_of(applied, [&](const std::string& s) { return s == id; });
}

std::string implementationFor(const RgResolutionReport& report, std::string_view slot) {
	for (const auto& entry : report.resolutions)
		if (entry.intentSlot == slot)
			return entry.implementation;
	return {};
}

/** pass 名/基础 state/条目变体名的有序快照（确定性判据）。 */
std::vector<std::string> passNames(const RgGraphDesc& desc) {
	std::vector<std::string> out;
	for (const auto& pass : desc.passes)
		out.push_back(pass.name + "|" + pass.state + "|" + pass.entryState);
	return out;
}

std::vector<std::string> attachmentNames(const RgGraphDesc& desc) {
	std::vector<std::string> out;
	for (const auto& attachment : desc.attachments)
		out.push_back(attachment.name);
	return out;
}

/** 某 pass 的下标（不在图里 = npos）。测试侧自建反查，不吃被测的查找函数。 */
size_t indexOf(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::string_view::npos;
}

/** 某 pass 名出现几次（"恰好一份"的判据；重复 adopt 会撞名被拒，但这里要的是读数）。 */
size_t countOf(const RgGraphDesc& desc, std::string_view name) {
	return static_cast<size_t>(std::ranges::count(desc.passes, name,
		[](const RgPassDesc& p) { return p.name; }));
}

/** 某 AS 附件的 `asRead` 读者边数（测试侧自建反查，不吃被测的检查函数）。 */
size_t asReadCount(const RgGraphDesc& desc, std::string_view name) {
	size_t n = 0;
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == name && in.usage == RgUsage::asRead)
				++n;
	return n;
}

/** 第一个以 `asRead` 读某 AS 的 pass 名（测试侧自建反查；空 = 没有读者）。 */
std::string_view firstAsReadPass(const RgGraphDesc& desc, std::string_view name) {
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == name && in.usage == RgUsage::asRead)
				return pass.name;
	return {};
}

/** 编译产物里某 pass 的内存屏障计划（找不到 pass = nullptr）。 */
const RgMemoryBarrierPlan* memoryBarrierOf(const CompiledRenderGraph& graph,
	std::string_view passName) {
	for (const RgPassPlan& pass : graph.passes)
		if (pass.name == passName)
			return pass.memoryBarriers.empty() ? nullptr : &pass.memoryBarriers.front();
	return nullptr;
}

/** 全图内存屏障总条数（"只此一条" / "一条都没有" 的判据）。 */
size_t memoryBarrierTotal(const CompiledRenderGraph& graph) {
	size_t n = 0;
	for (const RgPassPlan& pass : graph.passes)
		n += pass.memoryBarriers.size();
	return n;
}

/** 编译产物里某 pass 的 buffer 屏障计划（找不到 pass / 没有 = nullptr）。 */
const RgBufferBarrierPlan* bufferBarrierOf(const CompiledRenderGraph& graph,
	std::string_view passName) {
	for (const RgPassPlan& pass : graph.passes)
		if (pass.name == passName)
			return pass.bufferBarriers.empty() ? nullptr : &pass.bufferBarriers.front();
	return nullptr;
}

/** 全图 buffer 屏障总条数（"只此一条" / "一条都没有" 的判据）。 */
size_t bufferBarrierTotal(const CompiledRenderGraph& graph) {
	size_t n = 0;
	for (const RgPassPlan& pass : graph.passes)
		n += pass.bufferBarriers.size();
	return n;
}

/** 第一个以 `storageRead` 读某 buffer 的 pass 名（测试侧自建反查；空 = 没有读者）。 */
std::string_view firstStorageReadPass(const RgGraphDesc& desc, std::string_view name) {
	for (const RgPassDesc& pass : desc.passes)
		for (const RgPassAttachment& in : pass.inputs)
			if (in.attachment == name && in.usage == RgUsage::storageRead)
				return pass.name;
	return {};
}

/** 目录里某实现的可改指针（测试要制造「声明缺写」的坏目录；不在 = null）。 */
RgImplementationDesc* catalogImplementation(RgFeatureCatalog& catalog, std::string_view id) {
	for (RgImplementationDesc& impl : catalog.implementations)
		if (impl.id == id)
			return &impl;
	return nullptr;
}

/** RTGI + 逐帧 TLAS refit 的合法运行时组合（出厂 dynamic_tlas = false，这里显式打开）。 */
RuntimeConfig refitRuntime() {
	RuntimeConfig runtime = baseRuntime();
	runtime.rtgiRealtime = true;
	runtime.rtgiDynamicTlas = true;
	return runtime;
}

/** ReSTIR DI + 实时 RTGI 的合法运行时组合（灯 buffer 的字节数与 AS 名字由用例现注册）。 */
RuntimeConfig diRuntime() {
	RuntimeConfig runtime = baseRuntime();
	runtime.rtgiRealtime = true;
	runtime.rtgiDi = true;
	return runtime;
}

/** DI + 逐帧 TLAS refit：previous ring 进图的唯一组合（ring 只在 dynamic_tlas 时分配）。 */
RuntimeConfig diRefitRuntime() {
	RuntimeConfig runtime = diRuntime();
	runtime.rtgiDynamicTlas = true;
	return runtime;
}

/** 账本里按资源名找条目（测试侧自建反查，不吃被测的查找函数）。 */
const RgBarrierLedgerEntry* ledgerEntryOf(const RgBarrierLedger& ledger, std::string_view name) {
	for (const RgBarrierLedgerEntry& entry : ledger.entries)
		if (entry.resource == name)
			return &entry;
	return nullptr;
}

/**
 * 最小两 pass 图（p0 = 深度写者 / p1 = 后缓冲写者），账本拒绝面直接构造用。
 * 与 test_attachment_sync 的 twoPassGraph 同形：两个 pass 天然满足读前置。
 */
RgGraphDesc ledgerBaseGraph() {
	return RgGraphDesc{
		.attachments = {
			RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
			RgAttachmentDesc{.name = "depth", .kind = RgAttachmentKind::depth},
		},
		.passes = {
			RgPassDesc{.name = "p0", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "depth",
					.usage = RgUsage::depthWrite}}},
			RgPassDesc{.name = "p1", .kind = RgPassKind::drawMesh, .state = "opaque",
				.drawSource = "opaque",
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite}}},
		},
	};
}

}  // namespace

TEST_CASE("S5a assembly：默认配置图事实、reserved 附件与 provenance") {
	const auto context = makeContext(baseRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), /*includeMeshletCull=*/false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(a.deferredMode);
	CHECK(hasPass(a.desc, "light"));
	CHECK(hasPass(a.desc, "tonemap"));
	CHECK(hasPass(a.desc, "shadow"));       // shadowPassName() 的 c==0 档
	CHECK(hasPass(a.desc, "shadow1"));
	CHECK(hasAttachment(a.desc, std::string{kTaaOutName}));
	CHECK(hasAttachment(a.desc, std::string{kSsrAppliedName}));
	CHECK(hasAttachment(a.desc, std::string{kPointShadowName}));
	CHECK(a.provenance.unknownCount() == 0);
	CHECK(implementationFor(a.resolution, "aa") == "aa.off");
	// shadow.quality 是行为轴（没有 plan），它出现在解析报告里而不在 applied 里。
	CHECK(implementationFor(a.resolution, "shadow.quality") == "shadow.csm");
	CHECK_FALSE(a.ssrDecorated);
	CHECK_FALSE(a.taaDecorated);
	CHECK_FALSE(a.contactShadowDecorated);
	CHECK_FALSE(a.pointShadowDecorated);
}

TEST_CASE("S5a assembly：point_shadows 非 off 四档都落 point_shadow 且图事实为真") {
	// I2 Phase 1c：flagsFromApplied 只认旧 rt 会让新档「pass 落了图、应用侧却没建 RT/绑定」。
	// 变异红线：把 flagsFromApplied 的判据退回 has("point_shadows.rt") → 三个新档红。
	struct Row {
		PointShadowMode mode;
		std::string_view id;
	};
	constexpr std::array<Row, 4> kRows{Row{PointShadowMode::rt, "point_shadows.rt"},
		Row{PointShadowMode::rtSsp, "point_shadows.rt_ssp"},
		Row{PointShadowMode::evssm, "point_shadows.evssm"},
		Row{PointShadowMode::hybrid, "point_shadows.hybrid"}};
	for (const Row& row : kRows) {
		const auto context = makeContext(baseRuntime(), ShadowConfig{.pointShadows = row.mode});
		auto assembled = assembleGraph(context, makeState(context), false, {});
		REQUIRE(assembled.has_value());
		const auto& a = *assembled;
		CHECK_MESSAGE(a.pointShadowDecorated, row.id);
		CHECK_MESSAGE(hasPass(a.desc, std::string{kPointShadowName}), row.id);
		CHECK_MESSAGE(implementationFor(a.resolution, "point_shadows") == row.id, row.id);
		CHECK_MESSAGE(appliedContains(a.applied, row.id), row.id);
	}
}

TEST_CASE("S5a assembly：aa=taa 的槽解析、pass 与附件") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::taa;
	const auto context = makeContext(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(implementationFor(a.resolution, "aa") == "aa.taa");
	CHECK(appliedContains(a.applied, "aa.taa"));
	CHECK(a.taaDecorated);
	CHECK(hasPass(a.desc, "taa"));
	CHECK(hasAttachment(a.desc, std::string{kTaaOutName}));
	CHECK(hasAttachment(a.desc, std::string{kTaaHistName}));
	// 色链变体只进 entryState，基础 state 不动。
	const auto taa = std::ranges::find_if(a.desc.passes,
		[](const RgPassDesc& p) { return p.name == "taa"; });
	REQUIRE(taa != a.desc.passes.end());
	CHECK(taa->state == "taa");
}

TEST_CASE("S5a assembly：ssr 落 trace + apply 两 pass") {
	RuntimeConfig runtime = baseRuntime();
	runtime.ssrEnabled = true;
	const auto context = makeContext(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(appliedContains(a.applied, "ssr"));
	CHECK(a.ssrDecorated);
	CHECK(hasPass(a.desc, "ssr_trace"));
	CHECK(hasPass(a.desc, "ssr"));
	CHECK(hasAttachment(a.desc, std::string{kSsrTraceName}));
	CHECK(hasAttachment(a.desc, std::string{kSsrAppliedName}));
}

TEST_CASE("S5a assembly：aa=fsr 落自家 8 pass upscale 链 + ao_apply") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;  // aa.fsr 蕴含 velocity（测试里 deriveVelocityField 不跑）
	auto provider = std::make_shared<OraclePlanProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(implementationFor(a.resolution, "aa") == "aa.fsr");
	CHECK(appliedContains(a.applied, "aa.fsr"));
	CHECK_FALSE(a.taaDecorated);
	CHECK(a.aoApplyDecorated);
	CHECK(hasPass(a.desc, "ao_apply"));
	// 阶段 3 默认实现 = 自家 8 pass（首 pass = prepare_inputs）；vendor 单节点 `upscale` 不在图里。
	for (const char* state : {"upscale_prepare_inputs", "upscale_luma_pyramid",
			 "upscale_shading_change_pyramid", "upscale_shading_change",
			 "upscale_prepare_reactivity", "upscale_luma_instability",
			 "upscale_accumulate_sharpen", "upscale_rcas"})
		CHECK_MESSAGE(hasPass(a.desc, state), state);
	CHECK_FALSE(hasPass(a.desc, std::string{kUpscalePassName}));
	CHECK(hasAttachment(a.desc, std::string{kUpscaleOutName}));
	// tonemap 用基础 state / 空 entryState；色输入被 redirect 到 upscale_out。
	const auto tonemap = std::ranges::find_if(a.desc.passes,
		[](const RgPassDesc& p) { return p.name == "tonemap"; });
	REQUIRE(tonemap != a.desc.passes.end());
	CHECK(tonemap->state == "tonemap");
	CHECK(tonemap->entryState.empty());
	CHECK(hasSampleRead(*tonemap, kUpscaleOutName));
	CHECK_FALSE(hasSampleRead(*tonemap, kSceneHdrName));
	// 图事实：prepare_inputs 读 ao_applied（链头）并排在 tonemap 之前。
	const auto upscale = std::ranges::find_if(a.desc.passes,
		[](const RgPassDesc& p) { return p.name == kUpscalePrepareInputsState; });
	REQUIRE(upscale != a.desc.passes.end());
	CHECK(hasSampleRead(*upscale, kAoAppliedName));
	CHECK(hasSampleRead(*upscale, kVelocityName));
	CHECK(hasSampleRead(*upscale, kDepthName));
	CHECK(indexOf(a.desc, "ao_apply") < indexOf(a.desc, kUpscalePrepareInputsState));
	CHECK(indexOf(a.desc, kUpscalePrepareInputsState) < indexOf(a.desc, "tonemap"));
	CHECK(indexOf(a.desc, kUpscalePrepareInputsState) < indexOf(a.desc, kUpscaleRcasState));
	CHECK(indexOf(a.desc, kUpscaleRcasState) < indexOf(a.desc, "tonemap"));
}

TEST_CASE("P1-E1 assembly：水面接在 TAA/SSR 之后、tonemap 之前并读链头色输入") {
	// 图事实判据（不是配置意图）：最终 desc 的 pass 序 + water 的输入边 + tonemap 的变体。
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::taa;
	runtime.ssrEnabled = true;
	runtime.water.enabled = true;
	auto provider = std::make_shared<OraclePlanProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(a.waterDecorated);
	CHECK(a.ssrDecorated);
	CHECK(a.taaDecorated);

	const size_t traceAt = indexOf(a.desc, "ssr_trace");
	const size_t ssrAt = indexOf(a.desc, "ssr");
	const size_t taaAt = indexOf(a.desc, "taa");
	const size_t waterAt = indexOf(a.desc, "water");
	const size_t tonemapAt = indexOf(a.desc, "tonemap");
	REQUIRE(traceAt != std::string_view::npos);
	REQUIRE(ssrAt != std::string_view::npos);
	REQUIRE(taaAt != std::string_view::npos);
	REQUIRE(waterAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	CHECK(traceAt < ssrAt);
	CHECK(ssrAt < taaAt);
	CHECK(taaAt < waterAt);
	CHECK(waterAt < tonemapAt);

	CHECK(hasSampleRead(a.desc.passes[waterAt], std::string{kTaaOutName}));
	CHECK_FALSE(hasSampleRead(a.desc.passes[waterAt], std::string{kSceneHdrName}));
	CHECK(hasSampleRead(a.desc.passes[tonemapAt], std::string{kWaterOutName}));
	// 色链变体进 entryState：tonemap 读水面输出、taa 读 SSR 输出。
	CHECK(a.desc.passes[tonemapAt].entryState == "tonemap_water");
	CHECK(a.desc.passes[taaAt].entryState == "taa_ssr");
}

TEST_CASE("P1-E1 assembly：aa=fsr + 水面 = FSR 读 water_out（图外消费者锚点）") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	runtime.water.enabled = true;
	auto provider = std::make_shared<OraclePlanProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(a.waterDecorated);
	CHECK(a.aoApplyDecorated);

	const size_t aoApplyAt = indexOf(a.desc, "ao_apply");
	const size_t waterAt = indexOf(a.desc, "water");
	const size_t upscaleAt = indexOf(a.desc, kUpscalePrepareInputsState);
	const size_t tonemapAt = indexOf(a.desc, "tonemap");
	REQUIRE(aoApplyAt != std::string_view::npos);
	REQUIRE(waterAt != std::string_view::npos);
	REQUIRE(upscaleAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	CHECK(aoApplyAt < waterAt);
	CHECK(waterAt < upscaleAt);
	CHECK(indexOf(a.desc, kUpscaleRcasState) < tonemapAt);
	CHECK(upscaleAt < tonemapAt);
	CHECK(hasSampleRead(a.desc.passes[waterAt], std::string{kAoAppliedName}));
	CHECK(hasSampleRead(a.desc.passes[upscaleAt], std::string{kWaterOutName}));
	CHECK(hasSampleRead(a.desc.passes[tonemapAt], std::string{kUpscaleOutName}));
	// FSR 截色链：tonemap 仍走基础条目（条目槽 = upscale_out 的 sampled 槽）。
	CHECK(a.desc.passes[tonemapAt].entryState.empty());

	// 图外消费者解析：FSR 的色输入必须就是 water_out（不是它下面那一档）。
	const RgFsrInputs inputs = graphFsrInputs(a.graph.attachments);
	REQUIRE(inputs.color.has_value());
	CHECK(a.graph.attachments[static_cast<size_t>(inputs.color->slot)].name
		== std::string{kWaterOutName});
	CHECK_FALSE(inputs.color->baseSpace);
	REQUIRE(inputs.depth.has_value());
	REQUIRE(inputs.velocity.has_value());
	CHECK(inputs.complete());
}

TEST_CASE("G1 assembly：水面上再叠 bloom，tonemap 读 bloom_out、FSR 也读 bloom_out") {
	// 图事实判据（不是配置意图）：链序 water → bloom 四段 → tonemap；FSR 的色输入解析
	// （graphFsrColorInput）与 tonemap 的变体必须同指 bloom_out。
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	runtime.water.enabled = true;
	runtime.bloom.enabled = true;
	auto provider = std::make_shared<OraclePlanProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(a.waterDecorated);
	CHECK(a.bloomDecorated);

	const size_t waterAt = indexOf(a.desc, "water");
	const size_t prefilterAt = indexOf(a.desc, std::string{kBloomPrefilterState});
	const size_t blurVAt = indexOf(a.desc, std::string{kBloomBlurVState});
	const size_t applyAt = indexOf(a.desc, std::string{kBloomApplyState});
	const size_t upscaleAt = indexOf(a.desc, kUpscalePrepareInputsState);
	const size_t tonemapAt = indexOf(a.desc, "tonemap");
	REQUIRE(waterAt != std::string_view::npos);
	REQUIRE(prefilterAt != std::string_view::npos);
	REQUIRE(blurVAt != std::string_view::npos);
	REQUIRE(applyAt != std::string_view::npos);
	REQUIRE(upscaleAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	CHECK(waterAt < prefilterAt);
	CHECK(prefilterAt < blurVAt);
	CHECK(blurVAt < applyAt);
	CHECK(applyAt < upscaleAt);
	CHECK(indexOf(a.desc, kUpscaleRcasState) < tonemapAt);
	CHECK(upscaleAt < tonemapAt);

	// bloom 的色输入 = water 之后的链头（water 在场 ⟹ 不是 scene_hdr/ao_applied）。
	CHECK(hasSampleRead(a.desc.passes[applyAt], std::string{kWaterOutName}));
	CHECK_FALSE(hasSampleRead(a.desc.passes[applyAt], std::string{kSceneHdrName}));
	// upscale 读 bloom_out（链头），tonemap 读 upscale_out。
	CHECK(hasSampleRead(a.desc.passes[upscaleAt], std::string{kBloomOutName}));
	CHECK(hasSampleRead(a.desc.passes[tonemapAt], std::string{kUpscaleOutName}));
	CHECK_FALSE(hasSampleRead(a.desc.passes[tonemapAt], std::string{kBloomOutName}));
	// FSR 截色链：tonemap 仍走基础条目（条目槽 = upscale_out 的 sampled 槽）。
	CHECK(a.desc.passes[tonemapAt].entryState.empty());

	// 图外消费者解析：FSR 的色输入必须就是 bloom_out（不是 water_out）。
	const RgFsrInputs inputs = graphFsrInputs(a.graph.attachments);
	REQUIRE(inputs.color.has_value());
	CHECK(a.graph.attachments[static_cast<size_t>(inputs.color->slot)].name
		== std::string{kBloomOutName});
	CHECK_FALSE(inputs.color->baseSpace);
	CHECK(inputs.complete());
}

TEST_CASE("S5a assembly：早图/终图的 meshlet_cull 差异") {
	// 启动路径在 C1 里注册过这两张 buffer；纯测试没有 C1，先补注册表（只给字节数来源）。
	registerBufferAttachment(kMeshletCullItemsAttachment, [] { return 128ull; });
	registerBufferAttachment(kMeshletVisibleFlagsAttachment, [] { return 128ull; });
	RuntimeConfig runtime = baseRuntime();
	runtime.meshletAssets = true;
	runtime.meshletCull = true;
	const auto context = makeContext(runtime, ShadowConfig{});
	const RgGraphState state = makeState(context);
	auto early = assembleGraph(context, state, /*includeMeshletCull=*/false, {});
	auto final = assembleGraph(context, state, /*includeMeshletCull=*/true, {});
	REQUIRE(early.has_value());
	REQUIRE(final.has_value());
	CHECK_FALSE(hasPass(early->desc, "meshlet_cull"));
	CHECK(hasPass(final->desc, "meshlet_cull"));
	CHECK_FALSE(appliedContains(early->applied, "meshlet_cull"));
	CHECK(appliedContains(final->applied, "meshlet_cull"));
	CHECK(final->graph.passes.size() == early->graph.passes.size() + 1u);
}

// 🔴 这两条钉的是 **§7 T8/T9b 之后的生产装配顺序**（picking / highlight 都归 compileFeatures）。
// 它们不看画面、只看落图次序与份数 ⟹ 两条各挡一种回归：
//  ① 把 picking 的 skip 加回去（或恢复原位 adopt）→ applied 里没有 picking、图里没有 picking pass；
//  ② highlight 的目录边被删（或配方改回装配层手写）→ highlight 落到 taa 之后 / 派生配方为空，
//     写的是 scene_hdr 而 tonemap 读的是 taa_out ⟹ 高亮静默白画（图照样编译得过）。
TEST_CASE("S5a assembly：diagnosticsPicking=true 时 picking+highlight 由 compileFeatures 落图且 picking 在前") {
	const auto context = makeContext(baseRuntime(), ShadowConfig{}, /*diagnosticsPicking=*/true);
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;

	// ① picking / highlight 走的是**特性应用序**（旧轨时它们不在或只有 highlight 手写落图）
	CHECK(appliedContains(a.applied, "diagnostics.picking"));
	CHECK(appliedContains(a.applied, "diagnostics.highlight"));
	// ② 三样产物都在：picking pass、object_id 附件、highlight pass
	CHECK(hasPass(a.desc, "picking"));
	CHECK(hasAttachment(a.desc, "object_id"));
	CHECK(hasPass(a.desc, "highlight"));
	// ③ 派生配方从实际应用的 plan 带出；内建图上前驱本来 store ⟹ 零补丁
	CHECK(a.highlightPlan.applicable);
	CHECK(a.highlightPlan.decl.insertBefore == "tonemap");
	CHECK(a.highlightPlan.decl.patches.empty());
	// ④ 份数：picking / highlight 各恰好一份（两条路都在时最容易出两份）
	CHECK(countOf(a.desc, "picking") == 1);
	CHECK(countOf(a.desc, "highlight") == 1);
	// ⑤ 次序：picking < highlight < tonemap
	const size_t pickingAt = indexOf(a.desc, "picking");
	const size_t highlightAt = indexOf(a.desc, "highlight");
	const size_t tonemapAt = indexOf(a.desc, "tonemap");
	REQUIRE(pickingAt != std::string_view::npos);
	REQUIRE(highlightAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	CHECK(pickingAt < highlightAt);
	CHECK(highlightAt < tonemapAt);
	// ⑥ 图由 assembleGraph 内部编译过（编译产物里的 pass 数 = 声明图 pass 数 + 帧末派生段）
	CHECK_FALSE(a.graph.passes.empty());
	CHECK(a.provenance.unknownCount() == 0);
}

TEST_CASE("S5a assembly：picking + aa=taa 时 highlight 仍排在 taa 之前") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::taa;
	const auto context = makeContext(runtime, ShadowConfig{}, /*diagnosticsPicking=*/true);
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;

	CHECK(appliedContains(a.applied, "diagnostics.picking"));
	CHECK(appliedContains(a.applied, "diagnostics.highlight"));
	CHECK(appliedContains(a.applied, "aa.taa"));
	CHECK(a.taaDecorated);
	CHECK(hasAttachment(a.desc, std::string{kTaaOutName}));
	CHECK(hasAttachment(a.desc, std::string{kTaaHistName}));
	// 派生配方非空且零补丁（与上一条同形；门关/未生效时会是 applicable=false）
	CHECK(a.highlightPlan.applicable);
	CHECK(a.highlightPlan.decl.insertBefore == "tonemap");
	CHECK(a.highlightPlan.decl.patches.empty());
	// 🔴 本条的全部重量在这一格：highlight 必须排在 taa **之前**（它写的是 scene_hdr，而 taa
	//    把 tonemap 的色输入换成了 taa_out）。目录 before 边被删 = 这一格红。
	const size_t highlightAt = indexOf(a.desc, "highlight");
	const size_t taaAt = indexOf(a.desc, "taa");
	const size_t tonemapAt = indexOf(a.desc, "tonemap");
	REQUIRE(highlightAt != std::string_view::npos);
	REQUIRE(taaAt != std::string_view::npos);
	REQUIRE(tonemapAt != std::string_view::npos);
	CHECK(highlightAt < taaAt);
	CHECK(taaAt < tonemapAt);
	// picking 仍紧随首个 opaque+depth 写者（plan 的锚点判据，与 highlight/taa 的锚点不同轴）
	CHECK(indexOf(a.desc, "picking") < highlightAt);
}

TEST_CASE("S5a assembly：同输入两次组装的 pass/附件名序相同") {
	const auto context = makeContext(baseRuntime(), ShadowConfig{});
	const RgGraphState state = makeState(context);
	auto a = assembleGraph(context, state, false, {});
	auto b = assembleGraph(context, state, false, {});
	REQUIRE(a.has_value());
	REQUIRE(b.has_value());
	CHECK(passNames(a->desc) == passNames(b->desc));
	CHECK(attachmentNames(a->desc) == attachmentNames(b->desc));
	CHECK(a->applied == b->applied);
	CHECK(a->resolution.resolutions.size() == b->resolution.resolutions.size());
	CHECK(a->provenance.unknownCount() == b->provenance.unknownCount());
}

// ── P3a2b 第一刀：AS 写声明的覆盖预言机（启动期半边）──
// 判据 = 「AS 有图内 asRead 读者」∧「dynamic_tlas 生效 ⟹ rtgi_tlas_refit 申报写它」。
// 四条用例分别钉正常档、声明缺写、静态 resident、零读者；后两条是拒绝面，前两条证明
// 「拒绝」不是因为检查恒拒。

TEST_CASE("P3a2b assembly：dynamic_tlas 生效时 AS 写声明覆盖图内读（正常档通过）") {
	// 出厂 runtime.lua 的 dynamic_tlas = false（静态 resident，见下一条）；这里显式打开，
	// 覆盖 refit 生效时的声明路径。AS 注册 = 编译前置（生产由装配层在编译图之前登记）。
	registerAccelerationStructure(kSceneTlasResourceName);
	const auto context = makeContext(refitRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	// 图里确实有 AS 附件且至少一个 asRead 读者——否则本条正向断言空真。
	CHECK(hasAttachment(assembled->desc, kSceneTlasResourceName));
	CHECK(asReadCount(assembled->desc, kSceneTlasResourceName) > 0);
	// 申报表里 rtgi_tlas_refit 真的写了它（不是只在目录里挂了个名字）。
	const auto refit = std::ranges::find_if(assembled->offGraphWork,
		[](const RgOffGraphWorkDecl& work) { return work.name == kWorkTlasRefit; });
	REQUIRE(refit != assembled->offGraphWork.end());
	CHECK(std::ranges::any_of(refit->writes, [](const RgOffGraphResourceUse& use) {
		return use.resource == kSceneTlasResourceName && use.usage == RgUsage::asBuildWrite;
	}));
}

TEST_CASE("P3a2b assembly：refit 生效但目录声明没写 scene_tlas/asBuildWrite → 拒绝并点名") {
	registerAccelerationStructure(kSceneTlasResourceName);
	auto context = makeContext(refitRuntime(), ShadowConfig{});
	// 变异口：目录是值快照，测试直接删掉那条写声明（等价于「声明与图不一致」）。
	RgImplementationDesc* impl = catalogImplementation(context.catalog, "rtgi.dynamic_tlas");
	REQUIRE(impl != nullptr);
	REQUIRE(impl->offGraphWork.size() == 1);
	impl->offGraphWork[0].writes.clear();
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE_FALSE(assembled.has_value());
	CHECK(assembled.error().code == RgRefusalCode::missingRole);
	CHECK(assembled.error().anchor == kSceneTlasResourceName);
	CHECK(assembled.error().feature == "rtgi.dynamic_tlas");
	CHECK(assembled.error().message.find(std::string{kSceneTlasResourceName})
		!= std::string::npos);
	CHECK(assembled.error().message.find("asBuildWrite") != std::string::npos);
}

TEST_CASE("P3a2b assembly：AS 有读者而 dynamic_tlas 不生效 = 静态 resident，通过") {
	// 出厂形态：RTGI 开着（AS 进图且被读），但 dynamic_tlas = false ⟹ AS 启动期建好、
	// 图内只读，不要求图外写申报。这条同时是「检查不会恒拒」的阴性对照。
	registerAccelerationStructure(kSceneTlasResourceName);
	RuntimeConfig runtime = baseRuntime();
	runtime.rtgiRealtime = true;  // dynamic_tlas 保持出厂 false
	const auto context = makeContext(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	CHECK(asReadCount(assembled->desc, kSceneTlasResourceName) > 0);
	CHECK_FALSE(std::ranges::any_of(assembled->resolution.activeFeatures,
		[](const std::string& id) { return id == "rtgi.dynamic_tlas"; }));
}

TEST_CASE("P3a2b assembly：AS 附件零读者 → 拒绝（悬空声明，不静默）") {
	registerAccelerationStructure(kSceneTlasResourceName);
	auto context = makeContext(baseRuntime(), ShadowConfig{});  // RTGI 关：没人读 AS
	context.basePlanProvider = std::make_shared<ExtraAttachmentBaseProvider>(
		std::move(context.basePlanProvider),
		RgAttachmentDesc{.name = std::string{kSceneTlasResourceName},
			.kind = RgAttachmentKind::accelerationStructure});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE_FALSE(assembled.has_value());
	CHECK(assembled.error().code == RgRefusalCode::missingRole);
	CHECK(assembled.error().anchor == kSceneTlasResourceName);
	CHECK(assembled.error().message.find(std::string{kSceneTlasResourceName})
		!= std::string::npos);
	CHECK(assembled.error().message.find("asRead") != std::string::npos);
}

// ── P3b 第一半：AS build→图内读者 的 barrier 发射权切给图/执行器 ──
// 判据 = 「dynamic_tlas 生效 ⟹ 首个 asRead 读者 pass 上恰有一条 build→ray query 内存屏障，
// 掩码与 OffGraphSync 词表逐位相同」∧「不生效 = 一条都不加」∧「插错 pass = 红」。

TEST_CASE("P3b assembly：dynamic_tlas 生效 → 首个 AS 读者 pass 前有 build→ray query 内存屏障") {
	registerAccelerationStructure(kSceneTlasResourceName);
	const auto context = makeContext(refitRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());

	// 锚点 = 图里第一个 asRead 读 scene_tlas 的 pass（测试侧自己反查）。
	const std::string_view reader = firstAsReadPass(assembled->desc, kSceneTlasResourceName);
	REQUIRE_FALSE(reader.empty());
	const RgMemoryBarrierPlan* plan = memoryBarrierOf(assembled->graph, reader);
	REQUIRE(plan != nullptr);  // 落在**首个**读者上（插到后面的读者 = 这里红）
	CHECK(memoryBarrierTotal(assembled->graph) == 1);  // 只此一条，没有多发

	// 掩码 = OffGraphSync 的同一来源（图侧没有第二份字面量可漂）。
	const RgSyncMasks build = syncUsageMasks(RgSyncUsage::asBuildWrite);
	const RgSyncMasks read = syncUsageMasks(RgSyncUsage::computeReadAs);
	CHECK(plan->srcStage == build.stage);
	CHECK(plan->srcAccess == build.access);
	CHECK(plan->dstStage == read.stage);
	CHECK(plan->dstAccess == read.access);
	CHECK_FALSE(plan->reason.empty());  // 归因名非空（帧末对账/日志指路用）
}

TEST_CASE("P3b assembly：dynamic_tlas 不生效（静态 resident AS）→ 不产帧内屏障") {
	registerAccelerationStructure(kSceneTlasResourceName);
	RuntimeConfig runtime = baseRuntime();
	runtime.rtgiRealtime = true;  // dynamic_tlas 保持出厂 false
	const auto context = makeContext(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	// 阳性：AS 真的在图里被读——否则"零屏障"可能是"根本没有 AS"。
	CHECK(asReadCount(assembled->desc, kSceneTlasResourceName) > 0);
	CHECK(memoryBarrierTotal(assembled->graph) == 0);
}

// ── 阶段 3B-1：自家上采样可训练参数缓冲（resident buffer）的 hostWrite→computeRead 屏障 ──

/** 反锚用 provider：aa.fsr 用 C++ oracle，但删掉 3 个消费 pass 的参数缓冲 storageRead 边。 */
class UpscaleNoParamEdgeProvider final : public RgPlanProvider {
public:
	RgFeaturePlanFn resolve(std::string_view featureId) const override {
		if (featureId != "aa.fsr")
			return {};
		return [](const RgGraphDesc& desc, const RgPlanInput& input) {
			RgFeaturePlan plan = planUpscaleOwn(desc, input);
			const std::string paramName{kUpscaleParamBufferName};
			for (RgEditOp& op : plan.ops)
				if (op.kind == RgEditOpKind::insertPassBefore)
					std::erase_if(op.pass.inputs, [&](const RgPassAttachment& in) {
						return in.attachment == paramName;
					});
			return plan;
		};
	}
};

TEST_CASE("3B-1 assembly：aa.fsr 参数缓冲 → 首个 storageRead 读者前恰一条 hostWrite→computeRead buffer 屏障") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	auto provider = std::make_shared<OraclePlanProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());

	CHECK(hasAttachment(assembled->desc, kUpscaleParamBufferName));
	const std::string_view reader =
		firstStorageReadPass(assembled->desc, kUpscaleParamBufferName);
	REQUIRE(reader == kUpscalePrepareReactivityState);
	const RgBufferBarrierPlan* plan = bufferBarrierOf(assembled->graph, reader);
	REQUIRE(plan != nullptr);  // 落在首个读者上（插错 pass = 红）
	CHECK(bufferBarrierTotal(assembled->graph) == 1);  // 只此一条，没有多发
	CHECK(plan->buffer == std::string{kUpscaleParamBufferName});

	const RgSyncMasks hostWrite = syncUsageMasks(RgSyncUsage::hostWrite);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	CHECK(plan->srcStage == hostWrite.stage);
	CHECK(plan->srcAccess == hostWrite.access);
	CHECK(plan->dstStage == csRead.stage);
	CHECK(plan->dstAccess == csRead.access);
	CHECK_FALSE(plan->reason.empty());
}

TEST_CASE("3B-1 assembly 反锚：参数缓冲在图里但没有 storageRead 读者 → 结构化拒绝（漏屏障/漏边必红）") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;
	auto provider = std::make_shared<UpscaleNoParamEdgeProvider>();
	const auto context = makeContext(runtime, ShadowConfig{}, false, std::move(provider));
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE_FALSE(assembled.has_value());
	CHECK(assembled.error().code == RgRefusalCode::missingRole);
	CHECK(assembled.error().anchor == kUpscaleParamBufferName);
	CHECK(assembled.error().message.find("storageRead") != std::string::npos);
}

// ── P3b-BUF 第一刀：DI 灯 buffer 的 copy→首个读者 barrier 发射权切给图/执行器 ──
// 判据 = 「rtgi.di 生效 ⟹ 首个 storageRead 读者 pass 上恰有一条 copy→shader read buffer
// 屏障，掩码与 OffGraphSync 词表逐位相同」∧「不生效 = 一条都不加」∧「插错 pass = 红」。

TEST_CASE("P3b-BUF assembly：rtgi.di 生效 → 首个 storageRead 读者前恰一条 copy→read buffer 屏障") {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerBufferAttachment(kDiLightBufferResourceName, [] { return vk::DeviceSize{1024}; });
	const auto context = makeContext(diRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());

	// 阳性：灯 buffer 真在图里、真有 storageRead 读者（否则下面的"恰一条"是空真）。
	CHECK(hasAttachment(assembled->desc, kDiLightBufferResourceName));
	const std::string_view reader =
		firstStorageReadPass(assembled->desc, kDiLightBufferResourceName);
	REQUIRE_FALSE(reader.empty());

	const RgBufferBarrierPlan* plan = bufferBarrierOf(assembled->graph, reader);
	REQUIRE(plan != nullptr);  // 落在**首个**读者上（插到后面的读者 = 这里红）
	CHECK(bufferBarrierTotal(assembled->graph) == 1);  // 只此一条，没有多发
	CHECK(plan->buffer == std::string{kDiLightBufferResourceName});

	// 掩码 = OffGraphSync 的同一来源（图侧没有第二份字面量可漂）。
	const RgSyncMasks copyWrite = syncUsageMasks(RgSyncUsage::transferWrite);
	const RgSyncMasks gfxRead = syncUsageMasks(RgSyncUsage::graphicsRead);
	const RgSyncMasks csRead = syncUsageMasks(RgSyncUsage::computeRead);
	CHECK(plan->srcStage == copyWrite.stage);
	CHECK(plan->srcAccess == copyWrite.access);
	CHECK(plan->dstStage == (gfxRead.stage | csRead.stage));
	CHECK(plan->dstAccess == (gfxRead.access | csRead.access));
	CHECK_FALSE(plan->reason.empty());  // 归因名非空（日志指路用）
}

TEST_CASE("P3b-BUF assembly：rtgi.di 不生效 → 零条 buffer 屏障") {
	registerAccelerationStructure(kSceneTlasResourceName);
	const auto context = makeContext(baseRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	// 阳性：门关时灯 buffer 连附件都不在图里（不是"在图里但没人读"）。
	CHECK_FALSE(hasAttachment(assembled->desc, kDiLightBufferResourceName));
	CHECK(bufferBarrierTotal(assembled->graph) == 0);
}

// ── P3a2c2：previous TLAS ring 进图 + 启动期期望账本 ─────────────────────────────────────

TEST_CASE("P3a2c2 assembly：DI + dynamic_tlas → prev ring 进图且账本逐资源覆盖") {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	registerBufferAttachment(kDiLightBufferResourceName, [] { return vk::DeviceSize{1024}; });
	const auto context = makeContext(diRefitRuntime(), ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	// 图形态：prev 附件 = resident AS；temporal 恰一条 asRead（它是 g_prevTlas0/1 的声明边）。
	CHECK(hasAttachment(a.desc, kSceneTlasPrevResourceName));
	CHECK(asReadCount(a.desc, kSceneTlasPrevResourceName) == 1);
	const auto prevAtt = std::ranges::find(a.desc.attachments,
		std::string{kSceneTlasPrevResourceName}, &RgAttachmentDesc::name);
	REQUIRE(prevAtt != a.desc.attachments.end());
	CHECK(prevAtt->kind == RgAttachmentKind::accelerationStructure);
	CHECK(prevAtt->resident);
	CHECK(prevAtt->format == "inherit");

	// 账本：逐资源条目（不是只断言总数 > 0）。
	auto ledger = buildBarrierLedger(a.graph, a.desc, a.offGraphWork);
	REQUIRE(ledger.has_value());
	const RgBarrierLedgerEntry* tlas = ledgerEntryOf(*ledger, kSceneTlasResourceName);
	REQUIRE(tlas != nullptr);
	CHECK(tlas->kind == RgAttachmentKind::accelerationStructure);
	CHECK(tlas->resident);
	CHECK(tlas->graphReaders >= 3);  // DI 的 initial/spatial/final 至少三条（GI 链还会更多）
	CHECK(tlas->coverage == RgLedgerCoverage::edge);
	CHECK(tlas->coverageEdge == std::string{syncEdgeDesc(RgSyncEdgeId::tlasBuildToCopy).name});

	const RgBarrierLedgerEntry* prev = ledgerEntryOf(*ledger, kSceneTlasPrevResourceName);
	REQUIRE(prev != nullptr);
	CHECK(prev->graphReaders == 1);  // 只有 temporal
	CHECK(prev->coverage == RgLedgerCoverage::edge);
	CHECK(prev->coverageEdge
		== std::string{syncEdgeDesc(RgSyncEdgeId::tlasCopyToCompute).name});

	const RgBarrierLedgerEntry* di = ledgerEntryOf(*ledger, kDiLightBufferResourceName);
	REQUIRE(di != nullptr);
	CHECK(di->kind == RgAttachmentKind::buffer);
	CHECK(di->graphReaders == 4);  // 四条 DI pass 各一条 storageRead
	CHECK(di->coverage == RgLedgerCoverage::graphPlan);  // P3b-BUF 的图产 buffer 屏障

	// 汇总：四类都数到（至少 > 0），图外写两条都有账本行。
	CHECK(ledger->summary.imageAttachments > 0);
	CHECK(ledger->summary.imageTransitions > 0);
	CHECK(ledger->summary.bufferAttachments > 0);
	CHECK(ledger->summary.asAttachments == 2);
	CHECK(ledger->summary.asReaders >= 4);
	CHECK(ledger->summary.offGraphWrites == 2);
	CHECK(ledger->summary.offGraphWriteCovered == 2);
}

TEST_CASE("P3a2c2 assembly：dynamic_tlas + prev 附件但 refit 缺 copy 写 → 拒绝并点名") {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerAccelerationStructure(kSceneTlasPrevResourceName);
	registerBufferAttachment(kDiLightBufferResourceName, [] { return vk::DeviceSize{1024}; });
	auto context = makeContext(diRefitRuntime(), ShadowConfig{});
	RgImplementationDesc* impl = catalogImplementation(context.catalog, "rtgi.dynamic_tlas");
	REQUIRE(impl != nullptr);
	REQUIRE(impl->offGraphWork.size() == 1);
	auto& writes = impl->offGraphWork[0].writes;
	for (auto it = writes.begin(); it != writes.end();) {
		if (it->resource == kSceneTlasPrevResourceName && it->usage == RgUsage::asCopyWrite)
			it = writes.erase(it);
		else
			++it;
	}
	REQUIRE(writes.size() == 1);  // 只剩 build 写：证明拒绝的是 copy 那一条
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE_FALSE(assembled.has_value());
	CHECK(assembled.error().code == RgRefusalCode::missingRole);
	CHECK(assembled.error().anchor == kSceneTlasPrevResourceName);
	CHECK(assembled.error().message.find("asCopyWrite") != std::string::npos);
	CHECK(assembled.error().message.find("copy") != std::string::npos);
}

TEST_CASE("P3a2c2 assembly：dynamic_tlas 关 → prev ring 不落图、不要求 copy 写") {
	registerAccelerationStructure(kSceneTlasResourceName);
	registerBufferAttachment(kDiLightBufferResourceName, [] { return vk::DeviceSize{1024}; });
	const auto context = makeContext(diRuntime(), ShadowConfig{});  // dynamic_tlas 保持出厂 false
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	CHECK(hasAttachment(assembled->desc, kSceneTlasResourceName));  // 阳性：主 TLAS 在
	CHECK_FALSE(hasAttachment(assembled->desc, kSceneTlasPrevResourceName));
	CHECK(asReadCount(assembled->desc, kSceneTlasPrevResourceName) == 0);
}

TEST_CASE("P3a2c2 ledger：非 reserved image 零使用 → 拒；reserved 占位不误拒") {
	RgGraphDesc desc = ledgerBaseGraph();
	desc.attachments.push_back(RgAttachmentDesc{.name = "ledger_unused_image",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
	auto compiled = compileRenderGraph(desc);  // 编译本身只警告（既有口径）
	REQUIRE(compiled.has_value());
	auto refused = buildBarrierLedger(*compiled, desc, {});
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().message.find("ledger_unused_image") != std::string::npos);

	// reserved = S4.5 预规划占位：当前档没有 pass 引用是预期形态，不许拒。
	desc.attachments.back().reserved = true;
	auto reservedCompiled = compileRenderGraph(desc);
	REQUIRE(reservedCompiled.has_value());
	auto accepted = buildBarrierLedger(*reservedCompiled, desc, {});
	REQUIRE(accepted.has_value());
	CHECK(ledgerEntryOf(*accepted, "ledger_unused_image")->reserved);
}

TEST_CASE("P3a2c2 ledger：buffer 图内双声明缺附件↔边 行 → 拒（复用对账判据）") {
	registerBufferAttachment("ledger_shared_buffer", [] { return vk::DeviceSize{64}; });
	RgGraphDesc desc = ledgerBaseGraph();
	desc.attachments.push_back(RgAttachmentDesc{
		.name = "ledger_shared_buffer", .kind = RgAttachmentKind::buffer});
	desc.passes[0].outputs.push_back(RgPassAttachment{
		.attachment = "ledger_shared_buffer", .usage = RgUsage::storageWrite});
	desc.passes[1].inputs.push_back(RgPassAttachment{
		.attachment = "ledger_shared_buffer", .usage = RgUsage::storageRead});
	auto compiled = compileRenderGraph(desc);  // 图内共享本身合法（plan-only）
	REQUIRE(compiled.has_value());
	auto refused = buildBarrierLedger(*compiled, desc, {});
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().message.find("ledger_shared_buffer") != std::string::npos);

	// 阴性对照：只读（resident、无写者）是合法形态，不要求边。
	RgGraphDesc readOnly = ledgerBaseGraph();
	readOnly.attachments.push_back(RgAttachmentDesc{
		.name = "ledger_readonly_buffer", .kind = RgAttachmentKind::buffer, .resident = true});
	readOnly.passes[1].inputs.push_back(RgPassAttachment{
		.attachment = "ledger_readonly_buffer", .usage = RgUsage::storageRead});
	registerBufferAttachment("ledger_readonly_buffer", [] { return vk::DeviceSize{64}; });
	auto readOnlyCompiled = compileRenderGraph(readOnly);
	REQUIRE(readOnlyCompiled.has_value());
	auto accepted = buildBarrierLedger(*readOnlyCompiled, readOnly, {});
	REQUIRE(accepted.has_value());
	CHECK(ledgerEntryOf(*accepted, "ledger_readonly_buffer")->coverage == RgLedgerCoverage::none);
}

TEST_CASE("GTAO 图事实：ao_producer=gtao → gtaoDecorated 真 / rtaoDecorated 假；ray 反向") {
	// gtao：图上出现 gtao_trace / gtao_upsample，不许把 rtaoDecorated 误置真（否则装配层会
	// 误触 RTAO 专属条目与 TLAS 蕴含判点）。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.aoProducer = "gtao";
		const RgGraphAssemblyContext context = makeContext(runtime, ShadowConfig{});
		const RgGraphState state = makeState(context);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE(assembled.has_value());
		CHECK(assembled->gtaoDecorated);
		CHECK_FALSE(assembled->rtaoDecorated);
		CHECK(hasPass(assembled->desc, kGtaoTracePassName));
		CHECK(hasPass(assembled->desc, kGtaoUpsamplePassName));
		CHECK_FALSE(hasPass(assembled->desc, kRtaoState));
	}
	// ray（默认）：图上出现 state="rtao"，gtaoDecorated 必须为假。
	{
		const RuntimeConfig runtime = baseRuntime();
		const RgGraphAssemblyContext context = makeContext(runtime, ShadowConfig{});
		const RgGraphState state = makeState(context);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE(assembled.has_value());
		CHECK(assembled->rtaoDecorated);
		CHECK_FALSE(assembled->gtaoDecorated);
		CHECK(hasPass(assembled->desc, kRtaoState));
		CHECK_FALSE(hasPass(assembled->desc, kGtaoTracePassName));
		CHECK_FALSE(hasPass(assembled->desc, kGtaoUpsamplePassName));
	}
}

TEST_CASE("SSGI 图事实：gi_producer=ssgi → ssgiDecorated 真 / rtgiTraceDecorated 假；realtime 反向") {
	// 正向：gi_producer="ssgi" 落 ssgi_trace + ssgi_apply + ssgi_raw，且 rtgiTraceDecorated
	// 必须为假（GI 单生产者槽互斥；误置真会让装配层去建 RTGI 输出槽/挂 RTGI 链）。
	{
		RuntimeConfig runtime = baseRuntime();
		runtime.giProducer = "ssgi";
		const RgGraphAssemblyContext context = makeContext(runtime, ShadowConfig{});
		const RgGraphState state = makeState(context);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE(assembled.has_value());
		CHECK(assembled->ssgiDecorated);
		CHECK_FALSE(assembled->rtgiTraceDecorated);
		CHECK(hasPass(assembled->desc, kSsgiTracePassName));
		CHECK(hasPass(assembled->desc, kSsgiApplyPassName));
		CHECK(hasAttachment(assembled->desc, kSsgiRawName));
		CHECK_FALSE(hasPass(assembled->desc, "rtgi_trace"));
	}
	// 反向：gi_producer="realtime" → rtgiTraceDecorated 真、ssgiDecorated 假且无 SSGI pass。
	{
		registerAccelerationStructure(kSceneTlasResourceName);
		RuntimeConfig runtime = baseRuntime();
		runtime.giProducer = "realtime";
		const RgGraphAssemblyContext context = makeContext(runtime, ShadowConfig{});
		const RgGraphState state = makeState(context);
		auto assembled = assembleGraph(context, state, false, {});
		REQUIRE(assembled.has_value());
		CHECK(assembled->rtgiTraceDecorated);
		CHECK_FALSE(assembled->ssgiDecorated);
		CHECK_FALSE(hasPass(assembled->desc, kSsgiTracePassName));
		CHECK_FALSE(hasPass(assembled->desc, kSsgiApplyPassName));
		CHECK_FALSE(hasAttachment(assembled->desc, kSsgiRawName));
	}
}

TEST_CASE("P3a2c2 ledger：图外写申报缺账本行 → 拒；有行则计数") {
	RgGraphDesc desc = ledgerBaseGraph();
	auto compiled = compileRenderGraph(desc);
	REQUIRE(compiled.has_value());

	std::vector<RgOffGraphWorkDecl> work = {RgOffGraphWorkDecl{
		.name = "ledger_fake_work",
		.anchor = RgOffGraphAnchor{.kind = RgOffGraphAnchor::Kind::framePrologue},
		.writes = {RgOffGraphResourceUse{
			.resource = "ledger_unregistered_as", .usage = RgUsage::asBuildWrite}}}};
	auto refused = buildBarrierLedger(*compiled, desc, work);
	REQUIRE_FALSE(refused.has_value());
	CHECK(refused.error().message.find("ledger_unregistered_as") != std::string::npos);
	CHECK(refused.error().message.find("asBuildWrite") != std::string::npos);

	// 同一形状换成账本里有的 (scene_tlas, asBuildWrite)：通过并逐项计数。
	work[0].writes[0].resource = std::string{kSceneTlasResourceName};
	auto accepted = buildBarrierLedger(*compiled, desc, work);
	REQUIRE(accepted.has_value());
	CHECK(accepted->summary.offGraphWrites == 1);
	CHECK(accepted->summary.offGraphWriteCovered == 1);
}

}  // namespace Knodax
