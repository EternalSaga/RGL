module;
#include <vk_mem_alloc.h>  // VMA C API（usage/flags 宏与 vmaFlushAllocation 在这里——先例 rtgi_probe_impl）
module rtgi_bake:impl;
import kdxglm;
import kdxfmt;

import rtgi_bake;   // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :input;  // 烘焙输入分区（bakeInputIssue / instanceTableIssue / resolveEmitColors）——
                // 纯 CPU 判据与发色解析，与"GPU 上怎么烘"不同轴，拆的裁决见该文件头
import rtgi_probe;  // RtgiProbeRay / RtgiProbeHit / ProbeStats（IO 走 file_io）
import :dump;  // 落盘与可观测性分区（dumpGridOutputs / logGridHealth / logGridSummary）
import :gpu;   // GPU 装配 plumbing 分区（BakeBufferMemory / 描述符 / 屏障）
import :field; // 多弹射修正分区（bakeFieldRounds / mergeEmissiveIntoBaseline / FieldRoundTargets）
import :images; // 最终场平面 → 9 枚 3D 纹理分区（copyGridPlanesToImages）
// 债-172 天空表：buildSkyTableData 的声明在主接口（跨模块复用 + 断环 → 声明处注释），
// 定义在 `:sky` 分区——本文件经 `import rtgi_bake;` 拿到声明，不再 `import :sky;`。
import :mask;  // M1b：alpha 自检分区（maskAlphaSelfCheck）
import kdxstd;
import file_io;   // 文件 IO 唯一出口（内容变了才换文件 / 整读）
import kdxvk;
import kdxlogger;
import vkerror;
import VmaRaii;
import vulkan_utils;  // submitCmdBufferAndWait（启动期一次性提交的现成路）
import vk_device;
import vk_resources;
import shader;                             // makeMappedCompute + HeapSlot（descriptor heap 映射入口）
import compute_push_types_generated;       // RtgiProbeGridPush（反射生成物，布局有出处）
import lights_types_generated;             // GpuLight（灯 storage buffer 元素契约）
import scene_forward_types_generated;      // SceneHeaderBlock（灯头 UBO 快照）
import env_sh;                             // 债-172：buildIcoSkyTable / icoSkyTableFilled（kdxbase 纯数学）
import image_codec;                        // decodeHdr（天空表的输入；同 rt_gt_sky 的解码口径）
import rtgi_probe_grid_types_generated;    // RtgiProbeGridCell / RtgiProbeGridColor / RtgiSky*（落盘布局两侧同源）
import timing_util;                        // steadyNowNs / toMs

namespace Knodax {

/** 一档烘焙的两份 cells：总传输（命中面 + 天空）与**只含命中面**（判据紧臂）。 */
struct BakeCells {
	std::vector<float> total;
	std::vector<float> surface;
};

/**
 * `RtgiBake` 的全部成员（接口 unit 因此不含任何 Vulkan 类型）。
 *
 * 🔴 **成员声明顺序 = 析构逆序，这条顺序是功能性的**（AGENTS 生命周期红线，同 rtgi_probe::Impl）：
 * `shader` 在最前（最后毁——它的烘焙映射引用下面 buffer 的堆槽描述符）→ 纹理 →
 * staging/counter → planes/cells/colors/rays（dispatch 的读入/写出/落点）→ 全部先于
 * `DeviceContext` 与 `Resources`（allocator）析构——由装配层的声明顺序保证。
 * 描述符槽**不归还**（Resources 的槽号终身稳定契约，同探针；归因走 allocSlot 挂号名 = 债-31）。
 */
struct RtgiBake::Impl {
	/** 设备层（raii device、图形队列与命令池、门位经它取）。 */
	DeviceContext& device;
	/** 资源层（VMA 分配器 + descriptor heap + compute 访问日志经它取）。 */
	Resources& resources;
	/** 构造期快照的门位（门关 = 本类全程不碰设备；装配层门关根本不调 run）。 */
	bool enabled = false;

	/** rtgi_probe_grid.comp 的 compute shader object（`run` 惰性建；raii 无默认构造 ⟹ optional）。
	 *  两档烘焙共用这一枚：绑定形态逐位相同，差异全在 push（raysPerProbe/counterIndex），
	 *  而两档之间各带一次 submit+waitIdle ⟹ cells buffer 的复用天然串行（无 WAR 窗口）。 */
	std::optional<vk::raii::ShaderEXT> shader;
	/** 射线输入（host-mapped，CPU 直写、shader 读；4R 条/探针）。 */
	VmaBuffer raysBuffer;
	/** 颜色表（host-mapped；instanceIndex → baseColor 线性域）。 */
	VmaBuffer colorsBuffer;
	/** 债-172：天空表基面（host-mapped；20 × 三边平面，36B）。 */
	VmaBuffer skyBaseBuffer;
	/** 债-172：天空表细面（host-mapped；1280 × 三边平面 + 面均值，48B）。 */
	VmaBuffer skyCellBuffer;
	/**
	 * 天空亮格划分：B-only 天空细面表（host-mapped；与 `skyCellBuffer` 同规格，只差通量最大
	 * 那一格的 meanRGB 被零掉）。门关/无集中亮源 = **未分配**（默认构造的空 buffer，没人读它）。
	 */
	VmaBuffer skyCellsNoSunBuffer;
	/** cell 写出（GPU-only；两档共用一块，靠 waitIdle 串行）。 */
	VmaBuffer cellsBuffer;
	/**
	 * W-C2b：上一轮场（`g_fieldPrev` 的读源，GPU-only）。每轮修正 CB 先把 cells 拷进来
	 * （见 `bakeFieldRound`）⟹ 同一 dispatch 内「读 prev、写 cells」不构成同 buffer 竞争，
	 * 确定性仍是一线程一探针 + 线程内射线序串行。
	 */
	VmaBuffer fieldPrevBuffer;
	/** 纹理平面暂存（GPU-only；平面主序 9×探针数×16B，供 buffer→image 连续拷贝）。
	 *  基准高档 dispatch 写入 F0 平面；W-C3a 起轮数 > 0 时由 `uploadGridPlanes` 覆写为最终
	 *  累加场 F_k 的平面（`eTransferDst` usage）。 */
	VmaBuffer planesBuffer;
	/** 只含命中面的同形 cell（GPU-only；判据的紧臂：与闭式侧逐位可比）。 */
	VmaBuffer gridSurfaceBuffer;
	/** 低档读回落点（host-visible 常驻映射）。 */
	VmaBuffer stagingA;
	/** 高档读回落点（host-visible 常驻映射）。 */
	VmaBuffer stagingB;
	/** 只含命中面 cell 的读回落点（两档共用，随 waitIdle 串行）。 */
	VmaBuffer stagingSurface;
	/** 命中计数器（GPU 写 host 读；uint[4]：低档命中 [0]、高档命中 [1]、天空定位哨兵 [2]、
	 *  MASK alpha-test 拒绝 [3]
	 *  ——整数原子和与次序无关；创建期 memset 归零——InterlockedAdd 是**加**，脏初值直接进
	 *  hits 读数。哨兵槽两档共用（和值；判据只问"有没有"）。 */
	VmaBuffer counterBuffer;
	/** 逐射线命中事实（GPU-only；uint = 0 miss / idx+1，探针×4R 条；闭式侧逐射线对拍的输入）。 */
	VmaBuffer hitBuffer;
	/** 逐射线命中读回落点（host-visible 常驻映射；落盘 = rtgi_grid_hits.bin）。 */
	VmaBuffer stagingHits;
	/** M1：实例几何表（host-mapped；顶点池 BDA/步长/ObjectDraw 下标）。 */
	VmaBuffer instancesBuffer;
	/** M1b：逐实例 MASK 判定输入（host-mapped；textureId/cutoff/isMask）。 */
	VmaBuffer maskBuffer;
	/** M1b 对拍：逐实例判定/拒绝记账（GPU 写 host 读；8B × 实例数，创建期归零）。 */
	VmaBuffer maskStatBuffer;
	/** M1a：逐射线 UV 通路记录（GPU-only；u/v + 重心重建残差）。 */
	VmaBuffer uvBuffer;
	/** M1a：UV 读回落点（host-visible 常驻映射；落盘 = rtgi_grid_uv_r{R}.bin）。 */
	VmaBuffer stagingUV;
	/** A3c 收尾：命中面湿面参数快照（host-mapped；RtgiProbeGridWet 单元素，binding 17）。 */
	VmaBuffer wetBuffer;
	/** 9 枚 RGBA32F 3D 纹理（每系数一枚，texel.rgb = c_l.rgb；由 `copyPlanesToImages` 装进
	 *  `light.frag` 的 GI 采样槽：轮数 0 = 基准 F0（方案 A 下已并入自发光），轮数 > 0 = 最终
	 *  累加场 F_k）。 */
	std::vector<VmaImage> gridImages;
	/**
	 * 实时 trace 需要的三枚**烘焙已有**的堆槽（TLAS / 颜色表 / 天空细面表）。
	 *
	 * 🔴 **只存槽号、不持有任何资源**：这三枚槽的**归属仍是 `prepare` 里那 20 条 slotSpecs**
	 * （allocSlot 挂号名 `rtgi.bake.tlas` / `.colors` / `.skycells`，描述符写在那边，buffer 本体
	 * 在下面的 `colorsBuffer` / `skyCellBuffer` 里）。本字段是**同一批槽的第二份引用**，不是
	 * 第二份资源——实时侧若另建一份 TLAS 描述符或颜色表就是第二个真相源（AGENTS 哲学第 1 条），
	 * 而那份表改了烘焙在烘、实时在读旧值，两边都不报错。
	 *
	 * 存 `std::optional`：`prepare` 之前（门关 / 从未 run）无值，`RtgiBake::traceSlots()` 据此
	 * 返回 nullopt，装配层硬失败而不是拿 0 号槽去烘 shader object。
	 */
	std::optional<RtgiTraceSlots> trace;
	/**
	 * 把 `prepare` 分配好的一整套 buffer 接管进本对象（移动）。
	 * 从 `prepare` 抽出 = 函数体 120 行红线；这一段是纯所有权搬运，与"怎么装配"不是一件事。
	 */
	void takeOverBuffers(BakeBuffers&& buffers);
	/** buffer/槽/shader 是否已建（启动期一次性，第二次 `run` 直接拒——同探针的一次性契约）。 */
	bool initialized = false;
	/** RGBA32F 是否支持线性过滤（决定渲染器能否三线性采样网格；不支持的设备只落盘不消费）。 */
	bool linearFilterable = false;
	/** 本次烘焙输入是否带自发光样本并入（与 `emissiveIncluded` 启动期口径同源）。 */
	bool fieldIncludesEmissive = false;

	/**
	 * @param device 设备层
	 * @param resources 资源层
	 * @param enabled 门位快照（= `DeviceContext::rtgiEnabled()`）
	 */
	Impl(DeviceContext& device, Resources& resources, bool enabled)
		: device(device), resources(resources), enabled(enabled) {}

	/** 初始化前校验（门位/二次调用/TLAS 地址/输入合法性）——从 run 拆出守认知复杂度与行数。 */
	std::expected<void, Error> preflight(const RtgiBakeInput& input);
	/** 缓存命中尝试：命中的话装 9 枚纹理+能力位并返回 true；未命中返回 false。 */
	std::expected<bool, Error> tryInstallCachedGrid(const RtgiBakeInput& input, const RtgiGridCachePlan& cache, vk::DeviceSize planeBytes, RtgiBakeCacheHandoff* handoff);
	/** 冷路径成功后写缓存（轮数 0 用 F0、轮数 >0 用 F_k）+ 打缓存汇总；旁路时只打汇总。 */
	void storeColdCache(const RtgiBakeInput& input, const RtgiGridCachePlan& cache,
		const std::vector<float>& field, const std::vector<float>& baseline, uint32_t probeCount,
		RtgiBakeCacheHandoff* handoff);
	/**
	 * 冷路径收尾（自 `run` 的 and_then 拆出守函数行数红线）：把最终场打包写回 `planesBuffer`
	 * → `copyPlanesToImages` 装 9 枚纹理 → 写缓存 → 置 `initialized`。
	 * `emissiveMerged=true` 且轮数 0 时基准 F0 已含自发光、必须走 transfer 上传（不能再用
	 * 基准高档 dispatch 写在 planesBuffer 的旧 F0）。
	 */
	std::expected<void, Error> finalizeField(const RtgiBakeInput& input,
		const RtgiGridCachePlan& cache, std::vector<float>&& field,
		const std::vector<float>& baseline, bool emissiveMerged, uint32_t probeCount,
		vk::DeviceSize planeBytes, RtgiBakeCacheHandoff* handoff);
	/**
	 * 资源准备（buffer ×9 → 堆槽 ×7 + 描述符 → shader object → 射线/颜色/计数器写映射）。
	 * 拆出来的理由同探针：装配期失败即返回，不留半初始化状态给执行期。
	 */
	std::expected<void, Error> prepare(const RtgiBakeInput& input,
		const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize cellBytes,
		vk::DeviceSize planeBytes, vk::DeviceSize hitBytes, vk::DeviceSize uvBytes);
	/** 创建 9 枚 RGBA32F 3D 纹理（决定 E 的存储形态；从 prepare 拆出 = 函数体 120 行红线）。 */
	std::expected<void, Error> createGridImages(const RtgiBakeInput& input);
	/**
	 * 一档烘焙：录 CB（dispatch → cells 拷 staging）+ 提交 + waitIdle + 读回。
	 * @param raysPerProbe 本档射线数（R 或 4R；低档吃每探针的前缀 = 同一批方向）
	 * @param counterIndex 本档命中计数落在 counter[0]/counter[1]
	 * @param staging 本档读回落点
	 */
	std::expected<BakeCells, Error> bakeOnce(const RtgiBakeInput& input,
		uint32_t raysPerProbe, uint32_t counterIndex, VmaBuffer& staging,
		vk::DeviceSize cellBytes, vk::DeviceSize hitBytes, vk::DeviceSize uvBytes,
		const char* label);

	/**
	 * 平面 → 9 枚 3D 纹理（一条 CB：buffer→image + 两段布局转移）。
	 * @param input 烘焙输入（网格 extent）
	 * @param planesFromTransfer true = planes 由 `uploadGridPlanes` 的 transfer 写覆写（轮数 > 0，
	 *        源阶段 transfer/TransferWrite）；false = 由基准高档 dispatch 的 compute 写（轮数 0，
	 *        源阶段 compute/ShaderWrite）。
	 */
	std::expected<void, Error> copyPlanesToImages(const RtgiBakeInput& input,
		bool planesFromTransfer);
	/**
	 * W-C4 缓存命中收尾：把缓存里的最终场平面经 `uploadGridPlanes` 写进 `planesBuffer`，
	 * 再走 `copyPlanesToImages(input, true)` 装 9 枚纹理，并置 `linearFilterable` 与
	 * `initialized`（与冷路径同一能力探测点）。
	 * @param input 烘焙输入（网格形状/纹理 extent）
	 * @param planes 缓存命中的平面 floats（9×probeCount×4）
	 * @param planeBytes 期望字节数
	 */
	std::expected<void, Error> installCachedGrid(const RtgiBakeInput& input, const std::vector<float>& planes, vk::DeviceSize planeBytes);
};

namespace {

/** 纹理归因名（静态字面量数组：VMA 登记名要求创建期存活，std::string 临时量是雷）。 */
constexpr const char* kGridImageNames[kGridPlaneCount] = {
	"rtgi.bake/grid0", "rtgi.bake/grid1", "rtgi.bake/grid2", "rtgi.bake/grid3",
	"rtgi.bake/grid4", "rtgi.bake/grid5", "rtgi.bake/grid6", "rtgi.bake/grid7",
	"rtgi.bake/grid8",
};

/**
 * 体场是否已并入自发光（输入门 + 样本非空）——与装配层 `emissiveIncluded` 同条件。
 * 抽成 helper 让 `RtgiBake::run` 的认知复杂度回到红线内（`&&` 不再计入 run）。
 * @param input 烘焙输入
 * @return true = 本次烘焙输入带自发光样本并入
 */
bool fieldIncludesEmissiveOf(const RtgiBakeInput& input) {
	return input.emissiveEnabled && !input.emissiveSamples.empty();
}

}  // namespace



/**
 * 资源准备（buffer ×9 → 堆槽 ×7 + 描述符 → shader object → 射线/颜色/计数器写映射）。
 * 拆出来的理由同探针：装配期失败即返回，不留半初始化状态给执行期。
 */
std::expected<void, Error> RtgiBake::Impl::prepare(const RtgiBakeInput& input,
	const std::vector<RtgiProbeRay>& rays, vk::DeviceSize rayBytes, vk::DeviceSize cellBytes,
	vk::DeviceSize planeBytes, vk::DeviceSize hitBytes, vk::DeviceSize uvBytes) {
	auto& dev = device.getDevice();
	// 债-172：天空回落表（建表住 `rtgi_bake:sky` 分区；这里只做上传）
	const auto skyData = buildSkyTableData(input.skyHdrPath, input.envIntensity);
	if (!skyData)
		return std::unexpected(Error{ErrorCode::TextureDecodeFailed, skyData.error()});
	const vk::DeviceSize skyBaseBytes = sizeof(RtgiSkyBaseFace) * skyData->base.size();
	const vk::DeviceSize skyCellBytes = sizeof(RtgiSkyCell) * skyData->cells.size();
	const vk::DeviceSize skyUnoccBytes = sizeof(RtgiProbeGridPlaneTexel)
		* (kGridPlaneCount + kGridSkyVisPayloadPerCell * skyData->cells.size());
	// 天空亮格划分（动态 GI 档）：判据 + B-only 表本体住 `:sky` 分区（纯 CPU，单测直接打）。
	// 门关 = 首行返回空结果，零判据零副本零日志；判据说「无集中亮源」时同样不建副本，
	// 所以下面那块 buffer 与那枚堆槽的**有无**都由 `selection.enabled` 单点决定（两处判据分家 =
	// 「trace 换绑到空 buffer」那种错）。
	const SkyNeePartition skyNee = buildSkyNeePartition(*skyData, input.skyNee,
		kSkyNeeMinFluxFraction);
	// ② buffer 分配（plumbing 住 `:gpu` 分区；这里只做尺寸换算与接管）
	const BakeBufferSizes sizes{.rayBytes = rayBytes,
		.colorBytes = sizeof(RtgiProbeGridColor) * static_cast<vk::DeviceSize>(input.instanceCount),
		.skyBaseBytes = skyBaseBytes, .skyUnoccBytes = skyUnoccBytes,
		.skyCellBytes = skyCellBytes,
		.skyCellNoSunBytes = skyNee.selection.enabled ? skyCellBytes : 0,
		.cellBytes = cellBytes,
		// W-C2b：上一轮场与 cells 同长（恒分配，理由 → BakeBufferSizes::fieldPrevBytes）。
		.fieldPrevBytes = cellBytes, .planeBytes = planeBytes,
		.hitBytes = hitBytes,
		.instanceBytes = sizeof(RtgiProbeGridInstance)
			* static_cast<vk::DeviceSize>(input.instanceCount),
		.maskBytes = sizeof(RtgiProbeGridMask)
			* static_cast<vk::DeviceSize>(input.instanceCount),
		.maskStatBytes = sizeof(RtgiProbeGridMaskStat)
			* static_cast<vk::DeviceSize>(input.instanceCount),
		.uvBytes = uvBytes,
		.lightBytes = sizeof(GpuLight) * std::max<size_t>(1, input.lights.size()),
		.lightHeaderBytes = sizeof(SceneHeaderBlock),
		.rtgiParamsBytes = sizeof(RtgiParamsBlock),
		.wetBytes = sizeof(RtgiProbeGridWet)};
	auto buffers = allocateBakeBuffers(dev, resources, sizes);
	if (!buffers)
		return std::unexpected(std::move(buffers).error());
	// 计数器 / M1b 记账**创建期归零**（InterlockedAdd 是加不是写；脏初值直接进读数）。
	zeroMapped(buffers->counter, 4u * sizeof(uint32_t));
	zeroMapped(buffers->maskStat, sizes.maskStatBytes);
	// ② 21 枚 Runtime 段堆槽 + 描述符（逐项表见 :gpu 的 slotSpecs：含 C2b previous TLAS、
	//   命中面灯数组/灯头、W-C2b 上一轮场与 A3c 湿面快照；+ 独立的门控 B-only 天空表）。登记这件事住 `:gpu`
	// （`registerBakeSlots` 的头注释写了为什么这是一条缝：分配 / 登记 / 上传三件事的失效形态互不相交，
	// 而编排层不该同时持有「槽位布局」这个事实）。
	const auto slots = registerBakeSlots(resources, dev, *buffers, sizes, input);
	if (!slots)
		return std::unexpected(std::move(slots).error());
	const std::array<uint32_t, 22>& slotIds = slots->ids;
	// ③ shader object（binding **变量名** 键，号查构建期接口表；两档共用同一枚——差异全在
	//   push，cells 复用由两档各自的 waitIdle 串行，见 Impl::shader 注释）。
	// 天空亮格划分启用时，烘焙随机方向读 B-only 表（top-1 亮格走入口里的确定性 NEE 射线）；
	// 实时 trace 仍用 slotIds[8] 原表（`trace` 段照旧）。门关 = 与旧路径逐字相同。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slotIds[0]}}, {"g_rays", HeapSlot{slotIds[1]}},
		{"g_colors", HeapSlot{slotIds[2]}}, {"g_grid", HeapSlot{slotIds[3]}},
		{"g_planes", HeapSlot{slotIds[4]}}, {"g_hitCounter", HeapSlot{slotIds[5]}},
		{"g_hitInst", HeapSlot{slotIds[6]}},
		{"g_skyBase", HeapSlot{slotIds[7]}},
		{"g_skyCells", HeapSlot{slots->skyCellsNoSun.value_or(slotIds[8])}},
		{"g_gridSurface", HeapSlot{slotIds[9]}},
		{"g_skyUnocc", HeapSlot{slotIds[10]}},
		{"g_instances", HeapSlot{slotIds[11]}},
		{"g_uvDebug", HeapSlot{slotIds[12]}},
		{"g_masks", HeapSlot{slotIds[13]}},
		{"g_maskStats", HeapSlot{slotIds[14]}},
		// M1b：纹理段**连续分配** ⟹ shader 的 `g_textures[textureId]` 就是槽 begin+id，
		// 不需要第二张映射表（段隔离见 SlotSegment::Texture 的注释）。
		{"g_textures", HeapSlot{resources.segmentBegin(SlotSegment::Texture)}},
		// 命中面着色的灯数组（UBO 快照，启动期由 registry/SceneEnv 收集；理由 →
		// RtgiBakeInput::lights 段）。
		{"lightArray", HeapSlot{slotIds[17]}},
		// P2-I I1：SceneHeaderBlock UBO 快照（readLightCount 走 header.lightCount）。
		{"sceneHeader", HeapSlot{slotIds[18]}},
		// W-C2b：上一轮场（修正段读源；轮数 0 时 shader 不读，但静态使用要求描述符合法）。
		{"g_fieldPrev", HeapSlot{slotIds[19]}},
		// A3c 收尾：命中面湿面参数快照（单元素 buffer，binding 17）。
		{"g_wet", HeapSlot{slotIds[20]}},
		// 命中面直接光跳过门（`rtgiHitRadiance` 读 reservedGi0.z）：离线烘焙零块（binding 35）。
		{"rtgiParams", HeapSlot{slotIds[21]}},
	};
	shader.emplace(makeMappedCompute(dev,
		std::string(kRtgiProbeGridSpvPath), bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	// 实时 trace 的槽位**引用**（实时链 compute pass 档第三刀）：0 = TLAS、2 = 颜色表、
	// 7 = 天空基面表、8 = 天空细面表，下标即上面 slotSpecs 的条目序（那张表是本模块堆槽的
	// 唯一真相源）。两张天空表都要带：miss 查表是两级扫描，只给细面表就得扫满 1280 面
	// （= 第二份实现），语义见 `RtgiTraceSlots::skyBase` 声明处。
	// M1-C 追加 11 = 实例几何表 + 实例数：trace 要解命中点法向（顶点 BDA/步长只在这
	// 张表里），而"表有多长"只有装配期知道——让消费方自己数 TLAS 实例数就是第二个真相源。
	// 🔴 这里只抄**下标**，不重新 allocSlot、不重写描述符（语义见 Impl::trace 的声明注释）。
	trace = RtgiTraceSlots{.tlas = slotIds[0], .prevTlas0 = slotIds[15], .prevTlas1 = slotIds[16],
		.prevTlasAddress0 = input.prevTlasAddress0, .prevTlasAddress1 = input.prevTlasAddress1,
		.colors = slotIds[2], .skyBase = slotIds[7],
		.skyCells = slotIds[8], .skyCellsNoSun = slots->skyCellsNoSun.value_or(0u),
		.skyNee = skyNee.selection, .instances = slotIds[11], .masks = slotIds[13],
		.instanceCount = input.instanceCount, .hitDirectLightsEmpty = input.hitDirectLightsEmpty};
	// ④ 输入写映射（rays / colors / 实例表 / MASK 表 / 三张天空表 / B-only 天空表）。抽进 `:gpu` 的
	// 理由（prepare 贴 120 行红线 + 这一族 helper 早已住那边）见 `uploadBakeInputs` 头注释。
	uploadBakeInputs(*buffers, rays, resolveEmitColors(input), input, sizes, skyData.value(),
		skyNee);
	takeOverBuffers(std::move(*buffers));
	return {};
}

/** 契约见 Impl 内的声明（`prepare` 的最后一步：纯移动）。 */
void RtgiBake::Impl::takeOverBuffers(BakeBuffers&& buffers) {
	raysBuffer = std::move(buffers.rays);
	colorsBuffer = std::move(buffers.colors);
	skyBaseBuffer = std::move(buffers.skyBase);
	skyCellBuffer = std::move(buffers.skyCells);
	skyCellsNoSunBuffer = std::move(buffers.skyCellsNoSun);
	gridSurfaceBuffer = std::move(buffers.surface);
	cellsBuffer = std::move(buffers.cells);
	fieldPrevBuffer = std::move(buffers.fieldPrev);
	planesBuffer = std::move(buffers.planes);
	stagingA = std::move(buffers.stagingA);
	stagingB = std::move(buffers.stagingB);
	stagingSurface = std::move(buffers.stagingSurface);
	counterBuffer = std::move(buffers.counter);
	hitBuffer = std::move(buffers.hit);
	stagingHits = std::move(buffers.stagingHits);
	instancesBuffer = std::move(buffers.instances);
	maskBuffer = std::move(buffers.masks);
	maskStatBuffer = std::move(buffers.maskStat);
	uvBuffer = std::move(buffers.uv);
	stagingUV = std::move(buffers.stagingUV);
	wetBuffer = std::move(buffers.wet);
}

/**
 * 创建 9 枚 RGBA32F 3D 纹理（决定 E 的存储形态：每系数一枚，texel.rgb = c_l.rgb、a = 0。
 * 每系数独立成纹理 ⟹ 硬件三线性**逐系数独立**——把 9 系数打包进一纹理的某一轴会让
 * 过滤跨系数混合，那是给下一刀埋雷，不做）。从 prepare 拆出 = 函数体 120 行红线。
 */
std::expected<void, Error> RtgiBake::Impl::createGridImages(const RtgiBakeInput& input) {
	gridImages.clear();
	gridImages.reserve(kGridPlaneCount);
	for (uint32_t plane = 0; plane < kGridPlaneCount; ++plane) {
		vk::ImageCreateInfo img{};
		img.imageType = vk::ImageType::e3D;
		img.format = vk::Format::eR32G32B32A32Sfloat;
		img.extent = vk::Extent3D{input.params.resX, input.params.resY, input.params.resZ};
		img.mipLevels = 1;
		img.arrayLayers = 1;
		img.samples = vk::SampleCountFlagBits::e1;
		img.tiling = vk::ImageTiling::eOptimal;
		img.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		img.sharingMode = vk::SharingMode::eExclusive;
		img.initialLayout = vk::ImageLayout::eUndefined;
		VmaAllocationCreateInfo alloc{};
		alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
		auto made = this->resources.getAllocator().createImage(img, alloc, nullptr,
			kGridImageNames[plane]);
		if (!made)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 网格纹理 {} 分配失败（RGBA32F 3D {}x{}x{}）", plane,
				input.params.resX, input.params.resY, input.params.resZ)});
		gridImages.push_back(std::move(*made));
	}
	return {};
}

/**
 * 一档烘焙（一条 CB：host→compute barrier → bind heap/shader/push → dispatch →
 * compute→transfer → cells 拷 staging → transfer→host；提交 + waitIdle + 读回）。
 * barrier 三段与绑定序列逐字同 rtgi_probe_impl::dispatchAndReadback（eResourceHeapReadEXT
 * 漏不得——堆读侧排序的实录在那边）；差别只有 push 内容与 staging 选择。
 */
std::expected<BakeCells, Error> RtgiBake::Impl::bakeOnce(const RtgiBakeInput& input,
	uint32_t raysPerProbe, uint32_t counterIndex, VmaBuffer& staging,
	vk::DeviceSize cellBytes, vk::DeviceSize hitBytes, vk::DeviceSize uvBytes,
	const char* label) {
	auto& dev = device.getDevice();
	const uint32_t probeCount = gridProbeCount(input.params);
	// 分块提交：一箱探针一次提交 + waitIdle，避免带直接光阴影射线的全场景单次 dispatch
	// 撞上驱动 watchdog（实测外景 15873 探针 × 1024 射线 + 5.6M 阴影射线会触发 amdgpu
	// ring timeout；同结果按 probeBase 分块逐探针独立、无跨块归约）。块大小只影响提交
	// 次数，不影响任何探针的算术/顺序 ⟹ 落盘与缓存逐位不变。
	constexpr uint32_t kProbeChunk = 2048u;
	const auto& heap = resources.getDescriptorHeap();
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*shader};
	for (uint32_t base = 0u; base < probeCount; base += kProbeChunk) {
		const uint32_t chunkCount = std::min(kProbeChunk, probeCount - base);
		const bool isLast = base + chunkCount >= probeCount;
		auto allocated = dev.allocateCommandBuffers(vk::CommandBufferAllocateInfo{
			*device.getGraphicsCommandPool(), vk::CommandBufferLevel::ePrimary, 1});
		vk::raii::CommandBuffer cmd(std::move(allocated[0]));
		cmd.begin(vk::CommandBufferBeginInfo{vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
		// host 写（首块：描述符/射线/颜色/计数器）与前块 compute 写（原子计数器/前序区块）→
		// 本块 compute 读/写；dst 必须含 eResourceHeapReadEXT（堆读侧排序，同探针段注释）。
		emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eHost
			| vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eHostWrite | vk::AccessFlagBits2::eShaderWrite,
			vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eResourceHeapReadEXT | vk::AccessFlagBits2::eShaderRead
				| vk::AccessFlagBits2::eShaderWrite);
		cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(vk::DeviceAddressRangeEXT{
			heap.getGpuAddress(), heap.getHeapSize()}, 0,
			heap.getReservedSlots() * heap.getDescriptorSize()));
		cmd.bindShadersEXT(stages, handles);
		// 指定初始化（债-118：位置式聚合初始化让"同类型换序"静默不红）。
		// rayStride = 4R 档的每探针步长；低档吃前缀 = 同一批方向（前缀性质的消费点在这里，
		// 推导 → rtgi_bake.cppm::gridGoldenRay）。
		const RtgiProbeGridPush push{
			.probeCount = probeCount,
			.raysPerProbe = raysPerProbe,
			.rayStride = input.params.raysPerProbe * kGridRayMultiplier,
			.instanceCount = input.instanceCount,
			.counterIndex = counterIndex,
			.tMax = input.tMax,
			.rayFlags = kGridRayFlagsNone,
			// 债-172：天空表的形状从 CPU 传（着色器没有第二份几何常数）；哨兵计数固定落在
			// counter[2]（低/高档命中各占 [0]/[1]，见 Impl::counterBuffer 注释）。
			.skyBaseCount = kSkyTableBaseFaces,
			.skyCellsPerBase = kSkyTableCellsPerBase,
			.skyMissIndex = 2u,
			.maskRejectIndex = 3u,  // M1b：alpha-test 拒绝计数
			// 命中面着色（`rtgi_hit_lighting.slang`）：灯数组经 binding 24 读，这里只传头区单灯
			// 回落与 env 强度（天空 SH 未含 intensity）。
			.sunDirection = input.sunDirection,
			.sunColor = input.sunColor,
			.ambient = input.ambient,
				.probeBase = base,
		};
		cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch((chunkCount + 63u) / 64u, 1, 1);
		emitGridBarrier(cmd, vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderWrite, vk::PipelineStageFlagBits2::eTransfer,
			vk::AccessFlagBits2::eTransferRead);
		if (isLast)
			recordGridReadbackCopies(cmd, cellsBuffer, staging, gridSurfaceBuffer,
				stagingSurface, hitBuffer, stagingHits, uvBuffer, stagingUV,
				cellBytes, hitBytes, uvBytes);
		cmd.end();
		if (auto submitted = submitCmdBufferAndWait(dev, cmd, device.getGraphicsQueue(),
			"rtgi", label); !submitted)
			return std::unexpected(std::move(submitted).error());
	}
	BakeCells out;
	out.total.resize(cellBytes / sizeof(float));
	// 债-225：两块 staging 都是 GPU_TO_CPU（非 coherent），读前逐块失效。
	(void)staging.invalidate();
	std::memcpy(out.total.data(), staging.getMappedData(), static_cast<size_t>(cellBytes));
	out.surface.resize(cellBytes / sizeof(float));
	(void)stagingSurface.invalidate();
	std::memcpy(out.surface.data(), stagingSurface.getMappedData(),
		static_cast<size_t>(cellBytes));
	return out;
}

/** 平面 → 9 枚 3D 纹理（实现在 `rtgi_bake:images`：与外部静态场合并共用同一份布局转移）。 */
std::expected<void, Error> RtgiBake::Impl::copyPlanesToImages(const RtgiBakeInput& input,
	bool planesFromTransfer) {
	const GridImageTargets targets{&device, &resources, &planesBuffer, &gridImages};
	return copyGridPlanesToImages(targets, input.params, planesFromTransfer);
}

/** W-C4：初始化前校验（实现在 `:input`，把 run 的代码行/认知复杂度压回护栏下）。 */
std::expected<void, Error> RtgiBake::Impl::preflight(const RtgiBakeInput& input) {
	if (auto err = bakePreflightError(enabled, initialized, input); err.has_value())
		return std::unexpected(std::move(*err));
	return {};
}

/** W-C4：缓存命中尝试（读盘/校验在 cache 分区；命中后装纹理并完成收尾）。 */
std::expected<bool, Error> RtgiBake::Impl::tryInstallCachedGrid(const RtgiBakeInput& input,
	const RtgiGridCachePlan& cache, vk::DeviceSize planeBytes, RtgiBakeCacheHandoff* handoff) {
	if (!cache.enabled)
		return false;
	auto cached = rtgiGridCacheLoad(cache.key, input, cache.cacheDir);
	if (cached.status != RtgiGridCacheReadStatus::Hit)
		return false;
	if (auto hit = installCachedGrid(input, cached.planes, planeBytes); !hit)
		return std::unexpected(std::move(hit).error());
	if (handoff) {
		handoff->cacheHit = true;
		handoff->diffusePlanes = std::move(cached.planes);
		handoff->specular = std::move(cached.specular);
	}
	rtgiGridCacheLogSummary();
	return true;
}

/** W-C4：冷路径成功后写缓存（轮数 0 = F0，轮数 >0 = F_k）并打缓存汇总。 */
void RtgiBake::Impl::storeColdCache(const RtgiBakeInput& input, const RtgiGridCachePlan& cache,
	const std::vector<float>& field, const std::vector<float>& baseline, uint32_t probeCount,
	RtgiBakeCacheHandoff* handoff) {
	// 镜面门开且带 handoff：写盘延后到 RtgiSpecularBake 冷烘之后（一条 v5 缓存同时含两段）。
	const bool deferForSpecular = handoff != nullptr && input.specularEnabled;
	if (cache.enabled) {
		const std::vector<float> planes = input.fieldIterations > 0u
			? packGridFieldPlanes(field, probeCount)
			: packGridFieldPlanes(baseline, probeCount);
		if (handoff)
			handoff->diffusePlanes = planes;
		if (!deferForSpecular)
			(void)rtgiGridCacheStore(cache.key, input, planes, std::nullopt, cache.cacheDir);
	}
	if (!deferForSpecular)
		rtgiGridCacheLogSummary();
}

/**
 * W-C4：缓存命中收尾（不跑 ray query、不跑修正轮、不写诊断文件）。
 * 复用冷路径同一对 `uploadGridPlanes` + `copyPlanesToImages(input, true)` 与同一个
 * `probeLinearFilter` 能力探测点——缓存只替换「最终场平面从哪来」，不另开一条装配路。
 */
std::expected<void, Error> RtgiBake::Impl::installCachedGrid(const RtgiBakeInput& input,
	const std::vector<float>& planes, vk::DeviceSize planeBytes) {
	if (auto uploaded = uploadGridPlanes(device, planesBuffer, planes, planeBytes); !uploaded)
		return std::unexpected(std::move(uploaded).error());
	if (auto copied = copyPlanesToImages(input, true); !copied)
		return copied;
	linearFilterable = probeLinearFilter(device);
	initialized = true;
	return {};
}

/**
 * 冷路径收尾（契约见 Impl 内的声明）：最终场 → planesBuffer → 9 枚 3D 纹理 → 缓存 → initialized。
 * 从 `run` 的 and_then 拆出 = 方案 A 要在 `run` 里加减改动时守住函数代码行红线（不压行数）。
 */
std::expected<void, Error> RtgiBake::Impl::finalizeField(const RtgiBakeInput& input,
	const RtgiGridCachePlan& cache, std::vector<float>&& field,
	const std::vector<float>& baseline, bool emissiveMerged, uint32_t probeCount,
	vk::DeviceSize planeBytes, RtgiBakeCacheHandoff* handoff) {
	// 最终场来源：轮数 > 0 = F_k（field）；否则 = 基准 F0（baseline，已含自发光时是并入后的）。
	// 轮数 > 0 OR 并入自发光（轮数 0 时 F0 已在 host 改动）⟹ planes 由 transfer 上传覆写；
	// 只有「轮数 0 且无自发光」才沿用基准高档 dispatch 写在 planesBuffer 的 F0（逐位不变）。
	const bool planesFromTransfer = input.fieldIterations > 0u || emissiveMerged;
	if (input.fieldIterations > 0u) {
		const std::vector<float> packed = packGridFieldPlanes(field, probeCount);
		if (auto uploaded = uploadGridPlanes(device, planesBuffer, packed, planeBytes); !uploaded)
			return std::unexpected(std::move(uploaded).error());
	} else if (emissiveMerged) {
		const std::vector<float> packed = packGridFieldPlanes(baseline, probeCount);
		if (auto uploaded = uploadGridPlanes(device, planesBuffer, packed, planeBytes); !uploaded)
			return std::unexpected(std::move(uploaded).error());
	}
	if (auto copied = copyPlanesToImages(input, planesFromTransfer); !copied)
		return copied;
	storeColdCache(input, cache, field, baseline, probeCount, handoff);
	initialized = true;
	return {};
}

/**
 * 一次完整烘焙（编排：守卫 → 缓存决策 → 生成射线 → 装配 → 缓存命中即返回 → 两档 dispatch +
 * 读回 → 坏形态出声 → 落盘 → 汇总 → 方案 A 自发光并入 F0 → 多弹射修正轮 → 最终场写回 planes
 * → 平面拷进 9 枚纹理）。函数体刻意只编排、不放算术（先例 RtgiProbe::run；算术全在接口纯函数
 * 与上面的匿名 helper——判据够得着的地方）。
 */
std::expected<void, Error> RtgiBake::run(const RtgiBakeInput& input, RtgiBakeCacheHandoff* handoff) {
	auto& self = *impl;
	if (auto pre = self.preflight(input); !pre)
		return pre;
	// 体场是否已并入自发光：与装配层 `emissiveIncluded` 同条件（输入门 + 样本非空）。
	// 成功路径（缓存命中/冷烘）都保留这一事实，失败时 `initialized=false` ⟹ `traceSlots()`
	// 仍不会把 `volumeFieldReady` 置真。
	self.fieldIncludesEmissive = fieldIncludesEmissiveOf(input);
	const auto& p = input.params;
	const uint32_t probeCount = gridProbeCount(p);
	const vk::DeviceSize rayBytes = sizeof(RtgiProbeRay)
		* static_cast<vk::DeviceSize>(probeCount) * p.raysPerProbe * kGridRayMultiplier;
	const vk::DeviceSize cellBytes = gridCellBytes(probeCount);
	const vk::DeviceSize planeBytes = gridPlaneBytes(probeCount);
	const vk::DeviceSize hitBytes = sizeof(uint32_t)
		* static_cast<vk::DeviceSize>(probeCount) * p.raysPerProbe * kGridRayMultiplier;
	const vk::DeviceSize uvBytes = sizeof(RtgiProbeGridUV)
		* static_cast<vk::DeviceSize>(probeCount) * p.raysPerProbe * kGridRayMultiplier;
	// W-C4：缓存决策（动态几何/显式冷跑/环境禁用/文件内容身份不可读都会出声并旁路）。
	const RtgiGridCachePlan cache = rtgiGridCachePlan(input);
	if (handoff)
		*handoff = RtgiBakeCacheHandoff{.cacheEnabled = cache.enabled, .key = cache.key,
			.cacheDir = cache.cacheDir};
	// ① 射线在 CPU 生成（golden 序列，**RT 原点空间**；决定 B：这批射线逐字节落盘供闭式侧重放，
	//    落盘边界再加回绝对空间 → dumpGridOutputs）。
	const auto rays = gridGenerateRays(p);
	const auto probes = gridProbePositions(p);
	try {
		if (auto prepared = self.prepare(input, rays, rayBytes, cellBytes, planeBytes, hitBytes,
				uvBytes);
			!prepared)
			return prepared;
		if (auto images = self.createGridImages(input); !images)
			return images;
		if (auto hit = self.tryInstallCachedGrid(input, cache, planeBytes, handoff); !hit)
			return std::unexpected(std::move(hit).error());
		else if (*hit)
			return {};
		// ②③ 两档烘焙（各自 submit+waitIdle；低档 = 每探针前 R 条，高档 = 前 4R 条——
		//    同一批方向的前缀，误差单调性判据的比较对象）。
		const uint64_t startA = steadyNowNs();
		auto cellsA = self.bakeOnce(input, p.raysPerProbe, 0u, self.stagingA, cellBytes, hitBytes,
			uvBytes, "rtgi-grid-A");
		if (!cellsA)
			return std::unexpected(std::move(cellsA).error());
		const double msA = toMs(steadyNowNs() - startA);
		const uint64_t startB = steadyNowNs();
		auto cellsB = self.bakeOnce(input, p.raysPerProbe * kGridRayMultiplier, 1u, self.stagingB,
			cellBytes, hitBytes, uvBytes, "rtgi-grid-B");
		if (!cellsB)
			return std::unexpected(std::move(cellsB).error());
		const double msB = toMs(steadyNowNs() - startB);
		// 债-225：以下四块常驻映射都是 GPU_TO_CPU（非 coherent），各自读前失效。
		(void)self.counterBuffer.invalidate();
		const auto* counters =
			static_cast<const RtgiProbeGridCounter*>(self.counterBuffer.getMappedData());
		const uint32_t hitsA = counters[0].hits;
		const uint32_t hitsB = counters[1].hits;
		const uint32_t skyMisses = counters[2].hits;
		const uint32_t maskRejects = counters[3].hits;
		// 🔴 债-172 接线级红线：定位哨兵非 0 = 天空表与方向集对不上，miss 会**静默退化成 0**
		// （正是本债要修的形态）。宁可让装配层炸掉，也不许把"天空不在"当读数交上去。
		if (skyMisses != 0u)
			return std::unexpected(Error{ErrorCode::VulkanError, fmt::format(
				"rtgi: 天空定位哨兵 {} 次（两档合计）——表/方向集不匹配，"
				"miss 已退化成全黑，拒绝交付坏网格", skyMisses)});
		// 逐射线命中读回（stagingHits = 高档全量；低档判据读前缀，同一批射线）。
		std::vector<uint32_t> hitInst(hitBytes / sizeof(uint32_t));
		(void)self.stagingHits.invalidate();
		std::memcpy(hitInst.data(), self.stagingHits.getMappedData(),
			static_cast<size_t>(hitBytes));
		// M1a：UV 通路读回（stagingUV = 高档全量，与 hits 同序）。
		std::vector<RtgiProbeGridUV> uvRecs(uvBytes / sizeof(RtgiProbeGridUV));
		(void)self.stagingUV.invalidate();
		std::memcpy(uvRecs.data(), self.stagingUV.getMappedData(), static_cast<size_t>(uvBytes));
		// ④ 坏形态先出声再落盘（NaN = 求交/归一化坏了；全零 = 追交/加权没跑——落一份
		//    "看起来新鲜"的坏网格正是 §1.8 点名的最贵错法，WARN 必须比文件先到人眼）。
		// M1b 自检：GPU 接受的表面必须不透明（第二份数据 = CPU 侧 alpha 平面；抓不住的形态
		// 写在契约里）。违例 = 交付坏网格，先炸再落盘——落一份"看起来新鲜"的坏产物正是 §1.8。
		const MaskAlphaCheck alphaCheck = maskAlphaSelfCheck(uvRecs, input.instanceMasks,
			input.maskAlphaMaps);
		if (const auto issue = maskAlphaIssue(alphaCheck); !issue.empty())
			return std::unexpected(Error{ErrorCode::VulkanError, issue});
		logMaskAlpha(alphaCheck);
		logGridHealth(cellsB->total, probeCount, hitsB);
		// ⑤ 决定 E 的能力读数（实现住 `:gpu` 分区）
		self.linearFilterable = probeLinearFilter(self.device);
		// M1b 对拍：逐实例判定/拒绝读回（同 counter 的读法，waitIdle 之后直读常驻映射）。
		(void)self.maskStatBuffer.invalidate();
		const auto* maskStatRaw = static_cast<const RtgiProbeGridMaskStat*>(
			self.maskStatBuffer.getMappedData());
		const std::vector<RtgiProbeGridMaskStat> maskStats(maskStatRaw,
			maskStatRaw + input.instanceCount);
		const bool maskDumped = dumpMaskStats(maskStats, input.instanceMasks);
		const auto dumped = dumpGridOutputs(p, input.rtOrigin, probes, rays, hitInst, uvRecs,
			cellsA->total, cellsA->surface, cellsB->total, cellsB->surface);
		if (!dumped.failed.empty() && KDXLogger::getInstance())
			KDXLogger::getInstance()->warn("rtgi: grid 落盘失败（{}）——闭式对拍没东西可读，"
				"检查 CWD 可写", dumped.failed);
		logMaskStats(maskStats, input.instanceMasks, maskDumped);
		logGridSummary(p, probeCount, hitsA, hitsB, maskRejects, self.linearFilterable, msA, msB,
			rayBytes,
			cellBytes, planeBytes, dumped, input.debugEmitRgbCycle);
		// ⑥ 方案 A：自发光场前置并入 F0（仅在冷烘路径：缓存命中已在上面提前返回，条目里
		//    已含并入后的最终场 ⟹ 完全跳过 `RtgiEmissiveBake`）。放在全部基准读数读走之后、
		//    修正轮之前：门关/无样本 = 首行返回 false（零回调/零上传，逐位同旧路径）；
		//    门开有样本 = F0 += S_emit，且轮数 > 0 时先把 F0^new 回传 GPU `cellsBuffer`
		//    （第 1 轮从 GPU cells 拷进 fieldPrev ⟹ C1 = T(F0^new) 才含自发光 1..k 弹射）。
		//    上下文只带指针（修正分区的定义住 `:field`：Impl 的定义在非接口分区 :impl，
		//    别的分区按名字 import 不到它 → rtgi_bake_field.cppm 文件头）。
		const FieldRoundTargets fieldTargets{&self.device, &self.resources, &*self.shader,
			&self.cellsBuffer, &self.fieldPrevBuffer, &self.stagingB};
		auto emissive = mergeEmissiveIntoBaseline(fieldTargets, input, cellsB->total, cellBytes);
		if (!emissive)
			return std::unexpected(std::move(emissive).error());
		const bool emissiveMerged = *emissive;
		// ⑦ W-C2b：多弹射 Neumann 修正轮（默认 0 轮 = `bakeFieldRounds` 首行早退：零 dispatch、
		//    零落盘、零日志，基准产物与三枚锚逐位不变）。每轮读上一轮场、写本轮修正量 C_k；
		//    宿主累加 F_k = F(k−1) + C_k 并落盘。
		//    W-C3a + 方案 A：最终场打包写回 `planesBuffer`（`uploadGridPlanes`）并
		//    `copyPlanesToImages` 装入 9 枚 3D 纹理（收尾住 `finalizeField`）。
		return bakeFieldRounds(fieldTargets, input, cellsB->total, cellBytes)
			.and_then([&](std::vector<float>&& field) -> std::expected<void, Error> {
				return self.finalizeField(input, cache, std::move(field), cellsB->total,
					emissiveMerged, probeCount, planeBytes, handoff);
			});
	} catch (const vk::SystemError& e) {
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙运行抛 vk 异常：{}", e.what())});
	} catch (const std::runtime_error& e) {
		// makeMappedCompute 的构造期抛（SPV 加载失败 / binding 名解析失败 / 未申报 hazard）。
		return std::unexpected(Error{ErrorCode::VulkanError,
			fmt::format("rtgi: 网格烘焙装配失败：{}", e.what())});
	}
}

bool RtgiBake::consumable() const {
	return impl->initialized && impl->linearFilterable;
}

std::optional<RtgiTraceSlots> RtgiBake::traceSlots() const {
	// 判据 = initialized 而非 trace.has_value()，理由逐字见接口注释（"半程失败的烘焙不许被
	// 实时侧接成一次正常运行"）。
	if (!impl->initialized)
		return std::nullopt;
	RtgiTraceSlots out = *impl->trace;
	out.volumeFieldReady = consumable();
	out.volumeFieldIncludesEmissive = out.volumeFieldReady && impl->fieldIncludesEmissive;
	return out;
}

RtgiBake::RtgiBake(Knodax::DeviceContext& device, Knodax::Resources& resources)
	: impl(std::make_unique<Impl>(device, resources, device.rtgiEnabled())) {}

RtgiBake::~RtgiBake() {
	// 销毁交给成员析构（顺序见 Impl 头注释）。run 从未成功过 = 什么都没建，析构全空转。
}

}  // namespace Knodax
