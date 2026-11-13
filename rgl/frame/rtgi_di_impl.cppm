module;
#include <fmt/format.h>  // 抛错消息与启动行（接口 unit 不碰 fmt）
module rtgi_di:impl;

/**
 * `RtgiDiInitial` / `RtgiDiTemporal` / `RtgiDiSpatial` / `RtgiDiFinal` 的实现分区（接口 unit
 * 因此不含 `makeMappedCompute` 的装配体；先例 `rtgi_restir:impl` / `rtgi_realtime:impl`）。
 */

import rtgi_di;
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRtgiDi*Name / ensureRtgiDiStorageSlot / ensureRtgiDiHistorySlot
import scene_data;
import shader;
import compute_registry;
import compute_push_types_generated;  // RtgiDiInitial/Temporal/Spatial/Final Push
import lights_types_generated;       // kDiLightMaxLights（push.maxLights）
import rtgi_restir_offsets;          // createRestirNeighborOffsetTable（spatial 的自有 buffer）

namespace RGL {

namespace {

/** DI 装配失败统一构造（消息前缀点名词，逐字同 `refuseRtgiRestir` 的形态）。 */
[[noreturn]] void refuseRtgiDi(std::string message) {
	throw std::runtime_error(fmt::format("rtgi di: {}", std::move(message)));
}

/**
 * 一组全分辨率 DI storage 图（reservoir / 表面历史两档共用）：按名 + 格式名一起 ensure。
 * 一次要全领到（少一张 = 节点体拿 0 号槽烘 shader object，VVL 未必响）。
 */
template <size_t N>
std::array<RtgiStorageTarget, N> ensureDiStorages(RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, std::span<const std::string_view> names,
		std::string_view formatName) {
	std::array<RtgiStorageTarget, N> out{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRtgiDiStorageSlot(rtCache, renderExtent, names[i], formatName);
		if (!target)
			refuseRtgiDi(fmt::format("{} RT 创建失败：{}", names[i], target.error().describe()));
		out[i] = *target;
	}
	return out;
}

/**
 * 一组全分辨率 DI **历史**图（`history = true`、无 storage）：按名 + 格式名一起 ensure。
 * @return 各张的 sampled 槽 + generation（按 `names` 顺序；generation 是换代判据的读数本体）
 */
template <size_t N>
std::pair<std::array<uint32_t, N>, std::array<uint64_t, N>> ensureDiHistories(
		RenderTargetCache& rtCache, vk::Extent2D renderExtent,
		std::span<const std::string_view> names, std::string_view formatName) {
	std::array<uint32_t, N> sampled{};
	std::array<uint64_t, N> generations{};
	for (size_t i = 0; i < N; ++i) {
		auto target = ensureRtgiDiHistorySlot(rtCache, renderExtent, names[i], formatName);
		if (!target)
			refuseRtgiDi(fmt::format("{} RT 创建失败：{}", names[i], target.error().describe()));
		sampled[i] = target->sampled;
		generations[i] = target->generation;
	}
	return {sampled, generations};
}

constexpr std::array<std::string_view, 2> kDiResNames{kRtgiDiRes0Name, kRtgiDiRes1Name};
constexpr std::array<std::string_view, 2> kDiTmpResNames{kRtgiDiTmpRes0Name,
	kRtgiDiTmpRes1Name};
constexpr std::array<std::string_view, 2> kDiSurfNames{kRtgiDiSurf0Name, kRtgiDiSurf1Name};
constexpr std::array<std::string_view, 2> kDiSpatialResNames{kRtgiDiSpatialRes0Name,
	kRtgiDiSpatialRes1Name};
constexpr std::array<std::string_view, 2> kDiShadeResNames{kRtgiDiShadeRes0Name,
	kRtgiDiShadeRes1Name};

// ── 沸腾过滤（规格默认档；装配层常量；DI 与 GI 各成链，**不接** GI 的
//    `rtgi.boiling_filter` 配置键 —— 与窗长 20 同一条处置）──
// 🔴 旧的 `kDiEnablePermutationSampling` 已删：置换采样随"换回论文口径的单像素重投影"一起
//    下线（规格 §9 偏离表）。push 里的 `enablePermutationSampling` 字段**保留**（布局稳定），
//    见 `RtgiDiTemporal::record` 的赋值处。
// boiling filter：默认档 = 开 + strength 0.2 ⟹ 阈值 10/0.2 − 9 = **41×**。
constexpr uint32_t kDiBoilingEnabled = 1u;
constexpr float kDiBoilingStrength = 0.2f;
constexpr std::array<std::string_view, 2> kDiHistResNames{kRtgiDiHistRes0Name,
	kRtgiDiHistRes1Name};
constexpr std::array<std::string_view, 2> kDiSurfHistNames{kRtgiDiSurfHist0Name,
	kRtgiDiSurfHist1Name};
/// 四张历史图的**换代判据**名单（两张 reservoir + 两张表面历史）：任一代变都算换代。
constexpr std::array<std::string_view, 4> kDiAllHistNames{kRtgiDiHistRes0Name,
	kRtgiDiHistRes1Name, kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name};

}  // namespace

RtgiDiInitial::RtgiDiInitial(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t tlasSlot,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t diLightSlot, vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配 / 零 shader object / 零日志），与同链其余类逐字同一条构造性保证。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// Stage 4a：输出 = 两张 finalized reservoir（moment 档）+ 两张本帧表面历史（signal 档）。
	const auto res = ensureDiStorages<2>(rtCache, renderExtent, kDiResNames, kRtgiDiReservoirFormat);
	const auto surf = ensureDiStorages<2>(rtCache, renderExtent, kDiSurfNames, kRtgiSignalFormat);

	// 只映射 SPV 真声明的 11 条（0..9 + sceneHeader）。`import lights` 的 24 号 lightArray
	// 本 pass 不读（DI 灯源 = binding 5），未引用即死代码消除 ⟹ 不给它烘 mapping。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{res[0].storage}},
		{"g_outRes1", HeapSlot{res[1].storage}},
		{"g_outSurf0", HeapSlot{surf[0].storage}},
		{"g_outSurf1", HeapSlot{surf[1].storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_initial.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di initial full-res {}x{} / workgroup 8x8（TLAS slot {} / DI lights slot {} / "
			"res0 {} res1 {} / surf0 {} surf1 {}；Stage 4c-1 写 finalized reservoir + "
			"表面历史 surf0=(P,valid) / surf1=(N,viewDepth)）",
			fullExtent.width, fullExtent.height, tlasSlot, diLightSlot, res[0].storage,
			res[1].storage, surf[0].storage, surf[1].storage);
}

void RtgiDiInitial::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	// 输出全分辨率 ⟹ sizeExtent 就是 fullExtent；renderExtent 留作 push 的 uv/守卫基准
	// （两者同值，分开取是为了与链上其余节点同样的“守卫尺寸 vs 渲染尺寸”区分）。
	fullExtent = sizeExtent;
	const RtgiDiInitialPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.frameIndex = frameIndex,
		.maxLights = kDiLightMaxLights,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

RtgiDiTemporal::RtgiDiTemporal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t diLightSlot,
	vk::Extent2D renderExtent, uint32_t maxHistoryLengthValue, bool enabled)
	: resources(resources), rtCache(rtCache), maxHistoryLength(maxHistoryLengthValue) {
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 输出 = tmp reservoir（storage）；输入 = 本帧 reservoir（sampled）+ 两组历史（sampled）。
	const auto cur = ensureDiStorages<2>(rtCache, renderExtent, kDiResNames, kRtgiDiReservoirFormat);
	const auto tmp = ensureDiStorages<2>(rtCache, renderExtent, kDiTmpResNames, kRtgiDiReservoirFormat);
	const auto [hist, histGeneration] = ensureDiHistories<2>(rtCache, renderExtent,
		kDiHistResNames, kRtgiDiReservoirFormat);
	const auto [surfHist, surfHistGeneration] = ensureDiHistories<2>(rtCache, renderExtent,
		kDiSurfHistNames, kRtgiSignalFormat);
	for (size_t i = 0; i < histGeneration.size(); ++i)
		histGenerations[i] = histGeneration[i];
	for (size_t i = 0; i < surfHistGeneration.size(); ++i)
		histGenerations[histGeneration.size() + i] = surfHistGeneration[i];
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_curRes0", HeapSlot{cur[0].sampled}},
		{"g_curRes1", HeapSlot{cur[1].sampled}},
		{"g_histRes0", HeapSlot{hist[0]}},
		{"g_histRes1", HeapSlot{hist[1]}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_histSurf0", HeapSlot{surfHist[0]}},
		{"g_histSurf1", HeapSlot{surfHist[1]}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{tmp[0].storage}},
		{"g_outRes1", HeapSlot{tmp[1].storage}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di temporal full-res {}x{} / workgroup 8x8 / 历史窗长 {} / "
			"**单像素重投影（论文口径：`prevPos` 是唯一候选，不做 9 邻域搜索、无 permutation）"
			" + M 钳制（窗长×cur.M，上限 0x3fff）+ basic bias correction + "
			"spatialDistance 累加（单像素下恒 +0）+ 灯身份 hash 兜底 + "
			"boiling filter（strength {:.2f} ⟹ 阈值 {:.0f}×）**"
			"（cur sampled {} {} / hist sampled {} {} / surfHist {} {} / DI lights slot {} / "
			"tmp {} {}；论文口径，0 射线）",
			fullExtent.width, fullExtent.height, maxHistoryLength,
			static_cast<double>(kDiBoilingStrength),
			10.0 / static_cast<double>(kDiBoilingStrength) - 9.0, cur[0].sampled,
			cur[1].sampled, hist[0], hist[1], surfHist[0], surfHist[1], diLightSlot,
			tmp[0].storage, tmp[1].storage);
}

void RtgiDiTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	// 换代判据（与 `restir_temporal` / `rtgi_temporal` 同一条）：四张历史图必须同新旧，
	// 任一代变都算换代（新图内容未定义）。首帧（frameIndex 0）也没有上一帧。
	bool histSameImage = frameIndex > 0u;
	for (size_t i = 0; i < kDiAllHistNames.size(); ++i) {
		const auto* rt = rtCache.find(std::string{std::string{kDiAllHistNames[i]}.c_str()});
		const uint64_t generation = rt == nullptr ? 0u : rt->generation;
		histSameImage = histSameImage && generation == histGenerations[i];
		histGenerations[i] = generation;
	}
	// 灯集合**内容** hash（Stage 4c-2）：历史 reservoir 存的是**灯索引**，本仓没有灯索引
	// 翻译表（规格 §9 第 13 行：identity + 灯身份 hash）⟹ 灯集合内容一变，旧索引可能指到
	// 别的灯。兜底 = 丢一帧历史（下一帧从 initial 重新累积）。偏离不是对齐，见
	// docs/restir_di_plan.md。
	const uint32_t diLightHash = resources.diLightContentHash();
	const uint32_t previousLightHash = lastDiLightHash;
	const bool lightsChanged = previousLightHash != 0u && diLightHash != previousLightHash;
	lastDiLightHash = diLightHash;
	if (lightsChanged) {
		if (auto* logger = RLLogger::getInstance())
			logger->info("rtgi: di temporal 灯集合内容变化（hash {} → {}）→ 本帧历史重置"
				"（本仓没有灯索引翻译表，选择丢一帧历史）",
				previousLightHash, diLightHash);
	}
	const RtgiDiTemporalPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.frameIndex = frameIndex,
		.maxHistoryLength = maxHistoryLength,
		.historyValid = (histSameImage && !lightsChanged) ? 1u : 0u,
		.enablePermutationSampling = 0u,  // 本仓不消费（置换采样已删除）；字段保留只为布局稳定
		.boilingEnabled = kDiBoilingEnabled,
		.boilingStrength = kDiBoilingStrength,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

RtgiDiSpatial::RtgiDiSpatial(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t depthSlot,
	uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t diLightSlot,
	vk::Extent2D renderExtent, bool pairwise, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零偏移表、零 shader object、零日志）。
	if (!enabled)
		return;
	biasCorrectionMode = pairwise ? 1u : 0u;
	fullExtent = renderExtent;
	// 输入 = temporal 的 tmp（sampled）；输出 = spatial 自己的两张（storage）。
	const auto tmp = ensureDiStorages<2>(rtCache, renderExtent, kDiTmpResNames,
		kRtgiDiReservoirFormat);
	const auto spatial = ensureDiStorages<2>(rtCache, renderExtent, kDiSpatialResNames,
		kRtgiDiReservoirFormat);

	// 🔴 自有资源：邻居偏移表**必须**在 shader.emplace 之前（描述符存的是 BDA，不是对象）。
	// 成员声明序（表在 shader 之前）已把逆序析构钉住；这里的构造序与它一致。
	neighborOffsets = createRestirNeighborOffsetTable(device, resources);

	// 只映射 SPV 真声明的 12 条（0..9 + sceneHeader）。`import lights` 的 24 号 lightArray
	// 本 pass 不读（DI 灯源 = binding 6），未引用即死代码消除 ⟹ 不给它烘 mapping。
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_src0", HeapSlot{tmp[0].sampled}},
		{"g_src1", HeapSlot{tmp[1].sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{spatial[0].storage}},
		{"g_outRes1", HeapSlot{spatial[1].storage}},
		{"g_neighborOffsets", HeapSlot{neighborOffsets.slot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_spatial.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di spatial full-res {}x{} / workgroup 8x8 / **邻居 1 样本 / 半径 32 / "
			"boost 8 / targetHistoryLength 0 / discountNaiveSamples 1**"
			"（全是标准 DI 默认；targetHistoryLength=0 ⟹ boost 不触发。实际最大偏移 = floor(0.9999 × 32) "
			"= 31 个全分辨率像素）/ 偏移表 slot {} = {} 项 × 8B（tmp sampled {} {} / spatial "
			"storage {} {} / DI lights slot {}；Stage 4c-3b bias correction mode = {}"
			"（0=Basic 标准默认 / 1=Pairwise））",
			fullExtent.width, fullExtent.height, neighborOffsets.slot,
			kRestirNeighborOffsetCount, tmp[0].sampled, tmp[1].sampled, spatial[0].storage,
			spatial[1].storage, diLightSlot, biasCorrectionMode);
}

void RtgiDiSpatial::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	// 四个默认值（规格 §5.1 的 spatial 组）：
	// numSamples=1 / numDisocclusionBoostSamples=8 / targetHistoryLength=0 / discountNaiveSamples=1。
	// 🔴 targetHistoryLength=0 ⟹ `M < 0` 恒假 ⟹ boost 分支按规格默认档**不触发**（机制接了、档是 0）。
	const RtgiDiSpatialPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.frameIndex = frameIndex,
		.numSamples = 1u,
		.samplingRadius = 32.0f,
		.numDisocclusionBoostSamples = 8u,
		.targetHistoryLength = 0u,
		.discountNaiveSamples = 1u,
		.biasCorrectionMode = biasCorrectionMode,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

RtgiDiFinal::RtgiDiFinal(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t tlasSlot,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t diLightSlot, vk::Extent2D renderExtent, bool visibilityShortcut, bool enabled) {
	if (!enabled)
		return;
	enableVisibilityShortcut = visibilityShortcut ? 1u : 0u;
	fullExtent = renderExtent;
	// 输出 = 直出图 + **写回**的两张 shade reservoir（storage）；输入 = spatial 的 sampled 槽 +
	// TLAS（final visibility 一根或复用）。
	const auto outTarget = ensureRtgiDiOutSlot(rtCache, renderExtent);
	const auto spatial = ensureDiStorages<2>(rtCache, renderExtent, kDiSpatialResNames,
		kRtgiDiReservoirFormat);
	const auto shade = ensureDiStorages<2>(rtCache, renderExtent, kDiShadeResNames,
		kRtgiDiReservoirFormat);
	const std::vector<std::pair<std::string_view, RGL::HeapSlot>> bindings{
		{"g_res0", HeapSlot{spatial[0].sampled}},
		{"g_res1", HeapSlot{spatial[1].sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_out", HeapSlot{outTarget->storage}},
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_shadeRes0", HeapSlot{shade[0].storage}},
		{"g_shadeRes1", HeapSlot{shade[1].storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_final.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = RLLogger::getInstance())
		logger->info("rtgi: di final full-res {}x{} / workgroup 8x8（spatial sampled {} {} / "
			"DI lights slot {} / TLAS slot {} / out storage {} / **shade 写回 {} {}**；"
			"Stage 4c-2 final-vis **reuse age∈(0,4] & |spatialDistance|<16**，未命中追 1 根 / "
			"visibility-shortcut = {}（0=标准默认保留 0 可见样本 / 1=discard）；无 ray-traced/MIS）",
			fullExtent.width, fullExtent.height, spatial[0].sampled, spatial[1].sampled,
			diLightSlot, tlasSlot, outTarget->storage, shade[0].storage, shade[1].storage,
			enableVisibilityShortcut);
}

void RtgiDiFinal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	const RtgiDiFinalPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.enableVisibilityShortcut = enableVisibilityShortcut,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace RGL
