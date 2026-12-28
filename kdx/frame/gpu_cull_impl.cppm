module;
#include <vulkan/vulkan.h>  // VK_* 宏/C 函数（kdxvk 不含宏；C 头解析 ~0.4s）
#include <vk_mem_alloc.h>  // VMA 分配类型（VmaRaii 不导出 C 层，各 impl 同款自含）
#include <fmt/format.h>  // fmt::format（契约违例报错）
module gpu_cull:impl;

import gpu_cull;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
                 // （CullEntry / CullSequence / CullCount 经主接口的 export import 可见）
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import scene_data;  // kSceneDataBytes + SceneDataService（架构债务续账步骤 1）
import frame_draw_list;
import shader;
import offgraph_sync;  // 批次 B1b：8 条 barrier 的参数由 usage 词表物化（发射点只写边名）
import VmaRaii;
import material_types_generated;
import compute_push_types_generated;  // FanoutPush（compute-push 反射产物，布局有出处）
import diagnostics;   // 债-140 H3 毒化实验（poisonActiveFor / fillGpuPoison）
import vulkan_utils;  // submitCmdBufferAndWait（一次性 staging copy 的现成提交路）

namespace Knodax {

// FanoutPush **不在本文件**——由 compute-push 反射管线生成
// （generated/compute_push_types_generated.cppm，import 见文件头），与 stream_fanout.comp.slang
// 同名同字段（uint sequenceCount，4B push data；recordFanoutDispatch 经 pushDataEXT 推出）。
//
// 🔴 这里原来是一个手抄 `struct FanoutPush { uint32_t sequenceCount; }` + 两条 static_assert。
// 删掉它们不是"清理冗余"，而是**那两条 assert 是关于 C++ 侧的同义反复**：量的是手抄进 C++ 的
// struct，不是 shader——shader 换序/改类型而 C++ 没跟着动时它们照样全过，而 C++ 写的字节与
// shader 读的字节已经错位，静默。布局现在由反射派生，生成物自带 sizeof/offsetof assert（那份
// 量的才是编译器实查的 shader 布局）。判据与先例 → docs/compute_调研.md §7.13。
// 注：本文件早先的形态是裸 `uint32_t fanPush[1]`（债-12 才结构体化），推出字节 = sequenceCount
// 的 4B 小端，换成本生成物后逐位不变。
//
// 🔴 序列/候选表/count 三张 buffer 的**元素布局**同理已迁到反射生成物（cull_tables 管线，
// 理由与判据见 gpu_cull.cppm 文件头）。本文件自此**零字节字面量**：步长 = sizeof(CullSequence)，
// 字段落点 = 成员访问，buffer 尺寸 = nCandidates × sizeof(元素)。

/**
 * 债-140 H3：把毒值一次性拷进一张 **device-local** cull buffer（门
 * `diagnostics.poison_gpu_mem` 且 scope 含 `cull`；语义 → `DiagnosticsConfig::poisonGpuMem`）。
 *
 * 为什么不能像 heap / 行表那样直接 memset：这三张是 `VMA_MEMORY_USAGE_AUTO` 的 device-local
 * 分配，host 不可映射。⚠ VMA 的 `vmaCopyMemoryToAllocation` **也帮不上**——它的实现就是
 * `Map + memcpy + Unmap + Flush`（vk_mem_alloc.h 的 `VmaAllocator_T::CopyMemoryToAllocation`），
 * 不做 staging，对不可映射分配直接失败。⟹ 只能自己走一次性 staging copy，机制复用
 * texture_upload / cubemap 的现成路（`vulkan_utils::submitCmdBufferAndWait`，启动期无并发）。
 *
 * 🔴 前置：目标必须带 `eTransferDst`。`sequenceBuffer` 本来就有；`countBuffer` 与
 * `streamsBuffer` 没有 ⟹ **门开时给它们补上**（门关 = usage 位逐位不变）。补 usage 理论上
 * 可能影响驱动的内存类型选择，这是本实验自知的混淆项 ⟹ 已写进日志，读数时连带读。
 *
 * 失败 = 抛（不静默跳过）：诊断路径没铺上毒，读数就是一条假负，而"配置写了、什么都没发生"
 * 正是本项目最忌的失效形态。构造器本就在分配失败处 throw，口径一致。
 */
static void poisonDeviceLocalBuffer(const Knodax::VmaAllocatorRAII& allocator,
	vk::raii::Device& device, VkQueue queue, const vk::raii::CommandPool& pool,
	Knodax::VmaBuffer& target, size_t bytes, const char* name) {
	if (bytes == 0)
		return;  // 空表（无候选）——没有可毒的字节，不是漏铺

	// 一次性 staging：host-visible + 常驻映射，填毒后整片拷进目标，函数尾随作用域析构。
	vk::BufferCreateInfo si{};
	si.size = static_cast<vk::DeviceSize>(bytes);
	si.usage = vk::BufferUsageFlagBits::eTransferSrc;
	VmaAllocationCreateInfo sa{};
	sa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	sa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo sad{};
	auto stagingResult = allocator.createBuffer(si, sa, &sad, "gpu_cull/poison_staging");
	if (!stagingResult)
		throw std::runtime_error(fmt::format("poison[cull]: {} 的 staging 分配失败 — {}", name,
			stagingResult.error().describe()));
	auto staging = std::move(*stagingResult);
	if (sad.pMappedData == nullptr)
		throw std::runtime_error(fmt::format("poison[cull]: {} 的 staging 没映射（MAPPED_BIT 没被兑现？）", name));
	fillGpuPoison(sad.pMappedData, bytes);

	auto cmdAlloc = device.allocateCommandBuffers(
		vk::CommandBufferAllocateInfo{pool, vk::CommandBufferLevel::ePrimary, 1});
	auto cmd = std::move(cmdAlloc[0]);
	cmd.begin(vk::CommandBufferBeginInfo{});
	VkBufferCopy region{0, 0, static_cast<VkDeviceSize>(bytes)};
	::vkCmdCopyBuffer(*cmd, *staging, *target, 1, &region);
	cmd.end();
	if (auto submitted = submitCmdBufferAndWait(device, cmd, queue, "cull poison", name); !submitted)
		throw std::runtime_error(fmt::format("poison[cull]: {} 的毒值拷贝提交失败 — {}", name,
			submitted.error().describe()));

	if (auto* logger = KDXLogger::getInstance())
		logger->warn("poison[cull]: {} 铺毒值 {} 字节（staging copy；基准字 {:08X}，"
					 "⚠ 门开时该 buffer 多带了 eTransferDst）",
			name, bytes, kGpuPoisonBaseWord);
}

// 构造器 / recordCullPass / readCullResult 实现（契约见接口声明）。

GpuCull::GpuCull(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	Knodax::SceneDataService& vkSceneData,
	const std::vector<CullEntry>& vkEntries, uint32_t entryStreamCount)
	: resources(vkResources),
	  sceneData(vkSceneData),
	  entryTable(vkEntries),
	  nCandidates(static_cast<uint32_t>(vkEntries.size())),
	  // 静态 DGC 流：候选表空则流无意义（钳 0 = 与未启用同构）
	  nEntryStreams(vkEntries.empty() ? 0u : entryStreamCount) {
	auto& device = vkDevice.getDevice();
	createCullBuffers(device);
	// 债-140 H3：三张 device-local 的 cull buffer 铺毒（门 + scope 含 `cull`；门关 = 一次
	// 判据都不通过）。必须在任何 GPU 用它们之前，故紧跟 createCullBuffers；host-mapped 的
	// candidate_table 已在 createCullBuffers 内直接 memset 铺过。
	if (poisonActiveFor(PoisonTarget::cullChain)) {
		auto& allocator = resources.getAllocator();
		poisonDeviceLocalBuffer(allocator, device, vkDevice.getGraphicsQueue(),
			vkDevice.getGraphicsCommandPool(), sequenceBuffer,
			static_cast<size_t>(nCandidates) * sizeof(CullSequence), "gpu_cull/sequence");
		poisonDeviceLocalBuffer(allocator, device, vkDevice.getGraphicsQueue(),
			vkDevice.getGraphicsCommandPool(), countBuffer, kCullCountBytes,
			"gpu_cull/sequence_count");
		if (nEntryStreams > 0)
			poisonDeviceLocalBuffer(allocator, device, vkDevice.getGraphicsQueue(),
				vkDevice.getGraphicsCommandPool(), streamsBuffer,
				static_cast<size_t>(nEntryStreams) * nCandidates * sizeof(CullSequence),
				"gpu_cull/entry_streams");
	}
	createHostRings();
	allocRuntimeSlots();
	writeHeapDescriptors(device);
	createCullShaders(device);
	visibleFlags.assign(nCandidates, false);

	if (auto logger = KDXLogger::getInstance())
		logger->info("gpu cull: {} candidates ({} sequences × {}B) — table slots {}/{}/{}{}",
			nCandidates, nCandidates, sizeof(CullSequence), tableSlot, sequenceSlot, countSlot,
			nEntryStreams > 0 ? fmt::format(" + streams {}×{}B @slot {}", nEntryStreams,
				static_cast<uint64_t>(nCandidates) * sizeof(CullSequence), streamsSlot) : std::string());
}

void GpuCull::createCullBuffers(vk::raii::Device& device) {
	auto& allocator = resources.getAllocator();

	// 债-140 H3：门开时给 device-local 的 cull buffer 补 eTransferDst（毒值靠一次性 staging
	// copy 铺进去，见 poisonDeviceLocalBuffer）。门关 = 空 flag ⟹ usage 位逐位不变。
	const auto poisonTransferDst = poisonActiveFor(PoisonTarget::cullChain)
		? vk::BufferUsageFlagBits::eTransferDst
		: vk::BufferUsageFlagBits{};

	// 静态表 buffer（host-visible + BDA + eStorageBuffer；启动期 memcpy 一次，
	// 每帧可见性由 recordCullPass 的 heap barrier（eHost→eAllGraphics）覆盖）
	if (nCandidates > 0) {
		vk::BufferCreateInfo ti{};
		ti.size = static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullEntry);
		ti.usage = vk::BufferUsageFlagBits::eStorageBuffer |
			vk::BufferUsageFlagBits::eShaderDeviceAddress;
		VmaAllocationCreateInfo ta{};
		ta.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		ta.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
			VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		VmaAllocationInfo tadata{};
		auto tableResult = allocator.createBufferWithAddress(device, ti, ta, &tadata, "gpu_cull/candidate_table");
		if (!tableResult)
			throw std::runtime_error(tableResult.error().describe());
		tableBuffer = std::move(*tableResult);
		// 债-140 H3：先铺毒再 memcpy。candidate_table 是 CPU **全量**写的，所以本行在正确
		// 前提下是 no-op（毒随即被覆盖）——留着它不是装饰：一旦哪天写入量小于 ti.size（比如
		// 改成增量上传），尾部就会露出毒值，而"表尾部从未写过"正是本实验要找的形态。
		if (poisonActiveFor(PoisonTarget::cullChain))
			fillGpuPoison(tableBuffer.getMappedData(), static_cast<size_t>(ti.size));
		std::memcpy(tableBuffer.getMappedData(), entryTable.data(),
			static_cast<size_t>(ti.size));
	}

	// 输出 buffer（device-local + BDA + eTransferSrc——读回拷贝源）
	if (nCandidates > 0) {
		vk::BufferCreateInfo si{};
		si.size = static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullSequence);
		si.usage = vk::BufferUsageFlagBits::eStorageBuffer |
			vk::BufferUsageFlagBits::eShaderDeviceAddress |
			vk::BufferUsageFlagBits::eIndirectBuffer |  // DGC execute 消费序列（VUID-12407）
			vk::BufferUsageFlagBits::eTransferSrc |  // 读回拷贝源
			vk::BufferUsageFlagBits::eTransferDst;  // 序列 staging 拷贝目标（CPU 基值入 device）
		VmaAllocationCreateInfo sa{};
		sa.usage = VMA_MEMORY_USAGE_AUTO;
		auto seqResult = allocator.createBufferWithAddress(device, si, sa, nullptr, "gpu_cull/sequence");
		if (!seqResult)
			throw std::runtime_error(seqResult.error().describe());
		sequenceBuffer = std::move(*seqResult);

		vk::BufferCreateInfo ci{};
		ci.size = kCullCountBytes;
		ci.usage = vk::BufferUsageFlagBits::eStorageBuffer |
			vk::BufferUsageFlagBits::eShaderDeviceAddress |
			vk::BufferUsageFlagBits::eIndirectBuffer |  // DGC sequenceCountAddress 源（VUID-11072）
			vk::BufferUsageFlagBits::eTransferSrc | poisonTransferDst;  // 毒化用（门关 = 0）
		auto cntResult = allocator.createBufferWithAddress(device, ci, sa, nullptr, "gpu_cull/sequence_count");
		if (!cntResult)
			throw std::runtime_error(cntResult.error().describe());
		countBuffer = std::move(*cntResult);
	}

	// per-entry 满槽孔洞流（静态 shader DGC 路，git:docs/archive/radv_static_dgc_spike.md §3.2；
	// 仅启用时建——NV/重放路零开销）
	if (nEntryStreams > 0) {
		vk::BufferCreateInfo fi{};
		fi.size = static_cast<vk::DeviceSize>(nEntryStreams) * nCandidates * sizeof(CullSequence);
		fi.usage = vk::BufferUsageFlagBits::eStorageBuffer |  // fanout kernel 写（heap binding）
			vk::BufferUsageFlagBits::eShaderDeviceAddress |
			vk::BufferUsageFlagBits::eIndirectBuffer |  // DGC execute indirectAddress（VUID-12407）
			poisonTransferDst;  // 毒化用（门关 = 0）
		VmaAllocationCreateInfo fa{};
		fa.usage = VMA_MEMORY_USAGE_AUTO;
		auto streamResult = allocator.createBufferWithAddress(device, fi, fa, nullptr, "gpu_cull/entry_streams");
		if (!streamResult)
			throw std::runtime_error(streamResult.error().describe());
		streamsBuffer = std::move(*streamResult);
	}
}

void GpuCull::createHostRings() {
	auto& allocator = resources.getAllocator();

	// 序列 staging ring（×2 host-visible；CPU 每帧写基值 → 拷入 device 序列 buffer）
	for (uint32_t s = 0; s < 2; ++s) {
		vk::BufferCreateInfo si2{};
		si2.size = static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullSequence);
		si2.usage = vk::BufferUsageFlagBits::eTransferSrc;
		VmaAllocationCreateInfo sa2{};
		sa2.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
		sa2.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
			VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
		VmaAllocationInfo sa2data{};
		auto s2Result = allocator.createBuffer(si2, sa2, &sa2data, "gpu_cull/sequence_staging");
		if (!s2Result)
			throw std::runtime_error(s2Result.error().describe());
		seqStaging[s] = std::move(*s2Result);
		seqStagingMapped[s] = sa2data.pMappedData;
	}

	// 读回 ring（×2 host-visible；布局 [0..64)=count 区 [64..)=序列区）
	for (uint32_t s = 0; s < 2; ++s) {
		vk::BufferCreateInfo ri{};
		ri.size = static_cast<vk::DeviceSize>(kCullCountBytes) +
			static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullSequence);
		ri.usage = vk::BufferUsageFlagBits::eTransferDst;
		VmaAllocationCreateInfo ra{};
		ra.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
		ra.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
		VmaAllocationInfo rada{};
		auto rbResult = allocator.createBuffer(ri, ra, &rada, "gpu_cull/readback");
		if (!rbResult)
			throw std::runtime_error(rbResult.error().describe());
		readback[s] = std::move(*rbResult);
		readbackMapped[s] = rada.pMappedData;
	}
}

void GpuCull::allocRuntimeSlots() {
	// heap 描述符槽（table/sequence/count 各一走运行时段；对象矩阵表子范围槽 =
	// SceneDataService::objectMatrixSlot 幂等返回——main 的 C1 已建，此处只取槽号）
	auto ensureSlot = [&](const char* name) -> uint32_t {
		auto slotResult = resources.allocSlot(Knodax::SlotSegment::Runtime, name);
		if (!slotResult)
			throw std::runtime_error(slotResult.error().describe());
		return *slotResult;
	};
	tableSlot = ensureSlot("cull.table");
	sequenceSlot = ensureSlot("cull.sequences");
	countSlot = ensureSlot("cull.count");
	if (nEntryStreams > 0)
		streamsSlot = ensureSlot("cull.streams");
	// 批 T1：cull.comp.slang 的对象矩阵表改走 binding 23 的 StructuredBuffer<ObjectMatrix>
	//（子范围描述符 = {scene data 基址 + 区基址, 区长度含哨兵}）。SceneDataService::objectMatrixSlot
	// 内部幂等 ensure——scene data 全区槽早已被 main C1 固定，此处只取子范围槽号，不漂移。
	objectMatrixSlot = sceneData.objectMatrixSlot();
}

void GpuCull::writeHeapDescriptors(vk::raii::Device& device) {
	// 描述符写入（eStorageBuffer + BDA 全范围——SceneDataService::ensure 同款模式）
	// 🔴 这里的 size 就是描述符里那份 `VkDeviceAddressRangeEXT`，也就是 shader 侧
	// `StructuredBuffer<T>` 的**元素个数上限**（= size / sizeof(T)）——越界可检的前提之一，
	// 所以它必须与 buffer 分配处（createCullBuffers）用同一个 sizeof，不许各写一份。
	if (nCandidates > 0) {
		const auto writeDesc = [&](Knodax::VmaBuffer& buf, vk::DeviceSize size, uint32_t slot) {
			vk::DeviceAddressRangeEXT range{buf.getDeviceAddress(), size};
			vk::ResourceDescriptorInfoEXT desc{};
			desc.type = vk::DescriptorType::eStorageBuffer;
			desc.data.pAddressRange = &range;
			auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
			if (!slotAddr)
				throw std::runtime_error(slotAddr.error().describe());
			vk::HostAddressRangeEXT dst{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()};
			device.writeResourceDescriptorsEXT(
				std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
				std::array<vk::HostAddressRangeEXT, 1>{dst});
		};
		writeDesc(tableBuffer, static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullEntry), tableSlot);
		writeDesc(sequenceBuffer, static_cast<vk::DeviceSize>(nCandidates) * sizeof(CullSequence), sequenceSlot);
		writeDesc(countBuffer, kCullCountBytes, countSlot);
		if (nEntryStreams > 0)
			writeDesc(streamsBuffer,
				static_cast<vk::DeviceSize>(nEntryStreams) * nCandidates * sizeof(CullSequence), streamsSlot);
	}
}

void GpuCull::createCullShaders(vk::raii::Device& device) {
	// compute shader object（stage=COMPUTE + heap bit + binding 映射；
	// shader 模块 makeMappedCompute 单阶段版——push constant 无需映射条目，
	// descriptor heap 下经 vkCmdPushDataEXT 的 push data 区自动供给）
	// 🔴 键 = cull.comp.slang 的 binding **变量名**，号查构建期接口表（批 T1 那次 3→4 挪号
	// 曾要 shader 与这里同步改，现在只改 shader 一处）。只映射本 kernel 真读写的四条：
	// scene.slang 随 import 带进来的其余声明（sceneHeader 等）未被引用、不进 SPV，无需条目。
	const uint32_t descriptorSize = resources.getDescriptorHeap().getDescriptorSize();

	cullShader = makeMappedCompute(device, "generated_shaders/cull.comp.spv",
		std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
			{"cullTable", HeapSlot{tableSlot}}, {"sequences", HeapSlot{sequenceSlot}},
			{"countBuf", HeapSlot{countSlot}}, {"objectMatrixTable", HeapSlot{objectMatrixSlot}}},
		descriptorSize, &resources.computeAccessLog());

	// stream fanout shader object（静态 DGC 路；cullTable / sequences(ro) / streams(rw)，
	// heap 映射同款模式——仅启用时建，git:docs/archive/radv_static_dgc_spike.md §3.3）
	if (nEntryStreams > 0) {
		fanoutShader = makeMappedCompute(device, "generated_shaders/stream_fanout.comp.spv",
			std::vector<std::pair<std::string_view, Knodax::HeapSlot>>{
				{"cullTable", HeapSlot{tableSlot}}, {"sequences", HeapSlot{sequenceSlot}},
				{"streams", HeapSlot{streamsSlot}}},
			descriptorSize, &resources.computeAccessLog());
	}
}

void GpuCull::writeSequenceStaging(uint32_t slot, const std::vector<Knodax::DrawArgs>& args,
	std::span<const uint32_t> hiddenObjectSlots) {
	// 契约：args.size() == nCandidates（candidate 序；render_list 与 main C3 同守卫同序）
	if (args.size() != entryTable.size())
		throw std::runtime_error(fmt::format(
			"GpuCull::writeSequenceStaging: args.size()={} != candidateCount={}",
			args.size(), nCandidates));
	auto* rows = static_cast<CullSequence*>(seqStagingMapped[slot]);
	for (uint32_t i = 0; i < nCandidates; ++i) {
		CullSequence& row = rows[i];
		// DGC execution set 下标约定（vk_indirect_commands.cppm）：2j = entry j 的 frag，
		// 2j+1 = mesh；execSlotFrag = FRAGMENT（shaderStages 位 LSB）、execSlotMesh = MESH
		const uint32_t pipelineIndex = entryTable[i].pipelineIndex;
		row.execSlotFrag = 2 * pipelineIndex;
		row.execSlotMesh = 2 * pipelineIndex + 1;
		// DrawArgs 整只 memcpy 进 drawArgs 字段的落点：不假设它只有一个字段（当前 4B = 仅
		// objectIndex，Phase 7b+ bindless 化；mvp/材质字段走 scene data 表）。它能整只落在
		// drawArgs..meshCmdX 的保留槽区内 = gpu_cull.cppm 的 static_assert #3。
		std::memcpy(&row.drawArgs, &args[i], sizeof(Knodax::DrawArgs));
		// meshCmd 基值（GPU dispatch 只覆盖 x）：x=groupCount y=z=1。P3：主相机隐藏组
		// 在 CPU 侧预置 meshCmdX=0；cull shader 读回该值并保留 0（不因视锥可见而重开）。
		const bool hidden = std::ranges::find(hiddenObjectSlots, entryTable[i].objectSlot)
			!= hiddenObjectSlots.end();
		row.meshCmdX = hidden ? 0u : entryTable[i].groupCount;
		row.meshCmdY = 1;
		row.meshCmdZ = 1;
		// 🔴 drawArgsSlack（保留宽度）**刻意不写**——迁移前的 memcpy 也没碰它，逐字节保持现状
	}
}

void GpuCull::recordCullPass(vk::raii::CommandBuffer& cmd, const CullFrameInput& input,
	Knodax::VmaBuffer& sceneStaging, uint32_t slot, OffGraphSync& sync) {
	// 自含数据通路（独立于主 CB 的 ⑥/⑥.5/⑦ 固定段——独立命令缓冲须自带 heap
	// 状态：边 + 拷贝 + 绑定。scene data 与主 CB 双拷同一内容（幂等，每帧全量
	// kSceneDataBytes——**字节数不在注释里抄**，真相源 = scene_data.cppm 的
	// `static_assert(kSceneDataBytes == …)`；双拷的成本账在债-21）——保持主 CB 路径零改动
	// = forward diff0 硬约束最小化）

	// ① heap 边（host 写 → heap 读 + transfer 读 + shader 读；eHost 不能在 render
	// pass 内，本 CB 全程 pass 外——docs/DESCRIPTOR_HEAP_SPEC.md 坑 8）。
	// 无句柄重载：descriptor heap 是扩展对象、不是本层能命名句柄的 buffer ⟹ 只能走执行序
	// （宽档 `heapReadWide` 的成因 → offgraph_sync.cppm 的 usage 表）。
	// 🔴 别再在这里加回一个本地 barrier helper、也别把六个 stage/access 字面量写回来 ——
	// 那等于把"谁都能写 mask 字面量"这件事重新发明，而对账会立刻看不见它（它不在边表里）。
	// 形态与理由 → `docs/compute_调研.md` §7.2 / §7.4（先例：izb_shadow_impl.cppm 同位注释）。
	sync.emit(cmd, RgSyncEdgeId::cullHeapHostToReads);

	// scene data 拷贝（staging → device buffer；compute 读对象矩阵表 @128）
	const auto& sceneBuffer = sceneData.getBuffer();
	if (sceneBuffer.buffer != VK_NULL_HANDLE) {
		// 🔴 写前依赖边（与主 CB recordFixedDataPath 的同一条，理由逐字在那边写全，
		// 要点：scene data 单份跨帧共享 + 每帧两个写者（本 CB 与主 CB）+ kFramesInFlight=2
		// ⟹ 本帧 copy 与"上一帧的读 / 另一 CB 的写"之间必须自己建依赖，post-copy 那条
		// dst=AllGraphics/ShaderRead 覆盖不到下一次 copy 的 TransferWrite）。
		// ⚠ size 等价性：原现场是 `size = kSceneDataBytes` 而非 VK_WHOLE_SIZE，而 emit 的
		// buffer 重载刻意不留 size 参数（接口注释给了理由）。等价性的**出处** =
		// `kdx/scene/scene_data.cppm` 的 `info.size = kSceneDataBytes`（SceneDataService::ensure）——scene data buffer 创建时 `info.size = kSceneDataBytes`，
		// 即 buffer 恰好等于该长度 ⟹ 两者逐字节等价。若哪天 buffer 变大，WHOLE_SIZE 只会
		// **更宽**（过度同步，不是漏同步）。
		sync.emit(cmd, RgSyncEdgeId::cullScenePriorToCopy, sceneBuffer.buffer);

		VkBufferCopy region{0, 0, static_cast<VkDeviceSize>(kSceneDataBytes)};
		::vkCmdCopyBuffer(*cmd, *sceneStaging, sceneBuffer.buffer, 1, &region);
		sync.emit(cmd, RgSyncEdgeId::cullSceneCopyToReads, sceneBuffer.buffer);  // size 同上
	}
	else {
		// 🔴 走到这里 = **已经是 bug**，不是可容忍的降级：cull dispatch 要从 scene data @128
		// 读对象矩阵表，buffer 还不存在 ⟹ 那一读本来就在读垃圾。此前这个分支**静默跳过**
		// 拷贝与两条边，把 bug 一起吞了。
		// 批次 B1b 之后它还多一重坏：帧末同步对账会报「`cull` 门开着却发了 0 次」，而那条
		// 读数**是真的**（确实没发）——但它指不出根因。所以这里先出声，两条读数一起看才成立：
		// 本条说"为什么没发"，帧末那条说"没发这件事本身违了什么约"。**不要**为了消掉帧末
		// 那条而给这两条边另挂一道门——门位口径会变成「scene buffer 就绪没」，那是把 bug
		// 重新藏进护栏里（条件边的正确形态见 `docs/compute_调研.md` §7.5 第 1 条）。
		if (auto logger = KDXLogger::getInstance())
			logger->error("GpuCull: scene data buffer 未就绪（ensure 未跑），"
						  "本帧 cull 的 scene data 拷贝与两条同步边一并跳过");
	}

	// 序列 staging 拷贝（CPU 基值 → device 序列；compute 随后只覆盖 meshCmdX +
	// count——args 不经 GPU，BIT-IDENTICAL 契约）。staging 的 host 写由上方 ① heap
	// 边（eHost→eAllGraphics 含 eTransferRead）覆盖
	VkBufferCopy seqUp{0, 0, static_cast<VkDeviceSize>(nCandidates) * sizeof(CullSequence)};
	::vkCmdCopyBuffer(*cmd, *seqStaging[slot], *sequenceBuffer, 1, &seqUp);
	sync.emit(cmd, RgSyncEdgeId::cullSeqUploadToCreate, *sequenceBuffer);

	// heap 绑定（必须在任何描述符引用前——坑 9：与 descriptor set 状态互斥）
	vk::DeviceAddressRangeEXT heapRange{};
	heapRange.address = resources.getDescriptorHeap().getGpuAddress();
	heapRange.size = resources.getDescriptorHeap().getHeapSize();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(
		heapRange, resources.getReservedRangeOffset(), resources.getReservedRangeSize()));
	vk::DeviceAddressRangeEXT samplerRange{};
	samplerRange.address = resources.getSamplerHeap().getGpuAddress();
	samplerRange.size = resources.getSamplerHeap().getHeapSize();
	cmd.bindSamplerHeapEXT(vk::BindHeapInfoEXT(
		samplerRange, 0, resources.getSamplerReservedRangeSize()));

	// dispatch（64 线程/group；push constant = CullFrameInput 100B ≤ maxPushDataSize）
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*cullShader};
	cmd.bindShadersEXT(stages, handles);
	const auto* pushBytes = reinterpret_cast<const std::byte*>(&input);
	cmd.pushDataEXT(vk::PushDataInfoEXT(
		0, vk::HostAddressRangeConstEXT(pushBytes, sizeof(CullFrameInput))));
	cmd.dispatch((nCandidates + 63) / 64, 1, 1);

	// 静态 DGC 路：per-entry 流扇出（门控 = 构造期是否建流，NV/重放路零开销）
	if (nEntryStreams > 0)
		recordFanoutDispatch(cmd, sync);

	// 输出 buffer：Compute 写 → Transfer 读（序列 + count）。两条 masks 逐位相同、资源不同，
	// 刻意分成两条边而不是 expected=2 的一条：漏发时消息直接点名是哪个资源
	// （先例 = izb_head_create_to_prime / izb_nodes_create_to_prime）。
	sync.emit(cmd, RgSyncEdgeId::cullSeqWriteToReadback, *sequenceBuffer);
	sync.emit(cmd, RgSyncEdgeId::cullCountWriteToReadback, *countBuffer);

	// 读回拷贝（count 区 + 序列区 → readback[slot]）
	const VkDeviceSize seqBytes = static_cast<VkDeviceSize>(nCandidates) * sizeof(CullSequence);
	VkBufferCopy countCopy{0, 0, kCullCountBytes};
	VkBufferCopy seqCopy{0, kCullCountBytes, seqBytes};
	::vkCmdCopyBuffer(*cmd, *countBuffer, *readback[slot], 1, &countCopy);
	::vkCmdCopyBuffer(*cmd, *sequenceBuffer, *readback[slot], 1, &seqCopy);

	// Transfer 写 → Host 读（CPU 在 submit + fence wait 后读 readback[slot]）。无句柄重载：
	// host 侧读的是 map 出来的主机内存，原现场也是 MemoryBarrier2 而非 buffer 档。
	sync.emit(cmd, RgSyncEdgeId::cullReadbackToHost);
}

// recordFanoutDispatch 定义（接口注释见 gpu_cull.cppm 私有段）。流写完后由主 CB
// DGC preprocess 消费——同队列提交序 + 同帧 fence 执行依赖，与 NV 路序列消费同款
// 前提，帧内无跨在途帧读写。grid.y = entryCount；写全 (i,j) 行（孔洞 = x=0），
// 无脏行残留（spike §3.3）。
void GpuCull::recordFanoutDispatch(vk::raii::CommandBuffer& cmd, OffGraphSync& sync) {
	// 序列：compute 写（cull dispatch）→ 本 dispatch 既读又写同一 buffer（dst 给
	// ShaderRead|ShaderWrite = WAW 与 WAR 一并挡住）。挂**子门** cullFanout：本函数只在
	// nEntryStreams>0 时被调，挂父门会让"没建流的 cull 档"帧末假阳性。
	sync.emit(cmd, RgSyncEdgeId::cullSeqFanoutChain, *sequenceBuffer);

	std::array<vk::ShaderStageFlagBits, 1> fanStages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> fanHandles = {*fanoutShader};
	cmd.bindShadersEXT(fanStages, fanHandles);
	// 🔴 指定初始化器不是风格选择：位置聚合初始化与字段名**无关**，改 shader 里的字段名/换序
	// 都不会红（实测：上一刀换生成物后 `just build` 退出码仍是 0）。C++20 还要求指定初始化
	// 按声明序书写 ⟹ 同类型字段换序也红。两个洞一起堵 = "写错名要编译期知道"的承重墙。
	const FanoutPush fanPush{.sequenceCount = nCandidates};  // 契约 = stream_fanout.comp.slang FanoutPush（生成物，见文件头 import）
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(
		reinterpret_cast<const std::byte*>(&fanPush), sizeof(fanPush))));
	cmd.dispatch((nCandidates + 63) / 64, nEntryStreams, 1);
}

uint32_t GpuCull::readCullResult(uint32_t slot) {
	// 回读失效（债-225）：GPU_TO_CPU 不保证 host coherent；本函数就是真正读它的地方。
	(void)readback[slot].invalidate();
	readbackSeqPtr[slot] = static_cast<const std::byte*>(readbackMapped[slot]) + kCullCountBytes;
	// 可见数由 meshCmdX 位统计（count 区的 reserved 保留未用——旧 visible atomicAdd
	// 无人清零已删，2026-09-15）
	const auto* rows = reinterpret_cast<const CullSequence*>(readbackSeqPtr[slot]);
	uint32_t visible = 0;
	for (uint32_t i = 0; i < nCandidates; ++i) {
		const bool seen = rows[i].meshCmdX != 0;
		visibleFlags[i] = seen;
		visible += seen;
	}
	lastVisible = visible;
	return lastVisible;
}

}  // namespace Knodax
