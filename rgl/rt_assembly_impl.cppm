module;
#include <vk_mem_alloc.h>  // VMA C API（VmaRaii 只导出 C++ 包装，usage/flags 宏在这里）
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
 * 查本设备的 **scratch 设备地址对齐要求**（`VUID-vkCmdBuildAccelerationStructuresKHR-pInfos-03703`）。
 *
 * 🔴 这个数**必须问、不能抄**，也不能干脆不处理。门开首跑的 VVL 实录（本机 RADV STRIX_HALO）：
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
 * @param device 设备层（物理设备属性链；门开时 `VK_KHR_acceleration_structure` 必已启用）
 * @return 对齐字节数（属性报 0/1 时按 1 处理，避免除零，语义 = 无额外要求）
 */
vk::DeviceSize queryScratchAlignment(RGL::DeviceContext& device) {
	const auto props = device.getPhysicalDevice().getProperties2<
		vk::PhysicalDeviceProperties2,
		vk::PhysicalDeviceAccelerationStructurePropertiesKHR>();
	const auto alignment = props
		.get<vk::PhysicalDeviceAccelerationStructurePropertiesKHR>()
		.minAccelerationStructureScratchOffsetAlignment;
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
 * 建一枚 BLAS 的两件 GPU 资源（背身 buffer + 打在其上的 AS 句柄）。
 *
 * 句柄创建走 raii 入口，失败**抛** `vk::SystemError`——本函数不 catch，由 `buildBlas` 的边界统一转
 * Error（两处都转会把同一条契约写两遍）。
 *
 * @param device 逻辑设备
 * @param resources 资源层（分配器）
 * @param bytes AS 背身字节数（`getBuildSizes` 的读数）
 * @param label 出错消息里的资产名
 * @return 两件资源；Error = 分配失败
 */
std::expected<BlasEntry, Error> createBlasEntry(const vk::raii::Device& device,
	RGL::Resources& resources, vk::DeviceSize bytes, std::string_view label) {
	auto backing = allocateGpuBuffer(device, resources, bytes,
		vk::BufferUsageFlagBits::eAccelerationStructureStorageKHR
			| vk::BufferUsageFlagBits::eShaderDeviceAddress,
		"rt_assembly/blas_backing");
	if (!backing)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 资产 {} 的 AS 背身 buffer 分配失败（{} 字节）", label, bytes)});
	vk::AccelerationStructureCreateInfoKHR createInfo{};
	createInfo.buffer = *(*backing);  // VmaBuffer::operator* → VkBuffer
	createInfo.size = bytes;
	createInfo.type = vk::AccelerationStructureTypeKHR::eBottomLevel;
	auto acceleration = device.createAccelerationStructureKHR(createInfo);
	return BlasEntry{std::move(*backing), std::move(acceleration)};
}

}  // namespace

/**
 * `RtAssembly` 的全部成员（接口 unit 因此不含任何 Vulkan 类型，见接口文件头的"缝"的说明）。
 *
 * 🔴 **数据成员的声明顺序 = 析构逆序，这条顺序是功能性的**：`cmd` 在最前（最后才没它，它引用的
 * buffer 都在它之前销毁）→ `entries`（AS 先于各自 backing，见 `BlasEntry`）→ scratch 与退役列表。
 * 本类整体又必须先于 `DeviceContext` 与 `Resources`（allocator）析构——由装配层的声明顺序保证。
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
	 * 本设备的 scratch 地址对齐要求（0 = 尚未查询；首次分配 scratch 时问一次缓存下来）。
	 * 为什么必须问而不能抄：见 `queryScratchAlignment` 的 VVL 实录。
	 */
	vk::DeviceSize scratchAlignment = 0;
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
		if (scratchAlignment == 0u)
			scratchAlignment = queryScratchAlignment(device);
		// 多分配 (align − 1) 字节：对齐后的起点最多比 buffer 起点晚 (align − 1) 字节，于是从对齐地址起
		// 仍恰好有 want 字节可用：aligned + want ≤ (raw + align − 1) + want = raw + allocBytes。
		const vk::DeviceSize allocBytes = want + scratchAlignment - 1;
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
		// 🔴 交给构建的是**对齐后**的地址，不是 buffer 起点（见 queryScratchAlignment 的 VVL 实录）
		scratchAddress = alignUp(base, scratchAlignment);
		scratchPeakBytes = std::max(scratchPeakBytes, want);
		++scratchGrowths;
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
		auto entry = createBlasEntry(self.device.getDevice(), self.resources,
			sizes.accelerationStructureSize, input.label);
		if (!entry)
			return std::unexpected(std::move(entry).error());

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

}  // namespace RGL
