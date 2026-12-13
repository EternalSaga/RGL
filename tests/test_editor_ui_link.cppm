module;
#include <doctest/doctest.h>
export module test_editor_ui_link;

/**
 * wx 外壳 ↔ 引擎线程命令面（被测 = rgl/game/mesh_editor/editor_ui_link.cppm，纯 CPU）。
 *
 * 变异红线：
 *  M1  undoRequest 改成普通 uint32_t（非原子）      → 并发计数不丢步用例红/UB
 *  M2  tool 改成普通枚举（水平量非原子）             → 并发写后读到的值不在枚举集内
 *  M3  setStatus/statusLine 去掉 mutex               → 双线程覆盖测试出现撕裂（概率性，见说明）
 *  M4  assetList 返回内部引用而非副本                → 「后续 setAssetList 不改已取出的视图」红
 *  M5  dragGuide 返回内部引用而非副本                → 「内部清空不影响已取出的视图」红
 */

import rlstd;
import editor_ui_link;

namespace RGL {

TEST_CASE("editor_ui_link：计数信号并发自增不丢步（原子量）") {
	EditorUiLink link;
	constexpr int kThreads = 4;
	constexpr int kIncrements = 2000;
	std::vector<std::jthread> workers;
	workers.reserve(kThreads);
	for (int t = 0; t < kThreads; ++t) {
		workers.emplace_back([&link] {
			for (int i = 0; i < kIncrements; ++i) {
				++link.undoRequest;
				++link.rotateRequest;
			}
		});
	}
	workers.clear();  // jthread 析构 = join
	CHECK(link.undoRequest.load() == static_cast<uint32_t>(kThreads * kIncrements));
	CHECK(link.rotateRequest.load() == static_cast<uint32_t>(kThreads * kIncrements));
	CHECK(link.redoRequest.load() == 0u);
}

TEST_CASE("editor_ui_link：水平量 last-write-wins，状态行覆盖不拼接") {
	EditorUiLink link;
	link.tool = EditorTool::Place;
	CHECK(link.tool.load() == EditorTool::Place);
	link.tool = EditorTool::Select;
	CHECK(link.tool.load() == EditorTool::Select);
	link.selectedPlacement = 12;
	CHECK(link.selectedPlacement.load() == 12);
	link.selectedPlacement = -1;
	CHECK(link.selectedPlacement.load() == -1);
	CHECK(link.statusLine().empty());
	link.setStatus("first");
	link.setStatus("second");
	CHECK(link.statusLine() == "second");
	link.setStatus("");
	CHECK(link.statusLine().empty());
}

TEST_CASE("editor_ui_link：并发写状态行不撕裂（长度与内容始终是某一次完整写入）") {
	EditorUiLink link;
	const std::string a(64, 'a');
	const std::string b(128, 'b');
	std::jthread writer([&link, &a, &b] {
		for (int i = 0; i < 5000; ++i)
			link.setStatus(i % 2 == 0 ? a : b);
	});
	bool torn = false;
	for (int i = 0; i < 5000; ++i) {
		const std::string seen = link.statusLine();
		if (!seen.empty() && seen != a && seen != b)
			torn = true;
	}
	writer.join();
	CHECK_FALSE(torn);
}

TEST_CASE("editor_ui_link：资产表发布一次、副本读不受后续写入影响") {
	EditorUiLink link;
	CHECK(link.assetList().empty());
	link.setAssetList({
		EditorAssetEntry{.asset = 1, .label = "proto", .widthM = 2.2, .depthM = 3.2,
			.heightM = 3.0, .poolCapacity = 16},
		EditorAssetEntry{.asset = 7, .label = "house_small", .widthM = 2.5, .depthM = 3.5,
			.heightM = 2.0, .poolCapacity = 6},
	});
	// 绑到 const&：返回副本时它是独立的临时量，返回内部引用时它会跟着后续写入变。
	const auto& entries = link.assetList();
	REQUIRE(entries.size() == 2);
	CHECK(entries[1].label == "house_small");
	CHECK(entries[1].poolCapacity == 6u);
	link.setAssetList({});
	CHECK(entries.size() == 2);  // M4：返回内部引用会在这里红
	CHECK(link.assetList().empty());
	link.placeAssetIndex = 1;
	CHECK(link.placeAssetIndex.load() == 1u);
	link.selectedAsset = 7;
	CHECK(link.selectedAsset.load() == 7u);
}

TEST_CASE("editor_ui_link：拖动辅助线整块覆盖，读出来的是副本") {
	EditorUiLink link;
	CHECK(link.dragGuide().empty());
	link.setDragGuide(EditorDragGuide{
		.lines = {EditorGuideLine{.x0 = 1.0f, .y0 = 2.0f, .x1 = 3.0f, .y1 = 4.0f,
			.kind = EditorGuideLineKind::Grid},
			EditorGuideLine{.x0 = 5.0f, .y0 = 6.0f, .x1 = 7.0f, .y1 = 8.0f,
				.kind = EditorGuideLineKind::TargetOutline}},
		.labels = {EditorGuideText{.x = 9.0f, .y = 10.0f, .text = "x+2"}}});
	const EditorDragGuide guide = link.dragGuide();
	REQUIRE(guide.lines.size() == 2u);
	CHECK(guide.lines[0].kind == EditorGuideLineKind::Grid);
	CHECK(guide.lines[1].kind == EditorGuideLineKind::TargetOutline);
	REQUIRE(guide.labels.size() == 1u);
	CHECK(guide.labels[0].text == "x+2");
	link.setDragGuide({});
	CHECK(link.dragGuide().empty());
	CHECK(guide.lines.size() == 2u);  // 副本：内部清空不影响已取出的视图
}

}  // namespace RGL