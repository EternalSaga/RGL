module;
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
export module model_importer:blas;
import kdxglm;
import kdxfmt;

import model_importer;
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import VmaRaii;
import vk_device;
import vk_resources;
import asset_table;
import asset_cache;   // assetCacheKey（索引化 BLAS 源几何的内容哈希）
import gltf_loader;

// model_importer 的 **索引化 BLAS 源上传分区**（:blas，接口分区，仅 :impl 消费）。
//
// 缝 = 数据流方向：「光栅去索引顶点块怎么上传」归 :impl；本分区只回答「哪些图元值得保留
// 索引化 position-only 源、怎么打包成共享 BDA 分块、几何内容 hash 怎么算并写回 AssetTable」。
// 触发点 = :impl 加完这段后实测 572/500 代码行 + 认知复杂度 26；按职责拆出，公开面零增长
//（主接口不 re-export 本分区）。光栅路径一个字段都不碰；RTGI 门关时整体不调用。

namespace Knodax {

/** 索引化 BLAS 源流的分块粒度（同光栅顶点块；每块 BDA buffer 被多个图元共享）。 */
constexpr vk::DeviceSize kBlasSourceChunkBytes = 16ull * 1024 * 1024;

/** 一个图元在某类源流分块里的位置（chunk 哨兵 UINT32_MAX = 该图元不参与这类流）。 */
struct BlasSpan {
	uint32_t chunk = UINT32_MAX;
	uint32_t offset = 0;
};

/** 单个图元的索引化 BLAS 源布局：position 块内位置、索引块内位置、索引元素个数（0 = 不用）。 */
struct BlasSourceLayout {
	BlasSpan vertex;
	BlasSpan index;
	uint32_t indexCount = 0;
};

/** 一次上传的产物：逐图元布局 + 持有分块生命周期的 shared_ptr（AssetTable 记录按需持有）。 */
struct BlasSourceUpload {
	std::vector<BlasSourceLayout> layout;
	std::vector<std::shared_ptr<VmaBuffer>> vertexChunks;
	std::vector<std::shared_ptr<VmaBuffer>> indexChunks;
};

/** 逐图元字节需求 → (chunk, byteOffset) 布局与每块字节数；0 字节项 = 不参与（chunk 哨兵）。 */
std::pair<std::vector<BlasSpan>, std::vector<vk::DeviceSize>> planBlasSpans(
	const std::vector<vk::DeviceSize>& bytes) {
	std::vector<BlasSpan> spans(bytes.size());
	std::vector<vk::DeviceSize> sizes{0};
	uint32_t chunk = 0;
	vk::DeviceSize cur = 0;
	for (size_t i = 0; i < bytes.size(); ++i) {
		if (bytes[i] == 0u)
			continue;
		if (cur > 0u && cur + bytes[i] > kBlasSourceChunkBytes) {
			++chunk;
			cur = 0;
			sizes.push_back(0);
		}
		spans[i] = BlasSpan{chunk, static_cast<uint32_t>(cur)};
		cur += bytes[i];
		sizes[chunk] += bytes[i];
	}
	return {std::move(spans), std::move(sizes)};
}

/** 建一块 BLAS 源流分块（BDA + AS 构建只读 + host 映射；不领 descriptor heap 槽）。 */
std::expected<std::shared_ptr<VmaBuffer>, Error> createBlasSourceChunk(
	Knodax::DeviceContext& vkDevice, Knodax::Resources& res, vk::DeviceSize bytes, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocData{};
	auto made = res.getAllocator().createBufferWithAddress(vkDevice.getDevice(), info, alloc,
		&allocData, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (allocData.pMappedData == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			fmt::format("{} 的映射指针为空（MAPPED_BIT 没被兑现？）", name)});
	return std::make_shared<VmaBuffer>(std::move(*made));
}

/** 选出「有索引且源顶点数少于展开顶点数」的图元，填 layout.indexCount 与两类流字节数。 */
void markBlasSources(const GltfModel& model, BlasSourceUpload& out,
	std::vector<vk::DeviceSize>& vertexBytes, std::vector<vk::DeviceSize>& indexBytes) {
	const uint32_t primitiveCount = static_cast<uint32_t>(model.primitives.size());
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		const auto& prim = model.primitives[i];
		const uint32_t frontTris = prim.frontTriangleCount != 0u
			? prim.frontTriangleCount : prim.triangleCount;
		const size_t frontIndices = static_cast<size_t>(frontTris) * 3u;
		if (prim.blasPositions.empty() || prim.blasIndices.size() < frontIndices)
			continue;
		if (prim.blasPositions.size() >= frontIndices || frontIndices > UINT32_MAX)
			continue;
		out.layout[i].indexCount = static_cast<uint32_t>(frontIndices);
		vertexBytes[i] = prim.blasPositions.size() * sizeof(glm::vec3);
		indexBytes[i] = frontIndices * sizeof(uint32_t);
	}
}

/** 按每块字节数批量建分块（0 字节块跳过）。 */
std::expected<void, Error> allocateBlasChunks(Knodax::DeviceContext& vkDevice,
	Knodax::Resources& res, const std::vector<vk::DeviceSize>& sizes, const char* name,
	std::vector<std::shared_ptr<VmaBuffer>>& out) {
	for (vk::DeviceSize bytes : sizes) {
		if (bytes == 0u)
			continue;
		auto chunk = createBlasSourceChunk(vkDevice, res, bytes, name);
		if (!chunk)
			return std::unexpected(std::move(chunk).error());
		out.push_back(std::move(*chunk));
	}
	return {};
}

/** 把 CPU 侧源数组写进已建分块，并补齐逐图元 span。 */
void fillBlasChunks(const GltfModel& model, const std::vector<BlasSpan>& vSpans,
	const std::vector<BlasSpan>& iSpans, BlasSourceUpload& out,
	const std::vector<vk::DeviceSize>& vertexBytes,
	const std::vector<vk::DeviceSize>& indexBytes) {
	for (size_t i = 0; i < out.layout.size(); ++i) {
		if (out.layout[i].indexCount == 0u)
			continue;
		const auto& prim = model.primitives[i];
		out.layout[i].vertex = vSpans[i];
		out.layout[i].index = iSpans[i];
		auto* vdst = static_cast<uint8_t*>(out.vertexChunks[vSpans[i].chunk]->getMappedData())
			+ vSpans[i].offset;
		std::memcpy(vdst, prim.blasPositions.data(), static_cast<size_t>(vertexBytes[i]));
		auto* idst = static_cast<uint8_t*>(out.indexChunks[iSpans[i].chunk]->getMappedData())
			+ iSpans[i].offset;
		std::memcpy(idst, prim.blasIndices.data(), static_cast<size_t>(indexBytes[i]));
	}
}

/**
 * 把 `GltfPrimitive::blasPositions/blasIndices` 打包上传成共享分块（每块一块 BDA buffer，
 * 全部 primitive 共享）。只给「有索引且源顶点数少于展开顶点数」的图元建索引化源；其余保持
 * 去索引回落（光栅路径完全不变）。doubleSided 已在 loader 把 `frontTriangleCount` 标成正面前缀，
 * 这里按它裁剪索引数。
 */
std::expected<BlasSourceUpload, Error> uploadBlasSources(
	Knodax::DeviceContext& vkDevice, Knodax::Resources& res, const GltfModel& model) {
	const uint32_t primitiveCount = static_cast<uint32_t>(model.primitives.size());
	BlasSourceUpload out;
	out.layout.resize(primitiveCount);
	std::vector<vk::DeviceSize> vertexBytes(primitiveCount, 0);
	std::vector<vk::DeviceSize> indexBytes(primitiveCount, 0);
	markBlasSources(model, out, vertexBytes, indexBytes);
	auto [vSpans, vSizes] = planBlasSpans(vertexBytes);
	auto [iSpans, iSizes] = planBlasSpans(indexBytes);
	if (auto made = allocateBlasChunks(vkDevice, res, vSizes,
		"model_importer/blas_positions", out.vertexChunks); !made)
		return std::unexpected(std::move(made).error());
	if (auto made = allocateBlasChunks(vkDevice, res, iSizes,
		"model_importer/blas_indices", out.indexChunks); !made)
		return std::unexpected(std::move(made).error());
	fillBlasChunks(model, vSpans, iSpans, out, vertexBytes, indexBytes);
	return out;
}

/** 写回索引化源的几何 hash（position+索引一起算）与 AssetTable 的 BLAS 源字段。 */
void bindBlasSources(AssetTable& assets, const GltfModel& model,
	std::span<const uint32_t> assetIds, const BlasSourceUpload& sources, uint32_t& indexedCount,
	uint64_t& posBytes, uint64_t& indexBytes) {
	for (size_t i = 0; i < assetIds.size(); ++i) {
		const BlasSourceLayout& l = sources.layout[i];
		if (l.indexCount == 0u)
			continue;
		const auto& prim = model.primitives[i];
		const auto posKey = assetCacheKey(
			reinterpret_cast<const uint8_t*>(prim.blasPositions.data()),
			prim.blasPositions.size() * sizeof(glm::vec3));
		const auto idxKey = assetCacheKey(
			reinterpret_cast<const uint8_t*>(prim.blasIndices.data()),
			static_cast<size_t>(l.indexCount) * sizeof(uint32_t));
		const uint64_t parts[4]{posKey.hash, idxKey.hash, posKey.srcSize, idxKey.srcSize};
		assets.bindGeometryHash(assetIds[i],
			assetCacheKey(reinterpret_cast<const uint8_t*>(parts), sizeof(parts)).hash);
		assets.bindBlasIndexedSource(assetIds[i],
			sources.vertexChunks[l.vertex.chunk], l.vertex.offset,
			static_cast<uint32_t>(sizeof(glm::vec3)),
			static_cast<uint32_t>(prim.blasPositions.size()),
			sources.indexChunks[l.index.chunk], l.index.offset, l.indexCount);
		++indexedCount;
		posBytes += prim.blasPositions.size() * sizeof(glm::vec3);
		indexBytes += static_cast<size_t>(l.indexCount) * sizeof(uint32_t);
	}
}

/** 上传索引化 BLAS 源并写回资产表（RTGI 门开时由 uploadModelMeshes 调用；门关早退零分配）。 */
std::expected<void, Error> uploadAndBindBlasSources(DeviceContext& vkDevice, Resources& res,
	AssetTable& assets, const GltfModel& model, std::span<const uint32_t> assetIds) {
	if (!vkDevice.rtgiEnabled())
		return {};
	auto uploaded = uploadBlasSources(vkDevice, res, model);
	if (!uploaded)
		return std::unexpected(std::move(uploaded).error());
	uint32_t indexedCount = 0;
	uint64_t posBytes = 0, indexBytes = 0;
	bindBlasSources(assets, model, assetIds, *uploaded, indexedCount, posBytes, indexBytes);
	if (auto* logger = KDXLogger::getInstance(); logger != nullptr && indexedCount != 0u)
		logger->info("model: BLAS 索引化源 {} primitives / {} 顶点块 / {} 索引块 / "
			"position {:.2f} MiB + index {:.2f} MiB", indexedCount,
			uploaded->vertexChunks.size(), uploaded->indexChunks.size(),
			posBytes / (1024.0 * 1024.0), indexBytes / (1024.0 * 1024.0));
	return {};
}

}  // namespace Knodax
