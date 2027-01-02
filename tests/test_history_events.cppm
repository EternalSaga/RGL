module;
#include <doctest/doctest.h>
#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

/**
 * test_history_events —— 渲染共享底座 B2：历史 reset 事件 / 世代快照 / velocity 多消费者。
 *
 * 被测 = `kdx/base/core/history_events.cppm`（事件词表 + 失效策略 + 世代快照 + 通知位快照）、
 *        `kdx/base/render_math/taa_jitter.cppm::historyEventsFor`（事件探测）、
 *        `kdx/base/config/runtime_config.cppm::velocityConsumers`（速度场多消费者推导）、
 *        `kdx/frame/ecs/ecs_impl.cppm::taaSystem`（MaterialEpoch 单帧脉冲接线与帧尾推进）。
 * 全都不需要 VkDevice。
 *
 * ## 期望值出处（独立于被测实现）
 *  - 位值/失效集合 = 任务契约（首帧 / resize / 相机跳切失效；原点 rebase / 材质换代
 *    只是通知），不是抄实现；
 *  - 相机阈值 = `cameraJumps` 的公开语义（0.25·sceneRadius / cos 45°），且本文件对每个
 *    输入同时调 `cameraJumps` 与 `historyEventsFor`，钉「两位出自同一个谓词」；
 *  - 8 组 velocity 组合 = 三来源并集的真值表。
 *
 * ## 阳性锚点
 * 「无事件」用例先钉一条 `events == 0`：若 historyEventsFor 恒返回满位集，所有「含某位」
 * 断言会全绿，只有这条会红。反向的「每位恰一条」用例钉住「恒返回 0」。
 *
 * ## 变异红线
 *  - 从 `kInvalidatingHistoryEvents` 删 CameraCut → 跳切那几条 `invalidates` 断言红；
 *  - 把 OriginRebase 加进去 → 原点 rebase 那条 `invalidates == false` 红（也与既有
 *    test_taa_cross_frame 的 rebase 用例冲突）；
 *  - `velocityConsumers` 漏 Ssgi 位 → 8 组真值表里 ssgi-only 那组红；
 *  - 消费者接线被删（源树断言）→ 对应 CHECK 红。
 */
export module test_history_events;
import kdxentt;
import kdxglm;

import kdxstd;
import file_io;
import history_events;
import taa_jitter;  // historyEventsFor / cameraJumps（事件探测的唯一实现）
import runtime_config;  // velocityConsumers / VelocityConsumer
import scene_context;  // MaterialEpoch / TaaState / SceneEnv / ...（taaSystem 接线判据）
import ecs;            // taaSystem / RenderExtent
import camera;         // Camera（taaSystem 跳切判据输入）
import frame_time;     // FrameTime（taaSystem 帧号输入）

namespace Knodax {
namespace {

const glm::vec3 kPos{0.0f};
const glm::vec3 kFwd{0.0f, 0.0f, -1.0f};
const glm::ivec2 kExtent{1280, 720};
constexpr float kRadius = 40.0f;

/** 静态第二帧：除给定项外全部「与上一帧相同」。 */
HistoryEvents events(uint32_t frameIndex = 1u, glm::ivec2 prevExtent = kExtent,
	glm::ivec2 curExtent = kExtent, glm::vec3 prevPos = kPos, glm::vec3 curPos = kPos,
	glm::vec3 prevFwd = kFwd, glm::vec3 curFwd = kFwd, float radius = kRadius,
	glm::dvec3 prevOrigin = glm::dvec3{0.0}, glm::dvec3 curOrigin = glm::dvec3{0.0},
	uint32_t prevRev = 0u, uint32_t curRev = 0u) {
	return historyEventsFor(frameIndex, prevExtent, curExtent, prevPos, curPos, prevFwd,
		curFwd, radius, prevOrigin, curOrigin, prevRev, curRev);
}

std::string readSource(std::string_view relativePath) {
	const std::string path = std::string{KDX_MODULE_SRC_DIR} + "/" + std::string{relativePath};
	return Knodax::file_io::readText(path).value_or("");
}

/** 去注释（只判代码，不判注释里提到的名字；写法同 test_fragment_bindings）。 */
std::string stripComments(const std::string& all) {
	std::string out;
	out.reserve(all.size());
	for (size_t i = 0; i < all.size();) {
		if (all.compare(i, 2, "//") == 0) {
			const auto nl = all.find('\n', i);
			if (nl == std::string::npos)
				break;
			i = nl;
			continue;
		}
		if (all.compare(i, 2, "/*") == 0) {
			const auto end = all.find("*/", i + 2);
			i = end == std::string::npos ? all.size() : end + 2;
			continue;
		}
		out.push_back(all[i++]);
	}
	return out;
}

size_t countOf(const std::string& text, std::string_view needle) {
	size_t n = 0;
	for (size_t at = text.find(needle); at != std::string::npos;
		at = text.find(needle, at + 1))
		++n;
	return n;
}

/** taaSystem 接线判据夹具：除 MaterialEpoch 可按场景缺位外，其余 ctx 与跑帧最小集齐。 */
struct TaaPulseFixture {
	entt::registry rg;
	uint32_t nextFrame = 1u;  // 0 留给首帧用例：这里从第 1 帧起更贴近静态运行

	explicit TaaPulseFixture(bool withMaterialEpoch = true) {
		rg.ctx().emplace<ViewProjection>();
		rg.ctx().emplace<TaaState>();
		rg.ctx().emplace<SceneEnv>(SceneEnv{.taaEnabled = true});
		rg.ctx().emplace<SceneSpin>();
		rg.ctx().emplace<Camera>();
		rg.ctx().emplace<RenderExtent>();
		rg.ctx().emplace<SceneBounds>();
		rg.ctx().emplace<RenderOrigin>();
		if (withMaterialEpoch)
			rg.ctx().emplace<MaterialEpoch>();
	}

	TaaState& taa() { return rg.ctx().get<TaaState>(); }
	MaterialEpoch& epoch() { return rg.ctx().get<MaterialEpoch>(); }

	void tick(uint32_t frameId) { taaSystem(rg, FrameTime{.frameId = frameId}); }
};

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// 事件词表与失效策略
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("HistoryEvent 位值：五位互不重叠；失效集合恰 = 首帧|resize|跳切") {
	const std::array<HistoryEvent, 5> bits = {HistoryEvent::FirstFrame,
		HistoryEvent::Resize, HistoryEvent::CameraCut, HistoryEvent::OriginRebase,
		HistoryEvent::MaterialEpoch};
	// 每位恰一位、两两不重叠（重叠 = 一个事件同时代表两件事）。
	HistoryEvents unionBits = 0u;
	for (size_t i = 0; i < bits.size(); ++i) {
		const HistoryEvents bit = historyEventBit(bits[i]);
		CHECK(bit != 0u);
		CHECK((bit & (bit - 1u)) == 0u);  // 单一位
		CHECK((unionBits & bit) == 0u);
		unionBits |= bit;
	}
	CHECK(unionBits == 0x1Fu);

	// 失效策略（唯一策略点）：只有首帧 / resize / 跳切。
	CHECK(kInvalidatingHistoryEvents
		== (historyEventBit(HistoryEvent::FirstFrame) | historyEventBit(HistoryEvent::Resize)
			| historyEventBit(HistoryEvent::CameraCut)));
	for (const HistoryEvent e : bits) {
		const bool expected = e == HistoryEvent::FirstFrame || e == HistoryEvent::Resize
			|| e == HistoryEvent::CameraCut;
		CHECK(invalidatesTemporalHistory(historyEventBit(e)) == expected);
	}
	CHECK_FALSE(invalidatesTemporalHistory(0u));
	CHECK(invalidatesTemporalHistory(
		historyEventBit(HistoryEvent::OriginRebase) | historyEventBit(HistoryEvent::CameraCut)));
	CHECK_FALSE(invalidatesTemporalHistory(
		historyEventBit(HistoryEvent::OriginRebase) | historyEventBit(HistoryEvent::MaterialEpoch)));
}

TEST_CASE("historyEventsFor：静态第二帧 = 零事件（阳性锚点：不是恒满位集）") {
	const HistoryEvents e = events();
	CHECK(e == 0u);
	CHECK_FALSE(invalidatesTemporalHistory(e));
}

TEST_CASE("historyEventsFor：首帧位只由 frameIndex==0 置") {
	const HistoryEvents first = events(/*frameIndex=*/0u);
	CHECK(hasHistoryEvent(first, HistoryEvent::FirstFrame));
	CHECK(invalidatesTemporalHistory(first));
	CHECK_FALSE(hasHistoryEvent(events(1u), HistoryEvent::FirstFrame));
	CHECK_FALSE(hasHistoryEvent(events(99u), HistoryEvent::FirstFrame));
}

TEST_CASE("historyEventsFor：resize 位 = 任一轴变化（两轴各一条反向用例）") {
	const HistoryEvents same = events(1u, kExtent, kExtent);
	CHECK_FALSE(hasHistoryEvent(same, HistoryEvent::Resize));
	const HistoryEvents wider = events(1u, kExtent, glm::ivec2{kExtent.x + 1, kExtent.y});
	CHECK(hasHistoryEvent(wider, HistoryEvent::Resize));
	CHECK(invalidatesTemporalHistory(wider));
	const HistoryEvents taller = events(1u, kExtent, glm::ivec2{kExtent.x, kExtent.y - 1});
	CHECK(hasHistoryEvent(taller, HistoryEvent::Resize));
	CHECK(invalidatesTemporalHistory(taller));
}

TEST_CASE("historyEventsFor：跳切位与 cameraJumps 逐输入同源（阈值只有一份）") {
	struct Case {
		glm::vec3 prevPos, curPos, prevFwd, curFwd;
		float radius;
	};
	const std::array<Case, 9> cases = {{
		{kPos, kPos + glm::vec3{0.01f, 0.0f, 0.0f}, kFwd, kFwd, kRadius},  // 正常移动
		{kPos, kPos + glm::vec3{0.2f * kRadius, 0.0f, 0.0f}, kFwd, kFwd, kRadius},  // 阈值下
		{kPos, kPos + glm::vec3{0.3f * kRadius, 0.0f, 0.0f}, kFwd, kFwd, kRadius},  // 阈值上
		{kPos, kPos, kFwd, glm::normalize(glm::vec3{0.08f, 0.0f, -1.0f}), kRadius},  // 小转头
		{kPos, kPos, kFwd, glm::vec3{1.0f, 0.0f, 0.0f}, kRadius},  // 90°
		{kPos, kPos + glm::vec3{1000.0f, 0.0f, 0.0f}, kFwd, kFwd, 0.0f},  // 空场景跳过位移
		{kPos, kPos + glm::vec3{1000.0f, 0.0f, 0.0f}, kFwd, glm::vec3{1.0f, 0.0f, 0.0f}, 0.0f},
		{kPos, kPos, kFwd, glm::vec3{0.0f}, kRadius},  // 退化朝向 = 保守作废
		{kPos, kPos, glm::vec3{0.0f}, kFwd, kRadius},
	}};
	for (const Case& c : cases) {
		const bool jumps = cameraJumps(c.prevPos, c.curPos, c.prevFwd, c.curFwd, c.radius);
		const HistoryEvents e
			= events(1u, kExtent, kExtent, c.prevPos, c.curPos, c.prevFwd, c.curFwd, c.radius);
		CHECK(hasHistoryEvent(e, HistoryEvent::CameraCut) == jumps);
		CHECK(invalidatesTemporalHistory(e) == jumps);  // 其余项全同 ⟹ 失效只可能来自跳切
	}
}

TEST_CASE("historyEventsFor：原点 rebase 只是通知位（不失效），比较是 dvec3 精确比较") {
	const HistoryEvents moved = events(1u, kExtent, kExtent, kPos, kPos, kFwd, kFwd, kRadius,
		glm::dvec3{0.0}, glm::dvec3{256.0, -64.0, 8.0});
	CHECK(hasHistoryEvent(moved, HistoryEvent::OriginRebase));
	CHECK_FALSE(invalidatesTemporalHistory(moved));
	// 精确比较：亚毫米级变化也算「动了」（两帧原点存的就是 dvec3，先收窄 float 会丢信息）。
	const HistoryEvents tiny = events(1u, kExtent, kExtent, kPos, kPos, kFwd, kFwd, kRadius,
		glm::dvec3{0.0}, glm::dvec3{1e-9, 0.0, 0.0});
	CHECK(hasHistoryEvent(tiny, HistoryEvent::OriginRebase));
	CHECK_FALSE(hasHistoryEvent(events(1u, kExtent, kExtent, kPos, kPos, kFwd, kFwd, kRadius,
		glm::dvec3{4.0, 5.0, 6.0}, glm::dvec3{4.0, 5.0, 6.0}), HistoryEvent::OriginRebase));
}

TEST_CASE("historyEventsFor：材质修订位（0/0 = 无位；不同 = 位且不失效）") {
	CHECK_FALSE(hasHistoryEvent(events(), HistoryEvent::MaterialEpoch));  // 默认 0/0
	const HistoryEvents changed = events(1u, kExtent, kExtent, kPos, kPos, kFwd, kFwd, kRadius,
		glm::dvec3{0.0}, glm::dvec3{0.0}, /*prevRev=*/3u, /*curRev=*/4u);
	CHECK(hasHistoryEvent(changed, HistoryEvent::MaterialEpoch));
	CHECK_FALSE(invalidatesTemporalHistory(changed));
}

TEST_CASE("MaterialEpoch ctx + taaSystem：bump 后当帧脉冲，下一帧回落，不失效历史") {
	TaaPulseFixture f;
	// 帧 0：首帧；MaterialEpoch ctx 默认 0 ⟹ 不置材质位（阳性锚点先钉默认零事件）。
	f.tick(0u);
	CHECK(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::FirstFrame));
	CHECK_FALSE(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK(f.taa().prevMaterialEpoch == 0u);

	// 静态第二帧：默认无材质变更 ⟹ 恒不为 0 位。
	f.tick(1u);
	CHECK(f.taa().historyEvents == 0u);
	CHECK_FALSE(invalidatesTemporalHistory(f.taa().historyEvents));
	CHECK(f.taa().historyValid);
	CHECK(f.taa().prevMaterialEpoch == 0u);

	// 真实入口 bump（registry 版）：当帧置 MaterialEpoch 通知脉冲且不失效历史。
	bumpMaterialEpoch(f.rg);
	CHECK(f.epoch().value == 1u);
	f.tick(2u);
	CHECK(f.taa().historyEvents == historyEventBit(HistoryEvent::MaterialEpoch));
	CHECK(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK_FALSE(invalidatesTemporalHistory(f.taa().historyEvents));
	CHECK(f.taa().historyValid);
	CHECK(f.taa().denoiseHistoryValid);
	CHECK(f.taa().prevMaterialEpoch == 1u);

	// 下一帧无变更 ⟹ 自动回落（不粘滞；帧尾忘推进 prevMaterialEpoch 会在这里红）。
	f.tick(3u);
	CHECK_FALSE(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK(f.taa().prevMaterialEpoch == 1u);

	// 同帧多次 bump 仍只产生一次单帧脉冲（修订号跳跃，非计数位）。
	f.epoch().bump();
	f.epoch().bump();
	CHECK(f.epoch().value == 3u);
	f.tick(4u);
	CHECK(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK(f.taa().prevMaterialEpoch == 3u);
	f.tick(5u);
	CHECK_FALSE(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
}

TEST_CASE("taaSystem：MaterialEpoch ctx 缺位按 0 读，不置材质位") {
	TaaPulseFixture f(/*withMaterialEpoch=*/false);
	CHECK(f.rg.ctx().find<MaterialEpoch>() == nullptr);
	f.tick(0u);
	f.tick(1u);
	CHECK_FALSE(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK(f.taa().prevMaterialEpoch == 0u);
	// 缺 ctx 时 bump 入口不应崩（no-op）；后续帧仍无位。
	bumpMaterialEpoch(f.rg);
	f.tick(2u);
	CHECK_FALSE(hasHistoryEvent(f.taa().historyEvents, HistoryEvent::MaterialEpoch));
	CHECK(f.taa().prevMaterialEpoch == 0u);
}

TEST_CASE("HistoryEventSnapshot：消费侧观测 MaterialEpoch 单帧脉冲并计数（不粘滞）") {
	HistoryEventSnapshot snapshot;
	CHECK(snapshot.events == 0u);
	CHECK_FALSE(snapshot.materialEpochThisFrame);
	CHECK(snapshot.materialEpochPulses == 0u);

	// 阳性锚点：只有通知位时也计数；混合位集里不丢该位。
	snapshot.update(historyEventBit(HistoryEvent::OriginRebase)
		| historyEventBit(HistoryEvent::MaterialEpoch));
	CHECK(snapshot.materialEpochThisFrame);
	CHECK(snapshot.materialEpochPulses == 1u);
	CHECK(hasHistoryEvent(snapshot.events, HistoryEvent::MaterialEpoch));

	// 下一帧无该位：标志回落、计数不增。
	snapshot.update(historyEventBit(HistoryEvent::CameraCut));
	CHECK_FALSE(snapshot.materialEpochThisFrame);
	CHECK(snapshot.materialEpochPulses == 1u);
	CHECK_FALSE(hasHistoryEvent(snapshot.events, HistoryEvent::MaterialEpoch));

	// 再来一次脉冲：计数递增。
	snapshot.update(historyEventBit(HistoryEvent::MaterialEpoch));
	CHECK(snapshot.materialEpochThisFrame);
	CHECK(snapshot.materialEpochPulses == 2u);
}

TEST_CASE("historyEventsFor：组合位互不吞（五项同时成立 = 五位全在且失效）") {
	const HistoryEvents all = events(/*frameIndex=*/0u, /*prevExtent=*/{800, 600},
		/*curExtent=*/kExtent, /*prevPos=*/kPos, /*curPos=*/kPos + glm::vec3{100.0f, 0.0f, 0.0f},
		kFwd, kFwd, kRadius, glm::dvec3{0.0}, glm::dvec3{7.0}, /*prevRev=*/1u, /*curRev=*/2u);
	for (const HistoryEvent e : {HistoryEvent::FirstFrame, HistoryEvent::Resize,
			HistoryEvent::CameraCut, HistoryEvent::OriginRebase, HistoryEvent::MaterialEpoch})
		CHECK(hasHistoryEvent(all, e));
	CHECK(invalidatesTemporalHistory(all));
	// 只留通知位：两个都置时仍不失效。
	const HistoryEvents notesOnly = events(1u, kExtent, kExtent, kPos, kPos, kFwd, kFwd, kRadius,
		glm::dvec3{0.0}, glm::dvec3{7.0}, 1u, 2u);
	CHECK(notesOnly
		== (historyEventBit(HistoryEvent::OriginRebase) | historyEventBit(HistoryEvent::MaterialEpoch)));
	CHECK_FALSE(invalidatesTemporalHistory(notesOnly));
}

// ═══════════════════════════════════════════════════════════════════════════
// 速度场多消费者（V16）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("velocityConsumers：8 组组合 = 三来源并集；aa=off + SSGI 也自动开速度场（V16）") {
	CHECK(static_cast<VelocityConsumers>(VelocityConsumer::None) == 0u);
	for (int mask = 0; mask < 8; ++mask) {
		const bool fsr = (mask & 1) != 0;
		const bool denoise = (mask & 2) != 0;
		const bool ssgi = (mask & 4) != 0;
		VelocityConsumers want = 0u;
		if (fsr)
			want |= velocityConsumerBit(VelocityConsumer::Fsr);
		if (denoise)
			want |= velocityConsumerBit(VelocityConsumer::RtgiDenoise);
		if (ssgi)
			want |= velocityConsumerBit(VelocityConsumer::Ssgi);
		const VelocityConsumers got = velocityConsumers(fsr, denoise, ssgi);
		CHECK(got == want);
		// 派生式（`deriveVelocityField` 用的正是这一条）：非空 ⟺ 任一消费者在。
		CHECK((got != 0u) == (fsr || denoise || ssgi));
	}
	// V16 的正题：aa=off（fsr=false）但 SSGI 要时域 ⟹ velocity 必须开。
	CHECK(velocityConsumers(/*fsr=*/false, /*rtgiDenoise=*/false, /*ssgi=*/true) != 0u);
}

// ═══════════════════════════════════════════════════════════════════════════
// 世代快照：精确比较 + 基准同刻推进
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("HistoryGenerationEpoch：任一枚变 = 换代；基准推进后下一帧不再红（只红一帧）") {
	HistoryGenerationEpoch<4> baseline = historyGenerationEpoch(std::array<uint64_t, 4>{1, 2, 3, 4});
	CHECK_FALSE(historyGenerationAdvanced(baseline, std::array<uint64_t, 4>{1, 2, 3, 4}));
	// 第四枚变：换代。
	CHECK(historyGenerationAdvanced(baseline, std::array<uint64_t, 4>{1, 2, 3, 5}));
	// 同一组再读一次：基准已推进 ⟹ 不再换代（漏推进基准的实现会在这里红 = 每帧都丢历史）。
	CHECK_FALSE(historyGenerationAdvanced(baseline, std::array<uint64_t, 4>{1, 2, 3, 5}));
	// 回退也算变（generation 不是单调量，不能只判 >）。
	CHECK(historyGenerationAdvanced(baseline, std::array<uint64_t, 4>{1, 2, 3, 4}));
}

TEST_CASE("HistoryGenerationEpoch：顺序敏感 + 缺图读 0 也纳入判据") {
	HistoryGenerationEpoch<2> baseline = historyGenerationEpoch(std::array<uint64_t, 2>{1, 2});
	// 同样两枚值换了位置 = 不同世代（按名单逐位比，不是聚合量）。
	CHECK(historyGenerationAdvanced(baseline, std::array<uint64_t, 2>{2, 1}));
	// 缺图路径读成 0：0 → 非 0 是换代。
	HistoryGenerationEpoch<2> missing = historyGenerationEpoch(std::array<uint64_t, 2>{0, 0});
	CHECK(historyGenerationAdvanced(missing, std::array<uint64_t, 2>{7, 0}));
	CHECK_FALSE(historyGenerationAdvanced(missing, std::array<uint64_t, 2>{7, 0}));
	// N = 1 的形态（DI final 的单张历史）。
	HistoryGenerationEpoch<1> single = historyGenerationEpoch(std::array<uint64_t, 1>{9});
	CHECK(historyGenerationAdvanced(single, std::array<uint64_t, 1>{10}));
	CHECK_FALSE(historyGenerationAdvanced(single, std::array<uint64_t, 1>{10}));
}

// ═══════════════════════════════════════════════════════════════════════════
// 源树契约：事件位集真的接到各消费者（不是只定义了没人用）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("B2 接线源树契约：taaSystem 算一次事件，TAA/去噪/ReSTIR/DI/FSR 同源消费") {
	const std::string ecs = stripComments(readSource("frame/ecs/ecs_impl.cppm"));
	REQUIRE_MESSAGE(ecs.size() > 10000u, "读不到 ecs_impl.cppm（判据会在空串上恒真）");
	// 探测恰一处；两个派生视图都从同一份位集来（删掉任一条 = 消费者各算各的）。
	CHECK(countOf(ecs, "taa.historyEvents = historyEventsFor(") == 1u);
	CHECK(countOf(ecs, "!invalidatesTemporalHistory(taa.historyEvents)") == 2u);
	// A3c-4 第二刀：材质修订号读 SSOT ctx（缺位按 0）+ 帧尾推进（两处：传参/推进）。
	CHECK(countOf(ecs, "find<MaterialEpoch>()") == 1u);
	CHECK(countOf(ecs, "taa.prevMaterialEpoch") == 2u);
	// 生产者 SSOT：ctx 类型/唯一入口住 scene_context，装配层无条件 emplace 一次。
	const std::string sceneCtx = stripComments(readSource("base/model/scene_context.cppm"));
	REQUIRE_MESSAGE(sceneCtx.size() > 1000u, "读不到 scene_context.cppm");
	CHECK(countOf(sceneCtx, "struct MaterialEpoch") == 1u);
	CHECK(countOf(sceneCtx, "bumpMaterialEpoch(") == 2u);
	// 方案 A 拆分：`wireTuningContexts`（含 MaterialEpoch 的 emplace）已搬到
	// main_tuning_contexts.cppm（main_scene_world 贴 500 行红线拆出），生产点仍唯一一次。
	const std::string tuningCtx = stripComments(readSource("app/runtime/main_tuning_contexts.cppm"));
	REQUIRE_MESSAGE(tuningCtx.size() > 500u, "读不到 main_tuning_contexts.cppm");
	CHECK(countOf(tuningCtx, "emplace<MaterialEpoch>()") == 1u);
	const std::string world = stripComments(readSource("app/runtime/main_scene_world.cppm"));
	REQUIRE_MESSAGE(world.size() > 1000u, "读不到 main_scene_world.cppm");
	CHECK(countOf(world, "emplace<MaterialEpoch>()") == 0u);
	// 消费闭环：SceneDataService 经共享快照观测脉冲，时域消费者真正读取该观测位。
	const std::string sceneDataSrc = stripComments(readSource("scene/scene_runtime/scene_data.cppm"));
	REQUIRE_MESSAGE(sceneDataSrc.size() > 1000u, "读不到 scene_data.cppm");
	CHECK(countOf(sceneDataSrc, "historySnapshot.update(events)") == 1u);
	CHECK(countOf(sceneDataSrc, "historyEventSnapshot()") == 1u);
	const std::string denoiseImpl = stripComments(readSource("frame/gi/rtgi_denoise_impl.cppm"));
	REQUIRE_MESSAGE(denoiseImpl.size() > 1000u, "读不到 rtgi_denoise_impl.cppm");
	CHECK(countOf(denoiseImpl, "historyEventSnapshot().materialEpochThisFrame") == 1u);
	// 真实生产者接线：hot 镜像（water.* 值变才 bump）与参数页（材质 6 枚 + 水面颜色）。
	const std::string mirror = stripComments(readSource("base/config/scene_param_mirror.cppm"));
	REQUIRE_MESSAGE(mirror.size() > 1000u, "读不到 scene_param_mirror.cppm");
	CHECK(countOf(mirror, "bumpMaterialEpoch(materialEpoch)") == 1u);
	const std::string pages = stripComments(readSource("frame/debug/param_pages_impl.cppm"));
	REQUIRE_MESSAGE(pages.size() > 1000u, "读不到 param_pages_impl.cppm");
	CHECK(countOf(pages, "bumpMaterialEpoch(rg)") >= 7u);
	const std::string wiring = stripComments(readSource("app/runtime/main_wiring.cppm"));
	REQUIRE_MESSAGE(wiring.size() > 1000u, "读不到 main_wiring.cppm");
	CHECK(countOf(wiring, "find<MaterialEpoch>()") == 2u);

	const std::string tail = stripComments(readSource("scene/scene_runtime/render_list_scene_tail.cppm"));
	REQUIRE_MESSAGE(tail.size() > 1000u, "读不到 render_list_scene_tail.cppm");
	CHECK(countOf(tail, "out.historyEvents = taa.historyEvents;") == 1u);

	const std::string passrec = stripComments(readSource("frame/renderer/vkrenderer_passrec.cppm"));
	REQUIRE_MESSAGE(passrec.size() > 1000u, "读不到 vkrenderer_passrec.cppm");
	CHECK(countOf(passrec, "setHistoryEvents(list.historyEvents)") == 1u);

	// GPU 帧消费者：每个都要经 invalidatesTemporalHistory 判事件。
	const std::pair<std::string_view, size_t> consumers[] = {
		{"frame/gi/rtgi_restir_impl.cppm", 1u},
		{"frame/gi/rtgi_di_impl.cppm", 2u},  // temporal + final
		{"frame/gi/rtgi_denoise_impl.cppm", 1u},
		{"frame/passes/ssgi_temporal_body.cppm", 1u},
	};
	for (const auto& [file, expected] : consumers) {
		const std::string src = stripComments(readSource(file));
		REQUIRE_MESSAGE(src.size() > 1000u, "读不到 " << file);
		CHECK_MESSAGE(countOf(src, "invalidatesTemporalHistory(sceneData.historyEvents())")
				== expected,
			file << " 的事件判据处数不对（少 = 某个消费者还在各算各的）");
		CHECK_MESSAGE(countOf(src, "historyGenerationAdvanced(") >= 1u,
			file << " 没用共享的世代快照（第二份换代判据实现）");
	}
	// 阶段 1：FSR 的失效判据随节点体从 vkrenderer_offgraph 迁到 fsr_body（唯一消费者）。
	const std::string fsrBody = stripComments(readSource("frame/upscale/fsr_body.cppm"));
	REQUIRE_MESSAGE(fsrBody.size() > 1000u, "读不到 fsr_body.cppm");
	CHECK(countOf(fsrBody, "invalidatesTemporalHistory(historyEvents)") == 1u);

	// velocity 派生：唯一算式 = velocityConsumers(...)；旧 `aa || denoise` 字面式不许回来。
	const std::string cfg = stripComments(readSource("base/config/runtime_config_impl.cppm"));
	REQUIRE_MESSAGE(cfg.size() > 1000u, "读不到 runtime_config_impl.cppm");
	CHECK(countOf(cfg, "velocityConsumers(cfg.aaWantsFsr(), cfg.rtgiDenoiseShape,") == 1u);
	CHECK(countOf(cfg, "cfg.velocityField = cfg.aaWantsFsr() || cfg.rtgiDenoiseShape") == 0u);
	// object_motion 刻意仍只跟 aaWantsFsr（不吃 velocityField）：
	CHECK(countOf(cfg, "cfg.velocityObjectMotion = cfg.aaWantsFsr();") == 1u);
}

}  // namespace Knodax
