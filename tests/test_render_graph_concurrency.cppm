module;
/**
 * test_render_graph_concurrency —— S5b-3：整份期望状态 + 单所有者跨线程读。
 *
 * ## 为什么单独成文件（拆的判据 = 失效形态，不是文件余量）
 * `test_render_graph_commit.cppm` 测的是「sink 何时换图」的事务时序，本文件测的是
 * **读到的是不是一整份自洽版本**（revision / stateHash / 两图 hash / passCount 同源）、
 * **队列顺序是不是跨类型 FIFO**、以及**单所有者守卫与停机终态**。三者失效形态不同轴：
 * 事务错 = 换图时机错；读错 = 同一回复里混了两版；并发错 = ticket 丢/重复/悬挂。
 *
 * 判据全为确定性：不依赖调度、不依赖 TSan（本轮仓库只有 ASan/UBSan，T6 未覆盖）。
 */
#include <doctest/doctest.h>
export module test_render_graph_concurrency;

import kdxstd;
import render_graph;
import render_graph_features;
import render_graph_assembly;
import lua_plan_provider;  // base plan 来源（LuaBasePlanProvider）
import render_graph_config;  // loadRenderGraphConfig（出厂图 = 33 pass 的 T1 夹具）
import runtime_config;
import shadow_config;
import render_graph_editor_service;

namespace Knodax {
namespace {

RgCapability allCapabilities() {
	RgCapability capability;
	for (uint8_t i = 0; i < static_cast<uint8_t>(RgCapabilityKey::count); ++i)
		capability.set(static_cast<RgCapabilityKey>(i), true);
	return capability;
}

/** 出厂配置（不是全默认 RuntimeConfig{}）：33/35 pass 的 T1 夹具与 smoke 同源。 */
RuntimeConfig baseRuntime() {
#ifdef KDX_TEST_CONFIG_DIR
	auto loaded = loadRuntimeConfig(KDX_TEST_CONFIG_DIR "/runtime.lua");
	REQUIRE(loaded.has_value());
	return *loaded;
#else
	return RuntimeConfig{};
#endif
}

ShadowConfig baseShadow() {
#ifdef KDX_TEST_CONFIG_DIR
	auto loaded = loadShadowConfig(KDX_TEST_CONFIG_DIR "/shadow.lua");
	REQUIRE(loaded.has_value());
	return *loaded;
#else
	return ShadowConfig{};
#endif
}

RgGraphAssemblyContext makeContext() {
	// P3a2a：本文件的图用出厂 runtime（RTGI 开），图编译期会校验 `scene_tlas` 已在 AS
	// 注册表里。注册表进程级、幂等；放在共用夹具里 = 不依赖别的测试文件先跑过而留下注册。
	registerAccelerationStructure(kSceneTlasResourceName);
#ifdef KDX_TEST_CONFIG_DIR
	auto loaded = loadRenderGraphConfig(KDX_TEST_CONFIG_DIR "/render_graph.lua");
	REQUIRE(loaded.has_value());
	REQUIRE(loaded->key() == "builtin_deferred");
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = baseShadow(), .diagnosticsPicking = false};
#else
	return RgGraphAssemblyContext{.basePlanProvider = std::make_shared<LuaBasePlanProvider>(),
		.catalog = builtinFeatureCatalog(), .capability = allCapabilities(),
		.runtime = baseRuntime(), .shadow = baseShadow(), .diagnosticsPicking = false};
#endif
}

/** A = 出厂 aa=off；B = 整份状态里把语义档改成 "aa"（实现 aa.taa = TAA）。 */
RgGraphState stateA() { return builtinIntent(baseRuntime(), baseShadow(), false); }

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

RgGraphEdit choiceEdit(std::string_view slot, std::string_view choice) {
	return RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice, .slot = std::string{slot},
		.choice = std::string{choice}};
}

/** 本机没有 FSR upscaler 能力：外部档 aa.fsr 在 resolver 里 unavailable。 */
RgGraphAssemblyContext makeContextNoFsr() {
	auto ctx = makeContext();
	ctx.capability.set(RgCapabilityKey::fsrUpscaler, false);
	return ctx;
}

/** 跑一条 delta 编辑并返回结果（owner 线程 submit → drain → poll）。 */
RgEditResult runDelta(RgGraphEditorService& service, RgGraphEdit edit, RgEditMode mode) {
	const auto ticket = service.submit(std::move(edit), mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

/** 跑一条整份状态提交。 */
RgEditResult runWhole(RgGraphEditorService& service, RgGraphState desired,
	std::vector<RgResolutionOverride> overrides, RgEditMode mode) {
	const auto ticket = service.submitState(std::move(desired), std::move(overrides), mode);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto result = service.poll(*ticket);
	REQUIRE(result.has_value());
	return *result;
}

/** 整份状态校验的拒绝码（校验用例共用一把尺）。 */
RgRefusalCode refusalOf(RgGraphEditorService& service, RgGraphState desired) {
	return runWhole(service, std::move(desired), {}, RgEditMode::trial).refusal.code;
}

/** 独立于 service 的期望值：同一份 state 自己 assemble + 现算三枚摘要。 */
struct Version {
	std::string stateHash;
	std::string activeGraphHash;
	std::string attachmentTableHash;
	std::string choice;
	size_t passCount = 0;
	uint32_t revision = 0;
};

Version versionOf(const RgGraphState& state, uint32_t revision) {
	auto assembled = assembleGraph(makeContext(), state, /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	return Version{.stateHash = rgStateHash(state, allCapabilities(), assembled->resolution),
		.activeGraphHash = rgActiveGraphHash(assembled->desc),
		.attachmentTableHash = rgAttachmentTableHash(assembled->desc),
		.choice = aaChoiceOf(state), .passCount = assembled->desc.passes.size(),
		.revision = revision};
}

/** 整份核对：任何一格混搭（例如 B 的 hash 配 A 的 passCount）都当场红。 */
void checkWholeVersion(const RgGraphStateView& view, const Version& expected) {
	CHECK(view.snapshot.revision == expected.revision);
	CHECK(view.snapshot.stateHash == expected.stateHash);
	CHECK(view.snapshot.activeGraphHash == expected.activeGraphHash);
	CHECK(view.snapshot.attachmentTableHash == expected.attachmentTableHash);
	CHECK(view.snapshot.passCount == expected.passCount);
	CHECK(aaChoiceOf(view.state) == expected.choice);
}

/** 摘要三元组（revision 不参与：压力用例只要求 ∈ {A,B}）。 */
bool sameTriple(const RgGraphStateView& view, const Version& expected) {
	return view.snapshot.stateHash == expected.stateHash
		&& view.snapshot.activeGraphHash == expected.activeGraphHash
		&& view.snapshot.passCount == expected.passCount;
}

/** fake sink：接受全部提交，记录调用次数（停机用例据此证明未执行）。 */
struct SinkSpy {
	int calls = 0;
	RgGraphCommitSink fn() {
		return [this](RgGraphCommitRequest&&) {
			++calls;
			return RgRefusal{};
		};
	}
};

RgEditResult runPoll(RgGraphEditorService& service, RgEditTicket ticket) {
	auto result = service.poll(ticket);
	REQUIRE(result.has_value());
	return *result;
}

}  // namespace

RgNodeParamSink noopParam() {
	return [](std::span<const RgNodeParamAssignment>) {};
}

TEST_CASE("S5b-3 T1 版本自洽：读回复逐份属于 A / B / A′，任何混搭即红") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const Version a1 = versionOf(stateA(), 1);
	const Version b2 = versionOf(stateB(), 2);
	const Version a3 = versionOf(stateA(), 3);  // A′：回到 A 的 hash，但 revision = 3
	// 34→36 / 36→38：默认 di 槽 `di.raster`（阶段 1 批 1B-1）额外落 `hi_z` + `di_tile_cull`
	// 两枚 pass（A / B 都额外 +2）。
	REQUIRE(a1.passCount == 36);
	REQUIRE(b2.passCount == 38);
	REQUIRE(a1.stateHash == a3.stateHash);
	REQUIRE(a1.activeGraphHash == a3.activeGraphHash);
	REQUIRE(a1.attachmentTableHash == a3.attachmentTableHash);

	// 一条脚本：读 → commit B → 读 → commit A′ → 读；全部同帧 drain（单一队列序）。
	const auto r0 = service.submitRead(RgGraphReadKind::state);
	const auto e1 = service.submitState(stateB(), {}, RgEditMode::commit);
	const auto r1 = service.submitRead(RgGraphReadKind::state);
	const auto e2 = service.submitState(stateA(), {}, RgEditMode::commit);
	const auto r2 = service.submitRead(RgGraphReadKind::state);
	REQUIRE(r0.has_value());
	REQUIRE(e1.has_value());
	REQUIRE(r1.has_value());
	REQUIRE(e2.has_value());
	REQUIRE(r2.has_value());
	service.drain();

	const auto v0 = service.pollState(*r0);
	const auto v1 = service.pollState(*r1);
	const auto v2 = service.pollState(*r2);
	REQUIRE(v0.has_value());
	REQUIRE(v1.has_value());
	REQUIRE(v2.has_value());
	checkWholeVersion(*v0, a1);
	checkWholeVersion(*v1, b2);
	checkWholeVersion(*v2, a3);

	const auto c1 = runPoll(service, *e1);
	const auto c2 = runPoll(service, *e2);
	CHECK(c1.committed);
	CHECK(c1.snapshot.revision == 2);
	CHECK(c2.committed);
	CHECK(c2.snapshot.revision == 3);
	CHECK(spy.calls == 2);  // A→B→A′ 是两次新提交，内核没有 undo
	CHECK_FALSE(service.pollState(*r0));  // 读 ticket 也恰好一次
}

TEST_CASE("S5b-3 T2 FIFO：读/写共用一条队列，commit 后的读看到新版本") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const Version a1 = versionOf(stateA(), 1);
	const Version b2 = versionOf(stateB(), 2);
	const auto r0 = service.submitRead(RgGraphReadKind::state);
	const auto edit = service.submitState(stateB(), {}, RgEditMode::commit);
	// 中间插一条 delta trial：它不改 committed，但必须留在同一 FIFO 里先于第二个读执行。
	const auto trial = service.submit(RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice,
		.slot = "aa", .choice = "off"}, RgEditMode::trial);
	const auto r1 = service.submitRead(RgGraphReadKind::state);
	REQUIRE(r0.has_value());
	REQUIRE(edit.has_value());
	REQUIRE(trial.has_value());
	REQUIRE(r1.has_value());
	CHECK(r0->id < edit->id);
	CHECK(edit->id < trial->id);
	CHECK(trial->id < r1->id);
	service.drain();

	const auto v0 = service.pollState(*r0);
	const auto v1 = service.pollState(*r1);
	REQUIRE(v0.has_value());
	REQUIRE(v1.has_value());
	checkWholeVersion(*v0, a1);
	checkWholeVersion(*v1, b2);
	CHECK_FALSE(runPoll(service, *trial).committed);
	CHECK(runPoll(service, *edit).committed);
}

TEST_CASE("S5b-3 T3 owner 守卫：非 owner 直接读面抛、同线程 submitRead 正常") {
	RgGraphEditorService service(makeContext(), stateA());
	bool stateThrew = false, catalogThrew = false, resolutionThrew = false;
	std::string message;
	std::optional<RgReadTicket> ticket;
	std::thread worker([&] {
		try {
			(void)service.state();
		} catch (const std::logic_error& e) {
			stateThrew = true;
			message = e.what();
		}
		try {
			(void)service.catalog();
		} catch (const std::logic_error&) {
			catalogThrew = true;
		}
		try {
			(void)service.resolution();
		} catch (const std::logic_error&) {
			resolutionThrew = true;
		}
		ticket = service.submitRead(RgGraphReadKind::state);  // 任意线程只入队
	});
	worker.join();
	CHECK(stateThrew);
	CHECK(catalogThrew);
	CHECK(resolutionThrew);
	CHECK(message.find("owner-thread-only") != std::string::npos);
	CHECK(message.find("submitRead/pollRead") != std::string::npos);
	REQUIRE(ticket.has_value());
	service.drain();
	const auto view = service.pollState(*ticket);
	REQUIRE(view.has_value());
	checkWholeVersion(*view, versionOf(stateA(), 1));
}

TEST_CASE("S5b-3 T4 跨线程压力：2 读线程 ×100 + 1 写线程，每 ticket 一次、回复 ∈ {A,B}") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const Version a = versionOf(stateA(), 1);
	const Version b = versionOf(stateB(), 1);  // 三元组与 revision 无关
	constexpr int kReadsPerThread = 100;
	constexpr int kWrites = 200;
	const int total = kReadsPerThread * 2 + kWrites;
	std::atomic<int> remaining{total};
	std::atomic<bool> go{false};
	std::vector<std::vector<uint64_t>> readIds(2);
	std::vector<uint64_t> writeIds;
	std::vector<std::thread> threads;

	// 🔴 写线程里**不许调 `stateA()` / `stateB()`**：它们经 `baseRuntime()` / `baseShadow()` 的
	// `REQUIRE(loaded.has_value())` 做断言，而 doctest 的断言计数器**不是线程安全的**——实测
	// 每轮应记 400 条、实际只记到 240…248 条（其余被并发写吞掉），于是这个用例的断言总数
	// 随调度漂移（424679→427317 整轮差值的全部来源之一，2026-12-29 定位）。
	// 断言只在测试主线程跑：这里预建两份状态，写线程只搬副本。
	const RgGraphState stateAB = stateA();
	const RgGraphState stateBB = stateB();

	auto submitReads = [&](size_t index) {
		while (!go.load())
			std::this_thread::yield();
		for (int i = 0; i < kReadsPerThread; ++i) {
			std::optional<RgReadTicket> ticket;
			while (!(ticket = service.submitRead(RgGraphReadKind::state)))
				std::this_thread::yield();  // 队满重试：容量是瞬时的，不是丢弃
			readIds[index].push_back(ticket->id);
			--remaining;
		}
	};
	threads.emplace_back(submitReads, 0);
	threads.emplace_back(submitReads, 1);
	threads.emplace_back([&] {
		while (!go.load())
			std::this_thread::yield();
		for (int i = 0; i < kWrites; ++i) {
			std::optional<RgEditTicket> ticket;
			while (!(ticket = service.submitState(i % 2 == 0 ? stateBB : stateAB, {},
					   RgEditMode::commit)))
				std::this_thread::yield();
			writeIds.push_back(ticket->id);
			--remaining;
		}
	});

	go.store(true);
	while (remaining.load() > 0) {
		service.drain();
		std::this_thread::yield();
	}
	service.drain();  // 最后一批 submit 之后收尾（drain 只在 owner 线程）
	for (auto& thread : threads)
		thread.join();

	std::vector<uint64_t> allReadIds;
	for (const auto& ids : readIds)
		allReadIds.insert(allReadIds.end(), ids.begin(), ids.end());
	CHECK(allReadIds.size() == static_cast<size_t>(kReadsPerThread * 2));
	std::sort(allReadIds.begin(), allReadIds.end());
	CHECK(std::adjacent_find(allReadIds.begin(), allReadIds.end()) == allReadIds.end());
	CHECK(writeIds.size() == static_cast<size_t>(kWrites));
	std::sort(writeIds.begin(), writeIds.end());
	CHECK(std::adjacent_find(writeIds.begin(), writeIds.end()) == writeIds.end());

	int seenA = 0, seenB = 0;
	for (const uint64_t id : allReadIds) {
		const auto view = service.pollState(RgReadTicket{.id = id});
		REQUIRE(view.has_value());
		const bool isA = sameTriple(*view, a);
		const bool isB = sameTriple(*view, b);
		const bool inSet = isA || isB;
		INFO("read id=" << id << " hash=" << view->snapshot.stateHash
			<< " graph=" << view->snapshot.activeGraphHash
			<< " passes=" << view->snapshot.passCount);
		CHECK(inSet);
		seenA += isA ? 1 : 0;
		seenB += isB ? 1 : 0;
		CHECK_FALSE(service.pollState(RgReadTicket{.id = id}));  // 恰好一次
	}
	CHECK(seenA + seenB == kReadsPerThread * 2);
	for (const uint64_t id : writeIds) {
		const auto result = service.poll(RgEditTicket{.id = id});
		REQUIRE(result.has_value());
		CHECK(result->committed);
		CHECK_FALSE(result->cancelled);
		CHECK_FALSE(service.poll(RgEditTicket{.id = id}));
	}
	CHECK(spy.calls >= 1);
}

TEST_CASE("S5b-3 T5 停机/取消：排队编辑全部 cancelled、排队读明确 nullopt、不悬挂") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const auto e1 = service.submitState(stateB(), {}, RgEditMode::commit);
	const auto e2 = service.submit(RgGraphEdit{.kind = RgGraphEditKind::setIntentChoice,
		.slot = "aa", .choice = "off"}, RgEditMode::trial);
	const auto r1 = service.submitRead(RgGraphReadKind::state);
	const auto r2 = service.submitRead(RgGraphReadKind::catalog);
	REQUIRE(e1.has_value());
	REQUIRE(e2.has_value());
	REQUIRE(r1.has_value());
	REQUIRE(r2.has_value());
	CHECK(service.cancelPending() == 2);  // 两条编辑 ticket 被取消；两条读直接丢弃
	service.drain();                       // 停机后不执行任何排队命令

	const auto c1 = runPoll(service, *e1);
	const auto c2 = runPoll(service, *e2);
	CHECK(c1.cancelled);
	CHECK_FALSE(c1.applied);
	CHECK_FALSE(c1.executable);
	CHECK_FALSE(c1.refusal.refused());
	CHECK(c2.cancelled);
	CHECK_FALSE(service.poll(*e1));
	CHECK_FALSE(service.poll(*e2));
	CHECK_FALSE(service.pollState(*r1));
	CHECK_FALSE(service.pollCatalog(*r2));
	CHECK(spy.calls == 0);
	// 停机后仍可新入队一条读（服务没析构）：它读到的是未变的 committed 基线。
	const auto baseline = service.submitRead(RgGraphReadKind::state);
	REQUIRE(baseline.has_value());
	service.drain();
	const auto view = service.pollState(*baseline);
	REQUIRE(view.has_value());
	checkWholeVersion(*view, versionOf(stateA(), 1));
}

TEST_CASE("S5b-3 校验：整份状态的未知槽/未知正交/非法参数/未知档全部结构化拒绝") {
	RgGraphEditorService service(makeContext(), stateA());
	auto refusedCode = [&](RgGraphState desired) {
		const auto ticket = service.submitState(std::move(desired), {}, RgEditMode::trial);
		REQUIRE(ticket.has_value());
		service.drain();
		const auto result = service.poll(*ticket);
		REQUIRE(result.has_value());
		return result->refusal.code;
	};

	RgGraphState unknownSlot = stateA();
	unknownSlot.intent.push_back(RgIntentSlotState{.slot = "bogus.slot", .choice = "off"});
	CHECK(refusedCode(std::move(unknownSlot)) == RgRefusalCode::unknownSlot);

	RgGraphState unknownFeature = stateA();
	unknownFeature.orthogonal.push_back(RgFeatureState{.id = "bogus.feature", .enabled = true});
	CHECK(refusedCode(std::move(unknownFeature)) == RgRefusalCode::unknownFeature);

	RgGraphState unknownParam = stateA();
	for (auto& slot : unknownParam.intent)
		if (slot.slot == "aa")
			slot.params.push_back(RgParamValue{.name = "bogus.param"});
	CHECK(refusedCode(std::move(unknownParam)) == RgRefusalCode::unknownParam);

	// 真实 schema 参数 temporal.feedback 是 floating：用 boolean 字段写 = invalidEdit。
	RgGraphState badType = stateA();
	for (auto& slot : badType.intent)
		if (slot.slot == "aa")
			slot.params.push_back(RgParamValue{.name = "temporal.feedback", .boolean = true});
	CHECK(refusedCode(std::move(badType)) == RgRefusalCode::invalidEdit);

	RgGraphState unknownChoice = stateA();
	for (auto& slot : unknownChoice.intent)
		if (slot.slot == "aa")
			slot.choice = "bogus.choice";
	CHECK(refusedCode(std::move(unknownChoice)) == RgRefusalCode::unknownChoice);
}

TEST_CASE("S5b-3 overrides 随操作走：trial 不写、commit 成功才写、无变化提交也更新") {
	SinkSpy spy;
	RgGraphEditorService service(makeContext(), stateA(), {}, spy.fn(), noopParam());
	const RgResolutionOverride sameImpl{.implementationSlot = "aa",
		.implementation = "aa.taa"};

	// B 已经是 aa.taa：这条 override 与解析结果同实现，三枚 hash 不变。
	const auto trial = service.submitState(stateB(), {sameImpl}, RgEditMode::trial);
	REQUIRE(trial.has_value());
	service.drain();
	CHECK(runPoll(service, *trial).executable);
	CHECK(service.state().overrides.empty());  // trial 不写 committed overrides

	// 无变化提交：sink 零调用、revision 不增，但会话选择被记下。
	const auto firstTicket = service.submitState(stateB(), {}, RgEditMode::commit);
	REQUIRE(firstTicket.has_value());
	service.drain();
	const auto first = runPoll(service, *firstTicket);
	CHECK(first.committed);
	CHECK(spy.calls == 1);
	const auto afterFirst = service.state().snapshot;
	const auto revision = afterFirst.revision;
	const auto noChange = service.submitState(stateB(), {sameImpl}, RgEditMode::commit);
	REQUIRE(noChange.has_value());
	service.drain();
	const auto result = runPoll(service, *noChange);
	CHECK(result.committed);
	CHECK(spy.calls == 1);
	CHECK(service.state().snapshot.revision == revision);
	CHECK(service.state().snapshot.stateHash == afterFirst.stateHash);
	CHECK(service.state().snapshot.stateHash == result.snapshot.stateHash);
	REQUIRE(service.state().overrides.size() == 1);
	CHECK(service.state().overrides[0].implementation == "aa.taa");

	// seed 路径：构造期就带着 overrides，state() 直接回它；图仍按它组装。
	auto assembled = assembleGraph(makeContext(), stateB(), /*includeMeshletCull=*/true, {});
	REQUIRE(assembled.has_value());
	RgGraphServiceSeed seed{makeContext(), stateB(), assembled->desc, assembled->resolution,
		assembled->report, assembled->provenance, assembled->residency, {sameImpl}};
	RgGraphEditorService seeded(std::move(seed), spy.fn());
	CHECK(seeded.state().overrides.size() == 1);
	CHECK(seeded.state().overrides[0].implementationSlot == "aa");
}

TEST_CASE("S5b-3 修①：运行期改到 unavailable 的语义槽结构化拒绝（delta trial/commit）") {
	SinkSpy spy;
	auto ctx = makeContextNoFsr();
	ctx.runtime.velocityField = true;
	RgGraphEditorService service(ctx, builtinIntent(ctx.runtime, ctx.shadow, false), {},
		spy.fn(), noopParam());
	const auto before = service.state().snapshot;

	const auto trial = runDelta(service, choiceEdit("aa", "upscale"), RgEditMode::trial);
	CHECK(trial.applied);
	CHECK_FALSE(trial.executable);
	CHECK_FALSE(trial.committed);
	CHECK(trial.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(trial.refusal.feature == "aa.fsr");
	CHECK(trial.refusal.anchor == "fsrUpscaler");
	CHECK(trial.snapshot.stateHash == before.stateHash);
	CHECK(service.state().snapshot.stateHash == before.stateHash);

	const auto commit = runDelta(service, choiceEdit("aa", "upscale"), RgEditMode::commit);
	CHECK_FALSE(commit.executable);
	CHECK_FALSE(commit.committed);
	CHECK(commit.refusal.feature == "aa.fsr");
	CHECK(spy.calls == 0);  // 前段拒绝 = 写者零调用
	// 🔴 view 按值返回，先接住再取指针（否则指针指向临时副本内部，语句结束即悬空）。
	const auto resolution = service.resolution();
	const auto* aa = resolution.resolution.find("aa");
	REQUIRE(aa != nullptr);
	CHECK(aa->implementation == "aa.off");
}

TEST_CASE("S5b-3 修①：启动就降级的档没被改到 → 不阻塞无关编辑") {
	SinkSpy spy;
	// 阶段 1 起 aa.fsr 有 plan（不可用会拒启动），改用无 plan 的 gi.baked 作降级档：
	// 缺 rtgiBake 能力 ⟹ gi 槽 unavailable，但 gi.baked 没有 plan ⟹ compileFeatures 跳过它。
	auto ctx = makeContext();
	ctx.capability.set(RgCapabilityKey::rtgiBake, false);
	ctx.runtime.rtgiRealtime = false;
	ctx.runtime.rtgiDenoiseShape = false;
	ctx.runtime.rtgiDenoiseSplitTail = false;
	ctx.runtime.rtgiRestirSpatial = false;
	RgGraphState initial = builtinIntent(ctx.runtime, ctx.shadow, false);
	RgGraphEditorService service(ctx, std::move(initial), {}, spy.fn(), noopParam());
	const auto startupResolution = service.resolution();  // 同前：view 先接住
	const auto* startupGi = startupResolution.resolution.find("gi");
	REQUIRE(startupGi != nullptr);
	CHECK(startupGi->status == RgResolutionStatus::unavailable);  // 启动降级档确实在

	const auto before = service.state().snapshot;
	const auto trial = runDelta(service, choiceEdit("shadow.quality", "soft"),
		RgEditMode::trial);
	CHECK(trial.applied);
	CHECK(trial.executable);
	CHECK_FALSE(trial.refusal.refused());
	const auto commit = runDelta(service, choiceEdit("shadow.quality", "soft"),
		RgEditMode::commit);
	CHECK(commit.executable);
	CHECK(commit.committed);
	CHECK(spy.calls == 1);
	CHECK(service.state().snapshot.revision == before.revision + 1);
	const auto afterResolution = service.resolution();  // 同前：view 先接住
	const auto* giAfter = afterResolution.resolution.find("gi");
	REQUIRE(giAfter != nullptr);
	CHECK(giAfter->status == RgResolutionStatus::unavailable);  // 没被顺手修好，也不阻塞
}

TEST_CASE("S5b-3 修①：整份状态把槽切到 unavailable 同样拒绝") {
	auto ctx = makeContextNoFsr();
	ctx.runtime.velocityField = true;
	RgGraphEditorService service(ctx, builtinIntent(ctx.runtime, ctx.shadow, false));
	RgGraphState desired = stateA();
	for (auto& slot : desired.intent)
		if (slot.slot == "aa")
			slot.choice = "upscale";
	const auto result = runWhole(service, std::move(desired), {}, RgEditMode::trial);
	CHECK(result.applied);
	CHECK_FALSE(result.executable);
	CHECK(result.refusal.code == RgRefusalCode::capabilityMissing);
	CHECK(result.refusal.feature == "aa.fsr");
}

TEST_CASE("S5b-3 修②：delta 试算/提交沿用 committed overrides（不是空 override）") {
	SinkSpy spy;
	// 目录里每个语义档只有一条候选实现，跨档 override 必被 resolver 拒（overrideRejected）。
	// 因此可观测面 = overrideRefusal：空 override 时它是 none，沿用 committed 时它必须出现。
	const RgResolutionOverride ov{.implementationSlot = "shadow.soft",
		.implementation = "shadow.pcss"};
	RgGraphEditorService service(makeContext(), stateA(), {ov}, spy.fn(), noopParam());
	// 🔴 必须拷值：resolution() 返回视图值，用指针接住时它在语句结束即悬空。
	const auto startupRow = *service.resolution().resolution.find("shadow.quality");
	const auto* startup = &startupRow;
	CHECK(startup->overrideRefusal.code == RgRefusalCode::overrideRejected);

	const auto trial = runDelta(service, choiceEdit("aa", "aa"), RgEditMode::trial);
	CHECK(trial.executable);
	const auto* overridden = trial.resolution.find("shadow.quality");
	REQUIRE(overridden != nullptr);
	CHECK(overridden->overrideRefusal.code == RgRefusalCode::overrideRejected);
	CHECK(overridden->implementation == startup->implementation);
	RgGraphState expectedTrial = stateA();
	for (auto& slot : expectedTrial.intent)
		if (slot.slot == "aa")
			slot.choice = "aa";
	CHECK(trial.diff.stateHashAfter
		== rgStateHash(expectedTrial, allCapabilities(), trial.resolution));

	const auto commit = runDelta(service, choiceEdit("aa", "aa"), RgEditMode::commit);
	CHECK(commit.committed);
	CHECK(spy.calls == 1);
	REQUIRE(service.state().overrides.size() == 1);
	CHECK(service.state().overrides[0].implementation == "shadow.pcss");
	const auto later = runDelta(service, choiceEdit("aa", "off"), RgEditMode::trial);
	const auto* stillOverridden = later.resolution.find("shadow.quality");
	REQUIRE(stillOverridden != nullptr);
	CHECK(stillOverridden->overrideRefusal.code == RgRefusalCode::overrideRejected);
}

TEST_CASE("S5b-3 修③：整份状态的正交 id 不许是组实现、不许重复") {
	RgGraphEditorService service(makeContext(), stateA());

	RgGraphState groupImpl = stateA();
	groupImpl.orthogonal.push_back(RgFeatureState{.id = "aa.taa", .enabled = true});
	CHECK(refusalOf(service, std::move(groupImpl)) == RgRefusalCode::unknownFeature);

	RgGraphState duplicateSlot = stateA();
	duplicateSlot.intent.push_back(duplicateSlot.intent.front());
	CHECK(refusalOf(service, std::move(duplicateSlot)) == RgRefusalCode::invalidEdit);

	RgGraphState duplicateFeature = stateA();
	duplicateFeature.orthogonal.push_back(RgFeatureState{.id = "ssr", .enabled = false});
	duplicateFeature.orthogonal.push_back(RgFeatureState{.id = "ssr", .enabled = true});
	CHECK(refusalOf(service, std::move(duplicateFeature)) == RgRefusalCode::invalidEdit);
}

}  // namespace Knodax
