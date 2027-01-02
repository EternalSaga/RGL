module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；kdxvk 文件头写明的例外，先例 VmaBuffer）
module rt_assembly:tlas;
import kdxglm;
import kdxfmt;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :core;        // 共享内核（分配路 / createAsEntry / emitBuildBarrier / Impl 定义）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import offgraph_sync;  // OffGraphSync / RgSyncEdgeId：逐帧 refit 的模块侧 barrier 走发射账
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import timing_util;  // steadyNowNs / toMs（汇总行的耗时口径）

// rt_assembly 的 **TLAS 流分区**（实现分区，声明全在主接口）：buildTlas + 实例数组排布/写入的
// 三个 helper + 逐实例转置填充。共享内核与 Impl 定义在 :core，BLAS 流在 :impl（拆分预案 → 刀 4 落地）。
// 🔴 TLAS 与 BLAS 同生共死在同一个 RtAssembly 类里（实例数组存 BLAS 设备地址，分开持有 = 人肉析构
// 次序契约）——分区只是**编译边界**，不是两个对象；成员声明顺序（Impl 里 TLAS 排在 entries 之后）
// 才是那条析构次序的机器表达。
namespace Knodax {

namespace {

/**
 * TLAS 的几何描述：唯一一枚"几何"就是**实例数组本身**（`geometryType` 必须是 `eInstances`：
 * `VUID-VkAccelerationStructureBuildGeometryInfoKHR-type-03789`）。
 *
 * @param instancesAddress 实例数组的设备地址（`allocateHostMappedBuffer` 的 BDA）
 * @return 可直接进 `pGeometries` 的几何描述
 */
vk::AccelerationStructureGeometryKHR makeInstancesGeometry(vk::DeviceAddress instancesAddress) {
	vk::AccelerationStructureGeometryKHR geom{};
	geom.geometryType = vk::GeometryTypeKHR::eInstances;
	// geometry 级 flags 是三角形/AABB 的（eOpaque / eForceOpaque），实例几何不消费它 ⟹ 留默认 0
	// （夹具 buildTlas 同口径）。实例级的剔除/不透明度覆盖在**每条实例**自己的 flags 上。
	auto& instances = geom.geometry.instances;
	// 🔴 **必须显式写 sType**：`VkAccelerationStructureGeometryDataKHR` 是**联合体**，默认构造只把
	// `triangles` 当活跃成员，`instances` 那一段是**未初始化**的——留默认 = 读到栈上的垃圾。
	// 这不是理论风险：门开首跑的 VVL 实录（本机 RADV STRIX_HALO，2026-10-28）
	// `pBuildInfo->pGeometries[0].geometry.instances.sType must be
	//  VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR`
	// ——`vkGetAccelerationStructureBuildSizesKHR` 与 `vkCmdBuildAccelerationStructuresKHR` 各报一条。
	// （hpp 那个结构体的 sType 有默认成员初值，但联合体成员不走它；夹具同一行也是显式写的。）
	instances.sType = vk::StructureType::eAccelerationStructureGeometryInstancesDataKHR;
	instances.arrayOfPointers = VK_FALSE;  // 实例连续排在一块 buffer 里（不是"指向实例的指针数组"）
	// 🔴 arrayOfPointers=FALSE ⟹ 基址必须 16B 对齐（VUID-…-pInfos-03715）。VMA 的 buffer 基址实测
	// 只落 64/128 ⟹ **天然满足**，不要照搬 scratch 那步的 alignUp（那对齐的是 buffer 内的**偏移**，
	// 粒度 = 设备的 minAccelerationStructureScratchOffsetAlignment = 256，两件事）。对齐由
	// `buildTlas` 现查现报：VMA 哪天改了分配粒度时得到一条可归因消息，而不是 VVL 的一条 error。
	instances.data.deviceAddress = instancesAddress;
	return geom;
}

/**
 * TLAS 构建信息骨架（与 BLAS 那份同形，差别只在 `type` = eTopLevel）。
 *
 * `geometryCount` **必须是 1**（`VUID-…-type-03790`：TLAS 只有一枚"几何"，就是实例数组）；
 * 逐几何的 `primitiveCount` = **实例个数**（`accelstructures.adoc`："For geometries of type
 * VK_GEOMETRY_TYPE_INSTANCES_KHR, primitiveCount is the number of acceleration structures"）。
 * @param geom 上面拼好的实例几何（本函数只存指针，调用方保证其存活期覆盖本次构建）
 * @return 构建信息
 */
vk::AccelerationStructureBuildGeometryInfoKHR makeTlasBuildInfo(
	const vk::AccelerationStructureGeometryKHR& geom) {
	vk::AccelerationStructureBuildGeometryInfoKHR info{};
	info.type = vk::AccelerationStructureTypeKHR::eTopLevel;
	info.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
	// 与 BLAS 同口径：启动期建一次、之后只被 ray query 读 ⟹ fast-trace 而非 fast-build
	info.flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace
		| vk::BuildAccelerationStructureFlagBitsKHR::eAllowDataAccess;
	info.geometryCount = 1;
	info.pGeometries = &geom;
	return info;
}

/**
 * 把一枚排布好的实例写进实例数组的**目的地**（映射内存里的第 slot 格）。
 *
 * 🔴 位域全部走**具名赋值**，不手算移位：`VkAccelerationStructureInstanceKHR` 已经把
 * `instanceCustomIndex:24 / mask:8 / instanceShaderBindingTableRecordOffset:24 / flags:8` 建模成
 * 位域，自己拼两个 u32 = 给同一份布局开第二个真相源（换编译器/换头文件版本就漂，而漂了不报错）。
 * 四个**取值**住在接口 unit 的 constexpr 里（那里才是判据够得着的地方），本函数只做搬运。
 *
 * @param placed 排布好的实例（世界矩阵 + BLAS 设备地址）
 * @param out 目的地（映射内存里的一个实例数组元素）
 */
void fillInstance(const TlasPlacedInstance& placed, vk::AccelerationStructureInstanceKHR& out) {
	// 🔴 转置在这一步发生（4×4 列主序 → 3×4 行主序）；返回值直接喂给 vk 结构体自己的成员
	// （`TlasRowMajor3x4` 就是那个成员的赋值接口，中间没有任何镜像 struct）。
	out.transform.matrix = instanceTransformRowMajor(placed.world);
	out.instanceCustomIndex = kTlasInstanceCustomIndex;
	out.mask = placed.instanceMask;
	out.instanceShaderBindingTableRecordOffset = kTlasInstanceSbtRecordOffset;
	out.flags = kTlasInstanceFlags;
	out.accelerationStructureReference = placed.blasAddress;
}

/**
 * 分配 TLAS 实例数组 buffer（host-visible + 常驻映射），并**核对**它的设备地址。
 *
 * 单独成函数的判据 = 它有完整的输入输出（字节数 → 一块地址可用、已映射的 buffer），失败出口也
 * 自成一类（分配失败 / 地址为 0 / 对齐不符 / 映射为空），与"构建失败"不是同一格。
 * 🔴 启动那次与逐帧 refit 的惰性分配**共用这一处**——两条路核对的是同一条 VUID，两份字面量迟早漂。
 *
 * @param device 逻辑设备
 * @param resources 资源层（分配器）
 * @param bytes 字节数（= 64B × 实例数）
 * @param what 出错消息里的身份（"TLAS 实例数组" / "TLAS refit 实例数组"；静态存活）
 * @return 已映射的 buffer；Error = 上述四类之一
 */
std::expected<VmaBuffer, Error> allocateInstanceBuffer(const vk::raii::Device& device,
	Knodax::Resources& resources, vk::DeviceSize bytes, std::string_view what) {
	auto buffer = allocateHostMappedBuffer(device, resources, bytes, "rt_assembly/tlas_instances");
	if (!buffer)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: {} 分配失败（{} 字节）", what, bytes)});
	const auto base = buffer->getDeviceAddress();
	if (base == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: {} 设备地址为 0（buffer 没带 eShaderDeviceAddress）", what)});
	// 16B 对齐（VUID-…-pInfos-03715）：这里只**核对**、不 alignUp——把地址挪走会让 CPU 侧写进去的那份
	// 与 GPU 读的那份对不上（实例数组是"直写"，不像 scratch 只是构建器的临时工）。
	if ((base % kInstancesAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: {} 基址 {:#x} 不是 {} 的倍数（VUID-…-pInfos-03715）", what, base,
			kInstancesAddressAlignment)});
	return std::move(*buffer);
}

/**
 * 把排布好的实例 **CPU 直写**进一块实例数组并 flush（启动那次与逐帧 refit 共用）。
 *
 * 🔴 写的是**整块**（下标 = objectSlot = 数组下标），所以调用方必须保证 `placed.size()` 与 buffer
 * 尺寸同源——本模块里这条由"所有帧槽都用 `instanceBytes` 分配"保证，而 `updateTlasInstances` 的
 * 集合校验保证逐帧的 `placed.size()` 与启动相同。
 *
 * @param buffer 目标（`allocateInstanceBuffer` 的产物）
 * @param placed 排布好的实例（下标 = objectSlot）
 */
void writeInstances(VmaBuffer& buffer, std::span<const TlasPlacedInstance> placed) {
	auto* dst = static_cast<vk::AccelerationStructureInstanceKHR*>(buffer.getMappedData());
	for (size_t slot = 0; slot < placed.size(); ++slot)
		fillInstance(placed[slot], dst[slot]);
	// 映射内存**不保证** host-coherent（独显无 large-BAR 时 CPU_TO_GPU 落在非 coherent 系统内存）；
	// coherent 上这次调用是 VMA 内部的提前返回，代价为零。完整理由 → meshlet_geometry_impl 第 3 条。
	// 🔴 逐帧 refit 每帧都要这一次：它不是"分配时才需要的收尾"，而是 host 写进入队列执行序的那一步。
	vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0,
		sizeof(vk::AccelerationStructureInstanceKHR) * placed.size());
}

/**
 * C2a：主 TLAS 建成后，额外建两枚**同 size / 同 type（top-level）**的 previous TLAS，
 * 供逐帧 `vkCmdCopyAccelerationStructureKHR(mode=eClone)` 写入。
 *
 * 拆成独立函数的判据 = 职责边界：主 TLAS 的"构建"与 previous ring 的"克隆目的地"是两种
 * 生命周期（前者被 ray query 直接追、每帧 build；后者只被 clone 写、永不 build），
 * 且查地址 + 打启动日志是一整块"启动出声"的工作。顺带让 buildTlas 不撞 120 代码行。
 *
 * 🔴 两枚与 src 用**完全相同的 createInfo**（type / size / flags 全同，只 backing buffer 不同）：
 * CLONE 要求 dst "created with the same parameters as src"（accelstructures.adoc），而背身
 * 按 `kAsBackingAlignment` 分配保证 `getAccelerationStructureAddressKHR` 可写进描述符。
 */
std::expected<PreviousTlasRing, Error> createPreviousTlasRing(
	const vk::raii::Device& device, Knodax::Resources& resources,
	std::array<std::optional<TlasEntry>, kPreviousTlasRingSlots>& entries, vk::DeviceSize bytes,
	bool enable) {
	PreviousTlasRing ring;
	if (!enable)
		return ring;  // 门关 = 零分配零日志（由本函数一处决定，buildTlas 不再多一个分支）
	ring.sizeBytes = static_cast<uint64_t>(bytes);
	for (uint32_t slot = 0; slot < kPreviousTlasRingSlots; ++slot) {
		auto entry = createAsEntry<TlasEntry>(device, resources, bytes,
			vk::AccelerationStructureTypeKHR::eTopLevel,
			"rt_assembly/previous_tlas_backing", "previous TLAS");
		if (!entry)
			return std::unexpected(std::move(entry).error());
		vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
		addrInfo.accelerationStructure = entry->acceleration;
		const uint64_t address = device.getAccelerationStructureAddressKHR(addrInfo);
		if (address == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: previous TLAS 帧槽 {} 地址为 0", slot)});
		ring.addresses[slot] = address;
		entries[slot].emplace(std::move(*entry));
	}
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: previous TLAS ring: {} 枚 / size={} B / addr0={:#x} addr1={:#x}"
			"（clone 目的地，只在逐帧 refit 门开时录 copy）",
			kPreviousTlasRingSlots, ring.sizeBytes, ring.addresses[0], ring.addresses[1]);
	return ring;
}

/**
 * 查主 TLAS 的设备地址并核对 256 对齐（descriptor heap 写 AS 描述符的硬要求）。
 *
 * 拆出来的判据 = 职责边界：这一对检查回答的是"地址能不能交给消费者"，与 TLAS 的构建
 * （尺寸查询 / scratch / 录制 / 提交）是两种失效形态——前者坏 = 消费者的描述符写不进去，
 * 后者坏 = 几何根本没建出来。混在 buildTlas 里还把它推过认知复杂度红线。
 */
std::expected<uint64_t, Error> queryTlasAddress(const vk::raii::Device& device,
	vk::AccelerationStructureKHR handle) {
	vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
	addrInfo.accelerationStructure = handle;
	const uint64_t address = device.getAccelerationStructureAddressKHR(addrInfo);
	if (address == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: TLAS 设备地址为 0（AS 地址入口没启用？）——刀 4 探针将无法 trace"});
	// 256 对齐（VUID-VkResourceDescriptorInfoEXT-type-11454）：背身已按 kAsBackingAlignment
	// 分配，本条钉的是"驱动把 AS 放在背身 buffer 的哪一格"这个我们不控制的自由度。
	if ((address % kAsBackingAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: TLAS 设备地址 {:#x} 不是 {} 的倍数（VUID-…-type-11454）——"
			"探针的 AS 描述符写不进去", address, kAsBackingAlignment)});
	return address;
}

/**
 * 启动期的**准入 + 排布**：设备实例上限守卫 + `placeTlasInstances`（决定 A + 减 RT 原点）。
 *
 * 拆的判据 = 失效形态：这一半的常见失效是"配置/场景不合规格"（实例太多、槽重复、空洞），
 * 与后半的"设备分配/录制失败"不是一类归因，消息也指向不同位置（前者查装配层，后者查设备）。
 */
std::expected<std::vector<TlasPlacedInstance>, Error> prepareTlasPlacement(
	std::span<const TlasInstanceDesc> instances, std::span<const uint64_t> blasAddresses,
	const glm::dvec3& origin, uint32_t maxInstanceCount) {
	if (instances.size() > static_cast<size_t>(maxInstanceCount))
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: TLAS 实例数 {} 超过设备上限 maxInstanceCount={}（不截断：截断 = 一部分几何"
			"在射线世界里静默不存在）", instances.size(), maxInstanceCount)});
	return placeTlasInstances(instances, blasAddresses, origin);
}

/**
 * 启动 TLAS 的**汇总出声**：条数 / 两笔显存账 / 耗时 / 三条设备上限首次读数。
 * 拆的判据 = "出声"是独立的一格：它失败（无 logger）不该影响构建本身，也不该让 buildTlas
 * 的认知复杂度被一条日志分支推过红线（同一拆法见 submitBuilds 的动态 BLAS 汇总 lambda）。
 */
void logTlasStartup(size_t instanceCount, vk::DeviceSize backingBytes, vk::DeviceSize instanceBytes,
	uint64_t elapsedNs, const glm::dvec3& origin,
	const vk::PhysicalDeviceAccelerationStructurePropertiesKHR& props) {
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: TLAS 装配 {} 实例 / backing={} B / 实例数组={} B / 耗时 {:.2f} ms"
			" / RT 原点=({:.3f}, {:.3f}, {:.3f})"
			" / 设备上限 maxInstanceCount={} maxGeometryCount={} maxPrimitiveCount={}",
			instanceCount, backingBytes, instanceBytes, toMs(elapsedNs), origin.x, origin.y,
			origin.z, props.maxInstanceCount, props.maxGeometryCount, props.maxPrimitiveCount);
}

}  // namespace（TLAS 流私有 helper：只 buildTlas 用，留匿名 namespace = TU 内部链接）

/**
 * 建**一枚** TLAS（批 2 刀 3）。六步：核对设备上限 → 排布（决定 A + 减 RT 原点）→ 实例数组
 * CPU 直写 → 查尺寸 + 复用 scratch → 录制并提交（自带一次 wait）→ 记账 + 打汇总行。
 * 各步的 VUID 与红线写在各自那一行旁边（本函数的每一"步"都是一条独立的失效面）。
 *
 * 🔴 债-164：`origin` = 构建时刻的相机位置（装配层给），实例矩阵在 `placeTlasInstances` 里
 * 经 `toRelative` 减掉它 ⟹ TLAS 与光追消费者的射线/AABB **同一个空间**。此前 TLAS 住绝对
 * float32 而光栅住相对坐标，世界坐标一大就"光栅画得准、射线打不准"。
 */
std::expected<void, Error> RtAssembly::buildTlas(std::span<const TlasInstanceDesc> instances,
	const glm::dvec3& origin, bool enablePreviousRing) {
	auto& self = *impl;
	// 三条调用次序契约（门关 / 早于 submitBuilds / 被调第二次）→ `Impl::checkTlasContract`
	if (auto contract = self.checkTlasContract(instances.size()); !contract)
		return std::unexpected(std::move(contract).error());
	self.tlasStartNs = steadyNowNs();
	try {
		// ① 三条设备上限（本仓首次落盘读数）+ 容量核对 + ② 排布（决定 A）→ `prepareTlasPlacement`
		//    （准入与排布都是"配置/场景不合规格"那一类归因，见其声明处）。
		const auto& props = self.ensureProps();
		auto placed = prepareTlasPlacement(instances, self.blasAddresses, origin,
			props.maxInstanceCount);
		if (!placed)
			return std::unexpected(std::move(placed).error());
		// ③ 实例数组：host-visible buffer + CPU 直写（无 staging，先例 meshlet_geometry）。
		// 分配（含地址核对）与写入拆成两步，是为了让逐帧 refit 的惰性分配复用**同一处**核对。
		auto buffer = allocateInstanceBuffer(self.device.getDevice(), self.resources,
			sizeof(vk::AccelerationStructureInstanceKHR) * placed->size(), "TLAS 实例数组");
		if (!buffer)
			return std::unexpected(std::move(buffer).error());
		writeInstances(*buffer, *placed);
		const auto base = buffer->getDeviceAddress();
		// ④ 尺寸先查（与 BLAS 同一条路），scratch 复用那块倍增的（不新建：批 1 撞出的 256 对齐
		//    缺陷就是"每次新建 + 恰好对齐"掩盖出来的，见 queryAsProperties）。
		const auto geom = makeInstancesGeometry(base);
		auto info = makeTlasBuildInfo(geom);
		const uint32_t primitiveCount = static_cast<uint32_t>(placed->size());
		const auto sizes = self.device.getDevice().getAccelerationStructureBuildSizesKHR(
			vk::AccelerationStructureBuildTypeKHR::eDevice, info, primitiveCount);
		if (sizes.accelerationStructureSize == 0u || sizes.buildScratchSize == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS 构建尺寸报 0（as={} scratch={}）", sizes.accelerationStructureSize,
				sizes.buildScratchSize)});
		if (auto ready = self.ensureScratch(sizes.buildScratchSize, "TLAS"); !ready)
			return std::unexpected(std::move(ready).error());
		auto entry = createAsEntry<TlasEntry>(self.device.getDevice(), self.resources,
			sizes.accelerationStructureSize, vk::AccelerationStructureTypeKHR::eTopLevel,
			"rt_assembly/tlas_backing", "TLAS");
		if (!entry)
			return std::unexpected(std::move(entry).error());
		info.dstAccelerationStructure = entry->acceleration;
		info.scratchData.deviceAddress = self.scratchAddress;
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = primitiveCount;  // = 实例个数（出处 → makeTlasBuildInfo）
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};
		// ⑤ 录制 + 收尾。本命令缓冲里只有**一条**构建命令 ⟹ 不需要 BLAS 那批的逐条
		// AS_BUILD→AS_BUILD 中间 barrier（scratch 没被第二次构建复用），而 BLAS→TLAS 之间也无需补：
		// 两者隔着 `submitBuilds()` 的一次 waitIdle（scratch 的旧使用者已经全部执行完）。
		auto& cmd = self.ensureCmd();
		cmd.buildAccelerationStructuresKHR(info, ranges);
		// 🔴 dst 阶段**不能**写 RAY_TRACING_SHADER_BIT_KHR：`VUID-VkMemoryBarrier2-dstStageMask-07946`
		// 要 `rayTracingPipeline` 特性，而本路线只开 ray **query**（拍板⑤）——ray query 在调用它的
		// 那个 compute shader 里执行，所以正确写法就是 compute 阶段（原子 `computeReadAs` 的注释里
		// 记了它合法靠 `-03927` 里"rayQuery 启用时任意 *_SHADER_BIT 皆可"那一句）。
		emitBuildBarrier(cmd, RgSyncUsage::computeReadAs);
		cmd.end();
		if (auto submitted = submitCmdBufferAndWait(self.device.getDevice(), cmd,
			self.device.getGraphicsQueue(), "rtgi", "tlas"); !submitted)
			return std::unexpected(std::move(submitted).error());
		self.cmd.reset();  // 交回命令池（池本体属 DeviceContext，不归本类）
		self.retiredScratch.clear();  // wait 已返回：没有东西再引用被换下来的旧 scratch
		// ⑥ 记账 + 对账表。🔴 对账读的是**真正建进 TLAS 的那一份**（从 placed 取，不从入参取）——
		// 否则决定 B 比的是"装配层打算写的"与"光栅实际用的"，而 TLAS 里到底有什么没人看过。
		self.tlas = std::move(*entry);
		// 🔴 启动那次建的就是**帧槽 0** 那块实例数组：refit 从帧槽 1 起才惰性分配其余块，所以门关
		// （从不 refit）时显存账与改动前逐字节相同（多出来的那份只在门开的第 2 帧才出现）。
		self.instanceBuffers[0] = std::move(*buffer);
		self.instanceBytes = sizeof(vk::AccelerationStructureInstanceKHR) * placed->size();
		self.tlasBackingBytes = sizes.accelerationStructureSize;
		// C2a：两枚 clone 目的地与主 TLAS 同生共死（同 size / 同 type top-level）。
		// 🔴 门 `rtgi.dynamic_tlas` 关时**一枚都不建**（零分配零日志零命令，出厂锚逐位不变）；
		// 门开时也只在这里分配、不录命令——clone 由 recordTlasBuild 每帧录。
		auto ring = createPreviousTlasRing(self.device.getDevice(), self.resources,
			self.previousTlas, sizes.accelerationStructureSize, enablePreviousRing);
		if (!ring)
			return std::unexpected(std::move(ring).error());
		self.previousRing = std::move(*ring);
		// refit 的两份基准：scratch 尺寸（照它分配，不再查第二次尺寸）+ 逐槽资产号
		// （`checkTlasInstanceSetStable` 的比对基准）。
		self.tlasScratchBytes = sizes.buildScratchSize;
		self.tlasAssetBySlot.assign(placed->size(), 0u);
		for (const auto& desc : instances)
			self.tlasAssetBySlot[desc.objectSlot] = desc.assetId;
		// 🔴 RT 原点与实例矩阵同一次成功构建落地：两者必须来自同一个 `origin`，否则消费者
		// 减的是另一个数（射线与几何差一个平移，画面照样"看着像对的"）。
		self.rtOrigin = origin;
		// 🔴 查 TLAS 设备地址（全仓第一次——此前只有 BLAS 查过，见 `recordBlasAddress`）。刀 4 探针
		// 把它写进 descriptor heap 的 AS 描述符（`pAddressRange.pAddress`）来 traceRayInline。
		// raii 入口名**去掉了 `Device`**：`getAccelerationStructureAddressKHR(…InfoKHR)`。句柄一存在
		// 就可查（不必等提交，与 BLAS 同）；地址为 0 = AS 地址入口没启用（与 recordBlasAddress 同判据）。
		// 地址查询 + 256 对齐核对拆在 `queryTlasAddress`（理由见其声明处）。
		if (auto address = queryTlasAddress(self.device.getDevice(), self.tlas->acceleration);
			!address)
			return std::unexpected(std::move(address).error());
		else
			self.tlasAddress = *address;
		self.tlasWorldBySlot.clear();
		self.tlasWorldBySlot.reserve(placed->size());
		for (const auto& one : *placed)
			self.tlasWorldBySlot.push_back(one.world);
		// 耗时口径 = 进入 buildTlas → 本次 wait 返回（含排布、CPU 直写、尺寸查询与那次 GPU 往返）。
		logTlasStartup(placed->size(), self.tlasBackingBytes, self.instanceBytes,
			steadyNowNs() - self.tlasStartNs, self.rtOrigin, props);
		return {};
	} catch (const vk::SystemError& e) {
		// 与 buildBlas 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 构建 TLAS 抛异常：{}", e.what())});
	}
}

/**
 * 逐帧 refit 的 **CPU 半边**（门 `rtgi.dynamic_tlas`）。四步：准入契约 → 集合校验 → 排布 +
 * 惰性备槽 → CPU 直写 + flush → 刷新对账表。**一个命令都不发。**
 *
 * 🔴 排布复用启动那**同一个** `placeTlasInstances` 与同一条 `toRelative(·, rtOrigin)`：本刀不换
 * RT 原点（烘焙 / 网格 / 天空表全在那个空间），而"每帧那份减的是哪个原点"若散在调用点，
 * 就又是"减了两次原点"那一族静默错的入口。
 */
std::expected<void, Error> RtAssembly::updateTlasInstances(
	std::span<const TlasInstanceDesc> instances, uint32_t frameSlot) {
	auto& self = *impl;
	if (auto contract = self.checkTlasRefitContract(frameSlot); !contract)
		return std::unexpected(std::move(contract).error());
	// ① 集合校验放在排布**之前**：排布也会拒重复/空洞，但它给的消息说的是"启动时"的事实，
	//    而这里要归因的是"本帧与启动不同"——两句话指向完全不同的修复位置（前者查装配次序，
	//    后者查场景里到底多了什么实体）。
	if (auto stable = checkTlasInstanceSetStable(instances, self.tlasAssetBySlot); !stable)
		return std::unexpected(std::move(stable).error());
	// ② 排布（决定 A + 减 RT 原点）。集合已确认与启动相同，故三条拒绝这里理论上都不会响，
	//    但**不许**因此跳过——它是"同一处排布"这个前提本身，绕过它才是真风险。
	auto placed = placeTlasInstances(instances, self.blasAddresses, self.rtOrigin);
	if (!placed)
		return std::unexpected(std::move(placed).error());
	if (auto ready = self.ensureRefitSlot(frameSlot); !ready)
		return std::unexpected(std::move(ready).error());
	// ③ CPU 直写 + flush：本函数唯一的设备侧动作，而它仍然**不是命令**（映射内存写 + 一次 cache
	//    下刷）。可见性由调用方随后发的 `tlasInstancesHostToBuild` 那条 barrier 负责。
	writeInstances(*self.instanceBuffers[frameSlot], *placed);
	// ④ 把排布结果**暂存**，等 GPU 半边录完构建命令再提交进 `tlasWorldBySlot`。
	//    🔴 不在这里直接刷那张表：那一刻设备上的 TLAS 还没重建，刷了就等于把对账的判据从
	//    "TLAS 里实际有什么"降级成"我打算写什么"（决定 B 防的正是这个；实测变异 M-A 的教训）。
	self.stagedWorldBySlot.resize(placed->size());
	for (size_t slot = 0; slot < placed->size(); ++slot)
		self.stagedWorldBySlot[slot] = (*placed)[slot].world;
	self.stagedValid = true;
	return {};
}

/**
 * 逐帧 refit 的 **GPU 半边**：对**同一句柄**录一次 `buildAccelerationStructuresKHR`
 * （`mode = eBuild`，理由见接口声明处）。不 submit、不 wait——它录进的是本帧主命令缓冲。
 *
 * 命令流（C2a 起，P3b 第一半后）= barrier ×2 / build / barrier / AS-copy / barrier = 6 条，
 * 模块发**四条** barrier，全经 `OffGraphSync` 发射并记账（申报即发射：忘发一条 ⟹ 帧末对账
 * 当场红，而不是等一次偶发的坏 TLAS）。包围 clone 的两条：`tlasBuildToCopy` 保证 src 是本帧
 * 构建结果，`tlasCopyToCompute` 保证 previous 槽对后续 ray query 可见（C2a 暂无读者，账先对）。
 * 🔴 build→ray query 那条不在这里：P3b 第一半把它的发射权切给图/执行器（图产
 * `RgMemoryBarrierPlan`，在首个 `scene_tlas/asRead` 读者 pass 前发）。
 */
void RtAssembly::recordTlasBuild(vk::raii::CommandBuffer& cmd, uint32_t frameSlot,
	OffGraphSync& sync) {
	auto& self = *impl;
	// 防御性早退：这几样里任何一样缺位，都说明调用点没先跑**同帧槽**的 updateTlasInstances，
	// 或 previous ring 没在 buildTlas 里建出来。本函数是 void（可失败性全留在有失败通道的那一半），
	// 所以这里出声 + 一条命令都不录；帧末发射账跟着报"门开着却发了 0 次"——日志是根因，对账是症状。
	// 🔴 帧槽越界检查必须排在数组下标之前（C2a 的 previousTlas 也按下标取）。
	if (!self.tlas || frameSlot >= kTlasFrameSlots || !self.instanceBuffers[frameSlot]
		|| !self.refitScratch[frameSlot] || !self.previousRing.ready()
		|| !self.previousTlas[self.previousRing.slot(frameSlot)]) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: recordTlasBuild 的帧槽 {} 没备好（TLAS={} 实例数组={} scratch={} "
				"previous 环={}）", frameSlot, self.tlas.has_value(),
				self.instanceBuffers[frameSlot].has_value(),
				self.refitScratch[frameSlot].has_value(), self.previousRing.ready());
		return;
	}
	try {
		// ① host 直写的实例数组 → 构建读它。🔴 必须在 build **之前**，且顺序不能反：反了就是
		//    "构建读到的可能是上一帧那份矩阵"，而它完全合法、VVL 一声不响，症状是 GI 慢一帧。
		sync.emit(cmd, RgSyncEdgeId::tlasInstancesHostToBuild);
		// ② 跨帧的 scratch / dst AS 复用（上一帧那次构建 → 本帧这次）。
		sync.emit(cmd, RgSyncEdgeId::tlasScratchPriorToBuild);
		// ③ 构建本体。骨架复用启动那份 `makeTlasBuildInfo`（type / mode / flags / geometryCount
		//    四个字段一次抄齐）——🔴 不复用而各写一份的后果不是"多几行"，而是**flags 与上次不一致**
		//    这类静默错：同一枚 dst 反复重建，构建参数就是它的"历史"，两份历史会漂。
		const auto geom = makeInstancesGeometry(self.instanceBuffers[frameSlot]->getDeviceAddress());
		auto info = makeTlasBuildInfo(geom);  // mode = eBuild（出处 → 接口声明处那三条理由）
		info.dstAccelerationStructure = self.tlas->acceleration;  // 🔴 同一句柄，绝不新建
		info.scratchData.deviceAddress = self.refitScratchAddress[frameSlot];
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = static_cast<uint32_t>(self.tlasWorldBySlot.size());  // = 实例个数
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};
		cmd.buildAccelerationStructuresKHR(info, ranges);
		// ③ 建完对 ray query 可见那条**不在这里**：P3b 第一半起发射权归图/执行器
		//    （RgMemoryBarrierPlan 挂在首个 scene_tlas asRead 读者 pass 前）。模块发不出
		//    "恰在读者之前"这条命令，也不再保留第二份发射点（双发）。
		// ④ C2a：本帧主 TLAS 的构建写 → clone 的 src 读。缺它 = clone 可能拿到上一帧内容，
		//    而 AS copy 是 API 命令、VVL 未必报，症状是"上一帧几何查不到"却毫无提示。
		sync.emit(cmd, RgSyncEdgeId::tlasBuildToCopy);
		// ⑤ clone 本体：本帧主 TLAS → previous[frameSlot]。mode=eClone 要求 dst 与 src
		//    同参数（两枚 previous 在 buildTlas 里按同 size / 同 type 建，见 createPreviousTlasRing）。
		const uint32_t ringSlot = self.previousRing.slot(frameSlot);
		vk::CopyAccelerationStructureInfoKHR copyInfo{};
		copyInfo.src = self.tlas->acceleration;
		copyInfo.dst = self.previousTlas[ringSlot]->acceleration;
		copyInfo.mode = vk::CopyAccelerationStructureModeKHR::eClone;
		cmd.copyAccelerationStructureKHR(copyInfo);
		// ⑥ clone 写 previous 槽 → 同 CB 后续 ray query 读它。C2a 没有消费者，账仍要先对：
		//    C2b 接 g_prevTlas 时若缺这条边，读到的是一条不存在的依赖，画面照常、DI 纠正用旧几何。
		sync.emit(cmd, RgSyncEdgeId::tlasCopyToCompute);
		if (!self.previousCopyLogged[frameSlot]) {
			self.previousCopyLogged[frameSlot] = true;
			if (auto* logger = KDXLogger::getInstance())
				logger->info("rtgi: previous TLAS copy: frameSlot={} src={:#x} dst={:#x}"
					"（dst = previous[{}]，按帧槽轮换；C2a 暂无消费者）",
					frameSlot, self.tlasAddress, self.previousRing.addresses[ringSlot], ringSlot);
		}
		// ⑦ 提交对账表：走到这里才说明"本帧这份矩阵真的被录进了一次构建命令"。
		//    🔴 **逐格覆盖、不换存储**：`RtgiTlasSnapshot::liveWorld` 指向这张表（对账读它），
		//    换掉底层 buffer 就是悬空指针。尺寸相同由 `checkTlasInstanceSetStable` 保证
		//    （集合相同 ⟹ 与启动那次同样稠密同长），这里再兜一道防止哪天上游被改松。
		if (self.stagedValid && self.stagedWorldBySlot.size() == self.tlasWorldBySlot.size()) {
			for (size_t slot = 0; slot < self.tlasWorldBySlot.size(); ++slot)
				self.tlasWorldBySlot[slot] = self.stagedWorldBySlot[slot];
		}
		self.stagedValid = false;
	} catch (const vk::SystemError& e) {
		// 与 buildBlas / buildTlas 同一条边界契约：raii 入口抛异常就转成可归因的**日志**。
		// 本函数没有 Error 通道（见声明处），所以这里必须自己出声——静默的"这一帧没 refit"
		// 与"refit 一切正常"在画面上分不出来。
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 逐帧 refit TLAS 抛异常（帧槽 {}）：{}", frameSlot, e.what());
	}
}

/**
 * 骨骼动画 C1 逐帧 **CPU 半边**：写 position ring + flush，并惰性备好该帧槽的 update scratch。
 * 与 `updateTlasInstances` 同构（一个 host 映射写 + 一个可失败分配；命令都在 GPU 半边）。
 */
std::expected<void, Error> RtAssembly::updateDynamicBlas(uint32_t objectSlot,
	std::span<const glm::vec3> positions, uint32_t frameSlot) {
	auto& self = *impl;
	if (objectSlot >= self.dynamicBlasBySlot.size() || !self.dynamicBlasBySlot[objectSlot])
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS 逐帧更新引用未建的 slot {}（启动期只建了 {} 个槽）",
			objectSlot, self.dynamicBlasBySlot.size())});
	auto& entry = *self.dynamicBlasBySlot[objectSlot];
	if (frameSlot >= kTlasFrameSlots)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS 帧槽 {} 越界（kTlasFrameSlots={}）", frameSlot, kTlasFrameSlots)});
	if (positions.size() != entry.vertexCount)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: 动态 BLAS slot {} 本帧顶点数 {} ≠ 启动的 {}——拓扑必须不变",
			objectSlot, positions.size(), entry.vertexCount)});
	if (!entry.scratch[frameSlot]) {
		const vk::DeviceSize alignment = scratchAlignmentOf(self.ensureProps());
		auto made = allocateGpuBuffer(self.device.getDevice(), self.resources,
			entry.updateScratchBytes + alignment - 1,
			vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
			0, "rt_assembly/scratch_dynamic");
		if (!made)
			return std::unexpected(std::move(made).error());
		const auto base = made->getDeviceAddress();
		if (base == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 动态 BLAS slot {} 帧槽 {} 的 scratch 地址为 0", objectSlot, frameSlot)});
		entry.scratchAddress[frameSlot] = alignUp(base, alignment);
		entry.scratch[frameSlot] = std::move(*made);
	}
	const vk::DeviceSize bytes = vk::DeviceSize{12} * positions.size();
	std::memcpy(entry.positionBuffers[frameSlot]->getMappedData(), positions.data(), bytes);
	vmaFlushAllocation(entry.positionBuffers[frameSlot]->allocatorBlock->handle,
		entry.positionBuffers[frameSlot]->allocation, 0, bytes);
	return {};
}

/**
 * 骨骼动画 C1 逐帧 barrier（**一次包围全部实例**，与实例数无关）。命令流 =
 * `host→build` / `scratch prior` / [N 条 build] / `build→compute`，三条各一条命令。
 *
 * ## 🔴 依赖依据（为什么这里不需要"BLAS build → TLAS build"的第四条边）
 * spec `accelstructures.adoc` §Top Level Acceleration Structures 原文：「The top level
 * acceleration structure takes a reference to any bottom level acceleration structure
 * referenced by its instances. Those bottom level acceleration structure objects must be
 * valid when the top level acceleration structure is **accessed**.」——约束点在 **ray query
 * 访问 TLAS 时**，不在"建 TLAS 时"：TLAS build 只读实例数组里的设备地址（`instances.data`），
 * 不解引用 BLAS 内容。所以本路径真正需要的依赖是「动态 BLAS 的 AS_BUILD 写 → compute 里
 * ray query 的 AS_READ」，正是本函数最后一条 `skinnedBlasBuildToCompute`
 * （src = AS_BUILD/AS_WRITE，dst = CS/AS_READ，掩码逐位同启动期 `emitBuildBarrier`）。
 *
 * 另外，`RtAssembly::recordTlasBuild` 里的 `tlasScratchPriorToBuild` 是**全局** MemoryBarrier2，
 * src = AS_BUILD/AS_READ|AS_WRITE、dst = 同档：在同一条命令缓冲里，它也确实把前面所有
 * AS_BUILD 阶段的写（含 N 条动态 BLAS build 的 AS_WRITE）排在后面那次 TLAS build 的
 * AS_BUILD 访问之前——但那是 scratch/dst 复用那条边的附带效果，**不是** BLAS 有效性
 * 所依赖的机制（机制是上面那条 build→compute）。因此不加冗余第四条边。
 */
void RtAssembly::recordDynamicBlasPreBarriers(vk::raii::CommandBuffer& cmd, OffGraphSync& sync) {
	sync.emit(cmd, RgSyncEdgeId::skinnedPosHostToBuild);
	sync.emit(cmd, RgSyncEdgeId::skinnedBlasScratchPrior);
}

/** 后置 barrier 定义（依据见上面 `recordDynamicBlasPreBarriers` 的 spec 注释）。 */
void RtAssembly::recordDynamicBlasPostBarrier(vk::raii::CommandBuffer& cmd, OffGraphSync& sync) {
	sync.emit(cmd, RgSyncEdgeId::skinnedBlasBuildToCompute);
}

/**
 * 骨骼动画 C1 逐帧 **GPU 半边**：同一句柄 `mode=eUpdate` 重建（不 submit / 不 wait）。
 * 只录一条 build 命令；三条 barrier 由 `recordDynamicBlasPreBarriers` /
 * `recordDynamicBlasPostBarrier` 在循环外各发一次（与实例数无关）。
 */
void RtAssembly::recordDynamicBlasUpdate(vk::raii::CommandBuffer& cmd, uint32_t objectSlot,
	uint32_t frameSlot) {
	auto& self = *impl;
	if (objectSlot >= self.dynamicBlasBySlot.size() || !self.dynamicBlasBySlot[objectSlot]
		|| frameSlot >= kTlasFrameSlots || !self.dynamicBlasBySlot[objectSlot]->scratch[frameSlot]
		|| !self.dynamicBlasBySlot[objectSlot]->blas[frameSlot]) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: recordDynamicBlasUpdate 的 slot {} 帧槽 {} 没备好"
				"——本帧不录 refit；先查同帧槽的 updateDynamicBlas", objectSlot, frameSlot);
		return;
	}
	auto& entry = *self.dynamicBlasBySlot[objectSlot];
	try {
		vk::AccelerationStructureGeometryKHR geom{};
		geom.geometryType = vk::GeometryTypeKHR::eTriangles;
		geom.flags = vk::GeometryFlagBitsKHR::eOpaque;
		auto& tri = geom.geometry.triangles;
		tri.vertexFormat = vk::Format::eR32G32B32Sfloat;
		tri.vertexData.deviceAddress = entry.positionAddresses[frameSlot];
		tri.vertexStride = 12u;
		tri.maxVertex = entry.vertexCount - 1u;
		tri.indexType = vk::IndexType::eNoneKHR;
		vk::AccelerationStructureBuildGeometryInfoKHR info{};
		info.type = vk::AccelerationStructureTypeKHR::eBottomLevel;
		info.mode = vk::BuildAccelerationStructureModeKHR::eUpdate;
		info.flags = vk::BuildAccelerationStructureFlagBitsKHR::eAllowUpdate
			| vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace
			| vk::BuildAccelerationStructureFlagBitsKHR::eAllowDataAccess;
		info.geometryCount = 1;
		info.pGeometries = &geom;
		// C2a：只更新**当前帧槽**那枚 BLAS（src = dst = 同槽句柄 = in-place update），
		// 另一帧槽那枚保持上一帧内容不动，上一帧的 TLAS 引用因而始终有效。
		info.srcAccelerationStructure = entry.blas[frameSlot]->acceleration;
		info.dstAccelerationStructure = entry.blas[frameSlot]->acceleration;
		info.scratchData.deviceAddress = entry.scratchAddress[frameSlot];
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = entry.vertexCount / 3u;
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};
		cmd.buildAccelerationStructuresKHR(info, ranges);
	} catch (const vk::SystemError& e) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("rtgi: 动态 BLAS refit 抛异常（slot {} 帧槽 {}）：{}",
				objectSlot, frameSlot, e.what());
	}
}

uint64_t RtAssembly::dynamicBlasAddress(uint32_t objectSlot, uint32_t frameSlot) const {
	const auto& all = impl->dynamicBlasBySlot;
	return objectSlot < all.size() && all[objectSlot] && frameSlot < kTlasFrameSlots
		? all[objectSlot]->addresses[frameSlot] : 0u;
}

uint32_t RtAssembly::dynamicBlasCount() const {
	return impl->dynamicBlasBuilt;
}

uint64_t RtAssembly::tlasDeviceAddress() const {
	return impl->tlasAddress;
}
const glm::dvec3& RtAssembly::rtOrigin() const {
	// 未建 = 零向量（绝对空间），与 toRelative(·, {}) 的恒等语义同形；消费者无条件减它也不会错。
	return impl->rtOrigin;
}

uint64_t RtAssembly::tlasSize() const {
	return static_cast<uint64_t>(impl->tlasBackingBytes);
}

vk::AccelerationStructureKHR RtAssembly::tlasHandle() const {
	// 未建 = 默认构造的空句柄（调用方据此拒跑，与 `tlasDeviceAddress()` 返回 0 同一条拒绝口径）。
	// raii 句柄 → 裸句柄的隐式转换在 `rt_assembly_tlas` 里已有先例（`addrInfo.accelerationStructure
	// = self.tlas->acceleration`），本行同形；本类**不交出所有权**，句柄仍由 `Impl::tlas` 析构销毁。
	if (!impl->tlas)
		return {};
	return impl->tlas->acceleration;
}

uint64_t RtAssembly::previousTlasDeviceAddress(uint32_t frameSlot) const {
	return frameSlot < kTlasFrameSlots ? impl->previousRing.address(frameSlot) : 0u;
}

vk::AccelerationStructureKHR RtAssembly::previousTlasHandle(uint32_t frameSlot) const {
	if (frameSlot >= kTlasFrameSlots || !impl->previousTlas[frameSlot])
		return {};
	return impl->previousTlas[frameSlot]->acceleration;
}

}  // namespace Knodax
