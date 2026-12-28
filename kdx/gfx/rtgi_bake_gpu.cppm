module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags）
#include <glm/glm.hpp>      // glm::vec3 / normalize（天空表 SH 与可见性载荷）
#include <fmt/format.h>
export module rtgi_bake:gpu;

import rtgi_bake;  // 分区 impl——clang 不给隐式 import 主接口
// SkyTableData 的声明现在主接口（跨模块复用 + 断环 → 声明处注释），本分区经上一行拿到它。
import rtgi_probe_grid_types_generated;  // RtgiProbeGridInstance / RtgiProbeGridMask
import lights_types_generated;           // GpuLight（命中面灯数组元素契约）
import scene_forward_types_generated;    // SceneHeaderBlock（lightCount 头）
import env_sh;                            // shBasis（天空亮格 SH 贡献的唯一基函数）
import kdxstd;
import kdxvk;
import vkerror;
import VmaRaii;
import vulkan_utils;  // allocBufferWithDirection / BufferDirection（三档内存方向的单源）
import vk_resources;
import vk_device;   // DeviceContext（probeLinearFilter）
import kdxlogger;   // 能力读数不可过滤时的 WARN

namespace Knodax {

/**
 * 烘焙 buffer 的内存方向——别名到 `vulkan_utils::BufferDirection`（同一套三档此前在 5 个模块
 * 各写一份，本文件是其中之一；方向写反的症状"读回全 0 或全脏而分配本身成功"的实录见
 * `allocBufferWithDirection` 的头注释）。枚举值同名 ⟹ 调用点不改。
 */
export using BakeBufferMemory = BufferDirection;

/**
 * `VkRayFlagsKHR` 的 NONE 位——权威位图与"Vulkan 头不声明这个枚举"的实录 →
 * `rtgi_probe_impl` 的 `kProbeRayFlagsNone` 注释（唯一一份，此处引用同一个值，不重述）。
 *
 * 为什么住 `:gpu` 而不是某个使用者的匿名 namespace：两个消费者（基准烘焙 `:impl` 与多弹射
 * 修正 `:field`）要**同一个值**；各写一份 `0u` = 第二个真相源，改（或误解）一处不报错。
 */
export inline constexpr uint32_t kGridRayFlagsNone = 0u;

/**
 * 分配一块烘焙 buffer。三件纪律（pAllocInfo 必传 / 内存方向区分 / 映射指针当场校验）现在只有
 * 一份实现：`vulkan_utils::allocBufferWithDirection`。本函数保留为薄包装的理由是**不动已验收的
 * 接口面**（调用点与 `BakeBufferMemory` 名字都在原地），台账名与 `sub` 前缀（"rtgi: 网格烘焙"，
 * 进错误消息）留在本地。
 */
export std::expected<VmaBuffer, Error> makeBakeBuffer(const vk::raii::Device& device,
	Resources& resources, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
	BakeBufferMemory memory, const char* name) {
	return allocBufferWithDirection(device, resources.getAllocator(), bytes, usage, memory, name,
		"rtgi: 网格烘焙");
}

/** 一档的 cells 记录字节数（探针数 × sizeof(RtgiProbeGridCell)——尺寸来自生成物不抄数）。 */
export inline vk::DeviceSize gridCellBytes(uint32_t probeCount) {
	return sizeof(RtgiProbeGridCell) * static_cast<vk::DeviceSize>(probeCount);
}

/** 平面暂存字节数（9 × 探针数 × 4 通道 × float32）。 */
export inline vk::DeviceSize gridPlaneBytes(uint32_t probeCount) {
	return static_cast<vk::DeviceSize>(kGridPlaneCount) * probeCount * 4u * sizeof(float);
}

/** host-mapped buffer 前 `bytes` 字节清零并 flush（atomic 累加型 buffer 的创建期归零）。 */
export void zeroMapped(VmaBuffer& buf, vk::DeviceSize bytes) {
	std::memset(buf.getMappedData(), 0, static_cast<size_t>(bytes));
	vmaFlushAllocation(buf.allocatorBlock->handle, buf.allocation, 0, bytes);
}

/**
 * 往 descriptor heap 的某槽写一条描述符（AS 与 storage buffer 同路；AS 走 pAddressRange、
 * 256 对齐红线与 VVL 实录 → rtgi_probe_impl::writeHeapDesc，出处在那边，不重述）。
 * @parallel_group rtgi_surface_mirror —— 与 `rtgi_surface_bake_gpu.cppm::writeSurfaceBakeDesc`
 * 刻意平行（同一段堆槽写入 plumbing；重复的是 plumbing，不是事实）。
 */
export std::expected<void, Error> writeBakeDesc(Resources& resources, const vk::raii::Device& dev,
	uint32_t slot, vk::DescriptorType type, uint64_t addr, uint64_t size) {
	const vk::DeviceAddressRangeEXT range{addr, size};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = type;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		return std::unexpected(std::move(slotAddr).error());
	vk::HostAddressRangeEXT dst{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()};
	dev.writeResourceDescriptorsEXT(
		std::array<vk::ResourceDescriptorInfoEXT, 1>{desc},
		std::array<vk::HostAddressRangeEXT, 1>{dst});
	return {};
}

/** 单条 sync2 memory barrier（同探针 emitBarrier）。 */
export void emitGridBarrier(vk::raii::CommandBuffer& cmd, vk::PipelineStageFlags2 srcStage,
	vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
	vk::MemoryBarrier2 barrier{};
	barrier.srcStageMask = srcStage;
	barrier.srcAccessMask = srcAccess;
	barrier.dstStageMask = dstStage;
	barrier.dstAccessMask = dstAccess;
	vk::DependencyInfo dep{};
	dep.setMemoryBarriers(barrier);
	cmd.pipelineBarrier2(dep);
}

/**
 * 9 枚 3D 纹理的批量布局转移（UNDEFINED→TRANSFER_DST 与 TRANSFER_DST→READ_ONLY 两段共用）。
 * @param images 裸句柄数组（VmaImage 解引用所得；本函数不接管所有权）
 */
export void emitImageLayoutBarrier(vk::raii::CommandBuffer& cmd, const std::vector<VkImage>& images,
	vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess, vk::ImageLayout oldLayout,
	vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess, vk::ImageLayout newLayout) {
	std::vector<vk::ImageMemoryBarrier2> bars(images.size());
	for (size_t i = 0; i < images.size(); ++i) {
		vk::ImageMemoryBarrier2& b = bars[i];
		b.srcStageMask = srcStage;
		b.srcAccessMask = srcAccess;
		b.dstStageMask = dstStage;
		b.dstAccessMask = dstAccess;
		b.oldLayout = oldLayout;
		b.newLayout = newLayout;
		b.image = images[i];
		b.subresourceRange = vk::ImageSubresourceRange{
			vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	}
	vk::DependencyInfo dep{};
	dep.setImageMemoryBarriers(bars);
	cmd.pipelineBarrier2(dep);
}


/** 一档烘焙需要的全部 buffer 字节数（`prepare` 只换算尺寸，分配形态住本分区）。 */
export struct BakeBufferSizes {
    vk::DeviceSize rayBytes = 0;
    vk::DeviceSize colorBytes = 0;
    vk::DeviceSize skyBaseBytes = 0;
    vk::DeviceSize skyUnoccBytes = 0;
    vk::DeviceSize skyCellBytes = 0;
    /**
     * B-only 天空细面表（天空亮格划分）。**0 = 不分配**（门关，见 `allocateBakeBuffers`
     * 里那条零字节跳过）——门关必须连 buffer 都不多，否则「门关 = 零新分配」这条构造性保证
     * 就不成立了。
     */
    vk::DeviceSize skyCellNoSunBytes = 0;
    vk::DeviceSize cellBytes = 0;
    /**
     * W-C2b：上一轮场的 cell 缓冲（修正段读源 `g_fieldPrev`）。恒 = cellBytes（不是门控的）：
     * `g_fieldPrev` 是 SPIR-V 里**静态使用**的 binding，轮数 0 时 shader 不读它，但描述符必须
     * 合法（VUID 不认运行期分支）⟹ 无「门关就不分配」这个选项（与 B-only 天空表不同：那是同一个
     * binding 换绑目标，这是新 binding）。
     */
    vk::DeviceSize fieldPrevBytes = 0;
    vk::DeviceSize planeBytes = 0;
    vk::DeviceSize hitBytes = 0;
    vk::DeviceSize instanceBytes = 0;  ///< M1：实例几何表（16B × 实例数）
    vk::DeviceSize maskBytes = 0;      ///< M1b：逐实例 MASK 判定输入（16B × 实例数）
    vk::DeviceSize maskStatBytes = 0;  ///< M1b 对拍：逐实例判定/拒绝记账（8B × 实例数）
    vk::DeviceSize uvBytes = 0;        ///< M1a：逐射线 UV 通路记录（16B × 射线数）
    /**
     * 命中面着色的灯数组（P2-I I1：运行期数量 storage buffer，绑定 binding 24 的
     * `StructuredBuffer<GpuLight>`；内容来自 `RtgiBakeInput::lights` 的值快照）。
     */
    vk::DeviceSize lightBytes = 0;
    /** 命中面灯头 UBO 快照（`SceneHeaderBlock`，binding 22；仅 lightCount 有值）。 */
    vk::DeviceSize lightHeaderBytes = 0;
    /** 命中面直接光跳过门等的 `RtgiParamsBlock` 零快照（binding 35；离线烘焙恒 reservedGi0=0）。 */
    vk::DeviceSize rtgiParamsBytes = 0;
    /** A3c 收尾：命中面湿面调制参数快照（`RtgiProbeGridWet`，binding 17，单元素）。 */
    vk::DeviceSize wetBytes = 0;
};

/** 一档烘焙的全部 buffer（顺序 = 声明序；`prepare` 逐个接管进 Impl）。 */
export struct BakeBuffers {
    VmaBuffer rays, colors, skyBase, skyUnocc, skyCells, cells, planes, surface;
    VmaBuffer instances, masks, uv;
    /** W-C2b：上一轮场（修正段读源；每轮由 cells 拷入，见 `RtgiBake::Impl::bakeFieldRound`）。 */
    VmaBuffer fieldPrev;
    VmaBuffer maskStat;  ///< M1b 对拍记账（GPU 写、CPU 读）
    VmaBuffer lights;    ///< 命中面着色的灯数组（host 写、shader 读；运行期容量 GpuLight[]）
    VmaBuffer lightHeader;  ///< SceneHeaderBlock 快照（lightCount 头，binding 22）
    VmaBuffer rtgiParams;   ///< RtgiParamsBlock 零快照（binding 35；离线烘焙恒 reservedGi0=0）
    VmaBuffer wet;       ///< 命中面湿面调制参数快照（RtgiProbeGridWet，单元素，binding 17）
    VmaBuffer stagingA, stagingB, stagingSurface, counter, hit, stagingHits, stagingUV;
    /**
     * B-only 天空细面表（动态 GI 开**且**确有集中亮源时才分配；其余情况 = 默认构造的空
     * buffer，`getDeviceAddress()` 不被读）。与 `skyCells` 同规格同长度，只差通量最大那格的
     * meanRGB 被零掉——见 `RtgiTraceSlots::skyCellsNoSun`。
     */
    VmaBuffer skyCellsNoSun;
};

/**
 * 非表驱动尾段的分配（从 allocateBakeBuffers 拆出控复杂度——拆的理由同
 * `allocateBakeLightBuffers`：每个 buffer 的**内存方向**是一份独立规格，表驱动那三张表装不下
 * 「同一个表里 usage 不同」与「门控有无」两类块）：
 *  · W-C2b 上一轮场（恒分配；GpuOnly + TransferDst，每轮从 cells 拷入、shader 只读 →
 *    `BakeBufferSizes::fieldPrevBytes`）；
 *  · B-only 天空表（`skyCellNoSunBytes == 0` = 不分配，门关零新分配）。
 */
std::expected<void, Error> allocateBakeExtraBuffers(BakeBuffers& out, const BakeBufferSizes& s,
    const std::function<std::expected<void, Error>(VmaBuffer&, vk::DeviceSize,
        vk::BufferUsageFlags, BakeBufferMemory, const char*)>& alloc) {
    const auto storage = vk::BufferUsageFlagBits::eStorageBuffer
        | vk::BufferUsageFlagBits::eShaderDeviceAddress;
    // W-C2b：上一轮场（GpuOnly + TransferDst：每轮从 cells 拷入；shader 只读）。
    if (auto r = alloc(out.fieldPrev, s.fieldPrevBytes,
            storage | vk::BufferUsageFlagBits::eTransferDst, BakeBufferMemory::GpuOnly,
            "rtgi.bake/fieldprev"); !r)
        return r;
    // B-only 天空表：**零字节 = 不分配**（门关必须连 buffer 都不多，见 BakeBufferSizes 那条注释）。
    // 分配失败与其余 host buffer 同一条路（已分配的随返回值析构，不留半初始化）。
    if (s.skyCellNoSunBytes > 0)
        if (auto r = alloc(out.skyCellsNoSun, s.skyCellNoSunBytes, storage,
                BakeBufferMemory::HostWriteToGpu, "rtgi.bake/skycells_nosun"); !r)
            return r;
    return {};
}

/** 灯数组 storage buffer + 灯头 UBO 的分配（从 allocateBakeBuffers 拆出控复杂度）。 */
std::expected<void, Error> allocateBakeLightBuffers(BakeBuffers& out,
    const BakeBufferSizes& s,
    const std::function<std::expected<void, Error>(VmaBuffer&, vk::DeviceSize,
        vk::BufferUsageFlags, BakeBufferMemory, const char*)>& alloc) {
    const auto storage = vk::BufferUsageFlagBits::eStorageBuffer
        | vk::BufferUsageFlagBits::eShaderDeviceAddress;
    const auto uniform = vk::BufferUsageFlagBits::eUniformBuffer
        | vk::BufferUsageFlagBits::eShaderDeviceAddress;
    if (auto r = alloc(out.lights, s.lightBytes, storage,
            BakeBufferMemory::HostWriteToGpu, "rtgi.bake/lights"); !r)
        return r;
    if (auto r = alloc(out.lightHeader, s.lightHeaderBytes, uniform,
            BakeBufferMemory::HostWriteToGpu, "rtgi.bake/lightheader"); !r)
        return r;
    return alloc(out.rtgiParams, s.rtgiParamsBytes, uniform,
        BakeBufferMemory::HostWriteToGpu, "rtgi.bake/rtgiparams");
}

/**
 * 按尺寸表分配全部烘焙 buffer（内存方向逐条见下面三张规格表：`hostSpecs` = HostWriteToGpu、
 * `gpuSpecs` = GpuOnly、`hostReadSpecs` = GpuWriteToHost；三档各自的 VMA 组合见 `BakeBufferMemory`）。
 * @param dev raii device @param resources 资源层（VMA + 归因名）
 * @param s 字节数
 * @return 分配结果；任一失败 = 已分配的那几块随返回值析构（不留半初始化）
 */
export std::expected<BakeBuffers, Error> allocateBakeBuffers(const vk::raii::Device& dev,
    Resources& resources, const BakeBufferSizes& s) {
    constexpr auto storage = vk::BufferUsageFlagBits::eStorageBuffer
        | vk::BufferUsageFlagBits::eShaderDeviceAddress;
    BakeBuffers out;
    const auto alloc = [&](VmaBuffer& dst, vk::DeviceSize bytes, vk::BufferUsageFlags usage,
                           BakeBufferMemory mem, const char* name) -> std::expected<void, Error> {
        auto made = makeBakeBuffer(dev, resources, bytes, usage, mem, name);
        if (!made)
            return std::unexpected(Error{ErrorCode::VulkanError,
                fmt::format("rtgi: {} buffer 分配失败（{} 字节）", name, bytes)});
        dst = std::move(*made);
        return {};
    };
    struct Spec { VmaBuffer* dst; vk::DeviceSize bytes; const char* name;
        vk::BufferUsageFlags extra = {}; };
    const Spec hostSpecs[] = {
        {&out.rays, s.rayBytes, "rtgi.bake/rays"},
        {&out.colors, s.colorBytes, "rtgi.bake/colors"},
        {&out.skyBase, s.skyBaseBytes, "rtgi.bake/skybase"},
        {&out.skyUnocc, s.skyUnoccBytes, "rtgi.bake/skyunocc"},
        {&out.skyCells, s.skyCellBytes, "rtgi.bake/skycells"},
        {&out.instances, s.instanceBytes, "rtgi.bake/instances"},
        {&out.masks, s.maskBytes, "rtgi.bake/masks"},
        {&out.wet, s.wetBytes, "rtgi.bake/wet"},
    };
    for (const auto& spec : hostSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes, storage, BakeBufferMemory::HostWriteToGpu,
                spec.name); !r)
            return std::unexpected(std::move(r).error());
    if (auto r = allocateBakeLightBuffers(out, s, alloc); !r)
        return std::unexpected(std::move(r).error());
    const Spec gpuSpecs[] = {
        // 方案 A：cells 额外带 TransferDst —— 自发光并入 F0 后、修正轮前经 vkCmdUpdateBuffer
        // 把 F0^new 回传 GPU（轮数 0 / 无自发光时仍不录任何额外命令/工作）。
        {&out.cells, s.cellBytes, "rtgi.bake/cells",
            vk::BufferUsageFlagBits::eTransferDst},
        // W-C3a：planes 额外带 TransferDst —— 轮数 > 0 时最终场经 vkCmdUpdateBuffer 覆写
        // （usage 位只是分配规格；iterations == 0 不录任何额外命令/工作）。
        {&out.planes, s.planeBytes, "rtgi.bake/planes",
            vk::BufferUsageFlagBits::eTransferDst},
        {&out.surface, s.cellBytes, "rtgi.bake/cellsurface"},
        {&out.hit, s.hitBytes, "rtgi.bake/hits"},
        {&out.uv, s.uvBytes, "rtgi.bake/uvdebug"},
    };
    for (const auto& spec : gpuSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes,
                storage | vk::BufferUsageFlagBits::eTransferSrc | spec.extra,
                BakeBufferMemory::GpuOnly, spec.name); !r)
            return std::unexpected(std::move(r).error());
    // W-C2b：非表驱动的尾段（上一轮场恒分配 + B-only 天空表门控），拆出理由见 helper 注释。
    if (auto r = allocateBakeExtraBuffers(out, s, alloc); !r)
        return std::unexpected(std::move(r).error());
    const Spec hostReadSpecs[] = {
        {&out.stagingA, s.cellBytes, "rtgi.bake/stagingA"},
        {&out.stagingB, s.cellBytes, "rtgi.bake/stagingB"},
        {&out.stagingSurface, s.cellBytes, "rtgi.bake/stagingSurface"},
        {&out.stagingHits, s.hitBytes, "rtgi.bake/stagingHits"},
        {&out.stagingUV, s.uvBytes, "rtgi.bake/stagingUV"},
    };
    for (const auto& spec : hostReadSpecs)
        if (auto r = alloc(*spec.dst, spec.bytes,
                vk::BufferUsageFlagBits::eTransferDst
                    | vk::BufferUsageFlagBits::eShaderDeviceAddress,
                BakeBufferMemory::GpuWriteToHost, spec.name); !r)
            return std::unexpected(std::move(r).error());
    // 🔴 计数器**不能**跟 staging 同档：它是 shader 侧 InterlockedAdd 的写入目标，必须带
    // `eStorageBuffer`（VUID-VkResourceDescriptorInfoEXT-type-11462；实测漏了它门开冒烟报
    // "has no buffer(s) associated that are valid"，而门关/单测全绿——这条路径此前没被
    // gates 覆盖）。内存方向仍是 GPU_TO_CPU + 常驻映射（CPU 直读）。
    if (auto r = alloc(out.counter, 4u * sizeof(uint32_t),
            storage, BakeBufferMemory::GpuWriteToHost, "rtgi.bake/counter"); !r)
        return std::unexpected(std::move(r).error());
    // M1b 对拍记账：同 counter 的理由（InterlockedAdd 目标必须有 eStorageBuffer）。
    if (auto r = alloc(out.maskStat, s.maskStatBytes,
            storage, BakeBufferMemory::GpuWriteToHost, "rtgi.bake/maskstats"); !r)
        return std::unexpected(std::move(r).error());
    return out;
}

/**
 * 一档烘焙最后一块的只读回读录制：把 total cells / 仅命中面 cells / 命中事实 / UV 通路
 * 分别拷到 host-visible staging，并做 transfer→host 读屏障。
 * 抽到 `:gpu` = 纯 staging plumbing（同 uploadGridPlanes/uploadSkyTable 一类），
 * 不把 bakeOnce 的行数顶过 500。
 * @param cmd 正在录制的命令缓冲（调用方已录完 dispatch 与 compute→transfer 屏障）
 * @param cells total cells 源 @param staging total 读回目标
 * @param surface 仅命中面 cells 源 @param stagingSurface 仅命中面读回目标
 * @param hit 命中事实源 @param stagingHits 命中事实读回目标
 * @param uv UV 通路源 @param stagingUV UV 通路读回目标
 * @param cellBytes/hitBytes/uvBytes 各缓冲字节数（与分配同一尺寸）
 */
export void recordGridReadbackCopies(vk::raii::CommandBuffer& cmd,
	VmaBuffer& cells, VmaBuffer& staging, VmaBuffer& surface, VmaBuffer& stagingSurface,
	VmaBuffer& hit, VmaBuffer& stagingHits, VmaBuffer& uv, VmaBuffer& stagingUV,
	vk::DeviceSize cellBytes, vk::DeviceSize hitBytes, vk::DeviceSize uvBytes) {
	const auto copy = [&](VmaBuffer& src, VmaBuffer& dst, vk::DeviceSize bytes) {
		VkBufferCopy region{0, 0, static_cast<VkDeviceSize>(bytes)};
		::vkCmdCopyBuffer(*cmd, *src, *dst, 1, &region);
	};
	copy(cells, staging, cellBytes);
	copy(surface, stagingSurface, cellBytes);
	copy(hit, stagingHits, hitBytes);
	copy(uv, stagingUV, uvBytes);
	emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
		vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eHost,
		vk::AccessFlagBits2::eHostRead);
}

/**
 * W-C3a：把最终累加场打包后的平面 texel 字节（或方案 A 并入自发光后的 F0 cells）经分块
 * `vkCmdUpdateBuffer` 写进目标 GPU buffer（每块 ≤ 65536 字节、偏移 4B 对齐）。
 *
 * 为什么分块更新而不是新建 host staging VmaBuffer：零额外分配，且只在轮数 > 0 / 并入
 * 自发光路径录这条 CB（默认路径不调本函数）。
 * 同步：前序基准高档 compute 写（planes/cells）→ 本 CB 开头 compute→transfer write 屏障
 * （WAW 排序）；写完的字节由后续 `copyPlanesToImages` 的 transfer write→transfer read 屏障
 * 接住。`finishWithComputeRead=true` 用于写回 `cellsBuffer`（修正轮第 1 轮从 cells 拷进
 * fieldPrev 再 dispatch）：CB 尾部补一条 transfer write→transfer/compute read 屏障。
 * @param device 设备层（队列/命令池/提交）
 * @param dst 目标 buffer（usage 必须含 TransferDst）
 * @param planes 写入的 float 数组（长度必须使字节数 = bytes）
 * @param bytes 目标字节数（planes = 9 × 探针数 × 16B；cells = 探针数 × 108B）
 * @param finishWithComputeRead true = 尾部补 transfer write→compute/transfer read 屏障
 * @return 成功 = 已提交并 waitIdle；Error = 形状不符或提交失败
 */
export std::expected<void, Error> uploadGridPlanes(DeviceContext& device, VmaBuffer& dst,
    const std::vector<float>& planes, vk::DeviceSize bytes,
    bool finishWithComputeRead = false) {
    if (bytes == 0 || bytes % 4u != 0
        || planes.size() * sizeof(float) != static_cast<size_t>(bytes))
        return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
            "rtgi: 网格缓冲上传字节数不符（planes={} floats → {}B，期望 {}B）",
            planes.size(), planes.size() * sizeof(float), bytes)});
    auto& dev = device.getDevice();
    auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
        *device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
    vk::raii::CommandBuffer cmd(std::move(allocated[0]));
    cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    // 前序基准高档 dispatch 的 compute 写（g_planes / g_grid）→ 本段 transfer 写（WAW 显式排序）。
    emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
        vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
        vk::AccessFlagBits2::eTransferWrite);
    constexpr vk::DeviceSize kUpdateChunkBytes = 65536u;
    const auto* srcBytes = reinterpret_cast<const char*>(planes.data());
    for (vk::DeviceSize offset = 0; offset < bytes; offset += kUpdateChunkBytes) {
        const vk::DeviceSize chunk = std::min(kUpdateChunkBytes, bytes - offset);
        ::vkCmdUpdateBuffer(*cmd, *dst, offset, chunk, srcBytes + offset);
    }
    if (finishWithComputeRead)
        emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eTransfer,
            vk::AccessFlagBits2::eTransferWrite,
            vk::PipelineStageFlagBits2::eTransfer | vk::PipelineStageFlagBits2::eComputeShader,
            vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eShaderRead);
    cmd.end();
    return submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "rtgi",
        "grid-buffer-upload");
}

/**
 * 决定 E 的能力读数：RGBA32F 是否支持**线性过滤**（消费侧三线性采样前提）。 * 不可过滤 = 网格仍落盘（判据照旧），但 light.frag 不消费（`grid.x = 0`），否则用 linear
 * sampler 采 32F 是 invalid usage。现查现报，不猜、不写死（vulkaninfo 不列 per-format 属性）。
 * @param device 设备层 @return true = 可消费
 */
export bool probeLinearFilter(DeviceContext& device) {
    const auto props = device.getPhysicalDevice().getFormatProperties(vk::Format::eR32G32B32A32Sfloat);
    const bool filterLinear
        = (props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear)
        != vk::FormatFeatureFlags{};
    if (!filterLinear)
        if (auto* logger = KDXLogger::getInstance(); logger)
            logger->warn("rtgi: RGBA32F 不支持 SAMPLED_IMAGE_FILTER_LINEAR——网格烘焙照常落盘，"
                "但渲染器侧 GI 消费被关闭（grid.x=0）");
    return filterLinear;
}

/**
 * 天空表三块（基面 / 细面 / 未遮挡 SH）写进 host-mapped buffer 并 flush。
 * 从 `prepare` 抽出 = 代码行红线（纯数据搬运，与 GPU 资源装配不是同一件事）。
 */
export void uploadSkyTable(VmaBuffer& base, VmaBuffer& cells, VmaBuffer& unocc,
	vk::DeviceSize baseBytes, vk::DeviceSize cellBytes, vk::DeviceSize unoccBytes,
	const SkyTableData& data, const SkyNeePartition& /*skyNee*/) {
	const auto write = [](VmaBuffer& dst, const auto& src, vk::DeviceSize bytes) {
		std::memcpy(dst.getMappedData(), src.data(), static_cast<size_t>(bytes));
		vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
	};
	write(base, data.base, baseBytes);
	write(cells, data.cells, cellBytes);
	// 未遮挡天空 = **天空表自己的** SH9 投影（逐格 meanRGB × 立体角 × Y_l(格重心)），
	// 尾部逐格附 (方向, 权重RGB = meanRGB × 立体角)。烘焙探针对每格追一根确定性可见性
	// 射线：被挡则减该格贡献。全封闭室 = 全部被挡 ⟹ 精确相消为 0；全开 = 精确等于表天空 SH。
	const uint32_t cellCount = static_cast<uint32_t>(data.cells.size());
	std::vector<RtgiProbeGridPlaneTexel> unoccData(
		static_cast<size_t>(kGridPlaneCount) + kGridSkyVisPayloadPerCell * cellCount);
	for (uint32_t l = 0; l < kGridPlaneCount; ++l)
		unoccData[l] = RtgiProbeGridPlaneTexel{};
	for (uint32_t c = 0; c < cellCount; ++c) {
		const RtgiSkyCell& sc = data.cells[c];
		const glm::vec3 mean{sc.meanR, sc.meanG, sc.meanB};
		const glm::vec3 dir = glm::normalize(skyCellCentroid(sc));
		const float omega = c < data.cellSolid.size() ? data.cellSolid[c] : 0.0f;
		const auto basis = shBasis(dir);
		for (uint32_t l = 0; l < kGridPlaneCount; ++l) {
			const float w = omega * basis[l];
			unoccData[l].r += mean.x * w;
			unoccData[l].g += mean.y * w;
			unoccData[l].b += mean.z * w;
		}
		const size_t infoIdx = kGridPlaneCount + kGridSkyVisPayloadPerCell * c;
		unoccData[infoIdx] = RtgiProbeGridPlaneTexel{
			.r = dir.x, .g = dir.y, .b = dir.z, .a = 0.0f};
		unoccData[infoIdx + 1u] = RtgiProbeGridPlaneTexel{
			.r = mean.x * omega, .g = mean.y * omega, .b = mean.z * omega, .a = 0.0f};
	}
	std::memcpy(unocc.getMappedData(), unoccData.data(), static_cast<size_t>(unoccBytes));
	vmaFlushAllocation(unocc.allocatorBlock->handle, unocc.allocation, 0, unoccBytes);
}

/**
 * B-only 天空细面表写进 host-mapped buffer 并 flush（动态 GI 开且确有集中亮源时才有
 * 这张 buffer）。与 `uploadSkyTable` **分开**而不是给它加一个「可选第二目标」参数：那张表在门关时
 * **根本不分配**，参数化会把「门关零分配」这条判据从「少一次 alloc」降级成「多传一个 0 字节」——
 * 后者在代码里读起来与前者一模一样，却把构造性保证换成了一个没人核对的约定。
 * @param dst 目标 buffer（`allocateBakeBuffers` 分配的那块）
 * @param cells `makeSkyCellsNoSun` 的产物（长度必须 = `bytes / sizeof(RtgiSkyCell)`）
 */
export void uploadSkyCellsNoSun(VmaBuffer& dst, const std::vector<RtgiSkyCell>& cells,
	vk::DeviceSize bytes) {
	std::memcpy(dst.getMappedData(), cells.data(), static_cast<size_t>(bytes));
	vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
}

/**
 * 天空亮格划分的 B-only 天空表：领 Runtime 段堆槽 + 写 storage buffer 描述符。
 * **只装槽不上传**（上传在 `uploadBakeInputs` 里，与其余五块 buffer 同一处）——两件事分开的判据 =
 * 装槽失败要**回退整个 prepare**（返回 Error），上传失败无从失败（host-mapped memcpy）。
 *
 * ## 为什么住 `:gpu`（而不是 `:impl` 的 prepare 里）
 *
 * 本分区已有 `writeBakeDesc` + `allocSlot` 这两块砖，而 `prepare` 实测 110/120 代码行贴线——把
 * 一段**门控的**装配（门关整段不进）留在 prepare 里，等于让同一个函数同时描述「出厂那张天空表怎么
 * 装」与「门开时第二张表怎么装」，后者的失效形态（亮格选错 / 副本没零掉 / 槽没写）与前者的不同轴。
 *
 * ⚠ 它**不在** `prepare` 那份 `slotSpecs` 表里（那张表是本模块堆槽的真相源，但它是固定 21 项的
 * `std::array`，逐项无条件分配）。门控的那枚只能单独走这条路，理由见 `BakeBufferSizes::
 * skyCellNoSunBytes` 那条「0 = 不分配」。
 * @param noSunBuffer `allocateBakeBuffers` 里那块 B-only buffer（门关时**未被分配**，本函数也不会
 *                    被调到——判据在调用点，与 `skyCellNoSunBytes = 0` 是同一条事实的两半）
 * @return 堆槽号；Error = 领槽或写描述符失败
 */
std::expected<uint32_t, Error> allocSkyNeeSlot(Resources& resources,
		const vk::raii::Device& dev, const VmaBuffer& noSunBuffer, vk::DeviceSize bytes) {
	auto slot = resources.allocSlot(SlotSegment::Runtime, "rtgi.bake.skycells_nosun");
	if (!slot)
		return std::unexpected(std::move(slot).error());
	if (auto w = writeBakeDesc(resources, dev, *slot, vk::DescriptorType::eStorageBuffer,
			noSunBuffer.getDeviceAddress(), bytes); !w)
		return std::unexpected(std::move(w).error());
	return *slot;
}

/**
 * 堆槽登记的结果。
 * `ids` 的下标 = `registerBakeSlots` 里那张 `slotSpecs` 的条目序 —— **那张表是本模块堆槽的唯一
 * 真相源**，`prepare` 与实时链都只抄下标（`RtgiTraceSlots` 的注释那条），不重新领槽。
 * `skyCellsNoSun` 无值 = 门关 / 判据说无集中亮源 ⟹ 一次 `allocSlot` 都不发，堆槽布局与出厂态逐字相同。
 */
export struct BakeSlots {
	// 15 枚既有 + 2 枚 C2b 的 previous TLAS + 1 枚命中面灯数组（17）+ 1 枚灯头 UBO（18）
	// + 1 枚 W-C2b 的上一轮场（19）+ 1 枚 A3c 湿面参数快照（20）+ 1 枚 rtgiParams 零快照（21）。
	std::array<uint32_t, 22> ids;
	std::optional<uint32_t> skyCellsNoSun;  ///< 门控的 B-only 天空表（**独立** allocSlot，不在 ids 里）
};

/**
 * 把 `allocateBakeBuffers` 分好的 buffer 登记成 Runtime 段堆槽 + 描述符（AS 走 pAddressRange，
 * 理由 → `writeBakeDesc` 注释），并按门追加那枚门控槽（B-only 天空表）。
 *
 * ## 为什么这是一条缝（而不是"prepare 有余位就放进去"）
 *
 * 生命周期阶段不同：`allocateBakeBuffers` 只管**要多少显存**，`uploadBakeInputs` 只管**往里写什么**，
 * 本函数只管**这些显存以什么名字被着色器看到**。三者的失效形态互不相交——分配失败是 OOM、
 * 上传错是数据脏、登记错是**着色器读到别的 buffer**（描述符串位不报错，症状落在三跳之外的画面上）。
 * 而 `prepare` 的职责是**编排**（按顺序叫这三件事 + 建 shader object），把 21 项表摊在它函数体里
 * 等于让编排层同时持有"槽位布局"这个事实。
 *
 * 🔴 抽本函数的高潮动机是护栏：`prepare` 在加天空亮格那一步之后到了 114/120 代码行、
 * `rtgi_bake_impl.cppm` 到 462/500。压着上限放着不拆 = 把结构问题藏起来，下一个改动（往往就是我）
 * 撞上去时只能再绕一次。
 *
 * 🔴 尺寸**只吃 `sizes` 这一份**，不从调用点另传：`allocateBakeBuffers` 按 `sizes` 分配、本函数按
 * `sizes` 写描述符，两边共用同一个结构体 ⟹ "buffer 比描述符短"这种越界读在结构上就不成立。
 * （`rayBytes`/`cellBytes`/`hitBytes` 曾经既从参数传又进 `sizes`，那是同一个事实的两个入口，已并掉。）
 *
 * @param sizes 与 `allocateBakeBuffers` **同一份**（`skyCellNoSunBytes != 0` 就是"门开且有集中亮源"，
 *              与那块 buffer 的有无是同一条事实的两半 —— 两处判据分家就是"trace 换绑到空 buffer"那种错）
 * @return 槽号；Error = 首个领槽或写描述符失败，原样上抛（不留半登记状态）
 */
export std::expected<BakeSlots, Error> registerBakeSlots(Resources& resources,
		const vk::raii::Device& dev, const BakeBuffers& buffers, const BakeBufferSizes& sizes,
		const RtgiBakeInput& input) {
	struct SlotDesc {
		const char* name;
		vk::DescriptorType type;
		uint64_t addr;
		vk::DeviceSize size;
	};
	const std::array<SlotDesc, 22> slotSpecs{{
		{"rtgi.bake.tlas", vk::DescriptorType::eAccelerationStructureKHR, input.tlasAddress,
			input.tlasSize},
		{"rtgi.bake.rays", vk::DescriptorType::eStorageBuffer, buffers.rays.getDeviceAddress(),
			sizes.rayBytes},
		{"rtgi.bake.colors", vk::DescriptorType::eStorageBuffer,
			buffers.colors.getDeviceAddress(), sizes.colorBytes},
		{"rtgi.bake.grid", vk::DescriptorType::eStorageBuffer, buffers.cells.getDeviceAddress(),
			sizes.cellBytes},
		{"rtgi.bake.planes", vk::DescriptorType::eStorageBuffer,
			buffers.planes.getDeviceAddress(), sizes.planeBytes},
		{"rtgi.bake.counter", vk::DescriptorType::eStorageBuffer,
			buffers.counter.getDeviceAddress(), 4u * sizeof(uint32_t)},
		{"rtgi.bake.hitinst", vk::DescriptorType::eStorageBuffer,
			buffers.hit.getDeviceAddress(), sizes.hitBytes},
		{"rtgi.bake.skybase", vk::DescriptorType::eStorageBuffer,
			buffers.skyBase.getDeviceAddress(), sizes.skyBaseBytes},
		{"rtgi.bake.skycells", vk::DescriptorType::eStorageBuffer,
			buffers.skyCells.getDeviceAddress(), sizes.skyCellBytes},
		{"rtgi.bake.cellsurface", vk::DescriptorType::eStorageBuffer,
			buffers.surface.getDeviceAddress(), sizes.cellBytes},
		{"rtgi.bake.skyunocc", vk::DescriptorType::eStorageBuffer,
			buffers.skyUnocc.getDeviceAddress(), sizes.skyUnoccBytes},
		{"rtgi.bake.instances", vk::DescriptorType::eStorageBuffer,
			buffers.instances.getDeviceAddress(), sizes.instanceBytes},
		{"rtgi.bake.uvdebug", vk::DescriptorType::eStorageBuffer,
			buffers.uv.getDeviceAddress(), sizes.uvBytes},
		{"rtgi.bake.masks", vk::DescriptorType::eStorageBuffer,
			buffers.masks.getDeviceAddress(), sizes.maskBytes},
		{"rtgi.bake.maskstats", vk::DescriptorType::eStorageBuffer,
			buffers.maskStat.getDeviceAddress(), sizes.maskStatBytes},
		// C2b：两枚 previous TLAS 的 AS 描述符。地址启动期固定（clone ring 的两枚 backing AS 不换），
		// 每帧只换 temporal push 的选中槽。ring 未建（dynamic_tlas=false）= 地址 0 ⟹ 兜底指当前
		// TLAS：描述符合法、mode 0 的 shader 不读它（mode 2 的蕴含判点在 DI 装配层拒启动）。
		{"rtgi.bake.prevtlas0", vk::DescriptorType::eAccelerationStructureKHR,
			input.prevTlasAddress0 != 0 ? input.prevTlasAddress0 : input.tlasAddress,
			input.tlasSize},
		{"rtgi.bake.prevtlas1", vk::DescriptorType::eAccelerationStructureKHR,
			input.prevTlasAddress1 != 0 ? input.prevTlasAddress1 : input.tlasAddress,
			input.tlasSize},
		// 命中面着色的灯数组：运行期数量 storage buffer（`StructuredBuffer<GpuLight>`），内容是
		// 启动期从 registry/SceneEnv 收集的值快照；灯头 UBO 快照提供 lightCount。
		{"rtgi.bake.lights", vk::DescriptorType::eStorageBuffer,
			buffers.lights.getDeviceAddress(), sizes.lightBytes},
		{"rtgi.bake.lightheader", vk::DescriptorType::eUniformBuffer,
			buffers.lightHeader.getDeviceAddress(), sizes.lightHeaderBytes},
		// W-C2b：上一轮场（`g_fieldPrev`，binding 16）。恒登记：SPIR-V 静态使用它，轮数 0 只是
		// 不读（描述符仍须合法）→ BakeBufferSizes::fieldPrevBytes 那条注释。
		{"rtgi.bake.fieldprev", vk::DescriptorType::eStorageBuffer,
			buffers.fieldPrev.getDeviceAddress(), sizes.fieldPrevBytes},
		// A3c 收尾：湿面参数快照（`g_wet`，binding 17）。恒登记（SPIR-V 静态使用；HostWriteToGpu）。
		{"rtgi.bake.wet", vk::DescriptorType::eStorageBuffer,
			buffers.wet.getDeviceAddress(), sizes.wetBytes},
		// 命中面直接光跳过门（`rtgiHitRadiance` 读 reservedGi0.z）：离线烘焙恒 0，
		// HostWriteToGpu 零块（SPIR-V 静态使用 binding 35）。
		{"rtgi.bake.rtgiparams", vk::DescriptorType::eUniformBuffer,
			buffers.rtgiParams.getDeviceAddress(), sizes.rtgiParamsBytes},
	}};
	BakeSlots out;
	for (size_t i = 0; i < slotSpecs.size(); ++i) {
		auto slot = resources.allocSlot(SlotSegment::Runtime, slotSpecs[i].name);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		out.ids[i] = *slot;
		if (auto w = writeBakeDesc(resources, dev, *slot, slotSpecs[i].type, slotSpecs[i].addr,
				slotSpecs[i].size); !w)
			return std::unexpected(std::move(w).error());
	}
	// B-only 天空表那枚：门控，所以**不在**上面那张 21 项表里（那张是无条件分配的真相源）。
	// 门关/无集中亮源 = 一次 allocSlot 都不发，堆槽布局与出厂态逐字相同。
	if (sizes.skyCellNoSunBytes != 0) {
		auto slot = allocSkyNeeSlot(resources, dev, buffers.skyCellsNoSun,
			sizes.skyCellNoSunBytes);
		if (!slot)
			return std::unexpected(std::move(slot).error());
		out.skyCellsNoSun = *slot;
	}
	return out;
}

/**
 * 把装配层的实例几何表 + MASK 判定输入写进 host-mapped buffer（M1/M1b；BDA 拆 lo/hi、
 * 字段序 = 契约标量序）。抽成独立函数的理由：`prepare` 代码行红线，而这是纯数据搬运。
 * @param instDst 几何表目标 @param maskDst MASK 表目标
 * @param input 烘焙输入（两张表长度已在 `bakeInputIssue` 校验）
 * @param instBytes / maskBytes 目标字节数
 */
export void writeInstanceTables(VmaBuffer& instDst, VmaBuffer& maskDst, const RtgiBakeInput& input,
	vk::DeviceSize instBytes, vk::DeviceSize maskBytes) {
	std::vector<RtgiProbeGridInstance> instances(input.instanceCount);
	std::vector<RtgiProbeGridMask> masks(input.instanceCount);
	for (uint32_t i = 0; i < input.instanceCount; ++i) {
		const RtgiInstanceGeometry& g = input.instanceGeometries[i];
		instances[i] = RtgiProbeGridInstance{
			.vertexAddressLo = static_cast<uint32_t>(g.vertexAddress & 0xFFFFFFFFu),
			.vertexAddressHi = static_cast<uint32_t>(g.vertexAddress >> 32),
			.vertexStride = g.vertexStride,
			.objectIndex = g.objectSlot,
		};
		const RtgiInstanceMask& m = input.instanceMasks[i];
		masks[i] = RtgiProbeGridMask{
			.textureId = m.textureId,
			.alphaCutoff = m.alphaCutoff,
			.isMask = m.isMask ? 1u : 0u,
			.ormTextureId = m.ormTextureId,
		};
	}
	std::memcpy(instDst.getMappedData(), instances.data(), static_cast<size_t>(instBytes));
	vmaFlushAllocation(instDst.allocatorBlock->handle, instDst.allocation, 0, instBytes);
	std::memcpy(maskDst.getMappedData(), masks.data(), static_cast<size_t>(maskBytes));
	vmaFlushAllocation(maskDst.allocatorBlock->handle, maskDst.allocation, 0, maskBytes);
}

/**
 * 把全部 CPU 侧输入搬进 host-mapped buffer 并 flush（映射内存**不保证** host-coherent，先例
 * `rt_assembly::writeInstanceBuffer`）。
 *
 * ## 为什么从 `prepare` 抽出来（不是「prepare 满了找地方搬」）
 *
 * `prepare` 实测 110/120 代码行贴线，而本刀要往里加天空亮格那一段。这一段与 prepare 的其余部分
 * 不同轴：prepare 答「资源怎么装配、失败怎么回退」，本函数答「六块 buffer 各自的字节与 flush」——
 * 后者坏掉的形态是「buffer 里是脏字节 / 少 flush 一块」（现场 = 画面内容错但零报错），与前者
 * （分配失败、描述符类型不符）没有共同的排查路径。而且 `writeInstanceTables` / `uploadSkyTable`
 * 早就是本分区的独立 helper，rays/colors 是这一族里唯一还内联在 prepare 里的两个——收拢它们是
 * 补完既有分层，不是新造一层。
 *
 * @param colors 发射色表（`resolveEmitColors` 的产物；那条判据住 `:input` 分区，本分区不 import
 *               它，由调用方解析后传进来——本函数只做搬运，不认识「发什么色」这件事）
 * @param skyNee 天空亮格划分结果（只有 `selection.enabled` 才有 B-only 表可传）
 */
export void uploadBakeInputs(BakeBuffers& buffers, const std::vector<RtgiProbeRay>& rays,
	const std::vector<RtgiProbeGridColor>& colors, const RtgiBakeInput& input,
	const BakeBufferSizes& sizes, const SkyTableData& skyData, const SkyNeePartition& skyNee) {
	const auto write = [](VmaBuffer& dst, const void* src, vk::DeviceSize bytes) {
		std::memcpy(dst.getMappedData(), src, static_cast<size_t>(bytes));
		vmaFlushAllocation(dst.allocatorBlock->handle, dst.allocation, 0, bytes);
	};
	write(buffers.rays, rays.data(), sizes.rayBytes);
	write(buffers.colors, colors.data(), sizes.colorBytes);
	writeInstanceTables(buffers.instances, buffers.masks, input, sizes.instanceBytes,
		sizes.maskBytes);
	// 灯数组快照（P2-I I1）：运行期数量 GpuLight[] + SceneHeaderBlock 头（lightCount）。
	{
		const uint32_t n = static_cast<uint32_t>(input.lights.size());
		std::vector<GpuLight> lights(sizes.lightBytes / sizeof(GpuLight), GpuLight{});
		for (uint32_t i = 0; i < n && i < lights.size(); ++i)
			lights[i] = input.lights[i];
		write(buffers.lights, lights.data(), sizes.lightBytes);
		SceneHeaderBlock header{};
		header.lightCount = std::min(n, static_cast<uint32_t>(lights.size()));
		write(buffers.lightHeader, &header, sizes.lightHeaderBytes);
		RtgiParamsBlock paramsBlock{};
		write(buffers.rtgiParams, &paramsBlock, sizes.rtgiParamsBytes);
	}
	uploadSkyTable(buffers.skyBase, buffers.skyCells, buffers.skyUnocc, sizes.skyBaseBytes,
		sizes.skyCellBytes, sizes.skyUnoccBytes, skyData, skyNee);
	// A3c 收尾：命中面湿面参数快照（单元素；与 deferred_geometry / restir_init 同一份 WetTuning）。
	{
		const RtgiProbeGridWet wetRec = rtgiProbeGridWetRecord(input.wetBake, input.rtOrigin);
		write(buffers.wet, &wetRec, sizes.wetBytes);
	}
	// 🔴 B-only 表只在判据说「有集中亮源」时才传：那块 buffer 在门关/无集中亮源时**没分配**
	// （`BakeBufferSizes::skyCellNoSunBytes = 0`），往它 memcpy = 写空 buffer 的映射指针。
	if (skyNee.selection.enabled)
		uploadSkyCellsNoSun(buffers.skyCellsNoSun, skyNee.cellsNoSun, sizes.skyCellNoSunBytes);
}

}  // namespace Knodax
