module;
#include <doctest/doctest.h>
/**
 * test_mesh_grid_rules —— 网格移动/推箱规则的判据（rlgame，纯 CPU）。
 *
 * ## 失效形态
 * 这一层的错法全都**不崩、不报错**：方向表写反（东走成西）、对角少判一个正交邻格
 * （从墙缝斜穿）、跨层当成可走（角色爬上悬崖）、推箱允许连推（一推推飞两格）、
 * 推箱把箱子推进另一只箱子（两箱重叠）。它们只在画面上表现为"卡住/穿墙/箱子消失"，
 * 所以每条都用值断言钉，并各配反向用例。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 把 `gridOffset` 的 East 与 West 对调 → 「方向表」红；
 *  M2 删掉对角分支里的正交邻格检查 → 「对角单侧不同层/有道具」红；
 *  M3 对角分支只检查目标格高度（不查两个正交邻格）→ 同上红；
 *  M4 `planPush` 去掉 `propAt(*to)`（允许连推）→ 「推箱目标格已有箱子」红；
 *  M5 `planPush` 去掉高度一致判断 → 「跨层推箱」红；
 *  M6 `planStep` 对角遇箱仍走推箱 → 「对角推箱拒绝」红；
 *  M7 `cellIndex` 用 `col*height+row`（转置）→ 「行主序」红。
 *
 * ## 期望值出处
 * 高度/道具有测试直接铺；方向偏移按 `docs/网格回合编辑器_plan.md` §2.2/§3.3 的表写死
 * （北 = row-1，东 = col+1），不由实现反推。
 */
export module test_mesh_grid_rules;

import rlstd;
import mesh_doc;          // MeshDoc
import mesh_grid_rules;   // GridDir / planStep / planPush / cellIndex / neighborCell

namespace RGL {
namespace {

/** 全同层夹具：每格都是 layer，没有道具（推箱用例自己铺）。 */
MeshDoc flatDoc(uint32_t width, uint32_t height, uint32_t layer) {
	MeshDoc doc;
	doc.width = width;
	doc.height = height;
	doc.spacing = 1.0;
	doc.heights.assign(static_cast<size_t>(width) * height, layer);
	doc.propAsset = 2;  // 规则不看道具池；设上是为了与生产 doc 同形
	return doc;
}

/** 全部 8 向（用于两两不同 / 逆方向对拍）。 */
constexpr GridDir kAllDirs[]{
	GridDir::North, GridDir::NorthEast, GridDir::East, GridDir::SouthEast,
	GridDir::South, GridDir::SouthWest, GridDir::West, GridDir::NorthWest};

}  // namespace

TEST_CASE("grid：8 向偏移两两不同、相反方向互为逆、对角判定") {
	// 方向表写反是"东走成西"的根因；先逐个钉死。
	CHECK(gridOffset(GridDir::North) == GridOffset{.dRow = -1, .dCol = 0});
	CHECK(gridOffset(GridDir::NorthEast) == GridOffset{.dRow = -1, .dCol = 1});
	CHECK(gridOffset(GridDir::East) == GridOffset{.dRow = 0, .dCol = 1});
	CHECK(gridOffset(GridDir::SouthEast) == GridOffset{.dRow = 1, .dCol = 1});
	CHECK(gridOffset(GridDir::South) == GridOffset{.dRow = 1, .dCol = 0});
	CHECK(gridOffset(GridDir::SouthWest) == GridOffset{.dRow = 1, .dCol = -1});
	CHECK(gridOffset(GridDir::West) == GridOffset{.dRow = 0, .dCol = -1});
	CHECK(gridOffset(GridDir::NorthWest) == GridOffset{.dRow = -1, .dCol = -1});

	// 两两不同（8 个方向不能有一对重合）
	for (size_t i = 0; i < std::size(kAllDirs); ++i) {
		for (size_t j = i + 1; j < std::size(kAllDirs); ++j)
			CHECK_MESSAGE(gridOffset(kAllDirs[i]) != gridOffset(kAllDirs[j]),
				"方向 " << i << " 与 " << j << " 偏移重合");
	}
	// 相反方向 = 分量取反
	CHECK(gridOffset(GridDir::West).dRow == -gridOffset(GridDir::East).dRow);
	CHECK(gridOffset(GridDir::West).dCol == -gridOffset(GridDir::East).dCol);
	CHECK(gridOffset(GridDir::South).dRow == -gridOffset(GridDir::North).dRow);
	CHECK(gridOffset(GridDir::SouthWest).dCol == -gridOffset(GridDir::NorthEast).dCol);

	CHECK_FALSE(isDiagonal(GridDir::North));
	CHECK_FALSE(isDiagonal(GridDir::East));
	CHECK_FALSE(isDiagonal(GridDir::South));
	CHECK_FALSE(isDiagonal(GridDir::West));
	CHECK(isDiagonal(GridDir::NorthEast));
	CHECK(isDiagonal(GridDir::SouthEast));
	CHECK(isDiagonal(GridDir::SouthWest));
	CHECK(isDiagonal(GridDir::NorthWest));
}

TEST_CASE("grid：cellIndex 行主序，neighborCell 四边越界都不回卷") {
	const MeshDoc doc = flatDoc(3, 3, 2);
	// 行主序：id = row*width+col（转置会让 (1,2) 与 (2,1) 对调）
	CHECK(cellIndex(doc, 0, 0) == 0u);
	CHECK(cellIndex(doc, 0, 2) == 2u);
	CHECK(cellIndex(doc, 1, 0) == 3u);
	CHECK(cellIndex(doc, 1, 2) == 5u);
	CHECK(cellIndex(doc, 2, 0) == 6u);
	CHECK_FALSE(cellIndex(doc, 3, 0).has_value());
	CHECK_FALSE(cellIndex(doc, 0, 3).has_value());

	// 中心格 4 的 8 个邻居
	CHECK(neighborCell(doc, 4, GridDir::North) == 1u);
	CHECK(neighborCell(doc, 4, GridDir::NorthEast) == 2u);
	CHECK(neighborCell(doc, 4, GridDir::East) == 5u);
	CHECK(neighborCell(doc, 4, GridDir::SouthEast) == 8u);
	CHECK(neighborCell(doc, 4, GridDir::South) == 7u);
	CHECK(neighborCell(doc, 4, GridDir::SouthWest) == 6u);
	CHECK(neighborCell(doc, 4, GridDir::West) == 3u);
	CHECK(neighborCell(doc, 4, GridDir::NorthWest) == 0u);

	// 左上角格 0：北/西/西北越界；东南仍在
	CHECK_FALSE(neighborCell(doc, 0, GridDir::North).has_value());
	CHECK_FALSE(neighborCell(doc, 0, GridDir::West).has_value());
	CHECK_FALSE(neighborCell(doc, 0, GridDir::NorthWest).has_value());
	CHECK(neighborCell(doc, 0, GridDir::SouthEast) == 4u);

	// 宽度 0 / 起点越界：不除零、不回卷
	const MeshDoc empty = flatDoc(0, 0, 0);
	CHECK_FALSE(cellIndex(empty, 0, 0).has_value());
	CHECK_FALSE(neighborCell(empty, 0, GridDir::East).has_value());
	CHECK_FALSE(neighborCell(doc, 99, GridDir::East).has_value());
}

TEST_CASE("planStep：同层正交空走 / 跨层拒绝并归因") {
	const MeshDoc doc = flatDoc(3, 3, 2);
	const auto east = planStep(doc, 4, GridDir::East);
	REQUIRE(east.has_value());
	CHECK(east->kind == GridMoveKind::Walk);
	CHECK(east->from == 4u);
	CHECK(east->to == 5u);
	CHECK_FALSE(east->boxFrom.has_value());
	CHECK_FALSE(east->boxTo.has_value());

	MeshDoc cliff = doc;
	cliff.heights[5] = 3;  // 目标格高一层，没有连接件
	const auto blocked = planStep(cliff, 4, GridDir::East);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error() == GridBlock::HeightMismatch);
	// 反向也拒绝（不能从高处"走"下来；落下是单独的规则，v1 不做）
	const auto down = planStep(cliff, 5, GridDir::West);
	REQUIRE_FALSE(down.has_value());
	CHECK(down.error() == GridBlock::HeightMismatch);
}

TEST_CASE("planStep：对角两侧同层且空 = 走") {
	const MeshDoc doc = flatDoc(3, 3, 2);
	const auto ne = planStep(doc, 4, GridDir::NorthEast);
	REQUIRE(ne.has_value());
	CHECK(ne->kind == GridMoveKind::Walk);
	CHECK(ne->to == 2u);
}

TEST_CASE("planStep：对角单侧不同层 = 拒绝（两个正交邻格各钉一次）") {
	MeshDoc doc = flatDoc(3, 3, 2);
	doc.heights[1] = 1;  // 行邻格（4 的北）不同层
	const auto rowBlocked = planStep(doc, 4, GridDir::NorthEast);
	REQUIRE_FALSE(rowBlocked.has_value());
	CHECK(rowBlocked.error() == GridBlock::CornerBlocked);  // M2/M3：少查一个邻格会在这里走通

	doc.heights[1] = 2;
	doc.heights[5] = 1;  // 列邻格（4 的东）不同层
	const auto colBlocked = planStep(doc, 4, GridDir::NorthEast);
	REQUIRE_FALSE(colBlocked.has_value());
	CHECK(colBlocked.error() == GridBlock::CornerBlocked);
}

TEST_CASE("planStep：对角单侧有道具 = 拒绝（不许从箱角斜穿）") {
	MeshDoc doc = flatDoc(3, 3, 2);
	doc.props = {1};  // 北邻格被箱子占住
	const auto blocked = planStep(doc, 4, GridDir::NorthEast);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error() == GridBlock::CornerBlocked);
}

TEST_CASE("planStep：正交走进箱子 = 推一格，角色占据箱子原格") {
	MeshDoc doc = flatDoc(4, 1, 2);
	doc.props = {1};  // 箱子在 1，角色在 0
	const auto pushed = planStep(doc, 0, GridDir::East);
	REQUIRE(pushed.has_value());
	CHECK(pushed->kind == GridMoveKind::Push);
	CHECK(pushed->from == 0u);
	CHECK(pushed->to == 1u);
	REQUIRE(pushed->boxFrom.has_value());
	REQUIRE(pushed->boxTo.has_value());
	CHECK(*pushed->boxFrom == 1u);
	CHECK(*pushed->boxTo == 2u);
}

TEST_CASE("planStep：推箱目标格越界 / 不同层 / 已有箱子 = 各自拒绝") {
	// 越界：箱子在最后一格，角色在它前面
	MeshDoc edge = flatDoc(2, 1, 2);
	edge.props = {1};
	const auto out = planStep(edge, 0, GridDir::East);
	REQUIRE_FALSE(out.has_value());
	CHECK(out.error() == GridBlock::OutOfBounds);

	// 不同层：箱子后面那一格高一层
	MeshDoc cliff = flatDoc(3, 1, 2);
	cliff.props = {1};
	cliff.heights[2] = 5;
	const auto height = planStep(cliff, 0, GridDir::East);
	REQUIRE_FALSE(height.has_value());
	CHECK(height.error() == GridBlock::HeightMismatch);  // M5：去掉高度检查会在这里走通

	// 已有箱子：不连推
	MeshDoc two = flatDoc(3, 1, 2);
	two.props = {1, 2};
	const auto chain = planStep(two, 0, GridDir::East);
	REQUIRE_FALSE(chain.has_value());
	CHECK(chain.error() == GridBlock::DestinationOccupied);  // M4：允许连推会在这里走通
}

TEST_CASE("planStep：对角走进箱子 = diagonal-push（即使箱子后面是空的）") {
	MeshDoc doc = flatDoc(3, 3, 2);
	doc.props = {2};  // 4 的东北格有箱子
	const auto blocked = planStep(doc, 4, GridDir::NorthEast);
	REQUIRE_FALSE(blocked.has_value());
	CHECK(blocked.error() == GridBlock::DiagonalPush);  // M6：对角也走推箱会在这里变 Push
}

TEST_CASE("planPush：只判箱子，不判角色；四种拒绝各自归因") {
	MeshDoc doc = flatDoc(3, 3, 2);
	// 起点没有道具
	const auto none = planPush(doc, 4, GridDir::East);
	REQUIRE_FALSE(none.has_value());
	CHECK(none.error() == GridBlock::NoProp);

	// 越界
	const auto out = planPush(doc, 99, GridDir::East);
	REQUIRE_FALSE(out.has_value());
	CHECK(out.error() == GridBlock::OutOfBounds);

	// 对角推动：v1 不支持
	doc.props = {4};
	const auto diagonal = planPush(doc, 4, GridDir::NorthEast);
	REQUIRE_FALSE(diagonal.has_value());
	CHECK(diagonal.error() == GridBlock::DiagonalPush);

	// 目标格已有箱子
	doc.props = {4, 5};
	const auto occupied = planPush(doc, 4, GridDir::East);
	REQUIRE_FALSE(occupied.has_value());
	CHECK(occupied.error() == GridBlock::DestinationOccupied);

	// 正向：箱子 4 → 5
	doc.props = {4};
	const auto ok = planPush(doc, 4, GridDir::East);
	REQUIRE(ok.has_value());
	CHECK(ok->from == 4u);
	CHECK(ok->to == 5u);
}

TEST_CASE("grid：拒绝原因名两两不同且非空（日志可归因）") {
	constexpr GridBlock kAllBlocks[]{
		GridBlock::None, GridBlock::OutOfBounds, GridBlock::HeightMismatch,
		GridBlock::CornerBlocked, GridBlock::DiagonalPush, GridBlock::NoProp,
		GridBlock::DestinationOccupied};
	for (size_t i = 0; i < std::size(kAllBlocks); ++i) {
		CHECK_FALSE(gridBlockName(kAllBlocks[i]).empty());
		for (size_t j = i + 1; j < std::size(kAllBlocks); ++j)
			CHECK_MESSAGE(gridBlockName(kAllBlocks[i]) != gridBlockName(kAllBlocks[j]),
				"原因 " << i << " 与 " << j << " 撞名");
	}
}

TEST_CASE("grid：判定是只读的（同一输入重复判定，doc 逐字段不变）") {
	MeshDoc doc = flatDoc(3, 3, 2);
	doc.heights[8] = 4;
	doc.props = {1, 5};
	const MeshDoc before = doc;
	for (const GridDir dir : kAllDirs) {
		(void)planStep(doc, 4, dir);
		(void)planPush(doc, 1, dir);
	}
	CHECK(doc == before);
}

}  // namespace RGL
