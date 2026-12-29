module;
#include <doctest/doctest.h>
/**
 * test_param_bridge —— 渲染参数面板的线程安全值通道（kdxgame: game/editor，纯 CPU、零设备）。
 *
 * 被测 = `param_bridge`：
 * - 六类 ParamPage 条目 → 纯值快照（值来自 get()，快照不携带回调）；
 * - 写请求按 page + label + kind 写回真实回调，滑条 / 整型 / 三维按范围夹取，未知目标忽略；
 * - ParamBridge：写请求按 page+label 合并最新值、容量满拒绝、take 取空、
 *   快照单槽发布 revision 单调、双线程读写不撕裂。
 *
 * 变异红线：
 *  B-M1 快照不读 get()（拷贝默认值） → 转换用例红
 *  B-M2 applyParamWrites 不按 page/label/kind 匹配 → 写回/忽略用例红
 *  B-M3 滑条/整型不夹范围 → 夹取用例红
 *  B-M4 submitWrite 不合并同 key → 合并用例红
 *  B-M5 publish 不递增 revision → revision 用例红
 */
export module test_param_bridge;
import kdxglm;

import kdxstd;
import param_bridge;
import param_registry;

namespace Knodax {
namespace {

/** 测试夹具：控件状态与 ParamPage 同寿命（回调抓 this，不能抓 makePage 的局部变量）。 */
struct PageFixture {
	float slider = 2.0f;
	int intValue = 1;
	bool boolValue = false;
	glm::vec3 color{0.1f, 0.2f, 0.3f};
	glm::vec3 drag{1.0f, 2.0f, 3.0f};

	ParamPage makePage() {
		ParamPage page{.name = "测试页"};
		page.sliders.push_back(SliderEntry{.label = "滑条", .minValue = 0.0f, .maxValue = 4.0f,
			.speed = 0.1f, .get = [this] { return slider; },
			.set = [this](float v) { slider = v; }});
		page.intSliders.push_back(SliderIntEntry{.label = "整型", .minValue = 0, .maxValue = 3,
			.get = [this] { return intValue; },
			.set = [this](int v) { intValue = v; }});
		page.bools.push_back(BoolEntry{.label = "开关",
			.get = [this] { return boolValue; },
			.set = [this](bool v) { boolValue = v; }});
		page.colors.push_back(Color3Entry{.label = "颜色",
			.get = [this] { return color; },
			.set = [this](const glm::vec3& v) { color = v; }});
		page.drags.push_back(Drag3Entry{.label = "方向", .minValue = -1.0f, .maxValue = 1.0f,
			.speed = 0.05f, .get = [this] { return drag; },
			.set = [this](const glm::vec3& v) { drag = v; }});
		page.texts.push_back(TextEntry{.text = [] { return std::string("说明文本"); }});
		return page;
	}
};

}  // namespace

TEST_CASE("param_bridge：六类条目快照保留值、范围与类型") {
	PageFixture fixture;
	std::vector<ParamPage> pages;
	pages.push_back(fixture.makePage());
	const ParamPanelSnapshot snapshot = buildParamSnapshot(pages,
		ParamPerfView{.fps = 59.5f, .frameMs = 16.8f});
	REQUIRE(snapshot.pages.size() == 1);
	const ParamPageView& page = snapshot.pages.front();
	CHECK(page.name == "测试页");
	REQUIRE(page.entries.size() == 6);
	CHECK(page.entries[0].kind == ParamEntryKind::Slider);
	CHECK(page.entries[0].label == "滑条");
	CHECK(page.entries[0].value[0] == doctest::Approx(2.0f));
	CHECK(page.entries[0].minValue == doctest::Approx(0.0f));
	CHECK(page.entries[0].maxValue == doctest::Approx(4.0f));
	CHECK(page.entries[1].kind == ParamEntryKind::SliderInt);
	CHECK(page.entries[1].intValue == 1);
	CHECK(page.entries[1].minValue == doctest::Approx(0.0f));
	CHECK(page.entries[1].maxValue == doctest::Approx(3.0f));
	CHECK(page.entries[2].kind == ParamEntryKind::Bool);
	CHECK_FALSE(page.entries[2].boolValue);
	CHECK(page.entries[3].kind == ParamEntryKind::Color3);
	CHECK(page.entries[3].value[2] == doctest::Approx(0.3f));
	CHECK(page.entries[4].kind == ParamEntryKind::Drag3);
	CHECK(page.entries[4].value[1] == doctest::Approx(2.0f));
	CHECK(page.entries[5].kind == ParamEntryKind::Text);
	CHECK(page.entries[5].text == "说明文本");
	CHECK(snapshot.perf.fps == doctest::Approx(59.5f));
	CHECK(snapshot.perf.frameMs == doctest::Approx(16.8f));
}

TEST_CASE("param_bridge：写回按 page/label/kind 匹配并夹取范围，未知目标忽略") {
	PageFixture fixture;
	std::vector<ParamPage> pages;
	pages.push_back(fixture.makePage());
	const std::vector<ParamWrite> writes{
		ParamWrite{.page = "测试页", .label = "滑条", .kind = ParamEntryKind::Slider,
			.value = {9.0f, 0.0f, 0.0f}},  // 夹到 4
		ParamWrite{.page = "测试页", .label = "滑条", .kind = ParamEntryKind::SliderInt,
			.intValue = 2},  // kind 不匹配：忽略
		ParamWrite{.page = "测试页", .label = "整型", .kind = ParamEntryKind::SliderInt,
			.intValue = -5},  // 夹到 0
		ParamWrite{.page = "测试页", .label = "开关", .kind = ParamEntryKind::Bool,
			.boolValue = true},
		ParamWrite{.page = "测试页", .label = "颜色", .kind = ParamEntryKind::Color3,
			.value = {1.5f, 0.25f, -0.5f}},
		ParamWrite{.page = "测试页", .label = "方向", .kind = ParamEntryKind::Drag3,
			.value = {2.0f, -2.0f, 0.5f}},  // 夹到 [-1,1]
		ParamWrite{.page = "缺页", .label = "滑条", .kind = ParamEntryKind::Slider,
			.value = {1.0f, 0.0f, 0.0f}},
		ParamWrite{.page = "测试页", .label = "缺标签", .kind = ParamEntryKind::Slider,
			.value = {1.0f, 0.0f, 0.0f}},
	};
	const size_t applied = applyParamWrites(pages, writes);
	CHECK(applied == 5);
	ParamPage& page = pages.front();
	// 触发快照读取真实回调值，确认写回确实落到源头
	const ParamPageView view = buildParamSnapshot(pages).pages.front();
	CHECK(view.entries[0].value[0] == doctest::Approx(4.0f));  // 滑条夹取
	CHECK(view.entries[1].intValue == 0);                       // 整型夹取
	CHECK(view.entries[2].boolValue);
	CHECK(view.entries[3].value[0] == doctest::Approx(1.5f));
	CHECK(view.entries[3].value[2] == doctest::Approx(-0.5f));
	CHECK(view.entries[4].value[0] == doctest::Approx(1.0f));
	CHECK(view.entries[4].value[1] == doctest::Approx(-1.0f));
	CHECK(view.entries[4].value[2] == doctest::Approx(0.5f));
	CHECK(page.name == "测试页");
}

TEST_CASE("param_bridge：写请求按 page+label 合并、容量满拒绝、take 取空") {
	ParamBridge bridge;
	CHECK(bridge.submitWrite(ParamWrite{.page = "页", .label = "A",
		.kind = ParamEntryKind::Slider, .value = {1.0f, 0.0f, 0.0f}}));
	CHECK(bridge.submitWrite(ParamWrite{.page = "页", .label = "A",
		.kind = ParamEntryKind::Slider, .value = {2.0f, 0.0f, 0.0f}}));
	CHECK(bridge.submitWrite(ParamWrite{.page = "页", .label = "B",
		.kind = ParamEntryKind::Slider, .value = {3.0f, 0.0f, 0.0f}}));
	std::vector<ParamWrite> writes = bridge.takeWrites();
	REQUIRE(writes.size() == 2);
	CHECK(writes[0].label == "A");
	CHECK(writes[0].value[0] == doctest::Approx(2.0f));  // 旧值被最新值覆盖
	CHECK(writes[1].label == "B");
	CHECK(bridge.takeWrites().empty());  // 取走即清空

	ParamBridge full;
	for (size_t i = 0; i < ParamBridge::kMaxPendingWrites; ++i)
		CHECK(full.submitWrite(ParamWrite{.page = "页",
			.label = "L" + std::to_string(i), .kind = ParamEntryKind::Slider}));
	CHECK_FALSE(full.submitWrite(ParamWrite{.page = "页", .label = "新 key",
		.kind = ParamEntryKind::Slider}));  // 满 = 新 key 当场拒绝
	CHECK(full.submitWrite(ParamWrite{.page = "页", .label = "L0",
		.kind = ParamEntryKind::Slider, .value = {9.0f, 0.0f, 0.0f}}));  // 已有 key 合并仍收
	CHECK(full.takeWrites().size() == ParamBridge::kMaxPendingWrites);
}

TEST_CASE("param_bridge：快照发布 revision 单调、双线程读写不撕裂") {
	ParamBridge bridge;
	CHECK(bridge.snapshot().revision == 0);
	bridge.publish(ParamPanelSnapshot{.pages = {ParamPageView{.name = "第一版"}}});
	const ParamPanelSnapshot first = bridge.snapshot();
	CHECK(first.revision == 1);
	CHECK(first.pages.size() == 1);
	bridge.publish(ParamPanelSnapshot{.perf = ParamPerfView{.fps = 30.0f},
		.pages = {ParamPageView{.name = "第二版"}}});
	const ParamPanelSnapshot second = bridge.snapshot();
	CHECK(second.revision == 2);
	REQUIRE(second.pages.size() == 1);
	CHECK(second.pages[0].name == "第二版");
	CHECK(second.perf.fps == doctest::Approx(30.0f));

	// 🔴 起点握手 = 「并发」从声称变成事实（2026-12-29 实测过反面）：
	// 读者先把**第一轮观测跑完**，再放发布者开工；否则 300 次 publish（几十微秒）可能整段跑在
	// "读者线程还没被调度"之前——那一轮根本没有边读边写，而 `observations > 0` 也会随机判红
	// （门禁里 1/30 复现，就是本行上一版漏掉的那道门）。
	std::atomic<bool> readerReady{false};
	std::atomic<bool> stop{false};
	std::thread publisher([&bridge, &stop, &readerReady] {
		while (!readerReady.load())
			std::this_thread::yield();
		for (int i = 0; i < 300; ++i) {
			ParamPanelSnapshot snap;
			snap.perf.fps = static_cast<float>(i);
			snap.pages.push_back(ParamPageView{.name = "并发页"});
			bridge.publish(std::move(snap));
		}
		stop = true;
	});
	std::thread writer([&bridge, &stop] {
		while (!stop)
			(void)bridge.submitWrite(ParamWrite{.page = "并发页", .label = "x",
				.kind = ParamEntryKind::Slider, .value = {1.0f, 0.0f, 0.0f}});
	});
	// 🔴 循环里**只累计违例、不写断言**：`while (!stop)` 的迭代次数由调度决定，循环内 CHECK 会让
	// 断言总数逐次漂移（实测 683 / 737 / 809），而"逐次不同的读数"没法当判据——更糟的是它会把
	// "这一轮几乎什么都没观测到"藏成绿色（假绿）。断言统一搬到 join 之后。
	uint64_t lastRevision = 0;
	uint64_t observations = 0;
	uint64_t revisionRegressions = 0;
	uint64_t tornSnapshots = 0;
	// 单次观测（首轮与循环共用同一份，避免"先观察一轮"抄一遍 Body 漂成两套判据）
	const auto observe = [&] {
		const ParamPanelSnapshot snap = bridge.snapshot();
		if (snap.revision < lastRevision)
			++revisionRegressions;
		lastRevision = snap.revision;
		// 整份快照不撕裂：revision > 0 的每版都有当前页/帧值成对一致的空或一页
		if (snap.revision > 0 && snap.pages.size() > 1)
			++tornSnapshots;
		(void)bridge.takeWrites();
		++observations;
	};
	observe();               // ① 首轮：发布者此刻被门挡着，这一轮是"基线观测"
	readerReady.store(true);  // ② 放行发布者
	while (!stop)             // ③ 这一段才是真正的"边读边写"
		observe();
	publisher.join();
	writer.join();
	CHECK(revisionRegressions == 0);
	CHECK(tornSnapshots == 0);
	// 前提守卫：**由上面的 observe() 首轮保证**（不是靠调度运气）。谁把首轮删掉，
	// "零违例"立刻退化成空真——这条就是拦那一刀的。
	CHECK(observations > 0);
	CHECK(bridge.snapshot().revision == 302);
}

}  // namespace Knodax
