module;
/**
 * test_render_graph_params —— S5 最后一刀：参数面（service 侧，纯 CPU、fake sink）
 *
 * 失效形态：三分类提交写错（hot-only 走写者 / 图提交漏镜像 / 无操作推进版本）、效果门漏判、
 * 实现门漏判、节点新激活时旧参数没同步。与 test_render_graph_commit 的缝 = 那边测「图换没换」，
 * 这边测「hot 镜像写没写、什么该拒」；两边都用 fake sink，互不依赖。
 */
#include <doctest/doctest.h>
export module test_render_graph_params;

import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_editor_service;
import runtime_config;
import shadow_config;
import scene_context;       // SceneEnv（镜像夹具）
import scene_param_mirror;  // applyHotParam（把 assignment 真正落到镜像字段）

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

RgGraphAssemblyContext makeContext(RgFeatureCatalog catalog = builtinFeatureCatalog()) {
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = std::move(catalog), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = ShadowConfig{}, .diagnosticsPicking = false};
}

RgGraphState builtinState() {
	return builtinIntent(baseRuntime(), ShadowConfig{}, false);
}

/** 提交写者 spy：只记次数与拒绝裁断。 */
struct CommitSpy {
	int calls = 0;
	RgRefusal verdict{};

	RgGraphCommitSink fn() {
		return [this](RgGraphCommitRequest&&) {
			++calls;
			return verdict;
		};
	}
};

/** hot 镜像 spy：记每次全量 assignment（含节点名与值）。 */
struct ParamSpy {
	int calls = 0;
	std::vector<std::vector<RgNodeParamAssignment>> batches;

	RgNodeParamSink fn() {
		return [this](std::span<const RgNodeParamAssignment> assignments) {
			++calls;
			batches.emplace_back(assignments.begin(), assignments.end());
		};
	}

	const RgParamValue* find(std::string_view node, std::string_view param) const {
		for (const auto& batch : batches)
			for (const auto& item : batch)
				if (item.node == node && item.value.name == param)
					return &item.value;
		return nullptr;
	}
};

/** 把 service 的 assignment 真的写进 SceneEnv/SsrTuning/WaterTuning 的 spy（验画面用的活值）。 */
struct MirrorSpy {
	SceneEnv env;
	SsrTuning tuning;
	WaterTuning water;
	int calls = 0;
	std::vector<RgNodeParamAssignment> last;

	RgNodeParamSink fn() {
		return [this](std::span<const RgNodeParamAssignment> assignments) {
			++calls;
			last.assign(assignments.begin(), assignments.end());
			for (const auto& item : assignments)
				applyHotParam(item.node, item.value, env, tuning, water);
		};
	}
};

const RgParamValue* stateParam(const RgGraphState& state, std::string_view slot,
	std::string_view param) {
	auto findIn = [&](const auto& entries, auto slotOf) -> const RgParamValue* {
		for (const auto& entry : entries)
			if (slotOf(entry) == slot)
				for (const auto& p : entry.params)
					if (p.name == param)
						return &p;
		return nullptr;
	};
	if (const auto* p = findIn(state.intent,
			[](const RgIntentSlotState& s) { return std::string_view{s.slot}; }))
		return p;
	return findIn(state.orthogonal, [](const RgFeatureState& f) { return std::string_view{f.id}; });
}

RgParamValue number(std::string name, double value) {
	return RgParamValue{.name = std::move(name), .number = value};
}

bool sameHashes(const RgGraphSnapshot& a, const RgGraphSnapshot& b) {
	return a.activeGraphHash == b.activeGraphHash
		&& a.attachmentTableHash == b.attachmentTableHash;
}

RgGraphState withChoice(RgGraphState state, std::string_view slot, std::string_view choice) {
	for (auto& entry : state.intent)
		if (entry.slot == slot) {
			entry.choice = std::string{choice};
			break;
		}
	return state;
}

RgEditResult runState(RgGraphEditorService& service, RgGraphState desired, RgEditMode mode) {
	const auto ticket = service.submitState(std::move(desired), {}, mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

RgEditResult runEdit(RgGraphEditorService& service, RgGraphEdit edit, RgEditMode mode) {
	const auto ticket = service.submit(std::move(edit), mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

}  // namespace

TEST_CASE("S5 参数面 1：hot-only commit 只写镜像、revision+1、图摘要不变") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	// 先做一次图提交把 aa 节点激活，之后才可能只有参数变化。
	REQUIRE(runState(service, withChoice(builtinState(), "aa", "aa"), RgEditMode::commit).committed);
	commit.calls = 0;
	param.calls = 0;
	param.batches.clear();
	const auto before = service.state().snapshot;

	auto desired = withChoice(builtinState(), "aa", "aa");
	for (auto& entry : desired.intent)
		if (entry.slot == "aa")
			entry.params.push_back(number("temporal.feedback", 0.02));
	const auto r = runState(service, desired, RgEditMode::commit);

	CHECK(r.applied);
	CHECK(r.executable);
	CHECK(r.committed);
	CHECK_FALSE(r.refusal.refused());
	CHECK(param.calls == 1);       // 只写镜像
	CHECK(commit.calls == 0);      // 不换图
	CHECK(r.snapshot.revision == before.revision + 1);
	CHECK(r.snapshot.stateHash != before.stateHash);
	CHECK(sameHashes(r.snapshot, before));
	const auto* feedback = stateParam(service.state().state, "aa", "temporal.feedback");
	REQUIRE(feedback != nullptr);
	CHECK(feedback->number == doctest::Approx(0.02));
	const auto* mirrored = param.find("aa", "temporal.feedback");
	REQUIRE(mirrored != nullptr);
	CHECK(mirrored->number == doctest::Approx(0.02));
}

TEST_CASE("S5 参数面 2：graph+hot 两 sink 都调；写者拒绝时镜像零调用") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	auto desired = withChoice(builtinState(), "aa", "aa");
	for (auto& entry : desired.intent)
		if (entry.slot == "aa")
			entry.params.push_back(number("temporal.feedback", 0.02));
	const auto before = service.state().snapshot;
	const auto ok = runState(service, desired, RgEditMode::commit);
	CHECK(ok.committed);
	CHECK(commit.calls == 1);
	CHECK(param.calls == 1);
	CHECK_FALSE(sameHashes(ok.snapshot, before));  // 图真的换了

	CommitSpy rejecting;
	ParamSpy noMirror;
	rejecting.verdict = RgRefusal{.code = RgRefusalCode::compileFailed, .feature = "writer",
		.anchor = "commit", .message = "写者拒绝"};
	RgGraphEditorService refused(makeContext(), builtinState(), {}, rejecting.fn(), noMirror.fn());
	const auto refusedBefore = refused.state().snapshot;
	const auto bad = runState(refused, desired, RgEditMode::commit);
	CHECK_FALSE(bad.committed);
	CHECK(rejecting.calls == 1);
	CHECK(noMirror.calls == 0);   // 写者失败 = 镜像也不写
	CHECK(refused.state().snapshot.revision == refusedBefore.revision);
	CHECK(sameHashes(refused.state().snapshot, refusedBefore));
}

TEST_CASE("S5 参数面 3：device / reload 参数变化 → notRuntimeEditable、两 sink 零调用") {
	// device 档目录里当前没有真实参数：在副本目录上合成一条，验的是服务门而不是配置表。
	auto catalog = builtinFeatureCatalog();
	for (auto& schema : catalog.nodeParams)
		if (schema.node == "aa")
			for (auto& p : schema.params)
				if (p.name == "temporal.jitter_scale")
					p.effect = RgParamEffect::device;
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(std::move(catalog)), builtinState(), {},
		commit.fn(), param.fn());
	const auto before = service.state().snapshot;

	const auto device = runEdit(service, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
		.node = "aa", .param = "temporal.jitter_scale",
		.value = number("temporal.jitter_scale", 2.0)}, RgEditMode::commit);
	CHECK_FALSE(device.executable);
	CHECK(device.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(device.refusal.anchor == "temporal.jitter_scale");
	CHECK(device.refusal.message.find("device") != std::string::npos);
	CHECK(commit.calls == 0);
	CHECK(param.calls == 0);
	CHECK(service.state().snapshot.revision == before.revision);

	const auto reload = runEdit(service, RgGraphEdit{.kind = RgGraphEditKind::setNodeParam,
		.node = "shadow.quality", .param = "soft.sun_degrees",
		.value = number("soft.sun_degrees", 2.5)}, RgEditMode::commit);
	CHECK_FALSE(reload.executable);
	CHECK(reload.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(reload.refusal.message.find("reload") != std::string::npos);
	CHECK(commit.calls == 0);
	CHECK(param.calls == 0);
	CHECK(service.state().snapshot.revision == before.revision);
}

TEST_CASE("S5 参数面 4：整份状态原样带 reload 参数放行；改了才拒") {
	auto initial = builtinState();
	for (auto& entry : initial.intent)
		if (entry.slot == "shadow.quality")
			entry.params.push_back(number("soft.sun_degrees", 1.25));
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), initial, {}, commit.fn(), param.fn());

	// 原样带过去 + 改了别的（aa）→ 必须过；否则编辑器整份提交永远失败。
	const auto carried = runState(service, withChoice(initial, "aa", "aa"), RgEditMode::commit);
	CHECK(carried.committed);
	CHECK_FALSE(carried.refusal.refused());
	CHECK(commit.calls == 1);
	CHECK(param.calls == 1);
	const auto revision = service.state().snapshot.revision;

	auto changed = withChoice(initial, "aa", "aa");
	for (auto& entry : changed.intent)
		if (entry.slot == "shadow.quality")
			entry.params[0].number = 2.5;
	const auto rejected = runState(service, changed, RgEditMode::commit);
	CHECK_FALSE(rejected.executable);
	CHECK(rejected.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(rejected.refusal.feature == "shadow.quality");
	CHECK(rejected.refusal.anchor == "soft.sun_degrees");
	CHECK(commit.calls == 1);   // 拒绝不惊动两个 sink
	CHECK(param.calls == 1);
	CHECK(service.state().snapshot.revision == revision);
	CHECK(stateParam(service.state().state, "shadow.quality", "soft.sun_degrees")->number
		== doctest::Approx(1.25));
}

TEST_CASE("S5 参数面 5：新激活不可运行期编辑的实现 → notRuntimeEditable") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	const auto before = service.state().snapshot;

	auto desired = builtinState();
	for (auto& f : desired.orthogonal)
		if (f.id == "meshlet_cull")
			f.enabled = true;
	const auto r = runState(service, desired, RgEditMode::commit);
	CHECK_FALSE(r.executable);
	CHECK(r.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(r.refusal.feature == "meshlet_cull");
	CHECK(r.refusal.anchor == "meshlet_cull");
	CHECK(commit.calls == 0);
	CHECK(param.calls == 0);
	CHECK(service.state().snapshot.revision == before.revision);

	// 同门覆盖 runtimeEditable=false 的另一种来源（switchCost 仍是 graph）。
	auto tlas = builtinState();
	for (auto& slot : tlas.intent)
		if (slot.slot == "gi")
			slot.choice = "realtime";  // rtgi.dynamic_tlas 的前置
	for (auto& f : tlas.orthogonal)
		if (f.id == "rtgi.dynamic_tlas")
			f.enabled = true;
	const auto r2 = runState(service, tlas, RgEditMode::commit);
	CHECK(r2.refusal.code == RgRefusalCode::notRuntimeEditable);
	CHECK(r2.refusal.anchor == "rtgi.dynamic_tlas");
}

TEST_CASE("S5 参数面 6：trial 带 hot 参数 → 两 sink 零调用、executable、committed 不变") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	const auto before = service.state().snapshot;
	auto desired = withChoice(builtinState(), "aa", "aa");
	for (auto& entry : desired.intent)
		if (entry.slot == "aa")
			entry.params.push_back(number("temporal.feedback", 0.02));
	const auto r = runState(service, desired, RgEditMode::trial);
	CHECK(r.applied);
	CHECK(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(commit.calls == 0);
	CHECK(param.calls == 0);
	CHECK(service.state().snapshot.revision == before.revision);
	CHECK(sameHashes(service.state().snapshot, before));
}

TEST_CASE("S5 参数面 7：无变化提交 → 两 sink 零调用、revision 不增") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	const auto before = service.state().snapshot;
	const auto r = runState(service, builtinState(), RgEditMode::commit);
	CHECK(r.committed);
	CHECK(commit.calls == 0);
	CHECK(param.calls == 0);
	CHECK(service.state().snapshot.revision == before.revision);
}

TEST_CASE("S5 参数面 8：节点新激活时旧 hot 参数也进镜像") {
	CommitSpy commit;
	ParamSpy param;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), param.fn());
	// 基线 aa=off：aa 节点没有 pass，temporal.* 不在镜像里。
	const auto off = runState(service, builtinState(), RgEditMode::commit);
	CHECK(off.committed);
	CHECK(param.calls == 0);  // 无操作：连空镜像都不写
	// aa=on：feedback 没在状态里写过（走 schema 默认），仍必须出现在 assignment 里。
	auto desired = withChoice(builtinState(), "aa", "aa");
	for (auto& entry : desired.intent)
		if (entry.slot == "aa")
			entry.params.push_back(number("temporal.feedback", 0.05));  // 旧参数在 aa 关着时就写进 state
	const auto on = runState(service, desired, RgEditMode::commit);
	CHECK(on.committed);
	CHECK(param.calls == 1);
	CHECK(param.find("aa", "temporal.feedback") != nullptr);
	CHECK(param.find("aa", "temporal.jitter_scale") == nullptr);  // state 稀疏：没写就不补默认
	CHECK(param.find("ao", "strength") == nullptr);
}

TEST_CASE("S5 参数面 9：稀疏 state 不覆盖非默认镜像；显式写才更新") {
	MirrorSpy mirror;
	mirror.env.aoStrength = 0.5f;  // 启动配置的非默认镜像（di_point 式）
	CommitSpy commit;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), mirror.fn());

	// 1. state 没有 ao.strength：无关图编辑不许把 0.5 改回 schema 默认 0.0。
	const auto graphEdit = runState(service, withChoice(builtinState(), "aa", "aa"),
		RgEditMode::commit);
	CHECK(graphEdit.committed);
	CHECK(mirror.last.empty());
	CHECK(mirror.env.aoStrength == doctest::Approx(0.5f));

	// 2. 同一服务整份状态显式写 ao.strength=0.37 → assignment 有它，镜像跟着变。
	auto desired = withChoice(builtinState(), "aa", "aa");
	for (auto& entry : desired.intent)
		if (entry.slot == "ao")
			entry.params.push_back(number("strength", 0.37));
	const auto hotEdit = runState(service, desired, RgEditMode::commit);
	CHECK(hotEdit.committed);
	REQUIRE(mirror.last.size() == 1);
	CHECK(mirror.last[0].node == "ao");
	CHECK(mirror.last[0].value.name == "strength");
	CHECK(mirror.env.aoStrength == doctest::Approx(0.37f));
}

TEST_CASE("S5 参数面 10：节点新激活但 state 无显式 hot 参数 → 镜像保持启动值") {
	MirrorSpy mirror;
	mirror.env.aoStrength = 0.5f;
	CommitSpy commit;
	RgGraphEditorService service(makeContext(), builtinState(), {}, commit.fn(), mirror.fn());

	const auto activated = runState(service, withChoice(builtinState(), "aa", "aa"),
		RgEditMode::commit);
	CHECK(activated.committed);  // aa 节点从关到开，但 state 没有 temporal.* / ao.strength
	CHECK(mirror.last.empty());
	CHECK(mirror.env.aoStrength == doctest::Approx(0.5f));

	// 再提交一份别的图编辑，启动值仍然不被覆盖。
	const auto next = runState(service, withChoice(withChoice(builtinState(), "aa", "aa"),
		"shadow.quality", "soft"), RgEditMode::commit);
	CHECK(next.committed);
	CHECK(mirror.last.empty());
	CHECK(mirror.env.aoStrength == doctest::Approx(0.5f));
}

}  // namespace Knodax
