module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>  // glm::dvec3（模块 GMF include 不传递给 importer）
/**
 * test_runtime_scene —— 运行期场景状态机（kdx/base/runtime_scene.cppm）的**无设备判据**。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 所有期望都是本文件手写的行为契约（不是抄实现）：
 *  - 一次成功换场 = generation 恰好 +1，且 activeScene/phase 同步；
 *  - 校验失败 = 什么都没换：activeScene/generation 不动，只有 lastError/requestId 更新；
 *  - **单槽 latest-wins**：连续提交 B、C 只保留 C（B 的 requestId 由 submit 返回、永不执行）；
 *  - 来源期望：填了 expectedSourceScene/Generation 就必须与执行时状态一致，否则拒绝且不动场景；
 *  - commit 只兑现一次，越步/重复 commit 必须返回 false 且不改任何字段。
 * 初值先 REQUIRE 回读（阳性锚点），否则「恒 0 / 恒空」会假绿。
 *
 * ## 变异红线
 *
 * M1 rejectPending 改成清空 activeScene → 「校验失败保留旧场景」用例红；
 * M2 commitLoaded 不自增 generation → generation 单调用例红；
 * M3 submit 不覆盖旧 pending（保留第一条）→ 「B 被 C 覆盖只加载 C」用例红；
 * M4 commitLoaded 不清 accepted → 「重复 commit 返回 false」用例红；
 * M5 rejectPending 在有旧场景时把 phase 置 Failed → 「旧场景仍在」用例红；
 * M6 SceneLoadRequest 的 spawn 字段在 pending 拷贝时丢失 → spawn 往返用例红；
 * M7 staleSource 恒返回 nullopt（不校验来源）→ 「陈旧 expectedSource 被拒」用例红；
 * M8 staleSource 把 generation=0 当"必须相等"（0 不是通配）→ 「未填期望可通过」用例红。
 */
export module test_runtime_scene;

import kdxstd;
import runtime_scene;  // RuntimeSceneState / SceneActivationIntent / SceneLoadRequest / SceneSpawnPoint

namespace Knodax {
namespace {

/** 读快照并逐字段断言（快照是唯一对外的状态面；不读私有量）。 */
void checkSnapshot(const RuntimeSceneState& state, uint64_t requestId, uint64_t generation,
	SceneHostPhase phase, std::string_view active, std::string_view error = {}) {
	const SceneHostSnapshot snap = state.snapshot();
	CHECK(snap.requestId == requestId);
	CHECK(snap.generation == generation);
	CHECK(snap.phase == phase);
	CHECK(snap.activeScene == active);
	CHECK(snap.lastError == error);
}

/** 一条带完整机位的加载请求（spawn 往返用例的输入）。 */
SceneLoadRequest spawnRequest(uint64_t id, std::string profile) {
	SceneLoadRequest req;
	req.requestId = id;
	req.sceneProfile = std::move(profile);
	req.spawn.position = glm::dvec3{1.5, 2.5, -3.5};
	req.spawn.target = glm::dvec3{-4.0, 0.25, 8.0};
	req.spawn.cameraMode = std::string("fps");
	return req;
}

/** 把状态推到「已加载 name」（requestId 顺延）。 */
void loadCommitted(RuntimeSceneState& state, uint64_t id, std::string_view name) {
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = id,
		.sceneProfile = std::string(name)}));
	REQUIRE(state.acceptPending());
	REQUIRE(state.commitLoaded(name));
}

}  // namespace

TEST_CASE("runtime_scene：初值阳性锚点 = 全零 / Unloaded / 空场景空错误") {
	RuntimeSceneState state;
	checkSnapshot(state, 0u, 0u, SceneHostPhase::Unloaded, "");
	CHECK(!state.hasActiveScene());
	CHECK(state.pending() == nullptr);
	CHECK(state.accepted() == nullptr);
}

TEST_CASE("runtime_scene：spawn 字段往返（pending/accepted 原样保存请求）") {
	RuntimeSceneState state;
	CHECK_FALSE(state.submitLoad(spawnRequest(7, "sceneflow_b")).has_value());  // 首次无覆盖
	const SceneActivationIntent* intent = state.pending();
	REQUIRE(intent != nullptr);
	CHECK(intent->isLoad());
	CHECK(intent->requestId() == 7u);
	CHECK(intent->load.sceneProfile == "sceneflow_b");
	REQUIRE(intent->load.spawn.position.has_value());   // M6 红点
	REQUIRE(intent->load.spawn.target.has_value());
	REQUIRE(intent->load.spawn.cameraMode.has_value());
	CHECK(*intent->load.spawn.position == glm::dvec3(1.5, 2.5, -3.5));
	CHECK(*intent->load.spawn.target == glm::dvec3(-4.0, 0.25, 8.0));
	CHECK(*intent->load.spawn.cameraMode == "fps");
	CHECK(intent->load.spawn.provided());
	// accept 之后 spawn 不能丢（副本进 accepted 车道）。
	REQUIRE(state.acceptPending());
	REQUIRE(state.accepted() != nullptr);
	CHECK(state.accepted()->requestId() == 7u);
	CHECK(state.accepted()->load.spawn.provided());
	CHECK(*state.accepted()->load.spawn.position == glm::dvec3(1.5, 2.5, -3.5));
	CHECK(state.pending() == nullptr);
}

TEST_CASE("runtime_scene：单槽 latest-wins——连续提交 B、C 只执行 C（M3）") {
	RuntimeSceneState state;
	loadCommitted(state, 1, "a");
	// 两次连续提交（模拟两次穿门，引擎还没来得及取走第一条）。
	CHECK_FALSE(state.submitLoad(SceneLoadRequest{.requestId = 2, .sceneProfile = "b"}).has_value());
	const auto replaced = state.submitLoad(SceneLoadRequest{.requestId = 3, .sceneProfile = "c"});
	REQUIRE(replaced.has_value());
	CHECK(*replaced == 2u);  // 旧请求号可观测（编辑器据此记账）
	REQUIRE(state.pending() != nullptr);
	CHECK(state.pending()->requestId() == 3u);
	CHECK(state.pending()->load.sceneProfile == "c");
	// 只执行最新那条：commit 后 active = c，b 从未成为目标。
	REQUIRE(state.acceptPending());
	REQUIRE(state.commitLoaded("c"));
	checkSnapshot(state, 3u, 2u, SceneHostPhase::Loaded, "c");
}

TEST_CASE("runtime_scene：来源期望对账（陈旧触发被拒、未填可通过；M7/M8）") {
	RuntimeSceneState state;
	loadCommitted(state, 1, "a");  // generation 1
	// 匹配：scene 与 generation 都对。
	{
		SceneLoadRequest req{.requestId = 2, .sceneProfile = "b",
			.expectedSourceScene = "a", .expectedSourceGeneration = 1};
		static_cast<void>(state.submitLoad(req));
		CHECK_FALSE(state.staleSource(*state.pending()).has_value());
	}
	// 未填（空/0）= 通配。
	{
		SceneLoadRequest req{.requestId = 3, .sceneProfile = "b"};
		CHECK(state.submitLoad(req).has_value());  // 覆盖上一条 matching 请求
		CHECK_FALSE(state.staleSource(*state.pending()).has_value());  // M8：0 被当必须相等就红
	}
	// 陈旧：scene 不符。
	{
		SceneLoadRequest req{.requestId = 4, .sceneProfile = "b",
			.expectedSourceScene = "zzz", .expectedSourceGeneration = 1};
		static_cast<void>(state.submitLoad(req));
		const auto stale = state.staleSource(*state.pending());
		REQUIRE(stale.has_value());  // M7：不校验就红
		CHECK(stale->code == std::string(kSceneStaleSourceCode));
		CHECK(stale->detail.find("zzz") != std::string::npos);
		CHECK(stale->detail.find("'a'") != std::string::npos);
	}
	// 陈旧：generation 不符（scene 对也没用）。
	{
		SceneLoadRequest req{.requestId = 5, .sceneProfile = "b",
			.expectedSourceScene = "a", .expectedSourceGeneration = 9};
		static_cast<void>(state.submitLoad(req));
		CHECK(state.staleSource(*state.pending()).has_value());
	}
	// 拒绝陈旧请求：不动当前场景，lastError 记录、requestId 归因到被拒请求。
	REQUIRE(state.rejectPending("scene.stale_source: ..."));
	checkSnapshot(state, 5u, 1u, SceneHostPhase::Loaded, "a", "scene.stale_source: ...");
	CHECK(state.hasActiveScene());
	// 拒绝后可再次提交新请求（单槽不被堵死）。
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 6, .sceneProfile = "b",
		.expectedSourceScene = "a", .expectedSourceGeneration = 1}));
	CHECK_FALSE(state.staleSource(*state.pending()).has_value());
}

TEST_CASE("runtime_scene：成功换场 generation 单次 +1，active/phase 同步（M2）") {
	RuntimeSceneState state;
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 1, .sceneProfile = "a"}));
	REQUIRE(state.acceptPending());
	// 兑现前旧状态（这里还没有旧场景）：快照仍是 Unloaded、generation 0。
	checkSnapshot(state, 0u, 0u, SceneHostPhase::Unloaded, "");
	REQUIRE(state.commitLoaded("a"));
	checkSnapshot(state, 1u, 1u, SceneHostPhase::Loaded, "a");
	CHECK(state.hasActiveScene());
	// M4：accepted 已兑现，重复 commit 必须 false 且不改状态。
	CHECK(!state.commitLoaded("a"));
	checkSnapshot(state, 1u, 1u, SceneHostPhase::Loaded, "a");
	// 同场景再加载一次也各算一代（换场就是换场）。
	loadCommitted(state, 2, "a");
	checkSnapshot(state, 2u, 2u, SceneHostPhase::Loaded, "a");
}

TEST_CASE("runtime_scene：校验失败保留旧场景（M1/M5）") {
	RuntimeSceneState state;
	loadCommitted(state, 1, "a");
	// 坏场景档：submit → reject。
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 2, .sceneProfile = "bad"}));
	REQUIRE(state.rejectPending("scene profile: 文件不存在 bad.lua"));
	// 旧场景一个字段都不许动（M1 清 active / M5 置 Failed 都会让这里红）。
	checkSnapshot(state, 2u, 1u, SceneHostPhase::Loaded, "a",
		"scene profile: 文件不存在 bad.lua");
	CHECK(state.hasActiveScene());
	CHECK(state.pending() == nullptr);
	// 失败之后还能继续提交并成功换场（单槽不被堵死）。
	loadCommitted(state, 3, "b");
	checkSnapshot(state, 3u, 2u, SceneHostPhase::Loaded, "b");  // 成功清 lastError
}

TEST_CASE("runtime_scene：无场景时校验失败 → Failed，仍可再加载") {
	RuntimeSceneState state;
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 1, .sceneProfile = "bad"}));
	REQUIRE(state.rejectPending("parse error"));
	checkSnapshot(state, 1u, 0u, SceneHostPhase::Failed, "", "parse error");
	CHECK(!state.hasActiveScene());
	loadCommitted(state, 2, "a");
	checkSnapshot(state, 2u, 1u, SceneHostPhase::Loaded, "a");
}

TEST_CASE("runtime_scene：Load 执行中再提交——新意图留在 pending，不影响在飞的那条") {
	RuntimeSceneState state;
	loadCommitted(state, 1, "a");
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 2, .sceneProfile = "b"}));
	REQUIRE(state.acceptPending());  // b 在飞（旧场景 a 仍在渲染）
	CHECK(state.accepted()->requestId() == 2u);
	// 在飞期间编辑器又提交了 c：落在 pending，不得替换 accepted。
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 3, .sceneProfile = "c"}));
	CHECK(state.accepted()->requestId() == 2u);
	CHECK(state.pending()->requestId() == 3u);
	REQUIRE(state.commitLoaded("b"));
	// b 兑现后 c 才被校验执行。
	REQUIRE(state.acceptPending());
	REQUIRE(state.commitLoaded("c"));
	checkSnapshot(state, 3u, 3u, SceneHostPhase::Loaded, "c");
}

TEST_CASE("runtime_scene：unload/load 次序与 generation 单调（卸载成功清 active）") {
	RuntimeSceneState state;
	loadCommitted(state, 1, "a");
	// 卸载：accepted 必须是 Unload 才能 commit。
	static_cast<void>(state.submitUnload(SceneUnloadRequest{.requestId = 2}));
	REQUIRE(state.acceptPending());
	CHECK(!state.commitLoaded("a"));  // 种类不匹配 = 拒绝且不消耗 accepted
	CHECK(state.accepted() != nullptr);
	REQUIRE(state.commitUnloaded());
	checkSnapshot(state, 2u, 2u, SceneHostPhase::Unloaded, "");
	CHECK(!state.hasActiveScene());
	// 空场景态重复卸载是允许的（无载荷命令，幂等语义），generation 仍单调。
	static_cast<void>(state.submitUnload(SceneUnloadRequest{.requestId = 3}));
	REQUIRE(state.acceptPending());
	REQUIRE(state.commitUnloaded());
	checkSnapshot(state, 3u, 3u, SceneHostPhase::Unloaded, "");
	// 再加载：generation 继续单调。
	loadCommitted(state, 4, "b");
	checkSnapshot(state, 4u, 4u, SceneHostPhase::Loaded, "b");
}

TEST_CASE("runtime_scene：越步调用一律 false 且不改状态（反向用例）") {
	RuntimeSceneState state;
	// 没有 pending：accept/reject 都无效。
	CHECK(!state.acceptPending());
	CHECK(!state.rejectPending("x"));
	checkSnapshot(state, 0u, 0u, SceneHostPhase::Unloaded, "");
	// 没有 accepted：commit 都无效。
	CHECK(!state.commitLoaded("a"));
	CHECK(!state.commitUnloaded());
	CHECK(!state.commitFailed("x"));
	checkSnapshot(state, 0u, 0u, SceneHostPhase::Unloaded, "");
	// reject 之后原 pending 已消失，不能重复 reject。
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 1, .sceneProfile = "a"}));
	REQUIRE(state.rejectPending("bad"));
	CHECK(!state.rejectPending("bad again"));
	checkSnapshot(state, 1u, 0u, SceneHostPhase::Failed, "", "bad");
}

TEST_CASE("runtime_scene：GPU 构建失败 phase=Failed，且 generation 不跳号") {
	RuntimeSceneState state;
	static_cast<void>(state.submitLoad(SceneLoadRequest{.requestId = 9, .sceneProfile = "a"}));
	REQUIRE(state.acceptPending());
	REQUIRE(state.commitFailed("vk 创建管线失败"));
	checkSnapshot(state, 9u, 0u, SceneHostPhase::Failed, "", "vk 创建管线失败");
	// accepted 已被消耗：重复 commitFailed 无效。
	CHECK(!state.commitFailed("again"));
	checkSnapshot(state, 9u, 0u, SceneHostPhase::Failed, "", "vk 创建管线失败");
}

TEST_CASE("runtime_scene：玩法激活车道 mailbox 单槽 latest-wins、自动发号、取走即清") {
	SceneActivationMailbox mailbox;
	// 阳性锚点：空车道没有待处理意图、take 不伪造意图。
	REQUIRE_FALSE(mailbox.hasPending());
	CHECK_FALSE(mailbox.take().has_value());

	// 显式 requestId 保留，计数器不倒退；后续未编号请求接着递增。
	const uint64_t first = mailbox.submitLoad(SceneLoadRequest{
		.requestId = 7, .sceneProfile = "interior_ground"});
	CHECK(first == 7u);
	REQUIRE(mailbox.hasPending());
	const uint64_t second = mailbox.submitLoad(SceneLoadRequest{
		.sceneProfile = "interior_upper"});
	CHECK(second == 8u);
	// 后到覆盖先到：只取到第二条，且载荷逐字段保留。
	const auto taken = mailbox.take();
	REQUIRE(taken.has_value());
	REQUIRE(taken->isLoad());
	CHECK(taken->requestId() == 8u);
	CHECK(taken->load.sceneProfile == "interior_upper");
	CHECK_FALSE(mailbox.hasPending());
	CHECK_FALSE(mailbox.take().has_value());

	// 卸载意图同样走单槽；clear 丢弃未取走意图。
	static_cast<void>(mailbox.submitLoad(SceneLoadRequest{.sceneProfile = "x"}));
	mailbox.clear();
	CHECK_FALSE(mailbox.hasPending());
	const uint64_t unloadId = mailbox.submit(SceneActivationIntent{
		.kind = SceneActivationKind::Unload, .load = {}, .unload = SceneUnloadRequest{}});
	CHECK(unloadId == 10u);  // 9 被上面 "x" 消耗，Unload 分配 10
	const auto unloaded = mailbox.take();
	REQUIRE(unloaded.has_value());
	CHECK_FALSE(unloaded->isLoad());
	CHECK(unloaded->requestId() == 10u);
}

}  // namespace Knodax
