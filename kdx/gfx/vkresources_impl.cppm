module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>
module vk_resources:impl;
import kdxglm;
import kdxfmt;

import vk_resources;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import VmaRaii;
import vk_instance;
import vk_device;
import vk_swapchain;
import vkerror;
import slot_ledger;  // samplerSlots 成员的构造（SlotLedger 构造非默认，须在初始化列表给基址/容量）
import diagnostics;  // 债-140 H3 毒化实验（poisonActiveFor / fillGpuPoison），kdxbase 单向向下

namespace Knodax {

/** 绑定 resource heap + sampler heap（声明与理由见 vkresources.cppm）。 */
void bindDescriptorHeaps(vk::raii::CommandBuffer& cmd, const Knodax::Resources& resources) {
	// heapRange.size 用 getHeapSize()（已扣除内部对齐偏移），而非
	// descriptorSize * capacity——原因见 VmaBuffer.cppm。
	// reservedRange = [0, reservedSlots * descriptorSize)：实现保留区域
	//（如 NVIDIA 保留 6048 槽），在此声明为不可用。
	vk::DeviceAddressRangeEXT heapRange{};
	heapRange.address = resources.getDescriptorHeap().getGpuAddress();
	heapRange.size = resources.getDescriptorHeap().getHeapSize();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(
		heapRange,
		resources.getReservedRangeOffset(),
		resources.getReservedRangeSize()));
	// sampler heap 同法绑定（Phase 3：OpTypeSampler 的 sampler 描述符；每帧无条件，
	// 与 resource heap 一致——未引用时绑定无副作用）
	vk::DeviceAddressRangeEXT samplerHeapRange{};
	samplerHeapRange.address = resources.getSamplerHeap().getGpuAddress();
	samplerHeapRange.size = resources.getSamplerHeap().getHeapSize();
	cmd.bindSamplerHeapEXT(vk::BindHeapInfoEXT(
		samplerHeapRange,
		0,
		resources.getSamplerReservedRangeSize()));
}

// Resources 重方法定义（ctor/sampler/sceneData/heap 创建，2026-09-02
// 编译提速 A 方案）：函数体移出接口 TU，BMI 只留类声明；本单元是叶子边。
//（ensure*/create* 均为启动期一次性路径，无跨 TU 内联价值）

/**
 * 初始化列表顺序与 heap 槽位布局契约见接口注释。实现补充：allocator 的 flags 显式传
 * BDA（第 5 参）——VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT 不可省略，否则所有
 * eShaderDeviceAddress buffer 创建返回 VK_ERROR_INITIALIZATION_FAILED（见体内注释）；
 * 内核不创建任何内容资产（架构债务 1 方案 B——几何/纹理/scene data/RT 采样槽全部由
 * 内容层经 allocSlot 按用途段领取，见体内注释）。
 */
Resources::Resources(Knodax::AppContext& vkInstance, Knodax::DeviceContext& vkDevice, Knodax::Swapchain& vkSwapchain)
	: vkInstance(vkInstance),
		  vkDevice(vkDevice),
		  vkSwapchain(vkSwapchain),
 	  // flags 显式传 BDA（第 5 参）——VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT 不可省略，
 	  // 否则所有 eShaderDeviceAddress buffer 创建返回 VK_ERROR_INITIALIZATION_FAILED
 	  allocator(*vkInstance.getInstance(), *vkDevice.getPhysicalDevice(), *vkDevice.getDevice(),
 		  vkInstance.getApiVersion(),
 		  VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT),
		  // 深度图按**渲染** extent 分配（批 14.3）：它与 G-buffer / scene_hdr 同网格，
		  // 必须与颜色附件一致，而不是与后缓冲一致。renderScale=1.0 时两者相等。
		  depthImage(createDepthImage(allocator, vkSwapchain.getRenderExtent()).value()),
		  depthExtent(vkSwapchain.getRenderExtent()),
		  depthImageView(vkDevice.getDevice(), buildDepthView(*depthImage)),
		  descriptorHeap(createDescriptorHeap().value()),
		  samplerHeap(createSamplerHeap().value()),
		  // sampler heap 用户槽台账：基址 = reservedSlots（驱动保留区 [0, reserved) 声明为
		  // 不可用），容量 = capacity − reservedSlots（当前驱动 = 8 个用户槽）。成员声明序在
		  // samplerHeap 之后 ⟹ 此处读它已构造完成。
		  samplerSlots(samplerHeap.getReservedSlots(),
			  samplerHeap.getCapacity() - samplerHeap.getReservedSlots()) {
		initializeSlotSegments(reservedSlots());
		// 内核不创建任何内容资产（架构债务 1 方案 B）：几何（gltf 模型 / proc_* 预设）、
		// 纹理、scene data、RT 采样槽全部由内容层经 allocSlot 按用途段领取
	}













/** 参数/返回见接口注释。实现：eD32Sfloat、单采样、eDepthStencilAttachment、
 * VMA 专用内存（VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT）。 */
std::expected<Knodax::VmaImage, Error> Resources::createDepthImage(Knodax::VmaAllocatorRAII& allocator, vk::Extent2D extent) {
		vk::ImageCreateInfo depthImageInfo{};
		depthImageInfo.imageType = vk::ImageType::e2D;
		depthImageInfo.format = vk::Format::eD32Sfloat;
		depthImageInfo.extent = vk::Extent3D(extent.width, extent.height, 1);
		depthImageInfo.mipLevels = 1;
		depthImageInfo.arrayLayers = 1;
		depthImageInfo.samples = vk::SampleCountFlagBits::e1;
		depthImageInfo.tiling = vk::ImageTiling::eOptimal;
		depthImageInfo.usage = vk::ImageUsageFlagBits::eDepthStencilAttachment |
			// 全屏 AO / 接触阴影 / 速度场以 SAMPLED_IMAGE 读深度重建世界坐标
			//（见 Resources::ensureDepthSampleSlot）。此前无任何 shader 采深度，
			// 故本 flag 增量为纯行为中性（不改变既有渲染结果）。
			vk::ImageUsageFlagBits::eSampled |
			// 阶段 1B `/readback` 的 depth 附件原始回读（vkCmdCopyImageToBuffer 必须
			// TRANSFER_SRC；只增一个 usage 位、不改格式/布局/渲染语义，交付像素中性）。
			vk::ImageUsageFlagBits::eTransferSrc;

		VmaAllocationCreateInfo depthAllocInfo{};
		depthAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
		depthAllocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;

		return allocator.createImage(depthImageInfo, depthAllocInfo, nullptr, "resources/depth");
	}

/**
 * IZB 四描述符槽（批 11.3-1d 后半）：head/nodes/primed/mask 的 Runtime 段槽号，+
 * mask 槽 16B 零 fallback 描述符（light.frag binding 14 无条件绑定，门关须有效）。
 * 定义自接口 unit 迁入本实现分区（按职责 = 持久 fallback 槽分配，与 `ensureRtgiGridSlots`
 * 同族；触发 = `vkresources.cppm` 文件代码行贴 500 红线，按硬规矩搬移不压行）。
 * @return 四槽号；Error = 槽段耗尽 / 槽地址解析失败
 */
std::expected<IzbSlots, Error> Resources::ensureIzbSlots() {
	if (izbSlots.allocated())
		return izbSlots;
	struct { uint32_t* dst; const char* name; } takes[] = {
		{&izbSlots.head, "izb.head"}, {&izbSlots.nodes, "izb.nodes"},
		{&izbSlots.primed, "izb.primed"}, {&izbSlots.mask, "izb.mask"},
	};
	for (auto& take : takes) {
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, take.name);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		*take.dst = *slot;
	}
	// mask 槽 fallback 描述符（批 11.3-1e）：light.frag binding 14 **无条件绑定**
	// （VVL 静态活性），门关 = IzbShadow 不构造时读 16B 零 buffer（flag 分支也
	// 不读值，但 descriptor 必须有效）。IzbShadow 构造时以真位图覆写同槽。
	if (!izbMaskFallback) {
		vk::BufferCreateInfo fi{};
		fi.size = 16;
		fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
			| vk::BufferUsageFlagBits::eShaderDeviceAddress;
		fi.sharingMode = vk::SharingMode::eExclusive;
		VmaAllocationCreateInfo fa{};
		fa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo fad{};
		auto buf = allocator.createBufferWithAddress(vkDevice.getDevice(), fi, fa, &fad, "resources/izb_mask_fallback");
		if (!buf)
			return std::unexpected(std::move(buf).error());
		auto* bytes = static_cast<std::byte*>(fad.pMappedData);
		for (uint32_t i = 0; i < 16; ++i)
			bytes[i] = std::byte{};
		vk::DeviceAddressRangeEXT range{buf->getDeviceAddress(), 16};
		vk::ResourceDescriptorInfoEXT desc{};
		desc.type = vk::DescriptorType::eStorageBuffer;
		desc.data.pAddressRange = &range;
		auto addr = descriptorHeap.getSlotCpuAddress(izbSlots.mask);
		if (!addr)
			return std::unexpected(std::move(addr).error());
		vkDevice.getDevice().writeResourceDescriptorsEXT(desc,
			vk::HostAddressRangeEXT{*addr, descriptorHeap.getDescriptorSize()});
		izbMaskFallback = std::move(*buf);
	}
	return izbSlots;
}

/** 契约见接口注释。实现：e2D / eD32Sfloat / eDepth aspect / levelCount = layerCount = 1
 *（局部临时，供构造器 / recreateDepthImage 的 raii ImageView 构造消费）。 */
vk::ImageViewCreateInfo Resources::buildDepthView(VkImage image) {
		vk::ImageViewCreateInfo depthViewInfo{};
		depthViewInfo.image = image;
		depthViewInfo.viewType = vk::ImageViewType::e2D;
		depthViewInfo.format = vk::Format::eD32Sfloat;
		depthViewInfo.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eDepth;
		depthViewInfo.subresourceRange.levelCount = 1;
		depthViewInfo.subresourceRange.layerCount = 1;
		return depthViewInfo;
	}

/**
 * 债-140 H3：给 descriptor heap 的**用户槽区**铺毒值（门 `diagnostics.poison_gpu_mem`
 * 且 scope 含 `heap`；语义与判据原理 → `DiagnosticsConfig::poisonGpuMem` 注释）。
 *
 * 🔴 只毒 `[reservedSlots, capacity)`：字节 `[0, reservedSlots*stride)` 是厂商保留区
 * （契约见 VmaBuffer.cppm 的 VmaDescriptorHeap 类注释），host 写它是 UB —— 毒保留区等于
 * 自己制造一个不可归因的崩溃，那会污染本案唯一还在说话的取证面。
 * 已被引擎写过的槽随后被正常写覆盖 ⟹ **活到 GPU 读取那一刻的毒 = 从未上传的槽**（H2 形态）。
 *
 * 只走公开访问器（getSlotCpuAddress / getReservedSlots / getCapacity / getDescriptorSize），
 * 不碰 pMappedData 私有量：偏移算术已经由 getSlotCpuAddress 负责，再算一遍就是第二份真相源。
 * @param heap 刚建好的 heap（host 常驻映射）
 * @param name 仅用于日志点名（resource heap / sampler heap 是两个对象，别混成一条）
 */
static void poisonHeapUserSlots(Knodax::VmaDescriptorHeap& heap, std::string_view name) {
	if (!poisonActiveFor(PoisonTarget::heap))
		return;
	const uint32_t first = heap.getReservedSlots();
	if (first >= heap.getCapacity())
		return;  // 没有用户槽（容量全被保留区吃掉）——本引擎配置下不会发生，静默跳过即可
	const auto addr = heap.getSlotCpuAddress(first);
	if (!addr)
		return;  // 越界已由 getSlotCpuAddress 报 Error；这里不重复出声
	const size_t bytes = static_cast<size_t>(heap.getCapacity() - first) * heap.getDescriptorSize();
	fillGpuPoison(*addr, bytes);
	if (auto* logger = KDXLogger::getInstance())
		logger->warn("poison[heap]: {} 用户槽 [{}, {}) × {}B = {} 字节铺毒值（基准字 {:08X}，"
					 "反解：(fault 低 32 位 − {:08X}) × 4 = 用户区字节偏移）",
			name, first, heap.getCapacity(), heap.getDescriptorSize(), bytes,
			kGpuPoisonBaseWord, kGpuPoisonBaseWord);
}

/**
 * 容量构成与槽位分区契约见接口注释。实现：运行时查询
 * VkPhysicalDeviceDescriptorHeapPropertiesEXT——统一步长 = max(bufferDescriptorSize,
 * imageDescriptorSize)（image 描述符（SAMPLED_IMAGE）比 buffer 描述符宽：RADV 64B > 16B，
 * git:docs/archive/heap_texture_research.md Q1，32B 为旧 Mesa 首测值；运行时查询，勿硬编码）；
 * reservedSlots = ceil(minResourceHeapReservedRange / 步长)（NVIDIA = 96768B → 3024 槽
 * @32B 统一步长，16B 步长时代旧值 6048 槽；RADV/Intel = 0）；userSlots = geometry +
 * texture + runtime 三段固定容量；capacity = reserved + userSlots；实测值打日志。
 */
std::expected<Knodax::VmaDescriptorHeap, Error> Resources::createDescriptorHeap() {
		auto props = vkDevice.getPhysicalDevice().getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();

		auto& heapProps = props.get<vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
		// Phase 3 统一步长：image 描述符（SAMPLED_IMAGE）比 buffer 描述符宽
		//（RADV 64B > 16B，git:docs/archive/heap_texture_research.md Q1；32B 为旧 Mesa 首测值），slot 步长取 max（运行时查询，勿硬编码）
		uint32_t bufferSize = static_cast<uint32_t>(heapProps.bufferDescriptorSize);
		uint32_t imageSize = static_cast<uint32_t>(heapProps.imageDescriptorSize);
		uint32_t descriptorSize = std::max(bufferSize, imageSize);
		uint32_t reservedSlots = static_cast<uint32_t>(heapProps.minResourceHeapReservedRange + descriptorSize - 1) / descriptorSize;
		vk::DeviceSize resourceHeapAlignment = heapProps.resourceHeapAlignment;
		// 用户槽位全为运行时分配（几何/纹理/scene data/RT 按用途段领取，无具体资产专属预留）
		uint32_t userSlots = kGeometrySlotCapacity + kTextureSlotCapacity + kRuntimeSlotCapacity;
		uint32_t capacity = userSlots + reservedSlots;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("descriptor heap: bufferDesc={}B imageDesc={}B stride={}B reservedSlots={} alignment={}B capacity={}",
				bufferSize, imageSize, descriptorSize, reservedSlots, resourceHeapAlignment, capacity);

		auto heap = allocator.createDescriptorHeap(
			vkDevice.getDevice(),
			capacity, descriptorSize,
			vk::BufferUsageFlagBits::eDescriptorHeapEXT,
			reservedSlots,
			resourceHeapAlignment,
			"resources/descriptor_heap");
	if (heap)
		poisonHeapUserSlots(*heap, "resource");
	return heap;
	}/**
 * 背景与容量构成见接口注释。实现：步长 = samplerDescriptorSize（运行时查询）；
 * reservedSlots = ceil(minSamplerHeapReservedRange / 步长)（NVIDIA = 512B → 16 槽 @32B，
 * RADV/Intel = 0）；capacity = reserved + 8（固定小裕量：用户槽由 `Resources::claimSamplerSlot`
 * 申报发放，现行归属者 4 个 = 共享 LINEAR / AO point / sky env / 材质 clamp（P1），余量 4）；
 * 实测值打日志。
 * ⚠ 裕量随归属者数涨，领不到时 claimSamplerSlot 打 error + 返回 Error（不静默越界），
 * 改这里的同时记得看启动日志的 sampler heap 台账行。
 */
std::expected<Knodax::VmaDescriptorHeap, Error> Resources::createSamplerHeap() {
		auto props = vkDevice.getPhysicalDevice().getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
		auto& heapProps = props.get<vk::PhysicalDeviceDescriptorHeapPropertiesEXT>();
		uint32_t samplerSize = static_cast<uint32_t>(heapProps.samplerDescriptorSize);
		uint32_t reservedSlots = static_cast<uint32_t>(heapProps.minSamplerHeapReservedRange + samplerSize - 1) / samplerSize;
		uint32_t capacity = reservedSlots + 8;
		if (auto* logger = KDXLogger::getInstance())
			logger->info("sampler heap: samplerDesc={}B reservedSlots={} alignment={}B capacity={}",
				samplerSize, reservedSlots, heapProps.samplerHeapAlignment, capacity);

		auto heap = allocator.createDescriptorHeap(
			vkDevice.getDevice(),
			capacity, samplerSize,
			vk::BufferUsageFlagBits::eDescriptorHeapEXT,
			reservedSlots,
			heapProps.samplerHeapAlignment,
			"resources/sampler_heap");
	if (heap)
		poisonHeapUserSlots(*heap, "sampler");
	return heap;
	}

/**
 * 债-31 逐分配归因（logMemoryStats 的第四段）：把存活分配台账按挂号名聚合成
 * "哪个模块占了多少显存"的点名表，并与 vmaCalculateStatistics 的 allocationBytes 自检。
 *
 * 数据源是自己的台账（AllocatorControlBlock::liveAllocs，随分配建销）而**不是**
 * vmaBuildStatsString：后者给的是逐块/逐空洞的 JSON 树，点不出"谁分配的"，整棵树进日志
 * 也没法逐位回归。台账只存静态字面量指针，聚合只在此处（日志期）做，分配路径零开销。
 * @param stage 阶段标签（与前三段同 `vma[stage]:` 前缀）
 * @param records 存活分配台账（VmaAllocatorRAII::allocations()）
 * @param alloc 分配器句柄（查内存类型 property 用）
 * @param memProps 内存属性表（可为 nullptr）
 * @param typeCount 内存类型数（越界防护）
 * @param vmaAllocBytes vmaCalculateStatistics 的 allocationBytes（自检基准）
 * @param vmaAllocCount vmaCalculateStatistics 的 allocationCount（自检基准：条数差非 0 =
 *                      有分配点绕过了 registerAllocation，比任何单测都硬）
 */
void logAllocationAttribution(std::string_view stage, const std::vector<AllocRecord>& records,
	VmaAllocator alloc, const VkPhysicalDeviceMemoryProperties* memProps, uint32_t typeCount,
	uint64_t vmaAllocBytes, uint64_t vmaAllocCount) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	constexpr double mib = 1024.0 * 1024.0;

	/** 一个挂号名聚合成一行。 */
	struct NameAgg {
		std::string_view name;       ///< 挂号名（"未挂号" = 绕过登记面的分配，正常应为 0 项）
		uint64_t bytes = 0;          ///< 该名下分配的字节合计
		uint32_t count = 0;          ///< 该名下的分配条数（循环 / 逐帧槽分配 >1）
		uint32_t memoryType = 0xFFFFFFFF;  ///< 首条记录的内存类型号（同名分配同类型，实测成立）
	};
	std::vector<NameAgg> aggs;
	uint64_t ledgerBytes = 0;
	for (const auto& rec : records) {
		ledgerBytes += rec.size;
		const std::string_view nm = rec.name ? std::string_view{rec.name} : std::string_view{"未挂号"};
		if (const auto hit = std::ranges::find(aggs, nm, &NameAgg::name); hit != aggs.end()) {
			hit->bytes += rec.size;
			++hit->count;
		}
		else
			aggs.push_back(NameAgg{nm, rec.size, 1u, rec.memoryType});
	}
	// 排序 = 字节降序、同字节按名升序：迭代序不确定的容器直接打日志会让逐位回归漂
	std::ranges::sort(aggs, [](const NameAgg& a, const NameAgg& b) {
		if (a.bytes != b.bytes)
			return a.bytes > b.bytes;
		return a.name < b.name;
	});
	logger->info("vma[{}]:   归因 {} 项 合计 {:.2f}MiB（台账自检 {} 条 {}B，与 vma 差 {} 条 {}B；"
		"差非 0 = 有分配点绕过登记面；未挂号分配单列成\"未挂号\"行）",
		stage, aggs.size(), static_cast<double>(ledgerBytes) / mib, records.size(), ledgerBytes,
		static_cast<int64_t>(vmaAllocCount) - static_cast<int64_t>(records.size()),
		static_cast<int64_t>(vmaAllocBytes) - static_cast<int64_t>(ledgerBytes));
	for (const auto& a : aggs) {
		VkMemoryPropertyFlags flags = 0;
		if (memProps && a.memoryType < typeCount)
			vmaGetMemoryTypeProperties(alloc, a.memoryType, &flags);
		logger->info("vma[{}]:     {:.2f}MiB x{:<4} {} [{}{} type{}]",
			stage, static_cast<double>(a.bytes) / mib, a.count, a.name,
			(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? "DEV_LOCAL" : "HOST_ONLY",
			(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? " HOST_VISIBLE" : "",
			a.memoryType);
	}
}

/**
 * 显存账（批 9.5 观测面，声明注释见接口）。四段：总量 / 逐 heap / 逐内存类型 /
 * 逐分配归因（债-31）。前三段数据源 vmaCalculateStatistics（VMA 全块遍历，只准启动期
 * 调用）；heap 的 usage/budget 走 vmaGetHeapBudgets（VK_EXT_memory_budget 缺位时两者为 0，
 * 不是"没占显存"）。刻意不用 vmaBuildStatsString：整棵 JSON 树（含每块每空洞）进日志既
 * 读不动也没法回归。
 */
void Resources::logMemoryStats(std::string_view stage) const {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const VmaAllocator alloc = allocator.get();
	if (!alloc)
		return;  // 分配器未建（理论不可达：Resources 构造即建）

	VmaTotalStatistics st{};
	vmaCalculateStatistics(alloc, &st);
	constexpr double mib = 1024.0 * 1024.0;
	logger->info("vma[{}]: total blocks={} blockBytes={:.2f}MiB allocations={} allocBytes={:.2f}MiB "
		"unusedRanges={} unusedBytes={:.2f}MiB largestAlloc={:.2f}MiB",
		stage, st.total.statistics.blockCount,
		static_cast<double>(st.total.statistics.blockBytes) / mib,
		st.total.statistics.allocationCount,
		static_cast<double>(st.total.statistics.allocationBytes) / mib,
		st.total.unusedRangeCount,
		static_cast<double>(st.total.statistics.blockBytes - st.total.statistics.allocationBytes) / mib,
		static_cast<double>(st.total.allocationSizeMax) / mib);

	const VkPhysicalDeviceMemoryProperties* memProps = nullptr;
	vmaGetMemoryProperties(alloc, &memProps);
	const uint32_t heapCount = memProps ? memProps->memoryHeapCount : 0u;
	std::vector<VmaBudget> budgets(heapCount);
	if (heapCount > 0)
		vmaGetHeapBudgets(alloc, budgets.data());
	for (uint32_t h = 0; h < heapCount; ++h) {
		const auto& hs = st.memoryHeap[h].statistics;
		if (hs.blockBytes == 0)
			continue;  // 未使用的 heap 不打
		logger->info("vma[{}]:   heap{} blockBytes={:.2f}MiB allocBytes={:.2f}MiB budgetUsage={:.2f}MiB budget={:.2f}MiB",
			stage, h, static_cast<double>(hs.blockBytes) / mib,
			static_cast<double>(hs.allocationBytes) / mib,
			static_cast<double>(budgets[h].usage) / mib,
			static_cast<double>(budgets[h].budget) / mib);
	}
	const uint32_t typeCount = memProps ? memProps->memoryTypeCount : 0u;
	for (uint32_t t = 0; t < typeCount; ++t) {
		const auto& ts = st.memoryType[t].statistics;
		if (ts.blockBytes == 0)
			continue;  // 空内存类型不打（本机一般只 DEVICE_LOCAL 一两类）
		VkMemoryPropertyFlags flags = 0;
		vmaGetMemoryTypeProperties(alloc, t, &flags);
		logger->info("vma[{}]:   type{} heap{} {}{} blocks={} allocs={} blockBytes={:.2f}MiB allocBytes={:.2f}MiB",
			stage, t, memProps->memoryTypes[t].heapIndex,
			(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? "DEV_LOCAL" : "HOST_ONLY",
			(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ? " HOST_VISIBLE" : "",
			ts.blockCount, ts.allocationCount,
			static_cast<double>(ts.blockBytes) / mib,
			static_cast<double>(ts.allocationBytes) / mib);
	}

	// 第四段 = 债-31 逐分配归因（聚合与自检见 logAllocationAttribution）
	logAllocationAttribution(stage, allocator.allocations(), alloc, memProps, typeCount,
		st.total.statistics.allocationBytes, st.total.statistics.allocationCount);
}

/**
 * RTGI 网格 9 枚 3D 纹理槽（契约见接口注释）。两段式：本函数只发号 + 写 1×1×1 零占位，
 * `installRtgiGridImages` 烘焙后覆写同槽。
 */
std::expected<std::array<uint32_t, Resources::kRtgiGridImageCount>, Error>
Resources::ensureRtgiGridSlots() {
	if (rtgiGridSlots[0] != kNoRtgiGridSlot)
		return rtgiGridSlots;
	// 占位图：1×1×1 RGBA32F，内容清 0（shader 在 grid.x=0 时**不采样**，零只是让任何
	// 意外访问都读到确定的黑，而不是未初始化显存）。
	vk::ImageCreateInfo info{};
	info.imageType = vk::ImageType::e3D;
	info.format = vk::Format::eR32G32B32A32Sfloat;
	info.extent = vk::Extent3D{1, 1, 1};
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = vk::SampleCountFlagBits::e1;
	info.tiling = vk::ImageTiling::eOptimal;
	info.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_AUTO;
	auto made = allocator.createImage(info, alloc, nullptr, "rtgi.grid.dummy");
	if (!made)
		return std::unexpected(std::move(made).error());
	rtgiGridDummy = std::move(*made);
	// 一次性：UNDEFINED → TRANSFER_DST → clear 黑 → SHADER_READ_ONLY_OPTIMAL（描述符声明
	// 的就是 ShaderReadOnly，跟烘焙产物的收尾布局同一口径）。
	{
		auto cmdBufs = vkDevice.getDevice().allocateCommandBuffers(
			{*vkDevice.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		auto& cmd = cmdBufs[0];
		cmd.begin({});
		const vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk::ImageMemoryBarrier2 toDst{};
		toDst.srcStageMask = vk::PipelineStageFlagBits2::eTopOfPipe;
		toDst.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
		toDst.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
		toDst.oldLayout = vk::ImageLayout::eUndefined;
		toDst.newLayout = vk::ImageLayout::eTransferDstOptimal;
		toDst.image = rtgiGridDummy.image;
		toDst.subresourceRange = range;
		vk::DependencyInfo dep{};
		dep.setImageMemoryBarriers(toDst);
		cmd.pipelineBarrier2(dep);
		cmd.clearColorImage(rtgiGridDummy.image, vk::ImageLayout::eTransferDstOptimal,
			vk::ClearColorValue(0.0f, 0.0f, 0.0f, 0.0f), range);
		vk::ImageMemoryBarrier2 toRead = toDst;
		toRead.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
		toRead.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		toRead.dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader;
		toRead.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
		toRead.oldLayout = vk::ImageLayout::eTransferDstOptimal;
		toRead.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
		vk::DependencyInfo dep2{};
		dep2.setImageMemoryBarriers(toRead);
		cmd.pipelineBarrier2(dep2);
		cmd.end();
		vk::raii::Fence fence(vkDevice.getDevice(), vk::FenceCreateInfo{});
		const VkCommandBuffer raw = *cmd;
		VkSubmitInfo si{};
		si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		si.commandBufferCount = 1;
		si.pCommandBuffers = &raw;
		if (::vkQueueSubmit(vkDevice.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
			return std::unexpected(Error{ErrorCode::VulkanError, "rtgi grid 占位图提交失败"});
		if (vkDevice.getDevice().waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
			!= vk::Result::eSuccess)
			return std::unexpected(Error{ErrorCode::VulkanError, "rtgi grid 占位图 fence 超时"});
	}
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto slot = allocSlotPersistent(Knodax::SlotSegment::Runtime, "rtgi.grid");
		if (!slot)
			return std::unexpected(std::move(slot).error());
		rtgiGridSlots[i] = *slot;
	}
	if (auto installed = installRtgiGridImages(
			std::array<vk::Image, kRtgiGridImageCount>{rtgiGridDummy.image, rtgiGridDummy.image,
				rtgiGridDummy.image, rtgiGridDummy.image, rtgiGridDummy.image,
				rtgiGridDummy.image, rtgiGridDummy.image, rtgiGridDummy.image,
				rtgiGridDummy.image},
			vk::Extent3D{1, 1, 1});
		!installed)
		return std::unexpected(std::move(installed).error());
	return rtgiGridSlots;
}

std::expected<void, Error> Resources::installRtgiGridImages(
	std::span<const vk::Image> images, vk::Extent3D extent) {
	if (rtgiGridSlots[0] == kNoRtgiGridSlot) {
		// 烘焙方先到（装配序：烘焙在 addLightEntry 之前）⟹ 就地领取占位槽再覆写。
		if (auto ensured = ensureRtgiGridSlots(); !ensured)
			return std::unexpected(std::move(ensured).error());
	}
	if (images.size() != kRtgiGridImageCount)
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("installRtgiGridImages: 期望 {} 枚图，实际 {}", kRtgiGridImageCount,
				images.size())});
	const std::array<vk::HostAddressRangeEXT, kRtgiGridImageCount> dsts = [&] {
		std::array<vk::HostAddressRangeEXT, kRtgiGridImageCount> out{};
		for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
			auto addr = descriptorHeap.getSlotCpuAddress(rtgiGridSlots[i]);
			out[i] = addr ? vk::HostAddressRangeEXT{*addr, descriptorHeap.getDescriptorSize()}
			              : vk::HostAddressRangeEXT{};
			if (!addr)
				throw std::runtime_error(addr.error().describe());
		}
		return out;
	}();
	// 指针链住成员（spec 允许延迟解释 ⟹ 地址要活到运行期；先例 asset_table）
	for (uint32_t i = 0; i < kRtgiGridImageCount; ++i) {
		auto& view = rtgiGridViewCreates[i];
		view = vk::ImageViewCreateInfo{};
		view.image = images[i];
		view.viewType = vk::ImageViewType::e3D;
		view.format = vk::Format::eR32G32B32A32Sfloat;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		rtgiGridImageDescs[i] = vk::ImageDescriptorInfoEXT{};
		rtgiGridImageDescs[i].pView = &view;
		rtgiGridImageDescs[i].layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		rtgiGridResDescs[i] = vk::ResourceDescriptorInfoEXT{};
		rtgiGridResDescs[i].type = vk::DescriptorType::eSampledImage;
		rtgiGridResDescs[i].data.pImage = &rtgiGridImageDescs[i];
	}
	vkDevice.getDevice().writeResourceDescriptorsEXT(rtgiGridResDescs, dsts);
	if (auto* logger = KDXLogger::getInstance())
		logger->debug("rtgi grid: 9 枚 3D 纹理装槽 {}x{}x{}（槽 {}..{}）", extent.width,
			extent.height, extent.depth, rtgiGridSlots.front(), rtgiGridSlots.back());
	return {};
}

}  // namespace Knodax
