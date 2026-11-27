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
 */

import rlstd;
import editor_ui_link;
import mesh_grid_rules;  // GridDir（EditorUiLink 的公开字段类型；不 re-export）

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
				++link.pushRequest;
			}
		});
	}
	workers.clear();  // jthread 析构 = join
	CHECK(link.undoRequest.load() == static_cast<uint32_t>(kThreads * kIncrements));
	CHECK(link.pushRequest.load() == static_cast<uint32_t>(kThreads * kIncrements));
	CHECK(link.redoRequest.load() == 0u);
}

TEST_CASE("editor_ui_link：水平量 last-write-wins，状态行覆盖不拼接") {
	EditorUiLink link;
	link.tool = EditorTool::Place;
	CHECK(link.tool.load() == EditorTool::Place);
	link.tool = EditorTool::Raise;
	CHECK(link.tool.load() == EditorTool::Raise);
	link.brushHeight = 7;
	CHECK(link.brushHeight.load() == 7u);
	link.pushDir = GridDir::West;
	CHECK(link.pushDir.load() == GridDir::West);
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

}  // namespace RGL