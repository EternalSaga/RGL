module;
#include <fmt/format.h>  // 抛错消息与启动行（接口 unit 不碰 fmt）
module ddgi_passes:impl;

/**
 * `ddgi_passes` 的实现分区（接口 unit 因此不含 raii 成员之外的任何装配细节；先例
 * `rtgi_realtime:impl` / `rtgi_bake:impl` 的 pImpl-less 形态——三个类成员都太少，不再套一层 Impl）。
 *
 * 拆成接口 + 实现两个 unit 的实际收益 = 编译并行度与 BMI 体积：接口 unit 被 `main:scene`
 * import，把 `makeMappedCompute` 的装配体留在实现 unit，接口侧只看见三个类声明。
 */
import ddgi_passes;
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kDdgi* 契约常量 + resolveRgFormat + RtgiStorageTarget/RtgiHistoryTarget
import scene_data;
import rtgi_bake;
import env_sh;   // kSkyTableBaseFaces / kSkyTableCellsPerBase
import shader;
import compute_registry;
import compute_push_types_generated;

namespace RGL {

namespace {

/**
 * `ddgi_trace` 的射线远界**占位值**（米）。
 *
 * 🔴 这不是调定值，是**从 `rtgi_realtime_impl.cppm` 同一条债里继承的占位**（那边的原文注释列了
 * 两个后果：大场景漏近处几何、小场景白遍历）。为什么不在这里顺手修：正确来源是场景包围半径
 * （`SceneBounds.radius`），而 DDGI 的射线远界与实时屏幕空间链的**不必相同**——探针要的是
 * 「这个方向多远处开始算天空」，那是个画质参数而不是场景常量。M2 调参那一刀一起定。
 */
constexpr float kDdgiTraceTMaxPlaceholder = 1000.0f;

/** 装配失败统一构造。 */
[[noreturn]] void refuseDdgi(std::string message) {
	throw std::runtime_error(fmt::format("ddgi: {}", std::move(message)));
}

/** 把 push 里的旋转四元数摊成四个 float 字段（生成物是标量字段，没有 vec4 成员）。
 *  三个重载各收一种 push 类型（`auto&` 反而会把任何 struct 都收下，失去「只有这三条 pass
 *  吃旋转」的编译期约束）。局部量用 `auto` 而不是 `glm::vec4`：本模块不 include glm，
 *  而 `ddgiRayRotation` 的返回类型由 ddgi_volume 决定，命名它 = 把那个类型变成第二个依赖面。 */
void fillRotation(auto& push, uint32_t frame) {
	const auto q = ddgiRayRotation(frame);
	push.rotationX = q.x;
	push.rotationY = q.y;
	push.rotationZ = q.z;
	push.rotationW = q.w;
}

/** 绑 shader object + 填 push + 发 dispatch（三个 record 逐字同一段，只有 push 类型不同）。 */
void dispatchCompute(vk::raii::CommandBuffer& cmd, const vk::raii::ShaderEXT& shader,
	const void* push, size_t pushBytes, const std::array<uint32_t, 3>& groups) {
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(push, pushBytes)));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace

// ── ddgi_trace ─────────────────────────────────────────────────────────────────────────────

DdgiTrace::DdgiTrace(DeviceContext& device, Resources& resources, RtgiBake& bake,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t rayDataSlot,
	uint32_t probeSlot, const RtgiHistoryTarget& irrHistTarget,
	const RtgiHistoryTarget& distHistTarget, const DdgiVolumeDesc& volume, bool enabled)
	: rtCache(rtCache) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零日志）。出厂锚逐位不变由这条构造性保证。
	if (!enabled)
		return;
	// 借来的输入槽：烘焙的 TLAS / 颜色表 / 两张天空表 / 实例几何表。nullopt = 门关 / 从未 run /
	// 烘焙失败。装配层已经先查过一次（`ddgiCheckEnabled` 的第三条判据），这里是第二道：本构造函数的契约是
	// 「门开就必须成功，否则抛」，不许拿 0 号槽去烘 shader object。
	const auto slots = bake.traceSlots();
	if (!slots)
		refuseDdgi("traceSlots() 无值——烘焙没跑或失败（DDGI trace 复用烘焙持有的 TLAS/颜色表/"
			"天空表/实例几何表，另建一份就是第二个真相源，且逐帧 refit 打进的是烘焙那枚描述符背后的句柄）");
	probeCount = static_cast<uint32_t>(volume.probeCount);
	instanceCount = slots->instanceCount;
	shadowTMaxDir = static_cast<float>(ddgiShadowRayTMaxDir(volume));
	irrHistGeneration = irrHistTarget.generation;
	distHistGeneration = distHistTarget.generation;
	rayExtent = vk::Extent2D{static_cast<uint32_t>(kRaysPerProbe),
		static_cast<uint32_t>(volume.probeCount)};

	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_tlas", HeapSlot{slots->tlas}},
		{"g_colors", HeapSlot{slots->colors}},
		{"g_skyCells", HeapSlot{slots->skyCells}},
		{"g_skyBase", HeapSlot{slots->skyBase}},
		{"g_out", HeapSlot{rayDataSlot}},
		// M1-C 三条：实例几何表（烘焙持有，解命中法向）+ 两张上一帧的 history（递归项）。
		// 探针数据与两条 blend 用**同一枚 buffer**、各自的 binding 号（号不同 = 各自的资源声明）。
		{"g_instances", HeapSlot{slots->instances}},
		{"g_irrHist", HeapSlot{irrHistTarget.sampled}},
		{"g_distHist", HeapSlot{distHistTarget.sampled}},
		{"g_probeData", HeapSlot{probeSlot}},
		// 灯数组（binding 24）= 与 light.frag **同一枚** UBO 子范围槽，不另建第二份灯表。
		{"lightArray", HeapSlot{sceneData.lightSlot()}},
		// scene header（binding 22）：M1-C 起本 pass 会读它——`readLightCount() == 0` 时回落
		// 头单灯（`readSceneLight()`，逐字同 pbr.slang 那条）。之前它不在 SPV 接口里（没被读）
		// 就不用映射，而 descriptor heap 的 VU 是「接口里**每一个**变量都要有 mapping」⟹ 一旦
		// 读了就必须给槽（实测：不给 = vkCreateShadersEXT 直接 VVL 报错并点名 sceneHeader）。
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/ddgi_trace.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		// 这行是任务书要的「三条 pass 在图里」的辨识读数之一（第三条在 blend_distance 那行）。
		// 数字全部现算自 volume 与 ddgi_volume 的常量，不抄字面量。
		logger->info("ddgi: trace {} 枚探针 × {} 射线（固定 {} / 旋转 {}）= {} 线程/帧，"
			"ray_data {}x{} storage slot {}（探针 {}x{}x{}，spacing {:.2f},{:.2f},{:.2f}）"
			"命中着色 = 直接光 + 递归：实例 {} 条 / 阴影偏置 {} 远界 {} / 能量上限 {}",
			volume.probeCount, kRaysPerProbe, kFixedRays, kRaysPerProbe - kFixedRays,
			volume.rayDataCount, kRaysPerProbe, volume.probeCount, rayDataSlot,
			volume.counts.x, volume.counts.y, volume.counts.z,
			volume.spacing.x, volume.spacing.y, volume.spacing.z,
			instanceCount, kShadowNormalBias, shadowTMaxDir, kAlbedoEnergyCap);
}

void DdgiTrace::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D) {
	// 尺寸逐帧取执行器给的（构造期缓存在 resize 后就是两个真相源）。DDGI 的 ray_data 是独立
	// extent、不随窗口变，但这条纪律不因此豁免：图集尺寸将来要能跟着网格分辨率走
	// （docs/ddgi_plan.md §7 M4 的滚动体积），那时这里若用构造期缓存就会静默错位。
	rayExtent = sizeExtent;
	// 历史有效性：两张 hist **都**没换代才算有效（任一张换了，递归项读到的就是「一半新一半旧」
	// 的图集，而切比雪夫用的距离图与辐照度图不同代 = 可见性判据整体错位，比"没有历史"更糟）。
	// 判据本体逐字同 `DdgiBlendIrradiance::record`（generation 变了 = 图被重建，内容未定义）。
	const auto* irrHist = rtCache.find(std::string{kDdgiIrradianceHistName});
	const uint64_t irrGeneration = irrHist == nullptr ? 0u : irrHist->generation;
	const auto* distHist = rtCache.find(std::string{kDdgiDistanceHistName});
	const uint64_t distGeneration = distHist == nullptr ? 0u : distHist->generation;
	const bool histSameImage = irrGeneration == irrHistGeneration
		&& distGeneration == distHistGeneration;
	irrHistGeneration = irrGeneration;
	distHistGeneration = distGeneration;

	DdgiTracePush push{
		.frameIndex = frameIndex,
		.probeCount = probeCount,
		.raysPerProbe = static_cast<uint32_t>(kRaysPerProbe),
		.numRaysFixed = static_cast<uint32_t>(kFixedRays),
		.skyBaseCount = kSkyTableBaseFaces,
		.skyCellsPerBase = kSkyTableCellsPerBase,
		.instanceCount = instanceCount,
		// 🔴 首帧 / 换代帧 = 0 ⟹ shader 里递归项整项按 0（未定义的历史被 hysteresis 放大成
		// ~33 帧的错，见 `DdgiTrace` 类头那条）。这一格**必须**填：漏填 = 聚合初始化静默零初始化
		// = 永远丢弃递归项，而 errors=0（同 §8.8 那一类，见 blend_irradiance 那条长注释）。
		.historyValid = (frameIndex > 0u && histSameImage) ? 1u : 0u,
		.tMax = kDdgiTraceTMaxPlaceholder,
		.shadowTMin = kShadowRayTMin,
		.shadowTMaxDir = shadowTMaxDir,
		.shadowNormalBias = kShadowNormalBias,
		.albedoClamp = kAlbedoEnergyCap,
	};
	fillRotation(push, frameIndex);
	dispatchCompute(cmd, *shader, &push, sizeof(push), groups);
	++frameIndex;
}

// ── ddgi_blend_irradiance ──────────────────────────────────────────────────────────────────

DdgiBlendIrradiance::DdgiBlendIrradiance(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t rayDataSlot,
	uint32_t probeSlot, uint32_t outSlot, const RtgiHistoryTarget& histTarget,
	const DdgiVolumeDesc& volume, bool enabled) : rtCache(rtCache) {
	if (!enabled)
		return;
	atlasExtent = vk::Extent2D{static_cast<uint32_t>(volume.irradianceAtlas.x),
		static_cast<uint32_t>(volume.irradianceAtlas.y)};
	probeCount = static_cast<uint32_t>(volume.probeCount);
	histGeneration = histTarget.generation;

	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_rays", HeapSlot{rayDataSlot}},
		{"g_probeData", HeapSlot{probeSlot}},
		{"g_hist", HeapSlot{histTarget.sampled}},
		{"g_out", HeapSlot{outSlot}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/ddgi_blend_irradiance.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("ddgi: blend_irradiance 图集 {}x{} / workgroup {}x{}（一组 = 一枚探针，"
			"累加跳过前 {} 根固定射线，hysteresis {}）storage slot {} / hist slot {}",
			atlasExtent.width, atlasExtent.height, kIrradianceTexels, kIrradianceTexels,
			kIrradianceBlendStartRay, kHysteresis, outSlot, histTarget.sampled);
}

void DdgiBlendIrradiance::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D) {
	atlasExtent = sizeExtent;
	// 历史换代判据（类头那条 ②）：generation 变了 = 图被重建，新图内容未定义 ⟹ 本帧历史不可用。
	// 只看这一帧相对上一帧的变化，读完就更新读数（逐字同 `RtgiTemporal::record`）。
	const auto* hist = rtCache.find(std::string{kDdgiIrradianceHistName});
	const uint64_t generation = hist == nullptr ? 0u : hist->generation;
	const bool histSameImage = generation == histGeneration;
	histGeneration = generation;

	DdgiBlendIrradiancePush push{
		.atlasW = atlasExtent.width,
		.atlasH = atlasExtent.height,
		.raysPerProbe = static_cast<uint32_t>(kRaysPerProbe),
		.blendStartRay = static_cast<uint32_t>(kIrradianceBlendStartRay),
		.numRaysFixed = static_cast<uint32_t>(kFixedRays),
		.numTexels = static_cast<uint32_t>(kIrradianceTexels),
		.interiorTexels = static_cast<uint32_t>(kIrradianceInterior),
		.probeCount = probeCount,
		.historyValid = (frameIndex > 0u && histSameImage) ? 1u : 0u,
		.pad0 = 0u,
		.hysteresis = kHysteresis,
		.irradianceThreshold = kIrradianceThreshold,
		.brightnessThreshold = kBrightnessThreshold,
		.hysteresisDrop = kHysteresisDrop,
		.deltaScale = kDeltaScale,
		// 🔴 阈值比较域（原 `pad1` 那格）。这一格**必须**填：漏填 = 聚合初始化静默零初始化
		// → shader 里 `1/0` = inf → `pow(E, inf)` 恒 0/NaN → 两枚阈值全部失效，而 errors=0
		// （与 docs/ddgi_plan.md §8.8 那次「拼块列表漏三条」同一类，编译器那一条警告
		// `-Wmissing-designated-field-initializers` 在本项目是**显式关掉**的，见 CMakeLists.txt:19）。
		.irradianceGamma = kIrradianceEncodingGamma,
	};
	fillRotation(push, frameIndex);
	dispatchCompute(cmd, *shader, &push, sizeof(push), groups);
	++frameIndex;
}

// ── ddgi_blend_distance ────────────────────────────────────────────────────────────────────

DdgiBlendDistance::DdgiBlendDistance(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t rayDataSlot,
	uint32_t probeSlot, uint32_t outSlot, const RtgiHistoryTarget& histTarget,
	const DdgiVolumeDesc& volume, bool enabled) : rtCache(rtCache) {
	if (!enabled)
		return;
	atlasExtent = vk::Extent2D{static_cast<uint32_t>(volume.distanceAtlas.x),
		static_cast<uint32_t>(volume.distanceAtlas.y)};
	probeCount = static_cast<uint32_t>(volume.probeCount);
	histGeneration = histTarget.generation;
	maxRayDistance = static_cast<float>(ddgiMaxRayDistance(volume));

	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_rays", HeapSlot{rayDataSlot}},
		{"g_probeData", HeapSlot{probeSlot}},
		{"g_hist", HeapSlot{histTarget.sampled}},
		{"g_out", HeapSlot{outSlot}},
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/ddgi_blend_distance.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));

	if (auto* logger = RLLogger::getInstance())
		logger->info("ddgi: blend_distance 图集 {}x{} / workgroup {}x{}（一组 = 一枚探针，"
			"权重 pow(cos,{})，距离截断 {:.2f}，hysteresis {}）storage slot {} / hist slot {}",
			atlasExtent.width, atlasExtent.height, kDistanceTexels, kDistanceTexels,
			kDistanceExponent, maxRayDistance, kHysteresis, outSlot, histTarget.sampled);
}

void DdgiBlendDistance::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent, vk::Extent2D) {
	atlasExtent = sizeExtent;
	const auto* hist = rtCache.find(std::string{kDdgiDistanceHistName});
	const uint64_t generation = hist == nullptr ? 0u : hist->generation;
	const bool histSameImage = generation == histGeneration;
	histGeneration = generation;

	DdgiBlendDistancePush push{
		.atlasW = atlasExtent.width,
		.atlasH = atlasExtent.height,
		.raysPerProbe = static_cast<uint32_t>(kRaysPerProbe),
		.numRaysFixed = static_cast<uint32_t>(kFixedRays),
		.numTexels = static_cast<uint32_t>(kDistanceTexels),
		.interiorTexels = static_cast<uint32_t>(kDistanceInterior),
		.probeCount = probeCount,
		.historyValid = (frameIndex > 0u && histSameImage) ? 1u : 0u,
		.hysteresis = kHysteresis,
		.distanceExponent = kDistanceExponent,
		.maxRayDistance = maxRayDistance,
		.pad0 = 0u,
	};
	fillRotation(push, frameIndex);
	dispatchCompute(cmd, *shader, &push, sizeof(push), groups);
	++frameIndex;
}

}  // namespace RGL
