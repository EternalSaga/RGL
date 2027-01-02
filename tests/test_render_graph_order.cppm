module;
/**
 * test_render_graph_order —— 目录次序契约的**行为矩阵**（长程计划 §4 P2-c / §7 T7b2 的前置）
 *
 * ## 被测是什么
 * 链上特性（velocity / velocity_skinned / ssr / aa.taa / ao_apply / 诊断两枚）的落图次序
 * **不再**由装饰器内联判定（旧谓词已随 §7 T9c 删除），而由两份东西共同承载：
 *   ① 目录申报 `RgImplementationDesc::after/before`（kdx/scene/render_graph/render_graph_features_catalog.cppm）；
 *   ② `checkAdoptionOrder`（kdx/scene/render_graph/render_graph_feature_compiler_impl.cppm）：adopt 时若
 *      「必须在我之前的那一枚」的 provides pass 已在图里 → `RgRefusalCode::orderConflict`。
 * 旧护栏 `decoration_order_predicate_checks`（docs/风格检查规则.md §15.7 记其退役）扫的是 ① 之前的
 * 旧轨，链装饰器全部退场后它的锚点消费者会归零。本文件是换轨后的**永久机器判据**：
 * 目录边在 / 错误顺序会被拒 / **删掉一条边就红**。（入口面另有一条 = `production_decorator_checks`，
 * 它只管"不许再新增生产 `decorate*Pass`"，不判次序。）
 *
 * ## 三组各钉什么（判据分工，不是重复覆盖）
 *  - **组 1（静态申报面）**：把期望链边、`requiresFeatures`、`providesPasses` 在测试侧**硬编码**
 *    逐条对账。它是独立见证：期望值不来自被测码，所以「目录里删一条边」当场红。
 *    `after` 与 `before` 都钉（§7 T9b 起诊断两枚有边）：把某条边从 `after` 挪去 `before`
 *    也会红（申报面变了）。
 *  - **组 2（运行期行为面）**：每一对「必须在前的 A / 在后的 B」跑**两种顺序**：正确序两枚都落得成
 *    且 B 排在 A 之后（= 计划要求的"插到的位置稳定"）；错误序第二枚返回 `orderConflict`、
 *    点名是哪一枚的申报被违反、且图一个字节不变。
 *  - **组 3（自敏感变异）**：测试内部复制 catalog 并删掉**一条**期望边，用同一份错误顺序再 adopt
 *    ⟹ 拒绝**消失**（坏形态真的成形），且这张坏图 `compileRenderGraph` 照样通过。这条是本文件
 *    存在的理由：它证明组 2 的 `orderConflict` 来自那条目录边，不是恒拒；也证明除本矩阵外
 *    **没有任何别的判据**看得见挪错序的图。另配对照变异（删一条与本对无关的边 ⟹ 仍拒）证明
 *    变异是逐条边的，不是"一动 catalog 就全绿/全红"。
 *
 * ## 变异红线（哪个变异让我红）
 *  - 删目录里任一条 `after` 边 → 组 1 红（该条边）+ 组 3 的对应行红（同一错误序不再 orderConflict）。
 *  - 往 `after` 里多加一条边 / 改 `providesPasses` 的名字 → 组 1 红。
 *  - `checkAdoptionOrder` 的 `mustPrecede` 写反（把 `other.after` 改成 `impl.after`）→ 组 2 红。
 *  - `adoptFeature` 里 `checkAdoptionOrder` 的调用被删或挪到 plan 之后 → 组 2 红（错误序会落图）。
 *  - 拒绝码/anchor/feature 三格里任一格填错 → 组 2 红。
 *  - 图被半途修改（`adoptFeature` 的 working 副本换成原地写）→ 组 2 的"图不变"断言红。
 *
 * **实跑变异读数**（2026-12-08 本机 strixhalo-gentoo，改的是 `render_graph_features_catalog.cppm`
 * 真目录、跑 `-tc="*目录次序矩阵*"`）：删 `aa.taa.after` 的 `"velocity"` → 3 例 / 9 断言红
 * （组 1 的 after 集合 + 组 2 的 velocity→aa.taa 那一行 + 组 3 的基线①与删边夹具守卫）；
 * 换成删 `ao_apply.after` 的 `"ssr"` → 也是 3 例 / 9 断言红，但红的是 ssr→ao_apply 那一行
 * （= 变异逐条边生效，不是"一动目录就全红"）；还原目录后重编 → 3 例 / 4490 断言全绿。
 *
 * 纯 CPU：不建 VkDevice，不启动引擎。
 */
#include <doctest/doctest.h>
#include <initializer_list>  // modules 环境坑：花括号列表不随 import 带进来（kdx-test-discipline）
export module test_render_graph_order;

import kdxstd;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import runtime_config;
import shadow_config;

namespace Knodax {
namespace {

// ─────────────────────────── 夹具：base 图 + 两份 runtime ───────────────────────────

/** 与 main:graph 同形的 base（deferred + 无条件 shadow）；同 test_render_graph_feature_compiler。 */
RgGraphDesc chainBaseGraph() {
	RgGraphDesc desc = deferredRenderGraphDesc();
	buildShadowBasePasses(desc, 4096u);
	return desc;
}

/** 所有能力都可用（本文件不考能力门，只考次序）。 */
RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/**
 * 合法基准 runtime 的公共底座：restir / denoise 五道门显式关（出厂默认是开的而 `rtgiRealtime` 关
 * ⟹ 整份状态非法 = `report.selectionRefusal` 有值 ⟹ 任何 adopt 都先带回那份非法，本文件要钉的
 * `orderConflict` 永远看不到）。同 `test_render_graph.cppm::legalBaseRuntime`。
 */
RuntimeConfig legalBaseRuntime() {
	RuntimeConfig runtime;
	runtime.rtgiRestirSpatial = false;
	runtime.rtgiDenoiseShape = false;
	runtime.rtgiDenoiseSplitTail = false;
	return runtime;
}

/** aa=taa 档 + 链上特性全开（ssr / velocity / velocity_skinned / aa.taa / water 同时生效）。 */
RuntimeConfig taaChainRuntime() {
	auto runtime = legalBaseRuntime();
	runtime.aa = AaMode::taa;
	runtime.ssrEnabled = true;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.water.enabled = true;
	return runtime;
}

/** aa=fsr 档 + 链上特性全开（ssr / velocity / velocity_skinned / ao_apply / water 同时生效）。 */
RuntimeConfig fsrChainRuntime() {
	auto runtime = legalBaseRuntime();
	runtime.aa = AaMode::fsr;
	runtime.ssrEnabled = true;
	runtime.velocityField = true;
	runtime.velocityObjectMotion = true;
	runtime.water.enabled = true;
	return runtime;
}

/** 一次 adopt 要的四个入参（按值持有：组 3 要在副本上变异）。 */
struct OrderEnv {
	RgFeatureCatalog catalog;
	RgGraphState state;
	RgCapability capability;
	RgResolutionReport report;
};

/** 由 runtime 造 adopt 环境（能力全开）。诊断门只影响两枚 diagnostics.* 是否 active。 */
OrderEnv makeOrderEnv(const RuntimeConfig& runtime, bool diagnosticsPicking = false) {
	OrderEnv env;
	env.catalog = builtinFeatureCatalog();
	env.state = builtinIntent(runtime, ShadowConfig{}, diagnosticsPicking);
	env.capability = allCapabilities();
	env.report = resolve(env.state, env.catalog, env.capability);
	return env;
}

/** 矩阵的几种 runtime 档（决定一对特性在哪份合法 runtime 下可同时启用）。 */
enum class ChainEnv : uint8_t { taa, fsr, taaDiagnostics };

/** 按档取那份"链上特性全部生效"的环境（构造一次，逐用例复用）。 */
const OrderEnv& orderEnv(ChainEnv which) {
	static const OrderEnv kTaa = makeOrderEnv(taaChainRuntime());
	static const OrderEnv kFsr = makeOrderEnv(fsrChainRuntime());
	// 诊断两枚共用 diagnosticsPicking 门；配 taa 档让「highlight 与链上特性」这一对也可比。
	static const OrderEnv kDiag = makeOrderEnv(taaChainRuntime(), /*diagnosticsPicking=*/true);
	return which == ChainEnv::taa ? kTaa : which == ChainEnv::fsr ? kFsr : kDiag;
}

/**
 * 测试用 plan provider：把 C++ oracle 挂到 water / aa.fsr（生产 owner 都是 Lua，
 * 本文件测目录次序，不测脚本装载本身）。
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

/** 进程内唯一实例（adopt 只借用，不持有）。 */
const RgPlanProvider* waterOracle() {
	static const OraclePlanProvider kProvider;
	return &kProvider;
}

/** 走目录入口落图（次序拒绝 = `orderConflict` 只从这里出）。 */
RgRefusal adoptWith(const OrderEnv& env, RgGraphDesc& desc, std::string_view feature) {
	return adoptFeature(desc, env.catalog, env.state, env.report, feature, {}, waterOracle());
}

// ─────────────────────────── 夹具：图观察与比较 ───────────────────────────

/** 某 pass 的下标（不在图里 = npos）。测试侧自建反查，不吃被测的查找函数。 */
size_t passIndexOf(const RgGraphDesc& desc, std::string_view name) {
	for (size_t i = 0; i < desc.passes.size(); ++i)
		if (desc.passes[i].name == name)
			return i;
	return std::string_view::npos;
}

/** 附件逐字段相等（字段清单 = `:model` 的 `visitAttachmentFields`，本文件不手抄第二份）。 */
void checkSameAttachment(const RgAttachmentDesc& a, const RgAttachmentDesc& b, size_t i) {
	visitAttachmentFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		CHECK_MESSAGE(x == y, "attachment[" << i << "] " << field);
	});
}

/** pass 内一条附件引用逐字段相等（清单 = `visitPassAttachmentFields`）。 */
void checkSamePassAttachment(const RgPassAttachment& a, const RgPassAttachment& b,
	const char* list, size_t i) {
	visitPassAttachmentFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		CHECK_MESSAGE(x == y, list << "[" << i << "] " << field);
	});
}

/** pass 逐字段相等（标量清单 = `visitPassFields`；两个数组由本函数自己循环）。 */
void checkSamePass(const RgPassDesc& a, const RgPassDesc& b, size_t i) {
	visitPassFields(a, b, [&](std::string_view field, const auto& x, const auto& y) {
		CHECK_MESSAGE(x == y, "pass[" << i << "] " << field);
	});
	REQUIRE_MESSAGE(a.outputs.size() == b.outputs.size(), "pass[" << i << "] outputs size");
	for (size_t j = 0; j < a.outputs.size(); ++j)
		checkSamePassAttachment(a.outputs[j], b.outputs[j], "outputs", j);
	REQUIRE_MESSAGE(a.inputs.size() == b.inputs.size(), "pass[" << i << "] inputs size");
	for (size_t j = 0; j < a.inputs.size(); ++j)
		checkSamePassAttachment(a.inputs[j], b.inputs[j], "inputs", j);
}

/** 两图逐字段相等（拒绝侧"图一个字节不许动"的判据；只数 size 挡不住挪位与多一条输入）。 */
void checkSameGraph(const RgGraphDesc& expected, const RgGraphDesc& actual) {
	REQUIRE(expected.attachments.size() == actual.attachments.size());
	for (size_t i = 0; i < expected.attachments.size(); ++i)
		checkSameAttachment(expected.attachments[i], actual.attachments[i], i);
	REQUIRE(expected.passes.size() == actual.passes.size());
	for (size_t i = 0; i < expected.passes.size(); ++i)
		checkSamePass(expected.passes[i], actual.passes[i], i);
}

/** 集合相等（顺序无关：`after` 里的先后不承重，被报的 anchor 由目录序决定）。 */
bool sameAsSet(std::vector<std::string> actual, std::vector<std::string> expected) {
	std::ranges::sort(actual);  // 两个入参都按值：排序不碰调用方那份目录
	std::ranges::sort(expected);
	return actual == expected;
}

/** 目录里取一枚实现（缺失 = 测试夹具漂了，直接 REQUIRE 红）。 */
const RgImplementationDesc& implOf(const RgFeatureCatalog& catalog, std::string_view id) {
	const auto* impl = catalog.implementation(id);
	REQUIRE(impl != nullptr);
	return *impl;
}

// ─────────────────────────── 组 2 的行表 ───────────────────────────

/**
 * 矩阵一行 = 「A 必须先于 B」这一条目录申报的运行期形态。
 * @param first A：必须在先落图的那枚
 * @param second B：必须在后落图的那枚
 * @param firstPass A 落图后图上应出现的见证 pass（**测试侧字面量**：目录 `providesPasses` 漂了要红）
 * @param secondPass B 的见证 pass
 * @param env 能把 A/B 同时点亮的那份合法 runtime 档
 * @param needs A 自己的 plan 要求先落图的前置（例：`velocity_skinned` 的 prepass 写的就是 velocity）
 */
struct OrderRow {
	const char* first;
	const char* second;
	const char* firstPass;
	const char* secondPass;
	ChainEnv env;
	std::vector<const char*> needs;
};

/**
 * 矩阵行（覆盖目录里可配成"错误序"的链边：`velocity.after∋ssr`、
 * `aa.taa.after∋{ssr,velocity,velocity_skinned}`、`ao_apply.after∋{ssr,velocity,
 * velocity_skinned}`、`water.after∋{ssr,aa.taa,ao_apply}`（P1-E1 链尾），以及 §7 T9b 的
 * 诊断边 `highlight.after∋picking`、`highlight.before∋{ssr, aa.taa, water}`）。
 * ⚠ 几条**不凑**的边，各写清为什么不归本矩阵：
 *  - `velocity_skinned.after∋velocity`：矩阵要求"先手 B 单独落得成"，而
 *    `planVelocitySkinned` 的 prepass 写的就是 velocity 那张附件、velocity pass 不在图里时
 *    它自己先以 `missingFeature` 拒掉 ⟹ 这一对配不出可比较的两种顺序。它由组 1（申报面）
 *    钉住，不在这里用非法形态硬凑。
 *  - `aa.taa` ↔ `ao_apply`：同一个 aa 槽的替代项，互斥，不可能同时在图里。
 *  - `velocity.after∋gi.realtime`：要 RTGI 实时链在场 → `test_render_graph_feature_rtgi_plan.cppm`。
 *  - `highlight.before` 的其余三枚（velocity / velocity_skinned / ao_apply）：同一机制，
 *    由组 1 的集合断言覆盖，不逐条复制 SUBCASE（water 另有自己的一行）。
 */
const std::vector<OrderRow>& orderRows() {
	static const std::vector<OrderRow> kRows = {
		{"ssr", "velocity", "ssr", "velocity", ChainEnv::taa, {}},
		{"ssr", "aa.taa", "ssr", "taa", ChainEnv::taa, {}},
		{"ssr", "ao_apply", "ssr", "ao_apply", ChainEnv::fsr, {}},
		{"velocity", "aa.taa", "velocity", "taa", ChainEnv::taa, {}},
		{"velocity", "ao_apply", "velocity", "ao_apply", ChainEnv::fsr, {}},
		{"velocity_skinned", "aa.taa", "velocity_skinned", "taa", ChainEnv::taa, {"velocity"}},
		{"velocity_skinned", "ao_apply", "velocity_skinned", "ao_apply", ChainEnv::fsr,
			{"velocity"}},
		// P1-E1：水面在链上（aa.taa / ssr / ao_apply 之后；aa.fsr 阶段 1 纳图后排在
		// 水面之后，另有专门的 aa.fsr 行）。
		{"ssr", "water", "ssr", "water", ChainEnv::taa, {}},
		{"aa.taa", "water", "taa", "water", ChainEnv::taa, {}},
		{"ao_apply", "water", "ao_apply", "water", ChainEnv::fsr, {}},
		// 阶段 3：上采样节点（自家 8 pass，首 pass = upscale_prepare_inputs）排在
		// ao_apply / water 之后（读链头输出、tonemap 之前）。
		{"ao_apply", "aa.fsr", "ao_apply", "upscale_prepare_inputs", ChainEnv::fsr,
			{"velocity"}},
		{"water", "aa.fsr", "water", "upscale_prepare_inputs", ChainEnv::fsr, {"velocity"}},
		// §7 T9b：诊断两条（picking 无边，只作为 highlight 的 after 前置）。
		{"diagnostics.picking", "diagnostics.highlight", "picking", "highlight",
			ChainEnv::taaDiagnostics, {}},
		{"diagnostics.highlight", "aa.taa", "highlight", "taa", ChainEnv::taaDiagnostics, {}},
		{"diagnostics.highlight", "ssr", "highlight", "ssr", ChainEnv::taaDiagnostics, {}},
		// highlight 也必须先于水面（before 边；晚落 = 高亮写进一张没人读的图）。
		{"diagnostics.highlight", "water", "highlight", "water", ChainEnv::taaDiagnostics, {}},
	};
	return kRows;
}

/** 依次落图（前置 + 本对的先手）；任一步失败 = 夹具不成立，直接红。 */
void adoptSequence(const OrderEnv& env, RgGraphDesc& desc, const std::vector<const char*>& ids) {
	for (const char* id : ids) {
		const RgRefusal refusal = adoptWith(env, desc, id);
		REQUIRE_MESSAGE(!refusal.refused(), "落图 '" << id << "' 失败：" << refusal.message);
	}
}

/** 正确序：两枚都落得成，且 B 的见证 pass 排在 A 之后、二者都在 tonemap 之前。 */
void checkCorrectOrder(const OrderRow& row) {
	const OrderEnv& env = orderEnv(row.env);
	RgGraphDesc desc = chainBaseGraph();
	std::vector<const char*> plan = row.needs;
	plan.push_back(row.first);
	plan.push_back(row.second);
	adoptSequence(env, desc, plan);
	const size_t firstAt = passIndexOf(desc, row.firstPass);
	const size_t secondAt = passIndexOf(desc, row.secondPass);
	const size_t consumerAt = passIndexOf(desc, "tonemap");
	REQUIRE(firstAt != std::string_view::npos);
	REQUIRE(secondAt != std::string_view::npos);
	REQUIRE(consumerAt != std::string_view::npos);
	CHECK_MESSAGE(firstAt < secondAt, row.first << " 的 pass 必须排在 " << row.second << " 之前");
	CHECK(secondAt < consumerAt);
	CHECK(compileRenderGraph(desc).has_value());  // 装配序的图必须仍是合法图
}

/** 错误序：先手落得成，第二枚被目录申报拒掉，且图一个字节不变、也没留下 A 的 pass。 */
void checkWrongOrder(const OrderRow& row) {
	const OrderEnv& env = orderEnv(row.env);
	RgGraphDesc desc = chainBaseGraph();
	std::vector<const char*> plan = row.needs;
	plan.push_back(row.second);
	adoptSequence(env, desc, plan);
	REQUIRE(passIndexOf(desc, row.secondPass) != std::string_view::npos);
	REQUIRE(passIndexOf(desc, row.firstPass) == std::string_view::npos);  // 前置守卫：有对象可撞

	const RgGraphDesc before = desc;
	const RgRefusal refusal = adoptWith(env, desc, row.first);
	CHECK(refusal.code == RgRefusalCode::orderConflict);
	CHECK(refusal.feature == std::string{row.first});   // 显式转串：doctest 只会把 const char* 成员印成地址
	CHECK(refusal.anchor == std::string{row.second});   // 点名是哪一枚的申报被违反
	CHECK_MESSAGE(refusal.message.find(row.secondPass) != std::string::npos,
		"消息要能归因（点名已在图里的那条 pass）");
	CHECK(passIndexOf(desc, row.firstPass) == std::string_view::npos);
	checkSameGraph(before, desc);
}

// ─────────────────────────── 组 3 的变异工具 ───────────────────────────

/**
 * 从 catalog 副本里删掉一条 `after` 边。
 * 🔴 删不到 = 夹具与目录已经对不上（组 1 也会红），这里直接 REQUIRE 红，
 * 免得"变异没生效"被读成"删边不影响判据"。
 */
void eraseAfterEdge(RgFeatureCatalog& catalog, std::string_view implId, std::string_view edge) {
	for (auto& impl : catalog.implementations) {
		if (impl.id != implId)
			continue;
		const auto it = std::ranges::find(impl.after, std::string{edge});
		REQUIRE_MESSAGE(it != impl.after.end(),
			"目录里 '" << implId << "'.after 不含 '" << edge << "'（夹具漂了）");
		impl.after.erase(it);
		return;
	}
	FAIL("目录里没有实现 '" << implId << "'");
}

/**
 * 从 catalog 副本里删掉一条 `before` 边（删不到 = REQUIRE 红，理由同 `eraseAfterEdge`）。
 */
void eraseBeforeEdge(RgFeatureCatalog& catalog, std::string_view implId, std::string_view edge) {
	for (auto& impl : catalog.implementations) {
		if (impl.id != implId)
			continue;
		const auto it = std::ranges::find(impl.before, std::string{edge});
		REQUIRE_MESSAGE(it != impl.before.end(),
			"目录里 '" << implId << "'.before 不含 '" << edge << "'（夹具漂了）");
		impl.before.erase(it);
		return;
	}
	FAIL("目录里没有实现 '" << implId << "'");
}

/** 错误序落图并把结果分类回报（组 3 要看"拒绝消失后坏图长什么样"，不能只看码）。 */
struct WrongOrderOutcome {
	RgRefusal refusal;
	size_t firstAt = std::string_view::npos;   // A 的见证 pass 下标（没落图 = npos）
	size_t secondAt = std::string_view::npos;  // B 的见证 pass 下标
	bool compiles = false;                     // 这张图 compile 过不过
};

/** 按错误顺序落图（B 先、A 后），返回拒绝 + 图形态观察。 */
WrongOrderOutcome adoptWrongOrder(const OrderEnv& env, const OrderRow& row,
	const RgFeatureCatalog& catalog) {
	WrongOrderOutcome out;
	RgGraphDesc desc = chainBaseGraph();
	std::vector<const char*> plan = row.needs;
	plan.push_back(row.second);
	// 🔴 只有 `catalog` 换成变异副本：`report` / `state` 仍来自未变异的目录。`after` 边不进
	//   生效闭包（那里只看 requiresFeatures + 能力），所以这份副本改的**只有**次序判据。
	const OrderEnv scoped{catalog, env.state, env.capability, env.report};
	adoptSequence(scoped, desc, plan);
	out.refusal = adoptFeature(desc, catalog, env.state, env.report, row.first);
	out.firstAt = passIndexOf(desc, row.firstPass);
	out.secondAt = passIndexOf(desc, row.secondPass);
	out.compiles = compileRenderGraph(desc).has_value();
	return out;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 组 1：目录申报面的独立见证（期望值全在这里硬编码，不来自被测码）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("目录次序矩阵 1：链上 after / before / requires / provides 的逐条独立见证") {
	const RgFeatureCatalog catalog = builtinFeatureCatalog();
	// 期望的 `after` 全集（= 组 2 那些行的申报来源）。逐条读法：
	//   velocity.after            ⟹ ssr 在 velocity 之前
	//   velocity_skinned.after    ⟹ velocity_skinned 在 velocity 之后
	//   aa.taa.after              ⟹ ssr / velocity / velocity_skinned 都在 aa.taa 之前
	//   ao_apply.after            ⟹ 同前三枚都在 ao_apply 之前
	//   water.after（P1-E1）       ⟹ TAA/FSR/SSR/ao_apply 都在水面之前（水面 = 后处理链尾）
	struct Expect {
		const char* id;
		std::vector<std::string> after;
	};
	static const Expect kExpect[] = {
		{"ssr", {}},
		{"velocity", {"ssr", "gi.realtime"}},
		{"velocity_skinned", {"velocity"}},
		{"aa.taa", {"ssr", "velocity", "velocity_skinned"}},
		{"ao_apply", {"ssr", "velocity", "velocity_skinned"}},
		{"water", {"aa.taa", "ssr", "ao_apply"}},
		{"aa.fsr",
			{"velocity", "velocity_skinned", "ssr", "ao_apply", "water", "vfx", "bloom"}},
	};
	for (const auto& want : kExpect) {
		INFO("实现 " << want.id);
		const RgImplementationDesc& impl = implOf(catalog, want.id);
		CHECK(impl.before.empty());  // 今天没有一条次序边住在 before 上（矩阵只认 after）
		CHECK(sameAsSet(impl.after, want.after));
		for (const auto& earlier : want.after)
			CHECK_MESSAGE(catalog.implementation(earlier) != nullptr,
				"申报指向不存在的实现 " << earlier);
	}
	// 反向半边（防"把 after 写成大全集"这种糊法：这几对不许有申报）
	CHECK(sameAsSet(implOf(catalog, "velocity").after, {"ssr", "gi.realtime"}));
	CHECK(std::ranges::find(implOf(catalog, "aa.taa").after, "ao_apply")
		== implOf(catalog, "aa.taa").after.end());  // 两者互斥（同一个 aa 槽），无次序边
	CHECK(std::ranges::find(implOf(catalog, "ao_apply").after, "aa.taa")
		== implOf(catalog, "ao_apply").after.end());
	CHECK(std::ranges::find(implOf(catalog, "velocity").after, "velocity_skinned")
		== implOf(catalog, "velocity").after.end());  // 反向会成环
	CHECK(std::ranges::find(implOf(catalog, "ssr").after, "velocity")
		== implOf(catalog, "ssr").after.end());

	// 前置闭包：矩阵行能不能"同时启用"由这几条决定（组 2 的 runtime 组合据此构造）。
	CHECK(sameAsSet(implOf(catalog, "velocity_skinned").requiresFeatures, {"velocity"}));
	CHECK(sameAsSet(implOf(catalog, "aa.fsr").requiresFeatures, {"velocity"}));
	CHECK(sameAsSet(implOf(catalog, "ao_apply").requiresFeatures, {"aa.fsr"}));
	CHECK(implOf(catalog, "velocity").requiresFeatures.empty());
	CHECK(implOf(catalog, "aa.taa").requiresFeatures.empty());

	// providesPasses：`checkAdoptionOrder` 认的就是"这些 pass 里有没有一条在图里"，
	// 改名 = 那条申报静默失效 ⟹ 必须在这里钉死（组 2 的见证 pass 字面量同源）。
	CHECK(sameAsSet(implOf(catalog, "ssr").providesPasses, {"ssr_trace", "ssr"}));
	CHECK(sameAsSet(implOf(catalog, "velocity").providesPasses, {"velocity"}));
	CHECK(sameAsSet(implOf(catalog, "velocity_skinned").providesPasses, {"velocity_skinned"}));
	CHECK(sameAsSet(implOf(catalog, "aa.taa").providesPasses, {"taa", "taa_commit"}));
	CHECK(sameAsSet(implOf(catalog, "ao_apply").providesPasses, {"ao_apply"}));
	// 阶段 3 默认实现 = 自家 8 pass（vendor 单节点 `upscale` 保留对照，不在默认 provides）。
	CHECK(sameAsSet(implOf(catalog, "aa.fsr").providesPasses,
		{"upscale_prepare_inputs", "upscale_luma_pyramid", "upscale_shading_change_pyramid",
			"upscale_shading_change", "upscale_prepare_reactivity",
			"upscale_luma_instability", "upscale_accumulate_sharpen", "upscale_rcas"}));
	CHECK(sameAsSet(implOf(catalog, "aa.fsr").providesAttachments,
		{"upscale_out", "upscale_param_buffer", "upscale_new_locks", "upscale_lanczos_lut",
			"upscale_spd_atomic", "upscale_accumulation_1", "upscale_accumulation_2",
			"upscale_internal_upscaled_1", "upscale_internal_upscaled_2",
			"upscale_default_reactivity_mask", "upscale_dilated_reactive_masks",
			"upscale_spd_mips", "upscale_default_exposure", "upscale_frame_info",
			"upscale_luma_history_1", "upscale_luma_history_2", "upscale_luma_1",
			"upscale_luma_2", "upscale_shading_change", "upscale_farthest_depth_mip1",
			"upscale_intermediate_fp16x1", "upscale_dilated_depth",
			"upscale_dilated_motion_vectors", "upscale_reconstructed_prev_nearest_depth"}));

	// ── 诊断两枚（§7 T9b：两条边与「highlight 改由 compileFeatures 落图」同批落地）──
	// picking 无边；highlight 两条：
	//   after  = picking 先落（highlight 的 depth 来源要看得到它）；
	//   before = 链上八枚等 highlight 先叠好场景色（taa/ssr/water/bloom/vfx 会把 tonemap 的色输入改走自己的输出）。
	// ⚠ 独立见证：期望值写在这里，不读被测码；删边/挪边当场红。
	CHECK(implOf(catalog, "diagnostics.picking").after.empty());
	CHECK(implOf(catalog, "diagnostics.picking").before.empty());
	CHECK(sameAsSet(implOf(catalog, "diagnostics.highlight").after,
		{"diagnostics.picking"}));
	CHECK(sameAsSet(implOf(catalog, "diagnostics.highlight").before,
		{"ssr", "velocity", "velocity_skinned", "aa.taa", "ao_apply", "water", "bloom", "vfx"}));
	// providesPasses 是 `checkAdoptionOrder` 认人的唯一依据（改名 = 边静默失效）。
	CHECK(sameAsSet(implOf(catalog, "diagnostics.picking").providesPasses, {"picking"}));
	CHECK(sameAsSet(implOf(catalog, "diagnostics.highlight").providesPasses, {"highlight"}));
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 2：两种顺序的行为矩阵（正确序成功且位置稳定；错误序 orderConflict 且不动图）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("目录次序矩阵 2：链上每一对前驱/后继按两种顺序落图（装配序成、错序 orderConflict）") {
	REQUIRE_FALSE(orderEnv(ChainEnv::taa).report.selectionRefusal.refused());
	REQUIRE_FALSE(orderEnv(ChainEnv::fsr).report.selectionRefusal.refused());
	for (const auto& row : orderRows()) {
		SUBCASE((std::string{row.first} + " → " + row.second).c_str()) {
			// 夹具自证：两枚在这一档下确实同时生效（生效判定是 adoptFeature 的第一道门，
			// 没开就只回 featureNotActive，本组要钉的 orderConflict 永远看不到）。
			REQUIRE(std::ranges::find(orderEnv(row.env).report.activeFeatures, row.first)
				!= orderEnv(row.env).report.activeFeatures.end());
			REQUIRE(std::ranges::find(orderEnv(row.env).report.activeFeatures, row.second)
				!= orderEnv(row.env).report.activeFeatures.end());
			checkCorrectOrder(row);
			checkWrongOrder(row);
		}
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 组 3：自敏感变异（删一条目录边 ⟹ 同一错误序不再 orderConflict）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("目录次序矩阵 3：自敏感变异——删一条目录边错误序就放行，且坏图 compile 照样过") {
	const OrderRow taaRow{"velocity", "aa.taa", "velocity", "taa", ChainEnv::taa, {}};
	const OrderRow fsrRow{"ssr", "ao_apply", "ssr", "ao_apply", ChainEnv::fsr, {}};

	// ① 基线（catalog 不动）：两条错误序都是 orderConflict。
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taa), taaRow, orderEnv(ChainEnv::taa).catalog)
		.refusal.code == RgRefusalCode::orderConflict);
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::fsr), fsrRow, orderEnv(ChainEnv::fsr).catalog)
		.refusal.code == RgRefusalCode::orderConflict);

	// ② 删掉 `aa.taa.after` 里的 "velocity"（= 组 1 会红的那个变异，这里在副本上做）：
	//    同一份错误顺序**不再**被拒，坏形态真的成形（velocity 落在 taa 之后 = 吃不到时域滤波），
	//    而这张图 compileRenderGraph 照样通过 ⟹ 除本矩阵外没有任何判据看得见它。
	RgFeatureCatalog lostTaa = builtinFeatureCatalog();
	eraseAfterEdge(lostTaa, "aa.taa", "velocity");
	const WrongOrderOutcome lost = adoptWrongOrder(orderEnv(ChainEnv::taa), taaRow, lostTaa);
	CHECK_FALSE(lost.refusal.refused());
	REQUIRE(lost.firstAt != std::string_view::npos);
	REQUIRE(lost.secondAt != std::string_view::npos);
	CHECK_MESSAGE(lost.firstAt > lost.secondAt, "删边后 velocity 落到了时域滤波之后（坏形态）");
	CHECK(lost.compiles);

	// ③ 变异是**逐条边**的：同一次删边不影响另一条申报（ssr 那条仍在 ⟹ 仍拒），
	//    删一条与本对无关的边（velocity.after 的 gi.realtime）也不影响本对。
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taa), {"ssr", "aa.taa", "ssr", "taa",
		ChainEnv::taa, {}}, lostTaa).refusal.code == RgRefusalCode::orderConflict);
	RgFeatureCatalog lostUnrelated = builtinFeatureCatalog();
	eraseAfterEdge(lostUnrelated, "velocity", "gi.realtime");
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taa), taaRow, lostUnrelated).refusal.code
		== RgRefusalCode::orderConflict);

	// ④ 删 `ao_apply.after` 里的 "ssr" 只放行 ssr→ao_apply 那一半，
	//    velocity→ao_apply 仍拒（"删掉任一条只该红对应那一半"的反面同样成立）。
	RgFeatureCatalog lostFsr = builtinFeatureCatalog();
	eraseAfterEdge(lostFsr, "ao_apply", "ssr");
	CHECK_FALSE(adoptWrongOrder(orderEnv(ChainEnv::fsr), fsrRow, lostFsr).refusal.refused());
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::fsr),
		{"velocity", "ao_apply", "velocity", "ao_apply", ChainEnv::fsr, {}},
		lostFsr).refusal.code == RgRefusalCode::orderConflict);

	// ⑤ 用未变异的目录再来一次：断言复原（证明 ②④ 是那份副本造成的，不是顺序状态泄漏）。
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taa), taaRow, orderEnv(ChainEnv::taa).catalog)
		.refusal.code == RgRefusalCode::orderConflict);

	// ⑥ T9b：`highlight.after` 的 picking 边也是真判据（每条基线都先自证再变异）。
	//    删掉它 ⟹ 先 highlight 后 picking 不再被拒（picking 晚落，highlight 算计划时看不到它，
	//    depth 来源可能错档）。
	const OrderRow pickingRow{"diagnostics.picking", "diagnostics.highlight", "picking",
		"highlight", ChainEnv::taaDiagnostics, {}};
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taaDiagnostics), pickingRow,
		orderEnv(ChainEnv::taaDiagnostics).catalog).refusal.code
		== RgRefusalCode::orderConflict);
	RgFeatureCatalog lostPickingAfter = builtinFeatureCatalog();
	eraseAfterEdge(lostPickingAfter, "diagnostics.highlight", "diagnostics.picking");
	const WrongOrderOutcome lostAfter = adoptWrongOrder(orderEnv(ChainEnv::taaDiagnostics),
		pickingRow, lostPickingAfter);
	CHECK_FALSE(lostAfter.refusal.refused());
	REQUIRE(lostAfter.firstAt != std::string_view::npos);
	REQUIRE(lostAfter.secondAt != std::string_view::npos);
	CHECK(lostAfter.compiles);

	// ⑦ T9b：`highlight.before` 的 aa.taa 边。删掉它 ⟹ 先 taa 后 highlight 不再被拒，
	//    且 highlight 真的落到时域滤波之后（taa 已把 tonemap 的色输入改走 taa_out = 高亮白画）。
	const OrderRow beforeTaaRow{"diagnostics.highlight", "aa.taa", "highlight", "taa",
		ChainEnv::taaDiagnostics, {}};
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taaDiagnostics), beforeTaaRow,
		orderEnv(ChainEnv::taaDiagnostics).catalog).refusal.code
		== RgRefusalCode::orderConflict);
	RgFeatureCatalog lostTaaBefore = builtinFeatureCatalog();
	eraseBeforeEdge(lostTaaBefore, "diagnostics.highlight", "aa.taa");
	const WrongOrderOutcome lostBefore = adoptWrongOrder(orderEnv(ChainEnv::taaDiagnostics),
		beforeTaaRow, lostTaaBefore);
	CHECK_FALSE(lostBefore.refusal.refused());
	REQUIRE(lostBefore.firstAt != std::string_view::npos);
	REQUIRE(lostBefore.secondAt != std::string_view::npos);
	CHECK_MESSAGE(lostBefore.firstAt > lostBefore.secondAt,
		"删边后 highlight 落到了时域滤波之后（坏形态）");
	CHECK(lostBefore.compiles);

	// ⑧ P1-E1：`water.after` 的 aa.taa 边。删掉它 ⟹ 先 water 后 taa 不再被拒，
	//    且 taa 真的落到水面之后（水面读不到 TAA 输出 = 链尾位置失效）。
	const OrderRow waterRow{"aa.taa", "water", "taa", "water", ChainEnv::taa, {}};
	CHECK(adoptWrongOrder(orderEnv(ChainEnv::taa), waterRow, orderEnv(ChainEnv::taa).catalog)
		.refusal.code == RgRefusalCode::orderConflict);
	RgFeatureCatalog lostWaterAfter = builtinFeatureCatalog();
	eraseAfterEdge(lostWaterAfter, "water", "aa.taa");
	const WrongOrderOutcome lostWater = adoptWrongOrder(orderEnv(ChainEnv::taa), waterRow,
		lostWaterAfter);
	CHECK_FALSE(lostWater.refusal.refused());
	REQUIRE(lostWater.firstAt != std::string_view::npos);
	REQUIRE(lostWater.secondAt != std::string_view::npos);
	CHECK_MESSAGE(lostWater.firstAt > lostWater.secondAt,
		"删边后 taa 落到了水面之后（坏形态）");
	CHECK(lostWater.compiles);
}

}  // namespace Knodax
