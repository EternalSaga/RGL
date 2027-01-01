module;
/**
 * test_render_graph_commit —— S5b-2：commit 的写者契约（纯 CPU，无设备）
 *
 * ## 为什么从 test_render_graph_editor_service 拆出
 * 那边测的是「只读面 / 队列 / trial 不改 committed」——失效形态是线程与副作用；
 * 这边测的是「sink 调不调、何时替换快照、失败零改动、幂等」——失效形态是事务时序。
 * 两者相交只在 runEdit 样板；原文件 475 行已贴 500 行护栏，按职责拆而非压行。
 *
 * 用 fake sink 代替 Renderer：sink 收到 RgGraphCommitRequest（与 Renderer 的 commitGraph
 * 同形状），返回 none = 换图成功、返回 RgRefusal = 写者拒绝。设备侧 plan/apply 由
 * live/smoke 验（本文件不碰 Vulkan）。
 */
#include <doctest/doctest.h>
export module test_render_graph_commit;

import kdxstd;
import render_graph;
import render_graph_features;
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

RgGraphState builtinState() {
	return builtinIntent(baseRuntime(), ShadowConfig{}, false);
}

bool containsName(const std::vector<std::string>& names, std::string_view name) {
	return std::ranges::any_of(names, [&](const std::string& s) { return s == name; });
}

std::vector<std::string> passNames(const RgGraphDesc& desc) {
	std::vector<std::string> out;
	for (const auto& pass : desc.passes)
		out.push_back(pass.name);
	return out;
}

RgGraphEdit intentEdit(std::string_view slot, std::string_view choice) {
	return RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = std::string{slot},
		.choice = std::string{choice}};
}

bool sameSnapshot(const RgGraphSnapshot& a, const RgGraphSnapshot& b) {
	return a.stateHash == b.stateHash && a.revision == b.revision
		&& a.activeGraphHash == b.activeGraphHash
		&& a.attachmentTableHash == b.attachmentTableHash
		&& a.passCount == b.passCount && a.attachmentCount == b.attachmentCount
		&& a.pendingEdits == b.pendingEdits && a.dirty == b.dirty;
}

/** fake sink：记录调用次数与最后一份载荷；verdict = none（成功）或写者拒绝。 */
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

/** 既有 commit 用例不带镜像断言：接住赋值即可，不影响图事务判据。 */
RgNodeParamSink noopParam() {
	return [](std::span<const RgNodeParamAssignment>) {};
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

TEST_CASE("S5b commit：sink 成功后才替换 committed、revision+1、diff 非空") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;

	const auto r = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	CHECK(r.applied);
	CHECK(r.executable);
	CHECK(r.committed);
	CHECK_FALSE(r.refusal.refused());
	CHECK(spy.calls == 1);
	CHECK(r.snapshot.revision == before.revision + 1);
	CHECK(r.snapshot.stateHash != before.stateHash);
	CHECK(r.snapshot.passCount > before.passCount);
	CHECK(r.diff.stateHashAfter == r.snapshot.stateHash);
	CHECK_FALSE(r.diff.appearedPasses.empty());
	CHECK(containsName(r.diff.appearedPasses, "taa"));
	CHECK(containsName(r.diff.appearedPasses, "taa_commit"));

	// sink 收到的 desc 与 trial 那张图同源（同名同形 = 活动图摘要相等）。
	auto trialService = RgGraphEditorService(makeContext(), builtinState());
	const auto trial = runEdit(trialService, intentEdit("aa", "aa"), RgEditMode::trial);
	REQUIRE(spy.last.has_value());
	CHECK(rgActiveGraphHash(spy.last->desc) == trial.diff.activeGraphHashAfter);
	CHECK(containsName(passNames(spy.last->desc), "taa"));
	const auto aa = std::ranges::find_if(spy.last->state.intent,
		[](const RgIntentSlotState& s) { return s.slot == "aa"; });
	REQUIRE(aa != spy.last->state.intent.end());
	CHECK(aa->choice == "aa");

	// committed 的 state / resolution 真的换成了新值。
	const auto committed = service.state();
	const auto committedAa = std::ranges::find_if(committed.state.intent,
		[](const RgIntentSlotState& s) { return s.slot == "aa"; });
	REQUIRE(committedAa != committed.state.intent.end());
	CHECK(committedAa->choice == "aa");
	REQUIRE(service.resolution().resolution.find("aa") != nullptr);
	CHECK(service.resolution().resolution.find("aa")->implementation == "aa.taa");

	// 再 trial 的基线是**新** committed（不是启动那份）。
	const auto after = runEdit(service, intentEdit("aa", "off"), RgEditMode::trial);
	CHECK_FALSE(after.committed);
	CHECK(after.diff.stateHashBefore == service.state().snapshot.stateHash);
	CHECK(containsName(after.diff.disappearedPasses, "taa"));
	CHECK(service.state().snapshot.revision == before.revision + 1);  // trial 不增
}

TEST_CASE("S5b commit：sink 拒绝 = applied 但零改动、diff 回填基线") {
	SinkSpy spy;
	spy.verdict = RgRefusal{.code = RgRefusalCode::compileFailed,
		.feature = "renderer commit", .anchor = "commit", .message = "写者拒绝了这张图"};
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto beforeResolution = service.resolution().resolution;

	const auto r = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(r.refusal.code == RgRefusalCode::compileFailed);
	CHECK(r.refusal.anchor == "commit");
	CHECK(spy.calls == 1);
	CHECK(sameSnapshot(service.state().snapshot, before));
	CHECK(sameSnapshot(r.snapshot, before));
	CHECK(service.resolution().resolution.stateHash == beforeResolution.stateHash);
	CHECK(r.diff.appearedPasses.empty());
	CHECK(r.diff.disappearedPasses.empty());
	CHECK(r.diff.appearedAttachments.empty());
	CHECK(r.diff.disappearedAttachments.empty());
	CHECK(r.diff.redirectChanges.empty());
	CHECK(r.diff.storeOpChanges.empty());
	CHECK(r.diff.reservedChanges.empty());
	CHECK(r.diff.stateHashBefore == before.stateHash);
	CHECK(r.diff.stateHashAfter == before.stateHash);
	CHECK(r.diff.activeGraphHashAfter == r.diff.activeGraphHashBefore);
	CHECK(r.diff.attachmentTableHashAfter == r.diff.attachmentTableHashBefore);
}

TEST_CASE("S5b commit：无 sink → notCommittable，只读装配零改动") {
	RgGraphEditorService service(makeContext(), builtinState(), {}, {}, noopParam());
	const auto before = service.state().snapshot;
	const auto r = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(r.refusal.code == RgRefusalCode::notCommittable);
	CHECK(refusalCodeName(r.refusal.code) == "not-committable");
	CHECK(r.refusal.message.find("提交目标") != std::string::npos);
	CHECK(sameSnapshot(service.state().snapshot, before));
	CHECK(r.diff.stateHashAfter == before.stateHash);
}

TEST_CASE("S5b commit：常驻门先于 sink（清 taaChain → sink 零调用）") {
	RgGraphAssemblyContext ctx = makeContext();
	const RgGraphState state = builtinState();
	auto assembled = assembleGraph(ctx, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	auto residency = assembled->residency;
	REQUIRE(residency.has(RgResidencyKey::taaChain));
	residency.set(RgResidencyKey::taaChain, false);
	RgGraphServiceSeed seed{std::move(ctx), state, assembled->desc, assembled->resolution,
		assembled->report, assembled->provenance, residency, {}};
	SinkSpy spy;
	RgGraphEditorService service(std::move(seed), spy.fn(), noopParam());
	const auto before = service.state().snapshot;

	const auto r = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	CHECK(spy.calls == 0);  // 门没过就不该惊动写者
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(r.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(r.refusal.feature == "aa.taa");
	CHECK(r.refusal.anchor == "taaChain");
	CHECK(sameSnapshot(service.state().snapshot, before));
}

TEST_CASE("S5b commit：外部档 aa.fsr 缺 fsrModule → 写者零调用（槽解析差分门）") {
	// aa.fsr 的前置正交项 velocity 必须开，否则 resolve 直接 unavailable（那是能力门，
	// 不是常驻门）。这里把 velocity 打开，才能单独验证 commit 的 requiresResidency 检查。
	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	auto ctx = makeContext();
	ctx.runtime = runtime;
	SinkSpy spy;
	RgGraphEditorService service(std::move(ctx), builtinIntent(runtime, ShadowConfig{}, false),
		{}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto r = runEdit(service, intentEdit("aa", "upscale"), RgEditMode::commit);
	CHECK(spy.calls == 0);  // aa.fsr 不进 activeFeatures；槽解析差集必须在 sink 前抓到它
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(r.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(r.refusal.feature == "aa.fsr");
	CHECK(r.refusal.anchor == "fsrModule");
	CHECK(sameSnapshot(service.state().snapshot, before));
	CHECK(r.diff.stateHashAfter == before.stateHash);
}

TEST_CASE("S5b trial：外部档 aa.fsr 同样走常驻门（不再假绿成 executable）") {
	// trial 与 commit 共用同一份门：外部档没有图内 pass，但「换到它」仍需要常驻模块。
	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	auto ctx = makeContext();
	ctx.runtime = runtime;
	RgGraphEditorService service(std::move(ctx),
		builtinIntent(runtime, ShadowConfig{}, false));
	const auto before = service.state().snapshot;
	const auto r = runEdit(service, intentEdit("aa", "upscale"), RgEditMode::trial);
	CHECK(r.applied);
	CHECK_FALSE(r.executable);
	CHECK_FALSE(r.committed);
	CHECK(r.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(r.refusal.feature == "aa.fsr");
	CHECK(r.refusal.anchor == "fsrModule");
	CHECK(sameSnapshot(service.state().snapshot, before));
}

TEST_CASE("S5b commit：已 committed 的 aa.fsr 缺 fsrModule 不阻塞无关编辑") {
	// 反例：启动时 aa=fsr 但 FSR 模块没构造（设备降级档）。若 commit 对**全量**解析表查
	// 常驻，这里每次 commit 都会因 aa.fsr 缺 fsrModule 被拒——门必须只看本次新解析出的实现。
	RuntimeConfig runtime = baseRuntime();
	runtime.velocityField = true;
	runtime.aa = AaMode::fsr;
	auto ctx = makeContext();
	ctx.runtime = runtime;
	SinkSpy spy;
	RgGraphEditorService service(std::move(ctx),
		builtinIntent(runtime, ShadowConfig{}, false), {}, spy.fn(), noopParam());
	// 🔴 必须先把 view 接住：`resolution()` 返回**按值**的 RgResolutionView，直接
	// `service.resolution().resolution.find("aa")` 拿到的是指向临时副本内部的指针，
	// 语句结束即悬空（Linux 上恰好还读得到旧值，MSVC 下读成空串）。
	const auto resolution = service.resolution();
	const auto* aa = resolution.resolution.find("aa");
	REQUIRE(aa != nullptr);
	REQUIRE(aa->implementation == "aa.fsr");
	REQUIRE_FALSE(service.catalog().residency.has(RgResidencyKey::fsrModule));
	const auto before = service.state().snapshot;

	const auto r = runEdit(service, intentEdit("shadow.quality", "soft"), RgEditMode::commit);
	CHECK(r.applied);
	CHECK(r.executable);
	CHECK(r.committed);
	CHECK_FALSE(r.refusal.refused());
	CHECK(spy.calls == 1);
	CHECK(r.snapshot.revision == before.revision + 1);
}

TEST_CASE("S5b commit：混合队列 trial + commit 同 FIFO，结果各自正确") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto t1 = service.submit(intentEdit("aa", "aa"), RgEditMode::trial);
	const auto t2 = service.submit(intentEdit("aa", "aa"), RgEditMode::commit);
	REQUIRE(t1.has_value());
	REQUIRE(t2.has_value());
	CHECK(t2->id == t1->id + 1);
	service.drain();
	const auto r1 = service.poll(*t1);
	const auto r2 = service.poll(*t2);
	REQUIRE(r1.has_value());
	REQUIRE(r2.has_value());
	CHECK(r1->ticket.id == t1->id);
	CHECK(r2->ticket.id == t2->id);
	CHECK(r1->applied);
	CHECK_FALSE(r1->committed);            // 先到的 trial 不改 committed
	CHECK(r1->snapshot.revision == before.revision);
	CHECK(r2->applied);
	CHECK(r2->committed);                  // 后到的 commit 才换图
	CHECK(r2->snapshot.revision == before.revision + 1);
	CHECK(spy.calls == 1);
}

TEST_CASE("S5b commit：cancelPending 也取消排队的 commit（sink 零调用）") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto t = service.submit(intentEdit("aa", "aa"), RgEditMode::commit);
	REQUIRE(t.has_value());
	CHECK(service.cancelPending() == 1);
	const auto r = service.poll(*t);
	REQUIRE(r.has_value());
	CHECK(r->cancelled);
	CHECK_FALSE(r->applied);
	CHECK_FALSE(r->executable);
	CHECK_FALSE(r->committed);
	CHECK_FALSE(r->refusal.refused());
	CHECK(r->diff.stateHashAfter == before.stateHash);
	CHECK(spy.calls == 0);
	CHECK(sameSnapshot(service.state().snapshot, before));
}

TEST_CASE("S5b commit：trial 永不改 committed 或 revision") {
	RgGraphEditorService service(makeContext(), builtinState());
	const auto before = service.state().snapshot;
	for (int i = 0; i < 3; ++i) {
		const auto r = runEdit(service, intentEdit("aa", "aa"), RgEditMode::trial);
		CHECK(r.executable);
		CHECK_FALSE(r.committed);
		CHECK(sameSnapshot(service.state().snapshot, before));
	}
}

TEST_CASE("S5b commit：同一份状态重复提交幂等（不调 sink、revision 不增）") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto first = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	REQUIRE(first.committed);
	CHECK(spy.calls == 1);
	const auto revision = service.state().snapshot.revision;
	const auto baseline = service.state().snapshot;

	const auto again = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	CHECK(again.applied);
	CHECK(again.executable);
	CHECK(again.committed);
	CHECK_FALSE(again.refusal.refused());
	CHECK(spy.calls == 1);  // 无变化提交不惊动写者
	CHECK(service.state().snapshot.revision == revision);
	CHECK(sameSnapshot(service.state().snapshot, baseline));
	CHECK(again.diff.appearedPasses.empty());
	CHECK(again.diff.disappearedPasses.empty());
	CHECK(again.diff.redirectChanges.empty());
	CHECK(again.diff.storeOpChanges.empty());
	CHECK(again.diff.reservedChanges.empty());
	CHECK(again.diff.stateHashBefore == again.diff.stateHashAfter);
	CHECK(again.diff.activeGraphHashBefore == again.diff.activeGraphHashAfter);
	CHECK(again.diff.attachmentTableHashBefore == again.diff.attachmentTableHashAfter);
}

TEST_CASE("S5b commit：A→B→A 由调用方重提交实现，摘要回到 A 但 revision 继续涨") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), builtinState(), {}, spy.fn(), noopParam());
	const auto a = service.state().snapshot;

	const auto b = runEdit(service, intentEdit("aa", "aa"), RgEditMode::commit);
	REQUIRE(b.committed);
	CHECK(b.snapshot.activeGraphHash != a.activeGraphHash);
	const auto back = runEdit(service, intentEdit("aa", "off"), RgEditMode::commit);
	REQUIRE(back.committed);
	CHECK(spy.calls == 2);  // 内核没有 undo：回 A 是一次新 commit
	CHECK(back.snapshot.stateHash == a.stateHash);
	CHECK(back.snapshot.activeGraphHash == a.activeGraphHash);
	CHECK(back.snapshot.attachmentTableHash == a.attachmentTableHash);
	CHECK(back.snapshot.passCount == a.passCount);
	CHECK(back.snapshot.attachmentCount == a.attachmentCount);
	CHECK(back.snapshot.revision == a.revision + 2);
}

}  // namespace Knodax
