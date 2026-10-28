module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；rlvk 文件头写明的例外，先例 VmaBuffer）
#include <glm/glm.hpp>  // Impl::tlasWorldBySlot 的成员类型（import 不带的名字要自己 include，先例 render_list）
#include <fmt/format.h>
module rt_assembly:impl;

import rt_assembly;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import timing_util;  // steadyNowNs / toMs（汇总行的耗时口径）

namespace RGL {

/**
 * 一枚 BLAS 的两件 GPU 资源。
 *
 * 住 `namespace RGL` 而**不是**匿名命名空间：它是 `RtAssembly::Impl`（外部链接实体）的成员类型，
 * 匿名命名空间会把它变成内部链接类型。本单元不 export 它，因此它的可见面已经恰好是"本模块内部"，
 * 不需要再套一层内部链接。
 *
 * 🔴 **成员声明顺序是功能性的**：析构按逆序 ⟹ 先声明 `backing`、后声明 `acceleration`，销毁时才是
 * **先 AS 句柄、后背身 buffer**。写反 = AS 句柄短暂引用一块已 `vmaDestroyBuffer` 的内存（AGENTS
 * 生命周期红线里"悬空指针不报错"那一类的显存版）。
 */
struct BlasEntry {
	/** AS 的背身 buffer（`vkCreateAccelerationStructureKHR` 只是给它打上 AS 解释）。 */
	VmaBuffer backing;
	/** 建在 backing 上的 bottom-level AS 句柄。 */
	vk::raii::AccelerationStructureKHR acceleration;
};

/**
 * TLAS 的两件 GPU 资源（批 2 刀 3）——与 `BlasEntry` **同构而不合并**，成员声明顺序的红线同理
 * （先声明 backing、后声明句柄 ⟹ 逆序析构 = 先毁 AS 句柄、再毁背身 buffer）。
 *
 * 为什么不复用那个类型：复用要么给它改名（`docs/rtgi批2_场景TLAS.md` 的事实表按 `BlasEntry` 记着
 * 批 1 那条"声明顺序是功能性的"，改名会让那条指针悬空），要么让一个类型名同时指两种 AS（读代码时
 * "这一格是 BLAS 还是 TLAS"又得回去看容器长什么样）。四行的重复换掉这两件事，划算。
 */
struct TlasEntry {
	/** TLAS 背身 buffer。 */
	VmaBuffer backing;
	/** 建在 backing 上的 top-level AS 句柄。 */
	vk::raii::AccelerationStructureKHR acceleration;
};

// 🔴 两枚**布局事实**（出处 = `vulkan_core.h` 的 `VkTransformMatrixKHR` / 
// `VkAccelerationStructureInstanceKHR`）：实例整枚 64B、变换 3×4 行主序 48B。
// 实例数组是按 `sizeof(元素)` 算 stride 与总字节数的，所以这两条不成立时错的不是"某个字段"，
// 而是**每条实例都读到邻居的字节**（VVL 不报，射线照样命中"合法但错误"的几何）。
static_assert(sizeof(vk::TransformMatrixKHR) == 3u * 4u * sizeof(float));
static_assert(sizeof(vk::AccelerationStructureInstanceKHR) == 64u);

namespace {

/**
 * 顶点 position 的采样格式。
 *
 * 两种引擎顶点布局（`ModelVertex` 48B / `RGL::Vertex` 24B）的 position 都在偏移 0、都是 `float3`
 * （前者由反射生成物 `model_types_generated` 的逐字段 `static_assert` 保证），所以 BLAS 直吃现有
 * 顶点池、**不需要**为 RT 另建 position-only 副本（`tests/test_rt_assembly.cppm` 的 Q6 读数）。
 */
constexpr vk::Format kPositionFormat = vk::Format::eR32G32B32Sfloat;

/**
 * scratch 的增长倍率。
 *
 * 1591 个尺寸各异的资产若逐次"精确按需"分配，每遇到更大的就换一块——换块次数退化成几十上百次，
 * 而每次换块都要把旧块挂进退役列表（它已被本命令缓冲里**尚未提交**的构建引用，不能立刻释放）。
 * 取 `max(需求, 现值 × 2)` 把换块次数压到 log2(峰值/首值) 量级。
 */
constexpr uint64_t kScratchGrowFactor = 2;

/** 顶点/索引设备地址的对齐要求（两条 VUID 在本处口径相同，见 validateGeometry 的注释）。 */
constexpr uint64_t kGeometryAddressAlignment = 4;

/**
 * TLAS 实例数组基址的对齐要求（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03715`：
 * `arrayOfPointers == FALSE` 时 `instances.data.deviceAddress` 须 16B 对齐）。
 * VMA 的 buffer 基址实测只落 64/128 ⟹ 天然满足，本常数只用于**核对**（不 alignUp，理由见调用点）。
 */
constexpr vk::DeviceSize kInstancesAddressAlignment = 16;

/**
 * 三角形几何描述。去索引与带索引走**同一个函数**（`tests/test_rt_assembly.cppm` 刀 4 的结论：两种
 * 形态除几何描述外必须逐字共用，否则不一致会被归因到别处）。
 *
 * @param input 几何输入（`indexAddress == 0` = 去索引展开）
 * @return 可直接进 `pGeometries` 的几何描述
 */
vk::AccelerationStructureGeometryKHR makeTrianglesGeometry(const BlasInput& input) {
	vk::AccelerationStructureGeometryKHR geom{};  // sType 由 hpp 的默认成员初值带（不手抄）
	geom.geometryType = vk::GeometryTypeKHR::eTriangles;
	geom.flags = vk::GeometryFlagBitsKHR::eOpaque;
	auto& tri = geom.geometry.triangles;
	tri.vertexFormat = kPositionFormat;
	tri.vertexData.deviceAddress = input.vertexAddress;
	tri.vertexStride = input.vertexStride;
	tri.maxVertex = input.vertexCount - 1u;
	tri.transformData.deviceAddress = 0;  // 无 per-geometry 变换（实例变换是批 2 TLAS 的事）
	if (input.indexAddress != 0u) {
		tri.indexType = vk::IndexType::eUint32;  // 引擎内建几何的索引口径（cubeIndices = uint32）
		tri.indexData.deviceAddress = input.indexAddress;
	} else {
		// 去索引：indexType **必须**显式写 eNoneKHR。hpp 的默认成员初值是 eUint16，留默认 = 声明了
		// 一个假的索引类型而 indexData 是 0（夹具的 C1 变异实测过"索引类型错"有多静默：坏 BLAS 与
		// 好 BLAS 的 as/scratch 逐字节相同、VVL 零 error）。
		tri.indexType = vk::IndexType::eNoneKHR;
	}
	return geom;
}

/**
 * BLAS 构建信息骨架。
 *
 * `dstAccelerationStructure` 与 `scratchData` 留空：`getAccelerationStructureBuildSizesKHR` 先于
 * 分配跑，而它不读这两个字段。
 * @param geom 上面拼好的几何描述（本函数只存指针，调用方保证其存活期覆盖本次构建）
 * @return 构建信息
 */
vk::AccelerationStructureBuildGeometryInfoKHR makeBuildInfo(
	const vk::AccelerationStructureGeometryKHR& geom) {
	vk::AccelerationStructureBuildGeometryInfoKHR info{};
	info.type = vk::AccelerationStructureTypeKHR::eBottomLevel;
	info.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
	// 启动期建一次、之后只被 ray query 读 ⟹ fast-trace 而非 fast-build（与夹具同口径）
	info.flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace;
	info.geometryCount = 1;
	info.pGeometries = &geom;
	return info;
}

/**
 * 三角形数：带索引看索引、去索引看顶点（与引擎两侧同口径：`cubeIndices.size() / 3`、gltf 的
 * `triangleCount = vertices.size() / 3`）。
 * @param input 几何输入
 * @return primitive 数（同时是 `getBuildSizes` 的 maxPrimitiveCount 与构建 range 的 primitiveCount）
 */
uint32_t primitiveCountOf(const BlasInput& input) {
	return (input.indexAddress != 0u ? input.indexCount : input.vertexCount) / 3u;
}

/**
 * 输入自检：三角形非零 + 两条地址对齐。
 *
 * 对齐两条（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03711` / `-03712`）：`vertexData` 按
 * `vertexFormat` 的分量大小（本处 float = 4B）、`indexData` 按索引元素宽度（uint32 = 4B）对齐。
 * 引擎侧 `vertexOffset` 是 48B 顶点的累加偏移、索引 buffer 是独占分配，正常都满足——这里显式查，
 * 是因为"驱动给了一个对齐地址"不是断言，而**读半字节正是元素宽度这类错的物理形态**。
 *
 * @param input 待校验的几何输入
 * @return Error = 本次输入不该往下录（消息里带资产身份）
 */
std::expected<void, Error> validateGeometry(const BlasInput& input) {
	if (primitiveCountOf(input) == 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 无三角形（顶点 {} / 索引 {}），不建 BLAS", input.label,
				input.vertexCount, input.indexCount)});
	if ((input.vertexAddress % kGeometryAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 顶点地址 {:#x} 不是 {} 的倍数", input.label,
				input.vertexAddress, kGeometryAddressAlignment)});
	if (input.indexAddress != 0u && (input.indexAddress % kGeometryAddressAlignment) != 0u)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 索引地址 {:#x} 不是 {} 的倍数", input.label,
				input.indexAddress, kGeometryAddressAlignment)});
	return {};
}

/**
 * AS 构建后的依赖 barrier（`accelstructures.adoc` 的隐式依赖要应用自己发）。
 *
 * 🔴 **dst 阶段不能写 `RAY_TRACING_SHADER_BIT_KHR`**：`VUID-VkMemoryBarrier2-dstStageMask-07946`
 * 要求 `rayTracingPipeline` 特性，而本路线只开 ray **query**（拍板⑤）。ray query 是在**调用它的那个
 * shader** 里执行的 ⟹ 正确写法是 compute 阶段。夹具 `emitBuildBarrier` 同一结论。
 *
 * @param cmd 录制中的命令缓冲
 * @param dstStage 下游阶段（scratch 复用 = AS_BUILD；对 shader 可见 = COMPUTE_SHADER）
 * @param dstAccess 下游访问位（scratch 那条须含 WRITE，见调用点注释）
 */
void emitBuildBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 dstStage,
	vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR;
	barrier.srcAccessMask = vk::AccessFlagBits2::eAccelerationStructureWriteKHR;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.memoryBarrierCount = 1;
	dep.pMemoryBarriers = &barrier;
	cmd.pipelineBarrier2(dep);
}

/**
 * 向上取整到 `align` 的整数倍（`align` ≥ 1；本文件唯一调用点传设备查来的 scratch 对齐）。
 * @param value 待取整的值
 * @param align 对齐粒度
 * @return 不小于 value 的最小 `align` 倍数
 */
constexpr vk::DeviceSize alignUp(vk::DeviceSize value, vk::DeviceSize align) {
	return (value + align - 1) / align * align;
}

/**
 * 查本设备的 **AS 属性块**（`vkGetPhysicalDeviceAccelerationStructurePropertiesKHR`）。
 *
 * 🔴 这个块**必须问、不能抄**，也不能干脆不处理。门开首跑的 VVL 实录（本机 RADV STRIX_HALO）：
 * `pInfos[0].scratchData.deviceAddress (0xffff8001cfd11280) must be aligned to
 * minAccelerationStructureScratchOffsetAlignment (256)` —— 也就是 **VMA 给的 buffer 设备地址只落到
 * 64/128 对齐**，而设备要 256。规范把这件事明确交给应用（`accelstructures.adoc` 的 NOTE："The
 * required alignment of the device addresses passed in to parameters below might not be provided by
 * the base address of a VkBuffer created with the correct usage flags and must still be manually
 * aligned by the application code"）。
 *
 * ⚠ 夹具那条路没撞上这个：它每次构建都新建一块 scratch，分配器恰好给了对齐的地址。**"别人跑通了"
 * 不是判据**，本模块复用 scratch + 换了分配时序，就把它撞出来了。
 *
 * 批 2 刀 3 起本函数是**唯一**的属性查询口：scratch 对齐与三条 AS 上限（`maxInstanceCount` /
 * `maxGeometryCount` / `maxPrimitiveCount`，本仓首次落盘读数）读的是同一次查询的同一份结果。
 *
 * @param device 设备层（物理设备属性链；门开时 `VK_KHR_acceleration_structure` 必已启用）
 * @return 属性块（按值返回，由 `Impl::asProps` 缓存）
 */
vk::PhysicalDeviceAccelerationStructurePropertiesKHR queryAsProperties(
	RGL::DeviceContext& device) {
	const auto props = device.getPhysicalDevice().getProperties2<
		vk::PhysicalDeviceProperties2,
		vk::PhysicalDeviceAccelerationStructurePropertiesKHR>();
	return props.get<vk::PhysicalDeviceAccelerationStructurePropertiesKHR>();
}

/**
 * 从属性块取 **scratch 设备地址对齐要求**（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03703`）。
 * @param props 上面查来的属性块
 * @return 对齐字节数（属性报 0/1 时按 1 处理，避免除零，语义 = 无额外要求）
 */
vk::DeviceSize scratchAlignmentOf(
	const vk::PhysicalDeviceAccelerationStructurePropertiesKHR& props) {
	const auto alignment = props.minAccelerationStructureScratchOffsetAlignment;
	return alignment > 1u ? static_cast<vk::DeviceSize>(alignment) : 1;
}

/**
 * 分配一块 GPU-only buffer。
 *
 * AS 背身与 scratch 的差别只在 usage 位，其余（内存类型、独占共享、逐分配挂号）完全一致，共用这一处。
 * `name` 是 `const char*` 而**不是** `std::string_view`：VMA 台账存的是指针（债-31 要求静态字面量），
 * 从 string_view 取 `.data()` 会拿到一个不保证以 NUL 结尾的缓冲。
 *
 * @param device 逻辑设备（`createBufferWithAddress` 要查 BDA；普通 createBuffer 不查、地址恒 0）
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param usage 用途位
 * @param name 逐分配归因名（静态字面量）
 * @return buffer；Error = VMA 分配失败
 */
std::expected<VmaBuffer, Error> allocateGpuBuffer(const vk::raii::Device& device,
	RGL::Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, nullptr, name);
	if (!made)
		return std::unexpected(std::move(made).error());
	return std::move(*made);
}

/**
 * 建一枚 AS 的两件 GPU 资源（背身 buffer + 打在其上的句柄）。BLAS 与 TLAS **共用这一处**：
 * 两者只差 `type` 与台账名，其余（usage 位、内存类型、句柄创建）逐字相同。
 *
 * 句柄创建走 raii 入口，失败**抛** `vk::SystemError`——本函数不 catch，由调用方的边界统一转
 * Error（两处都转会把同一条契约写两遍）。
 *
 * @tparam EntryType `BlasEntry` 或 `TlasEntry`（两者同构：backing 在前、句柄在后）
 * @param device 逻辑设备
 * @param resources 资源层（分配器）
 * @param bytes AS 背身字节数（`getBuildSizes` 的读数）
 * @param type eBottomLevel / eTopLevel
 * @param allocName 逐分配归因名（静态字面量）
 * @param what 出错消息里的身份（BLAS 传 `BlasInput::label`，TLAS 传 "TLAS"；静态存活）
 * @return 两件资源；Error = 分配失败
 */
template <typename EntryType>
std::expected<EntryType, Error> createAsEntry(const vk::raii::Device& device,
	RGL::Resources& resources, vk::DeviceSize bytes, vk::AccelerationStructureTypeKHR type,
	const char* allocName, std::string_view what) {
	auto backing = allocateGpuBuffer(device, resources, bytes,
		vk::BufferUsageFlagBits::eAccelerationStructureStorageKHR
			| vk::BufferUsageFlagBits::eShaderDeviceAddress,
		allocName);
	if (!backing)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: {} 的 AS 背身 buffer 分配失败（{} 字节）", what, bytes)});
	vk::AccelerationStructureCreateInfoKHR createInfo{};
	createInfo.buffer = *(*backing);  // VmaBuffer::operator* → VkBuffer
	createInfo.size = bytes;
	createInfo.type = type;
	auto acceleration = device.createAccelerationStructureKHR(createInfo);
	return EntryType{std::move(*backing), std::move(acceleration)};
}

/**
 * 分配一块 **host-visible 且常驻映射**的 buffer（TLAS 实例数组专用，CPU 直写）。
 *
 * 与 `allocateGpuBuffer` 的差别不是"换个 usage 位"，而是**两条不同的分配策略**：内存类型
 * （GPU_ONLY vs CPU_TO_GPU）、要不要映射、要不要拿回 `VmaAllocationInfo`。所以另开一个函数而不是
 * 给它加布尔形参——加了以后"传了 true 却忘了 flush"这类事就没有名字可查。
 *
 * 🔴 两条 usage 一条都不能少：`ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY` 是
 * `VUID-vkCmdBuildAccelerationStructuresKHR-geometry-03673` 点名的（同一条 VUID 把
 * `instances.data` 与 vertex/index/transform 并列管），`SHADER_DEVICE_ADDRESS` 是拿
 * `deviceAddress` 的前提（少了它地址恒 0，构建去读地址 0）。
 *
 * @param device 逻辑设备
 * @param resources 资源层（VMA 分配器）
 * @param bytes 字节数（> 0）
 * @param name 逐分配归因名（静态字面量）
 * @return buffer（映射指针经 `getMappedData()` 取）；Error = VMA 分配失败 / 映射为空
 */
std::expected<VmaBuffer, Error> allocateHostMappedBuffer(const vk::raii::Device& device,
	RGL::Resources& resources, vk::DeviceSize bytes, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	info.sharingMode = vk::SharingMode::eExclusive;
	// 常驻映射 + 顺序写 = 引擎那条"CPU 直写、无 staging"的现成路（先例 meshlet_geometry）。
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocData{};
	auto made = resources.getAllocator().createBufferWithAddress(device, info, alloc, &allocData,
		name);
	if (!made)
		return std::unexpected(std::move(made).error());
	if (allocData.pMappedData == nullptr)
		return std::unexpected(Error{ErrorCode::VMASuccessFailed,
			fmt::format("rtgi: {} 的映射指针为空（MAPPED_BIT 没被兑现？）", name)});
	return std::move(*made);
}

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

}  // namespace

/**
 * `RtAssembly` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头的"缝"的说明）。
 *
 * 🔴 **数据成员的声明顺序 = 析构逆序，这条顺序是功能性的**：`cmd` 在最前（最后才没它，它引用的
 * buffer 都在它之前销毁）→ `entries`（AS 先于各自 backing，见 `BlasEntry`）→ scratch 与退役列表
 * → 刀 3 的 TLAS 三件。TLAS 排在 `entries` **之后** ⟹ 逆序析构才是"先毁 TLAS、再毁它实例数组里
 * 引用的那些 BLAS"（反过来 = TLAS 短暂持有一批悬空的 `accelerationStructureReference`，而它不报错，
 * 只在被追时读垃圾）。本类整体又必须先于 `DeviceContext` 与 `Resources`（allocator）析构——
 * 由装配层的声明顺序保证。
 *
 * ## 🔴 拆分预案（owner 2026-10-28 拍定：本刀**不拆**，但预案不许丢）
 * 本文件现在 465 代码行 / 上限 500。不拆的理由：护栏没红、本刀 brief 明写「不新开 `.cppm`」、
 * 而拆分的验证成本（gates + 两次冒烟 + 三枚截图锚）高于收益。
 * **刀 4 若再往本模块加东西，就先按下面这条职责边界拆，别把新代码继续堆进来**：
 *  - `module rt_assembly:core;`（接口分区）= 共享内核：两条 VMA 分配路（`allocateGpuBuffer` /
 *    `allocateHostMappedBuffer`）、`createAsEntry`、`emitBuildBarrier`、`alignUp`、AS 属性查询
 *    （`queryAsProperties` / `scratchAlignmentOf`）、`BlasEntry` / `TlasEntry`，以及**本 `Impl`
 *    的全部状态与方法**。这一刀是纯搬移，析构次序与所有权一行动不了。
 *  - `module rt_assembly:impl;` = BLAS 那条流（`buildBlas` 录制 / `submitBuilds` 批量提交）+
 *    构造/析构/访问器。
 *  - `module rt_assembly:tlas;` = TLAS 那条流（`buildTlas` 与 `makeInstancesGeometry` /
 *    `writeInstanceBuffer` / `fillInstance` 三个 helper）。
 * 拆完约 **300 / 170** 代码行（core 那份更多是因为 `Impl` 整体归它）。
 * ⚠ 拆的时候注意：这些自由函数现在住在**匿名命名空间**里，跨 TU 用就得改挂具名 namespace
 * （`alignUp` / `validateGeometry` 这类通用名有撞名风险，先 grep 再定名）。
 */
struct RtAssembly::Impl {
	/** 设备层（门位、raii device、图形队列与命令池都经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备）。 */
	bool enabled = false;
	/**
	 * 全程唯一的命令缓冲；惰性创建（首次 `buildBlas` 才分配）——这是"门关态构造不碰设备"的落点。
	 * 声明在最前 = 析构在最后（它引用下面所有 buffer）。
	 */
	std::optional<vk::raii::CommandBuffer> cmd;
	/** 已录制的 BLAS 条目（`count()` 读的就是它）。 */
	std::vector<BlasEntry> entries;
	/** 那块全程复用的唯一 scratch。 */
	std::optional<VmaBuffer> scratch;
	/** 当前 scratch 的字节数（0 = 尚未分配）。 */
	vk::DeviceSize scratchBytes = 0;
	/** 当前 scratch 的设备地址（**已按设备要求对齐**，不是 buffer 起点；分配时一并记下免重查）。 */
	vk::DeviceAddress scratchAddress = 0;
	/**
	 * 本设备的 AS 属性块（未查询 = 空；首次需要 scratch 对齐或三条上限时问一次缓存下来）。
	 * scratch 对齐与三条上限**同源**于此（两个 `getProperties2` 调用点 = 两个可漂点）。
	 * 为什么必须问而不能抄：见 `queryAsProperties` 的 VVL 实录。
	 */
	std::optional<vk::PhysicalDeviceAccelerationStructurePropertiesKHR> asProps;
	/**
	 * 被更大的 scratch 换下来的旧块，保活到 `submitBuilds()` 的 wait 返回后统一释放。
	 * 🔴 不能当场释放：旧块已被**本命令缓冲里已录制、但还没提交**的构建引用。
	 */
	std::vector<VmaBuffer> retiredScratch;
	/** scratch 峰值字节（汇总行的读数之一）。 */
	vk::DeviceSize scratchPeakBytes = 0;
	/** scratch 增长次数（= 退役列表长度；异常大 = 增长策略失效的信号）。 */
	uint32_t scratchGrowths = 0;
	/** 全部 AS 背身 buffer 的字节合计（汇总行的读数之一）。 */
	vk::DeviceSize backingBytes = 0;
	/** 首次 `buildBlas` 的时刻（0 = 还没建过；汇总行的耗时以此为起点）。 */
	uint64_t firstBuildNs = 0;
	/** `submitBuilds()` 是否跑过（析构据此判断"录了却没提交"）。 */
	bool submitAttempted = false;

	// ── 以下六样属批 2 刀 3（TLAS）。🔴 声明位置在 `scratch` / `retiredScratch` **之后**：
	// TLAS 句柄引用的是 `entries` 里那些 BLAS 的设备地址，逆序析构才是"先毁 TLAS、再毁 BLAS"。
	/**
	 * 逐资产的 BLAS 设备地址（🔴 下标 = `BlasInput::assetId`；0 = 该资产还没录过 BLAS）。
	 * 由 `buildBlas` 在句柄创建后写入（地址在句柄创建那一刻就可查，不必等提交）。
	 */
	std::vector<uint64_t> blasAddresses;
	/** 那枚（全程唯一）TLAS 的两件 GPU 资源；未建 = 空。 */
	std::optional<TlasEntry> tlas;
	/**
	 * 实例数组 buffer（host-visible，CPU 直写）。
	 *
	 * 构建完成后 TLAS 已把实例拷进自己的 backing，这块**当下**没有消费者，本类仍持有到析构，
	 * 理由只有一条、写死在这里：**拍板 ⑥（每帧 refit）的落点就是"往同一块 host-visible 分配里
	 * 重写实例数组 + 重发 `cmdBuildAccelerationStructuresKHR`"** —— 换掉它就得每次重新分配一块
	 * 常驻映射的 buffer（VMA 分配 + 映射在帧循环里是绝对不该出现的东西）。代价 = 64B × 实例数
	 * （出厂实测 101 824 B，读数进汇总行）。
	 *
	 * ⚠ 另一条常被拿来说事的理由**不成立**，别照着它改这段注释：「刀 4 命中调试可用它把
	 * `instanceIndex` 反查回资产标签」——这块 buffer 里只有**世界矩阵 + BLAS 设备地址**，
	 * slot → 资产 的映射住在 ECS（`MeshRef`）里，不在这里。
	 */
	std::optional<VmaBuffer> instanceBuffer;
	/** 实例数组字节（汇总行读数之一）。 */
	vk::DeviceSize instanceBytes = 0;
	/** TLAS 背身字节（汇总行读数之一）。 */
	vk::DeviceSize tlasBackingBytes = 0;
	/** 真正建进 TLAS 的世界矩阵表（🔴 下标 = objectSlot）；决定 B 的首帧对账读它。 */
	std::vector<glm::mat4> tlasWorldBySlot;
	/** `buildTlas` 的起点时刻（汇总行的耗时基准）。 */
	uint64_t tlasStartNs = 0;

	/**
	 * 惰性取 AS 属性块（scratch 对齐与三条上限同源，只问设备一次）。
	 * @return 本设备的 AS 属性块引用
	 */
	const vk::PhysicalDeviceAccelerationStructurePropertiesKHR& ensureProps() {
		if (!asProps)
			asProps = queryAsProperties(device);
		return *asProps;
	}

	/**
	 * 惰性取命令缓冲（一次 `begin`，全程录到 `submitBuilds` 才 `end`）。
	 * @return 录制中的命令缓冲引用
	 */
	vk::raii::CommandBuffer& ensureCmd() {
		if (!cmd) {
			// 启动期无并发（先例 texture_upload_impl）：从图形命令池取一条 primary CB。
			// ONE_TIME_SUBMIT：本 CB 只提交一次，提交后 submitBuilds 把它交回池。
			auto allocated = device.getDevice().allocateCommandBuffers(
				vk::CommandBufferAllocateInfo{*device.getGraphicsCommandPool(),
					vk::CommandBufferLevel::ePrimary, 1});
			cmd.emplace(std::move(allocated[0]));
			cmd->begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
		}
		return *cmd;
	}

	/**
	 * 按需增长那块唯一的 scratch。
	 * @param bytes 本次构建要的 scratch 字节数
	 * @param label 出错消息里的资产名（只进消息，不参与判据）
	 * @return 成功 = `scratchAddress` 可用；Error = 分配失败 / 拿不到 BDA
	 */
	std::expected<void, Error> ensureScratch(vk::DeviceSize bytes, std::string_view label) {
		if (scratch && scratchBytes >= bytes)
			return {};
		const vk::DeviceSize want = std::max(bytes, scratchBytes * kScratchGrowFactor);
		const vk::DeviceSize alignment = scratchAlignmentOf(ensureProps());
		// 多分配 (align − 1) 字节：对齐后的起点最多比 buffer 起点晚 (align − 1) 字节，于是从对齐地址起
		// 仍恰好有 want 字节可用：aligned + want ≤ (raw + align − 1) + want = raw + allocBytes。
		const vk::DeviceSize allocBytes = want + alignment - 1;
		auto made = allocateGpuBuffer(device.getDevice(), resources, allocBytes,
			vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
			"rt_assembly/scratch");
		if (!made)
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: scratch 分配失败（{} 字节，资产 {}）", allocBytes, label)});
		const auto base = made->getDeviceAddress();
		if (base == 0u)  // BDA 为 0 = buffer 没带 eShaderDeviceAddress，构建会静默读地址 0
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: scratch 设备地址为 0（资产 {}）", label)});
		if (scratch)
			retiredScratch.push_back(std::move(*scratch));  // 理由见退役列表的注释
		scratch = std::move(*made);
		scratchBytes = want;
		// 🔴 交给构建的是**对齐后**的地址，不是 buffer 起点（见 queryAsProperties 的 VVL 实录）
		scratchAddress = alignUp(base, alignment);
		scratchPeakBytes = std::max(scratchPeakBytes, want);
		++scratchGrowths;
		return {};
	}

	/**
	 * 登记一枚 BLAS 的**设备地址**（下标 = `BlasInput::assetId`；TLAS 实例引用的就是它）。
	 *
	 * 🔴 同一个 assetId 登记两次 = 后一次覆盖前一次，而 TLAS 只会引用到后者：前那条几何**从射线世界
	 * 里消失**，光栅照画、画面照样是满的，VVL 一声不响。这种"两个解释都自洽"的形态只能在这里当场
	 * 拒掉（`buildBlas` 的调用点本应是 assetId 的 1:1 遍历，重复 = 装配层写坏了）。
	 *
	 * @param assetId 资产表下标
	 * @param entry 刚建好的 BLAS（句柄已存在 ⟹ 地址此刻就可查，不必等提交）
	 * @return Error = 重复登记 / 地址为 0（`VUID-…-pInfos-12281` 允许引用为 0，但那是"空实例"的
	 *         显式写法，不是本函数该放行的形态——引擎侧 0 只意味着"没查到"）
	 */
	std::expected<void, Error> recordBlasAddress(uint32_t assetId, const BlasEntry& entry) {
		if (assetId >= blasAddresses.size())
			blasAddresses.resize(static_cast<size_t>(assetId) + 1u, 0);
		if (blasAddresses[assetId] != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 资产 {} 重复登记 BLAS 地址（已有 {:#x}）——buildSceneBlas 的 assetId 不再 1:1",
				assetId, blasAddresses[assetId])});
		vk::AccelerationStructureDeviceAddressInfoKHR addrInfo{};
		addrInfo.accelerationStructure = entry.acceleration;
		const auto address = device.getDevice().getAccelerationStructureAddressKHR(addrInfo);
		if (address == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 资产 {} 的 BLAS 设备地址为 0（AS 地址入口没启用？）", assetId)});
		blasAddresses[assetId] = address;
		return {};
	}

	/**
	 * `buildTlas` 的三条**调用次序**契约核对（门关 / 早于 `submitBuilds()` / 被调第二次）。
	 *
	 * 单独成函数的理由不是复杂度（虽然它确实把 buildTlas 的认知复杂度压回阈值内）：这三条的**共同**
	 * 语义是"装配层接线接错了次序"，与"构建本身失败"是两类归因——前者永远去 main 找，后者去设备侧找。
	 */
	std::expected<void, Error> checkTlasContract(size_t instanceCount) const {
		if (!enabled)
			return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
				"rtgi: 门关态调用 buildTlas（{} 条实例）——设备未启用 accelerationStructure",
				instanceCount)});
		// 🔴 BLAS 那批必须**已经提交**：否则本函数会去 end()/submit 一条还装着未提交 BLAS 构建的命令
		// 缓冲——构建次序侥幸是对的，而析构那条"录了却没提交"的护栏从此读不到真相。
		if (cmd && !submitAttempted)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: buildTlas 早于 submitBuilds()：BLAS 还录在命令缓冲里没提交"});
		if (tlas)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: buildTlas 被调用第二次——本刀只有一枚 TLAS，重复建会毁掉刀 4 可能已引用的句柄"});
		return {};
	}
};

RtAssembly::RtAssembly(RGL::DeviceContext& device, RGL::Resources& resources)
	: impl(std::make_unique<Impl>(
		Impl{.device = device, .resources = resources, .enabled = device.rtgiEnabled()})) {}

RtAssembly::~RtAssembly() {
	// 🔴 "录了却从未提交"必须出声：这种形态下 count() **看着是对的**，而 GPU 上一枚加速结构都没有
	// ——正是本项目最反感的那种"看起来已完工"。正常路径由装配层调 submitBuilds()，走到这里说明漏了。
	if (impl->cmd && !impl->submitAttempted) {
		if (auto* logger = RLLogger::getInstance())
			logger->error("rtgi: 录制了 {} 条 BLAS 构建却从未提交（漏调 submitBuilds？）"
				"—— GPU 上这些加速结构并不存在", impl->entries.size());
	}
	// 销毁本身交给成员析构：entries 先毁（AS 先于 backing，见 BlasEntry 的声明顺序），再毁 scratch
	// 与退役列表，最后毁命令缓冲。全部先于 DeviceContext / Resources（allocator）析构。
}

std::expected<void, Error> RtAssembly::buildBlas(const BlasInput& input) {
	auto& self = *impl;
	// 门关 = 设备没启 accelerationStructure 特性，任何 AS 入口都是未定义行为。这里出声而不是静默
	// 返回成功：静默的"成功"会让调用方以为门开着、真的建出了东西。
	if (!self.enabled)
		return std::unexpected(Error{ErrorCode::FeatureUnavailable,
			fmt::format("rtgi: 门关态调用 buildBlas（资产 {}）——设备未启用 accelerationStructure",
				input.label)});
	if (self.firstBuildNs == 0u)
		self.firstBuildNs = steadyNowNs();
	if (auto valid = validateGeometry(input); !valid)
		return std::unexpected(std::move(valid).error());

	try {
		// 🔴 geom 必须是**具名局部量**：info 存的是它的地址（pGeometries），写成
		// makeBuildInfo(makeTrianglesGeometry(input)) 会让那个临时量在全表达式结束时就没了，
		// 录进去的是一条指向已回收栈帧的指针——编译照过、VVL 也不一定报。
		const auto geom = makeTrianglesGeometry(input);
		auto info = makeBuildInfo(geom);
		const uint32_t primitiveCount = primitiveCountOf(input);
		const auto sizes = self.device.getDevice().getAccelerationStructureBuildSizesKHR(
			vk::AccelerationStructureBuildTypeKHR::eDevice, info, primitiveCount);
		// 阳性锚点：构建器报 0 尺寸 = 后面全是"建了个空东西却看着能用"
		if (sizes.accelerationStructureSize == 0u || sizes.buildScratchSize == 0u)
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: 资产 {} 的构建尺寸报 0（as={} scratch={}）", input.label,
					sizes.accelerationStructureSize, sizes.buildScratchSize)});

		if (auto ready = self.ensureScratch(sizes.buildScratchSize, input.label); !ready)
			return std::unexpected(std::move(ready).error());
		auto entry = createAsEntry<BlasEntry>(self.device.getDevice(), self.resources,
			sizes.accelerationStructureSize, vk::AccelerationStructureTypeKHR::eBottomLevel,
			"rt_assembly/blas_backing", input.label);
		if (!entry)
			return std::unexpected(std::move(entry).error());
		// 登记逐资产设备地址（TLAS 实例引用的就是它）。句柄一存在就可查，不必等提交。
		if (auto recorded = self.recordBlasAddress(input.assetId, *entry); !recorded)
			return std::unexpected(std::move(recorded).error());

		info.dstAccelerationStructure = entry->acceleration;
		info.scratchData.deviceAddress = self.scratchAddress;
		vk::AccelerationStructureBuildRangeInfoKHR range{};
		range.primitiveCount = primitiveCount;
		std::array<vk::AccelerationStructureBuildRangeInfoKHR const*, 1> ranges{&range};

		auto& cmd = self.ensureCmd();
		cmd.buildAccelerationStructuresKHR(info, ranges);
		// scratch 复用的写-写保护（`accelstructures.adoc` [[acceleration-structure-scratch]]：scratch
		// 访问须用 AS_BUILD 阶段 + READ|WRITE 同步）。dst 缺 WRITE 就是放过一次 scratch 竞争，而它
		// 只在"下一次构建读到上一次的中间数据"时表现为随机坏 AS——VVL 报不出来。
		emitBuildBarrier(cmd, vk::PipelineStageFlagBits2::eAccelerationStructureBuildKHR,
			vk::AccessFlagBits2::eAccelerationStructureReadKHR
				| vk::AccessFlagBits2::eAccelerationStructureWriteKHR);

		self.backingBytes += sizes.accelerationStructureSize;
		self.entries.push_back(std::move(*entry));
		return {};
	} catch (const vk::SystemError& e) {
		// raii 入口（尺寸查询 / 句柄创建）失败抛异常，而本函数的契约是"不抛、返回可归因 Error"。
		// 资产身份必须拼进消息——否则只剩一条 "Result eErrorInitializationFailed"，1591 个资产里
		// 哪一个炸的无从知道。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 构建 BLAS 抛异常：{}", input.label, e.what())});
	}
}

std::expected<void, Error> RtAssembly::submitBuilds() {
	auto& self = *impl;
	if (!self.enabled)
		return {};  // 门关：零调用、零日志（门关态冒烟里"没有 BLAS 汇总行"就是这条的判据）
	self.submitAttempted = true;
	const uint64_t startNs = self.firstBuildNs != 0u ? self.firstBuildNs : steadyNowNs();
	if (self.cmd) {
		try {
			// 最后一条 barrier：AS 内容对后续 shader 可见。放在**全部构建之后**补一条，而不是逐条
			// 构建各带一个 COMPUTE_SHADER dst——录制时并不知道哪一条是最后一条，而一条全局 barrier
			// 覆盖此前所有构建，语义严格更强。
			emitBuildBarrier(*self.cmd, vk::PipelineStageFlagBits2::eComputeShader,
				vk::AccessFlagBits2::eAccelerationStructureReadKHR);
			self.cmd->end();
		} catch (const vk::SystemError& e) {
			return std::unexpected(Error{ErrorCode::VulkanError,
				fmt::format("rtgi: BLAS 命令收尾失败：{}", e.what())});
		}
		if (auto submitted = submitCmdBufferAndWait(self.device.getDevice(), *self.cmd,
			self.device.getGraphicsQueue(), "rtgi", "blas_batch"); !submitted)
			return std::unexpected(std::move(submitted).error());
		self.cmd.reset();  // 交回命令池（池本体属 DeviceContext，不归本类）
		// 退役的旧 scratch 到这里才可以释放：wait 已返回、命令缓冲已交回池，再没有任何东西引用它们。
		// 留到 ~RtAssembly 也能对，但那是把"增长过程中借的几百 KB ~ 几 MB"一路挂到进程结束
		// （本机实测 5 块合计 16.76 MiB，其中峰值之外的那几块纯属白占）。
		self.retiredScratch.clear();
	}
	if (auto* logger = RLLogger::getInstance()) {
		// 本行是刀 5b 的主要可观测产物：条数 / 显存两笔账 / 整段耗时。耗时口径 = 首次 buildBlas
		// → 本次 wait 结束，含 1591 次尺寸查询与录制，也含那一次 GPU 构建往返（只计 CPU 侧录制时间
		// 会把"构建其实很慢"这件事完全藏起来）。
		logger->info("rtgi: BLAS 装配 {} 条 / AS backing={} B / scratch 峰值={} B（增长 {} 次）"
			"/ 耗时 {:.2f} ms", self.entries.size(), self.backingBytes, self.scratchPeakBytes,
			self.scratchGrowths, toMs(steadyNowNs() - startNs));
	}
	return {};
}

uint32_t RtAssembly::count() const {
	return static_cast<uint32_t>(impl->entries.size());
}

/**
 * 建**一枚** TLAS（批 2 刀 3）。六步：核对设备上限 → 排布（决定 A）→ 实例数组 CPU 直写 →
 * 查尺寸 + 复用 scratch → 录制并提交（自带一次 wait）→ 记账 + 打汇总行。
 * 各步的 VUID 与红线写在各自那一行旁边（本函数的每一"步"都是一条独立的失效面）。
 */
std::expected<void, Error> RtAssembly::buildTlas(std::span<const TlasInstanceDesc> instances) {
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
		auto placed = placeTlasInstances(instances, self.blasAddresses);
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
		self.tlasWorldBySlot.clear();
		self.tlasWorldBySlot.reserve(placed->size());
		for (const auto& one : *placed)
			self.tlasWorldBySlot.push_back(one.world);
		if (auto* logger = RLLogger::getInstance()) {
			// 本行是刀 3 的主要可观测产物：实例数 / 两笔显存账 / 耗时 / **三条设备上限的首次读数**
			// （maxInstanceCount / maxGeometryCount / maxPrimitiveCount 此前全仓零落盘读数）。
			// 耗时口径 = 进入 buildTlas → 本次 wait 返回（含排布、CPU 直写、尺寸查询与那次 GPU 往返）。
			logger->info("rtgi: TLAS 装配 {} 实例 / backing={} B / 实例数组={} B / 耗时 {:.2f} ms"
				" / 设备上限 maxInstanceCount={} maxGeometryCount={} maxPrimitiveCount={}",
				placed->size(), self.tlasBackingBytes, self.instanceBytes,
				toMs(steadyNowNs() - self.tlasStartNs), props.maxInstanceCount,
				props.maxGeometryCount, props.maxPrimitiveCount);
		}
		return {};
	} catch (const vk::SystemError& e) {
		// 与 buildBlas 同一条边界契约：raii 入口抛异常 → 转成可归因 Error，不往外抛。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 构建 TLAS 抛异常：{}", e.what())});
	}
}

const std::vector<uint64_t>& RtAssembly::blasDeviceAddresses() const {
	return impl->blasAddresses;
}

const std::vector<glm::mat4>& RtAssembly::tlasWorldMatrices() const {
	return impl->tlasWorldBySlot;
}

}  // namespace RGL
