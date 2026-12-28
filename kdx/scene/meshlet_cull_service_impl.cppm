module;
#include <glm/glm.hpp>        // glm::vec4（planes 形参 / MeshletCullPush 字段；GMF include 不随 import 传播）
#include <vulkan/vulkan.h>    // VK_* 宏/C 函数（kdxvk 不含宏；各 impl 同款自含）
#include <vk_mem_alloc.h>     // VMA C API（VmaRaii 只导出 C++ 包装）
#include <fmt/format.h>
module meshlet_cull_service:impl;

import meshlet_cull_service;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;
import VmaRaii;
import shader;  // makeMappedCompute（binding→heap 槽一对一的 compute shader object 工厂）
import render_graph;  // B2-3：buffer 附件的按名注册表（registerBufferAttachment / checkBufferWriteBound）
import meshlet_cull_types_generated;

namespace Knodax {
namespace {

/**
 * 剔除 compute 的工作组边长（🔴 必须 == `meshlet_cull.comp.slang` 的 `[numthreads(64,1,1)]`）。
 * 漂移的两个方向不对称：多派 = 尾线程全部落进 shader 的 `tid.x >= itemCount` 守卫，无害；
 * **少派**才是事故——尾部剔除项没算到 = 标志停在上一帧的值 = 少画一块且没有任何错误信号。
 */
constexpr uint32_t kCullWorkgroupSize = 64;

/** 向上取整到 16 的整数倍（VMA 分配粒度，`meshlet_geometry_impl.cppm::alignUp` 同式）。 */
vk::DeviceSize alignUp16(vk::DeviceSize value) {
	return (value + 15) / 16 * 16;
}

}  // namespace

MeshletCullService::MeshletCullService(DeviceContext& device, Resources& resources,
	SceneDataService& sceneData, uint32_t clusterHeaderSlot, uint32_t clusterCapacity,
	bool withCullShader)
	: device(device),
	  resources(resources),
	  sceneData(sceneData),
	  clusterHeaderSlot(clusterHeaderSlot),
	  clusterCapacity(clusterCapacity) {
	allocRuntimeSlots();
	createVisibleFlags();
	// P4：`meshlet.cull = false` 时 compute shader object 没有消费者。标志表仍然建（binding 21
	// 无条件声明，门关整张填 1），只是跳过一次性 vkCreateShadersEXT 编译（启动期实测大头）。
	if (withCullShader)
		createCullShader();
	if (auto* logger = KDXLogger::getInstance())
		logger->info("meshlet: 逐簇剔除服务已装配（★1-a2-i）—— 标志容量={} 条（槽 {}，compute "
					 "binding 4 = mesh binding 21 同槽）；簇头复用槽 {}（mesh binding 18）；"
					 "对象矩阵表子范围槽 {}（compute binding 23）；items 槽 {}（uploadItems 时建 buffer）"
					 "；compute shader object={}",
			clusterCapacity, visibleBufferSlot, clusterHeaderSlot, objectMatrixSlot, itemsSlot,
			withCullShader ? "已建" : "跳过（meshlet.cull = false）");
}

void MeshletCullService::allocRuntimeSlots() {
	auto ensureSlot = [&](const char* name) -> uint32_t {
		auto slot = resources.allocSlot(SlotSegment::Runtime, name);
		if (!slot)
			throw std::runtime_error(slot.error().describe());
		return *slot;
	};
	itemsSlot = ensureSlot("meshlet.cull.items");
	visibleBufferSlot = ensureSlot("meshlet.cull.visible");
	// 批 T1：对象矩阵表子范围槽（幂等取号，内部先 ensure 全区；ShaderRegistry / SceneDataService
	// 早已建过，这里只读号不重建）。旧的「全区字节读」槽随 compute binding 2 一起退役。
	objectMatrixSlot = sceneData.objectMatrixSlot();
}

void MeshletCullService::createVisibleFlags() {
	auto& vkDevice = device.getDevice();
	// 容量口径 → 类注释「为什么按总簇数而不是 itemCount」。空表也要一个 buffer
	//（VkBufferCreateInfo::size 必须 > 0），故下限取 16B。
	const vk::DeviceSize bytes = std::max<vk::DeviceSize>(
	    alignUp16(static_cast<vk::DeviceSize>(clusterCapacity) * 4), 16);
	vk::BufferCreateInfo info{};
	info.size = bytes;
	// eTransferDst 只为启动期那一次 vkCmdFillBuffer；运行期唯一写者是 compute。
	info.usage = vk::BufferUsageFlagBits::eStorageBuffer |
	    vk::BufferUsageFlagBits::eShaderDeviceAddress | vk::BufferUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	// device-local：每帧被 compute 写；host 映射形态会在无 large-BAR 的独显上把它落到系统内存
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_AUTO;
	auto created = resources.getAllocator().createBufferWithAddress(vkDevice, info, alloc, nullptr,
		"meshlet_cull/visible_flags");
	if (!created)
		throw std::runtime_error(created.error().describe());
	visibleBuffer = std::move(*created);

	// 一次性填 1（= 「全可见」）。🔴 这不是可选的初始化：门关时 compute 根本不 dispatch，
	// 这张表就是 mesh binding 21 的全部内容，未初始化的 device-local 内存里随便一个 0 都会让
	// 那一簇凭空消失（误剔没有任何错误信号）。一次性命令缓冲 + fence 的形态照
	// `Resources::ensureEvssmSampleSlot` 的 fallback 初始化（raii CommandBuffers 出作用域自动 free）。
	{
		auto cmdBufs = vkDevice.allocateCommandBuffers(
		    {*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		auto& cmd = cmdBufs[0];
		cmd.begin({});
		cmd.fillBuffer(visibleBuffer.buffer, 0, bytes, 1u);
		cmd.end();
		vk::raii::Fence fence(vkDevice, vk::FenceCreateInfo{});
		const VkCommandBuffer raw = *cmd;
		VkSubmitInfo si{};
		si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		si.commandBufferCount = 1;
		si.pCommandBuffers = &raw;
		if (::vkQueueSubmit(device.getGraphicsQueue(), 1, &si, *fence) != VK_SUCCESS)
			throw std::runtime_error("meshlet cull: 可见标志初值提交失败");
		if (vkDevice.waitForFences(std::array<vk::Fence, 1>{*fence}, true, UINT64_MAX)
		    != vk::Result::eSuccess)
			throw std::runtime_error("meshlet cull: 可见标志初值 fence 超时");
	}
	writeSlotDescriptor(visibleBuffer.getDeviceAddress(), bytes, visibleBufferSlot);
	// 批次 B2-3：把「这张 buffer 有多少字节」交给 render_graph 的**按名注册表**（注册表同时就是
	// 图侧 `kind=buffer` 附件的拒绝面：名字没登记就不许声明成 buffer 附件）。
	// 🔴 lambda **按值捕获字节数**、绝不捕获 `this`：注册表是进程级单例，而本服务按生命周期红线
	// 只保证比 Renderer 活得久（不保证比进程久）——捕获 this 等于留一条"注册表里的 lambda 悬空"
	// 的路，而它只在对账调用那一刻才炸，离根因隔着整个启动流程。
	registerBufferAttachment(kMeshletVisibleFlagsAttachment, [bytes] { return bytes; });
}

void MeshletCullService::createCullShader() {
	// binding 号 ≠ 槽号：四张表各自领/借来的槽号在此**逐 binding 烘死**（vkCreateShadersEXT 之后
	// 不可改）。键写 binding **变量名**（号查构建期接口表）——本 compute 的 0/1/4 是私有布局，
	// 挪号历史上要 shader 与这里同步改两处，现在只改 shader。簇头表走的是 mesh binding 18 那个槽
	// （复用，不新建描述符）；标志表走本服务领的槽，mesh 侧 binding 21 烘的也是同一个号
	// ⟹ 读写两侧天然一致。
	// 「单份 buffer 跨帧复用」不是省事的选择，是这里的形状决定的（→ 类注释）。
	cullShader = makeMappedCompute(device.getDevice(), "generated_shaders/meshlet_cull.comp.spv",
	    std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
	        {"cullItems", Knodax::HeapSlot{itemsSlot}}, {"clusters", Knodax::HeapSlot{clusterHeaderSlot}},
	        {"clusterVisible", Knodax::HeapSlot{visibleBufferSlot}},
	        {"objectMatrixTable", Knodax::HeapSlot{objectMatrixSlot}}},
	    resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog());
}

void MeshletCullService::writeSlotDescriptor(vk::DeviceAddress address, vk::DeviceSize bytes,
	uint32_t slot) const {
	vk::DeviceAddressRangeEXT range{address, bytes};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;  // 同步 host 写，局部临时量存活到调用返回即够
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		throw std::runtime_error(slotAddr.error().describe());
	device.getDevice().writeResourceDescriptorsEXT(desc,
	    vk::HostAddressRangeEXT{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()});
}

void MeshletCullService::uploadItems(std::span<const MeshletCullItem> items) {
	if (items.empty())
		return;  // 没有剔除项 = 没有簇（或扫描全数回落）⟹ itemCount 保持 0 ⟹ recordDispatch 零命令
	// 🔴 容量闸门：标志 buffer 的容量按「总簇数」给（构造期），而 `cullBase + 簇内序` 的上界
	// 就是 itemCount（`meshlet_ranges::buildClusterCullItems` 的前缀和口径）。项数超过容量说明
	// 区间表本身已不自洽，写越界会踩到 buffer 外的设备内存——不报错、不触发 VVL，只在画面上
	// 留下解释不了的垃圾，所以必须在装配期拦下来出声（抛 = 启动期失败，同本类其余路径）。
	if (items.size() > clusterCapacity)
		throw std::runtime_error(fmt::format(
		    "meshlet cull: 剔除项 {} 条 > 标志表容量 {} 条（= 簇头表条数）—— 区间表与簇表不自洽",
		    items.size(), clusterCapacity));
	// host 映射直写（照 GpuCull 的 cullTable 形态：CPU_TO_GPU + MAPPED + SEQUENTIAL_WRITE，
	// 启动期一次 memcpy，无 staging）。meshlet_geometry_impl 的教训：映射内存**不保证**
	// host-coherent（无 large-BAR 的独显会落到非 coherent 系统内存），必须显式 flush。
	const vk::DeviceSize bytes = alignUp16(items.size_bytes());
	vk::BufferCreateInfo info{};
	info.size = bytes;
	info.usage = vk::BufferUsageFlagBits::eStorageBuffer |
	    vk::BufferUsageFlagBits::eShaderDeviceAddress;
	info.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo alloc{};
	alloc.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
	    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo allocData{};
	auto created =
	    resources.getAllocator().createBufferWithAddress(device.getDevice(), info, alloc, &allocData,
	    "meshlet_cull/items");
	if (!created)
		throw std::runtime_error(created.error().describe());
	auto* dst = static_cast<std::byte*>(allocData.pMappedData);
	if (dst == nullptr)
		throw std::runtime_error("meshlet cull: 剔除项表映射指针为空（MAPPED_BIT 没生效？）");
	std::memcpy(dst, items.data(), items.size_bytes());
	std::memset(dst + items.size_bytes(), 0, static_cast<size_t>(bytes - items.size_bytes()));
	// 先取地址、先 flush，再 move——move 之后 created 内的句柄被清空（防二次销毁）。
	const vk::DeviceAddress address = created->deviceAddress;
	vmaFlushAllocation(created->allocatorBlock->handle, created->allocation, 0, bytes);
	itemsBuffer = std::move(*created);
	writeSlotDescriptor(address, bytes, itemsSlot);
	nItems = static_cast<uint32_t>(items.size());
	// 批次 B2-3：剔除项表登记进按名注册表（与标志表同侧，见 createVisibleFlags 的理由）。
	registerBufferAttachment(kMeshletCullItemsAttachment, [bytes] { return bytes; });
	// 🔴 **写上界对账**（启动期一次，违规 throw）。两侧来源**必须独立**才成立：注册字节数来自
	// `createVisibleFlags` 的**容量公式**（按总簇数），写上界来自**本函数的 itemCount**（按扫描
	// 结果）。上面那条容量闸门拿的是 `clusterCapacity` 字段，改容量公式它不跟；这条拿的是实际
	// 分配出来的字节数，改公式它立刻红。两个方向不对称 ⟹ 不是同义反复。
	// 写上界出处 = `meshlet_cull.comp.slang` 的 `clusterVisible.Store(tid.x * 4u, …)`，
	// 守卫 `tid.x < itemCount` ⟹ 最高写到 itemCount*4 字节。
	if (auto r = checkBufferWriteBound(kMeshletVisibleFlagsAttachment,
	        static_cast<vk::DeviceSize>(nItems) * 4u); !r)
		throw std::runtime_error(r.error().message);
	// ⚠ 剔除项表**故意不对账**：它的字节数与写上界同出 `items.size_bytes()` 一个表达式
	// （注册 = alignUp16(它)、写 = 它），判据恒真 = 假护栏。登记名字是为了让图侧能按名申报，
	// 不是为了这条对账——写清楚免得后来者"补上"一条永远不会红的断言。
	if (auto* logger = KDXLogger::getInstance())
		logger->info("meshlet: 逐簇剔除项表已上传 GPU —— items={}（{}B，槽 {}），dispatch 组数={}",
		    nItems, bytes, itemsSlot, (nItems + kCullWorkgroupSize - 1) / kCullWorkgroupSize);
}

void MeshletCullService::recordDispatch(vk::raii::CommandBuffer& cmd,
	std::span<const glm::vec4, 6> planes, OffGraphSync& sync) {
	if (nItems == 0)
		return;  // uploadItems 没跑过 = 没有任何剔除项，一条命令都不该发（门关路径零命令）
	// P4 构造契约：`meshlet.cull = false` 时 shader object 不建，而服务也可能被装配层按
	// 「门开才交给 Renderer」的纪律挡住。走到这里 = 两道门同时失效；出声并早退，不让
	// 空 handle 进命令流（静默跳过只会让「剔除开着」的日志与画面互相矛盾）。
	if (!*cullShader) {
		if (auto* logger = KDXLogger::getInstance())
			logger->error("meshlet cull: recordDispatch 被调用但 compute shader object 未建"
			              "（meshlet.cull=false 却把服务交给了 Renderer）——本帧不 dispatch");
		return;
	}
	const auto& sceneBuffer = sceneData.getBuffer();

	// ── dispatch 前的依赖（B2-4②：四条边各一次 emit，掩码由 offgraph_sync 的 usage 词表物化）──
	// 语义逐条对应迁移前的手抄 barrier，出处写在边表行注释里：
	// (a) heap 描述符的 host 写 + scene data 的 Transfer 写 → compute 读它俩。上游
	//     `recordFixedDataPath` 那两条 barrier 的 dstStageMask 只到 eAllGraphics，不含 CS。
	// (b) scene data：Transfer 写 → compute 读（落到具体 buffer 区间）。
	// (c) 可见标志：写前依赖（上一帧 mesh 读 / 上一帧 compute 写 → 本帧 compute 写）。
	//     单份 buffer 跨 frames-in-flight 复用的 WAR/WAW 补齐，选型理由 → 类注释。
	sync.emit(cmd, RgSyncEdgeId::meshletHeapSceneToCompute);
	if (sceneBuffer.buffer != VK_NULL_HANDLE)
		sync.emit(cmd, RgSyncEdgeId::meshletSceneCopyToCompute, sceneBuffer.buffer);
	else if (auto* logger = KDXLogger::getInstance())
		// 🔴 走到这里已经是 bug：dispatch 要从 scene data 读对象矩阵表，buffer 不存在 ⟹ 那一读
		// 本来就在读垃圾。原代码在 else 侧**什么都不做**（静默分支），迁移时改成出声（同 §7.8 对
		// `recordCullPass` 的处置）。不要为此给那条边另挂"scene buffer 就绪没"的门——理由逐字写在
		// `RgSyncGate::meshlet` 注释里；帧末会同时报"边发了 0 次"，那是症状，这条才是根因。
		logger->error("meshlet cull: scene data buffer 不存在 → 本帧 dispatch 读不到对象矩阵表，"
		              "且 scene→compute 那条边发不出（画面可能整块错，根因在 SceneDataService::ensure）");
	sync.emit(cmd, RgSyncEdgeId::meshletVisiblePriorToWrite, visibleBuffer.buffer);

	// dispatch（push = MeshletCullPush 100B ≤ maxPushDataSize；planes 与 CPU 剔除同源同值 =
	// 对账基准一致，与 cull.comp 那条线同一条纪律）。vkCmdPushDataEXT 在**录制期**把数据拷进
	// 命令流（GpuCull 传栈上临时量既证），故 push 是本函数的局部量而非成员。
	MeshletCullPush push{};
	std::copy(planes.begin(), planes.end(), push.planes.begin());
	push.itemCount = nItems;
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*cullShader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(
	    vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(MeshletCullPush))));
	cmd.dispatch((nItems + kCullWorkgroupSize - 1) / kCullWorkgroupSize, 1, 1);

	// compute 写标志 → mesh shader 读（`eAllGraphics` 含 MeshShaderStage）。消费方 =
	// meshlet.mesh.slang binding 21 的早退。缺这条 = mesh 可能读到上一帧的标志
	// （边界簇闪烁），且 VVL BUFFER_SYNC 直接报 hazard。
	sync.emit(cmd, RgSyncEdgeId::meshletVisibleWriteToMesh, visibleBuffer.buffer);
}

}  // namespace Knodax
