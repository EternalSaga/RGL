module;
export module blas_accounting;

import kdxstd;

/**
 * blas_accounting —— 启动期 BLAS 工作集对账（kdxbase，纯值零设备）。
 *
 * ## 为什么单独一个模块
 *
 * 启动期日志已经有总量（`rt_assembly_compact.cppm` 的 `BLAS compacted: X MiB -> Y MiB`），
 * 但它答不了「为什么大」：是资产变多了、重复几何没有共享、还是某几个超大 mesh 独占？
 * 这几问要的不是某个驱动特定口径，而是一张可跨机对账的表（三角形/顶点/压缩前后字节/
 * 几何内容 hash/重复组）。本模块只做**纯统计**，输入是每条 BLAS 的已落盘读数，输出是
 * 唯一一份汇总；真正的设备侧采集（`RtAssembly` / `compactStaticBlas`）只读结果打日志，
 * 判据住 `tests/test_blas_accounting.cppm`，不依赖设备。
 *
 * `geometryHash` 的口径：调用方用 `assetCacheKey` 对资产顶点字节求内容哈希（与烘焙缓存
 * 同族 FNV 字折叠，随资产内容变化、不是设备地址）；0 = 未知（不参与重复组统计）。
 */

namespace Knodax {

/** 一条静态 BLAS 的对账输入（设备侧从 `BlasEntry` 逐条填）。 */
export struct BlasAccountingEntry {
	uint32_t assetId = 0;
	uint64_t geometryHash = 0;  ///< 0 = 未知（不参与重复组）
	uint32_t triangleCount = 0;
	uint32_t vertexCount = 0;
	bool indexed = false;
	uint64_t buildBytes = 0;  ///< 构建尺寸（压缩前）
	uint64_t usedBytes = 0;   ///< 当前常驻尺寸（压缩后，若未压缩则 = buildBytes）
};

/** 一组几何内容完全相同的 BLAS（共享一枚即可省下其余副本）。 */
export struct BlasDuplicateGroup {
	uint64_t geometryHash = 0;
	uint32_t count = 0;
	uint32_t representativeAssetId = 0;
	uint32_t triangleCount = 0;
	uint64_t bytesPerCopy = 0;  ///< 组内最大 usedBytes（保守：共享一枚至少占最大的那份）
	uint64_t savingBytes = 0;   ///< 组内全部 usedBytes 之和 − bytesPerCopy
};

/** 一次启动的 BLAS 对账汇总（日志与跨机对账的唯一数据面）。 */
export struct BlasAccountingSummary {
	uint32_t count = 0;
	uint32_t indexedCount = 0;
	uint64_t totalTriangles = 0;
	uint64_t totalVertices = 0;
	uint64_t totalBuildBytes = 0;
	uint64_t totalUsedBytes = 0;
	uint32_t uniqueGeometryCount = 0;  ///< 不同内容哈希数；hash=0 每条各算一份
	uint32_t duplicateGroupCount = 0;  ///< 条数 ≥ 2 的组数
	uint32_t duplicateEntryCount = 0;  ///< 可省掉的冗余条数（各组 count−1 之和）
	uint32_t maxDuplicateGroup = 0;    ///< 最大重复组条数（无重复 = 0）
	uint64_t sharedSavingsBytes = 0;   ///< 若重复组共享一枚 BLAS，可省的常驻字节
	std::vector<BlasDuplicateGroup> topDuplicateGroups;
	std::vector<BlasAccountingEntry> topLargest;
};

/**
 * 汇总一组 BLAS 对账条目。
 *
 * 口径（每条都有测试钉住）：
 *  - 重复组只按非 0 `geometryHash` 分组；`geometryHash == 0` 的条目不互相合并；
 *  - 组的 `bytesPerCopy` = 组内最大 `usedBytes`，`savingBytes` = 总和 − 最大；
 *  - `topDuplicateGroups` 按 count 降序 → saving 降序 → hash 升序，最多 `topN` 条；
 *  - `topLargest` 按 usedBytes 降序 → buildBytes 降序 → assetId 升序，最多 `topN` 条；
 *  - `topN == 0` 时两个 top 列表为空；不改变输入顺序以外的任何状态。
 *
 * @param entries 逐 BLAS 条目（可含重复 hash、可含 hash=0）
 * @param topN 两个 top 列表的最大长度
 * @return 汇总；空输入返回全零
 */
export inline BlasAccountingSummary summarizeBlasAccounting(
	std::span<const BlasAccountingEntry> entries, uint32_t topN = 8u) {
	BlasAccountingSummary out;
	out.count = static_cast<uint32_t>(entries.size());
	for (const auto& e : entries) {
		out.totalTriangles += e.triangleCount;
		out.totalVertices += e.vertexCount;
		out.totalBuildBytes += e.buildBytes;
		out.totalUsedBytes += e.usedBytes;
		if (e.indexed)
			++out.indexedCount;
	}
	if (entries.empty())
		return out;

	// 按 hash 分组（只收 hash != 0；unordered_map 的遍历序不参与输出排序）。
	struct GroupAccum {
		uint32_t count = 0;
		uint32_t firstAssetId = 0;
		uint32_t triangleCount = 0;
		uint64_t totalUsed = 0;
		uint64_t maxUsed = 0;
	};
	std::unordered_map<uint64_t, GroupAccum> groups;
	uint32_t unknownEntries = 0;
	for (const auto& e : entries) {
		if (e.geometryHash == 0u) {
			++unknownEntries;
			continue;
		}
		auto& g = groups[e.geometryHash];
		if (g.count == 0u) {
			g.firstAssetId = e.assetId;
			g.triangleCount = e.triangleCount;
		}
		++g.count;
		g.totalUsed += e.usedBytes;
		g.maxUsed = std::max(g.maxUsed, e.usedBytes);
	}
	out.uniqueGeometryCount = static_cast<uint32_t>(groups.size()) + unknownEntries;
	for (const auto& [hash, g] : groups) {
		if (g.count < 2u)
			continue;
		++out.duplicateGroupCount;
		out.duplicateEntryCount += g.count - 1u;
		out.maxDuplicateGroup = std::max(out.maxDuplicateGroup, g.count);
		const uint64_t saving = g.totalUsed - g.maxUsed;
		out.sharedSavingsBytes += saving;
		out.topDuplicateGroups.push_back(BlasDuplicateGroup{
			.geometryHash = hash,
			.count = g.count,
			.representativeAssetId = g.firstAssetId,
			.triangleCount = g.triangleCount,
			.bytesPerCopy = g.maxUsed,
			.savingBytes = saving,
		});
	}
	std::sort(out.topDuplicateGroups.begin(), out.topDuplicateGroups.end(),
		[](const BlasDuplicateGroup& a, const BlasDuplicateGroup& b) {
			if (a.count != b.count)
				return a.count > b.count;
			if (a.savingBytes != b.savingBytes)
				return a.savingBytes > b.savingBytes;
			return a.geometryHash < b.geometryHash;
		});
	if (out.topDuplicateGroups.size() > topN)
		out.topDuplicateGroups.resize(topN);

	out.topLargest = std::vector<BlasAccountingEntry>(entries.begin(), entries.end());
	std::sort(out.topLargest.begin(), out.topLargest.end(),
		[](const BlasAccountingEntry& a, const BlasAccountingEntry& b) {
			if (a.usedBytes != b.usedBytes)
				return a.usedBytes > b.usedBytes;
			if (a.buildBytes != b.buildBytes)
				return a.buildBytes > b.buildBytes;
			return a.assetId < b.assetId;
		});
	if (out.topLargest.size() > topN)
		out.topLargest.resize(topN);
	return out;
}

}  // namespace Knodax
