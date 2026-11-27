module;
#include <doctest/doctest.h>
/**
 * test_mesh_doc_stroke —— 一刀拖动的路径判据（rlgame mesh_doc_stroke）。
 *
 * ## 为什么要有这一条
 * 拖动坏掉的方式全都"看起来像手抖"：两帧之间跨两格只画了端点（中间漏格）、回扫同一格
 * 把高度叠加两次、拖出网格再拖回来时补出一条谁也没划过的直线。三种都不报错，只在画面上
 * 少一格 / 多一截 / 高一层。所以用**格子序列**钉死，而不是看截图。
 *
 * ## 变异红线声明（哪个变异让我红）
 *  M1 补线只补终点（`out.push_back(to)`，不做 Bresenham）→ 「跨两格补齐」红。
 *  M2 补线含起点（把 from 也补上）→ 「端点只出现一次」红。
 *  M3 去掉一笔内去重 → 「回扫不叠加 / 同格不重复」红。
 *  M4 `miss()` 清空已碰过的格（或不断开 last）→ 「拖出再拖回不跨空洞连线」红。
 *  M5 未落笔就允许 moveTo → 「未落笔移动 = 空」红。
 *
 * ## 期望值出处
 * 全部闭式：4×N 网格上 id = row*4+col，线段上的格由整数 Bresenham 直接列出（手算见注释）。
 */
export module test_mesh_doc_stroke;

import rlstd;
import mesh_doc_stroke;  // MeshDocStroke / appendStrokeCells

namespace RGL {
namespace {

/** span 没有与 vector 的 operator==（C++20），拷成 vector 再比——判据要看整串，不是只看长度。 */
std::vector<uint32_t> asVector(std::span<const uint32_t> cells) {
	return std::vector<uint32_t>{cells.begin(), cells.end()};
}

/** 跑一段补线，返回 out 的可读序列（方便断言整串，而不是只看长度）。 */
std::vector<uint32_t> segment(uint32_t width, uint32_t from, uint32_t to) {
	std::vector<uint32_t> out;
	appendStrokeCells(width, from, to, out);
	return out;
}

}  // namespace

TEST_CASE("笔迹补线：轴向 / 对角 / 反向 / 同格 / 单步") {
	// 4 宽的网格：id = row*4+col。
	CHECK(segment(4, 0, 3) == std::vector<uint32_t>{1, 2, 3});     // 同一行向右
	CHECK(segment(4, 3, 0) == std::vector<uint32_t>{2, 1, 0});     // 反向
	CHECK(segment(4, 0, 12) == std::vector<uint32_t>{4, 8, 12});   // 同一列向下
	CHECK(segment(4, 0, 15) == std::vector<uint32_t>{5, 10, 15});  // 对角（每步行列各 +1）
	CHECK(segment(4, 15, 0) == std::vector<uint32_t>{10, 5, 0});   // 对角反向
	// 跨两格：12=(3,0) → 6=(1,2) 中间必须补出 (2,1)=9（M1 的正面用例）
	CHECK(segment(4, 12, 6) == std::vector<uint32_t>{9, 6});
	// 一步走的相邻格（含对角）
	CHECK(segment(4, 0, 5) == std::vector<uint32_t>{5});
	// 同格 = 什么也不补；宽度 0（退化）也不补、不崩
	CHECK(segment(4, 7, 7).empty());
	CHECK(segment(0, 0, 3).empty());
	// 非方形网格（3 宽）：0=(0,0) → 8=(2,2)
	CHECK(segment(3, 0, 8) == std::vector<uint32_t>{4, 8});
}

TEST_CASE("笔画：落笔即一格，移动补线，返回值只含本段新增") {
	MeshDocStroke stroke{4};
	REQUIRE(stroke.press(0));
	CHECK(stroke.active());
	CHECK(asVector(stroke.cells()) == std::vector<uint32_t>{0});

	// 0 → 3：本段新增 1,2,3（起点 0 只在落笔时出现一次 —— M2 红在这里）
	const auto first = stroke.moveTo(3);
	CHECK(asVector(first) == std::vector<uint32_t>{1, 2, 3});
	CHECK(asVector(stroke.cells()) == std::vector<uint32_t>{0, 1, 2, 3});

	// 停在原地：没有新格，也不重复计数
	CHECK(stroke.moveTo(3).empty());
	CHECK(stroke.cells().size() == 4u);
}

TEST_CASE("笔画：回扫同一格不叠加（一笔之内每格只算一次）") {
	MeshDocStroke stroke{4};
	REQUIRE(stroke.press(0));
	REQUIRE(stroke.moveTo(2).size() == 2u);  // 1, 2
	// 2 回到 0：中间 1、终点 0 都已经碰过 ⟹ 本段新增为空（M3 红在这里）
	CHECK(stroke.moveTo(0).empty());
	CHECK(asVector(stroke.cells()) == std::vector<uint32_t>{0, 1, 2});
	CHECK(stroke.release() == 3u);
	CHECK(!stroke.active());
	CHECK(stroke.cells().empty());  // 松手清空，下一笔重新开始
}

TEST_CASE("笔画：拖出网格断笔，再拖回不跨越空洞补线") {
	MeshDocStroke stroke{4};
	REQUIRE(stroke.press(0));
	REQUIRE(stroke.moveTo(3).size() == 3u);
	stroke.miss();  // 射线没打到任何格子
	// 再回到 8=(2,0)：只算落点自己，**不从 3 连一条斜跨三格的线**（M4 红在这里）
	const auto afterMiss = stroke.moveTo(8);
	CHECK(asVector(afterMiss) == std::vector<uint32_t>{8});
	CHECK(asVector(stroke.cells()) == std::vector<uint32_t>{0, 1, 2, 3, 8});
}

TEST_CASE("笔画：未落笔的移动 = 空；重复落笔被拒且不改状态") {
	MeshDocStroke stroke{4};
	CHECK(stroke.moveTo(5).empty());  // M5：未落笔就补线 → 红
	REQUIRE(stroke.press(5));
	// 第二笔落笔撞上第一笔还没松手：拒绝，且状态（已碰格 / 活跃）不变
	CHECK(!stroke.press(9));
	CHECK(stroke.active());
	CHECK(asVector(stroke.cells()) == std::vector<uint32_t>{5});
	CHECK(stroke.release() == 1u);
}

}  // namespace RGL