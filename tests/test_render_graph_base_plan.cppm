module;
#include <doctest/doctest.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/**
 * test_render_graph_base_plan —— 阶段 3 P1 验收（纯 CPU，零设备）：
 *  ① 显式选路 `render_graph_config`：preset / graph=stylized/... 解析；空表/缺文件/旧
 *     attachments/passes 数据表/variant/未知键/两键同现/非法名字全部结构化拒绝并点名 Lua plan；
 *  ② 生产 base plan `kdx/data/plans/base/builtin_deferred.lua`（role plan base）经
 *     `evaluateBasePlanGraph` 从空图求值，与 C++ oracle（`deferredRenderGraphDesc()` +
 *     `buildShadowBasePasses(..., kShadowMapSize)`）逐字段（含 clear.*）、图摘要、附件表摘要
 *     等价并可编译；每次求值重新执行 plan（不缓存求值结果）；
 *  ③ base plan 装载/求值失败 = 结构化拒绝（不回落 C++ 基图）；错角色/缺档/非法选路均拒；
 *  ④ 运行期特效语义组合/重编译：经 `RgGraphEditorService` trial/commit 开关 water/vfx/taa、
 *     组合次序变化可重编译且能关回基线；trial 不提交；拒绝/坏选路保留旧 committed 图；
 *     选路（preset/stylized）切换重新求值，失败不回落；
 *  ⑤ `backprop` 单开关：`builtinIntent` 从 `trainingActive` 唯一种入、canonical state hash
 *     纳入、base/feature plan 的 `RgPlanInput::backprop` 接线、默认推断图零训练节点/附件。
 */

export module test_render_graph_base_plan;

import kdxstd;
import file_io;
import render_graph;
import render_graph_compiler;  // 编译入口（阶段 4c 独立模块）
import render_graph_features;
import render_graph_feature_compiler;
import render_graph_assembly;
import render_graph_config;
import render_graph_editor_service;
import lua_plan_provider;
import vfx_graph_contracts;  // registerVfxGraphResources（vfx plan 的 buffer 附件注册）
import runtime_config;
import shadow_config;
import vkerror;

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

/** 临时 Lua 档（仓库外；析构删除）。 */
class TempLuaFile {
  public:
	TempLuaFile(std::string_view tag, std::string_view body, std::string_view role)
		: path_(std::filesystem::temp_directory_path()
			/ ("kdx_base_plan_" + std::string{tag} + ".lua")) {
		std::string text;
		if (!role.empty())
			text = "--!role " + std::string{role} + "\n";
		text += std::string{body};
		(void)file_io::writeText(path_, text);
	}
	TempLuaFile(const TempLuaFile&) = delete;
	TempLuaFile& operator=(const TempLuaFile&) = delete;
	~TempLuaFile() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** 临时 plan 根目录（含 base/ 与 stylized/；析构递归删除）。 */
class TempPlanRoot {
  public:
	explicit TempPlanRoot(std::string_view tag)
		: root_(std::filesystem::temp_directory_path()
			/ ("kdx_base_plan_root_" + std::string{tag})) {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
		std::filesystem::create_directories(root_, ec);
	}
	TempPlanRoot(const TempPlanRoot&) = delete;
	TempPlanRoot& operator=(const TempPlanRoot&) = delete;
	~TempPlanRoot() {
		std::error_code ec;
		std::filesystem::remove_all(root_, ec);
	}
	/** 写一份脚本（相对 root；role 可为空 = 不写角色头）。 */
	void write(std::string_view rel, std::string_view body, std::string_view role) {
		const std::filesystem::path path = root_ / std::filesystem::path{rel};
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		std::string text;
		if (!role.empty())
			text = "--!role " + std::string{role} + "\n";
		text += std::string{body};
		REQUIRE_MESSAGE(file_io::writeText(path, text), "写临时 plan 失败: " << path.string());
	}
	std::string root() const { return root_.string(); }

  private:
	std::filesystem::path root_;
};

/** 逐字段比较两张图（含 pass/附件/边上的 clear.*；摘要不含 clear，不能只比 hash）。 */
void checkSameGraphFields(const RgGraphDesc& a, const RgGraphDesc& b) {
	REQUIRE_MESSAGE(a.attachments.size() == b.attachments.size(), "attachments size");
	for (size_t i = 0; i < a.attachments.size(); ++i)
		visitAttachmentFields(a.attachments[i], b.attachments[i],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "attachments[" << i << "]." << field);
			});
	REQUIRE_MESSAGE(a.passes.size() == b.passes.size(), "passes size");
	for (size_t i = 0; i < a.passes.size(); ++i) {
		visitPassFields(a.passes[i], b.passes[i],
			[&](std::string_view field, const auto& x, const auto& y) {
				CHECK_MESSAGE(x == y, "passes[" << i << "]." << field);
			});
		REQUIRE_MESSAGE(a.passes[i].outputs.size() == b.passes[i].outputs.size(),
			"passes[" << i << "] outputs size");
		for (size_t j = 0; j < a.passes[i].outputs.size(); ++j)
			visitPassAttachmentFields(a.passes[i].outputs[j], b.passes[i].outputs[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "passes[" << i << "].outputs[" << j << "]." << field);
				});
		REQUIRE_MESSAGE(a.passes[i].inputs.size() == b.passes[i].inputs.size(),
			"passes[" << i << "] inputs size");
		for (size_t j = 0; j < a.passes[i].inputs.size(); ++j)
			visitPassAttachmentFields(a.passes[i].inputs[j], b.passes[i].inputs[j],
				[&](std::string_view field, const auto& x, const auto& y) {
					CHECK_MESSAGE(x == y, "passes[" << i << "].inputs[" << j << "]." << field);
				});
	}
}

/** 去掉脚本首行 `--!role ...`（写临时档时由 write() 重新加角色头）。 */
std::string stripRoleHeader(std::string_view text) {
	const size_t nl = text.find('\n');
	if (nl == std::string_view::npos)
		return std::string{};
	return std::string{text.substr(nl + 1)};
}

/** 最小 stylized 图（简单前向链，能编译）。 */
constexpr std::string_view kMinimalPlanBody = R"lua(
local function plan()
    local g = graph_new()
    local a = g:new_attachment("swapchain", rg.kind.swapchain)
    g:append(a)
    local d = g:new_attachment(rg.name.depth, rg.kind.depth)
    g:append(d)
    local r = g:new_attachment("scene_rt", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
    g:append(r)
    local scene = g:new_pass("scene", rg.pass.drawMesh)
    scene:state(rg.state.opaque):draw_source(rg.draw.opaque)
    scene:output("scene_rt", rg.usage.colorWrite, rg.load.clear, rg.store.store)
    scene:output(rg.name.depth, rg.usage.depthWrite, rg.load.clear, rg.store.store)
    g:append_pass(scene)
    local present = g:new_pass("present", rg.pass.drawLight)
    present:state(rg.state.tonemap)
    present:output("swapchain", rg.usage.colorWrite, rg.load.clear, rg.store.store)
    present:input("scene_rt", rg.usage.sampleRead)
    g:append_pass(present)
end
return { plan = plan }
)lua";

RgGraphAssemblyContext makeContext(std::shared_ptr<const RgBasePlanProvider> baseProvider,
	std::shared_ptr<const RgPlanProvider> featureProvider = {},
	const RuntimeConfig& runtime = baseRuntime()) {
	return RgGraphAssemblyContext{.basePlanProvider = std::move(baseProvider),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = runtime, .shadow = ShadowConfig{}, .diagnosticsPicking = false,
		.planProvider = std::move(featureProvider)};
}

/** 提交一条 edit 并 drain/poll。 */
RgEditResult runEdit(RgGraphEditorService& service, RgGraphEdit edit, RgEditMode mode) {
	const auto ticket = service.submit(std::move(edit), mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

/** 提交整份状态并 drain/poll。 */
RgEditResult runState(RgGraphEditorService& service, RgGraphState desired, RgEditMode mode,
	std::vector<RgResolutionOverride> overrides = {}) {
	const auto ticket = service.submitState(std::move(desired), std::move(overrides), mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

RgGraphEdit featureEdit(std::string_view feature, bool enabled) {
	return RgGraphEdit{.kind = RgGraphEditKind::setFeatureEnabled,
		.feature = std::string{feature}, .enabled = enabled};
}

void setFeatureState(RgGraphState& state, std::string_view id, bool enabled) {
	for (auto& feature : state.orthogonal)
		if (feature.id == id) {
			feature.enabled = enabled;
			return;
		}
	state.orthogonal.push_back(RgFeatureState{.id = std::string{id}, .enabled = enabled});
}

bool hasPassName(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.passes,
		[&](const RgPassDesc& pass) { return pass.name == name; });
}

bool hasAttachmentName(const RgGraphDesc& desc, std::string_view name) {
	return std::ranges::any_of(desc.attachments,
		[&](const RgAttachmentDesc& att) { return att.name == name; });
}

bool containsName(const std::vector<std::string>& names, std::string_view name) {
	return std::ranges::any_of(names, [&](const std::string& s) { return s == name; });
}

/** commit sink 记录调用次数与最后一份请求。 */
struct SinkSpy {
	int calls = 0;
	std::optional<RgGraphCommitRequest> last;
	RgRefusal verdict{};
	RgGraphCommitSink fn() {
		return [this](RgGraphCommitRequest&& req) {
			++calls;
			last.emplace(std::move(req));
			return verdict;
		};
	}
};

RgNodeParamSink noopParamSink() {
	return [](std::span<const RgNodeParamAssignment>) {};
}

/** 装载生产 water/vfx plan 的 feature provider。 */
std::shared_ptr<LuaPlanProvider> loadProductionFeatureProvider() {
	auto provider = std::make_shared<LuaPlanProvider>();
	std::string error;
	REQUIRE_MESSAGE(provider->load("water", luaPlanScriptPath("water_plan.lua"), error), error);
	REQUIRE_MESSAGE(provider->load("vfx", luaPlanScriptPath("vfx_plan.lua"), error), error);
	return provider;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// ① 显式选路（render_graph_config）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("P1 render_graph_config：显式 preset / stylized 选路解析；空表/缺文件/旧数据表/非法键拒") {
	{
		TempLuaFile cfg("preset", "return { preset = \"builtin_deferred\" }\n", "config engine");
		const auto selected = loadRenderGraphConfig(cfg.pathStr());
		REQUIRE_MESSAGE(selected.has_value(), selected.error().describe());
		CHECK_FALSE(selected->stylized);
		CHECK(selected->name == "builtin_deferred");
		CHECK(selected->key() == "builtin_deferred");
	}
	{
		TempLuaFile cfg("stylized", "return { graph = \"stylized/fancy_1\" }\n", "config engine");
		const auto selected = loadRenderGraphConfig(cfg.pathStr());
		REQUIRE_MESSAGE(selected.has_value(), selected.error().describe());
		CHECK(selected->stylized);
		CHECK(selected->name == "fancy_1");
		CHECK(selected->key() == "stylized/fancy_1");
	}
	{
		// 出厂 configs/render_graph.lua 走显式 preset。
		const auto selected = loadRenderGraphConfig(KDX_TEST_CONFIG_DIR "/render_graph.lua");
		REQUIRE_MESSAGE(selected.has_value(), selected.error().describe());
		CHECK(selected->key() == "builtin_deferred");
	}
	{  // 空表不再回落内建图
		TempLuaFile cfg("empty", "return {}\n", "config engine");
		const auto selected = loadRenderGraphConfig(cfg.pathStr());
		REQUIRE_FALSE(selected.has_value());
		CHECK(selected.error().code == ErrorCode::ConfigLoadFailed);
		CHECK(selected.error().message.find("空表") != std::string::npos);
		CHECK(selected.error().message.find("Lua plan") != std::string::npos);
	}
	{  // 缺文件不再回落内建图
		TempLuaFile missing("missing_marker", "", "config engine");
		const std::string path = missing.pathStr();
		std::error_code ec;
		std::filesystem::remove(path, ec);
		const auto selected = loadRenderGraphConfig(path);
		REQUIRE_FALSE(selected.has_value());
		CHECK(selected.error().message.find("文件不存在") != std::string::npos);
		CHECK(selected.error().message.find("preset") != std::string::npos);
	}
	{  // 旧 attachments/passes 数据表形态 → 明确拒绝并点名改用 Lua plan
		TempLuaFile cfg("legacy", "return { attachments = {}, passes = {} }\n", "config engine");
		const auto selected = loadRenderGraphConfig(cfg.pathStr());
		REQUIRE_FALSE(selected.has_value());
		CHECK(selected.error().message.find("attachments") != std::string::npos);
		CHECK(selected.error().message.find("Lua plan") != std::string::npos);
	}
	{  // variant 键已删除
		TempLuaFile cfg("variant", "return { variant = \"forward\" }\n", "config engine");
		const auto selected = loadRenderGraphConfig(cfg.pathStr());
		REQUIRE_FALSE(selected.has_value());
		CHECK(selected.error().message.find("variant") != std::string::npos);
	}
	{  // 未知根键 / 两个键同现 / 非法名字
		TempLuaFile unknown("unknown_key", "return { presett = \"x\" }\n", "config engine");
		const auto a = loadRenderGraphConfig(unknown.pathStr());
		REQUIRE_FALSE(a.has_value());
		CHECK(a.error().message.find("presett") != std::string::npos);
		TempLuaFile both("both_keys",
			"return { preset = \"builtin_deferred\", graph = \"stylized/x\" }\n", "config engine");
		const auto b = loadRenderGraphConfig(both.pathStr());
		REQUIRE_FALSE(b.has_value());
		CHECK(b.error().message.find("preset") != std::string::npos);
		CHECK(b.error().message.find("graph") != std::string::npos);
		TempLuaFile badPreset("bad_preset", "return { preset = \"../evil\" }\n", "config engine");
		const auto c = loadRenderGraphConfig(badPreset.pathStr());
		REQUIRE_FALSE(c.has_value());
		CHECK(c.error().message.find("../evil") != std::string::npos);
		TempLuaFile badGraph("bad_graph", "return { graph = \"base/x\" }\n", "config engine");
		const auto d = loadRenderGraphConfig(badGraph.pathStr());
		REQUIRE_FALSE(d.has_value());
		CHECK(d.error().message.find("stylized/") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// ②/③ base plan 求值与失败面
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("P1 base plan：builtin_deferred.lua 经 evaluateBasePlanGraph 与 C++ oracle 逐字段等价") {
	auto provider = std::make_shared<LuaBasePlanProvider>();
	const auto actual = evaluateBasePlanGraph(provider.get(), "builtin_deferred", false);
	REQUIRE_MESSAGE(actual.has_value(), actual.error().message);
	RgGraphDesc oracle = deferredRenderGraphDesc();
	buildShadowBasePasses(oracle, kShadowMapSize);
	checkSameGraphFields(*actual, oracle);
	CHECK(rgActiveGraphHash(*actual) == rgActiveGraphHash(oracle));
	CHECK(rgAttachmentTableHash(*actual) == rgAttachmentTableHash(oracle));
	MESSAGE("base plan A/B: activeGraphHash lua=" << rgActiveGraphHash(*actual)
		<< " oracle=" << rgActiveGraphHash(oracle)
		<< " / attachmentTableHash lua=" << rgAttachmentTableHash(*actual)
		<< " oracle=" << rgAttachmentTableHash(oracle));
	// 明确点出 clear 值（摘要不含 clear；漏清黑是静默视觉回归）。
	const auto gb = std::ranges::find_if(actual->passes,
		[](const RgPassDesc& p) { return p.name == "geometry"; });
	REQUIRE(gb != actual->passes.end());
	const auto gbOut = std::ranges::find_if(gb->outputs,
		[](const RgPassAttachment& o) { return o.attachment == "gbuffer_albedo"; });
	REQUIRE(gbOut != gb->outputs.end());
	CHECK(gbOut->clear.color == (std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}));
	const auto compiled = compileRenderGraph(*actual);
	const std::string compileError = compiled ? std::string{} : compiled.error().message;
	CHECK_MESSAGE(compiled.has_value(), compileError);

	// 每次求值都重新跑 plan（无缓存求值结果）：重复求值同输入同图；改 backprop 不影响
	// 不分支的 base 脚本但仍走求值通路（base plan 输入透传）。
	const auto again = evaluateBasePlanGraph(provider.get(), "builtin_deferred", true);
	REQUIRE_MESSAGE(again.has_value(), again.error().message);
	CHECK(rgActiveGraphHash(*again) == rgActiveGraphHash(*actual));
	CHECK(rgAttachmentTableHash(*again) == rgAttachmentTableHash(*actual));
}

TEST_CASE("P1 base plan：缺档 / 错角色 / 非法选路 = 结构化拒绝（不回落 C++ 基图）") {
	{
		TempPlanRoot root("empty_root");
		LuaBasePlanProvider provider(root.root());
		const auto result = evaluateBasePlanGraph(&provider, "builtin_deferred", false);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().refused());
		CHECK(result.error().feature == "base_plan");
		CHECK(result.error().message.find("builtin_deferred") != std::string::npos);
		CHECK(result.error().message.find("base/builtin_deferred.lua") != std::string::npos);
	}
	{
		TempPlanRoot root("wrong_role_root");
		root.write("base/builtin_deferred.lua", "local function plan() end\nreturn { plan = plan }\n",
			"plan render");
		LuaBasePlanProvider provider(root.root());
		const auto result = evaluateBasePlanGraph(&provider, "builtin_deferred", false);
		REQUIRE_FALSE(result.has_value());
		CHECK(result.error().feature == "base_plan");
		CHECK(result.error().message.find("plan base") != std::string::npos);
		CHECK(result.error().message.find("plan render") != std::string::npos);
	}
	{
		auto provider = std::make_shared<LuaBasePlanProvider>();
		for (const char* bad : {"", "bad/name", "../evil", "stylized/", "stylized/a/b"}) {
			const auto result = evaluateBasePlanGraph(provider.get(), bad, false);
			REQUIRE_FALSE(result.has_value());
			CHECK(result.error().code == RgRefusalCode::invalidEdit);
			CHECK(result.error().feature == "base_plan");
		}
	}
	{  // plan stylized 正例：路径解析到 stylized/<name>.lua 且角色匹配；错角色仍拒
		TempPlanRoot root("stylized_root");
		root.write("stylized/fancy.lua", kMinimalPlanBody, "plan stylized");
		LuaBasePlanProvider provider(root.root());
		const auto result = evaluateBasePlanGraph(&provider, "stylized/fancy", false);
		REQUIRE_MESSAGE(result.has_value(), result.error().message);
		CHECK(hasPassName(*result, "scene"));
		CHECK(hasPassName(*result, "present"));
		const auto compiled = compileRenderGraph(*result);
		const std::string compileError = compiled ? std::string{} : compiled.error().message;
		CHECK_MESSAGE(compiled.has_value(), compileError);

		root.write("stylized/wrong.lua", kMinimalPlanBody, "plan base");
		const auto wrong = evaluateBasePlanGraph(&provider, "stylized/wrong", false);
		REQUIRE_FALSE(wrong.has_value());
		CHECK(wrong.error().message.find("plan stylized") != std::string::npos);
		CHECK(wrong.error().message.find("plan base") != std::string::npos);
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// ④ 运行期特效语义组合 / 重编译 / 选路切换
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("P1 runtime recompile：特效开关/组合/次序经 trial/commit 重新求值且可关回基线") {
	registerVfxGraphResources();
	auto featureProvider = loadProductionFeatureProvider();
	RuntimeConfig runtime = baseRuntime();
	runtime.water.enabled = false;
	runtime.vfx.enabled = false;
	RgGraphAssemblyContext context =
		makeContext(std::make_shared<LuaBasePlanProvider>(), featureProvider, runtime);
	RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
	SinkSpy spy;
	RgGraphEditorService service(context, state, {}, spy.fn(), noopParamSink());
	const RgGraphSnapshot baseline = service.state().snapshot;
	const size_t baselinePasses = baseline.passCount;
	const size_t baselineAttachments = baseline.attachmentCount;

	// trial 开 water：图变化可见但 committed 零改动。
	const auto trial = runEdit(service, featureEdit("water", true), RgEditMode::trial);
	CHECK(trial.applied);
	CHECK(trial.executable);
	CHECK_FALSE(trial.committed);
	CHECK_FALSE(trial.refusal.refused());
	CHECK(containsName(trial.diff.appearedPasses, "water"));
	CHECK(containsName(trial.diff.appearedPasses, "water_commit"));
	CHECK(containsName(trial.diff.appearedAttachments, "water_out"));
	CHECK(containsName(trial.diff.appearedAttachments, "water_hist"));
	CHECK(spy.calls == 0);
	CHECK(service.state().snapshot.stateHash == baseline.stateHash);
	CHECK(service.state().snapshot.passCount == baselinePasses);
	CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);

	// commit 开 water：sink 收到新图，committed 推进；图里有 water/water_commit。
	const auto on = runEdit(service, featureEdit("water", true), RgEditMode::commit);
	CHECK(on.applied);
	CHECK(on.executable);
	CHECK(on.committed);
	CHECK(spy.calls == 1);
	REQUIRE(spy.last.has_value());
	CHECK(hasPassName(spy.last->desc, "water"));
	CHECK(hasPassName(spy.last->desc, "water_commit"));
	CHECK(service.state().snapshot.activeGraphHash != baseline.activeGraphHash);
	CHECK(service.state().snapshot.passCount == baselinePasses + 2);
	CHECK(service.state().snapshot.attachmentCount == baselineAttachments + 2);

	// commit 关回基线：A→B→A 逐 hash 回到 baseline。
	const auto off = runEdit(service, featureEdit("water", false), RgEditMode::commit);
	CHECK(off.applied);
	CHECK(off.executable);
	CHECK(off.committed);
	REQUIRE(spy.last.has_value());
	CHECK_FALSE(hasPassName(spy.last->desc, "water"));
	CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);
	CHECK(service.state().snapshot.attachmentTableHash == baseline.attachmentTableHash);
	CHECK(service.state().snapshot.passCount == baselinePasses);
	CHECK(service.state().snapshot.attachmentCount == baselineAttachments);

	// 多特效组合/次序：water + vfx + aa=taa 一起开，图结构包含三者且次序由目录承担；
	// 关回基线后逐 hash 回到 baseline（组合=重排+重编译，不是增量补丁）。
	RgGraphState combo = state;
	setFeatureState(combo, "water", true);
	setFeatureState(combo, "vfx", true);
	for (auto& slot : combo.intent)
		if (slot.slot == "aa")
			slot.choice = "aa";
	const auto comboCommit = runState(service, combo, RgEditMode::commit);
	CHECK(comboCommit.applied);
	CHECK(comboCommit.executable);
	CHECK(comboCommit.committed);
	REQUIRE(spy.last.has_value());
	const RgGraphDesc comboDesc = spy.last->desc;
	CHECK(hasPassName(comboDesc, "taa"));
	CHECK(hasPassName(comboDesc, "vfx_copy"));
	CHECK(hasPassName(comboDesc, "vfx_sim"));
	CHECK(hasPassName(comboDesc, "vfx_draw"));
	CHECK(hasPassName(comboDesc, "water"));
	// 次序：taa 先于 vfx/water；water 与 vfx 都在 tonemap 之前（目录 after/before 排序结果）。
	auto indexOf = [&](std::string_view name) -> size_t {
		for (size_t i = 0; i < comboDesc.passes.size(); ++i)
			if (comboDesc.passes[i].name == name)
				return i;
		return comboDesc.passes.size();
	};
	CHECK(indexOf("taa") < indexOf("vfx_copy"));
	CHECK(indexOf("vfx_copy") < indexOf("tonemap"));
	CHECK(indexOf("water") < indexOf("tonemap"));
	// 同一组合状态重算一次 = 同图（每次 assembleGraph 重新求值、确定性）。
	auto sameContext = context;
	const auto comboAssembled = assembleGraph(sameContext, combo, /*includeMeshletCull=*/true, {});
	REQUIRE_MESSAGE(comboAssembled.has_value(), comboAssembled.error().message);
	CHECK(rgActiveGraphHash(comboAssembled->desc) == rgActiveGraphHash(comboDesc));
	// 组合关回基线。
	const auto back = runState(service, state, RgEditMode::commit);
	CHECK(back.applied);
	CHECK(back.executable);
	CHECK(back.committed);
	CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);
	CHECK(service.state().snapshot.attachmentTableHash == baseline.attachmentTableHash);
}

TEST_CASE("P1 runtime recompile：坏选路/加载失败不回落，保留旧 committed 图与状态") {
	auto featureProvider = loadProductionFeatureProvider();
	RuntimeConfig runtime = baseRuntime();
	RgGraphAssemblyContext context =
		makeContext(std::make_shared<LuaBasePlanProvider>(), featureProvider, runtime);
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
	SinkSpy spy;
	RgGraphEditorService service(context, state, {}, spy.fn(), noopParamSink());
	const RgGraphSnapshot baseline = service.state().snapshot;
	const RgGraphState baselineState = service.state().state;

	for (const char* badPreset : {"missing_base_preset", "stylized/missing_name"}) {
		RgGraphState desired = state;
		desired.preset = badPreset;
		const auto r = runState(service, desired, RgEditMode::commit);
		CHECK(r.applied);
		CHECK_FALSE(r.executable);
		CHECK_FALSE(r.committed);
		CHECK(spy.calls == 0);
		CHECK(r.refusal.refused());
		CHECK(r.refusal.feature == "base_plan");
		CHECK(r.refusal.message.find(badPreset) != std::string::npos);
		CHECK(service.state().snapshot.stateHash == baseline.stateHash);
		CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);
		CHECK(service.state().snapshot.attachmentTableHash == baseline.attachmentTableHash);
		CHECK(service.state().snapshot.passCount == baseline.passCount);
		CHECK(service.state().snapshot.attachmentCount == baseline.attachmentCount);
		CHECK(service.state().snapshot.revision == baseline.revision);
		CHECK(service.state().state == baselineState);
	}
}

TEST_CASE("P1 runtime recompile：preset 选路切换重新求值（stylized 达成 + 切回基线）") {
	TempPlanRoot root("switch_root");
	// base 脚本 = 真实生产 builtin_deferred.lua 拷贝；stylized = 同拓扑 + 一枚额外 reserved
	// 附件（保证所有默认生效特性仍可落图，同时图与 base 不同、可观测选路切换）。
	const auto baseText = file_io::readText(luaPlanScriptPath("base/builtin_deferred.lua"));
	REQUIRE_MESSAGE(baseText.has_value(), "读不到生产 base plan");
	const std::string baseBody = stripRoleHeader(*baseText);
	const std::string marker = "return { plan = plan }";
	const std::string extra =
		"    local extra = g:new_attachment(\"stylized_extra\", rg.kind.offscreen):image_format("
		"rg.image_format.rgba16_sfloat)\n"
		"    extra:reserved(true)\n"
		"    g:append(extra)\n";
	// 插入点在 plan() 函数体内（`end` 之前），保证 extra 附录进本次 plan 的 op 队列。
	const std::string fnEnd = "end\n\n" + std::string{marker};
	const size_t fnEndAt = baseBody.rfind(fnEnd);
	REQUIRE(fnEndAt != std::string::npos);
	const std::string stylizedBody
		= baseBody.substr(0, fnEndAt) + extra + baseBody.substr(fnEndAt);
	root.write("base/builtin_deferred.lua", baseBody, "plan base");
	root.write("stylized/alt.lua", stylizedBody, "plan stylized");
	auto baseProvider = std::make_shared<LuaBasePlanProvider>(root.root());
	RuntimeConfig runtime = baseRuntime();
	RgGraphAssemblyContext context = makeContext(baseProvider, {}, runtime);
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
	SinkSpy spy;
	RgGraphEditorService service(context, state, {}, spy.fn(), noopParamSink());
	const RgGraphSnapshot baseline = service.state().snapshot;

	// 切到 stylized/alt：base plan 重新求值得到不同的图（多一枚 stylized_extra 附件）。
	RgGraphState stylized = state;
	stylized.preset = "stylized/alt";
	const auto toStylized = runState(service, stylized, RgEditMode::commit);
	CHECK(toStylized.applied);
	CHECK(toStylized.executable);
	CHECK(toStylized.committed);
	REQUIRE(spy.last.has_value());
	CHECK(hasAttachmentName(spy.last->desc, "stylized_extra"));
	CHECK(hasPassName(spy.last->desc, "light"));
	CHECK(service.state().snapshot.attachmentTableHash != baseline.attachmentTableHash);
	CHECK(service.state().snapshot.attachmentCount == baseline.attachmentCount + 1);
	CHECK(service.state().state.preset == "stylized/alt");

	// 切回 builtin_deferred：重新求值回到基线图。
	const auto back = runState(service, state, RgEditMode::commit);
	CHECK(back.applied);
	CHECK(back.executable);
	CHECK(back.committed);
	REQUIRE(spy.last.has_value());
	CHECK_FALSE(hasAttachmentName(spy.last->desc, "stylized_extra"));
	CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);
	CHECK(service.state().snapshot.attachmentTableHash == baseline.attachmentTableHash);
	CHECK(service.state().snapshot.attachmentCount == baseline.attachmentCount);
	CHECK(service.state().state.preset == "builtin_deferred");
}

// ═══════════════════════════════════════════════════════════════════════════
// ⑤ backprop 单开关
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("P1 backprop：builtinIntent 从 trainingActive 唯一种入，canonical hash 纳入") {
	const RuntimeConfig runtime = baseRuntime();
	const ShadowConfig shadow;
	const RgGraphState infer = builtinIntent(runtime, shadow, false);
	const RgGraphState train
		= builtinIntent(runtime, shadow, false, false, false, /*trainingActive=*/true);
	CHECK_FALSE(infer.backprop);
	CHECK(train.backprop);
	CHECK(infer.preset == "builtin_deferred");
	CHECK(train.preset == "builtin_deferred");

	// 同意图/同报告下只翻 backprop → canonical state hash 必须变。
	const auto catalog = builtinFeatureCatalog();
	const auto capability = allCapabilities();
	RgGraphState flipped = infer;
	flipped.backprop = true;
	const auto report = resolve(infer, catalog, capability);
	const std::string baseHash = rgStateHash(infer, capability, report);
	const std::string flippedHash = rgStateHash(flipped, capability, report);
	CHECK(baseHash != flippedHash);
}

TEST_CASE("P1 backprop：base plan / feature plan 的 RgPlanInput::backprop 接线") {
	{  // base plan 输入透传 g:backprop()
		TempPlanRoot root("bp_root");
		root.write("base/bp.lua", R"lua(
local function plan()
    local g = graph_new()
    if g:backprop() then
        local a = g:new_attachment("bp_out", rg.kind.offscreen):image_format(rg.image_format.rgba16_sfloat)
        g:append(a)
    end
end
return { plan = plan }
)lua", "plan base");
		LuaBasePlanProvider provider(root.root());
		const auto off = evaluateBasePlanGraph(&provider, "bp", false);
		REQUIRE_MESSAGE(off.has_value(), off.error().message);
		CHECK_FALSE(hasAttachmentName(*off, "bp_out"));
		const auto on = evaluateBasePlanGraph(&provider, "bp", true);
		REQUIRE_MESSAGE(on.has_value(), on.error().message);
		CHECK(hasAttachmentName(*on, "bp_out"));
	}
	{  // feature plan 输入透传 RgPlanInput::backprop（compileFeatures 注入）
		class BackpropProbeProvider final : public RgPlanProvider {
		  public:
			RgFeaturePlanFn resolve(std::string_view featureId) const override {
				if (featureId != "water")
					return {};
				return [](const RgGraphDesc& desc, const RgPlanInput& input) {
					RgFeaturePlan plan;
					if (!input.backprop)
						return plan;
					const bool exists = std::ranges::any_of(desc.attachments,
						[](const RgAttachmentDesc& a) { return a.name == "water_out"; });
					if (!exists)
						plan.ops.push_back(RgEditOp{.kind = RgEditOpKind::appendAttachment,
							.attachment = RgAttachmentDesc{.name = "water_out",
								.kind = RgAttachmentKind::offscreen, .format = "rgba16_sfloat"}});
					return plan;
				};
			}
		};
		BackpropProbeProvider provider;
		const auto catalog = builtinFeatureCatalog();
		const auto capability = allCapabilities();
		RuntimeConfig runtime = baseRuntime();
		runtime.water.enabled = true;
		RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
		state.backprop = false;
		RgGraphDesc base = deferredRenderGraphDesc();
		buildShadowBasePasses(base, kShadowMapSize);
		const auto inferResult = compileFeatures(base, catalog, state, capability, {}, {}, &provider);
		REQUIRE_FALSE(inferResult.refusal.refused());
		CHECK_FALSE(hasAttachmentName(inferResult.desc, "water_out"));
		state.backprop = true;
		const auto trainResult = compileFeatures(base, catalog, state, capability, {}, {}, &provider);
		REQUIRE_FALSE(trainResult.refusal.refused());
		CHECK(hasAttachmentName(trainResult.desc, "water_out"));
	}
}

TEST_CASE("P1 backprop：默认推断图零训练节点/附件") {
	RuntimeConfig runtime = baseRuntime();
	const RgGraphAssemblyContext context =
		makeContext(std::make_shared<LuaBasePlanProvider>(), {}, runtime);
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
	CHECK_FALSE(state.backprop);
	const auto assembled = assembleGraph(context, state, /*includeMeshletCull=*/false, {});
	REQUIRE_MESSAGE(assembled.has_value(), assembled.error().message);
	CHECK_FALSE(containsName(assembled->applied, "upscale.train"));
	for (const auto& pass : assembled->desc.passes)
		CHECK(pass.name.rfind("training_", 0) != 0);
	for (const auto& att : assembled->desc.attachments)
		CHECK(att.name.rfind("training_", 0) != 0);
}

TEST_CASE("P1 backprop：运行期切换被 notRuntimeEditable 结构化拒绝（保留旧 committed 图）") {
	RuntimeConfig runtime = baseRuntime();
	RgGraphAssemblyContext context =
		makeContext(std::make_shared<LuaBasePlanProvider>(), {}, runtime);
	const RgGraphState state = builtinIntent(runtime, ShadowConfig{}, false);
	SinkSpy spy;
	RgGraphEditorService service(context, state, {}, spy.fn(), noopParamSink());
	const RgGraphSnapshot baseline = service.state().snapshot;
	RgGraphState desired = state;
	desired.backprop = true;
	const auto r = runState(service, desired, RgEditMode::commit);
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(spy.calls == 0);
	CHECK(r.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(r.refusal.anchor == "backprop");
	CHECK(r.refusal.message.find("trainingActive") != std::string::npos);
	CHECK(service.state().snapshot.stateHash == baseline.stateHash);
	CHECK(service.state().snapshot.activeGraphHash == baseline.activeGraphHash);
	CHECK(service.state().snapshot.revision == baseline.revision);
	CHECK_FALSE(service.state().state.backprop);
}

}  // namespace Knodax
