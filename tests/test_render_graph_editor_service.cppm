module;
/**
 * test_render_graph_editor_service —— S5a 第二刀：只读面 + 队列 + trial（纯 CPU，无设备）
 *
 * 被测 = kdx/scene/render_graph/render_graph_editor_service.cppm + :impl：
 *   ① 构造时 baseline = assembleGraph 的启动形态，state() 不含实现 id；
 *   ② trial 只试算：diff 出现 taa/taa_commit/taa_out，committed 状态与解析不变；
 *   ③ 拒绝面：未知槽/未知特性不改 hash、revision、pending，diff 空；
 *   ④ 队列 FIFO、poll 一次性消费、并发 submit 不丢 ticket；
 *   ⑤ 同输入两次 trial 的 stateHash 相同（确定性）；
 *   ⑥ S5a 第三刀：seed 构造等价 / cancelPending 停机取消 / 队满返回 nullopt。
 */
#include <doctest/doctest.h>
export module test_render_graph_editor_service;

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

RgGraphEditorService makeService() {
	return RgGraphEditorService(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false));
}

bool containsName(const std::vector<std::string>& names, std::string_view name) {
	return std::ranges::any_of(names, [&](const std::string& s) { return s == name; });
}

bool stateHasImplId(const RgGraphState& state) {
	static constexpr std::string_view kImplIds[] = {
		"aa.taa", "aa.fsr", "aa.off", "shadow.csm", "shadow.pcss", "shadow.evssm",
		"contact_shadow.ss", "point_shadows.rt", "ao.rtao", "gi.realtime"};
	for (const auto& slot : state.intent)
		for (const auto id : kImplIds)
			if (slot.choice == id)
				return true;
	for (const auto& feature : state.orthogonal)
		for (const auto id : kImplIds)
			if (feature.id == id)
				return true;
	return false;
}

RgGraphEdit intentEdit(std::string_view slot, std::string_view choice) {
	return RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = std::string{slot},
		.choice = std::string{choice}};
}

bool sameResidency(const RgResidency& a, const RgResidency& b) {
	return a.available == b.available;
}

/** 从一次真实组装造 seed（与启动包装层 main_graph 的形态逐字一致，含第七枚 residency）。 */
RgGraphServiceSeed seedFromAssembled(RgGraphAssemblyContext& ctx, const RgGraphState& state,
	const RgGraphAssemblyResult& assembled) {
	// 目录的 base 名字随同一次组装进 seed（与 main:graph 的启动包装层同形）。
	ctx.catalog = assembled.catalog;
	return RgGraphServiceSeed{std::move(ctx), state, assembled.desc, assembled.resolution,
		assembled.report, assembled.provenance, assembled.residency, {}};
}

/** 提交一条 edit、drain、取回结果（队列/ticket 的样板代码收进一处）。 */
RgEditResult runEdit(RgGraphEditorService& service, RgGraphEdit edit) {
	const auto ticket = service.submit(std::move(edit));
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

}  // namespace

TEST_CASE("S5a editor：初始只读面与 assembleGraph 一致，state 不含实现 id") {
	auto service = makeService();
	const auto catalogView = service.catalog();
	const auto stateView = service.state();
	const auto resolutionView = service.resolution();
	CHECK(catalogView.capability.has(RgCapabilityKey::rayTracing));
	CHECK_FALSE(stateHasImplId(stateView.state));
	CHECK(stateView.snapshot.revision == 1);
	CHECK(stateView.snapshot.pendingEdits == 0);
	CHECK_FALSE(stateView.snapshot.dirty);
	CHECK(stateView.snapshot.passCount == resolutionView.snapshot.passCount);
	const auto direct = assembleGraph(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false), true, {});
	REQUIRE(direct.has_value());
	CHECK(resolutionView.resolution.stateHash == direct->resolution.stateHash);
	CHECK(resolutionView.provenance.unknownCount() == 0);
	CHECK(stateView.snapshot.stateHash == rgStateHash(stateView.state,
		catalogView.capability, resolutionView.resolution));
}

TEST_CASE("S5a editor：trial aa=aa 只试算，committed 不变") {
	auto service = makeService();
	const auto before = service.state();
	const auto beforeResolution = service.resolution();
	const auto ticket = service.submit(intentEdit("aa", "aa"));
	REQUIRE(ticket.has_value());
	CHECK(service.state().snapshot.dirty);
	CHECK(service.state().snapshot.pendingEdits == 1);
	service.drain();
	CHECK_FALSE(service.state().snapshot.dirty);
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	CHECK(result->applied);
	CHECK(result->executable);
	CHECK_FALSE(result->refusal.refused());
	CHECK(result->diff.stateHashBefore == before.snapshot.stateHash);
	CHECK(result->diff.stateHashAfter != result->diff.stateHashBefore);
	CHECK(containsName(result->diff.appearedPasses, "taa"));
	CHECK(containsName(result->diff.appearedPasses, "taa_commit"));
	// taa_out 是 S4.5a-1 的 reserved 附件，已在 base 里，diff 不该重复报「出现」。
	CHECK_FALSE(containsName(result->diff.appearedAttachments, "taa_out"));
	CHECK(result->snapshot.stateHash == before.snapshot.stateHash);
	CHECK(service.state().snapshot.stateHash == before.snapshot.stateHash);
	CHECK(service.state().snapshot.revision == before.snapshot.revision);
	CHECK(service.resolution().resolution.stateHash == beforeResolution.resolution.stateHash);
	// committed state 的 aa 语义档仍是原值（off）。
	const auto committed = service.state();
	const auto aa = std::ranges::find_if(committed.state.intent,
		[](const RgIntentSlotState& s) { return s.slot == "aa"; });
	REQUIRE(aa != committed.state.intent.end());
	CHECK(aa->choice != "aa");
	CHECK_FALSE(service.poll(*ticket).has_value());  // 同 ticket 只消费一次
}

TEST_CASE("S5a editor：拒绝面不改 hash/revision/pending，diff 为空") {
	auto service = makeService();
	const auto before = service.state();
	const auto ticket = service.submit(intentEdit("no.such.slot", "aa"));
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	CHECK_FALSE(result->applied);
	CHECK_FALSE(result->executable);
	CHECK(result->refusal.code == RgRefusalCode::unknownSlot);
	CHECK(result->diff.appearedPasses.empty());
	CHECK(result->diff.disappearedPasses.empty());
	CHECK(result->diff.appearedAttachments.empty());
	CHECK(result->diff.disappearedAttachments.empty());
	CHECK(result->diff.stateHashBefore == before.snapshot.stateHash);
	CHECK(result->diff.stateHashAfter == before.snapshot.stateHash);
	CHECK(service.state().snapshot.stateHash == before.snapshot.stateHash);
	CHECK(service.state().snapshot.revision == before.snapshot.revision);
	CHECK(service.state().snapshot.pendingEdits == 0);
}

TEST_CASE("S5a editor：override 不静默换档，hash 与解析同源") {
	RgGraphEditorService service(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false),
		{RgResolutionOverride{.implementationSlot = "aa", .implementation = "aa.taa"}});
	const auto stateView = service.state();
	const auto resolutionView = service.resolution();
	REQUIRE(stateView.overrides.size() == 1);
	REQUIRE(resolutionView.resolution.find("aa") != nullptr);
	// 当前目录每个语义档只有一条候选实现 ⟹ 跨档 override 必被拒（不静默换档）。
	CHECK(resolutionView.resolution.find("aa")->implementation == "aa.off");
	CHECK(resolutionView.resolution.find("aa")->overrideRefusal.code
		== RgRefusalCode::overrideRejected);
	// hash 必须由「图实际消费的同一份解析」算出：service 不再单独 resolve 一份。
	CHECK(stateView.snapshot.stateHash == rgStateHash(stateView.state,
		service.catalog().capability, resolutionView.resolution));
	CHECK(stateView.snapshot.stateHash == resolutionView.resolution.stateHash);

	// 意图切到 aa=aa 后，override 与候选一致（同实现），taa 必须真的落图。
	const auto ticket = service.submit(intentEdit("aa", "aa"));
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	CHECK(result->applied);
	CHECK(result->executable);
	REQUIRE(result->resolution.find("aa") != nullptr);
	CHECK(result->resolution.find("aa")->implementation == "aa.taa");
	CHECK(containsName(result->diff.appearedPasses, "taa"));
	// trial 的 hashAfter 必须等于组装报告自己的 hash（同一次 resolve 的产物）。
	CHECK(result->diff.stateHashAfter == result->resolution.stateHash);
	CHECK(result->diff.stateHashAfter != result->diff.stateHashBefore);
}

TEST_CASE("S5a editor：队列 FIFO 与一次性 poll") {
	auto service = makeService();
	const auto first = service.submit(intentEdit("aa", "aa"));
	const auto second = service.submit(intentEdit("aa", "off"));
	REQUIRE(first.has_value());
	REQUIRE(second.has_value());
	CHECK(second->id == first->id + 1);
	service.drain();
	const auto r1 = service.poll(*first);
	const auto r2 = service.poll(*second);
	REQUIRE(r1.has_value());
	REQUIRE(r2.has_value());
	CHECK(r1->ticket.id == first->id);
	CHECK(r2->ticket.id == second->id);
	CHECK_FALSE(service.poll(*second).has_value());
}

TEST_CASE("S5a editor：并发 submit 不丢 ticket") {
	auto service = makeService();
	std::vector<RgEditTicket> tickets;
	std::mutex ticketsMutex;
	std::atomic<int> accepted = 0;
	std::vector<std::thread> threads;
	for (int t = 0; t < 2; ++t)
		threads.emplace_back([&] {
			for (int i = 0; i < 10; ++i) {
				auto ticket = service.submit(intentEdit("aa", "aa"));
				// 线程里不做 doctest 断言（失败会终止进程）；只记数，判定留到 join 之后。
				if (!ticket)
					continue;
				accepted.fetch_add(1);
				std::lock_guard lock(ticketsMutex);
				tickets.push_back(*ticket);
			}
		});
	for (auto& thread : threads)
		thread.join();
	CHECK(accepted.load() == 20);
	CHECK(tickets.size() == 20);
	std::set<uint64_t> unique;
	for (const auto& ticket : tickets)
		unique.insert(ticket.id);
	CHECK(unique.size() == 20);
	service.drain();
	size_t received = 0;
	for (const auto& ticket : tickets)
		if (service.poll(ticket).has_value())
			++received;
	CHECK(received == 20);
}

TEST_CASE("S5a editor：同输入两次 trial 的 stateHash 相同") {
	auto service = makeService();
	const auto a = service.submit(intentEdit("aa", "aa"));
	const auto b = service.submit(intentEdit("aa", "aa"));
	REQUIRE(a.has_value());
	REQUIRE(b.has_value());
	service.drain();
	const auto ra = service.poll(*a);
	const auto rb = service.poll(*b);
	REQUIRE(ra.has_value());
	REQUIRE(rb.has_value());
	CHECK(ra->diff.stateHashAfter == rb->diff.stateHashAfter);
	CHECK(ra->diff.appearedPasses == rb->diff.appearedPasses);
	CHECK(ra->diff.appearedAttachments == rb->diff.appearedAttachments);
}

TEST_CASE("S5a editor：seed 构造与旧构造逐项等价（启动那次组装的事实被原样搬进服务）") {
	RgGraphAssemblyContext ctx = makeContext();
	const RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, false);
	auto assembled = assembleGraph(ctx, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	RgGraphServiceSeed seed{std::move(ctx), state, assembled->desc, assembled->resolution,
		assembled->report, assembled->provenance, assembled->residency, {}};
	RgGraphEditorService fromSeed(std::move(seed));
	RgGraphEditorService fromAssemble(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false));
	const auto a = fromSeed.state();
	const auto b = fromAssemble.state();
	CHECK(a.state == b.state);
	REQUIRE(a.overrides.size() == b.overrides.size());
	for (size_t i = 0; i < a.overrides.size(); ++i) {
		CHECK(a.overrides[i].implementationSlot == b.overrides[i].implementationSlot);
		CHECK(a.overrides[i].implementation == b.overrides[i].implementation);
	}
	CHECK(a.snapshot.stateHash == b.snapshot.stateHash);
	CHECK(a.snapshot.revision == b.snapshot.revision);
	// 两个计数（图规模）必须来自同一份基线图，不是服务自己另装的一张。
	CHECK(a.snapshot.passCount == b.snapshot.passCount);
	CHECK(a.snapshot.attachmentCount == b.snapshot.attachmentCount);
	const auto ra = fromSeed.resolution();
	const auto rb = fromAssemble.resolution();
	CHECK(ra.resolution.stateHash == rb.resolution.stateHash);
	CHECK(ra.provenance.unknownCount() == rb.provenance.unknownCount());
	REQUIRE(ra.resolution.find("aa") != nullptr);
	REQUIRE(rb.resolution.find("aa") != nullptr);
	CHECK(ra.resolution.find("aa")->implementation == rb.resolution.find("aa")->implementation);
}

TEST_CASE("S5a editor：cancelPending 把未 drain 的 ticket 全部标 cancelled") {
	auto service = makeService();
	const auto baseline = service.state().snapshot;
	const auto t1 = service.submit(intentEdit("aa", "aa"));
	const auto t2 = service.submit(intentEdit("no.such.slot", "aa"));  // 必然被拒的一条
	const auto t3 = service.submit(intentEdit("aa", "aa"));
	REQUIRE(t1.has_value());
	REQUIRE(t2.has_value());
	REQUIRE(t3.has_value());
	CHECK(service.cancelPending() == 3);
	const auto after = service.state().snapshot;
	CHECK(after.pendingEdits == 0);
	CHECK_FALSE(after.dirty);
	for (const auto& ticket : {*t1, *t2, *t3}) {
		const auto result = service.poll(ticket);
		REQUIRE(result.has_value());
		CHECK(result->ticket.id == ticket.id);
		CHECK(result->cancelled);
		CHECK_FALSE(result->applied);
		CHECK_FALSE(result->executable);  // 停机取消不是可执行试算
		CHECK_FALSE(result->refusal.refused());  // 取消不是图的语义拒绝
		CHECK(result->diff.appearedPasses.empty());
		CHECK(result->diff.disappearedPasses.empty());
		CHECK(result->diff.appearedAttachments.empty());
		CHECK(result->diff.disappearedAttachments.empty());
		CHECK(result->diff.stateHashBefore == baseline.stateHash);
		CHECK(result->diff.stateHashAfter == baseline.stateHash);
		CHECK(result->trialNs == 0);
		CHECK_FALSE(service.poll(ticket).has_value());  // 每 ticket 恰好一次
	}
	// 收口后 submit + drain 仍正常（取消不影响后续 trial 通道）。
	const auto t4 = service.submit(intentEdit("aa", "aa"));
	REQUIRE(t4.has_value());
	service.drain();
	const auto r4 = service.poll(*t4);
	REQUIRE(r4.has_value());
	CHECK_FALSE(r4->cancelled);
	CHECK(r4->applied);
	CHECK(r4->executable);
}

TEST_CASE("S5a editor：队满 submit 返回 nullopt，drain 后可再入队") {
	auto service = makeService();
	for (size_t i = 0; i < RgGraphEditorService::kQueueCapacity; ++i) {
		const auto ticket = service.submit(intentEdit("aa", "aa"));
		REQUIRE(ticket.has_value());
	}
	CHECK(service.state().snapshot.pendingEdits == RgGraphEditorService::kQueueCapacity);
	CHECK_FALSE(service.submit(intentEdit("aa", "aa")).has_value());
	service.drain();
	CHECK(service.state().snapshot.pendingEdits == 0);
	const auto again = service.submit(intentEdit("aa", "aa"));
	REQUIRE(again.has_value());
	service.drain();
	const auto result = service.poll(*again);
	REQUIRE(result.has_value());
	CHECK(result->applied);
}

TEST_CASE("S5b seed：catalog().residency 与 seed 一致，便利构造与 assembly 一致") {
	RgGraphAssemblyContext ctx = makeContext();
	const RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, false);
	auto assembled = assembleGraph(ctx, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	const RgResidency expected = assembled->residency;
	RgGraphEditorService fromSeed(seedFromAssembled(ctx, state, *assembled));
	CHECK(sameResidency(fromSeed.catalog().residency, expected));

	// 便利构造自己 assemble 一次；catalog() 必须报那一次的常驻快照（不是第二份现算的）。
	RgGraphEditorService fromAssemble(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false));
	auto reference = assembleGraph(makeContext(),
		builtinIntent(baseRuntime(), ShadowConfig{}, false), /*includeMeshletCull=*/true, {});
	REQUIRE(reference.has_value());
	CHECK(sameResidency(fromAssemble.catalog().residency, reference->residency));
	CHECK(fromSeed.catalog().residency.has(RgResidencyKey::taaChain));
	CHECK_FALSE(fromSeed.catalog().residency.has(RgResidencyKey::fsrModule));
}

TEST_CASE("S5b 门正例：默认 fixture（taaChain 装配给真）trial aa=aa 可执行") {
	auto service = makeService();
	CHECK(service.catalog().residency.has(RgResidencyKey::taaChain));
	const auto result = runEdit(service, intentEdit("aa", "aa"));
	CHECK(result.applied);
	CHECK(result.executable);
	CHECK_FALSE(result.refusal.refused());
	CHECK(containsName(result.diff.appearedPasses, "taa"));
}

TEST_CASE("S5b 门反例：清掉 taaChain 后 trial aa=aa 被 capabilityMissing 拒") {
	RgGraphAssemblyContext ctx = makeContext();
	const RgGraphState state = builtinIntent(baseRuntime(), ShadowConfig{}, false);
	auto assembled = assembleGraph(ctx, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	RgResidency residency = assembled->residency;
	REQUIRE(residency.has(RgResidencyKey::taaChain));
	residency.set(RgResidencyKey::taaChain, false);
	RgGraphServiceSeed seed = seedFromAssembled(ctx, state, *assembled);
	seed.residency = residency;
	RgGraphEditorService service(std::move(seed));
	const auto before = service.state();
	const auto result = runEdit(service, intentEdit("aa", "aa"));
	CHECK(result.applied);
	CHECK_FALSE(result.executable);
	CHECK(result.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(result.refusal.feature == "aa.taa");
	CHECK(result.refusal.anchor == "taaChain");
	CHECK(result.refusal.message.find("requiresResidency") != std::string::npos);
	// 解析要让客户端看得见；report 可留空；diff 四数组空、两 hash = 基线。
	CHECK_FALSE(result.resolution.activeFeatures.empty());
	CHECK(result.diff.appearedPasses.empty());
	CHECK(result.diff.disappearedPasses.empty());
	CHECK(result.diff.appearedAttachments.empty());
	CHECK(result.diff.disappearedAttachments.empty());
	CHECK(result.diff.stateHashBefore == before.snapshot.stateHash);
	CHECK(result.diff.stateHashAfter == before.snapshot.stateHash);
	// committed 完全不变（trial 没跑 assembleGraph）。
	CHECK(service.state().snapshot.stateHash == before.snapshot.stateHash);
	CHECK(service.state().snapshot.revision == before.snapshot.revision);
}

TEST_CASE("S5b delta：已 active 但本次没建 tlas 的项不误拒所有 trial") {
	ShadowConfig shadow;
	shadow.pointShadows = PointShadowMode::rt;
	auto ctx = makeContext();
	ctx.shadow = shadow;
	const RgGraphState state = builtinIntent(baseRuntime(), shadow, false);
	auto assembled = assembleGraph(ctx, state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	// 前提：committed 里 point_shadows.rt 已 active，但这次装配没补应用侧的 tlas。
	REQUIRE(containsName(assembled->resolution.activeFeatures, "point_shadows.rt"));
	CHECK_FALSE(assembled->residency.has(RgResidencyKey::tlas));
	RgGraphEditorService service(seedFromAssembled(ctx, state, *assembled));

	const auto taa = runEdit(service, intentEdit("aa", "aa"));
	CHECK(taa.applied);
	CHECK(taa.executable);  // 全量查 active 会在这里因 point_shadows.rt 缺 tlas 恒拒
	CHECK_FALSE(taa.refusal.refused());

	const auto off = runEdit(service, intentEdit("point_shadows", "off"));
	CHECK(off.applied);
	CHECK(off.executable);  // 关掉不需要 tlas（delta 里的 off 实现无 requiresResidency）
	CHECK_FALSE(off.refusal.refused());
}

TEST_CASE("S5b 影子档：默认 csm → soft 成功，very_soft 缺 evssmModule 被拒") {
	auto service = makeService();
	const auto committed = service.resolution().resolution.activeFeatures;
	REQUIRE(containsName(committed, "shadow.csm"));
	CHECK_FALSE(containsName(committed, "shadow.evssm"));
	CHECK_FALSE(service.catalog().residency.has(RgResidencyKey::evssmModule));

	const auto soft = runEdit(service, intentEdit("shadow.quality", "soft"));
	CHECK(soft.applied);
	CHECK(soft.executable);  // pcss 只要 shadowVariants（装配层已给真）
	CHECK_FALSE(soft.refusal.refused());

	const auto verySoft = runEdit(service, intentEdit("shadow.quality", "very_soft"));
	CHECK(verySoft.applied);
	CHECK_FALSE(verySoft.executable);
	CHECK(verySoft.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(verySoft.refusal.feature == "shadow.evssm");
	CHECK(verySoft.refusal.anchor == "evssmModule");
}

}  // namespace Knodax
