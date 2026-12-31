module;
#include <doctest/doctest.h>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_vfx_plan —— VFX（P2 图形侧）的图侧形状 golden 与装配判据。
 *
 * ## 被测是什么
 *
 * ① 生产 plan `kdx/data/plans/vfx_plan.lua`（唯一 owner，经真实 `LuaPlanProvider` 装载）；
 * ② 目录条目 `vfx`（after/before/provides）与 `builtinIntent` 的门映射；
 * ③ buffer 契约 `vfx_graph_contracts`（容量 × sizeof 的字节口径 + 图侧注册）。
 *
 * 判据分四组：
 *  - **内建图 golden**：deferred 图上落 plan 后逐附件/逐 pass 字段、线性序、consumer
 *    redirect、可编译、幂等；
 *  - **自定义 Lua 图兼容**：`loadRenderGraphConfig` 读一份含 attachments/passes 的自定义图
 *    （没有 tonemap，只有自造的 swapchain 消费者）⟹ plan 仍按锚点成立并编译；
 *  - **拒绝面**：缺 swapchain 色消费者 = missingAnchor；缺 depth = missingRole（第三条
 *    「有消费者但无色输入」结构上不可达：消费者定义本身就要求 sampled color input，
 *    见 GraphPlan::swapchain_color_consumer 与 color_input 共用 sampledColorName）；
 *  - **目录次序**：vfx 必须排在 bloom 之前（正确序成、错误序 orderConflict 且不动图）。
 *
 * ## 变异红线（哪个变异让我红）
 *  - plan 漏 `redirect_input`（consumer 仍读旧色输入）→ golden 的 redirect 两条断言红；
 *  - 三条 pass 次序写反（先 draw 后 sim）→ 线性序断言红；
 *  - plan 漏 append `vfx_out` → 幂等判据失效（第二次不会再早退）+ 附件断言红；
 *  - `registerVfxGraphResources` 漏注册任一 buffer 名 → compile 红（名字未注册即拒）；
 *  - 目录删 `vfx.before = {bloom}` → 错误序用例不再 orderConflict（组 4）。
 * worker 实跑的两条变异读数写在交工报告里（备份 → 改坏 → 重编 → 红 → 还原 → 绿）。
 */
export module test_vfx_plan;

import kdxstd;
import file_io;
import kdxvk;  // vk::DeviceSize（buffer 契约的字节类型）
import render_graph;
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;  // 组合装配（组 7：catalog + 真 Lua provider 走 assembleGraph）
import render_graph_config;  // loadRenderGraphConfig（自定义 Lua 图档）
import lua_plan_provider;    // 生产 vfx_plan.lua 的 provider
import vfx_graph_contracts;  // 图侧 buffer 注册与字节口径
import vfx_particles_types_generated;  // sizeof(Vfx*) / kVfxMaxParticles（字节口径的独立来源）
import pass_vocabulary;     // kVfxSimState / kVfxDrawState
import runtime_config;
import shadow_config;
import vkerror;  // Error::describe

namespace Knodax {
namespace {

/** 生产 vfx_plan.lua 的源树路径（测试 target 有 KDX_MODULE_SRC_DIR，同 waterPlanPath）。 */
std::string vfxPlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/vfx_plan.lua";
#else
	return "kdx/data/plans/vfx_plan.lua";
#endif
}

/** 生产 water_plan.lua 的源树路径（多 feature 装载用例的第二个脚本）。 */
std::string waterPlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/water_plan.lua";
#else
	return "kdx/data/plans/water_plan.lua";
#endif
}

/** 生产 upscale_own_plan.lua 的源树路径（aa=fsr 组合装配用例要同时装它）。 */
std::string upscaleOwnPlanPath() {
#ifdef KDX_MODULE_SRC_DIR
	return std::string{KDX_MODULE_SRC_DIR} + "/data/plans/upscale_own_plan.lua";
#else
	return "kdx/data/plans/upscale_own_plan.lua";
#endif
}

/** 临时 lua 配置（构造写盘、析构删除）。形态照 test_lua_graph_plan::TempLuaFile。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_vfx_plan_" + std::string{tag} + ".lua")) {
		(void)Knodax::file_io::writeText(path_, std::string("--!role config engine\n") + std::string(body));
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 装载真实生产 plan 的 provider（失败 = REQUIRE 红，消息带宿主错误）。 */
std::unique_ptr<LuaPlanProvider> loadVfxProvider() {
	auto provider = std::make_unique<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(provider->load("vfx", vfxPlanPath(), error), error);
	return provider;
}

/** provider 解析出的 vfx plan 函数。 */
RgFeaturePlanFn resolveVfx(const LuaPlanProvider& provider) {
	auto planFn = provider.resolve("vfx");
	REQUIRE(static_cast<bool>(planFn));
	return planFn;
}

/** 「vfx 生效」的最小 plan 输入（plan 本身不分支，保留真实形态）。 */
RgPlanInput vfxInput() {
	static const std::vector<std::string> kFeatures{"vfx"};
	return RgPlanInput{.activeFeatures = kFeatures};
}

/** 跑 plan 并落图（拒绝 = REQUIRE 红，消息原样）。 */
RgGraphDesc applyVfxPlan(const RgFeaturePlanFn& planFn, const RgGraphDesc& base) {
	const RgFeaturePlan plan = planFn(base, vfxInput());
	REQUIRE_MESSAGE(!plan.refusal.refused(), plan.refusal.message);
	RgGraphDesc graph = base;
	const RgRefusal applied = applyFeaturePlan(graph, plan);
	REQUIRE_MESSAGE(!applied.refused(), applied.message);
	return graph;
}

/** 附件按名查（找不到 = nullptr）。 */
const RgAttachmentDesc* findAttachment(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& att : desc.attachments)
		if (att.name == name)
			return &att;
	return nullptr;
}

/** pass 按名查（找不到 = nullptr）。 */
const RgPassDesc* findPass(const RgGraphDesc& desc, std::string_view name) {
	for (const auto& pass : desc.passes)
		if (pass.name == name)
			return &pass;
	return nullptr;
}

/** pass 下标（不在图里 = npos）。 */
size_t passIndexOf(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::string_view::npos;
}

/** pass 是否已有某附件 + usage 的输入边。 */
bool hasInput(const RgPassDesc& pass, std::string_view attachment, RgUsage usage) {
	for (const auto& in : pass.inputs)
		if (in.attachment == attachment && in.usage == usage)
			return true;
	return false;
}

/** 一条颜色附件（测试自造最小图用）。 */
RgAttachmentDesc swapchainAttachment() {
	return RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain};
}

/** 全能力快照（本文件不考能力门，只考形状/次序）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 合法基准 runtime（restir 三枚显式关，同 test_render_graph_order::legalBaseRuntime）。 */
RuntimeConfig legalBaseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：内建 deferred 图 golden
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX plan：内建 deferred 图 golden——五附件 / 三 pass 逐字段 / 线性序 / redirect / 可编译 / 幂等") {
	auto provider = loadVfxProvider();
	const RgFeaturePlanFn planFn = resolveVfx(*provider);
	const RgGraphDesc base = deferredRenderGraphDesc();
	const RgGraphDesc graph = applyVfxPlan(planFn, base);

	// ── 附件：vfx_out = offscreen 全分辨率 rgba16_sfloat、非 storageImage；四张 buffer 的
	//    resident 位逐档对齐（粒子池图内生产 ⟹ 非 resident；其余图外生产 ⟹ resident）。
	const auto* out = findAttachment(graph, kVfxOutName);
	REQUIRE(out != nullptr);
	CHECK(out->kind == RgAttachmentKind::offscreen);
	CHECK(out->format == std::string{kVfxOutFormat});
	CHECK_FALSE(out->storageImage);
	CHECK_FALSE(out->history);
	CHECK_FALSE(out->resident);
	CHECK(out->extentScale == 0.0f);  // 全分辨率 = 跟随

	struct BufferExpect {
		std::string_view name;
		bool resident;
	};
	for (const BufferExpect& want : {BufferExpect{kVfxParticlesBufferName, false},
			BufferExpect{kVfxSpawnBufferName, true},
			BufferExpect{kVfxEmittersBufferName, true},
			BufferExpect{kVfxLutBufferName, true}}) {
		INFO(want.name);
		const auto* att = findAttachment(graph, want.name);
		REQUIRE(att != nullptr);
		CHECK(att->kind == RgAttachmentKind::buffer);
		CHECK(att->resident == want.resident);
	}

	// ── 线性序：copy → sim → draw → consumer（三枚都锚同一个 consumer，靠插入序定）。
	const size_t copyAt = passIndexOf(graph, kVfxCopyPassName);
	const size_t simAt = passIndexOf(graph, std::string{kVfxSimState});
	const size_t drawAt = passIndexOf(graph, std::string{kVfxDrawState});
	const size_t consumerAt = passIndexOf(graph, "tonemap");
	REQUIRE(copyAt != std::string_view::npos);
	REQUIRE(simAt != std::string_view::npos);
	REQUIRE(drawAt != std::string_view::npos);
	REQUIRE(consumerAt != std::string_view::npos);
	CHECK(copyAt < simAt);
	CHECK(simAt < drawAt);
	CHECK(drawAt < consumerAt);

	// ── vfx_copy（blit）：旧色输入 transferRead → vfx_out transferWrite。内建图的链头 = scene_hdr。
	const RgPassDesc* copy = findPass(graph, kVfxCopyPassName);
	REQUIRE(copy != nullptr);
	CHECK(copy->kind == RgPassKind::blit);
	CHECK(copy->state.empty());  // blit 没有 state
	REQUIRE(copy->inputs.size() == 1);
	CHECK(copy->inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(copy->inputs[0].usage == RgUsage::transferRead);
	REQUIRE(copy->outputs.size() == 1);
	CHECK(copy->outputs[0].attachment == std::string{kVfxOutName});
	CHECK(copy->outputs[0].usage == RgUsage::transferWrite);

	// ── vfx_sim（compute，bodyOwned）：写粒子池、读三张常驻表。
	const RgPassDesc* sim = findPass(graph, kVfxSimState);
	REQUIRE(sim != nullptr);
	CHECK(sim->kind == RgPassKind::compute);
	CHECK(sim->state == std::string{kVfxSimState});
	CHECK(sim->compute.dispatch == RgComputeDispatch::bodyOwned);
	CHECK(sim->compute.groups == std::array<uint32_t, 3>{0u, 0u, 0u});
	CHECK(sim->compute.sizeFrom.empty());
	REQUIRE(sim->outputs.size() == 1);
	CHECK(sim->outputs[0].attachment == std::string{kVfxParticlesBufferName});
	CHECK(sim->outputs[0].usage == RgUsage::storageWrite);
	REQUIRE(sim->inputs.size() == 3);
	for (std::string_view read : {kVfxSpawnBufferName, kVfxEmittersBufferName, kVfxLutBufferName})
		CHECK_MESSAGE(hasInput(*sim, read, RgUsage::storageRead), read);

	// ── vfx_draw（graphics）：vfx_out 图属 colorWrite（load/store）+ depth / 粒子 / emitter 读。
	const RgPassDesc* draw = findPass(graph, kVfxDrawState);
	REQUIRE(draw != nullptr);
	CHECK(draw->kind == RgPassKind::graphics);
	CHECK(draw->state == std::string{kVfxDrawState});
	CHECK(draw->drawSource.empty());  // graphics 不声明绘制段
	REQUIRE(draw->outputs.size() == 1);
	CHECK(draw->outputs[0].attachment == std::string{kVfxOutName});
	CHECK(draw->outputs[0].usage == RgUsage::colorWrite);
	CHECK(draw->outputs[0].loadOp == RgLoadOp::load);  // 叠在 vfx_copy 拷来的成片上
	CHECK(draw->outputs[0].storeOp == RgStoreOp::store);
	CHECK(hasInput(*draw, std::string{kDepthName}, RgUsage::sampleRead));
	CHECK(hasInput(*draw, kVfxParticlesBufferName, RgUsage::storageRead));
	CHECK(hasInput(*draw, kVfxEmittersBufferName, RgUsage::storageRead));
	REQUIRE(draw->inputs.size() == 3);

	// ── consumer 的旧色输入已 redirect 到 vfx_out（旧边消失，不是并存两条）。
	const RgPassDesc* consumer = findPass(graph, "tonemap");
	REQUIRE(consumer != nullptr);
	CHECK(hasInput(*consumer, kVfxOutName, RgUsage::sampleRead));
	CHECK_FALSE(hasInput(*consumer, std::string{kSceneHdrName}, RgUsage::sampleRead));

	// ── 可编译（buffer 名已由图侧注册）。
	registerVfxGraphResources();
	const auto compiled = compileRenderGraph(graph);
	REQUIRE_MESSAGE(compiled.has_value(), compiled.error().describe());
	// vfx_out 三处消费者（blit 写 / draw 写 / consumer 采样）各留了布局链条目：阳性锚点 =
	// 编译产物里真的出现这张附件的写计划（不是"编译通过了就算接线"）。
	size_t plans = 0;
	for (const auto& pass : compiled->passes) {
		for (const auto& color : pass.colors)
			if (compiled->attachments[color.slot].name == std::string{kVfxOutName})
				++plans;
		if (pass.blitTarget
			&& compiled->attachments[*pass.blitTarget].name == std::string{kVfxOutName})
			++plans;
	}
	CHECK(plans == 2);  // copy 是 blitTarget、draw 是 color；consumer 读不是写条目

	// ── 幂等：同一张已应用的图再跑 = 空 ops、不拒绝。
	const RgFeaturePlan second = planFn(graph, vfxInput());
	CHECK_MESSAGE(!second.refusal.refused(), second.refusal.message);
	CHECK(second.ops.empty());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：自定义 Lua 图兼容（没有 tonemap，自造 swapchain 消费者）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX plan：自定义 Lua 图（attachments/passes）也能落图并编译——锚的是 swapchain 色消费者不是 tonemap") {
	TempLua cfg("custom_graph", R"lua(
return {
  attachments = {
    { name = "swapchain", kind = "swapchain" },
    { name = "depth", kind = "depth" },
    { name = "scene_rt", kind = "offscreen", format = "rgba16_sfloat" },
  },
  passes = {
    { name = "scene", kind = "draw", state = "opaque", draws = "opaque",
      outputs = {
        { attachment = "scene_rt", usage = "colorWrite", load = "clear", store = "store" },
        { attachment = "depth", usage = "depthWrite", load = "clear", store = "store" },
      } },
    { name = "present", kind = "drawLight", state = "tonemap",
      outputs = {
        { attachment = "swapchain", usage = "colorWrite", load = "clear", store = "store" },
      },
      inputs = { { attachment = "scene_rt", usage = "sampleRead" } } },
  },
}
)lua");
	auto loaded = loadRenderGraphConfig(cfg.pathStr());
	REQUIRE_MESSAGE(loaded.has_value(),
		loaded.error().describe());
	const RgGraphDesc base = *loaded;

	// 正例基线先自证合法：不跑 plan 时这份自定义图本来就编译得过（拒绝面才有意义）。
	const auto baseCompiled = compileRenderGraph(base);
	REQUIRE_MESSAGE(baseCompiled.has_value(),
		baseCompiled.error().describe());

	auto provider = loadVfxProvider();
	const RgGraphDesc graph = applyVfxPlan(resolveVfx(*provider), base);

	// 锚点 = present；它读的旧色输入 scene_rt 被 redirect 到 vfx_out。
	const RgPassDesc* present = findPass(graph, "present");
	REQUIRE(present != nullptr);
	CHECK(hasInput(*present, kVfxOutName, RgUsage::sampleRead));
	CHECK_FALSE(hasInput(*present, "scene_rt", RgUsage::sampleRead));
	// copy 读的是自定义图的链头（scene_rt），不是内建图的 scene_hdr。
	const RgPassDesc* copy = findPass(graph, kVfxCopyPassName);
	REQUIRE(copy != nullptr);
	REQUIRE(copy->inputs.size() == 1);
	CHECK(copy->inputs[0].attachment == "scene_rt");

	registerVfxGraphResources();
	const auto compiled = compileRenderGraph(graph);
	REQUIRE_MESSAGE(compiled.has_value(), compiled.error().describe());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：拒绝面（结构化拒绝码 + 消息点名）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX plan 拒绝面：缺 swapchain 色消费者 = missingAnchor；缺 depth = missingRole") {
	auto provider = loadVfxProvider();
	const RgFeaturePlanFn planFn = resolveVfx(*provider);

	{  // 没有「写 swapchain 且读色附件」的消费者（只有一枚写 swapchain 的 pass）。
		const RgGraphDesc desc{
			.attachments = {swapchainAttachment()},
			.passes = {RgPassDesc{.name = "present", .kind = RgPassKind::drawLight,
				.state = std::string{kTonemapState},
				.outputs = {RgPassAttachment{.attachment = "swapchain",
					.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
					.storeOp = RgStoreOp::store}}}}};
		const auto baseline = compileRenderGraph(desc);  // 正例基线先自证合法
		REQUIRE_MESSAGE(baseline.has_value(),
			baseline.error().describe());
		const RgFeaturePlan plan = planFn(desc, vfxInput());
		CHECK(plan.refusal.code == RgRefusalCode::missingAnchor);
		CHECK_MESSAGE(plan.refusal.message.find("消费者") != std::string::npos,
			plan.refusal.message);
	}
	{  // 有 swapchain 色消费者，但没有 depth 附件。
		const RgGraphDesc desc{
			.attachments = {swapchainAttachment(),
				RgAttachmentDesc{.name = "scene_rt", .kind = RgAttachmentKind::offscreen,
					.format = std::string{kSceneHdrFormat}}},
			.passes = {
				RgPassDesc{.name = "scene", .state = "opaque", .drawSource = "opaque",
					.outputs = {RgPassAttachment{.attachment = "scene_rt",
						.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
						.storeOp = RgStoreOp::store}}},
				RgPassDesc{.name = "present", .kind = RgPassKind::drawLight,
					.state = std::string{kTonemapState},
					.outputs = {RgPassAttachment{.attachment = "swapchain",
						.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
						.storeOp = RgStoreOp::store}},
					.inputs = {RgPassAttachment{.attachment = "scene_rt",
						.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
						.storeOp = RgStoreOp::store}}}}};
		const auto baseline = compileRenderGraph(desc);
		REQUIRE_MESSAGE(baseline.has_value(),
			baseline.error().describe());
		const RgFeaturePlan plan = planFn(desc, vfxInput());
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK_MESSAGE(plan.refusal.message.find(std::string{kDepthName}) != std::string::npos,
			plan.refusal.message);
	}
	// 第三条「有消费者但 color_input 失败」不可达：swapchain_color_consumer 与 color_input
	// 共用 sampledColorName 判据 ⟹ 消费者定义成立时色输入必非空。不在测试里硬凑不可达形态。
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：目录次序（vfx.before = bloom；after = 后处理链上五枚）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX 目录次序：vfx 必在 bloom 之前（错误序 orderConflict 且不动图）；after 链申报完整") {
	RuntimeConfig runtime = legalBaseRuntime();
	runtime.vfx.enabled = true;
	runtime.bloom.enabled = true;
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
	const RgCapability capability = allCapabilities();
	const RgResolutionReport report = resolve(state, catalog, capability);
	REQUIRE_FALSE(report.selectionRefusal.refused());

	// 静态申报面（独立见证：期望值硬编码，不读被测目录）。
	const RgImplementationDesc* vfx = catalog.implementation("vfx");
	REQUIRE(vfx != nullptr);
	const auto hasAfter = [&](std::string_view id) {
		return std::ranges::find(vfx->after, std::string{id}) != vfx->after.end();
	};
	for (std::string_view earlier : {"aa.taa", "ssr", "ao_apply", "water"})
		CHECK_MESSAGE(hasAfter(earlier), earlier);
	// 阶段 1：FSR 纳图后排在 vfx 之后（读 vfx_out），关系由 aa.fsr.after 申报。
	CHECK(std::ranges::find(catalog.implementation("aa.fsr")->after, std::string{"vfx"})
		!= catalog.implementation("aa.fsr")->after.end());
	CHECK(std::ranges::find(vfx->before, std::string{"bloom"}) != vfx->before.end());
	CHECK(vfx->switchCost == RgSwitchCost::graph);

	auto provider = loadVfxProvider();

	{  // 正确序：先 vfx 后 bloom，两条都在 consumer 之前且 vfx 在前。
		RgGraphDesc desc = deferredRenderGraphDesc();
		const RgRefusal first = adoptFeature(desc, catalog, state, report, "vfx", {},
			provider.get());
		REQUIRE_MESSAGE(!first.refused(), first.message);
		const RgRefusal second = adoptFeature(desc, catalog, state, report, "bloom");
		REQUIRE_MESSAGE(!second.refused(), second.message);
		const size_t drawAt = passIndexOf(desc, kVfxDrawState);
		const size_t bloomAt = passIndexOf(desc, "bloom_prefilter");
		const size_t consumerAt = passIndexOf(desc, "tonemap");
		REQUIRE(drawAt != std::string_view::npos);
		REQUIRE(bloomAt != std::string_view::npos);
		REQUIRE(consumerAt != std::string_view::npos);
		CHECK(drawAt < bloomAt);
		CHECK(bloomAt < consumerAt);
	}
	{  // 错误序：先 bloom 后 vfx ⟹ 目录 before 边拒绝，且图不变。
		RgGraphDesc desc = deferredRenderGraphDesc();
		const RgRefusal bloomFirst = adoptFeature(desc, catalog, state, report, "bloom");
		REQUIRE_MESSAGE(!bloomFirst.refused(), bloomFirst.message);
		const size_t passesBefore = desc.passes.size();
		const RgRefusal vfxSecond = adoptFeature(desc, catalog, state, report, "vfx", {},
			provider.get());
		CHECK(vfxSecond.code == RgRefusalCode::orderConflict);
		CHECK(vfxSecond.feature == "vfx");
		CHECK(vfxSecond.anchor == "bloom");
		CHECK(desc.passes.size() == passesBefore);
		CHECK(passIndexOf(desc, kVfxDrawState) == std::string_view::npos);
	}
}

TEST_CASE("VFX 门映射：builtinIntent 把 runtime.vfx.enabled 种进正交特性（默认关）") {
	const auto featureOf = [](const RgGraphState& state) -> const RgFeatureState* {
		for (const auto& entry : state.orthogonal)
			if (entry.id == "vfx")
				return &entry;
		return nullptr;
	};
	{
		const RgGraphState state = builtinIntent(RuntimeConfig{}, ShadowConfig{});
		const RgFeatureState* vfx = featureOf(state);
		REQUIRE(vfx != nullptr);
		CHECK_FALSE(vfx->enabled);
	}
	{
		RuntimeConfig runtime;
		runtime.vfx.enabled = true;
		const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
		const RgFeatureState* vfx = featureOf(state);
		REQUIRE(vfx != nullptr);
		CHECK(vfx->enabled);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：buffer 字节契约（容量 × 生成 sizeof，不手抄字节数）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX buffer 契约：字节 = 容量常量 × 生成 sizeof；注册后按名可查且 > 0") {
	CHECK(vfxParticlesBufferBytes()
		== vk::DeviceSize{kVfxMaxParticles} * sizeof(VfxParticle));
	CHECK(vfxSpawnBufferBytes()
		== vk::DeviceSize{kVfxMaxSpawnCommands} * sizeof(VfxSpawnCommand));
	CHECK(vfxEmittersBufferBytes()
		== vk::DeviceSize{kVfxMaxEmitters} * sizeof(VfxEmitterGpu));
	CHECK(vfxLutBufferBytes() == vk::DeviceSize{kVfxLutMaxKeys} * sizeof(VfxLutKey));
	CHECK(kVfxLutMaxKeys == kVfxMaxEmitters * kVfxLutChannels * kVfxLutSamples);

	registerVfxGraphResources();
	for (std::string_view name : {kVfxParticlesBufferName, kVfxSpawnBufferName,
			kVfxEmittersBufferName, kVfxLutBufferName}) {
		INFO(name);
		const auto bytes = bufferAttachmentBytes(name);
		REQUIRE(bytes.has_value());
		CHECK(*bytes > 0);
	}
	CHECK(bufferAttachmentBytes(kVfxParticlesBufferName) == vfxParticlesBufferBytes());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：多 feature provider（water + vfx 同 provider）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX plan：同一 LuaPlanProvider 装 water + vfx，两枚 plan 依目录序落在同一张图上") {
	// 生产 main_graph 的装载形态是「一个 provider 多台 host」；本用例用两份**真脚本**复现它，
	// 并验证 vfx 的链头解析：water 先落（vfx.after 含 water），vfx_copy 拷的就是 water_out。
	LuaPlanProvider provider;
	std::string error;
	REQUIRE_MESSAGE(provider.load("water", waterPlanPath(), error), error);
	REQUIRE_MESSAGE(provider.load("vfx", vfxPlanPath(), error), error);
	CHECK(static_cast<bool>(provider.resolve("water")));
	CHECK(static_cast<bool>(provider.resolve("vfx")));
	CHECK_FALSE(static_cast<bool>(provider.resolve("nope")));

	RgGraphDesc desc = deferredRenderGraphDesc();
	const RgFeaturePlan waterPlan = provider.resolve("water")(desc, RgPlanInput{});
	REQUIRE_MESSAGE(!waterPlan.refusal.refused(), waterPlan.refusal.message);
	const RgRefusal waterApplied = applyFeaturePlan(desc, waterPlan);
	REQUIRE_MESSAGE(!waterApplied.refused(), waterApplied.message);

	const RgFeaturePlan vfxPlan = provider.resolve("vfx")(desc, vfxInput());
	REQUIRE_MESSAGE(!vfxPlan.refusal.refused(), vfxPlan.refusal.message);
	const RgRefusal vfxApplied = applyFeaturePlan(desc, vfxPlan);
	REQUIRE_MESSAGE(!vfxApplied.refused(), vfxApplied.message);

	// 链头 = water_out（不是固定 scene_hdr）。
	const RgPassDesc* copy = findPass(desc, kVfxCopyPassName);
	REQUIRE(copy != nullptr);
	REQUIRE(copy->inputs.size() == 1);
	CHECK(copy->inputs[0].attachment == std::string{kWaterOutName});
	// 线性序：water → vfx_copy → vfx_sim → vfx_draw → tonemap。
	const size_t waterAt = passIndexOf(desc, std::string{kWaterState});
	const size_t copyAt = passIndexOf(desc, kVfxCopyPassName);
	const size_t drawAt = passIndexOf(desc, kVfxDrawState);
	const size_t consumerAt = passIndexOf(desc, "tonemap");
	REQUIRE(waterAt != std::string_view::npos);
	REQUIRE(copyAt != std::string_view::npos);
	REQUIRE(drawAt != std::string_view::npos);
	REQUIRE(consumerAt != std::string_view::npos);
	CHECK(waterAt < copyAt);
	CHECK(copyAt < drawAt);
	CHECK(drawAt < consumerAt);

	registerVfxGraphResources();
	const auto compiled = compileRenderGraph(desc);
	REQUIRE_MESSAGE(compiled.has_value(), compiled.error().describe());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 7：组合装配（catalog 驱动 + 真 Lua provider）——P2 的「TAA 顺序 / FSR 色输入 / bloom 次序」
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("VFX 组合装配：aa=taa 时 vfx 在 TAA 之后且不碰 taa_hist；aa=fsr 时 FSR 色输入 = vfx_out；bloom 在 vfx 之后") {
	// 被测 = assembleGraph 的整条装配（catalog 解析 → plan 落图 → 变体选择），不是 plan 的形状
	// golden（组 1 已管）。组合判据的理由：vfx 的插入点由目录 after/before 与链头解析共同决定，
	// 单看 plan 或单看目录都证明不了「TAA 之后、bloom 之前」。
	auto provider = std::make_shared<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(provider->load("vfx", vfxPlanPath(), error), error);
	// aa=fsr 子例：aa.fsr 生产 owner 是 Lua（阶段 3A），这里装真生产脚本（不手写假 plan）。
	REQUIRE_MESSAGE(provider->load("aa.fsr", upscaleOwnPlanPath(), error), error);
	const auto assemble = [&](const RuntimeConfig& runtime) {
		const RgGraphAssemblyContext context{.baseDesc = deferredRenderGraphDesc(),
			.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
			.runtime = runtime, .shadow = ShadowConfig{}, .diagnosticsPicking = false,
			.planProvider = provider};
		return assembleGraph(context, builtinIntent(runtime, ShadowConfig{}), false, {});
	};

	SUBCASE("aa=taa + vfx：taa → vfx_copy → vfx_sim → vfx_draw → tonemap → taa_commit；tonemap 条目 = tonemap_vfx") {
		RuntimeConfig runtime = legalBaseRuntime();
		runtime.aa = AaMode::taa;
		runtime.vfx.enabled = true;
		auto assembled = assemble(runtime);
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const auto& a = *assembled;
		CHECK(a.taaDecorated);

		const size_t taaAt = passIndexOf(a.desc, std::string{kTaaPassName});
		const size_t copyAt = passIndexOf(a.desc, kVfxCopyPassName);
		const size_t simAt = passIndexOf(a.desc, std::string{kVfxSimState});
		const size_t drawAt = passIndexOf(a.desc, std::string{kVfxDrawState});
		const size_t tonemapAt = passIndexOf(a.desc, "tonemap");
		const size_t commitAt = passIndexOf(a.desc, std::string{kTaaCommitPassName});
		REQUIRE(taaAt != std::string_view::npos);
		REQUIRE(copyAt != std::string_view::npos);
		REQUIRE(simAt != std::string_view::npos);
		REQUIRE(drawAt != std::string_view::npos);
		REQUIRE(tonemapAt != std::string_view::npos);
		REQUIRE(commitAt != std::string_view::npos);
		CHECK(taaAt < copyAt);
		CHECK(copyAt < simAt);
		CHECK(simAt < drawAt);
		CHECK(drawAt < tonemapAt);
		CHECK(tonemapAt < commitAt);

		// tonemap 的色输入 = vfx_out（图侧），条目 = tonemap_vfx（描述符侧）。
		const RgPassDesc* tonemap = findPass(a.desc, "tonemap");
		REQUIRE(tonemap != nullptr);
		CHECK(tonemap->entryState == "tonemap_vfx");
		CHECK(hasInput(*tonemap, kVfxOutName, RgUsage::sampleRead));

		// vfx_copy 拷的是 TAA 的输出（不是历史、不是 scene_hdr）。
		const RgPassDesc* copy = findPass(a.desc, kVfxCopyPassName);
		REQUIRE(copy != nullptr);
		CHECK(hasInput(*copy, kTaaOutName, RgUsage::transferRead));
		CHECK_FALSE(hasInput(*copy, kTaaHistName, RgUsage::transferRead));
		CHECK_FALSE(hasInput(*copy, kSceneHdrName, RgUsage::transferRead));

		// 无残影的**结构**判据：vfx 三枚 pass 对 taa_hist 零读零写（历史只由 taa_commit
		// 从 taa_out 整幅拷回）。图像侧判据（帧差分/能量）在 P2 真机验收里，两边互补。
		for (std::string_view name : {kVfxCopyPassName, std::string_view{kVfxSimState},
				std::string_view{kVfxDrawState}}) {
			INFO(name);
			const RgPassDesc* pass = findPass(a.desc, name);
			REQUIRE(pass != nullptr);
			for (const auto& in : pass->inputs)
				CHECK(in.attachment != std::string{kTaaHistName});
			for (const auto& out : pass->outputs)
				CHECK(out.attachment != std::string{kTaaHistName});
		}
		const RgPassDesc* commit = findPass(a.desc, std::string{kTaaCommitPassName});
		REQUIRE(commit != nullptr);
		CHECK(hasInput(*commit, kTaaOutName, RgUsage::transferRead));
		REQUIRE(commit->outputs.size() == 1);
		CHECK(commit->outputs[0].attachment == std::string{kTaaHistName});
	}

	SUBCASE("aa=fsr + vfx：upscale 读 vfx_out，tonemap 读 upscale_out，走基础条目") {
		RuntimeConfig runtime = legalBaseRuntime();
		runtime.aa = AaMode::fsr;
		runtime.velocityField = true;
		runtime.vfx.enabled = true;
		auto assembled = assemble(runtime);
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const auto& a = *assembled;
		CHECK(a.aoApplyDecorated);

		const RgPassDesc* tonemap = findPass(a.desc, "tonemap");
		const RgPassDesc* upscale = findPass(a.desc, kUpscalePrepareInputsState);
		REQUIRE(tonemap != nullptr);
		REQUIRE(upscale != nullptr);
		CHECK(tonemap->entryState.empty());  // FSR 截色链：基础条目 = upscale_out 槽
		CHECK(hasInput(*tonemap, kUpscaleOutName, RgUsage::sampleRead));
		// 上采样首 pass 读链头 = vfx_out（不是它下面的 ao_applied/scene_hdr）。
		CHECK(hasInput(*upscale, kVfxOutName, RgUsage::sampleRead));
		CHECK(passIndexOf(a.desc, std::string{kVfxDrawState})
			< passIndexOf(a.desc, kUpscalePrepareInputsState));
		CHECK(passIndexOf(a.desc, kUpscalePrepareInputsState)
			< passIndexOf(a.desc, "tonemap"));
		CHECK(passIndexOf(a.desc, kUpscaleRcasState) < passIndexOf(a.desc, "tonemap"));
		// 图事实查询面仍给出 FSR 色输入 = vfx_out（节点体按它解析输入名）。
		const RgFsrInputs inputs = graphFsrInputs(a.graph.attachments);
		REQUIRE(inputs.color.has_value());
		CHECK(a.graph.attachments[static_cast<size_t>(inputs.color->slot)].name
			== std::string{kVfxOutName});
		CHECK_FALSE(inputs.color->baseSpace);
		REQUIRE(inputs.depth.has_value());
		REQUIRE(inputs.velocity.has_value());
		CHECK(inputs.complete());
	}

	SUBCASE("bloom + vfx：vfx 三枚 → bloom 四段 → tonemap；tonemap 条目 = tonemap_bloom") {
		RuntimeConfig runtime = legalBaseRuntime();
		runtime.bloom.enabled = true;
		runtime.vfx.enabled = true;
		auto assembled = assemble(runtime);
		REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
		const auto& a = *assembled;
		CHECK(a.bloomDecorated);

		const size_t drawAt = passIndexOf(a.desc, std::string{kVfxDrawState});
		const size_t prefilterAt = passIndexOf(a.desc, std::string{kBloomPrefilterState});
		const size_t applyAt = passIndexOf(a.desc, std::string{kBloomApplyState});
		const size_t tonemapAt = passIndexOf(a.desc, "tonemap");
		REQUIRE(drawAt != std::string_view::npos);
		REQUIRE(prefilterAt != std::string_view::npos);
		REQUIRE(applyAt != std::string_view::npos);
		REQUIRE(tonemapAt != std::string_view::npos);
		CHECK(drawAt < prefilterAt);
		CHECK(applyAt < tonemapAt);
		// bloom 的色输入 = vfx 之后的链头（vfx_out），tonemap 再读 bloom_out。
		const RgPassDesc* apply = findPass(a.desc, std::string{kBloomApplyState});
		REQUIRE(apply != nullptr);
		CHECK(hasInput(*apply, kVfxOutName, RgUsage::sampleRead));
		const RgPassDesc* tonemap = findPass(a.desc, "tonemap");
		REQUIRE(tonemap != nullptr);
		CHECK(tonemap->entryState == "tonemap_bloom");
	}
}

}  // namespace Knodax
