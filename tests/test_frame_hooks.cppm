module;
#include <doctest/doctest.h>
#include <initializer_list>  // 必须：modules 下 std::initializer_list 不从 import kdxstd 带进来

/**
 * test_frame_hooks —— 帧槽顺序契约（被测 = `kdx/base/input/frame_hooks.cppm`）。
 *
 * ## 这个文件守的是哪条承重顺序
 *
 * 物理的两个 system 各有一个**不能换**的位置：
 * - 输入翻译必须在 `cameraSystem` **之前** —— `eventSystem` 在帧首产出本帧快照/动作，
 *   物理 preCamera 与相机都只读同一份动作；顺序错了物理会读到上一帧的残留，
 *   排在它后面就永远读不到本帧按键（机制 → `physics_scene.cppm` 文件头）；
 * - 步进必须在 `cameraSystem` **之后** —— 投球方向要用**本帧**相机姿态，排在它前面用的是一帧前的相机。
 *
 * 阶段 2 之后这两个位置由**通用槽**表达（`FrameHooks::preCamera` / `postCamera`），帧循环按
 * `framePhaseOrder` 返回的序列生成 system 表。于是「谁在相机前、谁在相机后」这件事的全部实现
 * 就剩这个函数返回的向量顺序 —— 它**没有任何画面判据**（顺序错了物理照样跑、截图照样绿），
 * 只有本文件能红。这就是它进门禁的理由。
 *
 * ## 判据形态（为什么不是"查包含"）
 *
 * 四种槽组合（无槽 / 只 pre / 只 post / 两槽）各钉**一条完整序列**：长度逐项 + 每个下标的值，
 * 逐项比较。「序列里含 postCamera」这种写法挡不住把 postCamera 挪到 camera 之前——而那一改
 * 正是本文件存在的理由。另外三条独立陈述：`camera` 在四种组合里**恰好出现一次**（插两次 =
 * 输入队列被清两遍）、只给一个槽时**另一个可选相不许出现**（反向半边，两半各一条）、两槽时
 * `preCamera` 的下标 < `camera` < `postCamera`（把承重要求直接写成不等式，不依赖逐位序列）。
 *
 * ## 期望值出处（独立于被测实现）
 * 帧内数据流是**引擎事实**，出处 = 阶段 2 之前 `ecs_impl.cppm` 手写的 system 表原文（同一条
 * `physics_input → camera → physics → animation → bounds → projection → taa → renderlist`）
 * 与 `docs/物理模块化_plan.md` §4 第 2 段「顺序与现在逐字一致」这条验收。不是抄 `framePhaseOrder`
 * 的函数体——抄它就等于让实现自己给自己出题。
 *
 * ## 变异红线声明（改在源码哪一行，照抄即可重放）
 *   Ⓐ `framePhaseOrder` 里把 `preCamera` 那次 push 挪到 `camera` **之后** → 「两槽」的逐位序列
 *      那条红 + 「下标不等式」那条红 + 「只给 pre 时 postCamera 不许出现」不受影响（半边各有主）
 *   Ⓑ 同处把 `postCamera` 的 push 挪到 `camera` **之前** → 「两槽」与「下标不等式」红
 *      ⚠ Ⓐ/Ⓑ 是**对称判据的两半**：只写其中一条变异，另一条漂了没人红
 *   Ⓒ `framePhaseOrder(true, true)` 里删掉可选相的 push（无条件只返回六相）→ 「只 pre」「只 post」
 *      「两槽」三条全红
 *   ⓓ `FrameHooks::hasPreCamera()` 的 `&& static_cast<bool>(preCamera->fn)` 摘掉 → 「槽填了但动作
 *      是空的 = 视同没填」那条红（这条判据本体在 kdxbase，`ecs_impl` 调的就是它，不是测试副本）
 *   ⓔ `ensureFrameHooks` 的 `find` 早退删掉（改成无条件 `emplace`）→ 「第二次取不覆盖已填的槽」
 *      那条红（entt context 对同类型重复 emplace 会当场 assert，同样红，只是红法不同）
 *   ⓕ `hasPreCamera()` / `hasPostCamera()` 的返回**互换** → 两条 hasXxx 用例各红一条
 *   Ⓖ `framePhaseOrder` 里把 `preRenderList` 的 push 挪到 `renderlist` **之后** → 「第三槽」的
 *      逐位序列与 `preRenderList < renderlist` 不等式红；它守的是 P3-c 点光**同帧**可见性
 *      （时间轴晚一步 ⟹ 本帧 light_flash 进不了本帧灯表）
 */
export module test_frame_hooks;
import kdxentt;

import kdxstd;
import frame_time;   // FrameTime（postCamera 钩子新签名）
import frame_hooks;

namespace Knodax {
namespace {

/** 相位 → 标签（**只用于让失败消息可读**；所有判据都比较 `FramePhase` 值本身，
 *  所以这张表写错不会让任何用例变绿，只会让报错的话说不清。它自己的判据见
 *  「phaseName 自证」那条用例：八个枚举值各钉一次拼写。 */
const char* phaseName(FramePhase phase) {
	switch (phase) {
	case FramePhase::preCamera:
		return "preCamera";
	case FramePhase::camera:
		return "camera";
	case FramePhase::postCamera:
		return "postCamera";
	case FramePhase::animation:
		return "animation";
	case FramePhase::bounds:
		return "bounds";
	case FramePhase::projection:
		return "projection";
	case FramePhase::taa:
		return "taa";
	case FramePhase::preRenderList:
		return "preRenderList";
	case FramePhase::renderlist:
		return "renderlist";
	}
	return "<未知相位>";
}

/** 逐项比较（长度 + 每个下标），不查"包含"。 */
void checkOrder(std::string_view caseName, const std::vector<FramePhase>& got,
	std::initializer_list<FramePhase> want) {
	const std::vector<FramePhase> expected(want);
	CHECK_MESSAGE(got.size() == expected.size(),
		caseName << ": 相位条数应为 " << expected.size() << "，实得 " << got.size());
	const std::size_t both = got.size() < expected.size() ? got.size() : expected.size();
	for (std::size_t i = 0; i < both; ++i) {
		CHECK_MESSAGE(got[i] == expected[i],
			caseName << ": 第 " << i << " 相应为 " << phaseName(expected[i])
				<< "，实得 " << phaseName(got[i]));
	}
}

/** 数某个相位出现了几次（"恰好一次"与"一次都不许"两条判据共用；不引 <algorithm> 的 count）。 */
std::size_t countPhase(const std::vector<FramePhase>& phases, FramePhase phase) {
	std::size_t hits = 0;
	for (const auto& one : phases) {
		if (one == phase)
			++hits;
	}
	return hits;
}

/** 相位首次出现的下标；不存在返回 size_t 最大值（不等式那条用例自己会因此红）。 */
std::size_t indexOf(const std::vector<FramePhase>& phases, FramePhase phase) {
	for (std::size_t i = 0; i < phases.size(); ++i) {
		if (phases[i] == phase)
			return i;
	}
	return std::string_view::npos;
}

/* 帧槽动作桩：只记「我被调过几次 + 最后一次步号/步数」，不碰 registry（本文件零设备零场景）。 */
int preCalls = 0;
int postCalls = 0;
uint64_t lastStepIndex = 0u;
uint32_t lastStepsThisFrame = 0u;
void touchPre(entt::registry&) { ++preCalls; }
void touchPost(entt::registry&, const FrameTime& ft) {
	++postCalls;
	lastStepIndex = ft.stepIndex;
	lastStepsThisFrame = ft.stepsThisFrame;
}
/** 动作可调用性用例里的"非空动作"（内容无所谓，`static_cast<bool>(fn)` 只问存不存在）。 */

}  // namespace

TEST_CASE("framePhaseOrder 无槽：六相逐位 = 出厂帧序（没有可选相混进来）") {
	checkOrder("无槽", framePhaseOrder(false, false), {
		FramePhase::camera, FramePhase::animation, FramePhase::bounds,
		FramePhase::projection, FramePhase::taa, FramePhase::renderlist});
}

TEST_CASE("framePhaseOrder 只 pre：preCamera 抢在 camera 之前，postCamera 一次都不许出现") {
	const auto got = framePhaseOrder(true, false);
	checkOrder("只 pre", got, {
		FramePhase::preCamera, FramePhase::camera, FramePhase::animation, FramePhase::bounds,
		FramePhase::projection, FramePhase::taa, FramePhase::renderlist});
	// 🔴 反向半边：只有 pre 槽在场时，post 相**不许**出现（出现了 = 帧循环会去调一个没填的槽）
	CHECK_MESSAGE(countPhase(got, FramePhase::postCamera) == 0u,
		"没填 postCamera 却出现了 postCamera 相位");
}

TEST_CASE("framePhaseOrder 只 post：postCamera 紧跟 camera 之后，preCamera 一次都不许出现") {
	const auto got = framePhaseOrder(false, true);
	checkOrder("只 post", got, {
		FramePhase::camera, FramePhase::postCamera, FramePhase::animation, FramePhase::bounds,
		FramePhase::projection, FramePhase::taa, FramePhase::renderlist});
	// 🔴 上一条的另一半（对称判据）：反过来不许出现 pre 相
	CHECK_MESSAGE(countPhase(got, FramePhase::preCamera) == 0u,
		"没填 preCamera 却出现了 preCamera 相位");
}

TEST_CASE("framePhaseOrder 两槽：八相逐位 = 出厂帧序，且 preCamera < camera < postCamera") {
	const auto got = framePhaseOrder(true, true);
	checkOrder("两槽", got, {
		FramePhase::preCamera, FramePhase::camera, FramePhase::postCamera,
		FramePhase::animation, FramePhase::bounds, FramePhase::projection,
		FramePhase::taa, FramePhase::renderlist});
	// 🔴 承重顺序的第二种写法（不等式）：与逐位序列**各自独立**成立，
	//   它把「物理输入必须在相机前、物理步进必须在相机后」这句人话直接钉成断言。
	const std::size_t pre = indexOf(got, FramePhase::preCamera);
	const std::size_t cam = indexOf(got, FramePhase::camera);
	const std::size_t post = indexOf(got, FramePhase::postCamera);
	CHECK_MESSAGE(pre < cam, "preCamera 没排在 camera 之前 —— 相机清完输入队列才翻译按键 = 按键丢一帧");
	CHECK_MESSAGE(cam < post, "postCamera 没排在 camera 之后 —— 步进用的是上一帧的相机姿态");
}

TEST_CASE("framePhaseOrder 四种槽组合里 camera 恰好出现一次") {
	const std::pair<bool, bool> combos[] = {{false, false}, {true, false}, {false, true}, {true, true}};
	constexpr std::size_t comboCount = sizeof(combos) / sizeof(combos[0]);
	REQUIRE(comboCount == 4u);  // 组合表自己不许空/缺（空表会让下面整段恒真 = 假绿）
	for (const auto& [hasPre, hasPost] : combos) {
		const auto got = framePhaseOrder(hasPre, hasPost);
		CHECK_MESSAGE(countPhase(got, FramePhase::camera) == 1u,
			"camera 相出现 " << countPhase(got, FramePhase::camera)
			<< " 次（pre=" << hasPre << " post=" << hasPost << "）");
		// 六相恒在：任何槽组合都不许把必选相弄丢
		for (const auto& must : {FramePhase::animation, FramePhase::bounds,
				FramePhase::projection, FramePhase::taa, FramePhase::renderlist}) {
			CHECK_MESSAGE(countPhase(got, must) == 1u,
				"必选相 " << phaseName(must) << " 不在帧序里（pre=" << hasPre
				<< " post=" << hasPost << "）");
		}
	}
}

TEST_CASE("FrameHooks 槽可用性：未填 / 填了但动作是空的 = 两种都不算有活") {
	FrameHooks empty{};
	CHECK_MESSAGE(!empty.hasPreCamera(), "空容器必须两个槽都判「没活」（否则旧场景会被插两条打空拳的 system）");
	CHECK_MESSAGE(!empty.hasPostCamera(), "空容器必须两个槽都判「没活」（post 半边）");

	// 反向半边：槽**填了**但 fn 是空的（装配漏一步的形态）也必须判「没活」
	FrameHooks hollow{};
	hollow.preCamera = PreCameraHook{.name = "physics_input", .fn = nullptr};
	hollow.postCamera = PostCameraHook{.name = "physics", .fn = nullptr};
	CHECK_MESSAGE(!hollow.hasPreCamera(),
		"preCamera 填了空动作却判「有活」⟹ 帧循环会调一个 std::bad_function_call");
	CHECK_MESSAGE(!hollow.hasPostCamera(),
		"postCamera 填了空动作却判「有活」⟹ 同上（两半各一条，别只验一边）");

	FrameHooks live{};
	live.preCamera = PreCameraHook{.name = "physics_input", .fn = &touchPre};
	CHECK(live.hasPreCamera());
	CHECK_MESSAGE(!live.hasPostCamera(), "只填 pre 时 postCamera 必须判「没活」");
	live.postCamera = PostCameraHook{.name = "physics", .fn = &touchPost};
	CHECK(live.hasPostCamera());
}

TEST_CASE("ensureFrameHooks 幂等：同一 registry 两次取到同一对象，第二次不覆盖已填的槽") {
	preCalls = postCalls = 0;
	entt::registry rg;
	// 阳性锚点先回读自证：取之前 ctx 里**没有** FrameHooks（否则"首次 emplace"那半边从没跑到）
	CHECK(rg.ctx().find<FrameHooks>() == nullptr);
	auto& first = ensureFrameHooks(rg);
	first.preCamera = PreCameraHook{.name = "physics_input", .fn = &touchPre};
	auto& second = ensureFrameHooks(rg);
	CHECK_MESSAGE(&first == &second,
		"两次 ensureFrameHooks 拿到不同对象 ⟹ 后填的模块会把先填的槽整个换掉");
	CHECK_MESSAGE(second.preCamera.has_value(),
		"第二次取的时候 preCamera 槽没了 —— 无条件 emplace 的签名（变异红线 ⓔ）");
	REQUIRE(second.preCamera.has_value());
	second.postCamera = PostCameraHook{.name = "physics", .fn = &touchPost};
	// 两个模块各填各的槽之后，两份动作都在（多个填写方互不覆盖的实际后果）
	CHECK(second.hasPreCamera());
	CHECK(second.hasPostCamera());
	// 槽里的动作真能调，且步号/步数原样透传（postCamera 的 FrameTime 不是摆设）
	second.preCamera->fn(rg);
	const FrameTime ft{.frameId = 7u, .dtSeconds = 0.016f, .stepIndex = 11u,
		.stepsThisFrame = 2u, .droppedThisFrame = 0u};
	second.postCamera->fn(rg, ft);
	CHECK(preCalls == 1);
	CHECK(postCalls == 1);
	CHECK(lastStepIndex == 11u);
	CHECK(lastStepsThisFrame == 2u);
}

TEST_CASE("ensureFrameHooks 按 registry 隔离：两个 registry 各自一份容器") {
	entt::registry a;
	entt::registry b;
	auto& ra = ensureFrameHooks(a);
	auto& rb = ensureFrameHooks(b);
	CHECK(&ra != &rb);
	ra.preCamera = PreCameraHook{.name = "physics_input", .fn = &touchPre};
	CHECK_MESSAGE(!rb.hasPreCamera(), "另一个 registry 不该看见这份槽内容");
}

TEST_CASE("phaseName 自证：九个相位标签各钉一次拼写（判据消息的可读性也有判据）") {
	// 这张表只进失败消息，不参与比较；钉它是为了让"读得出报错"这件事不漂。
	CHECK(std::string_view(phaseName(FramePhase::preCamera)) == "preCamera");
	CHECK(std::string_view(phaseName(FramePhase::camera)) == "camera");
	CHECK(std::string_view(phaseName(FramePhase::postCamera)) == "postCamera");
	CHECK(std::string_view(phaseName(FramePhase::animation)) == "animation");
	CHECK(std::string_view(phaseName(FramePhase::bounds)) == "bounds");
	CHECK(std::string_view(phaseName(FramePhase::projection)) == "projection");
	CHECK(std::string_view(phaseName(FramePhase::taa)) == "taa");
	CHECK(std::string_view(phaseName(FramePhase::preRenderList)) == "preRenderList");
	CHECK(std::string_view(phaseName(FramePhase::renderlist)) == "renderlist");
}

TEST_CASE("framePhaseOrder 第三槽：preRenderList 只排在 taa 与 renderlist 之间、缺省不出现") {
	// 缺省两参调用 = 旧行为（第三相不出现）⟹ 既有场景零变化。
	CHECK_MESSAGE(countPhase(framePhaseOrder(true, true), FramePhase::preRenderList) == 0u,
		"没填 preRenderList 槽却出现了该相位");
	const auto got = framePhaseOrder(true, true, true);
	checkOrder("三槽", got, {
		FramePhase::preCamera, FramePhase::camera, FramePhase::postCamera,
		FramePhase::animation, FramePhase::bounds, FramePhase::projection,
		FramePhase::taa, FramePhase::preRenderList, FramePhase::renderlist});
	// 🔴 承重顺序：它必须在 renderlist 之前（VFX 时间轴本帧产生的 light_flash 要同帧进
	//    灯表 → fillLightData）；排在 renderlist 之后 = 点光晚一帧（P3-c 验收就在这里）。
	CHECK_MESSAGE(indexOf(got, FramePhase::preRenderList) < indexOf(got, FramePhase::renderlist),
		"preRenderList 没排在 renderlist 之前 —— 本帧 light_flash 进不了本帧灯表（点光晚一帧）");
	// 另一半：RenderOrigin 由 projection 产出，preRenderList 不许跑到它前面（会读到上一帧原点）。
	CHECK_MESSAGE(indexOf(got, FramePhase::projection) < indexOf(got, FramePhase::preRenderList),
		"preRenderList 跑到了 projection 之前 —— 时间轴读的是上一帧渲染原点");
}

}  // namespace Knodax
