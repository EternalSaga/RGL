module;
// GMF 只放第三方头（先例 `ddgi_volume.cppm` 同一条：接口里出现 glm 类型就得自己 include——
// GMF 不随 import 传递，`import ddgi_volume;` 带不出 glm::dvec3）。
#include <glm/glm.hpp>  // dvec3（centerRt 入参）
export module ddgi_relocate;

/**
 * DDGI 探针 **relocation + 简化 classification** 的启动期一次性执行器（M3）。
 *
 * ## 它是什么、为什么单独成一个模块
 *
 * 着色器侧的契约与算法在 `shaders/ddgi_relocate.comp.slang`（那边写了"治什么病"与三支口径），
 * 本模块只管一件事：**在启动期把它跑完一次**。缝 = 职责边界——`ddgi_passes` 那三条是「每帧
 * 在图里的 compute pass」（失效形态 = 逐帧时序 / 历史换代 / 附件布局），本模块是「启动期跑一次、
 * 自带 CB 与 waitIdle、结果写进一张后续只读的 buffer」（失效形态 = 提交 / barrier / 原点接线）。
 * 先例 = `rtgi_bake` / `rtgi_surface_bake` 这些图外 compute 消费者各占一个模块。
 *
 * ## 为什么不做成图内 pass
 *
 * 图预检要求每条 compute pass 至少写一张 **image**，而本 pass 只写 buffer。做成图内 pass 要么
 * 骗过预检（把那条判据变成装饰），要么为它白造一张图。场景静态 ⟹ 启动期一次就够。
 * 🔴 **动态几何刷新、temporal relocation 都不在本模块**（另记债）。
 *
 * ## 生命周期红线
 *
 *  1. 必须在 **TLAS 建成之后**跑（`RtgiBake::traceSlots()` 有值），否则追的是空 TLAS
 *     ⟹ 每枚探针都"什么都没打中"⟹ 全部判 ACTIVE 且零偏移，症状与"relocation 没接线"
 *     完全一样，看不出来；
 *  2. 必须在 **probe buffer 分配之后**跑（`Resources::ensureDdgiProbeSlot`，binding 55 那枚）；
 *  3. 必须在**任何读探针表的 pass 之前**跑完（本模块内部 submit + waitIdle，返回即已完成）。
 *
 * `centerRt` 由调用方算好传入（= 体积中心在 **RT 原点空间** 的位置）。为什么不在这里算：
 * 它需要 `渲染原点 − rtOrigin` 这一对原点，而这对原点的正确接法本身就是债-187 的案发现场
 * （`ddgiShift` 一度只在某枚门开时才被赋值 ⟹ 射线原点偏一整枚 RT 原点）。把"算"留在已经
 * 拿着这两个原点的装配层，本模块只消费一个纯值 ⟹ 少一处能接错的地方。
 */

import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import shader;                        // makeMappedCompute + HeapSlot（descriptor heap 映射入口）
import offgraph_sync;                 // OffGraphSync + RgSyncEdgeId（申报边的发射账，见下面那条 emit）
import ddgi_volume;                   // DdgiVolumeDesc + kRaysPerProbe / kFixedRays
import compute_push_types_generated;  // DdgiRelocatePush（布局由反射生成，自带 sizeof 断言）
import vulkan_utils;                  // submitCmdBufferAndWait（启动期一次性提交的现成路）

namespace RGL {

/** 一次 relocation 的规模读数（**只进日志，不参与渲染**）。 */
export struct DdgiRelocationStats {
	uint32_t probeCount = 0;    ///< 参与本次 relocation 的探针数
	uint32_t movedCount = 0;    ///< 最终偏移非零的探针数
	uint32_t inactiveCount = 0; ///< 被判 INACTIVE（挪不动、仍在几何体内）的探针数
};

/**
 * 跑一次启动期 relocation。
 *
 * @param device     逻辑设备宿主（命令池/队列从这里取）
 * @param resources  描述符堆与访问日志（`makeMappedCompute` 的两项依赖）
 * @param volume     探针体积描述（counts / spacing / probeCount 的唯一来源）
 * @param centerRt   体积中心，**RT 原点空间**（与 TLAS 同一原点；算法为什么在调用方，见模块头末段）
 * @param tlasSlot   TLAS 的堆槽（= `RtgiBake::traceSlots()->tlas`，不另建第二枚）
 * @param probeSlot  探针数据 buffer 的堆槽（= `Resources::ensureDdgiProbeSlot` 那枚）
 * @param sync       图外同步发射账（本函数要发一条**申报过**的边，见 dispatch 之后那段）
 * @throw std::runtime_error `makeMappedCompute` 的三类构造期错误（逐字同 `ddgi_passes`）
 * @return 规模读数；提交/等待失败 → Error
 */
export std::expected<DdgiRelocationStats, Error> runDdgiRelocation(DeviceContext& device,
	Resources& resources, const DdgiVolumeDesc& volume, glm::dvec3 centerRt, uint32_t tlasSlot,
	uint32_t probeSlot, OffGraphSync& sync) {
	DdgiRelocationStats stats;
	stats.probeCount = static_cast<uint32_t>(volume.probeCount);
	if (stats.probeCount == 0u)
		return stats;  // 空体积：不建 pipeline、不提交（调用方的门已经保证这里不该发生）

	auto& dev = device.getDevice();
	const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_probeData", HeapSlot{probeSlot}},
	};
	auto shader = makeMappedCompute(dev, "generated_shaders/ddgi_relocate.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog());

	// 推送参数。指定初始化（债-118：位置式聚合初始化让"同类型换序"静默不红）。
	// minFrontfaceDistance 的**尺度**：参考实现默认 1.0 是**米**，而本项目世界半径 = 1.1626
	// 单位 ≈ 30 m（`SceneBounds.radius 116.26 × unitScale 0.01`，1 单位 ≈ 25.8 m）⟹ 照抄 1.0
	// = 每枚探针都被判"离正面太近"而每轮狂挪，椭球上限反而成了唯一约束。取 **半个最小
	// spacing**：出厂 16×8×16 下 spacing = 0.15501 / 0.18037 / 0.15501（= 跨度/(res−1)，
	// aabb 见 `configs/runtime.lua` 的 `rtgi.grid`）⟹ 本值 = 0.0775 单位 ≈ 2.0 m。语义是
	// "至少离表面半格"，与网格分辨率一起缩放，换 res 不需要重调这个数。
	// 上限/阈值/轮数三项照参考默认（0.25 / 3 / 0.45²），本刀不扫参。
	const double minSpacing = std::min(volume.spacing.x,
		std::min(volume.spacing.y, volume.spacing.z));
	DdgiRelocatePush push{};
	push.probeCount = stats.probeCount;
	push.raysPerProbe = static_cast<uint32_t>(kRaysPerProbe);
	push.numRaysFixed = static_cast<uint32_t>(kFixedRays);
	push.iterations = 3u;
	push.centerRtX = static_cast<float>(centerRt.x);
	push.centerRtY = static_cast<float>(centerRt.y);
	push.centerRtZ = static_cast<float>(centerRt.z);
	push.spacingX = static_cast<float>(volume.spacing.x);
	push.spacingY = static_cast<float>(volume.spacing.y);
	push.spacingZ = static_cast<float>(volume.spacing.z);
	push.countsX = volume.counts.x;
	push.countsY = volume.counts.y;
	push.countsZ = volume.counts.z;
	push.minFrontfaceDistance = static_cast<float>(0.5 * minSpacing);
	push.backfaceThreshold = 0.25f;
	push.maxOffsetSq = 0.2025f;  // 参考的椭球上限 0.45²
	// 远界 = 体积体对角线（与定向光阴影射线同一口径，`ddgiShadowRayTMaxDir`）。不用 1e27 哨兵：
	// 那会让"打空"与"打到无限远之外的东西"分不开（同 trace 文件头那条理由）。
	push.tMax = static_cast<float>(ddgiShadowRayTMaxDir(volume));

	auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
		*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
	vk::raii::CommandBuffer cmd(std::move(allocated[0]));
	cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});

	// host 写（探针表的全零初始化 + 描述符）→ compute 读写。dst 必须含
	// `eResourceHeapReadEXT`：descriptor heap 的读侧排序漏不得（实录见
	// `rtgi_bake_impl::bakeOnce` 同段注释——那边是 grid 的三份输入，这边是堆槽本身）。
	// barrier 内联写而**不复用** `emitGridBarrier`：那个 helper 住在 `rtgi_bake:gpu`，是
	// impl partition（外部 import 不到），而为一行 pipelineBarrier2 去改 rtgi_bake 的公开面
	// 是把耦合方向搞反。
	{
		vk::MemoryBarrier2 hostToCompute{};
		hostToCompute.srcStageMask = vk::PipelineStageFlagBits2::eHost;
		hostToCompute.srcAccessMask = vk::AccessFlagBits2::eHostWrite;
		hostToCompute.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		hostToCompute.dstAccessMask = vk::AccessFlagBits2::eShaderRead
			| vk::AccessFlagBits2::eShaderWrite
			| vk::AccessFlagBits2::eResourceHeapReadEXT;
		vk::DependencyInfo dep{};
		dep.setMemoryBarriers(hostToCompute);
		cmd.pipelineBarrier2(dep);
	}

	const auto& heap = resources.getDescriptorHeap();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(vk::DeviceAddressRangeEXT{
		heap.getGpuAddress(), heap.getHeapSize()}, 0,
		heap.getReservedSlots() * heap.getDescriptorSize()));
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch((stats.probeCount + 31u) / 32u, 1, 1);
	// 🔴 **申报边的发射点**（hazard 表 = `offgraph_sync_impl.cppm::kComputeHazardEdges` 的三条
	// `ddgi_relocate.g_probeData ↔ ddgi_{trace,blend_*}.g_probeData`，覆盖边 = 本条）。
	// 为什么必须"真发一条"而不是只在表里加行：那张表的契约是「这条 hazard 靠哪条边同步」，
	// 只加行 = 把护栏变成注释（本项目哲学第 4 条）。
	// ⚠ 说清这条边**买到什么、没买到什么**：真正的跨提交排序来自下面的 `submitCmdBufferAndWait`
	// （fence + 同一枚队列 ⟹ 后续提交的读必然看到写完的表），本条 barrier 在同一枚 CB 里
	// 把「compute 写」与「之后的 compute 读」夹住 = 让这条边在层内**可指认**，而不是靠
	// "启动期恰好 drain 过"。代价 = 启动期一条 barrier，一次性。
	sync.emit(cmd, RgSyncEdgeId::ddgiProbeRelocateToTrace);
	cmd.end();

	if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(), "ddgi",
			"relocation"); !submitted)
		return std::unexpected(std::move(submitted).error());

	// 读回只为日志（waitIdle 之后直读常驻映射，先例 = rtgi_surface_bake 的 counter 读回）。
	// 读不到就报 0/0 并在日志里标出来——**不要**让日志的失败伪装成"relocation 没挪任何探针"，
	// 那正是会被读成"探针都没问题"的形态。
	const auto view = resources.ddgiProbeView();
	if (view.size() < static_cast<size_t>(stats.probeCount) * 4u) {
		if (auto* logger = RLLogger::getInstance())
			logger->warn("ddgi: relocation 探针表读回不可用（视图 {} 个 float < 期望 {}），"
				"下面这行的 moved/inactive 不是读数",
				view.size(), static_cast<size_t>(stats.probeCount) * 4u);
		return stats;
	}
	for (uint32_t i = 0; i < stats.probeCount; ++i) {
		const float* row = view.data() + static_cast<size_t>(i) * 4u;
		if (row[0] != 0.0f || row[1] != 0.0f || row[2] != 0.0f)
			++stats.movedCount;
		if (row[3] != 0.0f)  // 0 = ACTIVE、非 0 = INACTIVE（契约 → ddgi_probe_data.slang）
			++stats.inactiveCount;
	}
	return stats;
}

}  // namespace RGL
