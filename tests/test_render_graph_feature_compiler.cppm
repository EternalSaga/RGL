module;
/**
 * test_render_graph_feature_compiler —— S1 特性契约（plan/ops）的等价性与拒绝面
 *
 * 被测 = kdx/scene/render_graph/render_graph_feature_compiler.cppm + :impl：
 *   ① 简单特性的 plan/ops **形状 golden**（真 deferred 图 + 无条件 shadow 段上逐字段钉死：
 *      附件规格 / pass 插入位置 / 消费者只被动一条边 / 纯增量 / 可编译）。旧装饰器已全部退场
 *      （最后一枚 `decorateAoApplyPass` = 长程计划 §7 T7b2b2，2026-12-08）⟹ 「与旧函数逐字段
 *      相同」那种等价基准已经没有对照物，形状源改由测试侧字面量承担；
 *   ② adoptFeature / adoptIntentSlot 的生效判定与结构化拒绝；
 *   ③ applyFeaturePlan 的锚点/名字/引用校验（每种 op 都有真实拒绝路径）；
 *   ④ 组 7 = 三枚字段访问器（`:model` 的 `visitXxxFields`）清单的**独立见证**：桥 / 编辑器
 *      摘要 / 本文件与 `test_render_graph_feature_rtgi_plan.cppm` 的 helper 都吃那一份清单，
 *      所以"从清单里删一格"必须靠一份**不来自被测代码**的期望字段名列表才会红；
 *   ⑤ 组 8 = highlight plan（T9a/T9b；T9c 起 plan-only golden）：三张图的 ops / 落图 golden、
 *      两档拒绝面、带申报原值的 `patchStoreOp`、以及 `compileFeatures` **派生配方**
 *      （`RgFeatureCompileResult::highlightPlan`）的字段 golden。
 *
 * 变异红线（除组 7 自述的两条外）：把 `:model` 的任一枚 `visitXxxFields` 删一行 → 组 7 红；
 * 把访问器某一格的 a/b 值传错侧或数组下标写重 → 组 7 的「单格变异」用例红。
 *
 * 纯 CPU：不建 VkDevice，不启动引擎。
 */
#include <doctest/doctest.h>
export module test_render_graph_feature_compiler;

import kdxstd;
import kdxvk;  // vk::ImageLayout（S2c：depth → SRO barrier 断言）
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import runtime_config;
import shadow_config;
import pass_vocabulary;  // kTransmissionCopyState（P2b 透射副本的 compute state 名）

namespace Knodax {
namespace {

/** 与 main:graph 同形的 base（deferred + 无条件 shadow）。 */
RgGraphDesc baseGraph() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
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

/** S3c：默认 RuntimeConfig 的 restir/denoise 门是开的，造「无 RTGI 图」要显式关成合法组合。 */
RuntimeConfig baseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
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

/** 附件逐字段相等（清单 = 主接口 `:model` 的 `visitAttachmentFields`，本文件不再手抄）。
 *
 *  🔴 此前这里手抄一份清单且**漏比 `reserved`**（S4.5 占位标记）⟹ 等价用例对它是**绿的假绿**
 *  （长程计划 §1.2 第 1 条）。它虽只影响「要不要报 warning」与 provenance 标记、不改 barrier /
 *  布局，但 plan 发的是整份 `RgAttachmentDesc`（`appendAttachment` op），漏一格 = 少一份保护。
 *  清单收成一份之后，"漏一格"由本文件末尾那组**独立见证**用例钉住，而不是靠人记得同步四份副本。 */
void checkSameAttachment(const RgAttachmentDesc& a, const RgAttachmentDesc& b, size_t i) {
	visitAttachmentFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "attachment[" << i << "] " << field);
		});
}

/** pass 内一条附件引用逐字段相等（清单 = `visitPassAttachmentFields`；含 `clear.*`）。 */
void checkSamePassAttachment(const RgPassAttachment& a, const RgPassAttachment& b,
	const char* list, size_t i) {
	visitPassAttachmentFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, list << "[" << i << "] " << field);
		});
}

/** pass 逐字段相等（标量清单 = `visitPassFields`；`outputs` / `inputs` 两层由本函数自己循环）。
 *
 *  🔴 此前这里也手抄一份清单，漏比 `entryState` 与 `compute.dispatch` / `compute.groups` 三格
 *  ⟹ 本文件的等价用例对这三格是**绿的假绿**（审计 T1）。现在与桥吃同一个定义。 */
void checkSamePass(const RgPassDesc& a, const RgPassDesc& b, size_t i) {
	visitPassFields(a, b,
		[&](std::string_view field, const auto& x, const auto& y) {
			CHECK_MESSAGE(x == y, "pass[" << i << "] " << field);
		});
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

// ── 字段访问器清单的**独立见证**（长程计划 §4 P1-c / §7 T3）───────────────────────────
//
// ## 为什么这份期望清单必须硬编码在测试里
// 桥 / 编辑器摘要 / 两份测试 helper 现在都吃 `:model` 的三枚 `visitXxxFields` ⟹ 字段只有**一份
// 定义**。但"只有一份定义"本身不是判据：**从那份定义里删一格，四处消费同时少一格**，而前面所有
// 逐字段等价断言照样全绿（两边都少了同一格 = 谁也没发现）。所以这里放一份**只活在测试里**的
// 期望清单：它不参与任何生产逻辑，唯一用途是「访问器删一格 ⟹ 收集到的名字少一项 ⟹ 红」。
// 🔴 不许把它抄回生产代码（抄回去 = 又长出第二份清单，见证当场失效）。
//
// ## 变异红线（本组用例的存在理由）
// - 删 `visitAttachmentFields` / `visitPassAttachmentFields` / `visitPassFields` 里**任一行**
//   → 对应那条「字段清单」CHECK 红（名字数与顺序逐项对账）；
// - 把某一格的索引写错（`viewport[2]` 写成 `viewport[1]`）或把 a 的值当 b 的值传
//   → 对应那条「单格变异必须被看见」红（差异格恰好只有被改的那一格）。

/** 每格都**非默认**的附件声明：默认值会让"比错了格 / 传错了侧"恰好相等，判据就抓不到了。
 *  ⚠ 本夹具只喂字段访问器、不进 `compileRenderGraph`，所以逐格非默认优先于「按 kind 合法」
 *  （`storageImage`/`history` 与 `depthOffscreen` 本来也不同档共存，`resident` 同理；
 *  两枚描述符同样非默认且互不相同——长度、类型、布局、mip 段各一格）。 */
RgAttachmentDesc fullAttachment() {
	return RgAttachmentDesc{.name = "probe_attachment", .kind = RgAttachmentKind::depthOffscreen,
		.format = "d32_sfloat", .extent = {32u, 16u}, .extentScale = 0.25f,
		.extentBase = RgAttachmentExtentBase::swapchain, .history = true,
		.storageImage = true, .reserved = true, .resident = true, .mipLevels = 4u,
		.usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
		.descriptors = {
			RgAttachmentDescriptorDesc{.mipLevel = 1u, .mipCount = 2u,
				.type = vk::DescriptorType::eSampledImage,
				.layout = vk::ImageLayout::eShaderReadOnlyOptimal},
			RgAttachmentDescriptorDesc{.mipLevel = 3u, .mipCount = 2u,
				.type = vk::DescriptorType::eStorageImage, .layout = vk::ImageLayout::eGeneral},
		}};
}

/** 每格都非默认的一条 pass 附件引用（含 `clear` 六格）。 */
RgPassAttachment fullPassAttachment() {
	return RgPassAttachment{.attachment = "probe_ref", .usage = RgUsage::storageImageWrite,
		.loadOp = RgLoadOp::load, .storeOp = RgStoreOp::dontCare,
		.clear = RgClearValue{.color = {0.25f, 0.5f, 0.75f, 1.0f}, .depth = 0.125f}};
}

/** 每格都非默认的 pass 声明（compute 四格走 explicitGroups 档：dispatch 与组数都非默认）。 */
RgPassDesc fullPass() {
	return RgPassDesc{.name = "probe_pass", .kind = RgPassKind::compute, .state = "probe_state",
		.entryState = "probe_entry_variant", .drawSource = "probe_segment",
		.viewport = {1u, 2u, 3u, 4u},
		.compute = RgComputeDesc{.workgroup = {4u, 2u, 1u},
			.dispatch = RgComputeDispatch::explicitGroups, .sizeFrom = "probe_size_from",
			.groups = {3u, 5u, 7u}},
		.outputs = {fullPassAttachment()}, .inputs = {fullPassAttachment()}};
}

/** 🔴 期望字段清单（**只活在测试里**，与 `:model` 的三枚访问器逐格对账）。 */
constexpr std::array<std::string_view, 22> kExpectedAttachmentFields{{"name", "kind", "format",
	"extent[0]", "extent[1]", "extentScale", "history", "storageImage", "reserved", "resident",
	"mipLevels", "usage", "descriptorCount", "descriptors.mipLevel", "descriptors.mipCount",
	"descriptors.type", "descriptors.layout", "descriptors.mipLevel", "descriptors.mipCount",
	"descriptors.type", "descriptors.layout", "extentBase"}};
constexpr std::array<std::string_view, 9> kExpectedPassAttachmentFields{{"attachment", "usage",
	"loadOp", "storeOp", "clear.color[0]", "clear.color[1]", "clear.color[2]", "clear.color[3]",
	"clear.depth"}};
constexpr std::array<std::string_view, 17> kExpectedPassFields{{"name", "kind", "state",
	"entryState", "drawSource", "viewport[0]", "viewport[1]", "viewport[2]", "viewport[3]",
	"compute.dispatch", "compute.workgroup[0]", "compute.workgroup[1]", "compute.workgroup[2]",
	"compute.sizeFrom", "compute.groups[0]", "compute.groups[1]", "compute.groups[2]"}};

/** 把收集到的字段名拼成一行（失败时直接看清单，不用数下标）。 */
std::string joinFieldNames(const std::vector<std::string>& names) {
	std::string text;
	for (const auto& name : names) {
		if (!text.empty())
			text += ", ";
		text += name;
	}
	return text;
}

/**
 * 逐格比对（先钉长度：少一格 / 多一格 / 顺序变了都在这里点名，且打出实际清单）。
 * 同一个函数也服务「变异可见性」：那时期望清单就是"只有被改的那一格"。
 */
void checkFieldNames(const std::vector<std::string>& actual,
	std::span<const std::string_view> expected, std::string_view who) {
	REQUIRE_MESSAGE(actual.size() == expected.size(), who << " 字段数 = " << actual.size()
		<< "，期望 " << expected.size() << "；实际清单 [" << joinFieldNames(actual) << "]");
	for (size_t i = 0; i < expected.size(); ++i) {
		const bool sameCell = i < actual.size() && actual[i] == expected[i];
		CHECK_MESSAGE(sameCell, who << " 第 " << i << " 格期望 '" << expected[i] << "'，实得 '"
			<< (i < actual.size() ? actual[i] : std::string{"<缺>"}) << "'");
	}
}

/** 用访问器收集字段名与顺序（同一个对象传两侧 ⟹ 名字只由访问器决定）。 */
std::vector<std::string> attachmentFieldNames(const RgAttachmentDesc& attachment) {
	std::vector<std::string> names;
	visitAttachmentFields(attachment, attachment,
		[&](std::string_view field, const auto&, const auto&) { names.emplace_back(field); });
	return names;
}

/** @see attachmentFieldNames（pass 附件引用版）。 */
std::vector<std::string> passAttachmentFieldNames(const RgPassAttachment& ref) {
	std::vector<std::string> names;
	visitPassAttachmentFields(ref, ref,
		[&](std::string_view field, const auto&, const auto&) { names.emplace_back(field); });
	return names;
}

/** @see attachmentFieldNames（pass 标量版）。 */
std::vector<std::string> passFieldNames(const RgPassDesc& pass) {
	std::vector<std::string> names;
	visitPassFields(pass, pass,
		[&](std::string_view field, const auto&, const auto&) { names.emplace_back(field); });
	return names;
}

/** 两侧**值不同**的字段名（顺序 = 访问器序）。抓的是"某一格根本没送到访客"或送错侧/送错下标。 */
std::vector<std::string> attachmentDiffFields(const RgAttachmentDesc& a, const RgAttachmentDesc& b) {
	std::vector<std::string> names;
	visitAttachmentFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		if (!(x == y))
			names.emplace_back(field);
	});
	return names;
}

/** @see attachmentDiffFields（pass 附件引用版）。 */
std::vector<std::string> passAttachmentDiffFields(const RgPassAttachment& a,
	const RgPassAttachment& b) {
	std::vector<std::string> names;
	visitPassAttachmentFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		if (!(x == y))
			names.emplace_back(field);
	});
	return names;
}

/** @see attachmentDiffFields（pass 标量版）。 */
std::vector<std::string> passDiffFields(const RgPassDesc& a, const RgPassDesc& b) {
	std::vector<std::string> names;
	visitPassFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		if (!(x == y))
			names.emplace_back(field);
	});
	return names;
}

/** 按名字找 pass 的下标（没有 = npos）。 */
size_t indexOfPass(const RgGraphDesc& desc, std::string_view name) {
	const auto it = std::ranges::find_if(desc.passes,
		[&](const RgPassDesc& p) { return p.name == name; });
	return it == desc.passes.end() ? std::string_view::npos
		: static_cast<size_t>(it - desc.passes.begin());
}

/** 按名字找某 pass 的一条 output（没有 = nullptr）。 */
const RgPassAttachment* outputOf(const RgPassDesc& pass, std::string_view attachment) {
	const auto it = std::ranges::find_if(pass.outputs,
		[&](const RgPassAttachment& o) { return o.attachment == attachment; });
	return it == pass.outputs.end() ? nullptr : &*it;
}

/** `compileRenderGraph` 的失败侧描述（成功时给空串：CHECK_MESSAGE 只在红的时候才求值它）。 */
template <typename Result>
std::string errOf(const Result& result) {
	return result ? std::string{} : result.error().describe();
}

/** 某附件在表里的下标（没有 = npos）。 */
size_t indexOfAttachment(const RgGraphDesc& desc, std::string_view name) {
	const auto it = std::ranges::find_if(desc.attachments,
		[&](const RgAttachmentDesc& a) { return a.name == name; });
	return it == desc.attachments.end() ? std::string_view::npos
		: static_cast<size_t>(it - desc.attachments.begin());
}

/** 自定义骨架：geometry 写 scene_hdr + depth（depth 的 storeOp 按档给），tonemap 采色上屏。 */
RgGraphDesc consumerSkeleton(RgStoreOp depthStoreOp) {
	RgGraphDesc d;
	d.attachments = {
		RgAttachmentDesc{.name = "swapchain", .kind = RgAttachmentKind::swapchain},
		RgAttachmentDesc{.name = std::string{kDepthName}, .kind = RgAttachmentKind::depth},
		RgAttachmentDesc{.name = std::string{kSceneHdrName},
			.kind = RgAttachmentKind::offscreen, .format = std::string{kSceneHdrFormat}},
	};
	d.passes = {
		RgPassDesc{.name = "geometry", .state = "opaque", .drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = std::string{kSceneHdrName},
					.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::clear,
					.storeOp = depthStoreOp}}},
		RgPassDesc{.name = "tonemap", .kind = RgPassKind::drawLight, .state = "tonemap",
			.outputs = {RgPassAttachment{.attachment = "swapchain",
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {RgPassAttachment{.attachment = std::string{kSceneHdrName},
				.usage = RgUsage::sampleRead}}},
	};
	return d;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：plan/ops 的形状契约 + 与旧装饰器的逐字段等价。旧装饰器每退场一枚，它那条等价就换成
// golden 期望形状（期望值写在测试里，不从实现反推）：velocity 两枚（T5）+ contact_shadow /
// point_shadows / ao.rtao 三枚（T6）+ ssr（T7a）+ taa 与其 depth 补丁两枚（T7b1）。
// 本组**只剩** ao_apply 一条等价，随 T7b2 换。
// ═══════════════════════════════════════════════════════════════════════════
//
// 🔴 P2-a（2026-12-08，长程计划 §7 T5）删掉了 `decorateVelocityPass` / `decorateVelocitySkinnedPass`
// （生产路径早已只走 `compileFeatures` / `adoptFeature`，这两枚只剩测试基准）。它们那两条"逐字段
// 等价"因此没有对照物了 ⟹ 换成**golden 期望形状**：期望值写在测试里（不是从 plan 反推），
// 判的还是同一批契约——附件名/格式、pass 落在 tonemap 之前、depth 按角色反查 + 前驱 store 补丁、
// skinned prepass 紧跟 velocity、给 tonemap 追加 depth 读边（债-213 那条布局交接）。
// ⚠ 代价说清楚：等价判据能抓"plan 与旧装饰器不同"，golden 只能抓"plan 与**测试记的形状**不同"。
// 两者都抓不到"形状本身一开始就错"，而 golden 还多一条漂法（改 plan 的人顺手改期望）。
// 兜住它的是：① 每条断言都点名是哪个字段（改错一侧时另一侧红）；② 整图可编译的阳性锚点；
// ③ `test_render_graph.cppm` 那组行为/次序用例（改 plan 不会让它们跟着变绿）。

TEST_CASE("velocity plan 的形状契约（golden）：附件规格 + 全屏 pass 紧贴 tonemap 之前 + 纯增量") {
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());

	// ① 附件：只多一张，规格 = 契约（offscreen + rgba16_sfloat，不是 history、不是 storage）。
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t attIdx = indexOfAttachment(d, kVelocityName);
	REQUIRE(attIdx != std::string_view::npos);
	CHECK(attIdx == d.attachments.size() - 1);  // appendAttachment = 表末（槽位 = 声明序）
	const auto& att = d.attachments[attIdx];
	CHECK(att.kind == RgAttachmentKind::offscreen);
	CHECK(att.format == std::string{kVelocityFormat});
	CHECK_FALSE(att.history);       // 速度场每帧全量重算，不跨帧携带状态
	CHECK_FALSE(att.storageImage);  // 采样附件，不是 compute 写

	// ② pass：一条全屏 drawLight，**紧贴 tonemap 之前**（锚点 = 写 swapchain 且采色的那个 pass）。
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t velIdx = indexOfPass(d, kVelocityPassName);
	REQUIRE(velIdx != std::string_view::npos);
	CHECK(velIdx + 1 == indexOfPass(d, "tonemap"));
	const auto& vel = d.passes[velIdx];
	CHECK(vel.kind == RgPassKind::drawLight);
	CHECK(vel.state == "velocity");
	CHECK(vel.drawSource.empty());  // 全屏 pass 不吃 draw 段
	// 🔴 输入**只有** depth：本 pass 一旦采色附件，`sampledColorName` 就会把它认成"消费成片的点"，
	// 后续 taa / highlight 的锚点搜索会认错位置（这条纪律是注释里的，机器判据只有这一格）。
	REQUIRE(vel.inputs.size() == 1);
	CHECK(vel.inputs[0].attachment == std::string{kDepthName});
	CHECK(vel.inputs[0].usage == RgUsage::sampleRead);
	REQUIRE(vel.outputs.size() == 1);
	CHECK(vel.outputs[0].attachment == std::string{kVelocityName});
	CHECK(vel.outputs[0].usage == RgUsage::colorWrite);
	CHECK(vel.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(vel.outputs[0].storeOp == RgStoreOp::store);

	// ③ 纯增量：除"表末多一张 + tonemap 前多一条"之外，图里其余 pass/附件**逐字段不动**
	//    （旧装饰器"不改任何消费者的输入"这条契约的现代表达——plan 不发 redirectInput）。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == velIdx)
			++j;
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ④ 阳性锚点：整图可编译（读先于写、布局链自洽）。缺了它，上面这些格可能钉的是一张废图。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("velocity plan 的前驱 depth 补丁（golden）：按角色反查写者并把它的 storeOp 补成 store") {
	// 内建 deferred 图的 depth 写者本来就 store，看不出这条补丁；换自定义骨架（depth 按
	// "后续无人用"声明 dontCare）才判得出来。**不补 = compile 拒**（读前置的那次写必须 store），
	// 所以这里正反两半各钉一次：补丁落对了 → compile 过；手工退回 dontCare → compile 点名 depth。
	RgGraphDesc d = consumerSkeleton(RgStoreOp::dontCare);
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());

	// ① depth 名是**按角色反查**到的（这张骨架的 depth 附件恰好叫 "depth"，所以还要看第二格：
	//    补丁打在真正写它的那条 pass 上，而不是照内建图硬编码 "geometry"）。
	const auto* vel = findPass(d, kVelocityPassName);
	REQUIRE(vel != nullptr);
	REQUIRE(vel->inputs.size() == 1);
	CHECK(vel->inputs[0].attachment == std::string{kDepthName});
	const auto* writer = findPass(d, "geometry");
	REQUIRE(writer != nullptr);
	const auto* patched = outputOf(*writer, kDepthName);
	REQUIRE(patched != nullptr);
	CHECK(patched->storeOp == RgStoreOp::store);  // 原来 = dontCare，被 patchStoreOp 改掉

	// ② 补齐后可编译；把那一格退回 dontCare（= 删掉 plan 里那条补丁 op 的现场）compile 必拒。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
	RgGraphDesc unpatched = d;
	const size_t writerIdx = indexOfPass(unpatched, "geometry");
	REQUIRE(writerIdx != std::string_view::npos);
	auto& outputs = unpatched.passes[writerIdx].outputs;
	const auto it = std::ranges::find_if(outputs,
		[&](const RgPassAttachment& o) { return o.attachment == std::string{kDepthName}; });
	REQUIRE(it != outputs.end());
	it->storeOp = RgStoreOp::dontCare;
	const auto bad = compileRenderGraph(unpatched);
	CHECK_FALSE(bad.has_value());
	if (!bad)
		CHECK_MESSAGE(bad.error().message.find("depth") != std::string::npos,
			bad.error().message);
}

TEST_CASE("velocity_skinned plan 的形状契约（golden）：prepass 紧跟 velocity + 给消费者补 depth 读边") {
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());
	const size_t velIdx = indexOfPass(d, kVelocityPassName);
	REQUIRE(velIdx != std::string_view::npos);
	REQUIRE_FALSE(applyPlanned(d, "velocity_skinned").refused());

	// ① 只多一条 pass，且**紧跟** velocity：全屏 pass 先 clear + 写全部像素的相机速度，本 pass
	//    再 load + 只覆盖蒙皮像素。（它在 denoise_pack 之前这条由 `test_render_graph.cppm` 的
	//    去噪尾用例钉——本文件的 base 图没有 pack。）
	REQUIRE(d.passes.size() == base.passes.size() + 2);
	const size_t skIdx = indexOfPass(d, kVelocitySkinnedPassName);
	REQUIRE(skIdx != std::string_view::npos);
	CHECK(skIdx == velIdx + 1);
	const auto& sk = d.passes[skIdx];
	CHECK(sk.kind == RgPassKind::drawMesh);
	CHECK(sk.state == std::string{kVelocitySkinnedPassName});
	CHECK(sk.drawSource == "opaque");  // 执行器按 objectSkin 过滤到只有蒙皮对象
	REQUIRE(sk.outputs.size() == 2);
	CHECK(sk.outputs[0].attachment == std::string{kVelocityName});
	CHECK(sk.outputs[0].usage == RgUsage::colorWrite);
	CHECK(sk.outputs[0].loadOp == RgLoadOp::load);   // 半覆盖：不清屏
	CHECK(sk.outputs[0].storeOp == RgStoreOp::store);
	CHECK(sk.outputs[1].attachment == std::string{kDepthName});
	// 🔴 depth 必须是**渲染附件**（depthWrite）而不是 sampleRead：只有挂进渲染通道才有深度测试
	//    （EQUAL 由 StateKit 给），写不写深度才是 depthWrite=false 那侧决定的。
	CHECK(sk.outputs[1].usage == RgUsage::depthWrite);
	CHECK(sk.outputs[1].loadOp == RgLoadOp::load);
	CHECK(sk.outputs[1].storeOp == RgStoreOp::store);
	REQUIRE(sk.inputs.empty());

	// ② 布局交接（债-213）：本 pass 把 depth 留在 DSAO，而图外的 FSR 要 ShaderReadOnly ⟹
	//    给最终消费者**追加**一条 depth 的 sampleRead，让图在它之前插回布局转换。
	const auto* tonemap = findPass(d, "tonemap");
	REQUIRE(tonemap != nullptr);
	const size_t depthReads = static_cast<size_t>(std::ranges::count_if(tonemap->inputs,
		[&](const RgPassAttachment& in) { return in.attachment == std::string{kDepthName}; }));
	CHECK_MESSAGE(depthReads == 1, "tonemap 的 depth 读边不是恰好一条：" << depthReads);
	// 色输入仍是 scene_hdr（本特性不换交付路径，只加一条读边）。
	CHECK(tonemap->inputs[0].attachment == std::string{kSceneHdrName});

	// ③ 反向半边：图里没有 velocity pass = 无从落笔，结构化拒绝且**不动图**。
	RgGraphDesc lone = baseGraph();
	const auto before = lone.passes.size();
	const auto beforeAtts = lone.attachments.size();
	CHECK(applyPlanned(lone, "velocity_skinned").code == RgRefusalCode::missingFeature);
	CHECK(lone.passes.size() == before);
	CHECK(lone.attachments.size() == beforeAtts);

	// ④ 阳性锚点：整图可编译。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

// ── P2-b（2026-12-08，长程计划 §7 T6）：contact_shadow / point_shadows / ao.rtao 三枚旧装饰器
// 连同主接口声明退场 ⟹ 它们那三条「逐字段等价」没有对照物了（旧 `decorateXxx` 如今只剩
// ssr / taa / ao_apply 三枚等价 + RTGI 的两枚形状源）。下面换成 **golden 期望形状**：期望值写在
// 测试里，不是从 plan 反推。代价与 T5（velocity）那条同口径说清楚：等价判据能抓「plan 与旧装饰器
// 不同」，golden 只能抓「plan 与**测试记的形状**不同」，两者都抓不到「形状本身一开始就错」。
// 兜住它的三件事：
//  ① 「其余 pass / 附件逐字段不动」用的是与桥同一个字段访问器清单（组 7 那份独立见证钉着它）
//     ⟹ 纯增量特性一旦多改一格（给 light 的既有输入动了手、或把色附件插到首位）就红；
//  ② 整图可编译的阳性锚点（golden 可能钉的是一张本来就编译不过的图）；
//  ③ 行为面不在本文件重复：幂等、两条锚点拒绝的拒绝码与「拒绝不许改图」、前驱 depth store 补丁
//     按档分流 → `tests/test_render_graph.cppm` 的「P2-b 接触阴影 / 点光硬阴影」与「ao.rtao」两组。
// ⚠ 本文件这三条一律用**字面量**写 state 名（"contact_shadow" / "point_shadow" / "rtao"）：
//   state 名住 `pass_vocabulary`，本文件不 import 它（词表漂移由 test_render_graph / test_state_kit
//   那两组钉），而这里要钉的是「plan 写进图的那格是什么」。

TEST_CASE("contact_shadow plan 的形状契约（golden）：附件挂表末 + pass 紧贴 light 之前 + light 末尾"
	"追加，ss / rt 两档的**唯一**差别 = depth 那条 sampleRead") {
	// 为什么用 baseGraph()（deferred + 无条件 shadow）而不是裸 deferred 图：插入点按**名字**定位
	// （anchor="light"），而阴影 pass 全插在 light 之前、条数随档变化 ⟹ 这份图替本文件钉住
	// 「plan 不靠下标算插入点」（把 anchor 换成下标在这里必红）。
	const RgGraphDesc base = baseGraph();
	RgGraphDesc ss = baseGraph();
	RgGraphDesc rt = baseGraph();
	REQUIRE_FALSE(applyPlanned(ss, "contact_shadow.ss").refused());
	REQUIRE_FALSE(applyPlanned(rt, "contact_shadow.rt").refused());

	// ① 附件：两档各只多一张，挂在表末（appendAttachment 的落点 = 声明序 = 槽位）
	for (auto* d : {&ss, &rt}) {
		REQUIRE(d->attachments.size() == base.attachments.size() + 1);
		const size_t attIdx = indexOfAttachment(*d, kContactShadowName);
		REQUIRE(attIdx != std::string_view::npos);
		CHECK(attIdx == d->attachments.size() - 1);
		const auto& att = d->attachments[attIdx];
		CHECK(att.kind == RgAttachmentKind::offscreen);
		CHECK(att.format == std::string{kContactShadowFormat});
		CHECK_FALSE(att.history);        // 每帧重算，不跨帧携带状态
		CHECK_FALSE(att.storageImage);   // 采样附件，不是 compute 写
	}

	// ② pass：一条全屏 drawLight，**紧贴 light 之前**（锚点 = kind=drawLight 且 state=light）
	REQUIRE(ss.passes.size() == base.passes.size() + 1);
	REQUIRE(rt.passes.size() == ss.passes.size());
	const size_t ssIdx = indexOfPass(ss, kContactShadowPassName);
	const size_t rtIdx = indexOfPass(rt, kContactShadowPassName);
	REQUIRE(ssIdx != std::string_view::npos);
	CHECK(ssIdx == rtIdx);  // 两档落点相同（差别只在输入，不在位置）
	CHECK(ssIdx + 1 == indexOfPass(ss, "light"));
	CHECK(rtIdx + 1 == indexOfPass(rt, "light"));
	const auto* ssPass = findPass(ss, kContactShadowPassName);
	const auto* rtPass = findPass(rt, kContactShadowPassName);
	REQUIRE(ssPass != nullptr);
	REQUIRE(rtPass != nullptr);
	CHECK(ssPass->kind == RgPassKind::drawLight);
	CHECK(ssPass->state == "contact_shadow");  // = ShaderRegistry 的固定全屏条目名
	CHECK(ssPass->drawSource.empty());         // 全屏 pass 不吃 draw 段
	REQUIRE(ssPass->outputs.size() == 1);
	CHECK(ssPass->outputs[0].attachment == std::string{kContactShadowName});
	CHECK(ssPass->outputs[0].usage == RgUsage::colorWrite);
	CHECK(ssPass->outputs[0].loadOp == RgLoadOp::clear);
	CHECK(ssPass->outputs[0].storeOp == RgStoreOp::store);
	// 🔴 clear **1.0** = 「无遮挡 = 全亮」这个语义的零元（清 0 = 整屏直接光归零）。消费者把它
	//    乘进阴影因子，所以这一格是画面判据，不是装饰细节。
	CHECK(ssPass->outputs[0].clear.color[0] == 1.0f);
	CHECK(ssPass->outputs[0].clear.color[1] == 1.0f);
	CHECK(ssPass->outputs[0].clear.color[2] == 1.0f);

	// ③ 两档的**唯一**形态差别 = 那条档相关的 depth 读边（ss 档的 SPV 采 depthTex，rt 档不采）。
	//    写法 = 把 ss 那条末尾输入摘掉后与 rt 的 pass **逐字段全等** ⟹ "唯一"是机器判据而不是
	//    文案（多一处不同 → checkSamePass 红；少一条 → inputs size 红）。
	REQUIRE(ssPass->inputs.size() == 3);
	REQUIRE(rtPass->inputs.size() == 2);
	CHECK(ssPass->inputs[0].attachment == std::string{kGBufferPositionName});
	CHECK(ssPass->inputs[1].attachment == std::string{kGBufferNormalName});
	CHECK(ssPass->inputs[2].attachment == std::string{kDepthName});  // 按 usage 反查到的那张
	CHECK(ssPass->inputs[2].usage == RgUsage::sampleRead);
	RgPassDesc ssMinusDepth = *ssPass;
	ssMinusDepth.inputs.pop_back();
	checkSamePass(ssMinusDepth, *rtPass, 0);

	// ④ 消费者接线：light 的 inputs **末尾**多一条，既有输入一条不少、次序不动。
	//    🔴 排首位会让下游 taa / ao_apply / ssr 装饰按「首个 sampleRead 色附件」把接触阴影图认成
	//    场景色（contact_shadow 是 offscreen ⟹ 按 isColorAttachment 判色）。
	const size_t lightIdx = indexOfPass(ss, "light");
	REQUIRE(lightIdx >= 1);
	const auto& lightSs = ss.passes[lightIdx];
	const auto& lightBase = base.passes[lightIdx - 1];
	REQUIRE(lightSs.inputs.size() == lightBase.inputs.size() + 1);
	for (size_t i = 0; i < lightBase.inputs.size(); ++i)
		checkSamePassAttachment(lightBase.inputs[i], lightSs.inputs[i], "light.inputs", i);
	CHECK(lightSs.inputs.back().attachment == std::string{kContactShadowName});
	CHECK(lightSs.inputs.back().usage == RgUsage::sampleRead);
	CHECK(std::ranges::count_if(lightSs.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kContactShadowName};
	}) == 1);  // 恰好一条（重复落图的幂等由 test_render_graph 那组钉，这里只保证不双写）

	// ⑤ 纯增量：除「表末多一张附件 + light 前多一条 pass + light 末尾多一条输入」之外，图里其余
	//    pass / 附件**逐字段不动**（旧装饰器「不改任何消费者的其它边」的现代表达）。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == ssIdx)
			++j;
		if (j == lightIdx) {  // light 那条的输入已在 ④ 逐格比过；这里比其余字段（含名字本身）
			visitPassFields(base.passes[i], ss.passes[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "base pass[" << i << "] " << field);
				});
			++j;
			continue;
		}
		checkSamePass(base.passes[i], ss.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], ss.attachments[i], i);

	// ⑥ 阳性锚点：两档各自整图可编译（读先于写、布局链自洽）。
	const auto ssCompiled = compileRenderGraph(ss);
	CHECK_MESSAGE(ssCompiled.has_value(), errOf(ssCompiled));
	const auto rtCompiled = compileRenderGraph(rt);
	CHECK_MESSAGE(rtCompiled.has_value(), errOf(rtCompiled));
}

TEST_CASE("point_shadows plan 的形状契约（golden）：与 contact_shadow 同形且**不读 depth**，"
	"两条读边各加各的互不覆盖") {
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	REQUIRE_FALSE(applyPlanned(d, "point_shadows.rt").refused());

	// ① 附件：rgba8_unorm（四通道 = 前向灯槽 0..3），挂表末；与 contact_shadow 那张不同规格。
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t attIdx = indexOfAttachment(d, kPointShadowName);
	REQUIRE(attIdx != std::string_view::npos);
	CHECK(attIdx == d.attachments.size() - 1);
	CHECK(d.attachments[attIdx].format == std::string{kPointShadowFormat});
	CHECK(d.attachments[attIdx].format != std::string{kContactShadowFormat});

	// ② pass：紧贴 light 之前。本 pass 只 Load G-buffer + 追 TLAS，**没有** ss 档那档深度步进
	//    ⟹ 没有 wantsDepthInput 这一说，也**不碰任何 storeOp**（纯增量 = 门关逐位不变的前提）。
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t psIdx = indexOfPass(d, kPointShadowPassName);
	REQUIRE(psIdx != std::string_view::npos);
	CHECK(psIdx + 1 == indexOfPass(d, "light"));
	const auto& ps = d.passes[psIdx];
	CHECK(ps.kind == RgPassKind::drawLight);
	CHECK(ps.state == "point_shadow");
	CHECK(ps.drawSource.empty());
	REQUIRE(ps.outputs.size() == 1);
	CHECK(ps.outputs[0].attachment == std::string{kPointShadowName});
	CHECK(ps.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(ps.outputs[0].storeOp == RgStoreOp::store);
	CHECK(ps.outputs[0].clear.color[0] == 1.0f);  // 同 contact_shadow：无遮挡 = 全亮的零元
	REQUIRE(ps.inputs.size() == 2);
	CHECK(ps.inputs[0].attachment == std::string{kGBufferPositionName});
	CHECK(ps.inputs[1].attachment == std::string{kGBufferNormalName});

	// ③ 消费者：light 末尾恰好一条 point_shadow。
	const size_t lightIdx = indexOfPass(d, "light");
	const auto& light = d.passes[lightIdx];
	REQUIRE(light.inputs.size() == base.passes[lightIdx - 1].inputs.size() + 1);
	CHECK(light.inputs.back().attachment == std::string{kPointShadowName});
	CHECK(light.inputs.back().usage == RgUsage::sampleRead);
	CHECK(std::ranges::count_if(light.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kPointShadowName};
	}) == 1);

	// ③b 纯增量：除「表末多一张附件 + light 前多一条 pass + light 末尾多一条输入 +
	//     transparent 末尾多一条 point_shadow 输入（P2b：透射分支要接收点光可见度）」之外
	//     全图不动（与 contact 那条同一条判据；旧函数的等价用例比的正是这个，删掉就是净减覆盖）。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == psIdx)
			++j;
		// light 与 transparent 是消费者：各多一条输入（下面单独断言），标量字段仍逐项比。
		if (j == lightIdx || base.passes[i].name == "transparent") {
			visitPassFields(base.passes[i], d.passes[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "base pass[" << i << "] " << field);
				});
			++j;
			continue;
		}
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	// P2b：透明段恰好一条 point_shadow 输入（排在既有输入末尾）。
	{
		const size_t trIdx = indexOfPass(d, "transparent");
		const size_t baseTrIdx = indexOfPass(base, "transparent");
		REQUIRE(trIdx != std::string_view::npos);
		REQUIRE(baseTrIdx != std::string_view::npos);
		REQUIRE(d.passes[trIdx].inputs.size() == base.passes[baseTrIdx].inputs.size() + 1);
		CHECK(d.passes[trIdx].inputs.back().attachment == std::string{kPointShadowName});
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ④ 可复合：contact 先落、point 后落，两条 pass 都紧贴 light 之前，两条读边各恰好一条。
	//    锚点都按名字现搜 ⟹ 第二条不会把第一条顶错位（失效形态 = anchor 写成下标 / 改边用错 op）。
	RgGraphDesc both = baseGraph();
	REQUIRE_FALSE(applyPlanned(both, "contact_shadow.ss").refused());
	REQUIRE_FALSE(applyPlanned(both, "point_shadows.rt").refused());
	const size_t bothLight = indexOfPass(both, "light");
	REQUIRE(bothLight >= 2);
	CHECK(both.passes[bothLight - 2].name == std::string{kContactShadowPassName});
	CHECK(both.passes[bothLight - 1].name == std::string{kPointShadowPassName});
	const auto countIn = [](const RgPassDesc& p, std::string_view name) {
		return static_cast<int>(std::ranges::count(p.inputs, std::string{name},
			&RgPassAttachment::attachment));
	};
	CHECK(countIn(both.passes[bothLight], kContactShadowName) == 1);
	CHECK(countIn(both.passes[bothLight], kPointShadowName) == 1);
	// P2b：透明段也恰好一条 point_shadow 读边（两枚特性各加各的，互不覆盖）。
	CHECK(countIn(both.passes[indexOfPass(both, "transparent")], kPointShadowName) == 1);
	CHECK(both.passes[bothLight].inputs.back().attachment == std::string{kPointShadowName});

	// ⑤ 阳性锚点：两张图各自整图可编译。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
	const auto bothCompiled = compileRenderGraph(both);
	CHECK_MESSAGE(bothCompiled.has_value(), errOf(bothCompiled));
}

TEST_CASE("point_shadows 新三档 plan：rt_ssp 与 .rt 图逐字段相同；evssm/hybrid 多两枚节点；幂等；拒绝点名各自 feature id") {
	// I2 Phase 1c：四档共用 planPointShadow 的前半；差别只在拒绝文案的 feature id。
	// 下一批收口第 3 刀：evssm/hybrid 另落 face（graphics）+ 矩链（compute）两枚节点。
	// 变异红线：某档错接到别的 wrapper（或 wrapper 写死 "point_shadows.rt"）→ 拒绝断言红；
	// rt_ssp 图形态分叉（少一条输入 / 附件规格不同）→ checkSameGraph 红。
	const RgGraphDesc base = baseGraph();
	RgGraphDesc rt = baseGraph();
	REQUIRE_FALSE(applyPlanned(rt, "point_shadows.rt").refused());
	{
		RgGraphDesc d = baseGraph();
		REQUIRE_FALSE(applyPlanned(d, "point_shadows.rt_ssp").refused());
		checkSameGraph(rt, d);  // 图形态 = 旧 rt 档，逐字段
		// 幂等：第二次落图 = 成功且无 op（图不变）。
		REQUIRE_FALSE(applyPlanned(d, "point_shadows.rt_ssp").refused());
		checkSameGraph(rt, d);
	}
	for (const char* id : {"point_shadows.evssm", "point_shadows.hybrid"}) {
		RgGraphDesc d = baseGraph();
		const size_t passesBefore = d.passes.size();
		const size_t attachmentsBefore = d.attachments.size();
		REQUIRE_FALSE(applyPlanned(d, id).refused());
		// 两枚图节点（face 在矩链之前、都在 point_shadow 之前）+ 两枚图属 RT。
		const size_t face = indexOfPass(d, kPointEvssmFaceState);
		const size_t moments = indexOfPass(d, kPointEvssmMomentsState);
		const size_t point = indexOfPass(d, kPointShadowPassName);
		REQUIRE(face != std::string_view::npos);
		REQUIRE(moments != std::string_view::npos);
		REQUIRE(point != std::string_view::npos);
		CHECK(face < moments);
		CHECK(moments < point);
		CHECK(d.passes.size() == passesBefore + 3);  // 两枚节点 + point_shadow
		CHECK(d.attachments.size() == attachmentsBefore + 3);  // 两枚外部图 + point_shadow
		// 幂等：第二次落图 = 成功且图不变。
		const size_t passesAfter = d.passes.size();
		REQUIRE_FALSE(applyPlanned(d, id).refused());
		CHECK(d.passes.size() == passesAfter);
	}

	// 缺 deferred light 锚点：拒绝的 feature id 必须是各自实现 id（旧 rt 的文案锚不动）。
	RgGraphDesc noLight = baseGraph();
	const size_t lightIdx = indexOfPass(noLight, "light");
	REQUIRE(lightIdx != std::string_view::npos);
	noLight.passes.erase(noLight.passes.begin() + static_cast<std::ptrdiff_t>(lightIdx));
	for (const char* id : {"point_shadows.rt", "point_shadows.rt_ssp",
			"point_shadows.evssm", "point_shadows.hybrid"}) {
		const auto refusal = applyPlanned(noLight, id);
		CHECK(refusal.code == RgRefusalCode::missingAnchor);
		CHECK_MESSAGE(refusal.feature == id, id);
		CHECK(refusal.anchor == "light");
	}
}

TEST_CASE("A3d-1 diagnostics.material_debug plan：门关不进图 / 门开形状 golden / 幂等 / 拒绝面") {
	const RgGraphDesc base = baseGraph();
	const Fixture fixtureOff = makeFixture(baseRuntime(), ShadowConfig{});
	const auto featOff = std::ranges::find_if(fixtureOff.state.orthogonal,
		[](const RgFeatureState& f) { return f.id == "diagnostics.material_debug"; });
	REQUIRE(featOff != fixtureOff.state.orthogonal.end());
	CHECK_FALSE(featOff->enabled);
	// 门关：compileFeatures 的输出图里没有 material_debug pass / 附件（默认图不变）。
	const auto compiledOff = compileFeatures(base, fixtureOff.catalog, fixtureOff.state,
		fixtureOff.capability);
	REQUIRE_FALSE(compiledOff.refusal.refused());
	auto hasPassNamed = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::any_of(d.passes,
			[&](const RgPassDesc& p) { return p.name == name; });
	};
	auto hasAttNamed = [](const RgGraphDesc& d, std::string_view name) {
		return std::ranges::any_of(d.attachments,
			[&](const RgAttachmentDesc& a) { return a.name == name; });
	};
	CHECK_FALSE(hasPassNamed(compiledOff.desc, "material_debug"));
	CHECK_FALSE(hasAttNamed(compiledOff.desc, "material_debug"));
	// 门开：state 里 enabled + resolve activeFeatures 含它 + compileFeatures 落图且归属正确。
	const auto stateOn = builtinIntent(baseRuntime(), ShadowConfig{}, false, false, true);
	const auto featOn = std::ranges::find_if(stateOn.orthogonal,
		[](const RgFeatureState& f) { return f.id == "diagnostics.material_debug"; });
	REQUIRE(featOn != stateOn.orthogonal.end());
	CHECK(featOn->enabled);
	const auto reportOn = resolve(stateOn, fixtureOff.catalog, allCapabilities());
	CHECK(std::ranges::find(reportOn.activeFeatures, std::string{"diagnostics.material_debug"})
		!= reportOn.activeFeatures.end());
	const auto compiledOn = compileFeatures(base, fixtureOff.catalog, stateOn,
		fixtureOff.capability);
	REQUIRE_FALSE(compiledOn.refusal.refused());
	CHECK(hasPassNamed(compiledOn.desc, "material_debug"));
	CHECK(hasAttNamed(compiledOn.desc, "material_debug"));
	{
		const auto& passes = compiledOn.provenance.passes;
		const auto it = std::ranges::find_if(passes,
			[](const RgProvenanceEntry& e) { return e.name == "material_debug"; });
		REQUIRE(it != passes.end());
		CHECK(it->feature == "diagnostics.material_debug");
	}
	// 直接 plan 形状 golden：appendAttachment（rgba16_sfloat + storageImage）+ light 前插 compute。
	RgGraphDesc d = base;
	REQUIRE_FALSE(applyPlanned(d, "diagnostics.material_debug").refused());
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t attIdx = indexOfAttachment(d, kMaterialDebugAttachmentName);
	REQUIRE(attIdx != std::string_view::npos);
	CHECK(attIdx == d.attachments.size() - 1);
	CHECK(d.attachments[attIdx].kind == RgAttachmentKind::offscreen);
	CHECK(d.attachments[attIdx].format == std::string{kMaterialDebugFormat});
	CHECK(d.attachments[attIdx].storageImage);
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t dbgIdx = indexOfPass(d, kMaterialDebugPassName);
	const size_t lightIdx = indexOfPass(d, "light");
	REQUIRE(dbgIdx != std::string_view::npos);
	REQUIRE(lightIdx != std::string_view::npos);
	CHECK(dbgIdx + 1 == lightIdx);
	const auto* pass = findPass(d, kMaterialDebugPassName);
	REQUIRE(pass != nullptr);
	CHECK(pass->kind == RgPassKind::compute);
	CHECK(pass->state == std::string{kMaterialDebugState});
	CHECK(pass->compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(pass->compute.sizeFrom == std::string{kMaterialDebugAttachmentName});
	CHECK(pass->compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	REQUIRE(pass->outputs.size() == 1);
	CHECK(pass->outputs[0].attachment == std::string{kMaterialDebugAttachmentName});
	CHECK(pass->outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(pass->outputs[0].loadOp == RgLoadOp::clear);
	CHECK(pass->outputs[0].storeOp == RgStoreOp::store);
	REQUIRE(pass->inputs.size() == 4);
	for (const std::string_view in : std::array<std::string_view, 4>{kGBufferAlbedoName,
			kGBufferMetalRoughName, kGBufferPositionName, kDepthName}) {
		const auto it = std::ranges::find_if(pass->inputs,
			[&](const RgPassAttachment& a) { return a.attachment == std::string{in}; });
		REQUIRE(it != pass->inputs.end());
		CHECK(it->usage == RgUsage::sampleRead);
	}
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
	// 幂等：同一张图再算一次 = 空 ops。
	const RgFeaturePlan again = planMaterialDebug(d, RgPlanInput{});
	CHECK_FALSE(again.refusal.refused());
	CHECK(again.ops.empty());
	// 拒绝面：缺 deferred light → missingAnchor；G-buffer 契约不齐 / 缺 depth → missingRole。
	const auto planOf = [](const RgGraphDesc& g) {
		return featurePlanFunction("diagnostics.material_debug")(g, RgPlanInput{});
	};
	{
		RgGraphDesc noLight = baseGraph();
		for (auto it = noLight.passes.begin(); it != noLight.passes.end();)
			it = it->name == "light" ? noLight.passes.erase(it) : it + 1;
		const auto refusal = planOf(noLight).refusal;
		CHECK(refusal.code == RgRefusalCode::missingAnchor);
		CHECK(refusal.feature == "diagnostics.material_debug");
	}
	{
		RgGraphDesc noGbuffer = baseGraph();
		for (auto it = noGbuffer.attachments.begin(); it != noGbuffer.attachments.end();)
			it = it->name == kGBufferEmissiveName ? noGbuffer.attachments.erase(it) : it + 1;
		const auto refusal = planOf(noGbuffer).refusal;
		CHECK(refusal.code == RgRefusalCode::missingRole);
		CHECK(refusal.anchor == "gbuffer");
	}
	{
		RgGraphDesc noDepth = baseGraph();
		for (auto it = noDepth.attachments.begin(); it != noDepth.attachments.end();)
			it = it->name == kDepthName ? noDepth.attachments.erase(it) : it + 1;
		const auto refusal = planOf(noDepth).refusal;
		CHECK(refusal.code == RgRefusalCode::missingRole);
		CHECK(refusal.anchor == std::string{kDepthName});
	}
}

TEST_CASE("material.transmission plan 的形状契约（golden）：透明段前插背景副本 + 透明段采样"
	" + 幂等 + 四条拒绝") {
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	REQUIRE_FALSE(applyPlanned(d, "material.transmission").refused());

	// ① 附件：rgba16_sfloat、storageImage=true（compute 写），挂表末。
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t attIdx = indexOfAttachment(d, kTransmissionColorName);
	REQUIRE(attIdx != std::string_view::npos);
	CHECK(attIdx == d.attachments.size() - 1);
	CHECK(d.attachments[attIdx].kind == RgAttachmentKind::offscreen);
	CHECK(d.attachments[attIdx].format == std::string{kTransmissionColorFormat});
	CHECK(d.attachments[attIdx].storageImage);
	CHECK_FALSE(d.attachments[attIdx].history);

	// ② pass：compute，紧贴 transparent 之前（读的是 light 之后、透明叠加之前的成片）。
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t trIdx = indexOfPass(d, kTransmissionCopyPassName);
	const size_t transparentIdx = indexOfPass(d, "transparent");
	REQUIRE(trIdx != std::string_view::npos);
	REQUIRE(transparentIdx != std::string_view::npos);
	CHECK(trIdx + 1 == transparentIdx);
	const auto& pass = d.passes[trIdx];
	CHECK(pass.kind == RgPassKind::compute);
	CHECK(pass.state == std::string{kTransmissionCopyState});
	CHECK(pass.compute.dispatch == RgComputeDispatch::imageExtent);
	CHECK(pass.compute.sizeFrom == std::string{kTransmissionColorName});
	CHECK(pass.compute.workgroup == std::array<uint32_t, 3>{8u, 8u, 1u});
	REQUIRE(pass.outputs.size() == 1);
	CHECK(pass.outputs[0].attachment == std::string{kTransmissionColorName});
	CHECK(pass.outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(pass.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(pass.outputs[0].storeOp == RgStoreOp::store);
	REQUIRE(pass.inputs.size() == 1);
	CHECK(pass.inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(pass.inputs[0].usage == RgUsage::sampleRead);

	// ③ 消费者：透明段末尾恰好一条 transmission_color 读边。
	const auto& transparent = d.passes[transparentIdx];
	const auto& baseTransparent = base.passes[indexOfPass(base, "transparent")];
	REQUIRE(transparent.inputs.size() == baseTransparent.inputs.size() + 1);
	CHECK(transparent.inputs.back().attachment == std::string{kTransmissionColorName});
	CHECK(transparent.inputs.back().usage == RgUsage::sampleRead);
	CHECK(std::ranges::count_if(transparent.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kTransmissionColorName};
	}) == 1);

	// ④ 纯增量：除「表末多一张附件 + 透明前多一条 pass + 透明段末尾多一条输入」之外全图不动。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == trIdx)
			++j;
		if (base.passes[i].name == "transparent") {
			visitPassFields(base.passes[i], d.passes[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "base pass[" << i << "] " << field);
				});
			++j;
			continue;
		}
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑤ 幂等：同一张图上再算一次 = 空 ops（不是再插一条）。
	const RgPlanInput input{};
	const RgFeaturePlan again = planMaterialTransmission(d, input);
	CHECK_FALSE(again.refusal.refused());
	CHECK(again.ops.empty());

	// ⑥ 阳性锚点：整图可编译（读先于写、布局链自洽）。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));

	// ⑦ 拒绝面（每条都先构造坏图，再断言 code）。
	const auto planOf = [](const RgGraphDesc& g) {
		return featurePlanFunction("material.transmission")(g, RgPlanInput{});
	};
	const auto erasePassNamed = [](RgGraphDesc& g, std::string_view name) {
		for (auto it = g.passes.begin(); it != g.passes.end();)
			it = it->name == name ? g.passes.erase(it) : it + 1;
	};
	const auto eraseAttachmentNamed = [](RgGraphDesc& g, std::string_view name) {
		for (auto it = g.attachments.begin(); it != g.attachments.end();)
			it = it->name == name ? g.attachments.erase(it) : it + 1;
	};
	{
		RgGraphDesc noTransparent = baseGraph();
		erasePassNamed(noTransparent, "transparent");
		CHECK(planOf(noTransparent).refusal.code == RgRefusalCode::missingAnchor);
	}
	{
		RgGraphDesc noLight = baseGraph();
		erasePassNamed(noLight, "light");
		CHECK(planOf(noLight).refusal.code == RgRefusalCode::missingAnchor);
	}
	{
		RgGraphDesc noHdr = baseGraph();
		eraseAttachmentNamed(noHdr, kSceneHdrName);
		CHECK(planOf(noHdr).refusal.code == RgRefusalCode::missingRole);
	}
	{
		RgGraphDesc twoTransparent = baseGraph();
		RgPassDesc second = *findPass(twoTransparent, "transparent");
		second.name = "transparent_second";
		twoTransparent.passes.push_back(std::move(second));
		CHECK(planOf(twoTransparent).refusal.code == RgRefusalCode::ambiguousAnchor);
	}
}

TEST_CASE("ssr plan 的形状契约（golden）：两附件挂表末 + trace 紧贴透明段之前、apply 紧贴 tonemap 之前 + tonemap 只被换掉那一条色输入 + 纯增量") {
	// 旧 `decorateSsrPass` 连同主接口声明已删（T7a）⟹ 这条「与旧装饰器逐字段相同」没有对照物了，
	// 换成 golden（口径同上面对 velocity / contact 那几条的说明：golden 只抓「plan 与测试记的形状
	// 不同」，比等价少一种漂法，代价写在那里）。形状源 = 15.3B 的双 pass 契约，**不是**从 plan 反推。
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	const size_t toneBefore = indexOfPass(d, "tonemap");
	REQUIRE(toneBefore != std::string_view::npos);
	REQUIRE(indexOfPass(d, kSsrTracePassName) == std::string_view::npos);  // 起点：链还没接
	REQUIRE_FALSE(applyPlanned(d, "ssr").refused());

	// ① 附件：只多两张，且**按 trace → applied 的序挂表末**（appendAttachment = 表末，槽位 = 声明序）。
	//    规格 = 契约：ssr_trace 半分辨率（extentScale 0.5）、ssr_applied 跟随渲染网格（0），
	//    两者同格式 rgba16_sfloat（apply 的直通早退路径要「原值写回」，格式不同就不成立）。
	REQUIRE(d.attachments.size() == base.attachments.size() + 2);
	const size_t traceAttIdx = indexOfAttachment(d, kSsrTraceName);
	const size_t appliedAttIdx = indexOfAttachment(d, kSsrAppliedName);
	REQUIRE(traceAttIdx != std::string_view::npos);
	REQUIRE(appliedAttIdx != std::string_view::npos);
	CHECK(traceAttIdx == d.attachments.size() - 2);
	CHECK(appliedAttIdx == d.attachments.size() - 1);
	const auto& traceAtt = d.attachments[traceAttIdx];
	CHECK(traceAtt.kind == RgAttachmentKind::offscreen);
	CHECK(traceAtt.format == std::string{"rgba16_sfloat"});  // 字面量，不吃实现常量
	CHECK(traceAtt.extentScale == 0.5f);
	CHECK_FALSE(traceAtt.history);       // SSR 不跨帧（没有帧末 commit blit）
	CHECK_FALSE(traceAtt.storageImage);
	const auto& appliedAtt = d.attachments[appliedAttIdx];
	CHECK(appliedAtt.kind == RgAttachmentKind::offscreen);
	CHECK(appliedAtt.format == std::string{"rgba16_sfloat"});
	CHECK(appliedAtt.extentScale == 0.0f);
	CHECK_FALSE(appliedAtt.history);
	CHECK_FALSE(appliedAtt.storageImage);

	// ② pass：多两条。P1-D1 起的次序契约：**trace 插在透明段之前**（反射源/相减只含不透明
	//    场景），**apply 紧贴 tonemap 之前**（它把反射和加到含透明的最终成片）。执行序 = 图序；
	//    apply 采 trace 本帧刚写的 ssr_trace，插反 = 「读先于写」编译期拒。
	REQUIRE(d.passes.size() == base.passes.size() + 2);
	const size_t traceIdx = indexOfPass(d, kSsrTracePassName);
	const size_t applyIdx = indexOfPass(d, kSsrPassName);
	const size_t toneIdx = indexOfPass(d, "tonemap");
	const size_t transIdx = indexOfPass(d, "transparent");
	REQUIRE(traceIdx != std::string_view::npos);
	REQUIRE(applyIdx != std::string_view::npos);
	REQUIRE(transIdx != std::string_view::npos);
	CHECK(traceIdx + 1 == transIdx);          // trace 紧贴透明段之前
	CHECK(applyIdx + 1 == toneIdx);           // apply 紧贴消费者之前
	CHECK(toneIdx == toneBefore + 2);
	const auto& trace = d.passes[traceIdx];
	const auto& apply = d.passes[applyIdx];
	CHECK(trace.kind == RgPassKind::drawLight);
	CHECK(trace.state == std::string{kSsrTracePassName});
	CHECK(trace.drawSource.empty());          // 全屏 pass 不吃 draw 段
	CHECK(apply.kind == RgPassKind::drawLight);
	CHECK(apply.state == std::string{kSsrPassName});  // apply **沿用旧名 "ssr"**（消费者链/smoke 判据吃它）
	CHECK(apply.drawSource.empty());
	// 输出两格：trace→ssr_trace **clear 全零**（premultiplied 契约的零元），apply→ssr_applied clear。
	REQUIRE(trace.outputs.size() == 1);
	CHECK(trace.outputs[0].attachment == std::string{kSsrTraceName});
	CHECK(trace.outputs[0].usage == RgUsage::colorWrite);
	CHECK(trace.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(trace.outputs[0].storeOp == RgStoreOp::store);
	CHECK(trace.outputs[0].clear.color == std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f});
	REQUIRE(apply.outputs.size() == 1);
	CHECK(apply.outputs[0].attachment == std::string{kSsrAppliedName});
	CHECK(apply.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(apply.outputs[0].storeOp == RgStoreOp::store);
	// trace 的六条输入**定序**：成片首位 + 四条 G-buffer（契约表序，**不含 emissive**）+ depth 垫尾。
	// 🔴 首位那条是纪律不是巧合：`sampledColorName` 取「首个 sampleRead 色附件」，gbuffer_* 四个
	//   全是色附件，任一排到 scene_hdr 前面，下游 taa / ao_apply 就认错场景色。
	REQUIRE(trace.inputs.size() == 6);
	CHECK(trace.inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(trace.inputs[1].attachment == std::string{"gbuffer_albedo"});
	CHECK(trace.inputs[2].attachment == std::string{"gbuffer_normal"});
	CHECK(trace.inputs[3].attachment == std::string{"gbuffer_position"});
	CHECK(trace.inputs[4].attachment == std::string{"gbuffer_metalrough"});
	CHECK(trace.inputs[5].attachment == std::string{kDepthName});
	for (const auto& in : trace.inputs)
		CHECK(in.usage == RgUsage::sampleRead);
	CHECK_FALSE(std::ranges::any_of(trace.inputs, [](const RgPassAttachment& in) {
		return in.attachment == std::string{"gbuffer_emissive"}; }));  // 不消费就不声明读边
	// apply 的五条输入定序：成片 → ssr_trace → gbuffer_metalrough → gbuffer_normal →
	// gbuffer_position（末两枚服务材质启发式火点钳制的 n·v）。
	REQUIRE(apply.inputs.size() == 5);
	CHECK(apply.inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(apply.inputs[1].attachment == std::string{kSsrTraceName});
	CHECK(apply.inputs[2].attachment == std::string{"gbuffer_metalrough"});
	CHECK(apply.inputs[3].attachment == std::string{"gbuffer_normal"});
	CHECK(apply.inputs[4].attachment == std::string{"gbuffer_position"});
	for (const auto& in : apply.inputs)
		CHECK(in.usage == RgUsage::sampleRead);

	// ③ 消费者只被动了一条边：tonemap 的标量格与 outputs 一个不动，inputs **条数不变**、
	//    恰好一条的 attachment 变了（= `redirectInput` 的全部作用）。少了它 = apply 白跑、
	//    tonemap 读旧成片（门开画面仍对，pass 是死代码）。
	const auto& baseTone = base.passes[toneBefore];
	const auto& tone = d.passes[toneIdx];
	CHECK(passDiffFields(baseTone, tone).empty());  // 标量格里一格没动
	REQUIRE(baseTone.outputs.size() == tone.outputs.size());
	for (size_t k = 0; k < baseTone.outputs.size(); ++k)
		checkSamePassAttachment(baseTone.outputs[k], tone.outputs[k], "tonemap.outputs", k);
	REQUIRE(baseTone.inputs.size() == tone.inputs.size());
	std::vector<size_t> changed;
	for (size_t k = 0; k < baseTone.inputs.size(); ++k)
		if (baseTone.inputs[k].attachment != tone.inputs[k].attachment)
			changed.push_back(k);
	CHECK_MESSAGE(changed.size() == 1, "tonemap 被改动的输入条数不是 1：" << changed.size());
	REQUIRE(changed.size() == 1);
	CHECK(baseTone.inputs[changed[0]].attachment == std::string{kSceneHdrName});
	CHECK(tone.inputs[changed[0]].attachment == std::string{kSsrAppliedName});
	// 那一格只漂 attachment：usage / loadOp / storeOp / clear 都不许顺手变（redirectInput 只该动名字）
	CHECK(tone.inputs[changed[0]].usage == baseTone.inputs[changed[0]].usage);
	CHECK(tone.inputs[changed[0]].loadOp == baseTone.inputs[changed[0]].loadOp);
	CHECK(tone.inputs[changed[0]].storeOp == baseTone.inputs[changed[0]].storeOp);
	CHECK_FALSE(std::ranges::any_of(tone.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneHdrName}; }));  // 不再直接读旧成片

	// ④ 纯增量：除「表末两张附件 + 两条新 pass + tonemap 那一条输入」之外全图不动。
	//     旧等价用例比的正是这个，删掉就是净减覆盖。两条新 pass 的位置不连续（trace 在透明段
	//     前、apply 在 tonemap 前），所以逐条跳过而不是一次性 +2。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == traceIdx)
			++j;  // 跳过 trace
		if (j == applyIdx)
			++j;  // 跳过 apply
		if (i == toneBefore) {
			// tonemap 只在 ③ 判过（那里比的是"只动一条输入"，这里不能按原样判等）
			++j;
			continue;
		}
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑤ 阳性锚点：整图可编译（①–④ 那些格可能钉的是一张本来就编译不过的废图）。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("ssr plan：无透明段时 trace 回落消费者锚点（P1-D1 次序的反向用例）") {
	// 正向（有透明段 ⟹ trace 紧贴它之前）由上面 golden 钉住。这条钉另一半：透明段不存在时
	// trace 必须退回到消费者之前，而不是去找一个不存在的锚点（missingAnchor）或落到图首。
	// 变异红线（实测）：① 去掉 planSsr 的透明段落点 → 上一条 golden 红
	// （traceIdx+1 == transIdx，9 vs 7），本条绿；② 把无透明段的回落改成图首 → 本条红
	// （traceIdx+1 == applyIdx，1 vs 8），且 compileRenderGraph 以「ssr_trace 读 scene_hdr
	// 先于任何写」拒绝。
	RgGraphDesc d = baseGraph();
	for (auto it = d.passes.begin(); it != d.passes.end();)
		it = it->name == "transparent" ? d.passes.erase(it) : it + 1;
	REQUIRE_FALSE(applyPlanned(d, "ssr").refused());
	const size_t toneIdx = indexOfPass(d, "tonemap");
	const size_t traceIdx = indexOfPass(d, kSsrTracePassName);
	const size_t applyIdx = indexOfPass(d, kSsrPassName);
	REQUIRE(traceIdx != std::string_view::npos);
	REQUIRE(applyIdx != std::string_view::npos);
	CHECK(traceIdx + 1 == applyIdx);
	CHECK(applyIdx + 1 == toneIdx);
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("ssr plan 拒绝半边在真 deferred 图上同样成立：删掉不被引用的 gbuffer_emissive = missingRole/gbuffer 且整图不动") {
	// 这条钉的是 ssr 的 deferred-only 边界在**真图**上的形态（`test_render_graph.cppm` 的骨架图
	// 也钉，但那里是合成骨架）。🔴 删的是 ssr **根本不采样**的那一通道：compile 对这种图**放行**
	// （没声明的引用不校验），所以「这张图不该贴 SSR」只能由 plan 说 ⟹ 判据不是防编译错误，
	// 而是「契约表就是契约」（判据本体 → `rgGBufferContractHeld` 的接口注释）。
	RgGraphDesc d = baseGraph();
	const auto it = std::ranges::find(d.attachments, std::string{"gbuffer_emissive"},
		&RgAttachmentDesc::name);
	REQUIRE(it != d.attachments.end());
	d.attachments.erase(it);
	REQUIRE(indexOfPass(d, kSsrTracePassName) == std::string_view::npos);
	const size_t passesBefore = d.passes.size();
	const size_t attsBefore = d.attachments.size();
	const auto refusal = applyPlanned(d, "ssr");
	CHECK(refusal.code == RgRefusalCode::missingRole);
	CHECK(refusal.feature == "ssr");
	CHECK(refusal.anchor == "gbuffer");
	CHECK(d.passes.size() == passesBefore);
	CHECK(d.attachments.size() == attsBefore);
	CHECK(indexOfPass(d, kSsrTracePassName) == std::string_view::npos);
}

TEST_CASE("taa plan 的形状契约（golden）：两附件挂表末（hist 带 history）+ taa pass 紧贴 tonemap 之前 + tonemap 只被换掉那一条色输入 + 帧末 taa_commit + 纯增量") {
	// 旧 `decorateTaaPass` 连同主接口声明已删（P2-c 第二半 / §7 T7b1）⟹ 这条「与旧装饰器逐字段
	// 相同」没有对照物了，换成 golden（口径同 velocity / contact / ssr 那几条：golden 只抓
	// 「plan 与测试记的形状不同」，比等价少一种漂法，代价写在那里）。形状源 = 原接口注释里那份
	// 三件套契约（两附件 + 消费者前的 taa pass + 帧末 commit blit），**不是**从 planTaa 反推。
	// ⚠ 拒绝半边不在这里（本文件的 velocity/ssr golden 同样不在这里判）：`aa.taa` 只有一条
	//   「没有成片消费者」= `missingRole`/anchor `sceneColor`，那里由
	//   `tests/test_render_graph.cppm` 的「taa plan 的图形态拒绝」钉（blit 上屏图形态）。
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	const size_t toneBefore = indexOfPass(d, "tonemap");
	REQUIRE(toneBefore != std::string_view::npos);
	REQUIRE(indexOfPass(d, kTaaPassName) == std::string_view::npos);  // 起点：时域链还没接
	REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());

	// ① 附件：只多两张，且**按 out → hist 的序挂表末**（appendAttachment = 表末，槽位 = 声明序）。
	//    hist 那条必须 history=true：本帧第一次读它读的是上一帧写的内容，帧内**读在写之前**，
	//    没有这个标志 compile 就用「读先于写」拒掉（= 出厂图起不来）。out 不许带上这个标志。
	REQUIRE(d.attachments.size() == base.attachments.size() + 2);
	const size_t outAttIdx = indexOfAttachment(d, kTaaOutName);
	const size_t histAttIdx = indexOfAttachment(d, kTaaHistName);
	REQUIRE(outAttIdx != std::string_view::npos);
	REQUIRE(histAttIdx != std::string_view::npos);
	CHECK(outAttIdx == d.attachments.size() - 2);
	CHECK(histAttIdx == d.attachments.size() - 1);
	const auto& outAtt = d.attachments[outAttIdx];
	const auto& histAtt = d.attachments[histAttIdx];
	CHECK(outAtt.kind == RgAttachmentKind::offscreen);
	CHECK(histAtt.kind == RgAttachmentKind::offscreen);
	// 字面量，不吃实现常量（kTaaFormat 漂了测试要红：这张 RT 的格式同时被 ensureTaaSlots 吃）
	CHECK(outAtt.format == std::string{"rgba16_sfloat"});
	CHECK(histAtt.format == std::string{"rgba16_sfloat"});
	CHECK_FALSE(outAtt.history);
	CHECK(histAtt.history);                 // 变异红线：删掉 history → 本行红
	CHECK_FALSE(outAtt.storageImage);
	CHECK_FALSE(histAtt.storageImage);
	CHECK(outAtt.extentScale == 0.0f);      // 全分辨率（与成片同网格，1:1 commit 的前提）
	CHECK(histAtt.extentScale == 0.0f);

	// ② pass：多两条 = `taa`（插在成片消费者之前）+ `taa_commit`（**图末**）。
	REQUIRE(d.passes.size() == base.passes.size() + 2);
	const size_t taaIdx = indexOfPass(d, kTaaPassName);
	const size_t commitIdx = indexOfPass(d, kTaaCommitPassName);
	const size_t toneIdx = indexOfPass(d, "tonemap");
	REQUIRE(taaIdx != std::string_view::npos);
	REQUIRE(commitIdx != std::string_view::npos);
	CHECK(taaIdx == toneBefore);            // 插在消费者原位（消费者被顶后一格）
	CHECK(toneIdx == toneBefore + 1);
	CHECK(commitIdx == d.passes.size() - 1);  // 帧末：本帧所有对 taa_out 的读先于提交
	const auto& taa = d.passes[taaIdx];
	CHECK(taa.kind == RgPassKind::drawLight);
	CHECK(taa.state == std::string{"taa"});
	CHECK(taa.drawSource.empty());          // 全屏 pass 不吃 draw 段
	REQUIRE(taa.outputs.size() == 1);
	CHECK(taa.outputs[0].attachment == std::string{kTaaOutName});
	CHECK(taa.outputs[0].usage == RgUsage::colorWrite);
	CHECK(taa.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(taa.outputs[0].storeOp == RgStoreOp::store);
	// 输入**定序** = barrier 发射序：成片 → depth → ao → 历史。
	// 🔴 首位那条是纪律不是巧合：`sampledColorName` 取「首个 sampleRead 色附件」，ao 也是色附件
	//   ⟹ ao 排到前面，下游（picking / highlight / ao_apply）就把 AO 图当场景色去写 = 画面花。
	// 🔴 最后那条是 history 附件：跨帧读必须排在**本帧刚写的三条之后**。
	REQUIRE(taa.inputs.size() == 4);
	CHECK(taa.inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(taa.inputs[1].attachment == std::string{kDepthName});
	CHECK(taa.inputs[2].attachment == std::string{kAoName});
	CHECK(taa.inputs[3].attachment == std::string{kTaaHistName});
	for (const auto& in : taa.inputs)
		CHECK(in.usage == RgUsage::sampleRead);
	// 帧末 commit = 一条 blit，两端 usage 方向不许反（反了 = 「blit 必须恰好一条
	// transferWrite + 一条 transferRead」那条校验当场拒，或更坏：把 hist 当源拷贝）。
	const auto& commit = d.passes[commitIdx];
	CHECK(commit.kind == RgPassKind::blit);
	REQUIRE(commit.outputs.size() == 1);
	CHECK(commit.outputs[0].attachment == std::string{kTaaHistName});
	CHECK(commit.outputs[0].usage == RgUsage::transferWrite);
	REQUIRE(commit.inputs.size() == 1);
	CHECK(commit.inputs[0].attachment == std::string{kTaaOutName});
	CHECK(commit.inputs[0].usage == RgUsage::transferRead);

	// ③ 消费者只被动了一条边：tonemap 的标量格与 outputs 一个不动，inputs **条数不变**、
	//    恰好一条的 attachment 变了（= `redirectInput` 的全部作用）。少了它 = taa 白跑、
	//    tonemap 读旧成片（门开画面仍对，只是滤波结果没人用）。
	const auto& baseTone = base.passes[toneBefore];
	const auto& tone = d.passes[toneIdx];
	CHECK(passDiffFields(baseTone, tone).empty());
	REQUIRE(baseTone.outputs.size() == tone.outputs.size());
	for (size_t k = 0; k < baseTone.outputs.size(); ++k)
		checkSamePassAttachment(baseTone.outputs[k], tone.outputs[k], "tonemap.outputs", k);
	REQUIRE(baseTone.inputs.size() == tone.inputs.size());
	std::vector<size_t> changed;
	for (size_t k = 0; k < baseTone.inputs.size(); ++k)
		if (baseTone.inputs[k].attachment != tone.inputs[k].attachment)
			changed.push_back(k);
	CHECK_MESSAGE(changed.size() == 1, "tonemap 被改动的输入条数不是 1：" << changed.size());
	REQUIRE(changed.size() == 1);
	CHECK(baseTone.inputs[changed[0]].attachment == std::string{kSceneHdrName});
	CHECK(tone.inputs[changed[0]].attachment == std::string{kTaaOutName});
	// 那一格只漂 attachment：usage / loadOp / storeOp / clear 都不许顺手变
	CHECK(tone.inputs[changed[0]].usage == baseTone.inputs[changed[0]].usage);
	CHECK(tone.inputs[changed[0]].loadOp == baseTone.inputs[changed[0]].loadOp);
	CHECK(tone.inputs[changed[0]].storeOp == baseTone.inputs[changed[0]].storeOp);
	CHECK_FALSE(std::ranges::any_of(tone.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneHdrName}; }));  // 不再直接读旧成片
	// 🔴 tonemap 那条 **ao 输入原样留着**：AO 施加点今天搬进了 taa.frag（批 13.6），tonemap 里的
	//   那行乘 AO 由 scene data 的施加点标志关掉（CPU 侧写的是实际图形态）。图侧这条边不该被
	//   taa plan 动，动了 = 施加点标志与图形态对不上（真机 = AO 乘两次或一次都不乘）。
	CHECK(std::ranges::any_of(tone.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kAoName}; }));

	// ④ 纯增量：除「表末两张附件 + tonemap 前一条 taa + 图末一条 commit + tonemap 那一条输入」
	//    之外全图不动（= 旧等价用例真正比的东西，删掉就是净减覆盖）。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == taaIdx)
			++j;  // 新插的 taa 不在 base 里
		if (i == toneBefore) {
			++j;  // tonemap 只在 ③ 判过
			continue;
		}
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑤ 阳性锚点：整图可编译（①–④ 那些格可能钉的是一张本来就编译不过的废图）。
	//    这一格同时钉住 history 链自洽：taa_hist 被 taa 读在前、被 taa_commit 写在后，
	//    豁免与「history 附件本帧必须有人写」两条校验同时成立。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("taa plan 的前驱 depth 补丁（golden）：按角色反查写者并把它的 storeOp 补成 store") {
	// 内建 deferred 图的 depth 写者本来就 store，在 baseGraph 上看不出这条补丁（同 velocity 那条
	// golden 的口径）⟹ 换 depth 按「后续无人用」声明 dontCare 的自定义骨架才判得出来。
	// 🔴 这条与旧装饰器同源不同实现：旧函数走 `borrowDepthFromPriorWriter`（边查边改），plan 发
	//   一条 `patchStoreOp`。两轨今天都在图上留同一格变化，所以判据写法照 velocity 那条。
	RgGraphDesc d = consumerSkeleton(RgStoreOp::dontCare);
	REQUIRE_FALSE(applyPlanned(d, "aa.taa").refused());

	// ① depth 名按**角色**反查（这张骨架的 depth 恰好叫 "depth"，所以还要看第二格：补丁打在我
	//    真的写它的那条 pass 上，而不是照内建图硬编码 "geometry"）。
	const auto* taa = findPass(d, kTaaPassName);
	REQUIRE(taa != nullptr);
	const auto depthIn = std::ranges::find_if(taa->inputs,
		[](const RgPassAttachment& in) { return in.usage == RgUsage::sampleRead
			&& in.attachment == std::string{kDepthName}; });
	REQUIRE(depthIn != taa->inputs.end());
	const auto* writer = findPass(d, "geometry");
	REQUIRE(writer != nullptr);
	const auto* patched = outputOf(*writer, kDepthName);
	REQUIRE(patched != nullptr);
	CHECK(patched->storeOp == RgStoreOp::store);  // 原来 = dontCare，被 patchStoreOp 改掉

	// ② 补齐后可编译；手工退回 dontCare（= 现场复刻「删掉 plan 里那条补丁 op」）compile 必拒。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
	RgGraphDesc unpatched = d;
	const size_t writerIdx = indexOfPass(unpatched, "geometry");
	REQUIRE(writerIdx != std::string_view::npos);
	auto& outputs = unpatched.passes[writerIdx].outputs;
	const auto it = std::ranges::find_if(outputs,
		[&](const RgPassAttachment& o) { return o.attachment == std::string{kDepthName}; });
	REQUIRE(it != outputs.end());
	it->storeOp = RgStoreOp::dontCare;
	const auto bad = compileRenderGraph(unpatched);
	CHECK_FALSE(bad.has_value());
	if (!bad)
		CHECK_MESSAGE(bad.error().message.find("depth") != std::string::npos,
			bad.error().message);
}

TEST_CASE("ao_apply plan 的形状契约（golden）：一附件挂表末 + ao_apply pass 紧贴 tonemap 之前"
	" + tonemap 只被换掉那一条色输入 + **无帧末 copy** + 纯增量") {
	// 旧 `decorateAoApplyPass` 连同主接口声明与 allowlist 条目已删（§7 T7b2b2）⟹ 这条「与旧装饰器
	// 逐字段相同」没有对照物了，换成 golden（口径同 velocity / ssr / taa 那几条：golden 只抓
	// 「plan 与测试记的形状不同」，比等价少一种漂法）。
	// 🔴 **等价覆盖没有净减**：旧装饰器留下的三条契约各由一处钉着 —— ① 产物形状与 barrier 语义
	//   = `test_render_graph.cppm` 的「ao_apply plan 产物形状」组（那里还钉 ao 那条读边的
	//   `ShaderReadOnly` 与 srcAccess，本文件不重复）；② 互斥/锚点两条拒绝 = 同文件的
	//   「ao_apply plan 两条拒绝」组；③ 缺 ao 照插交 compile = 同文件的「债-129 S3-A 新契约
	//   （ao_apply）」组。本条补的是它们都覆盖不到的一格：**真 deferred 图（+ 无条件 shadow 段）**
	//   上的落点与纯增量（骨架图上没有 light/transparent 段、没有 shadow 读边，插错位照样能编译）。
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	const size_t toneBefore = indexOfPass(d, "tonemap");
	REQUIRE(toneBefore != std::string_view::npos);
	REQUIRE(indexOfPass(d, kAoApplyPassName) == std::string_view::npos);  // 起点：施加点还没独立
	REQUIRE_FALSE(applyPlanned(d, "ao_apply").refused());

	// ① 附件：只多一张，挂表末（`appendAttachment` = 表末，槽位 = 声明序），且**不是** history：
	//    本特性不跨帧（误标 history 会在帧首多一条 AllCommands barrier，语义上还假装自己是历史图）。
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t appliedAttIdx = indexOfAttachment(d, kAoAppliedName);
	REQUIRE(appliedAttIdx != std::string_view::npos);
	CHECK(appliedAttIdx == d.attachments.size() - 1);
	const auto& appliedAtt = d.attachments[appliedAttIdx];
	CHECK(appliedAtt.kind == RgAttachmentKind::offscreen);
	CHECK(appliedAtt.format == std::string{"rgba16_sfloat"});  // 字面量，不吃实现常量
	CHECK(appliedAtt.extentScale == 0.0f);                     // 跟随渲染网格（消费者都在网格上）
	CHECK_FALSE(appliedAtt.history);
	CHECK_FALSE(appliedAtt.storageImage);

	// ② pass：只多一条，**紧贴 tonemap 之前**（AO 必须在消费者之前施加，插在之后 = 白插一 pass），
	//    且**没有帧末 copy**（pass 数 = base + 1；这是它与 `planTaa` 的关键差别：taa 是 +2）。
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t aoIdx = indexOfPass(d, kAoApplyPassName);
	const size_t toneIdx = indexOfPass(d, "tonemap");
	REQUIRE(aoIdx != std::string_view::npos);
	CHECK(aoIdx == toneBefore);          // 插在消费者原位（消费者被顶后一格）
	CHECK(aoIdx + 1 == toneIdx);
	CHECK(toneIdx == toneBefore + 1);
	const auto& ao = d.passes[aoIdx];
	CHECK(ao.kind == RgPassKind::drawLight);          // 全屏 pass
	CHECK(ao.state == std::string{kAoApplyPassName});
	CHECK(ao.drawSource.empty());                     // 不吃 draw 段
	REQUIRE(ao.outputs.size() == 1);
	CHECK(ao.outputs[0].attachment == std::string{kAoAppliedName});
	CHECK(ao.outputs[0].usage == RgUsage::colorWrite);
	CHECK(ao.outputs[0].loadOp == RgLoadOp::clear);   // 整幅覆写（成片 × AO），无需 load
	CHECK(ao.outputs[0].storeOp == RgStoreOp::store);
	// 两条输入**定序**：成片在前、ao 在后（输入序 = barrier 发射序）。🔴 这条序是纪律不是巧合：
	// `sampledColorName` 取「首个 sampleRead 色附件」，而 ao 也是色附件 —— ao 排到前面，下游
	// taa / picking 装饰就会把 AO 图认成场景色（变异红线：把两条 inputs 调换 → 本段红）。
	REQUIRE(ao.inputs.size() == 2);
	CHECK(ao.inputs[0].attachment == std::string{kSceneHdrName});
	CHECK(ao.inputs[1].attachment == std::string{"ao"});  // 字面量（= kAoName）
	for (const auto& in : ao.inputs)
		CHECK(in.usage == RgUsage::sampleRead);

	// ③ 消费者只被动了一条边：tonemap 的标量格与 outputs 一格不动，inputs **条数不变**、
	//    恰好一条的 attachment 变了（= `redirectInput` 的全部作用）。少了它 = 施加点白跑、
	//    tonemap 仍读未乘 AO 的 scene_hdr，而 `aoAppliedPreTemporal` 已置真 ⟹ **AO 一次都不施加**
	//    （画面遮蔽处发亮，容易被读成"AO 太弱"）。
	const auto& baseTone = base.passes[toneBefore];
	const auto& tone = d.passes[toneIdx];
	CHECK(passDiffFields(baseTone, tone).empty());  // 标量格里一格没动
	REQUIRE(baseTone.outputs.size() == tone.outputs.size());
	for (size_t k = 0; k < baseTone.outputs.size(); ++k)
		checkSamePassAttachment(baseTone.outputs[k], tone.outputs[k], "tonemap.outputs", k);
	REQUIRE(baseTone.inputs.size() == tone.inputs.size());
	std::vector<size_t> changed;
	for (size_t k = 0; k < baseTone.inputs.size(); ++k)
		if (baseTone.inputs[k].attachment != tone.inputs[k].attachment)
			changed.push_back(k);
	CHECK_MESSAGE(changed.size() == 1, "tonemap 被改动的输入条数不是 1：" << changed.size());
	REQUIRE(changed.size() == 1);
	CHECK(baseTone.inputs[changed[0]].attachment == std::string{kSceneHdrName});
	CHECK(tone.inputs[changed[0]].attachment == std::string{kAoAppliedName});
	// 那一格只漂 attachment：usage / loadOp / storeOp / clear 都不许顺手变（redirectInput 只该动名字）。
	// ⚠ **ao 那条输入原样保留**：它排在 changed 之外 ⟹ 本段同时钉住「tonemap 仍采 ao」——施加点
	//   搬到 ao_apply 后，tonemap 的 shader 靠这条读边吗？不靠（它靠 `aoAppliedPreTemporal` 标志
	//   跳过乘法），但**读边留着**才有「图说采 A、描述符指向 A」的一致性（`main_scene` 烘槽的判据）。
	CHECK(tone.inputs[changed[0]].usage == baseTone.inputs[changed[0]].usage);
	CHECK(tone.inputs[changed[0]].loadOp == baseTone.inputs[changed[0]].loadOp);
	CHECK(tone.inputs[changed[0]].storeOp == baseTone.inputs[changed[0]].storeOp);
	CHECK_FALSE(std::ranges::any_of(tone.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kSceneHdrName}; }));  // 不再直接读旧成片

	// ④ 纯增量：除「表末一张附件 + tonemap 前一条 pass + tonemap 那一条输入」之外全图不动
	//    （shadow 段那几枚 pass 的读边一格不少 = 出厂图别的段被动变化的形态在这里红）。
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (i == toneBefore) {
			++j;  // 新插的 ao_apply
			++j;  // tonemap 自己只在 ③ 判过（那里比的是"只动一条输入"）
			continue;
		}
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑤ 阳性锚点：整图可编译（①–④ 那些格可能钉的是一张本来就编译不过的废图）。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("ao.rtao plan 的形状契约（golden）：只改既有 pass 的身份 + 末尾追加一条读边，不新增 pass/附件") {
	const RgGraphDesc base = baseGraph();
	RgGraphDesc d = baseGraph();
	const size_t aoIdx = indexOfPass(d, "ao");  // 内建 deferred 图里那条 state=="ao" 的 pass
	REQUIRE(aoIdx != std::string_view::npos);
	REQUIRE(indexOfPass(d, "rtao") == std::string_view::npos);  // 起点：rtao 身份还没出现
	REQUIRE_FALSE(applyPlanned(d, "ao.rtao").refused());

	// ① 结构不变：本特性**不新增** pass / 附件（它是「改既有 pass 的身份」，不是「加一条链」——
	//    这也是它当年不住 `:decorate_rtgi`（已随 T2 删除）而住 `:decorate` 的原判据）。同一条 pass 原地换身份。
	REQUIRE(d.passes.size() == base.passes.size());
	REQUIRE(d.attachments.size() == base.attachments.size());
	CHECK(indexOfPass(d, "ao") == std::string_view::npos);  // 图上不再有 ao 身份
	CHECK(indexOfPass(d, "rtao") == aoIdx);

	// ② 身份两格**一起**换：name 与 state 分裂 = 按 name 认 pass 的 findUsage / selfCheck /
	//    动态插拔读错对象，而执行器按 **state** 去 registry 查固定全屏条目（少 state = rtao 条目
	//    永远查不到 = Renderer 构造期 throw）。判据用组 7 的差集：标量格里**只有** name 与 state
	//    变了 ⟹ 顺手多改任何一格（kind / drawSource / entryState）都在这里红。
	const std::vector<std::string> wantDiff{std::string{"name"}, std::string{"state"}};
	CHECK(passDiffFields(base.passes[aoIdx], d.passes[aoIdx]) == wantDiff);
	CHECK(d.passes[aoIdx].name == "rtao");
	CHECK(d.passes[aoIdx].state == "rtao");

	// ③ 🔴 **出口附件名不动**（仍是 kAoName = "ao"）：`/readback` 名单、taa / ao_apply 装饰、
	//    tonemap 与 light 的输入都按那个名字静态绑定，而同一时刻只有一条 AO 通道在跑 ⟹ 换附件名
	//    只增加间接层，换不来任何性质（理由全文 → pass_vocabulary::kRtaoState）。
	REQUIRE(d.passes[aoIdx].outputs.size() == 1);
	CHECK(d.passes[aoIdx].outputs[0].attachment == std::string{kAoName});

	// ④ 那条 gbuffer_normal 输入：恰好一条、sampleRead、排在**末尾**（它也是色附件，插首位会让
	//    下游 taa / ao_apply / picking 把法线图当场景色）。少了这条边 = 编译器不生成
	//    ColorAttachmentOptimal → ShaderReadOnly 的布局转换，症状只在真机 VVL 上出现。
	const auto& ao = d.passes[aoIdx];
	REQUIRE(ao.inputs.size() == base.passes[aoIdx].inputs.size() + 1);
	CHECK(ao.inputs.back().attachment == std::string{kGBufferNormalName});
	CHECK(ao.inputs.back().usage == RgUsage::sampleRead);
	CHECK(std::ranges::count_if(ao.inputs, [&](const RgPassAttachment& in) {
		return in.attachment == std::string{kGBufferNormalName};
	}) == 1);
	for (size_t i = 0; i < base.passes[aoIdx].inputs.size(); ++i)
		checkSamePassAttachment(base.passes[aoIdx].inputs[i], ao.inputs[i], "ao.inputs", i);

	// ⑤ 其余 pass / 附件逐字段不动（本刀只动了那一条 pass 的两格 + 一条输入）。
	for (size_t i = 0; i < base.passes.size(); ++i) {
		if (i == aoIdx)
			continue;
		checkSamePass(base.passes[i], d.passes[i], i);
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑥ 阳性锚点：整图可编译（gbuffer_normal 的布局链推得出来）。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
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

TEST_CASE("patchStoreOp 的申报原值 expectedOriginal：匹配才落，不匹配拒绝且图逐字段不变") {
	// baseGraph 的 geometry 有一条 depth 输出，当前 storeOp = store；把它申报成
	// dontCare 就是「图在算计划与落计划之间被改过」的形态（可逆配方的过期计划）。
	RgGraphDesc desc = baseGraph();
	const size_t geometryIdx = indexOfPass(desc, "geometry");
	REQUIRE(geometryIdx != std::string_view::npos);
	REQUIRE(outputOf(desc.passes[geometryIdx], std::string{kDepthName}) != nullptr);
	REQUIRE(outputOf(desc.passes[geometryIdx], std::string{kDepthName})->storeOp
		== RgStoreOp::store);

	{  // ① 不匹配：invalidEdit，点名 pass / 附件 / 当前值 / 申报原值；图一个字节不动
		RgGraphDesc d = desc;
		const RgGraphDesc before = d;
		RgFeaturePlan plan;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = "geometry", .targetAttachment = std::string{kDepthName},
			.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::store,
			.expectedOriginal = RgStoreOp::dontCare});
		const RgRefusal refusal = applyFeaturePlan(d, plan);
		REQUIRE(refusal.refused());
		CHECK(refusal.code == RgRefusalCode::invalidEdit);
		CHECK(refusal.feature == "geometry");
		CHECK(refusal.anchor == std::string{kDepthName});
		CHECK(refusal.message.find("geometry") != std::string::npos);
		CHECK(refusal.message.find(std::string{kDepthName}) != std::string::npos);
		CHECK(refusal.message.find("当前 storeOp = store") != std::string::npos);
		CHECK(refusal.message.find("申报原值是 dontCare") != std::string::npos);
		checkSameGraph(before, d);  // 先核对再落：不能改一半
	}

	{  // ② 匹配：照改（store → dontCare）
		RgGraphDesc d = desc;
		RgFeaturePlan plan;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = "geometry", .targetAttachment = std::string{kDepthName},
			.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::dontCare,
			.expectedOriginal = RgStoreOp::store});
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		CHECK(outputOf(d.passes[geometryIdx], std::string{kDepthName})->storeOp
			== RgStoreOp::dontCare);
		CHECK(d.passes.size() == desc.passes.size());
	}

	{  // ③ nullopt = 不核对（既有 plan 全走这条）：当前 store 也照样改成 dontCare
		RgGraphDesc d = desc;
		RgFeaturePlan plan;
		plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::patchStoreOp,
			.targetPass = "geometry", .targetAttachment = std::string{kDepthName},
			.usage = RgUsage::depthWrite, .storeOp = RgStoreOp::dontCare});
		REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
		CHECK(outputOf(d.passes[geometryIdx], std::string{kDepthName})->storeOp
			== RgStoreOp::dontCare);
	}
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
	// 默认编辑：ao.rtao（AO 只剩 RTAO 一条通道）+ hi_z + di.raster（阶段 1 批 1B-1 默认
	// di 槽选 raster 且其 Tiled 剔除依赖 hi_z；目录序 + after 拓扑序 = 这三条）。
	CHECK(planA1.applied == std::vector<std::string>{"ao.rtao", "hi_z", "di.raster"});
	RgGraphDesc expectedA = base;
	for (const auto* id : {"ao.rtao", "hi_z", "di.raster"})
		REQUIRE_FALSE(applyPlanned(expectedA, id).refused());
	checkSameGraph(expectedA, planA1.desc);

	RuntimeConfig runtimeB = baseRuntime();
	ShadowConfig shadowB;
	runtimeB.ssrEnabled = true;
	runtimeB.aa = AaMode::taa;
	runtimeB.velocityField = true;
	runtimeB.velocityObjectMotion = true;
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
	shadow.contactShadow = ContactShadowMode::screenSpace;
	shadow.pointShadows = PointShadowMode::rt;
	const auto fixture = makeFixture(runtime, shadow);
	const RgGraphDesc base = baseGraph();
	const auto compiled = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE_FALSE(compiled.refusal.refused());

	RgGraphDesc hand = base;
	// 默认 di 槽 `di.raster`（阶段 1 批 1B-1）在目录序里最靠后，after = {"hi_z"} ⟹
	// 拓扑序把它排在 hi_z 之后；aa.taa 在前四枚就绪后按目录序先落（早于 hi_z）。
	for (const auto* id : {"ao.rtao", "contact_shadow.ss", "point_shadows.rt", "ssr",
			"velocity", "velocity_skinned", "aa.taa", "hi_z", "di.raster"})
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
	// AO 只剩 RTAO 一条通道 ⟹ 它是第一个 RT 能力消费者（排在 point_shadows 之前）。
	CHECK(result.refusal.feature == "ao.rtao");
	checkSameGraph(base, result.desc);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 4：阶段 1 可替换上采样节点（aa.fsr）——目录角色/能力 + plan 形状 + 拒绝 + 互斥
// ═══════════════════════════════════════════════════════════════════════════

/** 编译产物按名字找 pass；找不到即返回 size（判红）。 */
static size_t compiledPassIndex(const CompiledRenderGraph& graph, std::string_view name) {
	for (size_t i = 0; i < graph.passes.size(); ++i)
		if (graph.passes[i].name == name)
			return i;
	return graph.passes.size();
}

/** 两字符串集合相等（顺序无关；期望值硬编码在用例里）。 */
bool sameNameSet(std::vector<std::string> actual, std::vector<std::string> expected) {
	std::ranges::sort(actual);
	std::ranges::sort(expected);
	return actual == expected;
}

TEST_CASE("阶段 1：aa.fsr / aa.taa 的节点角色与能力元数据") {
	const auto catalog = builtinFeatureCatalog();
	const auto* fsr = catalog.implementation("aa.fsr");
	REQUIRE(fsr != nullptr);
	CHECK(fsr->executionMode == RgExecutionMode::graphPass);
	CHECK(fsr->switchCost == RgSwitchCost::device);
	CHECK(fsr->role == RgNodeRole::upscale);
	CHECK(fsr->implementationKind == RgNodeImplementationKind::ownedPasses);
	CHECK(fsr->capabilities.ownsTemporalHistory);
	CHECK(fsr->capabilities.needsVelocity);
	CHECK(fsr->capabilities.needsDepth);
	CHECK(fsr->capabilities.needsJitter);
	CHECK(fsr->capabilities.needsExposure);
	CHECK(fsr->capabilities.changesResolution);
	// 阶段 3：默认提供项 = 自家 8 pass + 23 附件（不再有开关 union；vendor 单节点不在 provides）。
	CHECK(sameNameSet(fsr->providesPasses,
		{"upscale_prepare_inputs", "upscale_luma_pyramid", "upscale_shading_change_pyramid",
			"upscale_shading_change", "upscale_prepare_reactivity",
			"upscale_luma_instability", "upscale_accumulate_sharpen", "upscale_rcas"}));
	CHECK(sameNameSet(fsr->providesAttachments,
		{"upscale_out", "upscale_param_buffer", "upscale_new_locks", "upscale_lanczos_lut", "upscale_spd_atomic",
			"upscale_accumulation_1", "upscale_accumulation_2",
			"upscale_internal_upscaled_1", "upscale_internal_upscaled_2",
			"upscale_default_reactivity_mask", "upscale_dilated_reactive_masks",
			"upscale_spd_mips", "upscale_default_exposure", "upscale_frame_info",
			"upscale_luma_history_1", "upscale_luma_history_2", "upscale_luma_1",
			"upscale_luma_2", "upscale_shading_change", "upscale_farthest_depth_mip1",
			"upscale_intermediate_fp16x1", "upscale_dilated_depth",
			"upscale_dilated_motion_vectors", "upscale_reconstructed_prev_nearest_depth"}));
	CHECK(sameNameSet(fsr->requiresFeatures, {"velocity"}));
	CHECK(sameNameSet(fsr->after,
		{"velocity", "velocity_skinned", "ssr", "ao_apply", "water", "vfx", "bloom"}));

	const auto* taa = catalog.implementation("aa.taa");
	REQUIRE(taa != nullptr);
	CHECK(taa->role == RgNodeRole::temporalAa);
	CHECK(taa->implementationKind == RgNodeImplementationKind::ownedPasses);
	CHECK(taa->capabilities.ownsTemporalHistory);
	CHECK(taa->capabilities.needsVelocity);
	CHECK(taa->capabilities.needsDepth);
	CHECK(taa->capabilities.needsJitter);
	CHECK_FALSE(taa->capabilities.needsExposure);
	CHECK_FALSE(taa->capabilities.changesResolution);
}

TEST_CASE("阶段 1：planUpscale 形状 golden（附件/正文/读写边/redirect/幂等/拒绝）") {
	// 形状：先落 velocity（提供 velocity 附件与前置 pass），再跑 planUpscale。
	RgGraphDesc d = baseGraph();
	REQUIRE_FALSE(applyPlanned(d, "velocity").refused());
	const RgFeaturePlan plan = planUpscale(d, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	REQUIRE(plan.ops.size() == 3);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[0].attachment.name == std::string{kUpscaleOutName});
	CHECK(plan.ops[0].attachment.kind == RgAttachmentKind::offscreen);
	CHECK(plan.ops[0].attachment.format == std::string{kUpscaleFormat});
	CHECK(plan.ops[0].attachment.storageImage);
	CHECK(plan.ops[0].attachment.extentScale == 0.0f);
	CHECK(plan.ops[0].attachment.extentBase == RgAttachmentExtentBase::swapchain);

	CHECK(plan.ops[1].kind == RgEditOpKind::insertPassBefore);
	CHECK(plan.ops[1].anchor == "tonemap");
	CHECK(plan.ops[1].pass.name == std::string{kUpscalePassName});
	CHECK(plan.ops[1].pass.kind == RgPassKind::compute);
	CHECK(plan.ops[1].pass.state == std::string{kUpscaleState});
	CHECK(plan.ops[1].pass.compute.dispatch == RgComputeDispatch::bodyOwned);
	REQUIRE(plan.ops[1].pass.outputs.size() == 1);
	CHECK(plan.ops[1].pass.outputs[0].attachment == std::string{kUpscaleOutName});
	CHECK(plan.ops[1].pass.outputs[0].usage == RgUsage::storageImageWrite);
	CHECK(plan.ops[1].pass.outputs[0].loadOp == RgLoadOp::clear);
	CHECK(plan.ops[1].pass.outputs[0].storeOp == RgStoreOp::store);
	REQUIRE(plan.ops[1].pass.inputs.size() == 3);
	CHECK(hasInput(plan.ops[1].pass, kSceneHdrName));
	CHECK(hasInput(plan.ops[1].pass, kVelocityName));
	CHECK(hasInput(plan.ops[1].pass, kDepthName));

	CHECK(plan.ops[2].kind == RgEditOpKind::redirectInput);
	CHECK(plan.ops[2].targetPass == "tonemap");
	CHECK(plan.ops[2].fromAttachment == std::string{kSceneHdrName});
	CHECK(plan.ops[2].toAttachment == std::string{kUpscaleOutName});

	REQUIRE_FALSE(applyFeaturePlan(d, plan).refused());
	const auto* up = findPass(d, kUpscalePassName);
	const auto* tone = findPass(d, "tonemap");
	REQUIRE(up != nullptr);
	REQUIRE(tone != nullptr);
	CHECK(hasInput(*tone, kUpscaleOutName));
	CHECK_FALSE(hasInput(*tone, kSceneHdrName));
	// 阳性锚点：整图可编译（upscale bodyOwned pass + upscale_out storageImageWrite 合法）。
	const auto compiled = compileRenderGraph(d);
	REQUIRE_MESSAGE(compiled.has_value(), errOf(compiled));

	// 幂等：再跑一次 = 空 ops。
	const RgFeaturePlan again = planUpscale(d, RgPlanInput{});
	CHECK_FALSE(again.refusal.refused());
	CHECK(again.ops.empty());

	// 拒绝面：缺 tonemap → missingAnchor；缺色输入 / depth / velocity → missingRole。
	{
		RgGraphDesc noTone = baseGraph();
		REQUIRE_FALSE(applyPlanned(noTone, "velocity").refused());
		std::erase_if(noTone.passes, [](const RgPassDesc& p) { return p.name == "tonemap"; });
		const auto p = planUpscale(noTone, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingAnchor);
	}
	{
		RgGraphDesc noColor = baseGraph();
		REQUIRE_FALSE(applyPlanned(noColor, "velocity").refused());
		for (auto& p : noColor.passes)
			if (p.name == "tonemap")
				p.inputs.clear();
		const auto p = planUpscale(noColor, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
	}
	{
		RgGraphDesc noVel = baseGraph();
		const auto p = planUpscale(noVel, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.anchor == std::string{kVelocityName});
	}
	{
		RgGraphDesc noDepth = baseGraph();
		REQUIRE_FALSE(applyPlanned(noDepth, "velocity").refused());
		std::erase_if(noDepth.attachments,
			[](const RgAttachmentDesc& a) { return a.name == kDepthName; });
		const auto p = planUpscale(noDepth, RgPlanInput{});
		CHECK(p.refusal.code == RgRefusalCode::missingRole);
		CHECK(p.refusal.anchor == std::string{kDepthName});
	}
}

/** 测试用 plan provider：把 C++ oracle `planUpscaleOwn` 挂到 aa.fsr（阶段 3A 起生产 owner 是 Lua）。 */
class UpscaleOraclePlanProvider final : public RgPlanProvider {
public:
	RgFeaturePlanFn resolve(std::string_view featureId) const override {
		if (featureId == "aa.fsr")
			return planUpscaleOwn;
		return {};
	}
};

TEST_CASE("阶段 3：aa.fsr 默认走自家 8 pass（无环境开关）；aa=off/taa 不含 upscale") {
	// 静态 plan 表固定指向 planUpscaleOwn（不再有 KDX_FSR_OWN 分支；vendor planUpscale 只作对照）。
	// 阶段 3A：生产静态表已移除 aa.fsr；此处用测试 provider 挂 planUpscaleOwn oracle。
	UpscaleOraclePlanProvider provider;
	CHECK_FALSE(featurePlanFunction("aa.fsr"));  // 静态表不再可达（一个特性只能一个 owner）
	using PlanFnPtr = RgFeaturePlan (*)(const RgGraphDesc&, const RgPlanInput&);
	const RgFeaturePlanFn fsrPlanFn = featurePlanFunction("aa.fsr", &provider);
	const auto* fsrTarget = fsrPlanFn.target<PlanFnPtr>();
	REQUIRE(fsrTarget != nullptr);
	CHECK(*fsrTarget == &planUpscaleOwn);
	CHECK(*fsrTarget != &planUpscale);

	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	runtime.velocityObjectMotion = false;
	runtime.aa = AaMode::fsr;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto result = compileFeatures(baseGraph(), fixture.catalog, fixture.state,
		fixture.capability, {}, {}, &provider);
	REQUIRE_FALSE(result.refusal.refused());
	CHECK(std::ranges::find(result.applied, std::string{"aa.fsr"}) != result.applied.end());
	// 8 条自家 pass 全在图里，vendor 单节点 `upscale` 不在（默认不再走 vendor）。
	for (const char* state : {"upscale_prepare_inputs", "upscale_luma_pyramid",
			 "upscale_shading_change_pyramid", "upscale_shading_change",
			 "upscale_prepare_reactivity", "upscale_luma_instability",
			 "upscale_accumulate_sharpen", "upscale_rcas"})
		CHECK_MESSAGE(findPass(result.desc, state) != nullptr, state);
	CHECK(findPass(result.desc, kUpscalePassName) == nullptr);
	CHECK(std::ranges::any_of(result.desc.attachments, [](const RgAttachmentDesc& a) {
		return a.name == kUpscaleOutName && a.extentBase == RgAttachmentExtentBase::swapchain;
	}));
	const auto* tone = findPass(result.desc, "tonemap");
	REQUIRE(tone != nullptr);
	CHECK(hasInput(*tone, kUpscaleOutName));
	// 阳性锚点：可编译；tonemap 前 depth 已是 SRO（原 S2c 债-213 判据的新载体是
	// prepare_inputs 的读边）。
	const auto compiled = compileRenderGraph(result.desc);
	REQUIRE(compiled.has_value());
	const size_t toneAt = compiledPassIndex(*compiled, "tonemap");
	REQUIRE(toneAt < compiled->passes.size());
	const auto* prepare = findPass(result.desc, kUpscalePrepareInputsState);
	REQUIRE(prepare != nullptr);
	CHECK(hasInput(*prepare, kDepthName));
	CHECK(hasInput(*prepare, kVelocityName));
	CHECK(hasInput(*prepare, kAoAppliedName));
	const size_t prepAt = compiledPassIndex(*compiled, kUpscalePrepareInputsState);
	const size_t rcasAt = compiledPassIndex(*compiled, kUpscaleRcasState);
	CHECK(prepAt < rcasAt);
	CHECK(rcasAt < toneAt);

	// 反向锚点：aa=off / aa=taa 的图不含任何 upscale pass / 附件。
	for (const AaMode aa : {AaMode::off, AaMode::taa}) {
		RuntimeConfig other = baseRuntime();
		other.aa = aa;
		other.velocityField = true;
		const auto f = makeFixture(other, ShadowConfig{});
		const auto r = compileFeatures(baseGraph(), f.catalog, f.state, f.capability);
		REQUIRE_FALSE(r.refusal.refused());
		CHECK(findPass(r.desc, kUpscalePassName) == nullptr);
		CHECK(findPass(r.desc, kUpscalePrepareInputsState) == nullptr);
		CHECK(std::ranges::none_of(r.desc.attachments, [](const RgAttachmentDesc& a) {
			return a.name == kUpscaleOutName;
		}));
	}
}

/** 合成假上采样实现 id：同角色/同 provides，但实现描述与能力位不同（换实现结构测试）。 */
constexpr std::string_view kFakeUpscaleId = "test.upscale_owned";

/** 测试用 plan provider：只把假 upscale id 接到 C++ `planUpscaleOwn`（内置 `aa.fsr` 由 Lua provider 接管）。 */
class FakeUpscalePlanProvider final : public RgPlanProvider {
public:
	RgFeaturePlanFn resolve(std::string_view featureId) const override {
		if (featureId == kFakeUpscaleId)
			return planUpscaleOwn;
		return {};
	}
};

/**
 * 合成目录：把 `aa` 语义槽 choice `upscale` 的候选换成一个假实现（id/形态/能力位不同，
 * provides 与 after 契约相同，plan 由外部 provider 提供）。`state`（艺术意图）保持不动。
 */
RgFeatureCatalog fakeUpscaleCatalog() {
	RgFeatureCatalog catalog = builtinFeatureCatalog();
	bool replaced = false;
	for (auto& impl : catalog.implementations)
		if (impl.id == "aa.fsr") {
			RgImplementationDesc fake = impl;
			fake.id = std::string{kFakeUpscaleId};
			fake.capabilities = RgNodeCapabilities{.ownsTemporalHistory = false,
				.needsVelocity = true, .needsDepth = true, .needsJitter = false,
				.needsExposure = false, .changesResolution = true};
			impl = std::move(fake);
			replaced = true;
			break;
		}
	if (!replaced)
		return catalog;
	const auto rewriteId = [&](std::vector<std::string>& list) {
		for (auto& item : list)
			if (item == "aa.fsr")
				item = std::string{kFakeUpscaleId};
	};
	for (auto& slot : catalog.intentSlots)
		if (slot.id == "aa")
			for (auto& choice : slot.choices)
				if (choice.choice == "upscale")
					rewriteId(choice.implementations);
	for (auto& slot : catalog.implementationSlots)
		if (slot.id == "aa") {
			rewriteId(slot.alternatives);
			if (slot.defaultAlternative == "aa.fsr")
				slot.defaultAlternative = std::string{kFakeUpscaleId};
		}
	for (auto& impl : catalog.implementations) {
		rewriteId(impl.requiresFeatures);
		rewriteId(impl.after);
		rewriteId(impl.before);
	}
	return catalog;
}

TEST_CASE("阶段 3：同一图拓扑换 upscale 实现描述（假实现 + provider）消费者不变") {
	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	runtime.velocityObjectMotion = false;
	runtime.aa = AaMode::fsr;
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
	const RgCapability capability = allCapabilities();
	const RgFeatureCatalog builtin = builtinFeatureCatalog();
	UpscaleOraclePlanProvider oracleProvider;
	const auto built = compileFeatures(baseGraph(), builtin, state, capability, {}, {},
		&oracleProvider);
	REQUIRE_FALSE(built.refusal.refused());
	REQUIRE(std::ranges::find(built.applied, std::string{"aa.fsr"}) != built.applied.end());

	RgFeatureCatalog fakeCatalog = fakeUpscaleCatalog();
	FakeUpscalePlanProvider provider;
	const auto fake = compileFeatures(baseGraph(), fakeCatalog, state, capability, {}, {},
		&provider);
	REQUIRE_FALSE(fake.refusal.refused());
	CHECK(std::ranges::find(fake.applied, std::string{kFakeUpscaleId}) != fake.applied.end());
	CHECK(std::ranges::find(fake.applied, std::string{"aa.fsr"}) == fake.applied.end());

	// 真解析到假实现，且目录元数据与内置不同（不是复用 aa.fsr 描述）。
	const auto* resolved = fake.resolution.find("aa");
	REQUIRE(resolved != nullptr);
	CHECK(resolved->implementation == std::string{kFakeUpscaleId});
	const auto* fakeImpl = fakeCatalog.implementation(kFakeUpscaleId);
	const auto* baseImpl = builtin.implementation("aa.fsr");
	REQUIRE(fakeImpl != nullptr);
	REQUIRE(baseImpl != nullptr);
	CHECK(fakeImpl->role == RgNodeRole::upscale);
	CHECK(fakeImpl->implementationKind == RgNodeImplementationKind::ownedPasses);
	CHECK(baseImpl->implementationKind == RgNodeImplementationKind::ownedPasses);
	CHECK_FALSE(fakeImpl->capabilities == baseImpl->capabilities);
	CHECK(sameNameSet(fakeImpl->providesPasses, baseImpl->providesPasses));
	CHECK(sameNameSet(fakeImpl->providesAttachments, baseImpl->providesAttachments));

	// 独立形状 golden（期望值硬编码，不抄内置结果）：fake 路径必须落出同形节点/附件/消费者边。
	const auto outIt = std::ranges::find_if(fake.desc.attachments,
		[](const RgAttachmentDesc& a) { return a.name == kUpscaleOutName; });
	REQUIRE(outIt != fake.desc.attachments.end());
	CHECK(outIt->kind == RgAttachmentKind::offscreen);
	CHECK(outIt->format == std::string{kUpscaleFormat});
	CHECK(outIt->storageImage);
	CHECK(outIt->extentScale == 0.0f);
	CHECK(outIt->extentBase == RgAttachmentExtentBase::swapchain);
	const auto* prep = findPass(fake.desc, kUpscalePrepareInputsState);
	REQUIRE(prep != nullptr);
	CHECK(prep->kind == RgPassKind::compute);
	CHECK(prep->state == std::string{kUpscalePrepareInputsState});
	CHECK(prep->compute.dispatch == RgComputeDispatch::bodyOwned);
	const auto* rcas = findPass(fake.desc, kUpscaleRcasState);
	REQUIRE(rcas != nullptr);
	REQUIRE(rcas->outputs.size() == 1);
	CHECK(rcas->outputs[0].attachment == std::string{kUpscaleOutName});
	CHECK(rcas->outputs[0].usage == RgUsage::storageImageWrite);
	// aa=fsr 蕴含 ao_apply（目录配置），链头色输入 = ao_applied（不是 scene_hdr）。
	CHECK(hasInput(*prep, kAoAppliedName));
	CHECK_FALSE(hasInput(*prep, kSceneHdrName));
	CHECK(hasInput(*prep, kVelocityName));
	CHECK(hasInput(*prep, kDepthName));
	const auto* tone = findPass(fake.desc, "tonemap");
	REQUIRE(tone != nullptr);
	CHECK(hasInput(*tone, kUpscaleOutName));
	CHECK_FALSE(hasInput(*tone, kSceneHdrName));

	// 与内置 aa.fsr 路径同形（消费者不变；差异只在实现 id/kind/capabilities）。
	checkSameGraph(built.desc, fake.desc);
	const auto compiled = compileRenderGraph(fake.desc);
	REQUIRE_MESSAGE(compiled.has_value(), errOf(compiled));
}

TEST_CASE("阶段 3：假 upscale 实现缺能力/缺 plan 不静默通过（反向锚）") {
	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	runtime.velocityObjectMotion = false;
	runtime.aa = AaMode::fsr;
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{});
	const RgFeatureCatalog fakeCatalog = fakeUpscaleCatalog();
	FakeUpscalePlanProvider provider;

	// 缺能力：解析不可用 → compileFeatures 结构化 capabilityMissing，图不落 upscale 节点。
	RgCapability noCap = allCapabilities();
	noCap.set(RgCapabilityKey::fsrUpscaler, false);
	const auto refused = compileFeatures(baseGraph(), fakeCatalog, state, noCap, {}, {},
		&provider);
	CHECK(refused.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(refused.refusal.feature == std::string{kFakeUpscaleId});
	CHECK(findPass(refused.desc, kUpscalePrepareInputsState) == nullptr);
	CHECK(findPass(refused.desc, kUpscalePassName) == nullptr);
	CHECK(std::ranges::none_of(refused.desc.attachments,
		[](const RgAttachmentDesc& a) { return a.name == kUpscaleOutName; }));

	// 缺 plan（不传 provider）：假 id 没有静态 plan 条目 ⟹ 不能回落成内置 aa.fsr 落图。
	const auto noPlan = compileFeatures(baseGraph(), fakeCatalog, state, allCapabilities());
	CHECK(std::ranges::find(noPlan.applied, std::string{kFakeUpscaleId}) == noPlan.applied.end());
	CHECK(findPass(noPlan.desc, kUpscalePrepareInputsState) == nullptr);
	CHECK(findPass(noPlan.desc, kUpscalePassName) == nullptr);
	CHECK(std::ranges::none_of(noPlan.desc.attachments,
		[](const RgAttachmentDesc& a) { return a.name == kUpscaleOutName; }));
	const auto* tone = findPass(noPlan.desc, "tonemap");
	REQUIRE(tone != nullptr);
	CHECK_FALSE(hasInput(*tone, kUpscaleOutName));

	// 直接 adopt 假 id（无 provider）必须结构化拒绝，不是静默跳过。
	const RgResolutionReport report = resolve(state, fakeCatalog, allCapabilities());
	RgGraphDesc direct = baseGraph();
	const RgRefusal adoptRefusal
		= adoptFeature(direct, fakeCatalog, state, report, kFakeUpscaleId);
	CHECK(adoptRefusal.code == RgRefusalCode::legacyNotPlanned);
	CHECK(adoptRefusal.feature == std::string{kFakeUpscaleId});
	CHECK(findPass(direct, kUpscalePrepareInputsState) == nullptr);
	CHECK(findPass(direct, kUpscalePassName) == nullptr);
}

TEST_CASE("阶段 1：两个 ownsTemporalHistory active 实现 → orderConflict 点名两者（正反锚）") {
	auto fixture = makeFixture([] {
		RuntimeConfig r = baseRuntime();
		r.aa = AaMode::taa;
		return r;
	}(), ShadowConfig{});
	// 合成第二个带时域历史的正交实现（enabled）——结构性互斥不是按实现 id 写死。
	fixture.catalog.implementations.push_back(RgImplementationDesc{
		.id = "test.temporal",
		.role = RgNodeRole::temporalAa,
		.implementationKind = RgNodeImplementationKind::ownedPasses,
		.capabilities = RgNodeCapabilities{.ownsTemporalHistory = true}});
	fixture.state.orthogonal.push_back(
		RgFeatureState{.id = "test.temporal", .enabled = true});

	const auto bad = compileFeatures(baseGraph(), fixture.catalog, fixture.state,
		fixture.capability);
	CHECK(bad.refusal.code == RgRefusalCode::orderConflict);
	CHECK(bad.refusal.message.find("aa.taa") != std::string::npos);
	CHECK(bad.refusal.message.find("test.temporal") != std::string::npos);

	// 反向锚点：同一个目录/状态去掉那枚合成时域节点 → 正常落图（单时域合法）。
	fixture.catalog.implementations.pop_back();
	fixture.state.orthogonal.pop_back();
	const auto ok = compileFeatures(baseGraph(), fixture.catalog, fixture.state,
		fixture.capability);
	CHECK_FALSE(ok.refusal.refused());
	CHECK(std::ranges::find(ok.applied, std::string{"aa.taa"}) != ok.applied.end());
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 5：S3c —— 非法选择拒绝 + 目录驱动的次序不变量
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("S3c compileFeatures：denoise_shape 而 realtime 假 = 整份拒绝，base 不动") {
	auto runtime = baseRuntime();
	runtime.rtgiDenoiseShape = true;  // 唯一非法项：它蕴含 gi.realtime
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	const auto base = baseGraph();
	const auto result = compileFeatures(base, fixture.catalog, fixture.state,
		fixture.capability);
	REQUIRE(result.refusal.refused());
	CHECK(result.refusal.code == RgRefusalCode::missingFeature);
	CHECK(result.refusal.feature == "rtgi.denoise_shape");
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
	runtime.rtgiDi = true;
	const auto fixture = makeFixture(runtime, ShadowConfig{});
	RgGraphDesc desc = baseGraph();
	REQUIRE_FALSE(adoptFeature(desc, fixture.catalog, fixture.state,
		fixture.report, "di.restir").refused());  // 先造出 DI 已落图的形态
	REQUIRE(findPass(desc, "rtgi_di_initial") != nullptr);
	const RgRefusal refusal = adoptFeature(desc, fixture.catalog, fixture.state,
		fixture.report, "gi.realtime");
	CHECK(refusal.code == RgRefusalCode::orderConflict);
	CHECK(refusal.feature == "gi.realtime");
	CHECK(refusal.anchor == "di.restir");
	CHECK(refusal.message.find("rtgi_di") != std::string::npos);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 6：S1b —— picking plan 等价/拒绝 + shadow 恒无 plan
// ═══════════════════════════════════════════════════════════════════════════

// 🔴 这条原来是「`planDiagnosticsPicking` 与 `decoratePickingPass` 逐字段相同」的**等价基准**。
// 旧入口已随长程计划 §7 T8（2026-12-08）删除 ⟹ 等价没有对照物了，按 velocity / ssr / taa /
// ao_apply 的先例换成 **golden 期望形状**（期望值写在测试里，不从 plan 反推）。
// 代价照旧说清楚：golden 抓不到「形状本身一开始就错」，还多一条漂法（改 plan 的人顺手改期望）；
// 兜住它的是①每条断言点名是哪个字段 ②可编译的阳性锚点 ③`test_render_graph.cppm` 组 8 那三条
// 行为/拒绝用例（它们吃的是另一个入口，改 plan 不会让它们跟着变绿）。
TEST_CASE("picking plan 的形状契约（golden）：object_id 附件规格 + pass 紧贴 opaque+depth 锚点之后 + 纯增量") {
	const RgGraphDesc base = baseGraph();  // 真 deferred 图（+ 无条件 shadow 段）
	const auto plan = planDiagnosticsPicking(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());

	// ① ops 恰两条、顺序 = 先附件后 pass（附件必须先存在，insertPassAfter 里的 object_id 引用才成立）
	REQUIRE(plan.ops.size() == 2);
	CHECK(plan.ops[0].kind == RgEditOpKind::appendAttachment);
	CHECK(plan.ops[0].attachment.name == "object_id");
	CHECK(plan.ops[1].kind == RgEditOpKind::insertPassAfter);
	CHECK(plan.ops[1].anchor == "geometry");  // 锚点按**角色**选：首个 opaque + depthWrite 的 drawMesh

	RgGraphDesc d = base;
	CHECK_FALSE(applyFeaturePlan(d, plan).refused());

	// ② 附件：只多一张 object_id，规格 = 契约（offscreen + r32_uint；不是 depth、不是 history）
	REQUIRE(d.attachments.size() == base.attachments.size() + 1);
	const size_t attIdx = indexOfAttachment(d, "object_id");
	REQUIRE(attIdx != std::string_view::npos);
	CHECK(attIdx == d.attachments.size() - 1);  // appendAttachment = 表末（槽位 = 声明序）
	const auto& att = d.attachments[attIdx];
	CHECK(att.kind == RgAttachmentKind::offscreen);
	CHECK(att.format == "r32_uint");
	CHECK_FALSE(att.history);
	CHECK_FALSE(att.storageImage);

	// ③ pass：名字/状态/段 + 两条输出逐格（借来的 depth **名字从锚点反查**，测试侧也照这个名字钉）
	REQUIRE(d.passes.size() == base.passes.size() + 1);
	const size_t pickIdx = indexOfPass(d, "picking");
	REQUIRE(pickIdx != std::string_view::npos);
	CHECK(pickIdx == indexOfPass(d, "geometry") + 1);  // 紧随锚点（= 测深拿得到本帧 scene depth）
	const auto& pick = d.passes[pickIdx];
	CHECK(pick.name == "picking");
	CHECK(pick.kind == RgPassKind::drawMesh);
	CHECK(pick.state == "picking");
	CHECK(pick.drawSource == "opaque");  // 整段重放（与 opaque 同一份 draw list）
	CHECK(pick.inputs.empty());         // 只写不读（depth 是 output 上的 load，不是输入边）
	REQUIRE(pick.outputs.size() == 2);
	CHECK(pick.outputs[0].attachment == "object_id");
	CHECK(pick.outputs[0].usage == RgUsage::colorWrite);
	CHECK(pick.outputs[0].loadOp == RgLoadOp::clear);   // 每帧全清 = 未命中
	CHECK(pick.outputs[0].storeOp == RgStoreOp::store);
	CHECK(pick.outputs[0].clear.color[0] == 0.0f);      // 四分量全零（r32ui 下非零默认 = 垃圾 id）
	CHECK(pick.outputs[0].clear.color[1] == 0.0f);
	CHECK(pick.outputs[0].clear.color[2] == 0.0f);
	CHECK(pick.outputs[0].clear.color[3] == 0.0f);
	CHECK(pick.outputs[1].attachment == "depth");       // 从锚点的 depthWrite 输出反查
	CHECK(pick.outputs[1].usage == RgUsage::depthWrite);
	CHECK(pick.outputs[1].loadOp == RgLoadOp::load);    // load 复用锚点写的深度，不清
	CHECK(pick.outputs[1].storeOp == RgStoreOp::store);

	// ④ 纯增量：除「表末多一张 + 锚点后多一条」之外其余 pass/附件**逐字段不动**（plan 只发这两条 op）
	for (size_t i = 0, j = 0; i < base.passes.size(); ++i) {
		if (j == pickIdx)
			++j;
		checkSamePass(base.passes[i], d.passes[j], i);
		++j;
	}
	for (size_t i = 0; i < base.attachments.size(); ++i)
		checkSameAttachment(base.attachments[i], d.attachments[i], i);

	// ⑤ 阳性锚点：整图可编译（读先于写、布局链自洽）。缺了它，上面这些格可能钉的是一张废图。
	const auto compiled = compileRenderGraph(d);
	CHECK_MESSAGE(compiled.has_value(), errOf(compiled));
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

TEST_CASE("S1b shadow 行为性三档恒无 plan；evssm 有矩链 plan（下一批收口第 1 刀）") {
	for (const auto* id : {"shadow.none", "shadow.csm", "shadow.pcss"})
		CHECK(featurePlanFunction(id) == nullptr);
	// evssm 是四档里唯一声明图编辑的一档（矩链 compute pass + 图属多 mip offscreen 附件）。
	CHECK(featurePlanFunction("shadow.evssm") != nullptr);

	const auto fixture = makeFixture(baseRuntime(), ShadowConfig{});  // 默认 hard = shadow.csm
	RgGraphDesc desc = baseGraph();
	CHECK(adoptFeature(desc, fixture.catalog, fixture.state, fixture.report, "shadow.csm").code
		== RgRefusalCode::legacyNotPlanned);
	checkSameGraph(baseGraph(), desc);
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 7：字段访问器清单的独立见证（P1-c）——四份消费收成一份之后，判据只能来自测试侧
// ═══════════════════════════════════════════════════════════════════════════

/**
 * 「删一格必须红」的**独立锚**：三枚访问器收集到的字段名与顺序，逐格等于测试侧硬编码的期望
 * 清单。桥 / 摘要 / 两份 helper 都吃访问器 ⟹ 从访问器删一格时四处**同时**少一格，前面那批
 * 「逐字段等价」用例全绿；只有这份不来自被测代码的清单会红。
 * 变异自证：删掉 `visitPassFields` 里 `compute.groups[1]` 那一行 ⟹ 第三条 CHECK 红并打出实际清单。
 */
TEST_CASE("访问器字段清单独立见证：删一格必须红（附件 / pass 附件 / pass）") {
	checkFieldNames(attachmentFieldNames(fullAttachment()), kExpectedAttachmentFields, "附件");
	checkFieldNames(passAttachmentFieldNames(fullPassAttachment()),
		kExpectedPassAttachmentFields, "pass 附件引用");
	checkFieldNames(passFieldNames(fullPass()), kExpectedPassFields, "pass");
}

/**
 * 「每一格的 a/b 值真的送到了访客」：逐枚访问器各改一格 ⟹ 差异清单恰好等于那一格。
 * 这一条抓的是清单之外的另一类错：字段名收了 17 个但某一格把 `a` 的值传了两遍、或数组下标
 * 写重（`viewport[2]` 打成 `viewport[1]`）——那两种写法在上一条用例里都是绿的（名字照样齐）。
 */
TEST_CASE("访问器逐格送值：单格变异必须恰好被看见一格") {
	const auto attachment = fullAttachment();
	auto extentTail = attachment;
	extentTail.extent[1] = 999u;  // 只动数组尾格：下标写重 → 期望只有一格差异，实得两格
	checkFieldNames(attachmentDiffFields(attachment, extentTail),
		std::array<std::string_view, 1>{{"extent[1]"}}, "附件变异 extent[1]");
	auto reservedFlipped = attachment;
	reservedFlipped.reserved = !attachment.reserved;
	checkFieldNames(attachmentDiffFields(attachment, reservedFlipped),
		std::array<std::string_view, 1>{{"reserved"}}, "附件变异 reserved");
	auto residentFlipped = attachment;
	residentFlipped.resident = !attachment.resident;
	checkFieldNames(attachmentDiffFields(attachment, residentFlipped),
		std::array<std::string_view, 1>{{"resident"}}, "附件变异 resident");
	auto mipLevelsChanged = attachment;
	mipLevelsChanged.mipLevels = 8u;
	checkFieldNames(attachmentDiffFields(attachment, mipLevelsChanged),
		std::array<std::string_view, 1>{{"mipLevels"}}, "附件变异 mipLevels");
	auto descriptorChanged = attachment;
	descriptorChanged.descriptors[1].mipCount = 3u;
	checkFieldNames(attachmentDiffFields(attachment, descriptorChanged),
		std::array<std::string_view, 1>{{"descriptors.mipCount"}},
		"附件变异 descriptors.mipCount");
	// 长度差：少一枚描述符 ⟹ descriptorCount 一格 + 缺的那 index 四个标量格（对默认值）
	auto shortened = attachment;
	shortened.descriptors.pop_back();
	checkFieldNames(attachmentDiffFields(attachment, shortened),
		std::array<std::string_view, 5>{{"descriptorCount", "descriptors.mipLevel",
			"descriptors.mipCount", "descriptors.type", "descriptors.layout"}},
		"附件变异 descriptors 长度");

	const auto ref = fullPassAttachment();
	auto storeChanged = ref;
	storeChanged.storeOp = RgStoreOp::store;
	checkFieldNames(passAttachmentDiffFields(ref, storeChanged),
		std::array<std::string_view, 1>{{"storeOp"}}, "pass 附件变异 storeOp");
	auto clearColorChanged = ref;
	clearColorChanged.clear.color[2] = 42.0f;
	checkFieldNames(passAttachmentDiffFields(ref, clearColorChanged),
		std::array<std::string_view, 1>{{"clear.color[2]"}}, "pass 附件变异 clear.color[2]");

	const auto pass = fullPass();
	auto entryChanged = pass;
	entryChanged.entryState = "probe_entry_other";
	checkFieldNames(passDiffFields(pass, entryChanged),
		std::array<std::string_view, 1>{{"entryState"}}, "pass 变异 entryState");
	auto viewportMiddle = pass;
	viewportMiddle.viewport[2] = 77u;
	checkFieldNames(passDiffFields(pass, viewportMiddle),
		std::array<std::string_view, 1>{{"viewport[2]"}}, "pass 变异 viewport[2]");
	auto groupsTail = pass;
	groupsTail.compute.groups[2] = 0u;
	checkFieldNames(passDiffFields(pass, groupsTail),
		std::array<std::string_view, 1>{{"compute.groups[2]"}}, "pass 变异 compute.groups[2]");
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 8：highlight plan（T9a/T9b；T9c 起 plan-only golden）
// ═══════════════════════════════════════════════════════════════════════════
//
// 被测 = `planDiagnosticsHighlight` + `RgEditOp::expectedOriginal`。旧可逆配方
// `planHighlightDecoration` / `applyHighlightPlan` 已随 §7 T9c（2026-12-08）删除 ⟹ 形状源改由
// 测试侧字面量承担（与组 1 同一条纪律：期望值写在测试里，不从被测 plan 反推）。
// 变异红线：
// - 去掉 `applyPatchStoreOp` 的 `expectedOriginal` 核对 → 组 3 那条申报原值用例红；
// - 补丁改成无条件发（store→store）→ 本组 golden 的 ops 数量与真 deferred 用例红；
// - 锚点换成「首个采色 pass」→ 本组真 deferred 用例的 anchor / 色附件断言红。

namespace {

/** 带 ao pass 的合成图：ao 只采 depth（不是色消费者），成片消费者仍是 tonemap。 */
RgGraphDesc consumerWithAo() {
	RgGraphDesc d = consumerSkeleton(RgStoreOp::dontCare);
	d.attachments.push_back(RgAttachmentDesc{.name = std::string{kAoName},
		.kind = RgAttachmentKind::offscreen, .format = std::string{kAoFormat}});
	d.passes.insert(d.passes.begin() + 1,
		RgPassDesc{.name = "ao", .kind = RgPassKind::drawLight, .state = "ao",
			.outputs = {RgPassAttachment{.attachment = std::string{kAoName},
				.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::clear,
				.storeOp = RgStoreOp::store}},
			.inputs = {RgPassAttachment{.attachment = std::string{kDepthName},
				.usage = RgUsage::sampleRead, .loadOp = RgLoadOp::load,
				.storeOp = RgStoreOp::store}}});
	return d;
}

/**
 * plan-only golden：手写期望（字面量），逐字段对账 `planDiagnosticsHighlight` 的 ops 与落图结果。
 * @param base 输入图（本函数不改它）
 * @param patchCount 期望的 patchStoreOp 条数（0 = 前驱本来就 store）
 * @param original patchCount > 0 时期望的申报原值
 * @param highlightIndex 落图后 highlight 在 passes 里的下标
 * @param priorIndex 前驱 depth 写者的 pass 下标（落图后其 depth 输出必须是 store）
 */
void checkHighlightPlanGolden(const RgGraphDesc& base, size_t patchCount,
	RgStoreOp original, size_t highlightIndex, size_t priorIndex) {
	const RgFeaturePlan plan = planDiagnosticsHighlight(base, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	// ops：patchCount 条补丁在前、一条插入在后（plan 的生产序；落图按序执行）。
	REQUIRE(plan.ops.size() == patchCount + 1);
	for (size_t i = 0; i < patchCount; ++i) {
		const RgEditOp& patch = plan.ops[i];
		CHECK(patch.kind == RgEditOpKind::patchStoreOp);
		CHECK(patch.targetPass == "geometry");
		CHECK(patch.targetAttachment == std::string{kDepthName});
		CHECK(patch.usage == RgUsage::depthWrite);
		CHECK(patch.storeOp == RgStoreOp::store);
		REQUIRE(patch.expectedOriginal.has_value());
		CHECK(*patch.expectedOriginal == original);
	}
	const RgEditOp& insert = plan.ops.back();
	CHECK(insert.kind == RgEditOpKind::insertPassBefore);
	CHECK(insert.anchor == "tonemap");
	CHECK(insert.pass.name == "highlight");
	CHECK(insert.pass.state == "highlight");
	CHECK(insert.pass.drawSource == "opaque");
	REQUIRE(insert.pass.outputs.size() == 2);
	CHECK(insert.pass.outputs[0].attachment == std::string{kSceneHdrName});
	CHECK(insert.pass.outputs[0].usage == RgUsage::colorWrite);
	CHECK(insert.pass.outputs[0].loadOp == RgLoadOp::load);
	CHECK(insert.pass.outputs[0].storeOp == RgStoreOp::store);
	CHECK(insert.pass.outputs[1].attachment == std::string{kDepthName});
	CHECK(insert.pass.outputs[1].usage == RgUsage::depthWrite);
	CHECK(insert.pass.outputs[1].loadOp == RgLoadOp::load);
	CHECK(insert.pass.outputs[1].storeOp == RgStoreOp::store);
	// 落图后：位置、补丁值、整图可编译。
	RgGraphDesc applied = base;
	REQUIRE_FALSE(applyFeaturePlan(applied, plan).refused());
	REQUIRE(applied.passes.size() == base.passes.size() + 1);
	CHECK(applied.passes[highlightIndex].name == "highlight");
	CHECK(applied.passes[highlightIndex + 1].name == "tonemap");
	CHECK(applied.passes[priorIndex].outputs.back().storeOp == RgStoreOp::store);
	INFO(errOf(compileRenderGraph(applied)));
	CHECK(compileRenderGraph(applied).has_value());
}

}  // namespace

TEST_CASE("highlight plan 的 plan-only golden：合成 forward / 内建 deferred / 带 ao 的图") {
	// forward 形状：depth 前驱是 dontCare ⟹ 一条带原值的补丁 + 一条插入。
	checkHighlightPlanGolden(consumerSkeleton(RgStoreOp::dontCare), 1, RgStoreOp::dontCare,
		/*highlightIndex=*/1, /*priorIndex=*/0);
	// 内建 deferred：前驱 transparent 本来就 store ⟹ 零补丁；锚仍是 tonemap。
	checkHighlightPlanGolden(deferredRenderGraphDesc(), 0, RgStoreOp::store,
		/*highlightIndex=*/4, /*priorIndex=*/3);
	// ao 只读 depth：它不被当成色消费者 ⟹ 插入点仍是 tonemap、补丁仍打在 geometry 上。
	checkHighlightPlanGolden(consumerWithAo(), 1, RgStoreOp::dontCare,
		/*highlightIndex=*/2, /*priorIndex=*/0);

	// ao 只读 depth：插入点仍是成片消费者 tonemap、写的仍是 scene_hdr（不被 ao 提前）。
	const RgFeaturePlan aoPlan = planDiagnosticsHighlight(consumerWithAo(), RgPlanInput{});
	REQUIRE_FALSE(aoPlan.refusal.refused());
	const auto insertIt = std::ranges::find_if(aoPlan.ops,
		[](const RgEditOp& op) { return op.kind == RgEditOpKind::insertPassBefore; });
	REQUIRE(insertIt != aoPlan.ops.end());
	CHECK(insertIt->anchor == "tonemap");
	REQUIRE_FALSE(insertIt->pass.outputs.empty());
	CHECK(insertIt->pass.outputs[0].attachment == std::string{kSceneHdrName});
}

TEST_CASE("highlight plan 的拒绝面：无成片消费者 / 有消费者但无前驱 depth 写者（拒绝且不动图）") {
	{  // 无「写 swapchain 且采色」的 pass ⟹ 无成片可叠加
		RgGraphDesc d = consumerSkeleton(RgStoreOp::store);
		d.passes.back().outputs.clear();  // tonemap 不再上屏
		const RgGraphDesc before = d;
		const RgFeaturePlan plan = planDiagnosticsHighlight(d, RgPlanInput{});
		REQUIRE(plan.refusal.refused());
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK(plan.refusal.feature == "diagnostics.highlight");
		CHECK(plan.refusal.anchor == "sceneColor");
		CHECK(plan.ops.empty());
		checkSameGraph(before, d);  // 纯函数：算计划不动图
	}
	{  // 有消费者，但插入点之前没人写 depth ⟹ 高亮会糊成一片
		RgGraphDesc d = consumerSkeleton(RgStoreOp::store);
		REQUIRE(d.passes.front().outputs.size() == 2);
		d.passes.front().outputs.pop_back();  // geometry 不再写 depth
		const RgGraphDesc before = d;
		const RgFeaturePlan plan = planDiagnosticsHighlight(d, RgPlanInput{});
		REQUIRE(plan.refusal.refused());
		CHECK(plan.refusal.code == RgRefusalCode::missingRole);
		CHECK(plan.refusal.feature == "diagnostics.highlight");
		CHECK(plan.refusal.anchor == "depth");
		CHECK(plan.ops.empty());
		checkSameGraph(before, d);
	}
}

TEST_CASE("highlight plan 喂真 deferred 图：锚 = tonemap、写 scene_hdr、借 depth、零空补丁") {
	// 变异红线（2026-10-18 高亮破口那条）：锚点换回「首个采色 pass」→ insertBefore 变 light、
	// 色附件变 gbuffer_albedo → 下面两条同时红。
	const RgGraphDesc d = deferredRenderGraphDesc();
	const RgFeaturePlan plan = planDiagnosticsHighlight(d, RgPlanInput{});
	REQUIRE_FALSE(plan.refusal.refused());
	// 内建图前驱 = transparent（本来就 store）⟹ 不该发 store→store 的空补丁。
	REQUIRE(plan.ops.size() == 1);
	const RgEditOp& insert = plan.ops[0];
	CHECK(insert.kind == RgEditOpKind::insertPassBefore);
	CHECK(insert.anchor == "tonemap");
	CHECK(insert.pass.name == "highlight");
	CHECK(insert.pass.state == "highlight");
	CHECK(insert.pass.drawSource == "opaque");
	REQUIRE(insert.pass.outputs.size() == 2);
	CHECK(insert.pass.outputs[0].attachment == std::string{kSceneHdrName});
	CHECK(insert.pass.outputs[0].usage == RgUsage::colorWrite);
	CHECK(insert.pass.outputs[0].loadOp == RgLoadOp::load);  // 保留成片，不是清
	CHECK(insert.pass.outputs[0].storeOp == RgStoreOp::store);
	CHECK(insert.pass.outputs[1].attachment == std::string{kDepthName});
	CHECK(insert.pass.outputs[1].usage == RgUsage::depthWrite);
	CHECK(insert.pass.outputs[1].loadOp == RgLoadOp::load);
	CHECK(insert.pass.outputs[1].storeOp == RgStoreOp::store);
	// 阳性锚点：落图后整图可编译。
	RgGraphDesc applied = d;
	REQUIRE_FALSE(applyFeaturePlan(applied, plan).refused());
	INFO(errOf(compileRenderGraph(applied)));
	CHECK(compileRenderGraph(applied).has_value());
}

// T9b/T9c：派生配方 golden。`RgFeatureCompileResult::highlightPlan` = 已应用 ops 的申报单化；
// 补丁的 originalStoreOp 必须来自 op 的 expectedOriginal（常量 store 会在②红）。
TEST_CASE("compileFeatures 派生的 highlight 配方 golden：内建图逐字段 + 带补丁图") {
	// ① 内建图（与装配同形）：deferred + 无条件 shadow + 全能力 + 诊断门开。
	{
		const RgFeatureCatalog catalog = builtinFeatureCatalog();
		const RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, true);
		const RgCapability capability = allCapabilities();
		REQUIRE_FALSE(resolve(state, catalog, capability).selectionRefusal.refused());
		const auto compiled = compileFeatures(baseGraph(), catalog, state, capability);
		REQUIRE_FALSE(compiled.refusal.refused());
		const RgHighlightPlan& actual = compiled.highlightPlan;
		REQUIRE(actual.applicable);
		CHECK(actual.decl.insertBefore == "tonemap");
		// pass 逐字段 = 字面量期望（不从 actual 反推）。
		checkSamePass(actual.decl.pass, RgPassDesc{
			.name = "highlight", .state = "highlight", .drawSource = "opaque",
			.outputs = {
				RgPassAttachment{.attachment = std::string{kSceneHdrName},
					.usage = RgUsage::colorWrite, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store},
				RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::store}}}, 0);
		CHECK(actual.decl.patches.empty());
	}

	// ② 带补丁的合成图：几何 depth 之后另有一条 dontCare 的 depth 写者；highlight 必须把它的
	//    原值带进派生配方（`originalStoreOp` 填常量 store = 这里红）。
	{
		RgGraphDesc desc = consumerSkeleton(RgStoreOp::store);
		desc.passes.insert(desc.passes.end() - 1,
			RgPassDesc{.name = "late_depth", .state = "transparent",
				.drawSource = "transparent",
				.outputs = {RgPassAttachment{.attachment = std::string{kDepthName},
					.usage = RgUsage::depthWrite, .loadOp = RgLoadOp::load,
					.storeOp = RgStoreOp::dontCare}}});
		const RgFeatureCatalog catalog = builtinFeatureCatalog();
		const RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, true);
		// 骨架没有 AO pass（`ao.rtao` plan 的锚点）也没有 deferred light pass（`di.raster`
		// plan 的锚点）；本用例只测 highlight 配方 ⟹ 跳过 AO 与 di.raster（hi_z 有 geometry
		// depth 写者可落，保留）。
		// AO / di.raster 的形状由各自 plan 的用例单独覆盖。
		const auto compiled = compileFeatures(desc, catalog, state, allCapabilities(), {},
			{"ao.rtao", "di.raster"});
		REQUIRE_FALSE(compiled.refusal.refused());
		const RgHighlightPlan& actual = compiled.highlightPlan;
		REQUIRE(actual.applicable);
		CHECK(actual.decl.insertBefore == "tonemap");
		CHECK(actual.decl.pass.name == "highlight");
		REQUIRE(actual.decl.patches.size() == 1);
		CHECK(actual.decl.patches[0].passName == "late_depth");
		CHECK(actual.decl.patches[0].attachment == std::string{kDepthName});
		CHECK(actual.decl.patches[0].usage == RgUsage::depthWrite);
		CHECK(actual.decl.patches[0].originalStoreOp == RgStoreOp::dontCare);
		CHECK(actual.decl.patches[0].newStoreOp == RgStoreOp::store);
	}
}

}  // namespace Knodax
