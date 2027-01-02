module;
#include <doctest/doctest.h>
#include <cstdint>
#include <initializer_list>
#include <vector>

/**
 * test_blas_accounting —— 启动期 BLAS 对账汇总的纯函数判据（kdx/base/debug/blas_accounting.cppm）。
 *
 * 期望值出处：手算的分组合计（不按实现回显）。输入刻意混入 hash=0（未知几何）、
 * 重复组内字节不一致（压缩后尺寸可能因对齐略异）、以及 topN 截断/并列排序。
 *
 * 变异红线：
 *  - 重复组条件 `g.count < 2` 去掉（把单条组也算重复）→ 无重复用例红；
 *  - 把 hash=0 当普通 hash 分组 → 两个未知条目会被合进重复组，duplicateGroupCount 红；
 *  - bytesPerCopy 从 maxUsed 改成 totalUsed → savingBytes 红；
 *  - topDuplicateGroups 排序把 count/saving 的比较方向翻转 → 排序用例红；
 *  - topN 截断写成 `>=` 或漏截断 → topN 用例红。
 */
export module test_blas_accounting;

import kdxstd;
import blas_accounting;

namespace Knodax {

TEST_CASE("summarizeBlasAccounting：重复组、未知 hash、压缩前后总量与排序") {
	const std::vector<BlasAccountingEntry> entries = {
		BlasAccountingEntry{.assetId = 0, .geometryHash = 0x1111u, .triangleCount = 10u,
			.vertexCount = 30u, .indexed = false, .buildBytes = 1000u, .usedBytes = 600u},
		BlasAccountingEntry{.assetId = 1, .geometryHash = 0x1111u, .triangleCount = 10u,
			.vertexCount = 30u, .indexed = false, .buildBytes = 1000u, .usedBytes = 600u},
		BlasAccountingEntry{.assetId = 2, .geometryHash = 0x1111u, .triangleCount = 10u,
			.vertexCount = 30u, .indexed = false, .buildBytes = 1200u, .usedBytes = 700u},
		BlasAccountingEntry{.assetId = 3, .geometryHash = 0x2222u, .triangleCount = 5u,
			.vertexCount = 15u, .indexed = true, .buildBytes = 500u, .usedBytes = 400u},
		BlasAccountingEntry{.assetId = 4, .geometryHash = 0x2222u, .triangleCount = 5u,
			.vertexCount = 15u, .indexed = true, .buildBytes = 500u, .usedBytes = 400u},
		BlasAccountingEntry{.assetId = 5, .geometryHash = 0x3333u, .triangleCount = 100u,
			.vertexCount = 300u, .indexed = false, .buildBytes = 9000u, .usedBytes = 8000u},
		BlasAccountingEntry{.assetId = 6, .geometryHash = 0u, .triangleCount = 7u,
			.vertexCount = 21u, .indexed = false, .buildBytes = 30u, .usedBytes = 25u},
		BlasAccountingEntry{.assetId = 7, .geometryHash = 0u, .triangleCount = 11u,
			.vertexCount = 33u, .indexed = false, .buildBytes = 40u, .usedBytes = 5000u},
	};
	const BlasAccountingSummary s = summarizeBlasAccounting(entries, 8u);
	CHECK(s.count == 8u);
	CHECK(s.indexedCount == 2u);
	CHECK(s.totalTriangles == 3u * 10u + 2u * 5u + 100u + 7u + 11u);
	CHECK(s.totalVertices == 3u * 30u + 2u * 15u + 300u + 21u + 33u);
	CHECK(s.totalBuildBytes == 1000u + 1000u + 1200u + 500u + 500u + 9000u + 30u + 40u);
	CHECK(s.totalUsedBytes == 600u + 600u + 700u + 400u + 400u + 8000u + 25u + 5000u);
	// 3 个已知 hash + 2 个 hash=0 条目各算独立一份（不互相合并）
	CHECK(s.uniqueGeometryCount == 5u);
	CHECK(s.duplicateGroupCount == 2u);
	CHECK(s.duplicateEntryCount == 3u);  // (3−1) + (2−1)
	CHECK(s.maxDuplicateGroup == 3u);
	// 0x1111 组：总 600+600+700=1900，取最大副本 700 ⟹ 省 1200；
	// 0x2222 组：总 800，取最大 400 ⟹ 省 400。
	CHECK(s.sharedSavingsBytes == 1600u);
	REQUIRE(s.topDuplicateGroups.size() == 2u);
	CHECK(s.topDuplicateGroups[0].geometryHash == 0x1111u);
	CHECK(s.topDuplicateGroups[0].count == 3u);
	CHECK(s.topDuplicateGroups[0].representativeAssetId == 0u);
	CHECK(s.topDuplicateGroups[0].triangleCount == 10u);
	CHECK(s.topDuplicateGroups[0].bytesPerCopy == 700u);
	CHECK(s.topDuplicateGroups[0].savingBytes == 1200u);
	CHECK(s.topDuplicateGroups[1].geometryHash == 0x2222u);
	CHECK(s.topDuplicateGroups[1].count == 2u);
	CHECK(s.topDuplicateGroups[1].bytesPerCopy == 400u);
	CHECK(s.topDuplicateGroups[1].savingBytes == 400u);
	// topLargest 按 usedBytes 降序：asset5(8000) → asset7(5000) → asset2(700) ...
	REQUIRE(s.topLargest.size() == 8u);
	CHECK(s.topLargest[0].assetId == 5u);
	CHECK(s.topLargest[1].assetId == 7u);
	CHECK(s.topLargest[2].assetId == 2u);
}

TEST_CASE("summarizeBlasAccounting：无重复、并列 tie-break 与 topN 截断/零值") {
	const BlasAccountingEntry a{.assetId = 9u, .geometryHash = 0xbbu, .buildBytes = 200u,
		.usedBytes = 100u};
	const BlasAccountingEntry b{.assetId = 2u, .geometryHash = 0xaau, .buildBytes = 200u,
		.usedBytes = 100u};
	const BlasAccountingEntry c{.assetId = 5u, .geometryHash = 0xccu, .buildBytes = 300u,
		.usedBytes = 100u};
	const std::vector<BlasAccountingEntry> uniq = {a, b, c};
	const auto all = summarizeBlasAccounting(uniq, 8u);
	CHECK(all.duplicateGroupCount == 0u);
	CHECK(all.duplicateEntryCount == 0u);
	CHECK(all.maxDuplicateGroup == 0u);
	CHECK(all.sharedSavingsBytes == 0u);
	CHECK(all.uniqueGeometryCount == 3u);
	CHECK(all.topDuplicateGroups.empty());
	// usedBytes 全等 ⟹ buildBytes 降序（c 300 最前），再 assetId 升序（b=2 在 a=9 前）。
	REQUIRE(all.topLargest.size() == 3u);
	CHECK(all.topLargest[0].assetId == 5u);
	CHECK(all.topLargest[1].assetId == 2u);
	CHECK(all.topLargest[2].assetId == 9u);

	// topN=1：重复组与最大条目各只留一条。
	const std::vector<BlasAccountingEntry> dup = {
		BlasAccountingEntry{.assetId = 1u, .geometryHash = 0x1u, .usedBytes = 50u},
		BlasAccountingEntry{.assetId = 2u, .geometryHash = 0x1u, .usedBytes = 50u},
		BlasAccountingEntry{.assetId = 3u, .geometryHash = 0x2u, .usedBytes = 900u},
		BlasAccountingEntry{.assetId = 4u, .geometryHash = 0x2u, .usedBytes = 900u},
	};
	const auto one = summarizeBlasAccounting(dup, 1u);
	REQUIRE(one.topDuplicateGroups.size() == 1u);
	CHECK(one.topDuplicateGroups[0].geometryHash == 0x2u);  // saving 900 > 50
	REQUIRE(one.topLargest.size() == 1u);
	CHECK(one.topLargest[0].usedBytes == 900u);
	CHECK(one.topLargest[0].assetId == 3u);

	// topN=0：统计量仍在，两个 top 列表为空。
	const auto none = summarizeBlasAccounting(dup, 0u);
	CHECK(none.duplicateGroupCount == 2u);
	CHECK(none.sharedSavingsBytes == 950u);
	CHECK(none.topDuplicateGroups.empty());
	CHECK(none.topLargest.empty());

	// 空输入：全零且不崩。
	const auto empty = summarizeBlasAccounting(std::span<const BlasAccountingEntry>{}, 8u);
	CHECK(empty.count == 0u);
	CHECK(empty.uniqueGeometryCount == 0u);
	CHECK(empty.topLargest.empty());
	CHECK(empty.topDuplicateGroups.empty());

	// 两个 hash=0 条目不许被合并成重复组。
	const std::vector<BlasAccountingEntry> unknown = {
		BlasAccountingEntry{.assetId = 0u, .geometryHash = 0u, .usedBytes = 10u},
		BlasAccountingEntry{.assetId = 1u, .geometryHash = 0u, .usedBytes = 10u},
	};
	const auto u = summarizeBlasAccounting(unknown, 8u);
	CHECK(u.duplicateGroupCount == 0u);
	CHECK(u.sharedSavingsBytes == 0u);
	CHECK(u.uniqueGeometryCount == 2u);
}

}  // namespace Knodax
