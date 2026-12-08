module;
/**
 * test_render_graph_assembly —— S5a 第一刀：启动期图组装搬家（纯 CPU，无设备）
 *
 * 被测 = rgl/scene/render_graph_assembly.cppm + :impl 的 `assembleGraph`。
 * 判据（全部不碰 registry / 设备 / 窗口）：
 *   ① 默认配置：reserved 附件在、light/tonemap/shadow pass 在、provenance 无 unknown、
 *      deferredMode=true、applied 含预期实现；
 *   ② aa=taa / ssr / aa=fsr 三组：槽解析、落图 pass、对应附件；
 *   ③ includeMeshletCull=false/true：早图/终图 cull pass 差异；
 *   ④ 同输入两次组装的名字序列逐项相同（确定性）。
 */
#include <doctest/doctest.h>
export module test_render_graph_assembly;

import rlstd;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import runtime_config;
import shadow_config;
import pass_vocabulary;       // 两张 buffer 附件的契约名（注册表入口由 render_graph 导出）

namespace RGL {
namespace {

/** 所有能力都可用（测试不读设备）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/**
 * 默认 RuntimeConfig 的 restir/nrd 门是开的，而默认 rtgi.enabled=false —— 那是一组非法
 * 组合（正交项要 gi.realtime）。造合法无 RTGI 图要显式关掉它们（同 feature-compiler 夹具）。
 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestir = false;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiNrdShape = false;
	runtime.rtgiNrdSplitTail = false;
	runtime.rtgiSkyNee = false;
	return runtime;
}

RgGraphAssemblyContext makeContext(const RuntimeConfig& runtime, const ShadowConfig& shadow,
	bool diagnosticsPicking = false) {
	return RgGraphAssemblyContext{.baseDesc = deferredRenderGraphDesc(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = runtime, .shadow = shadow, .diagnosticsPicking = diagnosticsPicking};
}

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

TEST_CASE("S5a assembly：aa=fsr 走外部实现 + ao_apply") {
	RuntimeConfig runtime = baseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.velocityField = true;  // aa.fsr 蕴含 velocity（测试里 deriveVelocityField 不跑）
	const auto context = makeContext(runtime, ShadowConfig{});
	auto assembled = assembleGraph(context, makeState(context), false, {});
	REQUIRE(assembled.has_value());
	const auto& a = *assembled;
	CHECK(implementationFor(a.resolution, "aa") == "aa.fsr");
	CHECK_FALSE(a.taaDecorated);
	CHECK(a.aoApplyDecorated);
	CHECK(hasPass(a.desc, "ao_apply"));
	// FSR 只截色链：tonemap 仍用基础 state / 空 entryState。
	const auto tonemap = std::ranges::find_if(a.desc.passes,
		[](const RgPassDesc& p) { return p.name == "tonemap"; });
	REQUIRE(tonemap != a.desc.passes.end());
	CHECK(tonemap->state == "tonemap");
	CHECK(tonemap->entryState.empty());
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

}  // namespace RGL
