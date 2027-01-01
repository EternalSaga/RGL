module;
/**
 * test_render_graph_revision —— S5b-4：baseRevision 在**执行时**裁决（纯 CPU，无设备）
 *
 * 为什么单列：这里判的是「同一 tick 两条相同 base 的 PUT 不会双写」——失败形态是 revision
 * 只加了一次却有两笔 committed，属于事务时序；与事务本身（commit 用例）和队列顺序（并发用例）
 * 不同轴。判据全为确定性：同线程 submit×N → 一次 drain → 逐 ticket poll。
 *
 * A1 过期 base → revisionConflict，快照/committed 零改动；
 * A2 两条 same-base 一起 submit、一次 drain → 第一条成功、第二条 conflict，revision 只 +1；
 * A3 无变化提交不推进 revision，所以随后同 base 的另一条提交仍然成功。
 */
#include <doctest/doctest.h>
export module test_render_graph_revision;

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

RgGraphState stateA() { return builtinIntent(baseRuntime(), ShadowConfig{}, false); }

RgGraphState stateB() {
	RgGraphState out = stateA();
	for (auto& slot : out.intent)
		if (slot.slot == "aa")
			slot.choice = "aa";
	return out;
}

std::string aaChoiceOf(const RgGraphState& state) {
	for (const auto& slot : state.intent)
		if (slot.slot == "aa")
			return slot.choice;
	return "";
}

struct SinkSpy {
	int calls = 0;

	RgGraphCommitSink fn() {
		return [this](RgGraphCommitRequest&&) {
			++calls;
			return RgRefusal{};
		};
	}
};

RgNodeParamSink noopParam() {
	return [](std::span<const RgNodeParamAssignment>) {};
}

RgEditTicket enqueue(RgGraphEditorService& service, RgGraphState desired, uint32_t base,
	RgEditMode mode) {
	auto ticket = service.submitState(std::move(desired), {}, mode, base);
	REQUIRE(ticket.has_value());
	return *ticket;
}

}  // namespace

TEST_CASE("S5b-4 baseRevision 过期 → revisionConflict，committed/revision 零改动") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto ticket = enqueue(service, stateB(), before.revision + 7, RgEditMode::commit);
	service.drain();
	const auto result = service.poll(ticket);
	REQUIRE(result.has_value());
	CHECK(result->refusal.code == RgRefusalCode::revisionConflict);
	CHECK(refusalCodeName(result->refusal.code) == "revision-conflict");
	CHECK(result->refusal.message.find(std::to_string(before.revision)) != std::string::npos);
	CHECK_FALSE(result->applied);
	CHECK_FALSE(result->executable);
	CHECK_FALSE(result->committed);
	CHECK(spy.calls == 0);  // 冲突发生在 trialEdit 之前，写者根本没被叫到
	CHECK(result->diff.appearedPasses.empty());
	CHECK(result->diff.stateHashBefore == result->diff.stateHashAfter);
	CHECK(aaChoiceOf(service.state().state) == "off");
	CHECK(service.state().snapshot.revision == before.revision);
}

TEST_CASE("S5b-4 两条 same-base commit 同一 drain：一成一拒，revision 只 +1") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto first = enqueue(service, stateB(), before.revision, RgEditMode::commit);
	const auto second = enqueue(service, stateB(), before.revision, RgEditMode::commit);
	service.drain();  // 一次 drain 里两条都执行；收单时查 base 会在这里双写
	const auto one = service.poll(first);
	const auto two = service.poll(second);
	REQUIRE(one.has_value());
	REQUIRE(two.has_value());
	CHECK(one->committed);
	CHECK(two->refusal.code == RgRefusalCode::revisionConflict);
	CHECK_FALSE(two->committed);
	CHECK(spy.calls == 1);
	CHECK(service.state().snapshot.revision == before.revision + 1);
	CHECK(aaChoiceOf(service.state().state) == "aa");
}

TEST_CASE("S5b-4 无变化 commit 不推进 revision，同 base 的第二条仍成功") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto before = service.state().snapshot;
	const auto noChange = enqueue(service, stateA(), before.revision, RgEditMode::commit);
	service.drain();
	const auto first = service.poll(noChange);
	REQUIRE(first.has_value());
	CHECK(first->committed);
	CHECK(service.state().snapshot.revision == before.revision);  // 幂等：没推进版本
	CHECK(spy.calls == 0);

	const auto real = enqueue(service, stateB(), before.revision, RgEditMode::commit);
	service.drain();
	const auto second = service.poll(real);
	REQUIRE(second.has_value());
	CHECK(second->committed);
	CHECK_FALSE(second->refusal.refused());
	CHECK(service.state().snapshot.revision == before.revision + 1);
	CHECK(aaChoiceOf(service.state().state) == "aa");
}

TEST_CASE("S5b-4 baseRevision 对 trial 也生效；不传则不查") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto stale = enqueue(service, stateB(), service.state().snapshot.revision + 5,
		RgEditMode::trial);
	service.drain();
	const auto rejected = service.poll(stale);
	REQUIRE(rejected.has_value());
	CHECK(rejected->refusal.code == RgRefusalCode::revisionConflict);
	CHECK_FALSE(rejected->committed);

	auto noBase = service.submitState(stateB(), {}, RgEditMode::trial);
	REQUIRE(noBase.has_value());
	service.drain();
	const auto allowed = service.poll(*noBase);
	REQUIRE(allowed.has_value());
	CHECK_FALSE(allowed->refusal.refused());
	CHECK(allowed->executable);
	CHECK(aaChoiceOf(service.state().state) == "off");  // trial 恒不改 committed
}

}  // namespace Knodax
