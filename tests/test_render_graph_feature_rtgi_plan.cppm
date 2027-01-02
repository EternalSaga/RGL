module;
/**
 * test_render_graph_feature_rtgi_plan —— RTGI plan/ops 的判据（T2 起只有 plan，桥已删）
 *
 * 被测 = kdx/scene/render_graph/render_graph_feature_compiler_plans_rtgi.cppm（编排）+ 三个形状分区：
 *   ① `planRtgiTrace`（显式 ops，T1 起）的 plan-only 形状 golden：op 计数 / 附件份数 /
 *      PASS 顺序 / 关键边 / commit 表 / 消费者边，覆盖 spatial × denoiseShape × denoiseSplitTail
 *      代表组合 + 重放；
 *   ② `adoptFeature` / `compileFeatures(skip={"gi.realtime"})` 的真实生效口径 + A→B→A；
 *   ③ `planRtgiDi` 的 plan-only 形状 golden（旧 `decorateRtgiDiPass` 已随 D1b 删除，2026-12-09）。
 *
 * 纯 CPU：不建 VkDevice，不启动引擎。变异红线：把 plan 的任一 op 漏发、锚点选错、
 * 或把 planRtgiTrace 的门读错，本文件对应的 op 计数 / 图事实 golden 必红（不是只看 pass 数）。
 * 历史：通用桥 `diffPlans` 与旧 `decorateRtgiTracePass` 已随 T2（2026-12-09）删除；那条桥当年
 * 靠「旧装饰器 vs plan 逐字段等价」防漂，今天 plan-only golden 是唯一判据（等价两边都错的形态
 * 由 golden 的逐项计数接住）。
 */
#include <doctest/doctest.h>
export module test_render_graph_feature_rtgi_plan;

import kdxstd;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import pass_vocabulary;
import runtime_config;
import shadow_config;

namespace Knodax {
namespace {

/** 与 main:graph 同形的 base（deferred + 无条件 shadow）。 */
RgGraphDesc baseGraph() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
	return desc;
}

/** 所有能力都可用（fixture 用；与特性编译器测试同口径）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 测试夹具：目录 + 意图 + 能力 + 解析报告。 */
struct Fixture {
	RgFeatureCatalog catalog;
	RgGraphState state;
	RgCapability capability;
	RgResolutionReport resolution;
};

/** 按配置造夹具（builtinIntent 会把五个门写进正交状态）。 */
Fixture makeFixture(const RuntimeConfig& runtime, const ShadowConfig& shadow) {
	Fixture fixture;
	fixture.catalog = builtinFeatureCatalog();
	fixture.state = builtinIntent(runtime, shadow);
	fixture.capability = allCapabilities();
	fixture.resolution = resolve(fixture.state, fixture.catalog, fixture.capability);
	return fixture;
}

/**
 * 直接喂给 planRtgiTrace 的输入（门名单手工给定，独立于 builtinIntent 的映射）。
 * 🔴 span 不拥有内存：storage 由调用方持有且必须活过 `planRtgiTrace` 那次调用。
 */
RgPlanInput gateInput(std::initializer_list<std::string_view> gates,
	std::vector<std::string>& storage) {
	storage.clear();
	for (const auto gate : gates)
		storage.push_back(std::string{gate});
	return RgPlanInput{.params = {}, .activeFeatures = storage};
}

/** 附件逐字段相等（清单 = 主接口 `:model` 的 `visitAttachmentFields`，含 `reserved`）。
 *  此前这里是七格手抄（`reserved` 缺席 ⟹ 等价用例对它假绿）；与另一份测试同步收口。 */
void checkSameAttachment(const RgAttachmentDesc& a, const RgAttachmentDesc& b, size_t i) {
	visitAttachmentFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "attachment[" << i << "] " << field);
		});
}

/** pass 内一条引用逐字段相等（清单 = `visitPassAttachmentFields`）。 */
void checkSameRef(const RgPassAttachment& a, const RgPassAttachment& b,
	const char* list, size_t i) {
	visitPassAttachmentFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, list << "[" << i << "] " << field);
		});
}

/** pass 逐字段相等（标量清单 = `visitPassFields`；容器两层由本函数自己循环）。 */
void checkSamePass(const RgPassDesc& a, const RgPassDesc& b, size_t i) {
	visitPassFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "pass[" << i << "] " << field);
		});
	REQUIRE_MESSAGE(a.outputs.size() == b.outputs.size(), "pass[" << i << "] outputs size");
	for (size_t j = 0; j < a.outputs.size(); ++j)
		checkSameRef(a.outputs[j], b.outputs[j], "outputs", j);
	REQUIRE_MESSAGE(a.inputs.size() == b.inputs.size(), "pass[" << i << "] inputs size");
	for (size_t j = 0; j < a.inputs.size(); ++j)
		checkSameRef(a.inputs[j], b.inputs[j], "inputs", j);
}

/** 图逐字段相等（迁移等价判据；pass 序也算）。 */
void checkSameGraph(const RgGraphDesc& expected, const RgGraphDesc& actual) {
	REQUIRE(expected.attachments.size() == actual.attachments.size());
	for (size_t i = 0; i < expected.attachments.size(); ++i)
		checkSameAttachment(expected.attachments[i], actual.attachments[i], i);
	REQUIRE(expected.passes.size() == actual.passes.size());
	for (size_t i = 0; i < expected.passes.size(); ++i)
		checkSamePass(expected.passes[i], actual.passes[i], i);
}

/** 按名字找 pass 下标（测试锚点前置守卫：找不到 = 0 例假绿）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

/**
 * 落 DI 的显式 plan（D1b：旧 `decorateRtgiDiPass` 已删；门名单手工给定，不经目录）。
 * `previousTlas` = `rtgi.dynamic_tlas` 是否生效（决定 prev ring 附件与 temporal 读边）。
 */
RgRefusal applyRtgiDiPlan(RgGraphDesc& desc, bool previousTlas = false) {
	std::vector<std::string> gates;
	if (previousTlas)
		gates.emplace_back("rtgi.dynamic_tlas");
	return applyFeaturePlan(desc,
		planRtgiDi(desc, RgPlanInput{.params = {}, .activeFeatures = gates}));
}

/** `passName` 里引用 `attachment` 且 usage 匹配的输入条数（pass 缺失 = 0，由调用方先断言存在）。 */
size_t inputCount(const RgGraphDesc& graph, std::string_view passName,
	std::string_view attachment, RgUsage usage) {
	const size_t idx = passIndex(graph, passName);
	if (idx >= graph.passes.size())
		return 0;
	return std::ranges::count_if(graph.passes[idx].inputs,
		[&](const RgPassAttachment& in) {
			return in.attachment == attachment && in.usage == usage;
		});
}

/** trace 的门组合 → 手工 activeFeatures（独立于 builtinIntent 的映射）。 */
std::vector<std::string> traceGateNames(bool spatial, bool denoiseShape, bool denoiseSplitTail) {
	std::vector<std::string> gates;
	if (spatial)
		gates.emplace_back("rtgi.restir_spatial");
	if (denoiseShape)
		gates.emplace_back("rtgi.denoise_shape");
	if (denoiseSplitTail)
		gates.emplace_back("rtgi.denoise_split_tail");
	return gates;
}

/**
 * 落 trace 的显式 plan（T2：旧 `decorateRtgiTracePass` 已删；门名单手工给定，不经目录）。
 */
RgRefusal applyRtgiTracePlan(RgGraphDesc& desc, bool spatial, bool denoiseShape,
	bool denoiseSplitTail = false) {
	return applyFeaturePlan(desc, planRtgiTrace(desc,
		RgPlanInput{.params = {}, .activeFeatures = traceGateNames(spatial, denoiseShape, denoiseSplitTail)}));
}

/**
 * DI 落图后的形状 golden（D1b：旧 `decorateRtgiDiPass` 已删，不再有 legacy 半边可对拍）。
 * 覆盖：附件名字与份数、四条 pass 顺序、灯 buffer / scene_tlas / prev ring 读边、commit 表、
 * 消费者边。门矩阵里 DI 只认 `rtgi.dynamic_tlas`。
 */
void checkDiGraphFacts(const RgGraphDesc& graph, bool previousTlas) {
	CAPTURE(previousTlas);
	const auto attachmentCount = [&](std::string_view name) {
		return std::ranges::count_if(graph.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == name; });
	};
	for (const auto name : {kRtgiDiRes0Name, kRtgiDiRes1Name, kRtgiDiTmpRes0Name,
	         kRtgiDiTmpRes1Name, kRtgiDiSpatialRes0Name, kRtgiDiSpatialRes1Name,
	         kRtgiDiShadeRes0Name, kRtgiDiShadeRes1Name, kRtgiDiSurf0Name, kRtgiDiSurf1Name,
	         kRtgiDiSurf2Name, kRtgiDiSurf3Name, kRtgiDiHistRes0Name, kRtgiDiHistRes1Name,
	         kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name, kRtgiDiSurfHist2Name,
	         kRtgiDiSurfHist3Name, kRtgiDiOutName, kRtgiDiOutHistName})
		CHECK_MESSAGE(attachmentCount(name) == 1, "DI 附件份数：" << name);
	CHECK(attachmentCount(kDiLightBufferResourceName) == 1);
	CHECK(attachmentCount(kSceneTlasResourceName) == 1);  // 幂等：trace 先落也只有 1 份
	CHECK(attachmentCount(kSceneTlasPrevResourceName) == (previousTlas ? 1 : 0));

	// 四条 pass 严格按 initial → temporal → spatial → final，且都在 light 之前。
	const size_t lightIdx = passIndex(graph, "light");
	REQUIRE(lightIdx < graph.passes.size());
	size_t previousIdx = 0;
	for (const auto pass : {kRtgiDiInitialPassName, kRtgiDiTemporalPassName,
	         kRtgiDiSpatialPassName, kRtgiDiFinalPassName}) {
		const size_t idx = passIndex(graph, pass);
		REQUIRE_MESSAGE(idx < graph.passes.size(), "DI pass 没落图：" << pass);
		CHECK(idx < lightIdx);
		CHECK(previousIdx < idx);
		previousIdx = idx;
	}
	const size_t finalIdx = passIndex(graph, kRtgiDiFinalPassName);

	// 读边：四条 pass 各一条灯 buffer storageRead；initial/spatial/final 各一条 scene_tlas
	// asRead；temporal 追 prev ring（只在 dynamic_tlas 档），从不读主 TLAS。
	for (const auto pass : {kRtgiDiInitialPassName, kRtgiDiTemporalPassName,
	         kRtgiDiSpatialPassName, kRtgiDiFinalPassName})
		CHECK_MESSAGE(inputCount(graph, pass, kDiLightBufferResourceName,
						  RgUsage::storageRead) == 1, "DI pass 少了灯 buffer 读边：" << pass);
	for (const auto pass : {kRtgiDiInitialPassName, kRtgiDiSpatialPassName,
	         kRtgiDiFinalPassName})
		CHECK_MESSAGE(inputCount(graph, pass, kSceneTlasResourceName, RgUsage::asRead) == 1,
			"DI pass 少了 scene_tlas asRead：" << pass);
	CHECK(inputCount(graph, kRtgiDiTemporalPassName, kSceneTlasResourceName,
			  RgUsage::asRead) == 0);
	CHECK(inputCount(graph, kRtgiDiTemporalPassName, kSceneTlasPrevResourceName,
			  RgUsage::asRead) == (previousTlas ? 1 : 0));

	// commit 表：五条 blit 在 final 之后，源/目标 = kRtgiDiCommits（顺序 = 表序）。
	for (const auto& commit : kRtgiDiCommits) {
		const size_t idx = passIndex(graph, commit.passName);
		REQUIRE_MESSAGE(idx < graph.passes.size(), "commit 没落图：" << commit.passName);
		CHECK(idx > finalIdx);
		const auto& blit = graph.passes[idx];
		CHECK(blit.kind == RgPassKind::blit);
		REQUIRE(blit.inputs.size() == 1);
		REQUIRE(blit.outputs.size() == 1);
		CHECK(blit.inputs[0].attachment == std::string{commit.source});
		CHECK(blit.inputs[0].usage == RgUsage::transferRead);
		CHECK(blit.outputs[0].attachment == std::string{commit.destination});
		CHECK(blit.outputs[0].usage == RgUsage::transferWrite);
	}

	// 消费者边：light 末尾 rtgi_di_out 的 sampleRead。
	const auto& light = graph.passes[lightIdx];
	REQUIRE_FALSE(light.inputs.empty());
	CHECK(light.inputs.back().attachment == std::string{kRtgiDiOutName});
	CHECK(light.inputs.back().usage == RgUsage::sampleRead);
}

/**
 * DI plan 的形状 golden（D1b）：op 计数 + 落图后的整图事实。
 * 起点 = base / base + trace（trace 仍由旧装饰器落，它是 trace 半边的 oracle）。
 */
void checkDiPlanShape(bool previousTlas, bool afterTrace) {
	CAPTURE(previousTlas);
	CAPTURE(afterTrace);
	RgGraphDesc start = baseGraph();
	if (afterTrace)
		REQUIRE_FALSE(applyRtgiTracePlan(start, /*spatial=*/false, /*denoiseShape=*/false,
			/*denoiseSplitTail=*/false).refused());
	std::vector<std::string> gates;
	if (previousTlas)
		gates.emplace_back("rtgi.dynamic_tlas");
	const RgFeaturePlan plan
		= planRtgiDi(start, RgPlanInput{.params = {}, .activeFeatures = gates});
	REQUIRE_FALSE(plan.refusal.refused());
	const auto count = [&](RgEditOpKind kind) {
		return std::ranges::count_if(plan.ops,
			[&](const RgEditOp& op) { return op.kind == kind; });
	};
	CHECK(count(RgEditOpKind::insertPassBefore) == 4);
	CHECK(count(RgEditOpKind::appendPass) == 7);    // 七条帧末 commit
	CHECK(count(RgEditOpKind::appendInput) == 1);   // light 的 rtgi_di_out 消费者边
	CHECK(count(RgEditOpKind::patchStoreOp) == 1);  // depth 借用补 store
	// 20 张 DI 图属附件恒发；scene_tlas 只有 base 起点发；prev ring 只随门；灯 buffer 恒发。
	const long expectedAttachments = 20 + (afterTrace ? 0 : 1) + (previousTlas ? 1 : 0) + 1;
	CHECK(count(RgEditOpKind::appendAttachment) == expectedAttachments);

	RgGraphDesc planned = start;
	REQUIRE_FALSE(applyFeaturePlan(planned, plan).refused());
	CHECK(planned.attachments.size()
		== start.attachments.size() + static_cast<size_t>(expectedAttachments));
	checkDiGraphFacts(planned, previousTlas);
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：planRtgiTrace 与旧装饰器逐字段等价（形状不变是 S3a 的硬判据）
// ═══════════════════════════════════════════════════════════════════════════


// ── plan-only 形状 golden（防"等价两边都错"的假绿）────────────────────────────────

/** plan 里某种 op 的条数。 */
size_t opCount(const RgFeaturePlan& plan, RgEditOpKind kind) {
	return static_cast<size_t>(std::ranges::count_if(plan.ops,
		[&](const RgEditOp& op) { return op.kind == kind; }));
}

/** plan 里 kind + pass 名命中的第一条 op（找不到 = nullptr）。 */
const RgEditOp* findPassOp(const RgFeaturePlan& plan, RgEditOpKind kind,
	std::string_view passName) {
	const auto it = std::ranges::find_if(plan.ops, [&](const RgEditOp& op) {
		return op.kind == kind && op.pass.name == passName;
	});
	return it == plan.ops.end() ? nullptr : &*it;
}

/** 一条 pass 描述里引用 attachment 且 usage 匹配的输入条数。 */
size_t inputCountOf(const RgPassDesc& pass, std::string_view attachment, RgUsage usage) {
	return static_cast<size_t>(std::ranges::count_if(pass.inputs,
		[&](const RgPassAttachment& in) {
			return in.attachment == std::string{attachment} && in.usage == usage;
		}));
}

/** plan 里有没有这枚附件 op。 */
bool hasAttachmentOp(const RgFeaturePlan& plan, std::string_view name) {
	return std::ranges::any_of(plan.ops, [&](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{name};
	});
}

/**
 * trace plan 落图后的图事实 golden（plan-only；op 计数在 `checkTracePlanShape`，
 * 这里单独成函数以便 adopt / compileFeatures 入口测试复用）。
 * 覆盖：pass 顺序全序、AS 读边、commit 表、消费者边、去噪 commit。
 */
void checkTraceGraphFacts(const RgGraphDesc& graph, bool spatial, bool denoiseShape) {
	std::vector<std::string_view> order{kRestirInitPassName, kRestirTemporalPassName};
	if (spatial)
		order.push_back(kRestirSpatialPassName);
	order.push_back(kRestirResolvePassName);
	if (denoiseShape) {
		order.push_back(kRtgiDenoisePackPassName);
		order.push_back(kRtgiDenoiseTemporalPassName);
	}
	for (const auto& stage : kRtgiAtrousStages)
		order.push_back(stage.passName);
	if (denoiseShape)
		order.push_back(kRtgiDenoiseUnpackPassName);
	order.push_back(kRtgiUpsamplePassName);
	size_t previousIdx = 0;
	for (const auto name : order) {
		const size_t idx = passIndex(graph, name);
		REQUIRE_MESSAGE(idx < graph.passes.size(), "pass 没落图：" << name);
		CHECK(previousIdx < idx);
		previousIdx = idx;
	}
	const size_t lightIdx = passIndex(graph, "light");
	REQUIRE(lightIdx < graph.passes.size());
	CHECK(previousIdx < lightIdx);

	CHECK(inputCount(graph, kRestirInitPassName, kSceneTlasResourceName, RgUsage::asRead) == 1);
	CHECK(inputCount(graph, kRestirResolvePassName, kSceneTlasResourceName,
			  RgUsage::asRead) == 1);
	CHECK(inputCount(graph, kRestirTemporalPassName, kSceneTlasResourceName,
			  RgUsage::asRead) == 0);
	CHECK(inputCount(graph, kRestirSpatialPassName, kSceneTlasResourceName, RgUsage::asRead)
		== (spatial ? 1 : 0));

	for (const auto& commit : restirCommits(spatial)) {
		const size_t idx = passIndex(graph, commit.passName);
		REQUIRE_MESSAGE(idx < graph.passes.size(), "ReSTIR commit 没落图：" << commit.passName);
		REQUIRE(graph.passes[idx].inputs.size() == 1);
		REQUIRE(graph.passes[idx].outputs.size() == 1);
		CHECK(graph.passes[idx].inputs[0].attachment == std::string{commit.source});
		CHECK(graph.passes[idx].outputs[0].attachment == std::string{commit.destination});
	}
	// 五条去噪 commit：只在尾开时落图；第一条源 = à-trous 递归轮输出。
	for (const auto name : {kRtgiDenoiseCommitPassName, kRtgiDenoiseCommit2PassName,
	         kRtgiDenoiseCommitLenPassName, kRtgiDenoiseCommitFastPassName,
	         kRtgiDenoiseCommitGuides1PassName}) {
		const size_t idx = passIndex(graph, name);
		CHECK_MESSAGE((idx < graph.passes.size()) == denoiseShape, "去噪 commit 落图档错了：" << name);
	}
	if (denoiseShape) {
		const size_t idx = passIndex(graph, kRtgiDenoiseCommitPassName);
		REQUIRE(idx < graph.passes.size());
		CHECK(graph.passes[idx].inputs[0].attachment == std::string{rtgiDenoiseRecursionOutName()});
		CHECK(graph.passes[idx].outputs[0].attachment == std::string{kRtgiDenoiseHistName});
	}

	// 消费者边：light / transparent 各恰一条 diffuse_full。
	for (const auto state : {kDeferredLightState, std::string_view{"transparent"}}) {
		const auto it = std::ranges::find_if(graph.passes,
			[&](const RgPassDesc& p) { return p.state == state; });
		REQUIRE_MESSAGE(it != graph.passes.end(), "消费者 pass 不在图里：" << state);
		CHECK_MESSAGE(inputCountOf(*it, kRtgiDiffuseFullName, RgUsage::sampleRead) == 1,
			"消费者缺 diffuse_full 读边：" << state);
	}
}

/**
 * trace plan 的 op 计数 + 落图后的关键事实（plan-only；与等价矩阵互补：
 * 等价只证"两侧同形"，证不了"两侧同错"）。
 * 四档代表组合各有一条调用：无尾 / 去噪尾 / spatial / split_tail。
 */
void checkTracePlanShape(bool spatial, bool denoiseShape, bool denoiseSplitTail, bool afterDi = false) {
	CAPTURE(spatial);
	CAPTURE(denoiseShape);
	CAPTURE(denoiseSplitTail);
	CAPTURE(afterDi);
	RgGraphDesc start = baseGraph();
	if (afterDi)
		REQUIRE_FALSE(applyRtgiDiPlan(start).refused());
	const auto gates = traceGateNames(spatial, denoiseShape, denoiseSplitTail);
	const auto plan = planRtgiTrace(start, RgPlanInput{.params = {}, .activeFeatures = gates});
	REQUIRE_FALSE(plan.refusal.refused());

	const bool splitTailArm = denoiseShape && denoiseSplitTail;
	// 附件：scene_tlas（幂等）+ restir 20/24 + fixed/fixed2 + à-trous 3 + diffuse_full
	//       + [去噪 15] + [split 2]。
	const long expectedAttachments = (afterDi ? 0 : 1) + (spatial ? 24 : 20) + 2 + 3 + 1
		+ (denoiseShape ? 15 : 0) + (splitTailArm ? 2 : 0);
	CHECK(opCount(plan, RgEditOpKind::appendAttachment) == static_cast<size_t>(expectedAttachments));
	CHECK(opCount(plan, RgEditOpKind::patchStoreOp) == 1);  // depth 借用补 store
	// pass：生产段 3/4 + à-trous 3 + upsample 1 + [去噪 3]。
	CHECK(opCount(plan, RgEditOpKind::insertPassBefore)
		== static_cast<size_t>(7 + (spatial ? 1 : 0) + (denoiseShape ? 3 : 0)));
	CHECK(opCount(plan, RgEditOpKind::appendPass) == static_cast<size_t>(8 + (denoiseShape ? 5 : 0)));
	CHECK(opCount(plan, RgEditOpKind::appendInput) == 2);  // light + transparent 消费者边
	CHECK(opCount(plan, RgEditOpKind::redirectInput) == 0);
	CHECK(opCount(plan, RgEditOpKind::replacePassIdentity) == 0);

	// 附件 op 的存在性：scene_tlas 只在起点没有它时发（重放幂等的那条）。
	CHECK(hasAttachmentOp(plan, kSceneTlasResourceName) == !afterDi);
	for (const auto name : {std::string_view{kRtgiFixedName}, std::string_view{kRtgiFixed2Name},
	         std::string_view{kRtgiDiffuseFullName}})
		CHECK_MESSAGE(hasAttachmentOp(plan, name), "缺附件 op：" << name);
	for (const auto& stage : kRtgiAtrousStages)
		CHECK_MESSAGE(hasAttachmentOp(plan, stage.outName),
			"缺 à-trous 附件 op：" << stage.outName);
	CHECK(hasAttachmentOp(plan, kRtgiHitDistName) == denoiseShape);
	CHECK(hasAttachmentOp(plan, kRtgiFixedVarianceName) == splitTailArm);
	CHECK(hasAttachmentOp(plan, kRtgiDenoiseViewZName) == splitTailArm);

	// depth 补丁：目标 = 前驱 depth 写者，usage = depthWrite，store。
	const auto patch = std::ranges::find_if(plan.ops,
		[](const RgEditOp& op) { return op.kind == RgEditOpKind::patchStoreOp; });
	REQUIRE(patch != plan.ops.end());
	CHECK(patch->targetPass == "geometry");  // base 图里 light 之前唯一的 depth 写者
	CHECK(patch->usage == RgUsage::depthWrite);
	CHECK(patch->storeOp == RgStoreOp::store);

	// resolve 的输出边：hitdist 随尾、方差随 splitTailArm。
	const auto* resolve = findPassOp(plan, RgEditOpKind::insertPassBefore, kRestirResolvePassName);
	REQUIRE(resolve != nullptr);
	const auto resolveOutputCount = [&](std::string_view name) {
		return static_cast<size_t>(std::ranges::count_if(resolve->pass.outputs,
			[&](const RgPassAttachment& out) { return out.attachment == std::string{name}; }));
	};
	CHECK(resolveOutputCount(kRtgiHitDistName) == (denoiseShape ? 1 : 0));
	CHECK(resolveOutputCount(kRtgiFixedVarianceName) == (splitTailArm ? 1 : 0));

	// à-trous round 0：m1/m2 同源换档，len 只在尾开时挂。
	const auto* atrous0 = findPassOp(plan, RgEditOpKind::insertPassBefore,
		kRtgiAtrousStages[0].passName);
	REQUIRE(atrous0 != nullptr);
	CHECK(inputCountOf(atrous0->pass, denoiseShape ? kRtgiDenoiseAccumName : kRtgiFixedName,
			  RgUsage::sampleRead) == 1);
	CHECK(inputCountOf(atrous0->pass, denoiseShape ? kRtgiDenoiseAccum2Name : kRtgiFixed2Name,
			  RgUsage::sampleRead) == 1);
	CHECK(inputCountOf(atrous0->pass, kRtgiDenoiseLenName, RgUsage::sampleRead)
		== (denoiseShape ? 1 : 0));

	// upsample：门开读 denoise_diffuse，门关读 à-trous 末轮 diffuse。
	const auto* upsample = findPassOp(plan, RgEditOpKind::insertPassBefore,
		kRtgiUpsamplePassName);
	REQUIRE(upsample != nullptr);
	CHECK(inputCountOf(upsample->pass, denoiseShape ? kRtgiDenoiseDiffuseName : kRtgiDiffuseName,
			  RgUsage::sampleRead) == 1);

	// 去噪 pack / temporal：hitdist 边；viewz 两条边只随 splitTailArm；五张历史读边恒在。
	const auto* pack = findPassOp(plan, RgEditOpKind::insertPassBefore, kRtgiDenoisePackPassName);
	CHECK((pack != nullptr) == denoiseShape);
	if (pack) {
		CHECK(inputCountOf(pack->pass, kRtgiHitDistName, RgUsage::sampleRead) == 1);
		const auto viewzOut = std::ranges::count_if(pack->pass.outputs,
			[](const RgPassAttachment& out) {
				return out.attachment == std::string{kRtgiDenoiseViewZName};
			});
		CHECK(viewzOut == (splitTailArm ? 1 : 0));
		CHECK(inputCountOf(pack->pass, kRtgiDenoiseHistName, RgUsage::sampleRead)
			== (splitTailArm ? 1 : 0));
	}
	const auto* denoiseTemporal = findPassOp(plan, RgEditOpKind::insertPassBefore,
		kRtgiDenoiseTemporalPassName);
	CHECK((denoiseTemporal != nullptr) == denoiseShape);
	if (denoiseTemporal) {
		CHECK(inputCountOf(denoiseTemporal->pass, kRtgiDenoiseViewZName, RgUsage::sampleRead)
			== (splitTailArm ? 1 : 0));
		for (const auto hist : kRtgiDenoiseHistNames)
			CHECK_MESSAGE(inputCountOf(denoiseTemporal->pass, hist, RgUsage::sampleRead) == 1,
				"temporal 缺历史读边：" << hist);
	}

	// 落图后的图事实：pass 顺序、AS 读边、commit 表、消费者边。
	RgGraphDesc graph = start;
	REQUIRE_FALSE(applyFeaturePlan(graph, plan).refused());
	checkTraceGraphFacts(graph, spatial, denoiseShape);
}

TEST_CASE("RTGI 形状 golden：无尾（门全关）") {
	checkTracePlanShape(/*spatial=*/false, /*denoiseShape=*/false, /*denoiseSplitTail=*/false);
}

TEST_CASE("RTGI 形状 golden：去噪尾（denoise_shape 开、split_tail 关）") {
	checkTracePlanShape(/*spatial=*/false, /*denoiseShape=*/true, /*denoiseSplitTail=*/false);
}

TEST_CASE("RTGI 形状 golden：spatial 臂（无尾）") {
	checkTracePlanShape(/*spatial=*/true, /*denoiseShape=*/false, /*denoiseSplitTail=*/false);
}

TEST_CASE("RTGI 形状 golden：split_tail（denoise_shape + denoise_split_tail）") {
	checkTracePlanShape(/*spatial=*/false, /*denoiseShape=*/true, /*denoiseSplitTail=*/true);
}

TEST_CASE("RTGI 形状 golden：spatial + 去噪尾 + split_tail（三门全开）") {
	checkTracePlanShape(/*spatial=*/true, /*denoiseShape=*/true, /*denoiseSplitTail=*/true);
}

TEST_CASE("RTGI 重放幂等：起点已带 scene_tlas（base+DI）不重复申报") {
	checkTracePlanShape(/*spatial=*/false, /*denoiseShape=*/true, /*denoiseSplitTail=*/true,
		/*afterDi=*/true);
	// 落图后 scene_tlas 仍只有一份（append 若重复，apply 会撞 nameCollision）。
	RgGraphDesc start = baseGraph();
	REQUIRE_FALSE(applyRtgiDiPlan(start).refused());
	const auto gates = traceGateNames(false, true, true);
	const auto plan = planRtgiTrace(start, RgPlanInput{.params = {}, .activeFeatures = gates});
	REQUIRE_FALSE(plan.refusal.refused());
	RgGraphDesc graph = start;
	REQUIRE_FALSE(applyFeaturePlan(graph, plan).refused());
	CHECK(std::ranges::count_if(graph.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kSceneTlasResourceName};
	}) == 1);
}

TEST_CASE("RTGI 计划纯度：plan 不碰入参，门关不产生 op") {
	const auto base = baseGraph();
	const auto snapshot = base;
	std::vector<std::string> gateStorage;
	const auto plan = planRtgiTrace(base, gateInput({"rtgi.denoise_shape"}, gateStorage));
	REQUIRE_FALSE(plan.refusal.refused());
	CHECK_FALSE(plan.ops.empty());
	checkSameGraph(snapshot, base);  // 纯函数：入参逐字段不变
	const auto idle = planRtgiTrace(base, gateInput({}, gateStorage));
	REQUIRE_FALSE(idle.refusal.refused());
	// gi.realtime 特性生效 = ReSTIR 生产段无条件落图（分支门只决定尾的形状）
	CHECK_FALSE(idle.ops.empty());
}

TEST_CASE("P3a2a：scene_tlas 以 appendAttachment 落图；trace 末尾 asRead；DI 在 trace 之后不重复申报") {
	// 本用例是 P3a2a 的 plan 形状判据（等价用例只证"两侧同形"，证不了"这条 op 存在"）。
	const auto base = baseGraph();
	std::vector<std::string> gateStorage;
	const auto plan = planRtgiTrace(base, gateInput({}, gateStorage));
	REQUIRE_FALSE(plan.refusal.refused());
	const auto attachmentOp = std::ranges::find_if(plan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kSceneTlasResourceName};
	});
	REQUIRE(attachmentOp != plan.ops.end());
	CHECK(attachmentOp->attachment.kind == RgAttachmentKind::accelerationStructure);
	CHECK(attachmentOp->attachment.format == "inherit");
	// 生产段的读者 = restir_init（真的用 g_tlas）：它是**新 pass**，所以 asRead 骑在
	// insertPassBefore 的 pass 载荷里（不是 appendInput——那只作用于既有 pass），且追加在输入末尾。
	const auto traceOp = std::ranges::find_if(plan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::insertPassBefore
			&& op.pass.name == std::string{kRestirInitPassName};
	});
	REQUIRE(traceOp != plan.ops.end());
	REQUIRE_FALSE(traceOp->pass.inputs.empty());
	CHECK(traceOp->pass.inputs.back().attachment == std::string{kSceneTlasResourceName});
	CHECK(traceOp->pass.inputs.back().usage == RgUsage::asRead);

	// 双 RTGI 档（trace 先落、DI 后落）：scene_tlas 只能有一份。
	// 🔴 变异红线：把附件追加改成非幂等（两枚形状源各 append 一次）⟹ 本用例末段
	// 「两枚形状源同跑再整体 diff」会产出两条 appendAttachment，第二条 apply 撞 nameCollision。
	RgGraphDesc afterTrace = base;
	CHECK_FALSE(applyFeaturePlan(afterTrace, plan).refused());
	const auto diPlan = planRtgiDi(afterTrace, RgPlanInput{});
	REQUIRE_FALSE(diPlan.refusal.refused());
	CHECK(std::ranges::find_if(diPlan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kSceneTlasResourceName};
	}) == diPlan.ops.end());
	// DI 的三条 g_tlas 读者（initial / spatial / final）各在 pass 载荷末尾带 asRead；temporal 没有。
	for (const auto pass : {kRtgiDiInitialPassName, kRtgiDiSpatialPassName, kRtgiDiFinalPassName}) {
		const auto op = std::ranges::find_if(diPlan.ops, [&](const RgEditOp& o) {
			return o.kind == RgEditOpKind::insertPassBefore
				&& o.pass.name == std::string{pass};
		});
		REQUIRE_MESSAGE(op != diPlan.ops.end(), "DI pass 没落图：" << pass);
		REQUIRE_FALSE(op->pass.inputs.empty());
		CHECK_MESSAGE(op->pass.inputs.back().attachment
				== std::string{kSceneTlasResourceName}, "DI pass 末尾少了 asRead：" << pass);
		CHECK(op->pass.inputs.back().usage == RgUsage::asRead);
	}
	const auto temporalOp = std::ranges::find_if(diPlan.ops, [](const RgEditOp& o) {
		return o.kind == RgEditOpKind::insertPassBefore
			&& o.pass.name == std::string{kRtgiDiTemporalPassName};
	});
	REQUIRE(temporalOp != diPlan.ops.end());
	CHECK(std::ranges::find_if(temporalOp->pass.inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneTlasResourceName};
	}) == temporalOp->pass.inputs.end());
	RgGraphDesc afterDi = afterTrace;
	CHECK_FALSE(applyFeaturePlan(afterDi, diPlan).refused());
	CHECK(std::ranges::count_if(afterDi.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kSceneTlasResourceName};
	}) == 1);

	// 另一条路径：trace 先落图、DI plan 再落同一张 desc（旧链 / 编辑器重放的形态）。
	// 🔴 非幂等追加会在这里产出**两条** appendAttachment(scene_tlas)，第二条 apply 时
	// 撞 nameCollision（本用例因此是那条变异的机器判据）。
	RgGraphDesc both = base;
	REQUIRE_FALSE(applyRtgiTracePlan(both, /*spatial=*/false, /*denoiseShape=*/false).refused());
	REQUIRE_FALSE(applyRtgiDiPlan(both).refused());
	CHECK(std::ranges::count_if(both.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kSceneTlasResourceName};
	}) == 1);
	// temporal 追的是 prev ring（本档未申报）而不是主 TLAS：读边仍对。
	CHECK(inputCount(both, kRtgiDiTemporalPassName, kSceneTlasResourceName,
			  RgUsage::asRead) == 0);
	// 重放 trace plan：scene_tlas 已在图里 ⟹ 不再申报（幂等判据在 plan 本体）。
	const auto replayPlan = planRtgiTrace(both,
		RgPlanInput{.params = {}, .activeFeatures = traceGateNames(false, false, false)});
	REQUIRE_FALSE(replayPlan.refusal.refused());
	CHECK(std::ranges::find_if(replayPlan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kSceneTlasResourceName};
	}) == replayPlan.ops.end());
}

TEST_CASE("P3a2c1：DI 灯 buffer 以 resident buffer 落图；四条 DI pass 各一条 storageRead") {
	// plan 形状判据（等价用例只证"两侧同形"，证不了"这条 op 存在"）。resident 是读前置豁免
	// 的唯一判据：灯 buffer 在图里没有写者，非 resident 会在编译期被拒（阴性配对见
	// tests/test_attachment_buffer.cppm 的 resident 组）。
	const auto base = baseGraph();
	const auto plan = planRtgiDi(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	const auto attachmentOp = std::ranges::find_if(plan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kDiLightBufferResourceName};
	});
	REQUIRE(attachmentOp != plan.ops.end());
	CHECK(attachmentOp->attachment.kind == RgAttachmentKind::buffer);
	CHECK(attachmentOp->attachment.format == "inherit");
	CHECK(attachmentOp->attachment.resident);
	for (const auto pass : {kRtgiDiInitialPassName, kRtgiDiTemporalPassName,
	         kRtgiDiSpatialPassName, kRtgiDiFinalPassName}) {
		const auto op = std::ranges::find_if(plan.ops, [&](const RgEditOp& o) {
			return o.kind == RgEditOpKind::insertPassBefore && o.pass.name == std::string{pass};
		});
		REQUIRE_MESSAGE(op != plan.ops.end(), "DI pass 没落图：" << pass);
		const auto read = std::ranges::find_if(op->pass.inputs,
			[](const RgPassAttachment& in) {
				return in.attachment == std::string{kDiLightBufferResourceName}
					&& in.usage == RgUsage::storageRead;
			});
		CHECK_MESSAGE(read != op->pass.inputs.end(), "DI pass 少了灯 buffer 读边：" << pass);
	}
	// 目录申报对账：名字不匹配 `rtgi_di_` 前缀，必须在 providesAttachments 里逐名申报，
	// 否则 adoptFeature 的 verifyProvides 直接 providesMismatch。
	const auto* impl = builtinFeatureCatalog().implementation("di.restir");
	REQUIRE(impl != nullptr);
	CHECK(std::ranges::find(impl->providesAttachments,
		std::string{kDiLightBufferResourceName}) != impl->providesAttachments.end());
}

TEST_CASE("P3a2c2：planRtgiDi 按 rtgi.dynamic_tlas 申报 prev ring 读边（门关不申报，幂等）") {
	const auto base = baseGraph();
	std::vector<std::string> gateStorage;
	// 门关（默认输入）：不申报 prev 附件（ring 只在 dynamic_tlas 时分配）。
	const auto offPlan = planRtgiDi(base, RgPlanInput{});
	REQUIRE_FALSE(offPlan.refusal.refused());
	CHECK(std::ranges::find_if(offPlan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kSceneTlasPrevResourceName};
	}) == offPlan.ops.end());

	// 门开：appendAttachment(prev, AS, resident) + temporal 恰好一条 asRead 输入。
	const auto onPlan = planRtgiDi(base, gateInput({"rtgi.dynamic_tlas"}, gateStorage));
	REQUIRE_FALSE(onPlan.refusal.refused());
	const auto prevOp = std::ranges::find_if(onPlan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendAttachment
			&& op.attachment.name == std::string{kSceneTlasPrevResourceName};
	});
	REQUIRE(prevOp != onPlan.ops.end());
	CHECK(prevOp->attachment.kind == RgAttachmentKind::accelerationStructure);
	CHECK(prevOp->attachment.resident);
	const auto temporalOp = std::ranges::find_if(onPlan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::insertPassBefore
			&& op.pass.name == std::string{kRtgiDiTemporalPassName};
	});
	REQUIRE(temporalOp != onPlan.ops.end());
	CHECK(std::ranges::count_if(temporalOp->pass.inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneTlasPrevResourceName}
			&& in.usage == RgUsage::asRead;
	}) == 1);

	// 幂等：把门开档应用后再算一次，prev 附件与读边都不再产 op（形状源自己防重复）。
	// ⚠ 整条 DI 形状本身不可重入（16 张 image 会重名，既有语义）；这里只钉 prev 这一枚：
	// 附件已在 desc 里 ⟹ 无 appendAttachment；读边只能靠单次运行的「恰一条」断言（上面）。
	RgGraphDesc applied = base;
	CHECK_FALSE(applyFeaturePlan(applied, onPlan).refused());
	// 落图后 temporal 的 prev ring 读边仍恰一条（形状源语义在后代图上成立，不只 op 载荷）。
	CHECK(inputCount(applied, kRtgiDiTemporalPassName, kSceneTlasPrevResourceName,
			  RgUsage::asRead) == 1);
	const auto replayRef = planRtgiDi(applied, gateInput({"rtgi.dynamic_tlas"}, gateStorage));
	// 重放整份 plan 会因 DI image 重名而被拒（既有语义，不是本刀的账）；能表达的是「prev
	// 附件不再追加」这一半：直接在已应用的图上查附件份数。
	CHECK(std::ranges::count_if(applied.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kSceneTlasPrevResourceName};
	}) == 1);
	(void)replayRef;
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：真实入口口径（adoptFeature / compileFeatures skip / A→B→A）
// ═══════════════════════════════════════════════════════════════════════════

/** S3c：默认 RuntimeConfig 的 denoise 门开着而 realtime 关 = 非法组合；无 RTGI 的基准要显式关。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** factory 档配置（其余特性保持默认关，便于逐字段对拍只剩 RTGI 一条链）。 */
RuntimeConfig factoryRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRealtime = true;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = true;
	runtime.rtgiDenoiseSplitTail = true;
	return runtime;
}

TEST_CASE("adoptFeature：gi.realtime 经 activeFeatures 读到五个门，形状与 plan golden 相同") {
	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	const auto base = baseGraph();
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state, fixture.resolution,
		"gi.realtime").refused());
	// 图事实 golden（T2：旧装饰器已删，不再与它逐字段对拍；形状由 checkTraceGraphFacts 钉）。
	checkTraceGraphFacts(adopted, /*spatial=*/false, /*denoiseShape=*/true);
	// 反半边：gi=baked 时同一入口必须拒绝（没有"偷偷落一条 RTGI 链"）
	RuntimeConfig baked = baseRuntime();  // 五门关 + baked gi = 合法无 RTGI 档
	baked.rtgiRealtime = false;
	const auto bakedFixture = makeFixture(baked, ShadowConfig{});
	RgGraphDesc wrong = base;
	CHECK(adoptFeature(wrong, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.resolution, "gi.realtime").code == RgRefusalCode::featureNotActive);
	checkSameGraph(base, wrong);
}

TEST_CASE("compileFeatures：factory 门 + skip 的图事实；gi=baked 不加 RTGI；A→B→A") {
	const auto base = baseGraph();
	const auto bakedFixture = makeFixture(baseRuntime(), ShadowConfig{});
	const auto baked = compileFeatures(base, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.capability);
	REQUIRE_FALSE(baked.refusal.refused());
	// AO 只剩 RTAO 一条通道 ⟹ 默认状态也会把 ao pass 换成 rtao（尺寸不变）；
	// 默认 di 槽 `di.raster`（阶段 1 批 1B-1）额外落 `hi_z` + `di_tile_cull` 两枚 pass ⟹
	// 默认图比 base 多 2 枚（gi=baked 本身不加 RTGI pass）。
	CHECK(baked.desc.passes.size() == base.passes.size() + 2u);
	CHECK(std::ranges::find(baked.desc.passes, std::string{kRtaoState}, &RgPassDesc::state)
		!= baked.desc.passes.end());
	CHECK(std::ranges::find(baked.desc.passes, std::string{"di_tile_cull"}, &RgPassDesc::name)
		!= baked.desc.passes.end());

	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	// ⚠ 这段**不再**是 main:graph 的形状（生产路径今天没有一处用 skip：装配层只剩
	// `compileFeatures(...)` 一次调用，§7 T8 把最后一枚原位 adopt 的 picking 也收了进去）。
	// 这里留着它，钉的是 skip 这条机制本身：已经在原位落过的实现，`compileFeatures` 不许再落一次
	//（`applied` 里没有它 + 图事实等于 plan golden = 两格），供 T9 若需要两段式时复用。
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state, fixture.resolution,
		"gi.realtime").refused());
	const auto realtime = compileFeatures(adopted, fixture.catalog, fixture.state,
		fixture.capability, {}, {"gi.realtime"});
	REQUIRE_FALSE(realtime.refusal.refused());
	checkTraceGraphFacts(realtime.desc, /*spatial=*/false, /*denoiseShape=*/true);  // B：图事实 golden
	CHECK(std::ranges::find(realtime.applied, "gi.realtime") == realtime.applied.end());

	const auto again = compileFeatures(base, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.capability);
	REQUIRE_FALSE(again.refusal.refused());
	checkSameGraph(baked.desc, again.desc);  // A→B→A 回到 A
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：S3b/D1b —— DI plan（显式 ops；旧装饰器已随 D1b 删除）
// ═══════════════════════════════════════════════════════════════════════════

/** DI 生效档：复用 factory 门的 trace 配置，再打开烘焙与 DI。 */
RuntimeConfig diRuntime() {
	RuntimeConfig runtime = factoryRuntime();
	runtime.rtgiDi = true;
	return runtime;
}

TEST_CASE("D1b DI 形状 golden：planRtgiDi 落图（dynamic_tlas × 起点 base / base+trace）") {
	for (const bool previousTlas : {false, true})
		for (const bool afterTrace : {false, true})
			checkDiPlanShape(previousTlas, afterTrace);
}

TEST_CASE("planRtgiDi：点光矩链在 light 之前时给 rtgi_di_final 补 sampleRead 边（无矩图/次序不对不补）") {
	// 下一批收口第 3 刀：POINT_SHADOW_POLICY 变体的 rtgi_di_final 也采 binding 15。
	// 期望值出处 = 那条真实访问本身；本用例只钉「图里声明了它」与「前置不成立时不声明」。
	const auto hasMomentsRead = [](const RgPassDesc& pass) {
		return std::ranges::any_of(pass.inputs, [](const RgPassAttachment& in) {
			return in.attachment == kPointEvssmMomentsAttachment
				&& in.usage == RgUsage::sampleRead;
		});
	};
	const auto lightIt = [](RgGraphDesc& d) {
		return std::ranges::find_if(d.passes,
			[](const RgPassDesc& p) { return p.name == "light"; });
	};
	// 正例：矩链 pass 在 light 之前。
	{
		RgGraphDesc d = baseGraph();
		auto it = lightIt(d);
		REQUIRE(it != d.passes.end());
		d.attachments.push_back(RgAttachmentDesc{
			.name = std::string{kPointEvssmMomentsAttachment},
			.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
		d.passes.insert(it, RgPassDesc{.name = std::string{kPointEvssmMomentsState},
			.kind = RgPassKind::compute, .state = std::string{kPointEvssmMomentsState}});
		const auto plan = planRtgiDi(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		RgGraphDesc applied = d;
		REQUIRE_FALSE(applyFeaturePlan(applied, plan).refused());
		const auto finalIt = std::ranges::find_if(applied.passes, [](const RgPassDesc& p) {
			return p.name == kRtgiDiFinalPassName;
		});
		REQUIRE(finalIt != applied.passes.end());
		CHECK(hasMomentsRead(*finalIt));
	}
	// 反例 1：没有矩图附件（rt/rt_ssp 档的图）。
	{
		const auto plan = planRtgiDi(baseGraph(), RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		RgGraphDesc applied = baseGraph();
		REQUIRE_FALSE(applyFeaturePlan(applied, plan).refused());
		const auto finalIt = std::ranges::find_if(applied.passes, [](const RgPassDesc& p) {
			return p.name == kRtgiDiFinalPassName;
		});
		REQUIRE(finalIt != applied.passes.end());
		CHECK_FALSE(hasMomentsRead(*finalIt));
	}
	// 反例 2：矩链 pass 在 light 之后（自定义图错序）⟹ 不把一条非法读声明成合法。
	{
		RgGraphDesc d = baseGraph();
		auto it = lightIt(d);
		REQUIRE(it != d.passes.end());
		d.attachments.push_back(RgAttachmentDesc{
			.name = std::string{kPointEvssmMomentsAttachment},
			.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
		d.passes.insert(it + 1, RgPassDesc{.name = std::string{kPointEvssmMomentsState},
			.kind = RgPassKind::compute, .state = std::string{kPointEvssmMomentsState}});
		const auto plan = planRtgiDi(d, RgPlanInput{});
		REQUIRE_FALSE(plan.refusal.refused());
		RgGraphDesc applied = d;
		REQUIRE_FALSE(applyFeaturePlan(applied, plan).refused());
		const auto finalIt = std::ranges::find_if(applied.passes, [](const RgPassDesc& p) {
			return p.name == kRtgiDiFinalPassName;
		});
		REQUIRE(finalIt != applied.passes.end());
		CHECK_FALSE(hasMomentsRead(*finalIt));
	}
}

TEST_CASE("D1b DI 重放：已落图的 AS / 灯 buffer / 消费者边不再产 op") {
	const auto base = baseGraph();
	std::vector<std::string> gates{"rtgi.dynamic_tlas"};
	const RgPlanInput input{.params = {}, .activeFeatures = gates};
	const auto first = planRtgiDi(base, input);
	REQUIRE_FALSE(first.refusal.refused());
	RgGraphDesc applied = base;
	REQUIRE_FALSE(applyFeaturePlan(applied, first).refused());
	const auto replay = planRtgiDi(applied, input);
	REQUIRE_FALSE(replay.refusal.refused());
	// 三枚幂等附件（scene_tlas / prev ring / 灯 buffer）已有 ⟹ 不再 appendAttachment。
	for (const auto name : {kSceneTlasResourceName, kSceneTlasPrevResourceName,
	         kDiLightBufferResourceName})
		CHECK_MESSAGE(std::ranges::find_if(replay.ops, [&](const RgEditOp& op) {
				return op.kind == RgEditOpKind::appendAttachment
					&& op.attachment.name == std::string{name};
			}) == replay.ops.end(), "重放又申报了附件：" << name);
	// light 已有 rtgi_di_out 的 sampleRead ⟹ 不再发消费者边（否则 apply 撞 nameCollision）。
	CHECK(std::ranges::find_if(replay.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::appendInput
			&& op.input.attachment == std::string{kRtgiDiOutName};
	}) == replay.ops.end());
}

TEST_CASE("planRtgiDi：无 light / G-buffer 契约不齐 = 点名两条判据的结构化拒绝") {
	RgGraphDesc noLight = baseGraph();
	const auto withLight = noLight;
	noLight.passes.clear();
	for (const auto& pass : withLight.passes)
		if (pass.name != "light")
			noLight.passes.push_back(pass);
	REQUIRE(noLight.passes.size() + 1 == withLight.passes.size());  // 锚点确实被摘掉
	const auto missingLight = planRtgiDi(noLight, RgPlanInput{});
	CHECK(missingLight.refusal.code == RgRefusalCode::missingAnchor);
	CHECK(missingLight.refusal.feature == "di.restir");
	CHECK(missingLight.refusal.message.find("light") != std::string::npos);

	RgGraphDesc noGBuffer = baseGraph();
	const auto withGBuffer = noGBuffer;
	const std::string removedAttachment{std::string{kGBufferAttachments.front().name}};
	noGBuffer.attachments.clear();
	for (const auto& att : withGBuffer.attachments)
		if (att.name != removedAttachment)
			noGBuffer.attachments.push_back(att);
	REQUIRE(noGBuffer.attachments.size() + 1 == withGBuffer.attachments.size());
	const auto missingRole = planRtgiDi(noGBuffer, RgPlanInput{});
	CHECK(missingRole.refusal.code == RgRefusalCode::missingRole);
	CHECK(missingRole.refusal.feature == "di.restir");
	CHECK(missingRole.refusal.anchor == "gbuffer");
}

TEST_CASE("adoptFeature：di.restir 经特性层落图（生效集 + DI 图事实）") {
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	const auto base = baseGraph();
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state,
		fixture.resolution, "di.restir").refused());
	checkDiGraphFacts(adopted, /*previousTlas=*/false);
	// 反向：关掉 rtgi.di 后同一入口必须拒绝，不悄悄落一条 DI 链
	RuntimeConfig disabled = diRuntime();
	disabled.rtgiDi = false;
	const auto offFixture = makeFixture(disabled, ShadowConfig{});
	RgGraphDesc wrong = base;
	CHECK(adoptFeature(wrong, offFixture.catalog, offFixture.state,
		offFixture.resolution, "di.restir").code == RgRefusalCode::featureNotActive);
	checkSameGraph(base, wrong);
}

TEST_CASE("compileFeatures：skip 两项不重复落 DI；不 skip 时 di.restir 的 plan 会落") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	const auto skipped = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability, {}, {"gi.realtime", "di.restir"});
	REQUIRE_FALSE(skipped.refusal.refused());
	// 原位已落的两枚都被跳过；AO 通道照常落图（它没有原位条目可跳）。
	CHECK(std::ranges::find(skipped.desc.passes, std::string{kRtaoState}, &RgPassDesc::state)
		!= skipped.desc.passes.end());
	CHECK(std::ranges::find(skipped.applied, "di.restir") == skipped.applied.end());

	const auto full = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(full.refusal.refused());  // 不 skip：trace 与 DI 按目录次序落图
	CHECK(std::ranges::find(full.applied, "di.restir") != full.applied.end());
	CHECK(passIndex(full.desc, "rtgi_di_initial") < full.desc.passes.size());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：S3c —— main 的真实路径：不 skip，全由 compileFeatures 一次排序落图
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3c compileFeatures：factory 门一次落 trace，图事实等于 plan golden") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	REQUIRE(std::ranges::find(compiled.applied, "gi.realtime") != compiled.applied.end());
	checkTraceGraphFacts(compiled.desc, /*spatial=*/false, /*denoiseShape=*/true);
}

TEST_CASE("S3c compileFeatures：trace + DI 一次落图（生效集 / 应用序 / DI 图事实）") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	const auto traceIdx = std::ranges::find(compiled.applied, "gi.realtime");
	const auto diIdx = std::ranges::find(compiled.applied, "di.restir");
	REQUIRE(traceIdx != compiled.applied.end());
	REQUIRE(diIdx != compiled.applied.end());
	CHECK(traceIdx < diIdx);  // 目录次序：trace 先于 DI
	// trace 半边的图事实（plan-only golden，复用 trace-only 用例的判据）+ DI 半边。
	checkTraceGraphFacts(compiled.desc, /*spatial=*/false, /*denoiseShape=*/true);
	CHECK(passIndex(compiled.desc, kRestirInitPassName) < compiled.desc.passes.size());
	checkDiGraphFacts(compiled.desc, /*previousTlas=*/false);
}

TEST_CASE("S3c compileFeatures：baked GI + DI（di_point 形态）只落 DI（生效集 + 图事实）") {
	auto runtime = baseRuntime();
	runtime.rtgiDi = true;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto base = baseGraph();
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	CHECK(std::ranges::find(compiled.applied, "gi.realtime") == compiled.applied.end());
	REQUIRE(std::ranges::find(compiled.applied, "di.restir") != compiled.applied.end());
	// 没有 trace 生产段（baked GI）：ReSTIR 生产段不落图，DI 形状照落。
	CHECK(passIndex(compiled.desc, kRestirInitPassName) == compiled.desc.passes.size());
	checkDiGraphFacts(compiled.desc, /*previousTlas=*/false);
}

}  // namespace Knodax
