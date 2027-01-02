module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
module model_importer:impl;
import kdxentt;
import kdxglm;
import kdxfmt;

import model_importer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :blas;           // 索引化 BLAS 源上传分区（model_importer:blas）
import kdxstd;
import kdxvk;
import kdxlogger;
import render_mode;   // materialClassOf（RenderMode → MaterialClass 纯数值派生）
import diagnostics;  // vtx_canary 诊断单例（configs/diagnostics.lua）
import vkerror;
import VmaRaii;
import vk_device;
import vk_resources;
import asset_table;
import asset_cache;   // assetCacheKey（几何内容哈希：BLAS 对账找重复几何）
import scene_context;
import gltf_loader;
import model_types_generated;

namespace Knodax {

// model_importer 实现单元（2026-09-02 编译提速 A 方案）：两个导出函数的函数体 +
// 文件级 static 辅助整体迁出——接口 TU 只留声明，大函数体 AST 不再序列化进 BMI；
// 本单元是叶子（无人 import），编译完全并行、不上关键路径。
// 设计语义注释留在接口声明处。

/**
 * per-primitive 块映射（Phase 4 批次 2 分块拼接）：chunk = 所属 16MB 块下标，
 * offset = 该 primitive 首顶点在块内的字节偏移（进 scene data ObjectDraw 表的
 * vertexOffset（Phase 7b+；原 push constant DrawArgs.vertexOffset），model.mesh.slang Load 前缀）。
 */
struct ChunkPrim { uint32_t chunk; uint32_t offset; };

/**
 * 顶点读回金丝雀：configs/diagnostics.lua vtx_canary=true 时读回拼接 buffer 顶点数据比对
 * CPU，确认上传保真度（数据错 = 上传/memcpy 问题；数据对 = 读取/shader 侧）。逐
 * primitive 读回首顶点 32B（自其块内偏移 primChunk[i].offset——查全部非零偏移），每
 * primitive 一个 staging 槽（32B），vkCmdCopyBuffer 拷进 staging 回读比对（独立 cmd +
 * fence，启动期一次 GPU 停顿）；PASS/FAIL 只打日志，不影响上传结果。
 * @param vkDevice 设备层（graphics 命令池 / 队列 / fence）
 * @param res 资源层（VMA 分配器：staging 回读缓冲）
 * @param model CPU 侧模型（比对源：每 primitive 顶点前 32B）
 * @param chunkBuffers 逐块顶点 buffer（读回源）
 * @param primChunk 逐 primitive (块下标, 块内偏移) 映射
 */
static void verifyVertexUpload(Knodax::DeviceContext& vkDevice, Knodax::Resources& res,
	const Knodax::GltfModel& model, const std::vector<std::shared_ptr<VmaBuffer>>& chunkBuffers,
	const std::vector<ChunkPrim>& primChunk) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	auto& device = vkDevice.getDevice();
	const uint32_t chunkCount = static_cast<uint32_t>(chunkBuffers.size());
	const uint32_t primitiveCount = static_cast<uint32_t>(model.primitives.size());
	// staging（sizeof(ModelVertex)/primitive，Phase 8 方案 A 后 = 48B 覆盖含 tangent 全顶点）
	constexpr vk::DeviceSize kVertBytes = sizeof(ModelVertex);
	const vk::DeviceSize total = static_cast<vk::DeviceSize>(primitiveCount) * kVertBytes;
	vk::BufferCreateInfo si{};
	si.size = total;
	si.usage = vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eStorageBuffer;
	si.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo ai{};
	ai.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
	ai.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
	VmaAllocationInfo ad;
	auto sr = res.getAllocator().createBuffer(si, ai, &ad, "model_importer/vertex_staging");
	if (!sr) {
		logger->error("vtx canary: staging alloc FAIL");
		return;
	}
	auto staging = std::move(*sr);
	auto cmdAlloc = device.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto cmd = std::move(cmdAlloc[0]);
	cmd.begin(vk::CommandBufferBeginInfo{});
	// 每 primitive 读回首顶点（一整顶点）自其块内偏移（primChunk[i].offset）——查全部非零偏移
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		const VkBufferCopy region{primChunk[i].offset, static_cast<vk::DeviceSize>(i) * kVertBytes, kVertBytes};
		::vkCmdCopyBuffer(*cmd, **chunkBuffers[primChunk[i].chunk], *staging, 1, &region);
	}
	cmd.end();
	auto fence = vk::raii::Fence(device, vk::FenceCreateInfo{});
	VkCommandBuffer cb = *cmd;
	VkSubmitInfo submitInfo{};
	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &cb;
	::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &submitInfo, *fence);
	if (device.waitForFences(*fence, true, UINT64_MAX) != vk::Result::eSuccess) {
		logger->error("vtx canary: waitForFences failed");
		return;
	}
	// 回读失效（债-225）：GPU_TO_CPU 不保证 host coherent；fence 之后、memcmp 之前必须 invalidate。
	(void)staging.invalidate();
	uint8_t* back = static_cast<uint8_t*>(ad.pMappedData);
	bool allPass = true;
	uint32_t failCount = 0;
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		const uint8_t* cpu = reinterpret_cast<const uint8_t*>(model.primitives[i].vertices.data());
		const bool pass = std::memcmp(back + i * kVertBytes, cpu, kVertBytes) == 0;
		if (!pass) {
			++failCount;
			allPass = false;
			if (failCount <= 8)
				logger->info("vtx canary prim {} (chunk {} off {:x}): FAIL (cpu={:08x} gpu={:08x})",
					i, primChunk[i].chunk, primChunk[i].offset,
					*reinterpret_cast<const uint32_t*>(cpu),
					*reinterpret_cast<const uint32_t*>(back + i * kVertBytes));
		}
	}
	logger->info("vtx canary: {} ({}/{} primitives, {} chunks)",
		allPass ? "ALL PASS" : "FAIL", primitiveCount - failCount, primitiveCount, chunkCount);
}

/** 分块粒度：每模型 primitive 拼成 ≤16MB 块，每块一个 BDA buffer + descriptor + heap slot。 */
constexpr vk::DeviceSize kVertexChunkBytes = 16ull * 1024 * 1024;

/** ① 分块：算 per-primitive (块序号, 块内偏移) + 每块总字节（16MB 边界，块序连续分配）。 */
static std::pair<std::vector<ChunkPrim>, std::vector<vk::DeviceSize>> computeChunks(
	const Knodax::GltfModel& model, uint32_t primitiveCount) {
	std::vector<ChunkPrim> primChunk(primitiveCount);
	std::vector<vk::DeviceSize> chunkBytes;
	vk::DeviceSize curOffset = 0;
	uint32_t curChunk = 0;
	chunkBytes.push_back(0);
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		const vk::DeviceSize primBytes =
			static_cast<vk::DeviceSize>(model.primitives[i].vertices.size()) * sizeof(ModelVertex);
		if (curOffset > 0 && curOffset + primBytes > kVertexChunkBytes) {
			++curChunk;
			curOffset = 0;
			chunkBytes.push_back(0);
		}
		primChunk[i] = {curChunk, static_cast<uint32_t>(curOffset)};
		curOffset += primBytes;
		chunkBytes[curChunk] += primBytes;
	}
	return {std::move(primChunk), std::move(chunkBytes)};
}

/** ② 单块上传：建 BDA buffer + 按块内偏移写入块内 primitive 顶点 + 分配并校验 heap slot
 *（= expectedGeometrySlot 契约）+ 写 descriptor；块序连续分配，经 chunkBuffers/chunkSlots 回填。 */
static std::expected<void, Error> uploadChunk(Knodax::DeviceContext& vkDevice, Knodax::Resources& res,
	Knodax::AssetTable& assets, const Knodax::GltfModel& model, uint32_t primitiveCount,
	const std::vector<ChunkPrim>& primChunk, const std::vector<vk::DeviceSize>& chunkBytes,
	uint32_t c, std::vector<std::shared_ptr<VmaBuffer>>& chunkBuffers,
	std::vector<uint32_t>& chunkSlots) {
	auto& device = vkDevice.getDevice();
	auto& heap = res.getDescriptorHeap();
	vk::BufferCreateInfo bufferInfo{};
	bufferInfo.size = chunkBytes[c];
	vk::BufferUsageFlags usage = vk::BufferUsageFlagBits::eShaderDeviceAddress |
		vk::BufferUsageFlagBits::eStorageBuffer;
	// RTGI 批 1：加速结构构建的输入 buffer 按规范必须带这个位
	//（VUID-vkCmdBuildAccelerationStructuresKHR-geometry-03673：triangles.vertexData / indexData /
	//  transformData 的来源 buffer 的 usage 都要含它）。⚠ 违反它落在**校验层报错**那一档（是条
	//   VUID），驱动本身可能照收 ⟹ 本仓**没有**实测过缺位时的反应，别把"缺位也能跑"读成"合法"。
	// 🔴 门关时**不进这个分支** ⟹ usage 与加位前逐位相同（回归锚点：门关态截图不变）。
	// ⚠ 本函数只管最终几何块；上面 verifyVertexUpload 里的回读 staging（eTransferDst）
	//   不是 AS 构建输入，**不挂**这个位。
	if (vkDevice.rtgiEnabled())
		usage |= vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR;
	bufferInfo.usage = usage;
	bufferInfo.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo allocInfo{};
	allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
		VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocData;
	auto bufResult = res.getAllocator().createBufferWithAddress(device, bufferInfo, allocInfo, &allocData,
		"model_importer/vertex_index");
	if (!bufResult)
		return std::unexpected(std::move(bufResult).error());
	auto buffer = std::move(*bufResult);
	char* mapped = static_cast<char*>(allocData.pMappedData);
	// 块内 primitive 按块内偏移写入
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		if (primChunk[i].chunk != c)
			continue;
		const auto& vertices = model.primitives[i].vertices;
		std::memcpy(mapped + primChunk[i].offset, vertices.data(),
			static_cast<vk::DeviceSize>(vertices.size()) * sizeof(ModelVertex));
	}
	const uint32_t expectedSlot = assets.expectedGeometrySlot(heap.getReservedSlots());
	auto slotResult = res.allocSlot(Knodax::SlotSegment::Geometry, "model.vertices.chunk");
	if (!slotResult)
		return std::unexpected(std::move(slotResult).error());
	const uint32_t slot = *slotResult;
	if (slot != expectedSlot)
		return std::unexpected(Error{ErrorCode::DescriptorSlotOutOfBounds,
			fmt::format("heap slot layout drift: model.vertices.chunk[{}] (slot {} != expected {})",
				c, slot, expectedSlot)});
	auto slotAddr = heap.getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	vk::DeviceAddressRangeEXT range{buffer.getDeviceAddress(), chunkBytes[c]};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	vk::HostAddressRangeEXT dst{*slotAddr, heap.getDescriptorSize()};
	device.writeResourceDescriptorsEXT(desc, dst);
	chunkBuffers[c] = std::make_shared<VmaBuffer>(std::move(buffer));
	chunkSlots[c] = slot;
	assets.incrementGeometrySlotCount();
	return {};
}

/** ③ 注册 per-primitive 资产记录（所在块的 shared_ptr + 块 slot + 块内偏移），返回 primitive 序 assetIds。 */
static std::vector<uint32_t> registerPrimAssets(Knodax::AssetTable& assets, const Knodax::GltfModel& model,
	std::vector<std::shared_ptr<VmaBuffer>>& chunkBuffers, const std::vector<uint32_t>& chunkSlots,
	const std::vector<ChunkPrim>& primChunk, uint32_t primitiveCount) {
	std::vector<uint32_t> assetIds;
	assetIds.reserve(primitiveCount);
	for (uint32_t i = 0; i < primitiveCount; ++i) {
		const auto& prim = model.primitives[i];
		const uint32_t id = assets.addMesh(chunkBuffers[primChunk[i].chunk], chunkSlots[primChunk[i].chunk],
			prim.triangleCount, primChunk[i].offset, prim.visibility);
		// BLAS 对账的内容键：与烘焙缓存同一套 assetCacheKey（FNV 字折叠 + size），
		// 哈希对象是 CPU ModelVertex 字节（设备地址不参与；同一内容跨机得同一个值）。
		if (!prim.vertices.empty()) {
			const auto key = assetCacheKey(
				reinterpret_cast<const uint8_t*>(prim.vertices.data()),
				prim.vertices.size() * sizeof(ModelVertex));
			assets.bindGeometryHash(id, key.hash);
		}
		// doubleSided 的背面副本只给光栅 cull-back 用；RT 命中法向由 rtgiHitNormal 按射线来向翻，
		// BLAS 只建原始正面前缀（顶点也是前 3× 段，与 primitiveIndex 寻址一致）。
		if (prim.frontTriangleCount != 0u)
			assets.bindBlasTopology(id, prim.frontTriangleCount, prim.frontTriangleCount * 3u);
		assetIds.push_back(id);
	}
	return assetIds;
}

/**
 * 骨骼动画 B1a：独立蒙皮顶点流上传（只为 joints 非空的 primitive 调一次）。
 * 每顶点 16B = `SkinVertex{u16vec4 joints, u16vec4 weights}`（loader 已把权重整数归一化到
 * 四项和恰 65535，并按 jointCount 校验下标）。device-local BDA buffer，staging 一次性拷贝；
 * **不领 heap slot / 不写任何描述符**：B1b 用 BDA 直读（同 rtgi_probe_grid 已验证的路），
 * 这样静态路径的几何段槽序、描述符与五条 mesh shader 一行不动。
 */
static std::expected<std::pair<std::shared_ptr<VmaBuffer>, uint64_t>, Error>
uploadSkinVertexStream(Knodax::DeviceContext& vkDevice, Knodax::Resources& res,
	const Knodax::GltfPrimitive& prim) {
	auto& device = vkDevice.getDevice();
	std::vector<SkinVertex> packed(prim.joints.size());
	for (size_t v = 0; v < prim.joints.size(); ++v)
		packed[v] = SkinVertex{prim.joints[v], prim.weights[v]};
	const vk::DeviceSize bytes = static_cast<vk::DeviceSize>(packed.size()) * sizeof(SkinVertex);

	vk::BufferCreateInfo si{};
	si.size = bytes;
	si.usage = vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eShaderDeviceAddress;
	VmaAllocationCreateInfo sai{};
	sai.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	sai.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
		VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo sinfo{};
	auto stageResult = res.getAllocator().createBufferWithAddress(device, si, sai, &sinfo,
		"model_importer/skin_staging");
	if (!stageResult)
		return std::unexpected(std::move(stageResult).error());
	auto staging = std::move(*stageResult);
	std::memcpy(sinfo.pMappedData, packed.data(), bytes);

	vk::BufferCreateInfo bi{};
	bi.size = bytes;
	bi.usage = vk::BufferUsageFlagBits::eStorageBuffer |
		vk::BufferUsageFlagBits::eShaderDeviceAddress | vk::BufferUsageFlagBits::eTransferDst;
	bi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo bai{};
	bai.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto bufResult = res.getAllocator().createBufferWithAddress(device, bi, bai, nullptr,
		"model_importer/skin_vertices");
	if (!bufResult)
		return std::unexpected(std::move(bufResult).error());
	auto buffer = std::move(*bufResult);
	const uint64_t address = buffer.getDeviceAddress();

	auto cmdAlloc = device.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	auto cmd = std::move(cmdAlloc[0]);
	cmd.begin(vk::CommandBufferBeginInfo{});
	const VkBufferCopy region{0, 0, bytes};
	::vkCmdCopyBuffer(*cmd, *staging, *buffer, 1, &region);
	cmd.end();
	auto fence = vk::raii::Fence(device, vk::FenceCreateInfo{});
	VkCommandBuffer cb = *cmd;
	VkSubmitInfo submitInfo{};
	submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &cb;
	::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &submitInfo, *fence);
	if (device.waitForFences(*fence, true, UINT64_MAX) != vk::Result::eSuccess)
		return std::unexpected(Error{ErrorCode::Unknown,
			"skin vertex staging copy: waitForFences failed"});
	return std::make_pair(std::make_shared<VmaBuffer>(std::move(buffer)), address);
}

/**
 * 骨骼动画 C1：从展开后的 `ModelVertex` 抽 position 副本（12B/顶点，与 BLAS 顶点格式同形）。
 * 拆的判据 = 数据流方向：只做「48B 顶点 → 12B position」的投影，不碰 GPU / 不碰 skinIndex；
 * 调用方拿它喂 CPU 蒙皮与动态 BLAS 的绑定姿态。
 */
std::vector<glm::vec3> makeBindPositions(const std::vector<ModelVertex>& vertices) {
	std::vector<glm::vec3> out;
	out.reserve(vertices.size());
	for (const auto& v : vertices)
		out.push_back(v.position);
	return out;
}

[[nodiscard]] std::expected<std::vector<uint32_t>, Error> uploadModelMeshes(
	Knodax::DeviceContext& vkDevice, Knodax::Resources& res, Knodax::AssetTable& assets,
	const Knodax::GltfModel& model) {
	auto* logger = KDXLogger::getInstance();

	const uint32_t primitiveCount = static_cast<uint32_t>(model.primitives.size());

	// Phase 4 批次 2 分块拼接：每模型 primitive 拼成 16MB 块，每块一个 BDA buffer +
	// 一个 descriptor + 一个 heap slot（cottage 392 primitive 顶点 slot → 6 块）。分块的
	// 动机是 **heap slot 收敛以服务业管线去重**（D5：条目 = 块数 × 纹理 slot），非规避
	// cottage artifact——artifact 根因 2026-08-30 定位为 gltf_loader uv 越界读（与 range
	// 尺寸/分块无关，见 git:phase4_plan.md 批次 2 定案注记）。每块仍被同块内 primitive 共享
	// vertex slot。per-primitive：heapSlot = 所在块的 slot，vertexOffset = 块内字节偏移（进 push constant）。
	// 几何段 slot 契约 = expectedGeometrySlot()（违例 = 契约漂移）。

	// ① 分块：per-primitive (块序号, 块内偏移) + 每块总字节
	auto [primChunk, chunkBytes] = computeChunks(model, primitiveCount);
	const uint32_t chunkCount = static_cast<uint32_t>(chunkBytes.size());

	// ② 每块一个 buffer + 一个 slot（descriptor range = 块大小）；块序连续分配
	std::vector<std::shared_ptr<VmaBuffer>> chunkBuffers(chunkCount);
	std::vector<uint32_t> chunkSlots(chunkCount);
	for (uint32_t c = 0; c < chunkCount; ++c)
		if (auto chunk = uploadChunk(vkDevice, res, assets, model, primitiveCount, primChunk, chunkBytes,
		        c, chunkBuffers, chunkSlots); !chunk)
			return std::unexpected(std::move(chunk).error());

	// ③ 注册 per-primitive 资产记录（所在块的 shared_ptr + 块 slot + 块内偏移）
	auto assetIds = registerPrimAssets(assets, model, chunkBuffers, chunkSlots, primChunk, primitiveCount);
	if (auto bound = uploadAndBindBlasSources(vkDevice, res, assets, model, assetIds); !bound)
		return std::unexpected(std::move(bound).error());

	// 骨骼动画 B1a：骨架/动画 bundle 一次/模型（**值拷贝**，不存 GltfModel*——UploadedAssets
	// 是 main 装配层局部，生命周期不可依赖）。无骨架模型不建记录、下标保持 kInvalidIndex。
	uint32_t skeletalIndex = kInvalidIndex;
	if (!model.skeletons.empty())
		skeletalIndex = assets.addSkeletalData(ModelSkeletalData{
			.nodes = model.nodes, .skeletons = model.skeletons, .animations = model.animations});
	// 逐 primitive 回填蒙皮引用：全部 primitive 都指向该模型的 bundle（非蒙皮 skinIndex=-1），
	// 只给 joints 非空者上传独立 16B/顶点 BDA 流。畸形组合 = 响亮拒绝，不静默少蒙皮。
	for (size_t i = 0; i < assetIds.size(); ++i) {
		const auto& prim = model.primitives[i];
		if (prim.joints.empty()) {
			assets.bindSkinToAsset(assetIds[i], skeletalIndex, prim.skinIndex, nullptr, 0, 0);
			continue;
		}
		if (prim.weights.size() != prim.joints.size() || prim.skinIndex < 0 ||
			static_cast<size_t>(prim.skinIndex) >= model.skeletons.size())
			return std::unexpected(Error{ErrorCode::Unknown,
				fmt::format("skin primitive {} has invalid joints/weights or skinIndex {}", i,
					prim.skinIndex)});
		const uint32_t jointCount =
			static_cast<uint32_t>(model.skeletons[prim.skinIndex].joints.size());
		auto stream = uploadSkinVertexStream(vkDevice, res, prim);
		if (!stream)
			return std::unexpected(std::move(stream).error());
		assets.bindSkinToAsset(assetIds[i], skeletalIndex, prim.skinIndex,
			std::move(stream->first), stream->second, jointCount);
		// C1：CPU 侧蒙皮输入 = loader 平行数组的值拷（**不额外上传 GPU**，与上面那条 16B
		// 流是同一份数据的两种消费者）。三枚数组等长 = vertexCount，由 loader 的不变量保证；
		// 不等长时 animationSystem 的 skinPositions 会返回空并跳过该实例（不 UB）。
		assets.bindSkinCpuData(assetIds[i],
			std::make_shared<const std::vector<glm::vec3>>(makeBindPositions(prim.vertices)),
			std::make_shared<const std::vector<glm::u16vec4>>(prim.joints),
			std::make_shared<const std::vector<glm::u16vec4>>(prim.weights));
	}
	if (logger)
		logger->info("model: {} primitives → {} 块拼接顶点 buffer (每块 ≤{}KB) / {} heap slot",
			primitiveCount, chunkCount, kVertexChunkBytes / 1024, chunkCount);
	if (diagnostics().vtxCanary)
		verifyVertexUpload(vkDevice, res, model, chunkBuffers, primChunk);
	return assetIds;
}

/** 解析某 primitive 材质引用的纹理资产 id（baseColorTexture 的 image → 纹理 id）：取任一"该图 +
 * 有 uv"的 primitive 的 textureId（image 去重缓存保证同图同资产）；缺纹理/无内嵌数据/全模型无 uv
 * 可用 → kInvalidTextureId（有效选择 = 白，见 MaterialAsset 注释）。 */
static uint32_t resolveMaterialTexture(const Knodax::GltfModel& model, size_t n,
	std::span<const uint32_t> primitiveTextureIds, size_t primIndex) {
	const auto& prim = model.primitives[primIndex];
	if (prim.baseColorTextureIndex < 0 || model.images[prim.baseColorTextureIndex].data.empty())
		return kInvalidTextureId;
	for (size_t j = 0; j < n; ++j)
		if (model.primitives[j].baseColorTextureIndex == prim.baseColorTextureIndex &&
			model.primitives[j].hasUv)
			return primitiveTextureIds[j];
	return kInvalidTextureId;
}

/** 解析某 primitive 材质引用的 ORM 纹理资产 id（与 baseColor 同口径：按 image + 有 uv 取
 * 首个上传 id；缺纹理/无内嵌数据/全模型无 uv → kInvalidTextureId = 命中处按白 (1,1,1) 回落）。 */
static uint32_t resolveMaterialOrmTexture(const Knodax::GltfModel& model, size_t n,
	std::span<const uint32_t> primitiveOrmTextureIds, size_t primIndex) {
	const auto& prim = model.primitives[primIndex];
	if (prim.metallicRoughnessTextureIndex < 0
		|| model.images[prim.metallicRoughnessTextureIndex].data.empty())
		return kInvalidTextureId;
	for (size_t j = 0; j < n; ++j)
		if (model.primitives[j].metallicRoughnessTextureIndex == prim.metallicRoughnessTextureIndex
			&& model.primitives[j].hasUv)
			return primitiveOrmTextureIds[j];
	return kInvalidTextureId;
}

/** 材质资产注册（按 materialIndex 去重；-1 = 无材质 → 默认材质 {白 baseColor, 无纹理, OPAQUE}）：
 * 每个 materialIndex 取首个 primitive 为字段样本，解析其纹理后 addMaterial，返回 materialIndex→资产 id。 */
static std::map<int, uint32_t> buildMaterialAssets(Knodax::AssetTable& assets,
	const Knodax::GltfModel& model, size_t n, std::span<const uint32_t> primitiveTextureIds,
	std::span<const uint32_t> primitiveOrmTextureIds) {
	std::map<int, uint32_t> materialOfIndex;
	std::map<int, size_t> firstPrimOfIndex;  // 每个 materialIndex 的首个 primitive（取字段样本）
	for (size_t i = 0; i < n; ++i)
		firstPrimOfIndex.emplace(model.primitives[i].materialIndex, i);
	for (const auto& [index, first] : firstPrimOfIndex) {
		const auto& prim = model.primitives[first];
		const uint32_t textureId = resolveMaterialTexture(model, n, primitiveTextureIds, first);
		const uint32_t ormTextureId
			= resolveMaterialOrmTexture(model, n, primitiveOrmTextureIds, first);
		// 指定初始化（AGENTS 项目哲学 2 / 债-118：位置式聚合初始化对加字段/换序全部静默）：
		// 字段名逐个写出来，P1 新增的两枚（materialExtensions / normalConventionDx）不会错位。
		materialOfIndex[index] = assets.addMaterial(MaterialAsset{
			.baseColor = prim.baseColor,
			.textureId = textureId,
			.ormTextureId = ormTextureId,
			.alphaModeBlend = prim.alphaModeBlend,
			.metallic = prim.metallic,
			.roughness = prim.roughness,
			.unlit = prim.unlit,
			.emissive = prim.emissive,
			.alphaModeMask = prim.alphaModeMask,
			.alphaCutoff = prim.alphaCutoff,
			.doubleSided = prim.doubleSided,
			.materialClass = materialClassOf(prim.renderMode),
			.materialExtensions = prim.materialExtensions,
			.normalConventionDx = prim.normalConventionDx,
			// 数值渲染模式逐字段搬运（装载边界已解析一次；下游只消费 renderMode 派生）
			.renderMode = prim.renderMode,
			.wetFilm = prim.wetFilm,
		});
	}
	return materialOfIndex;
}

/** per-primitive 材质引用解析 + 一致性金丝雀（glTF 格式保证同 materialIndex = 同材质字段：
 * baseColorFactor/alphaMode/metallicFactor/roughnessFactor/unlit 扩展/emissiveFactor/扩展参数/
 * 法线约定；违例 = loader bug，启动期直接报错，不静默带病渲染）。不校验 textureId：材质可引用
 * 有数据的 image 但全部 primitive 无 uv（有效纹理 = 白），该投影含 per-primitive 的 hasUv，
 * 不是材质级格式保证。返回 primitive 序 material id。 */
static std::vector<uint32_t> checkMaterialConsistency(Knodax::AssetTable& assets,
	const Knodax::GltfModel& model, size_t n, std::map<int, uint32_t>& materialOfIndex) {
	std::vector<uint32_t> primitiveMaterialIds(n);
	for (size_t i = 0; i < n; ++i) {
		const auto& prim = model.primitives[i];
		const auto& mat = assets.getMaterial(materialOfIndex[prim.materialIndex]);
		if (mat.baseColor != prim.baseColor || mat.alphaModeBlend != prim.alphaModeBlend ||
			mat.metallic != prim.metallic || mat.roughness != prim.roughness ||
			mat.unlit != prim.unlit || mat.emissive != prim.emissive ||
			mat.alphaModeMask != prim.alphaModeMask || mat.alphaCutoff != prim.alphaCutoff ||
			mat.doubleSided != prim.doubleSided ||
			mat.materialClass != materialClassOf(prim.renderMode) ||
			// P1：扩展参数与法线约定也必须在两侧一致（同 materialIndex = 同材质字段是
			// glTF 格式保证；漂了 = loader 或投影的 bug，启动期直接报错）
			mat.materialExtensions != prim.materialExtensions ||
			mat.normalConventionDx != prim.normalConventionDx ||
			// 数值渲染模式 / 水膜同样必须两侧一致（同 materialIndex = 同材质字段是 glTF 格式保证；
			// 漂了 = 投影或搬运的 bug，启动期直接报错，不静默带病渲染）
			mat.renderMode != prim.renderMode || mat.wetFilm != prim.wetFilm) {
			throw std::runtime_error(fmt::format(
				"glTF material inconsistency: primitive {} (materialIndex {})", i, prim.materialIndex));
		}
		primitiveMaterialIds[i] = materialOfIndex[prim.materialIndex];
	}
	return primitiveMaterialIds;
}

// 模型 → ECS：场景根（Relationship parent = null；Bounds 组件 = 模型整体包围球）
// + 每 primitive 一个 entity（Transform/MeshRef{asset}/MaterialRef{material}，Relationship parent 挂根）。
// assetIds / primitiveTextureIds 均与 model.primitives 下标对齐（uploadModelMeshes /
// uploadModelTextures 返回，上传顺序 = primitive 顺序）。
// Phase 2 无层级嵌套：node 变换在 gltf_loader 里已扁平化为 translation，绝对层 = local 复合根位姿。
// 包围球经 Bounds 组件进 registry，由 boundsSystem 聚合进 SceneBounds（自适应 near/far，
// 见 ecs.cppm）。
// 批次 2：材质资产注册（按 glTF materialIndex 去重，-1 = 无材质 → 默认材质）+ MaterialRef
// 真引用（E5.3）——材质身份（baseColor/textureId/alphaMode）收敛进资产表，纹理→primitive
entt::entity registerScene(entt::registry& rg, const Knodax::GltfModel& model,
	std::span<const uint32_t> assetIds, std::span<const uint32_t> primitiveTextureIds,
	std::span<const uint32_t> primitiveOrmTextureIds,
	Knodax::Resources&, Knodax::AssetTable& assets, const glm::dmat4& rootTransform,
	const glm::dvec3& motionPerFrame, std::string_view visibilityGroup) {
	auto sceneRoot = rg.create();
	rg.emplace<Relationship>(sceneRoot);  // parent = null（根）；children 不存储（单向，E5.2）
	// 场景根位姿（Phase 6 批次 5：多模型场景 entity 级 transform）：根 local =
	// rootTransform；Bounds 球心随根变换、半径乘均匀缩放分量（列 0 长度）
	auto& rootTf = rg.emplace<Transform>(sceneRoot);
	// local 仍是 float（节点局部 = 资产局部空间，与世界原点无关，裁决 → scene_context 的 Transform 注释）
	rootTf.local = glm::mat4(rootTransform);
	// 绝对层**直接吃 double**（批 3 第二刀）：旧形态 `glm::dmat4(rootTransform)` 吃的是已经
	// 收窄成 float 的根矩阵 ⟹ 类型是 double、精度还是 float（1e6 处 ULP = 0.0625 m）。
	// 判据 = tests/test_root_transform_absolute.cppm（保真度 + 顺序同构 + 生产点落库三组）。
	rootTf.absolute = rootTransform;
	// D 批刚性激励（零位移不挂组件 = 旧场景逐位不变）。base 存注册时的绝对矩阵，
	// animationSystem 每帧按帧号从 base 重算，不在上一帧结果上累加。
	if (motionPerFrame != glm::dvec3(0.0))
		rg.emplace<RigidMotion>(sceneRoot, RigidMotion{.deltaPerFrame = motionPerFrame,
			.baseAbsolute = rootTf.absolute});
	// 债-219 刀D：包围球中心/尺度全程 double（不再收窄 float）；大世界根平移下球心不再被
	// float32 的 ULP 量化（1e6 处 0.0625 m / 1 AU 处 ~16 km）。半径仍是 float 契约。
	const double rootScale = glm::length(glm::dvec3(rootTransform[0]));
	const glm::dvec3 boundsCenter = glm::dvec3(
		rootTransform * glm::dvec4(glm::dvec3(model.bounds.center), 1.0));
	rg.emplace<Bounds>(sceneRoot, boundsCenter,
		static_cast<float>(static_cast<double>(model.bounds.radius) * rootScale));

	const size_t n = model.primitives.size();

	// 材质资产注册（按 materialIndex 去重；-1 = 无材质 → 默认材质）+ per-primitive 材质引用
	// 一致性金丝雀（语义与被抽出的 buildMaterialAssets / checkMaterialConsistency 注释一致）
	auto materialOfIndex = buildMaterialAssets(assets, model, n, primitiveTextureIds,
		primitiveOrmTextureIds);
	auto primitiveMaterialIds = checkMaterialConsistency(assets, model, n, materialOfIndex);

	{
		auto* logger = KDXLogger::getInstance();
		uint32_t texturedMaterials = 0;
		for (uint32_t i = 0; i < assets.materialSize(); ++i)
			if (assets.getMaterial(i).textureId != kInvalidTextureId) texturedMaterials++;
		if (logger)
			logger->info("materials: {} 资产（{} 带纹理引用），{} primitive",
				assets.materialSize(), texturedMaterials, n);
	}

	for (size_t i = 0; i < n; ++i) {
		const auto& prim = model.primitives[i];
		auto e = rg.create();

		glm::mat4 local = prim.nodeWorld;  // Phase 7：node 世界矩阵（TRS + 父链，loader 合成，不烘顶点）
		auto& tf = rg.emplace<Transform>(e);
		tf.local = local;  // 资产局部空间，保持 float（理由 → scene_context 的 Transform 注释）
		// 根位姿复合（批次 5；identity = 旧行为）：**在 double 域乘**（批 3 第二刀）——旧形态
		// `glm::dmat4(rootTransform * local)` 是 float 域乘完再无损提升，1e6 工作点上 node 的
		// 小平移会被圆掉（实测：root = T(1e6)、local.tx = 0.03125 ⟹ float 域复合读回**恰 0**）。
		// local 的无损提升不引入任何舍入（float→double 精确），复合只发生一次收窄（在渲染消费处）。
		tf.absolute = rootTransform * glm::dmat4(local);
		if (motionPerFrame != glm::dvec3(0.0))
			rg.emplace<RigidMotion>(e, RigidMotion{.deltaPerFrame = motionPerFrame,
				.baseAbsolute = tf.absolute});

		auto& meshRef = rg.emplace<MeshRef>(e);
		meshRef.asset = assetIds[i];
		meshRef.objectSlot = rg.ctx().get<NextObjectSlot>().next++;  // 实例矩阵槽（instancing）
		rg.emplace<MaterialRef>(e).material = primitiveMaterialIds[i];  // 真引用（批次 2，E5.3）
		rg.emplace<Relationship>(e).parent = sceneRoot;
		rg.emplace<CullSphere>(e, prim.bounds.center, prim.bounds.radius);  // Phase 7 批次 4：node-local 剔除球
		// 按层剖视的实体级可见性组：只挂非空组（空 = 旧场景零额外组件 = 逐位不变）。
		if (!visibilityGroup.empty())
			rg.emplace<VisibilityGroup>(e).name = std::string{visibilityGroup};
	}
	return sceneRoot;
}

}  // namespace Knodax
