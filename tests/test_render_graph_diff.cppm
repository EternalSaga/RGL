module;
/**
 * test_render_graph_diff —— S5b 第一刀：图 diff 的三段变化 + 两枚摘要（纯 CPU，无设备）
 *
 * 被测 = kdx/scene/render_graph/render_graph_editor_service.cppm 的 RgGraphDiff / RgGraphSnapshot 值类型
 *   与 :impl 的 rgActiveGraphHash / rgAttachmentTableHash / rgDiffGraphs，以及服务 trial /
 *   snapshot / cancelPending 对这两枚摘要的填充。
 *
 * ## 为什么单独成文件（拆的判据 = 职责边界，不是行数余量）
 * 本文件只测「两张 desc 的观察面」：同一个 pass/附件在两侧都在时，输入改道、输出 storeOp、
 * reserved 占位三段逐位差，以及活动图/附件表的确定性摘要。`test_render_graph_editor_service.cppm`
 * 测的是服务的队列/线程/拒绝语义——两者的失效形态不同：摘要漏字段会让 undo 对账失灵，
 * 队列语义错会让 ticket 丢失。另：原文件已 475 行，贴着 500 行护栏，继续堆测试就是撞墙。
 *
 * ## 变异红线（每条用例都得能红）
 * - M1：摘要少一格 `pass.entryState`（= 从 `render_graph_model.cppm` 的 `visitPassFields` 里
 *   删那一行）→ "只改 entryState" 与 shadow 两例红 **+ 字节锚红**；
 * - M2：redirectChanges 恒空 → 手构 redirect 与 aa=aa 服务两例红（live 第 12 段同步红）；
 * - M3：摘要少一格 `reserved`（= 删 `visitAttachmentFields` 里那行）→ reserved 一例红 **+ 字节锚红**；
 *   同型：少一格 `resident` → 访问器独立见证（test_render_graph_feature_compiler 组 7）红 + 字节锚红；
 * - M4：摘要**换字段顺序**或改某枚枚举的可读名（例如把 `computeDispatchName` 的
 *   "explicitGroups" 写成 "explicit_groups"）→ 只有字节锚红（相对断言全绿 ⟹ 这条锚不可省）。
 * 还原后整套重跑必须全绿。
 */
#include <doctest/doctest.h>
export module test_render_graph_diff;

import kdxstd;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;  // planRtgiDi / applyFeaturePlan（D1b：DI 走显式 plan）
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_editor_service;
import runtime_config;
import shadow_config;

namespace Knodax {
namespace {

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

RgGraphAssemblyContext makeContext() {
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = ShadowConfig{}, .diagnosticsPicking = false};
}

RgGraphEditorService makeService() {
	return RgGraphEditorService(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false));
}

RgGraphEdit intentEdit(std::string_view slot, std::string_view choice) {
	return RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = std::string{slot},
		.choice = std::string{choice}};
}

RgEditResult runEdit(RgGraphEditorService& service, RgGraphEdit edit) {
	const auto ticket = service.submit(std::move(edit));
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

/** 手构的最小 desc：两张附件、两条 pass；不依赖启动图，字段都可单独改。 */
RgGraphDesc handBuiltDesc() {
	RgGraphDesc desc;
	desc.attachments.push_back(RgAttachmentDesc{.name = "a",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat",
		.extent = {64u, 64u}, .extentScale = 0.5f, .history = false,
		.storageImage = false, .reserved = false, .resident = false});
	desc.attachments.push_back(RgAttachmentDesc{.name = "b",
		.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat",
		.extent = {0u, 0u}, .extentScale = 0.0f, .history = true,
		.storageImage = false, .reserved = false, .resident = false});
	RgPassDesc first{.name = "p0", .kind = RgPassKind::drawLight, .state = "s0",
		.entryState = "s0", .drawSource = "", .viewport = {0u, 0u, 0u, 0u},
		.outputs = {RgPassAttachment{.attachment = "a", .usage = RgUsage::colorWrite,
			.loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::store}},
		.inputs = {RgPassAttachment{.attachment = "b", .usage = RgUsage::sampleRead,
			.loadOp = RgLoadOp::clear, .storeOp = RgStoreOp::dontCare}}};
	RgPassDesc second = first;
	second.name = "p1";
	second.outputs[0].attachment = "b";
	second.inputs[0].attachment = "a";
	desc.passes.push_back(first);
	desc.passes.push_back(second);
	return desc;
}

/** 落 DI 的显式 plan（D1b：旧 `decorateRtgiDiPass` 已删；门名单手工给定）。 */
RgRefusal applyRtgiDiPlan(RgGraphDesc& desc, bool previousTlas = false) {
	std::vector<std::string> gates;
	if (previousTlas)
		gates.emplace_back("rtgi.dynamic_tlas");
	return applyFeaturePlan(desc,
		planRtgiDi(desc, RgPlanInput{.params = {}, .activeFeatures = gates}));
}

/**
 * 哈希字节锚的夹具四张（顺序承重，与下面的期望表一一对应）：
 *  ① `handBuiltDesc()` 手构最小图（每格字段都能单独改，最能暴露"少一格"）；
 *  ② base + 无条件 shadow（生产骨架：只有图形 pass）；
 *  ③ ②+ ReSTIR DI 链（含 compute pass ⟹ `compute.dispatch` / `workgroup` / `sizeFrom` /
 *     `groups` 与整批 storageImage 附件都进 canonical）；
 *  ④ 装配层现算的出厂图（reserved 预规划附件在位 = 附件表里那格有真实读者）。
 */
std::vector<RgGraphDesc> hashAnchorGraphs() {
	std::vector<RgGraphDesc> graphs;
	graphs.push_back(handBuiltDesc());
	RgGraphDesc base = deferredRenderGraphDesc();
	buildShadowBasePasses(base, 4096u);
	graphs.push_back(base);
	RgGraphDesc di = base;
	REQUIRE_FALSE(applyRtgiDiPlan(di).refused());
	graphs.push_back(di);
	auto assembled = assembleGraph(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false), /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	graphs.push_back(assembled->desc);
	return graphs;
}

bool isHex16(std::string_view text) {
	return text.size() == 16 && std::ranges::all_of(text, [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	});
}

}  // namespace

TEST_CASE("S5b diff：同 desc 三段空、四 hash 前后相等且两次调用逐位相同") {
	const auto desc = handBuiltDesc();
	const auto a = rgDiffGraphs(desc, desc, "s_before", "s_after");
	const auto b = rgDiffGraphs(desc, desc, "s_before", "s_after");
	CHECK(a.redirectChanges.empty());
	CHECK(a.storeOpChanges.empty());
	CHECK(a.reservedChanges.empty());
	CHECK(a.appearedPasses.empty());
	CHECK(a.disappearedAttachments.empty());
	CHECK(a.activeGraphHashBefore == a.activeGraphHashAfter);
	CHECK(a.attachmentTableHashBefore == a.attachmentTableHashAfter);
	CHECK(isHex16(a.activeGraphHashBefore));
	CHECK(isHex16(a.attachmentTableHashBefore));
	CHECK(a.activeGraphHashBefore == b.activeGraphHashBefore);
	CHECK(a.attachmentTableHashBefore == b.attachmentTableHashBefore);
	CHECK(a.stateHashBefore == "s_before");
	CHECK(a.stateHashAfter == "s_after");
}

TEST_CASE("S5b diff：只改一条输入的附件名 → 一条 redirect，图变、表不变") {
	const auto before = handBuiltDesc();
	auto after = before;
	after.passes[1].inputs[0].attachment = "b";  // p1 原本读 a，改读 b
	const auto diff = rgDiffGraphs(before, after, "s", "s");
	REQUIRE(diff.redirectChanges.size() == 1);
	CHECK(diff.redirectChanges[0].pass == "p1");
	CHECK(diff.redirectChanges[0].index == 0);
	CHECK(diff.redirectChanges[0].before == "a");
	CHECK(diff.redirectChanges[0].after == "b");
	CHECK(diff.storeOpChanges.empty());
	CHECK(diff.reservedChanges.empty());
	CHECK(diff.activeGraphHashAfter != diff.activeGraphHashBefore);
	CHECK(diff.attachmentTableHashAfter == diff.attachmentTableHashBefore);
}

TEST_CASE("S5b diff：长度差不算 redirect（新增/消失的输入由名字序差覆盖）") {
	const auto before = handBuiltDesc();
	auto after = before;
	after.passes[0].inputs.clear();
	const auto diff = rgDiffGraphs(before, after, "s", "s");
	CHECK(diff.redirectChanges.empty());
	CHECK(diff.activeGraphHashAfter != diff.activeGraphHashBefore);
}

TEST_CASE("S5b diff：只改输出的 storeOp → 一条 storeOpChange；输入侧 storeOp 不比") {
	const auto before = handBuiltDesc();
	auto after = before;
	after.passes[0].outputs[0].storeOp = RgStoreOp::dontCare;
	const auto diff = rgDiffGraphs(before, after, "s", "s");
	REQUIRE(diff.storeOpChanges.size() == 1);
	CHECK(diff.storeOpChanges[0].pass == "p0");
	CHECK(diff.storeOpChanges[0].attachment == "a");
	CHECK(diff.storeOpChanges[0].before == "store");
	CHECK(diff.storeOpChanges[0].after == "dontCare");
	CHECK(diff.redirectChanges.empty());
	CHECK(diff.reservedChanges.empty());
	CHECK(diff.activeGraphHashAfter != diff.activeGraphHashBefore);
	CHECK(diff.attachmentTableHashAfter == diff.attachmentTableHashBefore);

	// 反向：改输入侧 storeOp 不产生 storeOpChange（可读性名只服务输出侧）。
	auto inputOnly = before;
	inputOnly.passes[0].inputs[0].storeOp = RgStoreOp::store;
	const auto inputDiff = rgDiffGraphs(before, inputOnly, "s", "s");
	CHECK(inputDiff.storeOpChanges.empty());
}

TEST_CASE("S5b diff：只改 reserved → 一条 reservedChange，表变、图不变") {
	const auto before = handBuiltDesc();
	auto after = before;
	after.attachments[1].reserved = true;
	const auto diff = rgDiffGraphs(before, after, "s", "s");
	REQUIRE(diff.reservedChanges.size() == 1);
	CHECK(diff.reservedChanges[0].attachment == "b");
	CHECK_FALSE(diff.reservedChanges[0].before);
	CHECK(diff.reservedChanges[0].after);
	CHECK(diff.redirectChanges.empty());
	CHECK(diff.storeOpChanges.empty());
	CHECK(diff.attachmentTableHashAfter != diff.attachmentTableHashBefore);
	CHECK(diff.activeGraphHashAfter == diff.activeGraphHashBefore);
}

TEST_CASE("S5b hash：只改 entryState 图摘要就变（钉住软影档切换）") {
	const auto before = handBuiltDesc();
	auto after = before;
	after.passes[0].entryState = "s0_shadow";
	const auto diff = rgDiffGraphs(before, after, "s", "s");
	CHECK(diff.activeGraphHashAfter != diff.activeGraphHashBefore);
	CHECK(diff.attachmentTableHashAfter == diff.attachmentTableHashBefore);
	CHECK(diff.redirectChanges.empty());
	CHECK(diff.storeOpChanges.empty());
	CHECK(diff.reservedChanges.empty());
}

TEST_CASE("S5b hash：compute 声明变化图摘要就变（dispatch/组数/sizeFrom 不是装饰）") {
	auto base = handBuiltDesc();
	base.passes[0].kind = RgPassKind::compute;
	base.passes[0].compute.dispatch = RgComputeDispatch::explicitGroups;
	base.passes[0].compute.groups = {8u, 8u, 1u};
	const std::string baseline = rgActiveGraphHash(base);

	auto groups = base;
	groups.passes[0].compute.groups[0] = 16u;
	CHECK(rgActiveGraphHash(groups) != baseline);

	auto workgroup = base;
	workgroup.passes[0].compute.workgroup[0] = 16u;
	CHECK(rgActiveGraphHash(workgroup) != baseline);

	auto dispatch = base;
	dispatch.passes[0].compute.dispatch = RgComputeDispatch::bodyOwned;
	CHECK(rgActiveGraphHash(dispatch) != baseline);

	auto sizeFrom = base;
	sizeFrom.passes[0].compute.dispatch = RgComputeDispatch::imageExtent;
	sizeFrom.passes[0].compute.sizeFrom = "a";
	sizeFrom.passes[0].compute.groups = {0u, 0u, 0u};
	CHECK(rgActiveGraphHash(sizeFrom) != baseline);
	// 附件表不因 compute 声明而变（同附件、同形状）。
	CHECK(rgAttachmentTableHash(sizeFrom) == rgAttachmentTableHash(base));
}

TEST_CASE("S5b 服务 trial aa=aa：redirect 点名 tonemap，另两段空，图变表不变") {
	auto service = makeService();
	const auto baseline = service.state().snapshot;
	const auto result = runEdit(service, intentEdit("aa", "aa"));
	REQUIRE(result.applied);
	REQUIRE(result.executable);
	CHECK_FALSE(result.diff.redirectChanges.empty());
	const bool hasTonemap = std::ranges::any_of(result.diff.redirectChanges,
		[](const RgRedirectChange& change) {
			return change.pass == "tonemap" && change.before == "scene_hdr"
				&& change.after == "taa_out";
		});
	CHECK(hasTonemap);  // 实测链路：tonemap 的色输入从 scene_hdr 改到 taa_out
	CHECK(result.diff.storeOpChanges.empty());
	CHECK(result.diff.reservedChanges.empty());
	CHECK(result.diff.activeGraphHashAfter != result.diff.activeGraphHashBefore);
	CHECK(result.diff.activeGraphHashAfter != baseline.activeGraphHash);
	CHECK(result.diff.attachmentTableHashAfter == result.diff.attachmentTableHashBefore);
	CHECK(result.diff.attachmentTableHashAfter == baseline.attachmentTableHash);
}

TEST_CASE("S5b 服务 trial shadow.quality=soft：只改 entryState，图变表不变") {
	auto service = makeService();
	const auto baseline = service.state().snapshot;
	const auto result = runEdit(service, intentEdit("shadow.quality", "soft"));
	REQUIRE(result.applied);
	REQUIRE(result.executable);
	CHECK(result.diff.activeGraphHashAfter != result.diff.activeGraphHashBefore);
	CHECK(result.diff.attachmentTableHashAfter == result.diff.attachmentTableHashBefore);
	CHECK(result.diff.attachmentTableHashAfter == baseline.attachmentTableHash);
}

TEST_CASE("S5b 服务拒绝/取消：三段空、四枚 hash 全部回填 committed 基线") {
	auto service = makeService();
	const auto baseline = service.state().snapshot;
	const auto rejected = runEdit(service, intentEdit("no.such.slot", "aa"));
	CHECK_FALSE(rejected.applied);
	CHECK(rejected.diff.redirectChanges.empty());
	CHECK(rejected.diff.storeOpChanges.empty());
	CHECK(rejected.diff.reservedChanges.empty());
	CHECK(rejected.diff.activeGraphHashBefore == baseline.activeGraphHash);
	CHECK(rejected.diff.activeGraphHashAfter == baseline.activeGraphHash);
	CHECK(rejected.diff.attachmentTableHashBefore == baseline.attachmentTableHash);
	CHECK(rejected.diff.attachmentTableHashAfter == baseline.attachmentTableHash);

	auto cancelledService = makeService();
	const auto ticket = cancelledService.submit(intentEdit("aa", "aa"));
	REQUIRE(ticket.has_value());
	REQUIRE(cancelledService.cancelPending() == 1);
	const auto cancelled = cancelledService.poll(*ticket);
	REQUIRE(cancelled.has_value());
	CHECK(cancelled->cancelled);
	CHECK(cancelled->diff.redirectChanges.empty());
	CHECK(cancelled->diff.storeOpChanges.empty());
	CHECK(cancelled->diff.reservedChanges.empty());
	CHECK(cancelled->diff.activeGraphHashBefore == baseline.activeGraphHash);
	CHECK(cancelled->diff.activeGraphHashAfter == baseline.activeGraphHash);
	CHECK(cancelled->diff.attachmentTableHashBefore == baseline.attachmentTableHash);
	CHECK(cancelled->diff.attachmentTableHashAfter == baseline.attachmentTableHash);
	CHECK(cancelled->snapshot.activeGraphHash == baseline.activeGraphHash);
	CHECK(cancelled->snapshot.attachmentTableHash == baseline.attachmentTableHash);
}

TEST_CASE("S5b snapshot：两枚 hash 与直接对 committedDesc 现算逐位相等") {
	auto service = makeService();
	const auto snap = service.state().snapshot;
	auto assembled = assembleGraph(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false), /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	CHECK(isHex16(snap.activeGraphHash));
	CHECK(isHex16(snap.attachmentTableHash));
	CHECK(snap.activeGraphHash == rgActiveGraphHash(assembled->desc));
	CHECK(snap.attachmentTableHash == rgAttachmentTableHash(assembled->desc));
	// resolution()/trial 回包里的快照必须是同一份（不是各自现算的第二份）。
	CHECK(service.resolution().snapshot.activeGraphHash == snap.activeGraphHash);
	CHECK(runEdit(service, intentEdit("aa", "aa")).snapshot.activeGraphHash
		== snap.activeGraphHash);
}

/**
 * 图哈希**字节锚**（长程计划 §4 P1-c 的逐位不变判据）。
 *
 * ## 为什么单独钉这一条
 * 本文件其余的 hash 断言全是**相对的**（前后相等 / 两路相等 / 与现算相等）——它们抓得住
 * "同一状态算出两个值"，抓不住"字段清单少一格"或"字段换了顺序"：那两种改动下两侧照样相等，
 * 而交付面的摘要已经和昨天不是一个数。P1-c 把字段清单从四份手抄收成一份（见
 * `render_graph_model.cppm` 的三枚 `visitXxxFields`），改的是**生产摘要的实现本体**，
 * 于是"改前/改后逐位相同"必须有一个绝对锚，而不是靠"相对断言还是绿的"糊过去。
 *
 * ## 这八个字面量怎么来的
 * 从**单源化之前**的实现现算并落盘（`/tmp/opencode/p1c/05_hash_before.log`，2026-12-08，
 * 四张图 = `hashAnchorGraphs()` 的序）。期望值来自旧实现，与被测的新实现无关 = 独立于实现。
 *
 * 🔴 重录口径：只有「摘要字段口径变更」这种**单列 commit**（长程计划 §4 P3 第 3 条：输入边
 *    loadOp/storeOp 的不对称裁决）才允许改这八个字面量；顺手改 = 把哈希漂移动混在别的改动里。
 */
TEST_CASE("图哈希字节锚：字段清单少一格 / 换顺序 / 改拼写都必红") {
	// P3a2a（2026-12-09）重录 graph[2] 两枚：那张图 = base + planRtgiDi 落图，本刀给它加了
	// `scene_tlas` 附件与三条 asRead 读边 ⟹ 图**内容**变了，摘要字段清单没变。其余六枚逐位不变
	//（重录范围只到变动那张，这就是"单列、不顺手"的口径）。
	// P3a2c1（2026-12-09）再录：① 四枚 attachmentTableHash 全变——`visitAttachmentFields` 新增
	// `resident` 一格（**模型扩展导致，不是画面变化**：每个附件都多进一个默认值字段）；
	// ② graph[2] 的 activeGraphHash 变——DI 四条 pass 各多一条灯 buffer 的 storageRead 输入边。
	// graph[1]/graph[3] 的 activeGraphHash 逐位不变（它们不含 DI）。
	// 2026-12-20 再录 graph[2] 两枚：DI 直出时域累积新增 `rtgi_di_out_hist` 附件、final 的
	// 三条历史读边与 `rtgi_di_commit_out` 帧末 blit ⟹ 只有含 DI plan 的那张图变了。
	// 其余三枚 activeGraphHash / 三枚 attachmentTableHash 逐位不变（重录范围只到变动那张）。
	// 2026-12-23 再录 graph[1..3] 三枚 activeGraphHash：债-16 ⑤ 统一 pass 名与段名编号口径
	// （级 0 段名 shadow0 → shadow，与 shadowPassName() 同名）⟹ 含阴影段的图摘要内容变了；
	// attachmentTableHash 与不含阴影段的 graph[0] 逐位不变。
	// 2026-12-23 再录 graph[3] 一枚 activeGraphHash：「砍旧退化链」后 AO 只剩 RTAO 一条通道，
	// 汇编图里那条 ao pass 的 name/state 恒被 `ao.rtao` plan 改成 rtao 并多一条 gbuffer_normal
	// 输入边 ⟹ 含 AO 段的图摘要内容变了（graph[0..2] 与全部 attachmentTableHash 逐位不变）。
	// 2026-12-24 W-D1 再录**四枚** attachmentTableHash（activeGraphHash 四枚逐位不变）：
	// `visitAttachmentFields` 尾追加 `mipLevels` / `usage` / `descriptorCount` / 每项描述符的
	// `mipLevel+mipCount+type+layout`（图属 RT 多 mip/多描述符能力单元）⟹ 每个附件都多进
	// 默认值字段。旧→新：1241c08df58003fe→813dcb1c8b4d2546、10ed96a48241ecc3→6724293db144bbd3、
	// bf3055b7771120cb→f51c3e71c90f99bb、19e77cb42c515394→18d5aaf651e15849。
	// 2026-12-24 W-A3c 再录 graph[2] 两枚（含 DI plan 的那张图）：DI 表面历史新增 surf2/3 两张当前
	// 附图 + 两张历史附图 + 两条 commit blit，pass 输入边多 gbuffer_position 与四张表面材质图；
	// activeGraphHash 481e7562296c6eae→7c5b9b7e46a61c3c、attachmentTableHash
	// f51c3e71c90f99bb→c10480387637ae63。其余三张图不含 DI plan，逐位不变。
	// 2026-12-29 阶段 1 批 1B-1 再录 graph[3] 两枚（含默认 di.raster 的那张装配图）：
	// Tiled 光源剔除新增 `di_tile_lights` buffer 附件 + `hi_z` / `di_tile_cull` 两枚 pass +
	// light/transparent 读边；activeGraphHash 2ef319fbe9eba1b7→bb9a7618708dc814、
	// attachmentTableHash 18d5aaf651e15849→1a2a86702e9159e5。其余三张图不含 di plan，逐位不变。
	// 2026-12-29 阶段 3 批 3B 再录 graph[3] 一枚 activeGraphHash：不透明 light pass 新增 `hi_z`
	// sampleRead 输入边（Top-2 点光 Hi-Z 屏幕空间近场接触阴影读 mip0 深度）；只变边不变附件 ⟹
	// attachmentTableHash 四枚逐位不变，graph[0..2] 不含 di plan 逐位不变。
	// 旧→新：bb9a7618708dc814→7f0e47e1eb8db499。
	// 2026-12-30 阶段 1 再录**四枚** attachmentTableHash（activeGraphHash 四枚逐位不变）：
	// `visitAttachmentFields` 尾追加 `extentBase` 一格（图属 RT「跟随上屏 extent」档，
	// 模型扩展导致，不是画面变化）⟹ 每个附件都多进一个默认值字段。
	// 旧→新：813dcb1c8b4d2546→024e5fdb0a10f762、6724293db144bbd3→87d7a1a4e47178a7、
	// c10480387637ae63→04c5c980a9c7daeb、1a2a86702e9159e5→13448c74274db413。
	// 2027-01-01 阶段 3 P1 再录 graph[3] 一枚 attachmentTableHash：无条件 shadow 基图拓扑迁入
	// Lua base plan（`builtin_deferred.lua`）后，终图附件序 = base plan（deferred + shadow_map）
	// 再追加 reserved（旧序 = deferred + reserved + shadow_map）⟹ 仅 graph[3]（装配图，含
	// reserved）表摘要变；graph[0..2] 与四枚 activeGraphHash 逐位不变（pass 序未变）。
	// 旧→新：13448c74274db413→c913e16eadf49a27。
	static constexpr std::array<std::string_view, 4> kActiveAnchors{
		{"cbd2ed688eb195b8", "36751babcbd902dc", "7c5b9b7e46a61c3c", "7f0e47e1eb8db499"}};
	static constexpr std::array<std::string_view, 4> kAttachmentAnchors{
		{"024e5fdb0a10f762", "87d7a1a4e47178a7", "04c5c980a9c7daeb", "c913e16eadf49a27"}};
	const auto graphs = hashAnchorGraphs();
	REQUIRE(graphs.size() == kActiveAnchors.size());  // 夹具漂了先在这里红，别拿错锚
	for (size_t i = 0; i < graphs.size(); ++i) {
		CHECK_MESSAGE(rgActiveGraphHash(graphs[i]) == kActiveAnchors[i],
			"graph[" << i << "] activeGraphHash 字节变了（实际 "
			<< rgActiveGraphHash(graphs[i]) << "）");
		CHECK_MESSAGE(rgAttachmentTableHash(graphs[i]) == kAttachmentAnchors[i],
			"graph[" << i << "] attachmentTableHash 字节变了（实际 "
			<< rgAttachmentTableHash(graphs[i]) << "）");
	}
}

}  // namespace Knodax
