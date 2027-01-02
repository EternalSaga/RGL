module;
#include <doctest/doctest.h>
export module test_editor_ui_link;

/**
 * 编辑器**引擎内部**状态面（被测 = kdx/game/editor/protocol/editor_ui_link.cppm，纯 CPU）。
 *
 * wx 控制面（意图/命令/观测/资产表）已迁到 editor_protocol，判据在
 * tests/test_editor_protocol.cppm；本文件只钉剩下的内部状态：
 * 工具镜像的 last-write-wins、状态行整块覆盖与并发不撕裂、拖动辅助线整块覆盖且读副本。
 *
 * 变异红线：
 *  M1  setStatus/statusLine 去掉 mutex        → 双线程覆盖测试出现撕裂（概率性，见说明）
 *  M2  statusLine 返回内部引用而非副本        → 「后续 setStatus 不改已取出的视图」红
 *  M3  dragGuide 返回内部引用而非副本         → 「内部清空不影响已取出的视图」红
 *  M4  tool 改成普通枚举（非原子）            → 并发写后读到的值不在枚举集内（UB，概率性）
 */

import kdxstd;
import editor_ui_link;

namespace Knodax {

TEST_CASE("editor_ui_link：工具镜像 last-write-wins，状态行覆盖不拼接") {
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

}  // namespace Knodax
