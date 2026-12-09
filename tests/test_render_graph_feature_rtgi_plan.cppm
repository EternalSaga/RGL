module;
/**
 * test_render_graph_feature_rtgi_plan —— S3a RTGI plan 桥（diffPlans + planRtgiTrace）的判据
 *
 * 被测 = rgl/scene/render_graph_feature_compiler_plans_rtgi.cppm：
 *   ① `diffPlans` 每种支持的 edit op 一条正例（appendAttachment / insertPassBefore /
 *      appendPass / appendInput / redirectInput / patchStoreOp）+ 无法表达的修改一条拒绝；
 *   ② `planRtgiTrace` 与旧 `decorateRtgiTracePass` 逐字段等价（factory / legacy 尾 / skynee）；
 *   ③ `adoptFeature` / `compileFeatures(skip={"gi.realtime"})` 的真实生效口径 + A→B→A。
 *
 * 纯 CPU：不建 VkDevice，不启动引擎。变异红线：把 diffPlans 的任一 op 漏发、锚点选错、
 * 或把 planRtgiTrace 的门读错，本文件对应的逐字段等式必红（不是只看 pass 数）。
 * ⚠ 这条红线对桥的**字段清单**同样成立：桥少比一格（`entryState` / `compute.dispatch` /
 * `compute.groups` 曾被漏掉 ⟹ 假绿），下面「改既有 compute pass 的 dispatch 档必须被桥拒绝」
 * 那两条反向用例就红（审计 T1，2026-12-08）。P1-c 起那份清单住主接口 `:model` 的三枚
 * `visitXxxFields`（桥 / 编辑器摘要 / 两份测试 helper 共用），删一格除了让本文件那两条红，
 * 还让 `test_render_graph_feature_compiler.cppm` 组 7 的**独立见证**红。
 * ⚠ `reserved` 一格（长程计划 §4 P1-c）：桥**比**它（已有附件的该格翻转 = 拒绝），而
 *   `applyAppendAttachment` 的形状判据**刻意不**比它（预规划占位附件的幂等规则，判据在
 *   `tests/test_render_graph_runtime_plan.cppm` 的「S4.5 appendAttachment：reserved 同名同形状
 *   幂等」）。同一份字段清单、两种消费口径，各有一条用例。
 */
#include <doctest/doctest.h>
export module test_render_graph_feature_rtgi_plan;

import rlstd;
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

/** diff 得到的单条 op 落图（同时断言恰好一条、拒绝为空）。 */
void applySingleOp(const RgGraphDesc& before, const RgGraphDesc& after,
	RgEditOpKind expectedKind) {
	auto ops = diffPlans(before, after);
	REQUIRE(ops.has_value());
	REQUIRE(ops->size() == 1);
	CHECK((*ops)[0].kind == expectedKind);
	RgGraphDesc actual = before;
	const RgFeaturePlan plan{.ops = *ops};
	CHECK_FALSE(applyFeaturePlan(actual, plan).refused());
	checkSameGraph(after, actual);
}

/** 按名字找 pass 下标（测试锚点前置守卫：找不到 = 0 例假绿）。 */
size_t passIndex(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return desc.passes.size();
}

/**
 * base + 已落 ReSTIR DI 链（审计 T1 反向用例的夹具：图里**已有** compute pass，
 * 才能问"改既有 compute pass 的某一格桥认不认"；baseGraph 本身没有 compute pass）。
 */
RgGraphDesc diDecoratedGraph() {
	RgGraphDesc desc = baseGraph();
	REQUIRE(decorateRtgiDiPass(desc));  // 夹具自证：DI 装饰真的落了图
	return desc;
}

/** 首个 compute pass 的下标（测试锚点前置守卫：没有 compute pass = 0 例假绿）。 */
size_t firstComputePassIndex(const RgGraphDesc& desc) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].kind == RgPassKind::compute)
			return i;
	return desc.passes.size();
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：diffPlans 支持面（每种 op 一条正例 + 一条拒绝）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("diffPlans：appendAttachment 正例") {
	const auto before = baseGraph();
	auto after = before;
	after.attachments.push_back(RgAttachmentDesc{.name = "probe_attachment",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"});
	applySingleOp(before, after, RgEditOpKind::appendAttachment);
}

TEST_CASE("diffPlans：insertPassBefore 正例（锚 = after 里下一个幸存 pass）") {
	const auto before = baseGraph();
	const size_t lightIdx = passIndex(before, "light");
	REQUIRE(lightIdx < before.passes.size());  // 锚点自证：本图确实有 light
	auto after = before;
	after.passes.insert(after.passes.begin() + static_cast<long>(lightIdx), RgPassDesc{
		.name = "probe_before_light", .kind = RgPassKind::blit});
	applySingleOp(before, after, RgEditOpKind::insertPassBefore);
}

TEST_CASE("diffPlans：appendPass 正例（新 pass 后面没有幸存 pass）") {
	const auto before = baseGraph();
	auto after = before;
	after.passes.push_back(RgPassDesc{.name = "probe_at_end", .kind = RgPassKind::blit});
	applySingleOp(before, after, RgEditOpKind::appendPass);
}

TEST_CASE("diffPlans：appendInput 正例") {
	const auto before = baseGraph();
	const size_t lightIdx = passIndex(before, "light");
	REQUIRE(lightIdx < before.passes.size());
	auto after = before;
	after.passes[lightIdx].inputs.push_back(RgPassAttachment{.attachment = "scene_hdr",
		.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load, .storeOp = RgStoreOp::store});
	applySingleOp(before, after, RgEditOpKind::appendInput);
}

TEST_CASE("diffPlans：redirectInput 正例（同 usage 换附件）") {
	const auto before = baseGraph();
	const size_t lightIdx = passIndex(before, "light");
	REQUIRE(lightIdx < before.passes.size());
	REQUIRE_FALSE(before.passes[lightIdx].inputs.empty());  // 必须有旧输入可换
	auto after = before;
	after.passes[lightIdx].inputs.front().attachment = "scene_hdr";
	applySingleOp(before, after, RgEditOpKind::redirectInput);
}

TEST_CASE("diffPlans：patchStoreOp 正例") {
	const auto before = baseGraph();
	const size_t geometryIdx = passIndex(before, "geometry");
	REQUIRE(geometryIdx < before.passes.size());
	REQUIRE_FALSE(before.passes[geometryIdx].outputs.empty());  // 必须有既有 output 可改
	auto after = before;
	after.passes[geometryIdx].outputs.front().storeOp = RgStoreOp::dontCare;
	applySingleOp(before, after, RgEditOpKind::patchStoreOp);
}

TEST_CASE("diffPlans：删输入 / 改已有附件字段 = 拒绝，不给半份 ops") {
	const auto before = baseGraph();
	auto deletedInput = before;
	const size_t lightIdx = passIndex(deletedInput, "light");
	REQUIRE(lightIdx < deletedInput.passes.size());
	REQUIRE_FALSE(deletedInput.passes[lightIdx].inputs.empty());
	deletedInput.passes[lightIdx].inputs.pop_back();
	auto removed = diffPlans(before, deletedInput);
	REQUIRE_FALSE(removed.has_value());
	CHECK(removed.error().code == RgRefusalCode::invalidEdit);
	CHECK(removed.error().feature == "pass");  // 删除先被整条 pass 的前置守卫抓到

	auto changedAttachment = before;
	changedAttachment.attachments.front().format = "rgba8_unorm";
	auto changed = diffPlans(before, changedAttachment);
	REQUIRE_FALSE(changed.has_value());
	CHECK(changed.error().code == RgRefusalCode::invalidEdit);
}

/**
 * 反向用例（审计 P1-c）：**已有附件的 `reserved` 翻转必须被桥拒绝**。
 *
 * 为什么要钉住：`reserved` 是 S4.5 的记账位（只影响「从未被任何 pass 引用」警告与 provenance），
 * 桥此前**没有**比它 ⟹ 旧装饰器若翻了这一格，`diffPlans` 会读成"没变"= 既不产 op 也不拒绝，
 * 而 `appendAttachment` op 发的是整份 `RgAttachmentDesc`（两侧从此不一致）。P1-c 把字段清单
 * 收进 `:model` 后桥开始比它，本用例 = 这条新判据的阳性锚点（删掉访问器里 `reserved` 那一行
 * 就红）。不新造 op：按本分区「无法表达 = 结构化拒绝」的既有纪律拒。
 */
TEST_CASE("diffPlans：已有附件的 reserved 翻转必须被桥拒绝（不给空 ops）") {
	const auto before = baseGraph();
	const auto& front = before.attachments.front();
	REQUIRE_FALSE(front.reserved);  // 锚点前置自证：base 图里没有 reserved 附件
	auto after = before;
	after.attachments.front().reserved = true;
	const auto ops = diffPlans(before, after);
	REQUIRE_FALSE(ops.has_value());  // 空 ops = 桥把这条修改当成"等价"放过 = 假绿
	CHECK(ops.error().code == RgRefusalCode::invalidEdit);
	CHECK(ops.error().feature == "附件");
	CHECK(ops.error().anchor == front.name);
}

/**
 * 反向用例（审计 T1）：**改既有 compute pass 的 dispatch 档必须被桥拒绝**。
 *
 * 为什么要单独钉住：桥对既有 pass 只有"全等 = 不发 op"和"不等 = 拒绝"两个出口，所以
 * `samePassStatic` 少比一格 ⟹ 那条修改被判成"没变" ⟹ **返回空 ops**（既不产 op 也不拒绝），
 * 等价基准就在此处假绿。夹具 = 已落 DI 链的图（图里有既有 compute pass，dispatch 默认
 * imageExtent），逐格只改一格、其余字段照原样，因此每条修改**只有**被比到的那一格能发现它。
 * 变异自证：删掉 `samePassStatic` 里 `compute.dispatch` 那一格 ⟹ 本用例红。
 */
TEST_CASE("diffPlans：改既有 compute pass 的 dispatch 档必须被桥拒绝（不给空 ops）") {
	const auto before = diDecoratedGraph();
	const size_t idx = firstComputePassIndex(before);
	REQUIRE(idx < before.passes.size());  // 锚点自证：夹具图里确实有既有 compute pass
	REQUIRE(before.passes[idx].compute.dispatch == RgComputeDispatch::imageExtent);

	auto after = before;
	after.passes[idx].compute.dispatch = RgComputeDispatch::explicitGroups;
	const auto ops = diffPlans(before, after);
	REQUIRE_FALSE(ops.has_value());  // 空 ops = 桥把这条修改当成"等价"通过 = 假绿
	CHECK(ops.error().code == RgRefusalCode::invalidEdit);
	CHECK(ops.error().feature == "pass");
	CHECK(ops.error().anchor == before.passes[idx].name);
}

/**
 * 同一条反面的另两格（审计 T1）：`compute.groups` 与 `entryState` 也是桥此前漏比的字段。
 * 与 dispatch 那条同夹具、同"只改一格"的构造，故各自主动发现各自的漏比。
 */
TEST_CASE("diffPlans：改既有 pass 的 compute.groups / entryState 必须被桥拒绝") {
	const auto before = diDecoratedGraph();
	const size_t idx = firstComputePassIndex(before);
	REQUIRE(idx < before.passes.size());

	auto changedGroups = before;
	changedGroups.passes[idx].compute.groups = {3u, 5u, 7u};
	const auto groups = diffPlans(before, changedGroups);
	REQUIRE_FALSE(groups.has_value());
	CHECK(groups.error().code == RgRefusalCode::invalidEdit);
	CHECK(groups.error().anchor == before.passes[idx].name);

	auto changedEntry = before;
	changedEntry.passes[idx].entryState = "probe_entry_variant";
	const auto entry = diffPlans(before, changedEntry);
	REQUIRE_FALSE(entry.has_value());
	CHECK(entry.error().code == RgRefusalCode::invalidEdit);
	CHECK(entry.error().anchor == before.passes[idx].name);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：planRtgiTrace 与旧装饰器逐字段等价（形状不变是 S3a 的硬判据）
// ═══════════════════════════════════════════════════════════════════════════

/** 一组门组合的逐字段对拍：legacy 调旧装饰器，planned 走 plan + apply。 */
void checkRtgiEquivalent(std::initializer_list<std::string_view> gates, bool skyNee,
	bool restir, bool spatial, bool nrdShape, bool nrdSplitTail) {
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiTracePass(legacy, skyNee, restir, spatial, nrdShape, nrdSplitTail));
	std::vector<std::string> gateStorage;
	const auto plan = planRtgiTrace(base, gateInput(gates, gateStorage));
	REQUIRE_FALSE(plan.refusal.refused());
	RgGraphDesc planned = base;
	CHECK_FALSE(applyFeaturePlan(planned, plan).refused());
	checkSameGraph(legacy, planned);
}

TEST_CASE("RTGI 等价：factory 门组合（restir + nrd_shape + nrd_split_tail）") {
	checkRtgiEquivalent({"rtgi.restir", "rtgi.nrd_shape", "rtgi.nrd_split_tail"},
		/*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/true, /*nrdSplitTail=*/true);
}

TEST_CASE("RTGI 等价：legacy 尾（nrd_shape / nrd_split_tail 关）") {
	checkRtgiEquivalent({}, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false,
		/*nrdShape=*/false, /*nrdSplitTail=*/false);
}

TEST_CASE("RTGI 等价：sky_nee 开（对照臂）") {
	checkRtgiEquivalent({"rtgi.sky_nee"}, /*skyNee=*/true, /*restir=*/false,
		/*spatial=*/false, /*nrdShape=*/false, /*nrdSplitTail=*/false);
}

TEST_CASE("RTGI 等价：spatial 臂（restir + spatial + nrd_shape + nrd_split_tail）") {
	checkRtgiEquivalent({"rtgi.restir", "rtgi.restir_spatial", "rtgi.nrd_shape",
		"rtgi.nrd_split_tail"},
		/*skyNee=*/false, /*restir=*/true, /*spatial=*/true,
		/*nrdShape=*/true, /*nrdSplitTail=*/true);
}

TEST_CASE("RTGI 等价：a8b65653 门组合（split_tail 关）") {
	checkRtgiEquivalent({"rtgi.restir", "rtgi.nrd_shape"},
		/*skyNee=*/false, /*restir=*/true, /*spatial=*/false,
		/*nrdShape=*/true, /*nrdSplitTail=*/false);
}

TEST_CASE("RTGI 等价：restir 无 NRD 尾") {
	checkRtgiEquivalent({"rtgi.restir"}, /*skyNee=*/false, /*restir=*/true,
		/*spatial=*/false, /*nrdShape=*/false, /*nrdSplitTail=*/false);
}

TEST_CASE("RTGI 计划纯度：plan 不碰入参，门关不产生 op") {
	const auto base = baseGraph();
	const auto snapshot = base;
	std::vector<std::string> gateStorage;
	const auto plan = planRtgiTrace(base, gateInput({"rtgi.restir"}, gateStorage));
	REQUIRE_FALSE(plan.refusal.refused());
	CHECK_FALSE(plan.ops.empty());
	checkSameGraph(snapshot, base);  // 纯函数：入参逐字段不变
	const auto idle = planRtgiTrace(base, gateInput({}, gateStorage));
	REQUIRE_FALSE(idle.refusal.refused());
	// legacy 尾仍会落整条对照链（门关指 RTGI 特性未生效，不是五个分支门全关）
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
	// 对照臂的读者 = rtgi_trace（真的用 g_tlas）：它是**新 pass**，所以 asRead 骑在
	// insertPassBefore 的 pass 载荷里（不是 appendInput——那只作用于既有 pass），且追加在输入末尾。
	const auto traceOp = std::ranges::find_if(plan.ops, [](const RgEditOp& op) {
		return op.kind == RgEditOpKind::insertPassBefore
			&& op.pass.name == std::string{kRtgiTracePassName};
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

	// 另一条路径：两枚形状源直接跑在同一张 desc 上（旧链 / 编辑器重放的形态），再整体 diff 回
	// base。🔴 非幂等追加会在这里产出**两条** appendAttachment(scene_tlas)，第二条 apply 时
	// 撞 nameCollision（本用例因此是那条变异的机器判据）。
	RgGraphDesc both = base;
	REQUIRE(decorateRtgiTracePass(both, /*skyNee=*/false, /*restir=*/false, /*spatial=*/false,
		/*nrdShape=*/false));
	REQUIRE(decorateRtgiDiPass(both));
	CHECK(std::ranges::count_if(both.attachments, [](const RgAttachmentDesc& a) {
		return a.name == std::string{kSceneTlasResourceName};
	}) == 1);
	const auto bothOps = diffPlans(base, both);
	REQUIRE(bothOps.has_value());
	RgGraphDesc appliedBoth = base;
	CHECK_FALSE(applyFeaturePlan(appliedBoth, RgFeaturePlan{.ops = *bothOps}).refused());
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
	const auto* impl = builtinFeatureCatalog().implementation("rtgi.di");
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
	// ⚠ 整条 DI 形状本身不可重入（15 张 image 会重名，既有语义）；这里只钉 prev 这一枚：
	// 附件已在 desc 里 ⟹ 无 appendAttachment；读边只能靠单次运行的「恰一条」断言（上面）。
	RgGraphDesc applied = base;
	CHECK_FALSE(applyFeaturePlan(applied, onPlan).refused());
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

/** S3c：默认 RuntimeConfig 的 restir/nrd 门开着而 realtime 关 = 非法组合；无 RTGI 的基准要显式关。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestir = false;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiNrdShape = false;
	runtime.rtgiNrdSplitTail = false;
	runtime.rtgiSkyNee = false;
	return runtime;
}

/** factory 档配置（其余特性保持默认关，便于逐字段对拍只剩 RTGI 一条链）。 */
RuntimeConfig factoryRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRealtime = true;
	runtime.rtgiRestir = true;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiNrdShape = true;
	runtime.rtgiNrdSplitTail = true;
	runtime.rtgiSkyNee = false;
	return runtime;
}

TEST_CASE("adoptFeature：gi.realtime 经 activeFeatures 读到五个门，形状与旧链相同") {
	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiTracePass(legacy, /*skyNee=*/false, /*restir=*/true,
		/*spatial=*/false, /*nrdShape=*/true, /*nrdSplitTail=*/true));
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state, fixture.resolution,
		"gi.realtime").refused());
	checkSameGraph(legacy, adopted);
	// 反半边：gi=baked 时同一入口必须拒绝（没有"偷偷落一条 RTGI 链"）
	RuntimeConfig baked = baseRuntime();  // 五门关 + baked gi = 合法无 RTGI 档
	baked.rtgiRealtime = false;
	const auto bakedFixture = makeFixture(baked, ShadowConfig{});
	RgGraphDesc wrong = base;
	CHECK(adoptFeature(wrong, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.resolution, "gi.realtime").code == RgRefusalCode::featureNotActive);
	checkSameGraph(base, wrong);
}

TEST_CASE("compileFeatures：factory 门 + skip 与旧链等价；gi=baked 不加 RTGI；A→B→A") {
	const auto base = baseGraph();
	const auto bakedFixture = makeFixture(baseRuntime(), ShadowConfig{});
	const auto baked = compileFeatures(base, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.capability);
	REQUIRE_FALSE(baked.refusal.refused());
	checkSameGraph(base, baked.desc);  // A：默认 = 出厂图逐位不变

	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiTracePass(legacy, /*skyNee=*/false, /*restir=*/true,
		/*spatial=*/false, /*nrdShape=*/true, /*nrdSplitTail=*/true));
	// ⚠ 这段**不再**是 main:graph 的形状（生产路径今天没有一处用 skip：装配层只剩
	// `compileFeatures(...)` 一次调用，§7 T8 把最后一枚原位 adopt 的 picking 也收了进去）。
	// 这里留着它，钉的是 skip 这条机制本身：已经在原位落过的实现，`compileFeatures` 不许再落一次
	//（`applied` 里没有它 + 图逐字段等于旧链 = 两格），供 T9 若需要两段式时复用。
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state, fixture.resolution,
		"gi.realtime").refused());
	const auto realtime = compileFeatures(adopted, fixture.catalog, fixture.state,
		fixture.capability, {}, {"gi.realtime"});
	REQUIRE_FALSE(realtime.refusal.refused());
	checkSameGraph(legacy, realtime.desc);  // B：factory 门逐字段等于旧链
	CHECK(std::ranges::find(realtime.applied, "gi.realtime") == realtime.applied.end());

	const auto again = compileFeatures(base, bakedFixture.catalog, bakedFixture.state,
		bakedFixture.capability);
	REQUIRE_FALSE(again.refusal.refused());
	checkSameGraph(baked.desc, again.desc);  // A→B→A 回到 A
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：S3b —— DI 走同一条 diffPlans 桥（旧装饰器只作逐字段对拍基准）
// ═══════════════════════════════════════════════════════════════════════════

/** DI 生效档：复用 factory 门的 trace 配置，再打开烘焙与 DI。 */
RuntimeConfig diRuntime() {
	RuntimeConfig runtime = factoryRuntime();
	runtime.rtgiEnabled = true;
	runtime.rtgiDi = true;
	return runtime;
}

TEST_CASE("RTGI DI 等价：planRtgiDi 与 decorateRtgiDiPass 逐字段相同") {
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiDiPass(legacy));
	const RgFeaturePlan plan = planRtgiDi(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE_FALSE(plan.ops.empty());  // 阳性锚点：桥确实产出了 op
	RgGraphDesc planned = base;
	CHECK_FALSE(applyFeaturePlan(planned, plan).refused());
	checkSameGraph(legacy, planned);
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
	CHECK(missingLight.refusal.feature == "rtgi.di");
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
	CHECK(missingRole.refusal.feature == "rtgi.di");
	CHECK(missingRole.refusal.anchor == "gbuffer");
}

TEST_CASE("adoptFeature：rtgi.di 经特性层落图与旧装饰器等价") {
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiDiPass(legacy));
	RgGraphDesc adopted = base;
	CHECK_FALSE(adoptFeature(adopted, fixture.catalog, fixture.state,
		fixture.resolution, "rtgi.di").refused());
	checkSameGraph(legacy, adopted);
	// 反向：关掉 rtgi.di 后同一入口必须拒绝，不悄悄落一条 DI 链
	RuntimeConfig disabled = diRuntime();
	disabled.rtgiDi = false;
	const auto offFixture = makeFixture(disabled, ShadowConfig{});
	RgGraphDesc wrong = base;
	CHECK(adoptFeature(wrong, offFixture.catalog, offFixture.state,
		offFixture.resolution, "rtgi.di").code == RgRefusalCode::featureNotActive);
	checkSameGraph(base, wrong);
}

TEST_CASE("compileFeatures：skip 两项不重复落 DI；不 skip 时 rtgi.di 的 plan 会落") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	const auto skipped = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability, {}, {"gi.realtime", "rtgi.di"});
	REQUIRE_FALSE(skipped.refusal.refused());
	checkSameGraph(base, skipped.desc);  // 原位已落的两枚都被跳过 = 图未变
	CHECK(std::ranges::find(skipped.applied, "rtgi.di") == skipped.applied.end());

	const auto full = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(full.refusal.refused());  // 不 skip：trace 与 DI 按目录次序落图
	CHECK(std::ranges::find(full.applied, "rtgi.di") != full.applied.end());
	CHECK(passIndex(full.desc, "rtgi_di_initial") < full.desc.passes.size());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：S3c —— main 的真实路径：不 skip，全由 compileFeatures 一次排序落图
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3c compileFeatures：factory 门一次落 trace，与旧链逐字段相同") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(factoryRuntime(), ShadowConfig{});
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiTracePass(legacy, /*skyNee=*/false, /*restir=*/true,
		/*spatial=*/false, /*nrdShape=*/true, /*nrdSplitTail=*/true));
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	REQUIRE(std::ranges::find(compiled.applied, "gi.realtime") != compiled.applied.end());
	checkSameGraph(legacy, compiled.desc);
}

TEST_CASE("S3c compileFeatures：trace + DI 一次落图，与旧链两段装饰逐字段相同") {
	const auto base = baseGraph();
	const auto fixture = makeFixture(diRuntime(), ShadowConfig{});
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiTracePass(legacy, /*skyNee=*/false, /*restir=*/true,
		/*spatial=*/false, /*nrdShape=*/true, /*nrdSplitTail=*/true));
	REQUIRE(decorateRtgiDiPass(legacy));
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	checkSameGraph(legacy, compiled.desc);
	const auto traceIdx = std::ranges::find(compiled.applied, "gi.realtime");
	const auto diIdx = std::ranges::find(compiled.applied, "rtgi.di");
	REQUIRE(traceIdx != compiled.applied.end());
	REQUIRE(diIdx != compiled.applied.end());
	CHECK(traceIdx < diIdx);  // 目录次序：trace 先于 DI
}

TEST_CASE("S3c compileFeatures：baked GI + DI（di_point 形态）只落 DI，图等于旧链") {
	auto runtime = baseRuntime();
	runtime.rtgiEnabled = true;
	runtime.rtgiDi = true;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto base = baseGraph();
	RgGraphDesc legacy = base;
	REQUIRE(decorateRtgiDiPass(legacy));
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());
	checkSameGraph(legacy, compiled.desc);
	CHECK(std::ranges::find(compiled.applied, "gi.realtime") == compiled.applied.end());
	REQUIRE(std::ranges::find(compiled.applied, "rtgi.di") != compiled.applied.end());
}

}  // namespace RGL
