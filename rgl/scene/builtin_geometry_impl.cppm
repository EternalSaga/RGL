module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（rlvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>
module builtin_geometry:impl;

import builtin_geometry;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vk_device;
import vk_resources;
import asset_table;
import scene_context;
import cube;  // 几何数据源（内容层 → 内容数据，方向正）

namespace RGL {

// uploadBuiltinCube / registerBuiltinCube 定义（架构债务 1 方案 B）：GPU buffer 创建 +
// 描述符写入 + 资产表登记移出接口 TU；接口只留声明，本单元是叶子边。

namespace {

/**
 * 内建几何 = 与模型同规格的 BDA storage buffer（CPU→GPU mapped，创建期一次写满）：
 * eShaderDeviceAddress + eStorageBuffer，VMA CPU_TO_GPU + 常驻映射，创建期 memcpy 写满
 *（几何数据启动期定死，无运行期更新路径）。
 * @param res 资源层（VMA 分配器）
 * @param device 设备（createBufferWithAddress）
 * @param data CPU 源数据（顶点 / 索引数组）
 * @param bytes 字节数（= data 大小）
 * @param name 日志名（如 "cube.vertices"）；同时作债-31 逐分配归因名——台账只存指针不拷贝，
 *        **必须静态存活**（本文件两处调用方均传字符串字面量，新增调用方勿传临时 std::string）
 * @param rtgiOn RTGI 门是否开着（= `DeviceContext::rtgiEnabled()`）。门开才追加
 *        eAccelerationStructureBuildInputReadOnlyKHR——见下方 usage 处的 VUID 说明
 * @return VmaBuffer（带 BDA 设备地址）；失败 Error（VMA buffer 创建）
 */
std::expected<RGL::VmaBuffer, Error> makeGeometryBuffer(RGL::Resources& res,
	vk::raii::Device& device, const void* data, vk::DeviceSize bytes, const char* name, bool rtgiOn) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	vk::BufferUsageFlags usage = vk::BufferUsageFlagBits::eShaderDeviceAddress |
		vk::BufferUsageFlagBits::eStorageBuffer;
	// RTGI 批 1：加速结构构建的输入 buffer 按规范必须带这个位
	//（VUID-vkCmdBuildAccelerationStructuresKHR-geometry-03673：triangles.vertexData / indexData /
	//  transformData 的来源 buffer 的 usage 都要含它）。⚠ 违反它落在**校验层报错**那一档（是条
	//   VUID），驱动本身可能照收 ⟹ 本仓**没有**实测过缺位时的反应，别把"缺位也能跑"读成"合法"。
	// 🔴 门关时**不进这个分支** ⟹ usage 与加位前逐位相同（回归锚点：门关态截图不变）。
	if (rtgiOn)
		usage |= vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
		VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocData;
	auto result = res.getAllocator().createBufferWithAddress(device, info, alloc, &allocData, name);
	if (!result)
		return std::unexpected(std::move(result).error());
	std::memcpy(allocData.pMappedData, data, bytes);
	if (auto* logger = RLLogger::getInstance())
		logger->debug("builtin geometry {}: {}B", name, bytes);
	return std::move(*result);
}

/**
 * 一个几何 heap 槽 + storage buffer 描述符写入（eStorageBuffer，地址范围 = buffer BDA + 字节数）。
 * 期望槽号 = reserved + 已占几何槽数（AssetTable::expectedGeometrySlot），违例 = 几何段中间
 * 插了别的分配 = 契约漂移，直接报 DescriptorSlotOutOfBounds；白纹理契约改由纹理段首槽校验
 *（见 ensureWhiteTexture），不再依赖几何段与纹理段的动态邻接关系。
 * @param res 资源层（统一 slot 分配器 + 资产表几何槽计数）
 * @param device 设备（writeResourceDescriptorsEXT）
 * @param buffer 几何 buffer（设备地址 + 大小 → 描述符地址范围）
 * @param bytes buffer 字节数（= 描述符地址范围长度）
 * @param name slot 日志名
 * @return 领取的绝对 heap 槽号（geometrySlotCount +1）；失败 Error（slot 越界 /
 *   布局漂移 / slot 地址查询失败）
 */
std::expected<uint32_t, Error> allocGeometrySlot(RGL::Resources& res, RGL::AssetTable& assets, vk::raii::Device& device,
	const RGL::VmaBuffer& buffer, vk::DeviceSize bytes, const char* name) {
	auto& heap = res.getDescriptorHeap();
	const uint32_t expectedSlot = assets.expectedGeometrySlot(heap.getReservedSlots());
	auto slotResult = res.allocSlot(RGL::SlotSegment::Geometry, name);
	if (!slotResult)
		return std::unexpected(std::move(slotResult).error());
	if (*slotResult != expectedSlot)
		return std::unexpected(Error{ErrorCode::DescriptorSlotOutOfBounds,
			fmt::format("heap slot layout drift: {} (slot {} != expected {})",
				name, *slotResult, expectedSlot)});
	assets.incrementGeometrySlotCount();
	auto slotAddr = heap.getSlotCpuAddress(*slotResult);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	const vk::DeviceAddressRangeEXT range{buffer.getDeviceAddress(), bytes};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	const vk::HostAddressRangeEXT dst{*slotAddr, heap.getDescriptorSize()};
	device.writeResourceDescriptorsEXT(desc, dst);
	return *slotResult;
}

}  // namespace

std::expected<uint32_t, Error> uploadBuiltinCube(
	RGL::DeviceContext& vkDevice, RGL::Resources& res, RGL::AssetTable& assets) {
	auto& device = vkDevice.getDevice();
	auto* logger = RLLogger::getInstance();

	const vk::DeviceSize vertexBytes =
		static_cast<vk::DeviceSize>(cubeVertices.size() * sizeof(RGL::Vertex));
	const vk::DeviceSize indexBytes =
		static_cast<vk::DeviceSize>(cubeIndices.size() * sizeof(uint32_t));

	const bool rtgiOn = vkDevice.rtgiEnabled();  // 门开才给几何 buffer 挂 AS 构建输入的 usage 位
	auto vertexResult = makeGeometryBuffer(res, device, cubeVertices.data(), vertexBytes, "cube.vertices", rtgiOn);
	if (!vertexResult)
		return std::unexpected(std::move(vertexResult).error());
	auto indexResult = makeGeometryBuffer(res, device, cubeIndices.data(), indexBytes, "cube.indices", rtgiOn);
	if (!indexResult)
		return std::unexpected(std::move(indexResult).error());

	auto vertexSlot = allocGeometrySlot(res, assets, device, *vertexResult, vertexBytes, "cube.vertices");
	if (!vertexSlot)
		return std::unexpected(std::move(vertexSlot).error());
	auto indexSlot = allocGeometrySlot(res, assets, device, *indexResult, indexBytes, "cube.indices");
	if (!indexSlot)
		return std::unexpected(std::move(indexSlot).error());

	const uint32_t assetId = assets.addIndexedMesh(std::move(*vertexResult), *vertexSlot,
		std::move(*indexResult), *indexSlot,
		static_cast<uint32_t>(cubeIndices.size() / 3),
		// stride 取顶点类型本身（RGL::Vertex = 24 字节，**不是** ModelVertex 的 48）；
		// 顶点数取数据源大小（带索引 ⟹ 不等于 triangleCount * 3）。两者都是 AS 构建的输入。
		static_cast<uint32_t>(sizeof(RGL::Vertex)),
		static_cast<uint32_t>(cubeVertices.size()),
		// 索引元素个数取**数据源本身**的大小（上面那个 triangleCount 是它的 /3，两者同源不同值）
		static_cast<uint32_t>(cubeIndices.size()));
	if (logger)
		logger->info("builtin cube: 资产 {} / 顶点槽 {} 索引槽 {} / {} 三角形",
			assetId, *vertexSlot, *indexSlot, cubeIndices.size() / 3);
	return assetId;
}

entt::entity registerBuiltinCube(entt::registry& rg, uint32_t meshAsset,
	uint32_t materialAsset, const glm::dmat4& rootTransform) {
	auto e = rg.create();
	auto& tf = rg.emplace<Transform>(e);
	// local 仍是 float（节点局部 = 资产局部空间，与世界原点无关，裁决 → scene_context 的
	// Transform 注释）；收窄的是「绝对位姿的 float 落库」，不是「绝对层本身」。
	tf.local = glm::mat4(rootTransform);
	// 绝对层**直接吃 double**（批 3 第二刀）：旧形态是 `glm::dmat4(rootTransform)`，而传进来的
	// rootTransform 已经是 float 影子 ⟹ 类型是 double、精度还是 float。判据 =
	// tests/test_root_transform_absolute.cppm「绝对层生产点落库」那条。
	tf.absolute = rootTransform;
	tf.world = glm::mat4(tf.absolute);  // cube 几何已在原点 ±0.5
	glm::vec3 center{0.0f};
	float radius = 0.0f;
	for (const auto& v : cubeVertices)
		radius = std::max(radius, glm::length(glm::vec3(v.position[0], v.position[1], v.position[2])));
	// Bounds::center 仍是 `glm::vec3`（本批不动它的类型，理由 → 交付报告「下一刀的候选」）：
	// 这里改的是**在哪一域乘**（double 域乘完一次性收窄，少一次中间舍入），不是它的分辨率。
	rg.emplace<Bounds>(e, glm::vec3(rootTransform * glm::dvec4(glm::dvec3(center), 1.0)),
		radius * glm::length(glm::vec3(glm::dvec3(rootTransform[0]))));
	auto& meshRef = rg.emplace<MeshRef>(e);
	meshRef.asset = meshAsset;
	meshRef.objectSlot = rg.ctx().get<NextObjectSlot>().next++;
	rg.emplace<MaterialRef>(e).material = materialAsset;
	rg.emplace<CullSphere>(e, center, radius);  // Phase 7 批次 4：node-local 剔除球（原点 ±0.5）
	rg.emplace<Relationship>(e);  // parent = null（根）
	return e;
}

}  // namespace RGL
