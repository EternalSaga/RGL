module;
// GMF 只放第三方头（STL 走 import kdxstd）。
#include <vulkan/vulkan.h>  // VkResult / VK_QUERY_RESULT_* 宏（不随 import 走；先例 rt_assembly_impl）
module rt_assembly:compact;
import kdxfmt;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :core;        // BlasEntry / createAsEntry（压缩换新 AS 复用同一条创建路）
import kdxstd;
import kdxvk;
import kdxlogger;
import blas_accounting;  // summarizeBlasAccounting（启动期 BLAS 工作集对账）
import vkerror;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import timing_util;   // steadyNowNs / toMs（压缩耗时读数）

// rt_assembly 的 **BLAS compaction 分区**（接口分区，只供本模块兄弟分区 :impl import；
// 外部 `import rt_assembly` 拿不到任何新名字；只由 `submitBuilds()` 在全部静态 BLAS 构建
// wait 之后调用一次）。
//
// ## 这条缝是什么（为什么单独成文件，而不是住在 :impl 里）
// 判据 = **生命周期阶段与失效形态**，不是行数余量：
//   · :impl 管的是「把 BLAS 建出来并提交」——buildBlas 录制 + submitBuilds 一次 submit/wait；
//   · 本分区管的是「建完之后的一次性后处理」——读回压缩尺寸、为变小的 BLAS 建新 `AsEntry`、
//     批量 `eCompact` copy、替换 `entries` 与 `blasAddresses`、出声汇总。
// 两者的失败面与排查路径不同（前者 = 建不出来/提交失败，后者 = 查询读回/副本/换地址），
// 且 compaction 只跑启动一次、可整体不影响构建语义；混在 :impl 里会把 BLAS 录制流推过 500
// 代码行红线。拆出后 :impl 只留「调一次 compactStaticBlas」，公开面一个名字都不加。
namespace Knodax {

/**
 * 通用内存屏障（src/dst 阶段 + access 都由调用方显式给）。
 * 单独成函数只为避免两条 compaction 屏障各把 6 行字段赋值写两遍。
 */
void emitCompactionBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlagBits2 srcStage,
	vk::AccessFlagBits2 srcAccess, vk::PipelineStageFlagBits2 dstStage,
	vk::AccessFlagBits2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.memoryBarrierCount = 1;
	dep.pMemoryBarriers = &barrier;
	cmd.pipelineBarrier2(dep);
}

/**
 * 在全部静态 BLAS 构建命令之后，把每枚 BLAS 的**压缩后尺寸**写进查询池。
 *
 * 屏障依据（`accelstructures.adoc` 的 `vkCmdWriteAccelerationStructuresPropertiesKHR`）：
 * 对 `pAccelerationStructures` 的访问必须与 AS_BUILD/AS_WRITE 同步，读侧用
 * AS_BUILD/AS_READ ⟹ 一条 AS_BUILD→AS_BUILD 内存屏障即可（src 写、dst 读）。
 */
void recordCompactedSizeQuery(vk::raii::CommandBuffer& cmd,
	const std::vector<BlasEntry>& entries, vk::QueryPool queryPool) {
	emitCompactionBarrier(cmd, vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
		vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
		vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
		vk::AccessFlagBits2::eAccelerationStructureReadKHR);
	// 查询池创建后每条查询须先 reset 才能被 vkCmdWriteAccelerationStructuresPropertiesKHR 使用
	// （B50 + VVL 实测：不 reset 直接报 `query not reset`）。用 CB 内 resetQueryPool 而不是 host
	// `vkResetQueryPool`：后者要 hostQueryReset 特性（gpu_profiler 同一条：未启用）。
	cmd.resetQueryPool(queryPool, 0u, static_cast<uint32_t>(entries.size()));
	std::vector<vk::AccelerationStructureKHR> handles;
	handles.reserve(entries.size());
	for (const auto& entry : entries)
		handles.push_back(*entry.acceleration);
	cmd.writeAccelerationStructuresPropertiesKHR(handles,
		vk::QueryType::eAccelerationStructureCompactedSizeKHR, queryPool, 0u);
}

/**
 * 读回 queried 的压缩后尺寸（一次 wait 已过 ⟹ 查询必就绪；仍带 WAIT_BIT 防未来改动失去 fence 契约）。
 */
std::expected<std::vector<vk::DeviceSize>, Error> readCompactedSizes(Knodax::DeviceContext& device,
	const vk::raii::QueryPool& queryPool, uint32_t count) {
	std::vector<vk::DeviceSize> sizes(count, 0u);
	const VkResult res = ::vkGetQueryPoolResults(
		static_cast<VkDevice>(*device.getDevice()), static_cast<VkQueryPool>(*queryPool), 0u,
		count, sizes.size() * sizeof(vk::DeviceSize), sizes.data(), sizeof(vk::DeviceSize),
		VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
	if (res != VK_SUCCESS)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 读回 BLAS 压缩尺寸失败（VkResult={}）", static_cast<int>(res))});
	return sizes;
}

/**
 * 为候选 BLAS 创建压缩尺寸的新 `BlasEntry`，并在**一次性命令缓冲**里批量录
 * `vkCmdCopyAccelerationStructureKHR(mode=eCompact)` + 提交等待。
 *
 * 返回前不替换旧 `entries`：旧 AS 仍被刚提交的 copy 命令读，必须等 copy 完成（wait 返回）
 * 后才能由 RAII 析构释放（AGENTS 生命周期红线）。
 *
 * 屏障 stage 用 `eAllCommands` 而非 `eAccelerationStructureCopyKHR`：后者要
 * `rayTracingMaintenance1`（本机未启），同 `recordTlasBuild` 里 clone 那条注释。
 */
std::expected<std::vector<BlasEntry>, Error> createCompactedEntries(Knodax::DeviceContext& device,
	Knodax::Resources& resources, const std::vector<BlasEntry>& entries,
	const std::vector<uint32_t>& candidates, const std::vector<vk::DeviceSize>& compactedSizes) {
	auto& dev = device.getDevice();
	std::vector<BlasEntry> replacements;
	replacements.reserve(candidates.size());
	try {
		for (const uint32_t idx : candidates) {
			auto entry = createAsEntry<BlasEntry>(dev, resources, compactedSizes[idx],
				vk::AccelerationStructureTypeKHR::eBottomLevel,
				"rt_assembly/blas_backing_compacted", "压缩 BLAS");
			if (!entry)
				return std::unexpected(std::move(entry).error());
			// 压缩换新 AS 仍属于同一条资产：assetId 与对账元数据全部随迁（否则 BLAS 账会
			// 看到 2289 条全零三角形/零 hash 的空壳——压缩后所有静态 BLAS 都走了这条替换路）。
			entry->assetId = entries[idx].assetId;
			entry->bytes = compactedSizes[idx];
			entry->buildBytes = entries[idx].buildBytes;
			entry->geometryHash = entries[idx].geometryHash;
			entry->triangleCount = entries[idx].triangleCount;
			entry->vertexCount = entries[idx].vertexCount;
			entry->indexed = entries[idx].indexed;
			replacements.push_back(std::move(*entry));
		}
		auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
			*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		vk::raii::CommandBuffer cmd(std::move(allocated[0]));
		cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
		emitCompactionBarrier(cmd, vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
			vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
			vk::PipelineStageFlagBits2::eAllCommands,
			vk::AccessFlagBits2::eAccelerationStructureReadKHR);
		for (size_t k = 0; k < candidates.size(); ++k) {
			vk::CopyAccelerationStructureInfoKHR copyInfo{};
			copyInfo.src = entries[candidates[k]].acceleration;
			copyInfo.dst = replacements[k].acceleration;
			copyInfo.mode = vk::CopyAccelerationStructureModeKHR::eCompact;
			cmd.copyAccelerationStructureKHR(copyInfo);
		}
		// copy 写新压缩 AS → 后续 compute 里的 ray query 读（启动后第一批读者都是 compute）。
		emitCompactionBarrier(cmd, vk::PipelineStageFlagBits2::eAllCommands,
			vk::AccessFlagBits2::eAccelerationStructureWriteKHR,
			vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eAccelerationStructureReadKHR);
		cmd.end();
		if (auto submitted = submitCmdBufferAndWait(device.getDevice(), cmd,
			device.getGraphicsQueue(), "rtgi", "blas_compact"); !submitted)
			return std::unexpected(std::move(submitted).error());
		return replacements;
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: BLAS 压缩副本抛异常：{}", e.what())});
	}
}

/** 选出压缩后确实变小的 BLAS 下标（同时累计节省字节；`compactedSize == 0` = 查询无效，跳过）。 */
std::vector<uint32_t> chooseCompactionCandidates(const std::vector<BlasEntry>& entries,
	const std::vector<vk::DeviceSize>& compactedSizes, vk::DeviceSize& savedBytes) {
	std::vector<uint32_t> candidates;
	for (uint32_t i = 0; i < entries.size(); ++i) {
		const vk::DeviceSize orig = entries[i].bytes;
		const vk::DeviceSize now = compactedSizes[i];
		if (now > 0u && now < orig) {
			candidates.push_back(i);
			savedBytes += orig - now;
		}
	}
	return candidates;
}

/** 解析新压缩 AS 的设备地址并替换旧 `entries` / 回写 `blasAddresses`（旧 RAII 对象在此析构释放）。 */
std::expected<void, Error> applyCompactedEntries(Knodax::DeviceContext& device,
	std::vector<BlasEntry>& entries, std::vector<uint64_t>& blasAddresses,
	const std::vector<uint32_t>& candidates, std::vector<BlasEntry>& replacements) {
	const auto& dev = device.getDevice();
	std::vector<uint64_t> newAddresses(candidates.size(), 0u);
	for (size_t k = 0; k < candidates.size(); ++k) {
		if (replacements[k].assetId >= blasAddresses.size())
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 压缩 BLAS 资产 {} 越出地址表（表长 {}）", replacements[k].assetId,
				blasAddresses.size())});
		vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
		addrInfo.accelerationStructure = replacements[k].acceleration;
		newAddresses[k] = dev.getAccelerationStructureAddressKHR(addrInfo);
		if (newAddresses[k] == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 压缩 BLAS 资产 {} 的设备地址为 0", replacements[k].assetId)});
	}
	for (size_t k = 0; k < candidates.size(); ++k) {
		blasAddresses[replacements[k].assetId] = newAddresses[k];
		entries[candidates[k]] = std::move(replacements[k]);
	}
	return {};
}

/** 压缩汇总 INFO 行（拆出来让 compactStaticBlas 只留主干流程）。 */
void logBlasCompaction(uint32_t count, size_t compactedCount, vk::DeviceSize beforeBytes,
	vk::DeviceSize afterBytes, uint64_t startNs) {
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr)
		return;
	const double beforeMiB = static_cast<double>(beforeBytes) / (1024.0 * 1024.0);
	const double afterMiB = static_cast<double>(afterBytes) / (1024.0 * 1024.0);
	const double savedPct = beforeBytes > 0u
		? 100.0 * static_cast<double>(beforeBytes - afterBytes) / static_cast<double>(beforeBytes)
		: 0.0;
	logger->info("rtgi: BLAS compacted: {:.2f} MiB -> {:.2f} MiB (-{:.1f}%) / {} 枚中 {} 枚压缩"
		" / 耗时 {:.2f} ms", beforeMiB, afterMiB, savedPct, count, compactedCount,
		toMs(steadyNowNs() - startNs));
}

/**
 * 启动期 BLAS 工作集对账 INFO 行（只读 `entries` 已有读数，不改任何行为/分配）。
 *
 * 输出一条汇总 + top-N 最大 BLAS + top-N 重复几何组，用来回答「201 MiB 是谁占的」：
 *  - 汇总：条数 / 三角形/顶点总量 / 索引化条数 / 压缩前后字节 / 唯一几何数 / 重复组与可省字节；
 *  - 最大条目：assetId、三角形/顶点、是否索引化、压缩前后字节、内容 hash；
 *  - 重复组：同 hash 的资产条数 + 代表 assetId + 单副本字节 + 可省字节。
 */
void logBlasAccounting(const std::vector<BlasEntry>& entries) {
	auto* logger = KDXLogger::getInstance();
	if (logger == nullptr || entries.empty())
		return;
	std::vector<BlasAccountingEntry> rows;
	rows.reserve(entries.size());
	for (const auto& entry : entries) {
		rows.push_back(BlasAccountingEntry{
			.assetId = entry.assetId,
			.geometryHash = entry.geometryHash,
			.triangleCount = entry.triangleCount,
			.vertexCount = entry.vertexCount,
			.indexed = entry.indexed,
			.buildBytes = entry.buildBytes,
			.usedBytes = entry.bytes,
		});
	}
	const BlasAccountingSummary summary = summarizeBlasAccounting(rows, 8u);
	const double buildMiB = static_cast<double>(summary.totalBuildBytes) / (1024.0 * 1024.0);
	const double usedMiB = static_cast<double>(summary.totalUsedBytes) / (1024.0 * 1024.0);
	const double savingMiB = static_cast<double>(summary.sharedSavingsBytes) / (1024.0 * 1024.0);
	logger->info("rtgi: BLAS 账: {} 条 / {} 三角形 / {} 顶点 / 索引化 {} 条 / "
		"压缩前 {:.2f} MiB -> 常驻 {:.2f} MiB / 唯一几何 {} 组 / 重复组 {} 组（冗余 {} 条，"
		"最大组 {} 条，若共享可省 {:.2f} MiB）",
		summary.count, summary.totalTriangles, summary.totalVertices, summary.indexedCount,
		buildMiB, usedMiB, summary.uniqueGeometryCount, summary.duplicateGroupCount,
		summary.duplicateEntryCount, summary.maxDuplicateGroup, savingMiB);
	for (const auto& e : summary.topLargest)
		logger->info("rtgi: BLAS 最大: asset {} / {} 三角形 / {} 顶点 / {} / 构建 {} B -> 常驻 {} B"
			" / hash {:016x}", e.assetId, e.triangleCount, e.vertexCount,
			e.indexed ? "indexed" : "de-indexed", e.buildBytes, e.usedBytes, e.geometryHash);
	for (const auto& g : summary.topDuplicateGroups)
		logger->info("rtgi: BLAS 重复组: hash {:016x} × {}（代表 asset {} / {} 三角形 / "
			"单副本 {} B / 可省 {} B）", g.geometryHash, g.count, g.representativeAssetId,
			g.triangleCount, g.bytesPerCopy, g.savingBytes);
}

/**
 * 启动期 BLAS compaction：读回压缩尺寸 → 对变小的 BLAS 建新 `AsEntry` 并批量 copy →
 * 替换 `entries` + 回写 `blasAddresses` + 打 INFO 汇总。
 *
 * 只处理 `buildBlas` 建出的静态 BLAS（`entries`）；动态 BLAS 走 `eAllowUpdate` 逐帧 refit，
 * 不参与压缩（`buildDynamicBlas` 已显式不带 `eAllowCompaction`）。
 */
std::expected<void, Error> compactStaticBlas(Knodax::DeviceContext& device,
	Knodax::Resources& resources, std::vector<BlasEntry>& entries,
	std::vector<uint64_t>& blasAddresses, vk::DeviceSize& backingBytes,
	const vk::raii::QueryPool& queryPool) {
	const uint32_t count = static_cast<uint32_t>(entries.size());
	auto compacted = readCompactedSizes(device, queryPool, count);
	if (!compacted)
		return std::unexpected(std::move(compacted).error());
	vk::DeviceSize savedBytes = 0;
	const auto candidates = chooseCompactionCandidates(entries, *compacted, savedBytes);
	const vk::DeviceSize beforeBytes = backingBytes;
	vk::DeviceSize afterBytes = beforeBytes;
	const uint64_t startNs = steadyNowNs();
	if (!candidates.empty()) {
		auto replacements = createCompactedEntries(device, resources, entries, candidates,
			*compacted);
		if (!replacements)
			return std::unexpected(std::move(replacements).error());
		if (auto applied = applyCompactedEntries(device, entries, blasAddresses, candidates,
			*replacements); !applied)
			return std::unexpected(std::move(applied).error());
		afterBytes = beforeBytes - savedBytes;
		backingBytes = afterBytes;
	}
	logBlasCompaction(count, candidates.size(), beforeBytes, afterBytes, startNs);
	logBlasAccounting(entries);
	return {};
}

}  // namespace Knodax
