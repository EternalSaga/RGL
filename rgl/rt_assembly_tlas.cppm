module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；rlvk 文件头写明的例外，先例 VmaBuffer）
#include <glm/glm.hpp>  // Impl::tlasWorldBySlot 的成员类型（import 不带的名字要自己 include，先例 render_list）
#include <fmt/format.h>
module rt_assembly:tlas;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :core;        // 共享内核（分配路 / createAsEntry / emitBuildBarrier / Impl 定义）
import rlstd;
import rlvk;
import rllogger;
import vkerror;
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
namespace RGL {

namespace {

/**
 * TLAS 实例数组基址的对齐要求（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03715`：
 * `arrayOfPointers == FALSE` 时 `instances.data.deviceAddress` 须 16B 对齐）。
 * VMA 的 buffer 基址实测只落 64/128 ⟹ 天然满足，本常数只用于**核对**（不 alignUp，理由见调用点）。
 */
constexpr vk::DeviceSize kInstancesAddressAlignment = 16;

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
	info.flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace;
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
	out.mask = kTlasInstanceMask;
	out.instanceShaderBindingTableRecordOffset = kTlasInstanceSbtRecordOffset;
	out.flags = kTlasInstanceFlags;
	out.accelerationStructureReference = placed.blasAddress;
}

/**
 * 分配实例数组 buffer 并把排布好的实例 **CPU 直写**进去（`buildTlas` 的第 ③ 步）。
 *
 * 单独成函数的判据 = 它有完整的输入输出（排布结果 → 一块写好内容、地址已核对的 buffer），
 * 失败出口也自成一类（分配失败 / 地址为 0 / 对齐不符 / 映射为空），与"构建失败"不是同一格。
 *
 * @param device 逻辑设备
 * @param resources 资源层（分配器）
 * @param placed 排布好的实例（下标 = objectSlot）
 * @return 写好内容的 buffer（设备地址 = `instances.data.deviceAddress`；调用方持有到析构）
 */
std::expected<VmaBuffer, Error> writeInstanceBuffer(const vk::raii::Device& device,
	RGL::Resources& resources, std::span<const TlasPlacedInstance> placed) {
	const vk::DeviceSize bytes = sizeof(vk::AccelerationStructureInstanceKHR) * placed.size();
	auto buffer = allocateHostMappedBuffer(device, resources, bytes, "rt_assembly/tlas_instances");
	if (!buffer)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: TLAS 实例数组分配失败（{} 字节 / {} 实例）", bytes, placed.size())});
	const auto base = buffer->getDeviceAddress();
	if (base == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			"rtgi: TLAS 实例数组设备地址为 0（buffer 没带 eShaderDeviceAddress）"});
	// 16B 对齐（VUID-…-pInfos-03715）：这里只**核对**、不 alignUp——把地址挪走会让 CPU 侧写进去的那份
	// 与 GPU 读的那份对不上（实例数组是"直写"，不像 scratch 只是构建器的临时工）。
	if ((base % kInstancesAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
			"rtgi: TLAS 实例数组基址 {:#x} 不是 {} 的倍数（VUID-…-pInfos-03715）",
			base, kInstancesAddressAlignment)});
	auto* dst = static_cast<vk::AccelerationStructureInstanceKHR*>(buffer->getMappedData());
	for (size_t slot = 0; slot < placed.size(); ++slot)
		fillInstance(placed[slot], dst[slot]);
	// 映射内存**不保证** host-coherent（独显无 large-BAR 时 CPU_TO_GPU 落在非 coherent 系统内存）；
	// coherent 上这次调用是 VMA 内部的提前返回，代价为零。完整理由 → meshlet_geometry_impl 第 3 条。
	vmaFlushAllocation(buffer->allocatorBlock->handle, buffer->allocation, 0, bytes);
	return std::move(*buffer);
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
	const glm::dvec3& origin) {
	auto& self = *impl;
	// 三条调用次序契约（门关 / 早于 submitBuilds / 被调第二次）→ `Impl::checkTlasContract`
	if (auto contract = self.checkTlasContract(instances.size()); !contract)
		return std::unexpected(std::move(contract).error());
	self.tlasStartNs = steadyNowNs();
	try {
		// ① 三条设备上限（本仓首次落盘读数）+ 容量核对。🔴 不够 = Error 而**不是静默截断**：截断的
		//    症状是"部分几何在射线世界里不存在"，而光栅画面照样是满的（VUID-…-pInfos-03801）。
		const auto& props = self.ensureProps();
		if (instances.size() > static_cast<size_t>(props.maxInstanceCount))
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS 实例数 {} 超过设备上限 maxInstanceCount={}（不截断：截断 = 一部分几何"
				"在射线世界里静默不存在）", instances.size(), props.maxInstanceCount)});
		// ② 排布（决定 A）：下标 = objectSlot，逐槽填该资产的 BLAS 设备地址。三条拒绝住在纯函数里。
		//    空间换算也在里面（`toRelative(world, origin)`）——TLAS 与光追消费者住同一个 RT 原点空间。
		auto placed = placeTlasInstances(instances, self.blasAddresses, origin);
		if (!placed)
			return std::unexpected(std::move(placed).error());
		// ③ 实例数组：host-visible buffer + CPU 直写（无 staging，先例 meshlet_geometry）。
		// 分配 / 地址核对 / 逐格填 / flush 收在 `writeInstanceBuffer`——它有自己的失败出口类。
		auto buffer = writeInstanceBuffer(self.device.getDevice(), self.resources, *placed);
		if (!buffer)
			return std::unexpected(std::move(buffer).error());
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
		// 那个 compute shader 里执行，所以正确写法就是 compute 阶段（与 `emitBuildBarrier` 同结论）。
		emitBuildBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eAccelerationStructureReadKHR);
		cmd.end();
		if (auto submitted = submitCmdBufferAndWait(self.device.getDevice(), cmd,
			self.device.getGraphicsQueue(), "rtgi", "tlas"); !submitted)
			return std::unexpected(std::move(submitted).error());
		self.cmd.reset();  // 交回命令池（池本体属 DeviceContext，不归本类）
		self.retiredScratch.clear();  // wait 已返回：没有东西再引用被换下来的旧 scratch
		// ⑥ 记账 + 对账表。🔴 对账读的是**真正建进 TLAS 的那一份**（从 placed 取，不从入参取）——
		// 否则决定 B 比的是"装配层打算写的"与"光栅实际用的"，而 TLAS 里到底有什么没人看过。
		self.tlas = std::move(*entry);
		self.instanceBuffer = std::move(*buffer);
		self.instanceBytes = sizeof(vk::AccelerationStructureInstanceKHR) * placed->size();
		self.tlasBackingBytes = sizes.accelerationStructureSize;
		// 🔴 RT 原点与实例矩阵同一次成功构建落地：两者必须来自同一个 `origin`，否则消费者
		// 减的是另一个数（射线与几何差一个平移，画面照样"看着像对的"）。
		self.rtOrigin = origin;
		// 🔴 查 TLAS 设备地址（全仓第一次——此前只有 BLAS 查过，见 `recordBlasAddress`）。刀 4 探针
		// 把它写进 descriptor heap 的 AS 描述符（`pAddressRange.pAddress`）来 traceRayInline。
		// raii 入口名**去掉了 `Device`**：`getAccelerationStructureAddressKHR(…InfoKHR)`。句柄一存在
		// 就可查（不必等提交，与 BLAS 同）；地址为 0 = AS 地址入口没启用（与 recordBlasAddress 同判据）。
		{
			vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
			addrInfo.accelerationStructure = self.tlas->acceleration;
			self.tlasAddress = self.device.getDevice().getAccelerationStructureAddressKHR(addrInfo);
			if (self.tlasAddress == 0u)
				return std::unexpected(Error{ErrorCode::VulkanError,
					"rtgi: TLAS 设备地址为 0（AS 地址入口没启用？）——刀 4 探针将无法 trace"});
			// 🔴 256 对齐现查现报（`VUID-VkResourceDescriptorInfoEXT-type-11454`：探针把本地址写进
			// descriptor heap 的 AS 描述符时那条是硬要求）。背身 buffer 已按 `kAsBackingAlignment`
			// 分配，本条**不是**重复劳动：它钉的是"驱动把 AS 放在背身 buffer 的哪一格"这个我们
			// 不控制的自由度——哪天驱动不再从 offset 0 起放，这里出一条可归因 Error，而不是让探针
			// 在写描述符时被 VVL 拦（实录：bistro 首跑 `…(0xffff8001cfd11380) is not aligned to 256`）。
			if ((self.tlasAddress % kAsBackingAlignment) != 0u)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: TLAS 设备地址 {:#x} 不是 {} 的倍数（VUID-…-type-11454）——"
					"探针的 AS 描述符写不进去", self.tlasAddress, kAsBackingAlignment)});
		}
		self.tlasWorldBySlot.clear();
		self.tlasWorldBySlot.reserve(placed->size());
		for (const auto& one : *placed)
			self.tlasWorldBySlot.push_back(one.world);
		if (auto* logger = RLLogger::getInstance()) {
			// 本行是刀 3 的主要可观测产物：实例数 / 两笔显存账 / 耗时 / **三条设备上限的首次读数**
			// （maxInstanceCount / maxGeometryCount / maxPrimitiveCount 此前全仓零落盘读数）。
			// 耗时口径 = 进入 buildTlas → 本次 wait 返回（含排布、CPU 直写、尺寸查询与那次 GPU 往返）。
			logger->info("rtgi: TLAS 装配 {} 实例 / backing={} B / 实例数组={} B / 耗时 {:.2f} ms"
				" / RT 原点=({:.3f}, {:.3f}, {:.3f})"
				" / 设备上限 maxInstanceCount={} maxGeometryCount={} maxPrimitiveCount={}",
				placed->size(), self.tlasBackingBytes, self.instanceBytes,
				toMs(steadyNowNs() - self.tlasStartNs), self.rtOrigin.x, self.rtOrigin.y,
				self.rtOrigin.z, props.maxInstanceCount,
				props.maxGeometryCount, props.maxPrimitiveCount);
		}
		return {};
	} catch (const vk::SystemError& e) {
		// 与 buildBlas 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 构建 TLAS 抛异常：{}", e.what())});
	}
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

}  // namespace RGL
