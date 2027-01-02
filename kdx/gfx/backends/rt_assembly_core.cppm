module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
#include <vulkan/vulkan.h>  // VK_FALSE（#define 不随 import 走；kdxvk 文件头写明的例外，先例 VmaBuffer）
export module rt_assembly:core;
import kdxglm;
import kdxfmt;

import rt_assembly;  // clang 不给 partition 单元隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import offgraph_sync;  // RgSyncUsage / syncUsageMasks：AS barrier 的掩码唯一出处（见 emitBuildBarrier）
import VmaRaii;
import vk_device;
import vk_resources;

// rt_assembly 的**共享内核分区**（接口分区，仅本模块兄弟分区 import；外部 import rt_assembly 拿不到，
// 公开面一个名字都不多——先例 = render_graph:usage）。拆分预案（原住本文件、owner 2026-10-28 拍定）
// 于刀 4 落地：本分区 = 两条 VMA 分配路 + createAsEntry + emitBuildBarrier + alignUp + AS 属性查询
// + BlasEntry/TlasEntry + **RtAssembly::Impl 的全部状态与方法**。BLAS 流住 :impl、TLAS 流住 :tlas，
// 两侧都 import :core。析构次序与所有权一行动不了（成员声明顺序 = 功能性的，见 Impl 头注释）。
//
// 🔴 这些自由函数**从匿名 namespace 改挂 namespace Knodax**（module 链接）：匿名 namespace 是 TU 内部
// 链接，:impl / :tlas import :core 也看不见它们；跨分区复用必须是 module 链接（预案点名的这一步）。
namespace Knodax {

/**
 * 一枚 BLAS 的两件 GPU 资源。
 *
 * 住 `namespace Knodax` 而**不是**匿名命名空间：它是 `RtAssembly::Impl`（外部链接实体）的成员类型，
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
	/**
	 * 资产表下标（= `BlasInput::assetId`；启动期静态 BLAS 由 `buildBlas` 记录）。
	 * 启动期 compaction 换新 AS 时用它把 `blasAddresses` 回写；动态 BLAS 不参与压缩。
	 */
	uint32_t assetId = 0;
	/** 本 AS 的背身字节（`getBuildSizes` 读数；compaction 判断压缩后是否更小的基准）。 */
	vk::DeviceSize bytes = 0;
	/** 压缩前构建尺寸（BLAS 对账：`buildBytes -> bytes` 的压缩基线；动态 BLAS 不参与）。 */
	vk::DeviceSize buildBytes = 0;
	/** 几何内容哈希（`BlasInput::geometryHash`；0 = 未知）。 */
	uint64_t geometryHash = 0;
	/** 三角形/顶点数与是否索引化（BLAS 对账日志用，不参与创建/遍历）。 */
	uint32_t triangleCount = 0;
	uint32_t vertexCount = 0;
	bool indexed = false;
};

/**
 * TLAS 的两件 GPU 资源（批 2 刀 3）——与 `BlasEntry` **同构而不合并**，成员声明顺序的红线同理
 * （先声明 backing、后声明句柄 ⟹ 逆序析构 = 先毁 AS 句柄、再毁背身 buffer）。
 *
 * 为什么不复用那个类型：复用要么给它改名（`git:docs/rtgi批2_场景TLAS.md` 的事实表按 `BlasEntry` 记着
 * 批 1 那条"声明顺序是功能性的"，改名会让那条指针悬空），要么让一个类型名同时指两种 AS（读代码时
 * "这一格是 BLAS 还是 TLAS"又得回去看容器长什么样）。四行的重复换掉这两件事，划算。
 */
struct TlasEntry {
	/** TLAS 背身 buffer。 */
	VmaBuffer backing;
	/** 建在 backing 上的 top-level AS 句柄。 */
	vk::raii::AccelerationStructureKHR acceleration;
};

/**
 * 骨骼动画 C1：一枚**逐实例动态 BLAS** 的 GPU 资源（按 objectSlot 索引）。
 *
 * 🔴 成员声明顺序仍是析构逆序的机器表达：`positionBuffers` / `scratch` 先声明 ⟹ 后析构，
 * `blas`（内含 AS 句柄 + 背身）最后声明 ⟹ **先**析构。反了就是"AS 还引用已释放的顶点
 * buffer / scratch"，编译与 VVL 都不报，只在被追时读垃圾（同 BlasEntry 的生命周期红线）。
 *
 * 为什么不并进 `BlasEntry`：生命周期与持有人不同——`BlasEntry` 是启动期一次建好、永不再写
 * 的资产几何；本结构每帧被 host 写 + `mode=eUpdate` refit，且**顶点 buffer 与 BLAS 本体都按帧槽
 * ring**（C2a）。并进去就得给它加"这个 optional 何时有效"的状态位，那是第二份事实。
 */
struct DynamicBlasEntry {
	/** 每帧槽一块 host 映射的 12B/顶点 position buffer（CPU 蒙皮结果的目的地）。 */
	std::array<std::optional<VmaBuffer>, kTlasFrameSlots> positionBuffers;
	/** position buffer 的设备地址（构建读它；每帧槽一份）。 */
	std::array<vk::DeviceAddress, kTlasFrameSlots> positionAddresses{};
	/** 每帧槽一块 refit 专用 scratch（尺寸 = 启动那次查到的 `updateScratchSize`）。 */
	std::array<std::optional<VmaBuffer>, kTlasFrameSlots> scratch;
	/** scratch 的**已对齐**设备地址（与 `refitScratchAddress` 同口径）。 */
	std::array<vk::DeviceAddress, kTlasFrameSlots> scratchAddress{};
	/**
	 * C2a：本实例**每帧槽一枚** BLAS（含背身 + 句柄），最后声明 = 最先析构。
	 * optional = 允许先建 position ring 再建 AS。🔴 不是"一枚原地 refit"：frame N-1 的 TLAS
	 * 还引用着上一帧那枚时，本帧不能改它（跨帧 in-flight 写读竞争），所以每帧槽各有一枚，
	 * 启动期都建、每帧只 update 当前帧槽那枚。
	 */
	std::array<std::optional<BlasEntry>, kTlasFrameSlots> blas;
	/** 每帧槽 BLAS 的设备地址（句柄建成即查，不依赖提交；0 = 该槽没建）。 */
	std::array<uint64_t, kTlasFrameSlots> addresses{};
	/** 顶点数（每帧槽 buffer 尺寸 = 12 × 它）。 */
	uint32_t vertexCount = 0;
	/** 启动那次查到的 updateScratchSize（refit scratch 照它分配，不查第二次尺寸）。 */
	vk::DeviceSize updateScratchBytes = 0;
};

// 🔴 两枚**布局事实**（出处 = `vulkan_core.h` 的 `VkTransformMatrixKHR` / 
// `VkAccelerationStructureInstanceKHR`）：实例整枚 64B、变换 3×4 行主序 48B。
// 实例数组是按 `sizeof(元素)` 算 stride 与总字节数的，所以这两条不成立时错的不是"某个字段"，
// 而是**每条实例都读到邻居的字节**（VVL 不报，射线照样命中"合法但错误"的几何）。
static_assert(sizeof(vk::TransformMatrixKHR) == 3u * 4u * sizeof(float));
static_assert(sizeof(vk::AccelerationStructureInstanceKHR) == 64u);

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
 * **AS 背身 buffer 的分配对齐 = 256**（BLAS 与 TLAS 都要）。
 *
 * 需求出处 = `VUID-VkResourceDescriptorInfoEXT-type-11454`：往 descriptor heap 写
 * `eAccelerationStructureKHR` 描述符时 `pAddressRange->address` **必须是 256 的倍数**，而那个地址
 * 就是 `vkGetAccelerationStructureDeviceAddressKHR` 的返回值（本仓 AS 在背身 buffer 内的 offset
 * 恒 0 ⟹ 它等于背身 buffer 的基址）。
 *
 * 🔴 **"VMA 天然给 256 对齐"是错的，实测推翻过**：bistro 门开首跑（本机 RADV STRIX_HALO，
 * 2026-10-28）VVL 报 `pResources[0].data.pAddressRange->address (0xffff8001cfd11380) is not
 * aligned to 256`——同一份代码在 proc_scene 上恰好对齐，所以这条只在第二种场景尺寸下才现形。
 * 对齐是**分配出来的性质**，不是 AS 地址的固有性质，故在这里显式要。
 */
constexpr vk::DeviceSize kAsBackingAlignment = 256;

/**
 * TLAS 实例数组基址的对齐要求（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03715`：
 * `arrayOfPointers == FALSE` 时 `instances.data.deviceAddress` 须 16B 对齐）。
 * VMA 的 buffer 基址实测只落 64/128 ⟹ 天然满足，本常数用于**核对**（不 alignUp——实例数组是
 * CPU 直写的，挪地址会让写进去的那份与 GPU 读的那份对不上，理由见两个调用点）。
 *
 * 住 `:core` 而**不是** `:tlas` 的匿名 namespace：启动那次构建（:tlas）与逐帧 refit 的惰性分配
 * （也在 :tlas，但经 `Impl::ensureRefitSlot` 走本分区）要核对的是**同一条** VUID——两处各写一份
 * `16` 就是给"哪天其中一处改了"留口子。
 */
constexpr vk::DeviceSize kInstancesAddressAlignment = 16;

/**
 * AS 构建后的依赖 barrier（`accelstructures.adoc` 的隐式依赖要应用自己发）。
 *
 * 🔴 **dst 阶段不能写 `RAY_TRACING_SHADER_BIT_KHR`**：`VUID-VkMemoryBarrier2-dstStageMask-07946`
 * 要求 `rayTracingPipeline` 特性，而本路线只开 ray **query**（拍板⑤）。ray query 是在**调用它的那个
 * shader** 里执行的 ⟹ 正确写法是 compute 阶段。夹具 `emitBuildBarrier` 同一结论。
 *
 * 🔴 **dst 现在是 `RgSyncUsage` 原子而不是两个裸掩码**（TLAS 逐帧 refit 这一刀改的）：同一对掩码
 * 此前会有两份字面量——本函数一份、`offgraph_sync` 词表一份（每帧那条走发射账）。两份事实必然漂，
 * 而漂了的那一份只是让 barrier 少挡一位，VVL 与画面都不响。现在 src/dst 的**唯一出处**是词表
 * （`syncUsageMasks`），本函数只负责"启动期那两次构建不需要记账"这一件事。
 *
 * @param cmd 录制中的命令缓冲
 * @param dst 下游原子（scratch 复用 = `asBuildReadWrite`；对 shader 可见 = `computeReadAs`）
 */
void emitBuildBarrier(vk::raii::CommandBuffer& cmd, RgSyncUsage dst) {
	const auto src = syncUsageMasks(RgSyncUsage::asBuildWrite);
	const auto downstream = syncUsageMasks(dst);
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = src.stage;
	barrier.srcAccessMask = src.access;
	barrier.dstStageMask = downstream.stage;
	barrier.dstAccessMask = downstream.access;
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
	Knodax::DeviceContext& device) {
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
 * @param alignment 额外对齐（`VmaAllocationCreateInfo::minAlignment`；0 = 不强加、VMA 按内存类型
 *   自选，非 0 必须是 2 的幂。AS 背身传 `kAsBackingAlignment`，理由与实测反例见那条常数的注释）
 * @param name 逐分配归因名（静态字面量）
 * @return buffer；Error = VMA 分配失败
 */
std::expected<VmaBuffer, Error> allocateGpuBuffer(const vk::raii::Device& device,
	Knodax::Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	vk::DeviceSize alignment, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = usage;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	alloc.minAlignment = alignment;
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
	Knodax::Resources& resources, vk::DeviceSize bytes, vk::AccelerationStructureTypeKHR type,
	const char* allocName, std::string_view what) {
	auto backing = allocateGpuBuffer(device, resources, bytes,
		vk::BufferUsageFlagBits::eAccelerationStructureStorageKHR
			| vk::BufferUsageFlagBits::eShaderDeviceAddress,
		kAsBackingAlignment, allocName);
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
	Knodax::Resources& resources, vk::DeviceSize bytes, const char* name) {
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
 * 骨骼动画 C1：分配一块 **host 常驻映射**的 12B/顶点 position buffer（逐动态 BLAS × 逐帧槽）。
 *
 * 与 `allocateHostMappedBuffer`（TLAS 实例数组）的差别只在 usage 多一枚 `eStorageBuffer`：
 * 这里它既是 AS 构建的 vertexData（要 `eAccelerationStructureBuildInputReadOnlyKHR`），也是
 * CPU 直写的 storage buffer（C1 第一版蒙皮在 CPU 算，不进 shader 但保留 storage 身份，便于
 * 将来改 GPU 预蒙皮时不用重新分配）。两条 usage 缺任一条都会让 VVL 点上：
 * 缺前者 = `VUID-…-geometry-03673`，缺 BDA = 地址恒 0。
 */
std::expected<VmaBuffer, Error> allocateSkinnedPositionBuffer(const vk::raii::Device& device,
	Knodax::Resources& resources, vk::DeviceSize bytes, const char* name) {
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR
		| vk::BufferUsageFlagBits::eShaderDeviceAddress
		| vk::BufferUsageFlagBits::eStorageBuffer;
	info.sharingMode = vk::SharingMode::eExclusive;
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
			fmt::format("rtgi: {} 的映射指针为空", name)});
	return std::move(*made);
}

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
 * ## 拆分（原为预案，owner 2026-10-28 拍定；刀 4 落地）
 * 本 `Impl` 与上面的共享 helper 现住 `rt_assembly:core`（本文件）。BLAS 流（`buildBlas` /
 * `submitBuilds` + 构造/析构/访问器）在 `rt_assembly:impl`，TLAS 流（`buildTlas` + 三个 helper +
 * `tlasDeviceAddress`）在 `rt_assembly:tlas`，两者都 `import :core`。拆的判据 = 职责边界（BLAS
 * 录制流 vs TLAS 装配流 vs 共享内核），**不是**"哪个文件有空位"。这一刀是纯搬移：析构次序与
 * 所有权一行动不了（成员声明顺序仍是那条契约的机器表达，见上）。共享的自由函数从匿名
 * namespace 改挂 `namespace Knodax`（module 链接）——匿名 namespace 是 TU 内部链接，兄弟分区看不见。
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
	/**
	 * 静态 BLAS 复用：内容哈希 → `entries` 下标（`blasCanonicalByAsset` 记每条资产的规范资产号）。
	 * 同一份完整顶点字节的多个资产共享一枚 BLAS（几何完全相同，材质/实例仍按各自 assetId 查）；
	 * 压缩换新 AS 后由 `syncSharedBlasAddresses` 把新地址同步给全部别名。
	 */
	std::unordered_map<uint64_t, uint32_t> blasEntryByHash;
	/** 下标 = 资产号；值 = 该资产实际引用的规范资产号（自己建 BLAS 的资产 = 自身）。 */
	std::vector<uint32_t> blasCanonicalByAsset;
	/** 启动期被复用掉（未新建 AS）的资产条数（只进日志）。 */
	uint32_t sharedBlasCount = 0;

	// ── 骨骼动画 C1：逐 objectSlot 的动态 BLAS（🔴 声明在 TLAS **之前** ⟹ 逆序析构时
	// **先毁 TLAS、后毁它实例数组引用的动态 BLAS**，与 entries 那条同一条生命周期契约）。
	// 非蒙皮槽 = nullopt；`dynamicBlasBySlot.size()` = 已用槽数上界（不是动态 BLAS 数）。
	std::vector<std::optional<DynamicBlasEntry>> dynamicBlasBySlot;
	/** 动态 BLAS 背身合计字节（汇总日志读数）。 */
	vk::DeviceSize dynamicBackingBytes = 0;
	/** 每块 position buffer 的字节（= 12 × 顶点数；汇总日志读数）。 */
	vk::DeviceSize dynamicPositionBytes = 0;
	/** 成功建出的动态 BLAS 数。 */
	uint32_t dynamicBlasBuilt = 0;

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
	 * C2a：previous TLAS copy ring 的两枚 GPU 资源（与主 TLAS 同 size / 同 type top-level）。
	 * 声明在 `tlas` **之后** ⟹ 逆序析构时先毁 clone、再毁主 TLAS、最后毁它实例数组引用的 BLAS。
	 * 🔴 只在 RTGI 门开（`buildTlas` 被调用）时分配；clone 命令只在逐帧 refit 门开时录
	 * （门关 = 两枚句柄空、零命令，出厂锚逐位不变）。
	 */
	std::array<std::optional<TlasEntry>, kPreviousTlasRingSlots> previousTlas;
	/** previous ring 的纯值面（设备地址 + size + 轮换选择；启动期填，逐帧读）。 */
	PreviousTlasRing previousRing;
	/**
	 * C2a：每个帧槽的 clone 日志是否已打（**每槽一次**，共两枚）。不是全局一次——
	 * 那样一帧启动只能看到 frameSlot=0，轮换读数没有落盘证据（实测：需要两条才能复核 0/1）。
	 */
	std::array<bool, kTlasFrameSlots> previousCopyLogged{};
	/**
	 * 实例数组 buffer（host-visible，CPU 直写），🔴 **按帧槽一份**（`kTlasFrameSlots` 块）。
	 *
	 * ## 为什么不能是单份
	 * 构建完成后 TLAS 已把实例拷进自己的 backing，这块 buffer 本帧**唯一**的读者是"下一次 build"。
	 * 但 `kFramesInFlight = 2` 下，本帧 host 写它的时候，**上一帧**那次 build 可能还在读它——
	 * 而这条竞争**设备侧 barrier 修不了**：barrier 的两个同步作用域都在 pipeline stage 里，
	 * host 写不在任何一个里面。（`meshlet_cull_service.cppm` 头注释处理的是同一类跨帧复用，
	 * 那边能选"单份 + 写前依赖 barrier"是因为它的表是 device-local、写者是 compute；
	 * 判据是**谁是写者**，不是"哪个文件有空位"。）
	 *
	 * ## 为什么槽数 = frames-in-flight 就够（不需要额外 barrier 也安全）
	 * `FrameSession::beginFrame` 先等 `inFlightFences[currentFrame]`，而该 fence 由**同槽**那一帧的
	 * submit 信号 ⟹ 复用槽 s 时，上一次用槽 s 的帧在 GPU 上已经跑完。于是"槽内 WAR"由 fence 兜住，
	 * 而 `tlasScratchPriorToBuild` 那条 barrier 兜的是**跨槽**（上一帧的 build 与本帧的 build 共用
	 * 队列执行序）——两件事各有一条机制，缺任一条都是真竞争。
	 *
	 * 🔴 **惰性分配**：槽 0 由 `buildTlas` 建，其余槽由首次 `updateTlasInstances(·, slot)` 建。
	 * 门关（不 refit）时永远只有启动那一份 ⟹ 出厂显存账逐位不变。代价（门开时）= 64B × 实例数 ×
	 * (帧槽数 − 1)，出厂实测 101 824 B/份，进汇总行。
	 */
	std::array<std::optional<VmaBuffer>, kTlasFrameSlots> instanceBuffers;
	/**
	 * refit 专用 scratch，🔴 **按帧槽一份**；惰性分配，尺寸 = `tlasScratchBytes`（启动那次记下的
	 * `buildScratchSize`，所以本模块**不查第二次尺寸**——同一 info 的同一 primitiveCount，
	 * `getAccelerationStructureBuildSizesKHR` 给同一个数，重查只是多一个可漂点）。
	 *
	 * 为什么不复用上面那块倍增 scratch：那块归启动期（BLAS 批量 + 首次 TLAS，`submitBuilds` /
	 * `buildTlas` 各自 waitIdle 之后无人引用），而这块每帧都在被两帧的 build 同时挂着。共用一块
	 * 也能靠 barrier 做对，但会把两帧的 build 串成一条（barrier 挡在中间），而多要一块 scratch 的
	 * 代价是几百 KB——**用显存换掉一次跨帧串行**，这笔账写在这里。
	 */
	std::array<std::optional<VmaBuffer>, kTlasFrameSlots> refitScratch;
	/** 逐帧槽 scratch 的设备地址（🔴 **已按设备要求对齐**，与 `scratchAddress` 同口径）。 */
	std::array<vk::DeviceAddress, kTlasFrameSlots> refitScratchAddress{};
	/** 实例数组字节（汇总行读数之一；所有帧槽同一尺寸）。 */
	vk::DeviceSize instanceBytes = 0;
	/** 启动那次 TLAS 构建的 scratch 需求（refit 照它分配，见 `refitScratch`）。 */
	vk::DeviceSize tlasScratchBytes = 0;
	/**
	 * 启动时**逐槽的资产号**（🔴 下标 = objectSlot；`checkTlasInstanceSetStable` 的基准）。
	 * 记的是"真正建进 TLAS 的那一份"的资产身份，与 `tlasWorldBySlot` 同生共死、同下标。
	 */
	std::vector<uint32_t> tlasAssetBySlot;
	/**
	 * `updateTlasInstances`（CPU 半边）排好的那份矩阵，**等 GPU 半边提交**。
	 *
	 * 🔴 为什么要有这个"中转 + 延迟提交"，而不是 CPU 半边直接刷 `tlasWorldBySlot`：
	 * `tlasWorldBySlot` 的语义是「**真正建进 TLAS 的那一份**」（决定 B 的红线）。CPU 半边只写了
	 * 一块 host 映射内存 —— 那一刻设备上的 TLAS 还是旧的。若 CPU 半边直接刷它，"把
	 * `recordTlasBuild` 整个删掉"这种坏法在对账上**完全看不出来**（实测变异 M-A：WARN 不响，
	 * 只有发射账响），对账就退化成"比装配层打算写的那一份"——正是决定 B 当初点名要防的形态。
	 * 现在只有 `recordTlasBuild` 真的录完构建命令才提交 ⟹ 那种坏法会让对账回到"上一帧那份"，
	 * WARN 回来（M-A 重跑实测）。
	 */
	std::vector<glm::mat4> stagedWorldBySlot;
	/** `stagedWorldBySlot` 是否有效（CPU 半边置真、GPU 半边提交后置假；跨帧残留 = 本帧没录成）。 */
	bool stagedValid = false;
	/** TLAS 背身字节（汇总行读数之一）。 */
	vk::DeviceSize tlasBackingBytes = 0;
	/**
	 * TLAS 的**设备地址**（`getAccelerationStructureAddressKHR` 对 `tlas->acceleration` 的读数；
	 * 0 = 未建）。刀 4 探针把它写进 descriptor heap 的 AS 描述符（`pAddressRange.pAddress`）——
	 * 这是全仓第一次查 TLAS 设备地址（此前只有 BLAS 查过，见 `recordBlasAddress`）。
	 */
	uint64_t tlasAddress = 0;
	/** 真正建进 TLAS 的世界矩阵表（🔴 下标 = objectSlot；**RT 原点空间**）；决定 B 的首帧对账读它。 */
	std::vector<glm::mat4> tlasWorldBySlot;
	/**
	 * **RT 原点**（`buildTlas` 收到的那一个；未建 = (0,0,0)）。
	 * TLAS 实例矩阵与所有光追消费者的射线/AABB 都住这个空间；`rtOrigin()` 出口读它。
	 * 零值 = 绝对空间（门关态 / 未建 TLAS），与 `toRelative(·, {})` 的恒等语义一致。
	 */
	glm::dvec3 rtOrigin{0.0};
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
		// 对齐传 0（VMA 自选）：scratch 的 256 要求是 buffer **内偏移**的事（上面刚做的 alignUp
		// 就是它），buffer 本体没有地址对齐契约（它只被构建器读写，不进任何描述符）。
		auto made = allocateGpuBuffer(device.getDevice(), resources, allocBytes,
			vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
			0, "rt_assembly/scratch");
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
	 * 静态几何复用检查（`buildBlas` 在真正分配/录制之前调用）。
	 *
	 * 判据 = 内容哈希非 0 且已有同哈希 BLAS，同时几何形态（三角形/顶点/索引化）逐项相同；
	 * 命中时只把规范 BLAS 的设备地址写进本资产的地址槽，不建新 AS、不占新 backing/compaction。
	 * 这不是"跳过校验"：输入已经过 `validateGeometry`，且共享只在完全同形的几何之间发生。
	 * @return true = 已复用（调用方直接返回成功）；false = 需要新建 BLAS
	 */
	std::expected<bool, Error> tryShareStaticBlas(const BlasInput& input) {
		if (input.geometryHash == 0u)
			return false;
		const auto found = blasEntryByHash.find(input.geometryHash);
		if (found == blasEntryByHash.end())
			return false;
		const BlasEntry& canonical = entries[found->second];
		const uint32_t triangles = (input.indexAddress != 0u ? input.indexCount
			: input.vertexCount) / 3u;
		if (canonical.triangleCount != triangles || canonical.vertexCount != input.vertexCount
			|| canonical.indexed != (input.indexAddress != 0u))
			return false;  // 哈希碰撞/不同形态：宁可多建一枚，也不共享错几何
		if (input.assetId >= blasAddresses.size())
			blasAddresses.resize(static_cast<size_t>(input.assetId) + 1u, 0);
		if (blasAddresses[input.assetId] != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 资产 {} 重复登记 BLAS 地址（已有 {:#x}）——buildSceneBlas 的 assetId 不再 1:1",
				input.assetId, blasAddresses[input.assetId])});
		const uint32_t canonicalAsset = canonical.assetId;
		blasAddresses[input.assetId] = blasAddresses[canonicalAsset];
		if (blasCanonicalByAsset.size() <= input.assetId)
			blasCanonicalByAsset.resize(static_cast<size_t>(input.assetId) + 1u, 0);
		blasCanonicalByAsset[input.assetId] = canonicalAsset;
		++sharedBlasCount;
		return true;
	}

	/** 压缩换新 AS 后把规范资产的新地址同步到所有复用别名（启动期一次，O(资产数)）。 */
	void syncSharedBlasAddresses() {
		for (uint32_t asset = 0; asset < blasCanonicalByAsset.size(); ++asset) {
			const uint32_t canonical = blasCanonicalByAsset[asset];
			if (canonical != asset && canonical < blasAddresses.size()
				&& asset < blasAddresses.size())
				blasAddresses[asset] = blasAddresses[canonical];
		}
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
		if (blasCanonicalByAsset.size() <= assetId)
			blasCanonicalByAsset.resize(static_cast<size_t>(assetId) + 1u, 0);
		blasCanonicalByAsset[assetId] = assetId;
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

	/**
	 * 逐帧 refit 的**准入**契约（门关 / TLAS 未建 / 帧槽越界）。
	 *
	 * 与 `checkTlasContract` 分开而不是共用，因为两件事的**修复位置**不同：那条查"装配次序"
	 * （去 main 找），这条查"每帧调用点传了什么"（去 `Renderer::recordTlasUpdate` 找）。
	 * 两条消息各自指路，合并就得让读日志的人自己判断是哪一类。
	 */
	std::expected<void, Error> checkTlasRefitContract(uint32_t frameSlot) const {
		if (!enabled)
			return std::unexpected(Error{ErrorCode::FeatureUnavailable, fmt::format(
				"rtgi: 门关态调用 TLAS refit（帧槽 {}）——设备未启用 accelerationStructure", frameSlot)});
		if (!tlas)
			return std::unexpected(Error{ErrorCode::VulkanError,
				"rtgi: TLAS refit 早于 buildTlas——refit 打的必须是启动那次建出的同一枚句柄"});
		if (frameSlot >= kTlasFrameSlots)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: TLAS refit 的帧槽 {} 越出 kTlasFrameSlots={}——调用点的帧槽不是来自 "
				"FrameSession::currentFrameSlot()？", frameSlot, kTlasFrameSlots)});
		return {};
	}

	/**
	 * 惰性备好第 `frameSlot` 块 refit 用的两块 buffer（实例数组 + scratch）。
	 *
	 * 两件事合在一个函数里，是因为它们**共享同一个失败出口类**（"帧循环里第一次要显存"），
	 * 而 `updateTlasInstances` 必须一次把两样都备好，`recordTlasBuild` 才可能返回 `void`。
	 * 已存在的槽一次布尔判断就返回 ⟹ 分配成本只在头 `kTlasFrameSlots` 帧出现。
	 */
	/**
	 * 骨骼动画 C1：给一枚动态 BLAS 备齐**所有帧槽**的 position ring（启动期一次性）。
	 * 拆的判据 = 资源生命周期：分配 + 写绑定姿态 + flush 是一整块"这块 buffer 出生时就可用"
	 * 的工作，与 buildDynamicBlas 的尺寸查询 / AS 创建 / 录制是三个阶段；抽出来也让后者
	 * 不撞 15 认知复杂度红线。
	 */
	std::expected<void, Error> initDynamicPositionRing(uint32_t objectSlot,
		DynamicBlasEntry& entry, const BlasInput& input) {
		const vk::DeviceSize bytes = vk::DeviceSize{12} * input.vertexCount;
		for (uint32_t slot = 0; slot < kTlasFrameSlots; ++slot) {
			auto buffer = allocateSkinnedPositionBuffer(device.getDevice(), resources, bytes,
				"rt_assembly/skinned_positions");
			if (!buffer)
				return std::unexpected(std::move(buffer).error());
			const auto base = buffer->getDeviceAddress();
			if (base == 0u)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: 动态 BLAS slot {} 帧槽 {} 的 position buffer 地址为 0",
					objectSlot, slot)});
			std::memcpy(buffer->getMappedData(), input.bindPositions.data(), bytes);
			vmaFlushAllocation(buffer->allocatorBlock->handle, buffer->allocation, 0, bytes);
			entry.positionAddresses[slot] = base;
			entry.positionBuffers[slot] = std::move(*buffer);
		}
		return {};
	}

	std::expected<void, Error> ensureRefitSlot(uint32_t frameSlot) {
		if (!instanceBuffers[frameSlot]) {
			auto buffer = allocateHostMappedBuffer(device.getDevice(), resources, instanceBytes,
				"rt_assembly/tlas_instances");
			if (!buffer)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: TLAS refit 的实例数组分配失败（帧槽 {}，{} 字节）", frameSlot,
					instanceBytes)});
			const auto base = buffer->getDeviceAddress();
			// 与启动那份同一条核对（VUID-…-pInfos-03715）：这里同样只**核对**不 alignUp——实例数组
			// 是 CPU 直写的，把地址挪走会让写进去的那份与 GPU 读的那份对不上（不像 scratch）。
			if (base == 0u || (base % kInstancesAddressAlignment) != 0u)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: TLAS refit 实例数组基址 {:#x} 不可用（0 或非 {} 的倍数）",
					base, kInstancesAddressAlignment)});
			instanceBuffers[frameSlot] = std::move(*buffer);
		}
		if (!refitScratch[frameSlot]) {
			const vk::DeviceSize alignment = scratchAlignmentOf(ensureProps());
			// 多分配 (align − 1)：与 ensureScratch 同一论证（对齐后的起点最多比 buffer 起点晚
			// align−1 字节，从对齐地址起仍恰好有 tlasScratchBytes 可用）。
			auto made = allocateGpuBuffer(device.getDevice(), resources,
				tlasScratchBytes + alignment - 1,
				vk::BufferUsageFlagBits::eStorageBuffer
					| vk::BufferUsageFlagBits::eShaderDeviceAddress,
				0, "rt_assembly/scratch_refit");
			if (!made)
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: TLAS refit 的 scratch 分配失败（帧槽 {}，{} 字节）", frameSlot,
					tlasScratchBytes)});
			const auto base = made->getDeviceAddress();
			if (base == 0u)  // BDA 为 0 = 没带 eShaderDeviceAddress，构建会静默读地址 0
				return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
					"rtgi: TLAS refit 的 scratch 设备地址为 0（帧槽 {}）", frameSlot)});
			refitScratchAddress[frameSlot] = alignUp(base, alignment);
			refitScratch[frameSlot] = std::move(*made);
		}
		return {};
	}
};

}  // namespace Knodax
