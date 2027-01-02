module;
module rtgi_di:impl;
import kdxfmt;

/**
 * `RtgiDiInitial` / `RtgiDiTemporal` / `RtgiDiSpatial` / `RtgiDiFinal` 的实现分区（接口 unit
 * 因此不含 `makeMappedCompute` 的装配体；先例 `rtgi_restir:impl` / `rtgi_realtime:impl`）。
 */

import rtgi_di;
import kdxstd;
import kdxvk;
import kdxlogger;
import vkerror;
import vk_device;
import vk_resources;
import render_target_cache;
import render_graph;  // kRtgiDi*Name / ensureRtgiDiStorageSlot / ensureRtgiDiHistorySlot
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import scene_data;
import history_events;  // B2：historyGenerationAdvanced / invalidatesTemporalHistory（单一判据实现）
import shader;
import shadow_config;  // I2 Phase 2：RtgiDiFinal 按 activeShadowFormPlan().pointShadows 选 SPV 变体
import compute_registry;
import compute_push_types_generated;  // RtgiDiInitial/Temporal/Spatial/Final Push
import rtgi_restir_offsets;          // createRestirNeighborOffsetTable（spatial 的自有 buffer）

namespace Knodax {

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
constexpr std::array<std::string_view, 4> kDiSurfNames{kRtgiDiSurf0Name, kRtgiDiSurf1Name,
	kRtgiDiSurf2Name, kRtgiDiSurf3Name};
constexpr std::array<std::string_view, 2> kDiSpatialResNames{kRtgiDiSpatialRes0Name,
	kRtgiDiSpatialRes1Name};
constexpr std::array<std::string_view, 2> kDiShadeResNames{kRtgiDiShadeRes0Name,
	kRtgiDiShadeRes1Name};

// ── DI 链的装配层常量 ──
// 🔴 旧的 `kDiEnablePermutationSampling` 与 push 里的 `enablePermutationSampling` 字段都已删：
//    置换采样随"换回论文口径的单像素重投影"一起下线（规格 §9 偏离表），字段在本仓从来没有
//    消费者（2026-11-14 删字段 ⟹ `RtgiDiTemporalPush` 24B → 20B）。
// 🔴 旧的 `kDiBoilingEnabled` / `kDiBoilingStrength` 已删：沸腾过滤不在公开论文里，2026-11-13
//    整条删除（规格 §9 第 30 行）。push 里那两格一并移除 ⟹ `RtgiDiTemporalPush` 32B → 24B。
constexpr std::array<std::string_view, 2> kDiHistResNames{kRtgiDiHistRes0Name,
	kRtgiDiHistRes1Name};
constexpr std::array<std::string_view, 4> kDiSurfHistNames{kRtgiDiSurfHist0Name,
	kRtgiDiSurfHist1Name, kRtgiDiSurfHist2Name, kRtgiDiSurfHist3Name};
/// 六张历史图的**换代判据**名单（两张 reservoir 历史 + 四张表面历史）：任一代变都算换代。
constexpr std::array<std::string_view, 6> kDiAllHistNames{kRtgiDiHistRes0Name,
	kRtgiDiHistRes1Name, kRtgiDiSurfHist0Name, kRtgiDiSurfHist1Name,
	kRtgiDiSurfHist2Name, kRtgiDiSurfHist3Name};

}  // namespace

RtgiDiInitial::RtgiDiInitial(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t tlasSlot,
	uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot,
	uint32_t positionSlot, uint32_t diLightSlot, vk::Extent2D renderExtent, bool enabled) {
	// 🔴 门关 = 首行早退（零分配 / 零 shader object / 零日志），与同链其余类逐字同一条构造性保证。
	if (!enabled)
		return;
	fullExtent = renderExtent;
	diLightCapacity = std::max(1u, resources.diLightCapacity());
	// Stage 4a：输出 = 两张 finalized reservoir（moment 档）+ 两张本帧表面历史（signal 档）。
	const auto res = ensureDiStorages<2>(rtCache, renderExtent, kDiResNames, kRtgiDiReservoirFormat);
	const auto surf = ensureDiStorages<4>(rtCache, renderExtent, kDiSurfNames, kRtgiSignalFormat);

	// 只映射 SPV 真声明的 12 条（0..9 + sceneHeader + rtgiParams）。`import lights` 的 24 号 lightArray
	// 本 pass 不读（DI 灯源 = binding 5），未引用即死代码消除 ⟹ 不给它烘 mapping。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{res[0].storage}},
		{"g_outRes1", HeapSlot{res[1].storage}},
		{"g_outSurf0", HeapSlot{surf[0].storage}},
		{"g_outSurf1", HeapSlot{surf[1].storage}},
		{"g_outSurf2", HeapSlot{surf[2].storage}},
		{"g_outSurf3", HeapSlot{surf[3].storage}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		// 见 initial 那一处的理由：射线起点搬进 TLAS 空间要读 binding 35。
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_initial.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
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
		.maxLights = diLightCapacity,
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
	uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t positionSlot,
	uint32_t diLightSlot, vk::Extent2D renderExtent, uint32_t maxHistoryLengthValue,
	uint32_t prevTlasSlot0, uint32_t prevTlasSlot1, bool raytraced, bool enabled)
	: resources(resources), rtCache(rtCache), sceneData(sceneData),
	  maxHistoryLength(maxHistoryLengthValue), biasCorrectionMode(raytraced ? 2u : 0u) {
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 输出 = tmp reservoir（storage）；输入 = 本帧 reservoir（sampled）+ 两组历史（sampled）。
	const auto cur = ensureDiStorages<2>(rtCache, renderExtent, kDiResNames, kRtgiDiReservoirFormat);
	const auto tmp = ensureDiStorages<2>(rtCache, renderExtent, kDiTmpResNames, kRtgiDiReservoirFormat);
	const auto [hist, histGeneration] = ensureDiHistories<2>(rtCache, renderExtent,
		kDiHistResNames, kRtgiDiReservoirFormat);
	const auto [surfHist, surfHistGeneration] = ensureDiHistories<4>(rtCache, renderExtent,
		kDiSurfHistNames, kRtgiSignalFormat);
	std::array<uint64_t, 6> initialGenerations{};
	for (size_t i = 0; i < histGeneration.size(); ++i)
		initialGenerations[i] = histGeneration[i];
	for (size_t i = 0; i < surfHistGeneration.size(); ++i)
		initialGenerations[histGeneration.size() + i] = surfHistGeneration[i];
	histEpoch = historyGenerationEpoch(initialGenerations);
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_curRes0", HeapSlot{cur[0].sampled}},
		{"g_curRes1", HeapSlot{cur[1].sampled}},
		{"g_histRes0", HeapSlot{hist[0]}},
		{"g_histRes1", HeapSlot{hist[1]}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_histSurf0", HeapSlot{surfHist[0]}},
		{"g_histSurf1", HeapSlot{surfHist[1]}},
		{"g_histSurf2", HeapSlot{surfHist[2]}},
		{"g_histSurf3", HeapSlot{surfHist[3]}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{tmp[0].storage}},
		{"g_outRes1", HeapSlot{tmp[1].storage}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		// C2b：两枚 previous AS 描述符（ring 未建时烘焙已兜底指当前 TLAS，槽始终合法）。
		// shader 按 push 的 prevTlasSlot 选一枚；每帧只改 push，不重写描述符。
		{"g_prevTlas0", HeapSlot{prevTlasSlot0}},
		{"g_prevTlas1", HeapSlot{prevTlasSlot1}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		// 见 initial 那一处的理由：射线起点搬进 TLAS 空间要读 binding 35。
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
	};
	shader.emplace(makeMappedCompute(device.getDevice(),
		"generated_shaders/rtgi_di_temporal.comp.spv", bindings,
		resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: di temporal full-res {}x{} / workgroup 8x8 / 历史窗长 {} / "
			"**单像素重投影（论文口径：`prevPos` 是唯一候选，不做 9 邻域搜索、无 permutation）"
			" + M 钳制（窗长 × 当帧候选数）+ basic bias correction + "
			"灯身份 hash 兜底 / 样本年龄上限 32**"
			"（cur sampled {} {} / hist sampled {} {} / surfHist {} {} {} {} / DI lights slot {} / "
			"tmp {} {} / C2b mode {}（0=Basic 0 射线 / 2=Raytraced 追 previous TLAS；槽 {} {}））",
			fullExtent.width, fullExtent.height, maxHistoryLength,
			cur[0].sampled, cur[1].sampled, hist[0], hist[1], surfHist[0], surfHist[1],
			surfHist[2], surfHist[3],
			diLightSlot, tmp[0].storage, tmp[1].storage, biasCorrectionMode,
			prevTlasSlot0, prevTlasSlot1);
}

void RtgiDiTemporal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	// 换代判据（与 `restir_temporal` 同一条）：四张历史图必须同新旧，
	// 任一代变都算换代（新图内容未定义）。首帧（frameIndex 0）也没有上一帧。
	std::array<uint64_t, 6> currentGenerations{};
	for (size_t i = 0; i < kDiAllHistNames.size(); ++i) {
		const auto* rt = rtCache.find(std::string{std::string{kDiAllHistNames[i]}.c_str()});
		currentGenerations[i] = rt == nullptr ? 0u : rt->generation;
	}
	// 任一代变都算换代；基准在 helper 里同刻推进（精确比较，不是哈希）。
	const bool histChanged = historyGenerationAdvanced(histEpoch, currentGenerations);
	// B2：首帧 / resize / 相机跳切与 TAA、去噪尾、FSR 同一份事件源。
	const bool eventsOk = !invalidatesTemporalHistory(sceneData.historyEvents());
	// 灯集合**内容** hash（Stage 4c-2）：历史 reservoir 存的是**灯索引**，本仓没有灯索引
	// 翻译表（规格 §9 第 13 行：identity + 灯身份 hash）⟹ 灯集合内容一变，旧索引可能指到
	// 别的灯。兜底 = 丢一帧历史（下一帧从 initial 重新累积）。偏离不是对齐，见
	// docs/restir_di_plan.md。
	const uint32_t diLightHash = resources.diLightContentHash();
	const uint32_t previousLightHash = lastDiLightHash;
	const bool lightsChanged = previousLightHash != 0u && diLightHash != previousLightHash;
	lastDiLightHash = diLightHash;
	if (lightsChanged) {
		if (auto* logger = KDXLogger::getInstance())
			logger->info("rtgi: di temporal 灯集合内容变化（hash {} → {}）→ 本帧历史重置"
				"（本仓没有灯索引翻译表，选择丢一帧历史）",
				previousLightHash, diLightHash);
	}
	// 灯**位置**变了 ⟹ 历史按位移**连续降权**（2026-11-23）：身份没变（同一盏灯、同一索引），
	// 但 reservoir 里存的是**别的灯位**上选出的样本。整段作废会让只有蜗牛爬的灯能用时域复用；
	// 缩窗长实测无效（缺口不是历史太长，见 docs/在飞帧_plan.md §3.3.6b）⟹ 直接缩放合并前的 M。
	const float historyWeight = resources.diLightHistoryWeight();
	const RtgiDiTemporalPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.frameIndex = frameIndex,
		.maxHistoryLength = maxHistoryLength,
		// 首帧仍由本消费者自己的 frameIndex 兜底（events 的首帧位与它是两个独立计数，
		// 直调 record 的测试不设事件快照时行为与改前逐位相同）。
		.historyValid = (frameIndex > 0u && !histChanged && eventsOk && !lightsChanged) ? 1u : 0u,
		// C2b：C2a 在本帧 pass 之前把当前 TLAS clone 进 previous[frameSlot % 2]，
		// 所以上一帧几何在**另一枚**槽 (frameSlot + 1) % 2（frameIndex 与 Renderer 帧槽
		// 同为 kFramesInFlight=2 轮换、都从 0 起）。Basic/Pairwise 这两格填 0/0 不变。
		.biasCorrectionMode = biasCorrectionMode,
		// 🔴 Basic/Pairwise 新字段两格都填 0（逐位锚）；mode 2 才选上一帧那枚 ring 槽。
		.prevTlasSlot = (biasCorrectionMode == 2u) ? ((frameIndex + 1u) & 1u) : 0u,
		.historyWeight = historyWeight,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

RtgiDiSpatial::RtgiDiSpatial(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, SceneDataService& sceneData, uint32_t tlasSlot, uint32_t depthSlot,
	uint32_t normalSlot, uint32_t albedoSlot, uint32_t metalroughSlot, uint32_t positionSlot,
	uint32_t diLightSlot, vk::Extent2D renderExtent, bool pairwise, bool raytraced, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零偏移表、零 shader object、零日志）。
	if (!enabled)
		return;
	// pairwise 与 raytraced 互斥由 assembleRtgiDi 在启动期拒（点名两个键），这里只选 mode。
	biasCorrectionMode = pairwise ? 1u : (raytraced ? 2u : 0u);
	fullExtent = renderExtent;
	// 输入 = temporal 的 tmp（sampled）；输出 = spatial 自己的两张（storage）。
	const auto tmp = ensureDiStorages<2>(rtCache, renderExtent, kDiTmpResNames,
		kRtgiDiReservoirFormat);
	const auto spatial = ensureDiStorages<2>(rtCache, renderExtent, kDiSpatialResNames,
		kRtgiDiReservoirFormat);

	// 🔴 自有资源：邻居偏移表**必须**在 shader.emplace 之前（描述符存的是 BDA，不是对象）。
	// 成员声明序（表在 shader 之前）已把逆序析构钉住；这里的构造序与它一致。
	neighborOffsets = createRestirNeighborOffsetTable(device, resources);

	// 只映射 SPV 真声明的 13 条（0..9 + sceneHeader + rtgiParams）。`import lights` 的 24 号 lightArray
	// 本 pass 不读（DI 灯源 = binding 6），未引用即死代码消除 ⟹ 不给它烘 mapping。
	const std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_src0", HeapSlot{tmp[0].sampled}},
		{"g_src1", HeapSlot{tmp[1].sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_outRes0", HeapSlot{spatial[0].storage}},
		{"g_outRes1", HeapSlot{spatial[1].storage}},
		{"g_neighborOffsets", HeapSlot{neighborOffsets.slot}},
		// C2b mode 2：邻居是本帧表面 ⟹ 用**当前** TLAS（与 initial/final 同一枚烘焙槽）。
		{"g_tlas", HeapSlot{tlasSlot}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		// 见 initial 那一处的理由：射线起点搬进 TLAS 空间要读 binding 35。
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
	};
	// 🔴 mode 2 走编译期变体 SPV：默认 SPV 的编译单元里**没有**那段邻居剔除代码，
	// Basic/Pairwise 档逐位锚因此是结构性的（push 运行时分支挡不住 Slang 的 fp 重排）。
	shader.emplace(makeMappedCompute(device.getDevice(),
		raytraced ? "generated_shaders/rtgi_di_spatial.comp_KDX_DI_RAYTRACED.spv"
		          : "generated_shaders/rtgi_di_spatial.comp.spv",
		bindings, resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: di spatial full-res {}x{} / workgroup 8x8 / **邻居 1 样本 / 半径 32 "
			"/ 邻居筛选 = 只按有效性（boost / discountNaiveSamples 已删除，论文口径）**"
			"（实际最大偏移 = floor(0.9999 × 32) = 31 个全分辨率像素）/ 偏移表 slot {} = {} 项 "
			"× 8B（tmp sampled {} {} / spatial storage {} {} / DI lights slot {}；"
			"C2b bias correction mode = {}（0=Basic 标准默认 / 1=Pairwise / 2=Raytraced 当前 TLAS；"
			"AS slot {}））",
			fullExtent.width, fullExtent.height, neighborOffsets.slot,
			kRestirNeighborOffsetCount, tmp[0].sampled, tmp[1].sampled, spatial[0].storage,
			spatial[1].storage, diLightSlot, biasCorrectionMode, tlasSlot);
}

void RtgiDiSpatial::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	// push 的三个值（规格 §5.1 的 spatial 组 + 4c-3b 的 mode）：
	// neighborCount=1 / neighborRadius=32 + bias correction mode。邻居只按有效性筛选
	// （boost / discountNaiveSamples 已删除）。
	const RtgiDiSpatialPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.frameIndex = frameIndex,
		.neighborCount = 1u,
		.neighborRadius = 32.0f,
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
	uint32_t positionSlot, uint32_t diLightSlot, uint32_t pointEvssmSampleSlot,
	uint32_t pointEvssmSamplerSlot, vk::Extent2D renderExtent, bool enabled)
	: resources(resources), rtCache(rtCache), sceneData(sceneData) {
	if (!enabled)
		return;
	fullExtent = renderExtent;
	// 输出 = 累积后的直出图 + **写回**的两张 shade reservoir（storage）；输入 = spatial sampled +
	// TLAS + 直出历史 + 上一帧表面历史 + TAA 区（重投影 EMA）。
	const auto outTarget = ensureRtgiDiOutSlot(rtCache, renderExtent);
	const auto spatial = ensureDiStorages<2>(rtCache, renderExtent, kDiSpatialResNames,
		kRtgiDiReservoirFormat);
	const auto shade = ensureDiStorages<2>(rtCache, renderExtent, kDiShadeResNames,
		kRtgiDiReservoirFormat);
	constexpr std::array<std::string_view, 1> outHistNames{kRtgiDiOutHistName};
	const auto [outHist, outHistGenerations] = ensureDiHistories<1>(rtCache, renderExtent,
		outHistNames, kRtgiSignalFormat);
	outHistEpoch = historyGenerationEpoch(std::array<uint64_t, 1>{outHistGenerations[0]});
	const auto [surfHist, surfHistGenerations] = ensureDiHistories<4>(rtCache, renderExtent,
		kDiSurfHistNames, kRtgiSignalFormat);
	(void)surfHistGenerations;
	// I2 Phase 2：点光策略变体只在 rt_ssp/evssm/hybrid 三档启用；旧 "off"/"rt" 仍吃原版 SPV
	// （构造性逐位不变）。形态决策表是唯一真相源，不在本类里再写一条 if。
	const PointShadowMode pointMode = activeShadowFormPlan().pointShadows;
	const bool policyVariant = pointMode == PointShadowMode::rtSsp
		|| pointMode == PointShadowMode::evssm || pointMode == PointShadowMode::hybrid;
	std::vector<std::pair<std::string_view, Knodax::HeapSlot>> bindings{
		{"g_res0", HeapSlot{spatial[0].sampled}},
		{"g_res1", HeapSlot{spatial[1].sampled}},
		{"g_depth", HeapSlot{depthSlot}},
		{"g_normal", HeapSlot{normalSlot}},
		{"g_albedo", HeapSlot{albedoSlot}},
		{"g_metalrough", HeapSlot{metalroughSlot}},
		{"g_position", HeapSlot{positionSlot}},
		{"g_materialSurfaceExtTable", HeapSlot{sceneData.objectMaterialExtSlot()}},
		{"g_diLights", HeapSlot{diLightSlot}},
		{"g_out", HeapSlot{outTarget->storage}},
		{"g_tlas", HeapSlot{tlasSlot}},
		{"g_shadeRes0", HeapSlot{shade[0].storage}},
		{"g_shadeRes1", HeapSlot{shade[1].storage}},
		{"g_histOut", HeapSlot{outHist[0]}},
		{"g_histSurf0", HeapSlot{surfHist[0]}},
		{"g_histSurf1", HeapSlot{surfHist[1]}},
		{"g_histSurf2", HeapSlot{surfHist[2]}},
		{"g_histSurf3", HeapSlot{surfHist[3]}},
		{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
		// 见 initial 那一处的理由：射线起点搬进 TLAS 空间要读 binding 35。
		{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
		{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
	};
	// 策略变体的 sampler 映射（原版路径为空表，不传 sampler 堆）。
	std::vector<std::pair<std::string_view, Knodax::HeapSamplerSlot>> samplerBindings;
	if (policyVariant)
	{
		// 策略变体读 binding 73（PointShadowPolicyBlock）与 I2 Phase 3c 的 EVSSM 采样面
		// （15 = 矩图堆槽 / 16 = 线性 clamp sampler）；原版 SPV 不声明它们，不加这些 mapping
		// （批 M 按 SPV 真声明裁 mapping，加了也不会错，但原版路径保持一字不动）。
		bindings.emplace_back("pointShadowPolicy", HeapSlot{sceneData.pointShadowPolicySlot()});
		bindings.emplace_back("pointShadowFaces", HeapSlot{sceneData.pointShadowFaceSlot()});
		bindings.emplace_back("pointEvssmMoments", HeapSlot{pointEvssmSampleSlot});
		samplerBindings.emplace_back("pointEvssmSampler", HeapSamplerSlot{pointEvssmSamplerSlot});
	}
	const std::string spvPath = policyVariant
		? "generated_shaders/rtgi_di_final.comp_POINT_SHADOW_POLICY.spv"
		: "generated_shaders/rtgi_di_final.comp.spv";
	if (policyVariant)
		shader.emplace(makeMappedCompute(device.getDevice(), spvPath, bindings,
			samplerBindings, resources.getDescriptorHeap().getDescriptorSize(),
			resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
	else
		shader.emplace(makeMappedCompute(device.getDevice(), spvPath, bindings,
			resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("rtgi: di final full-res {}x{} / workgroup 8x8（spatial sampled {} {} / "
			"DI lights slot {} / TLAS slot {} / out storage {} / **shade 写回 {} {}** / "
			"时域累积：histOut sampled {} + surfHist {} {} {} {}；final-vis = 每帧无条件追 1 根；"
			"点光 spec = {}）",
			fullExtent.width, fullExtent.height, spatial[0].sampled, spatial[1].sampled,
			diLightSlot, tlasSlot, outTarget->storage, shade[0].storage, shade[1].storage,
			outHist[0], surfHist[0], surfHist[1], surfHist[2], surfHist[3],
			policyVariant ? "point_shadow_policy（rt_ssp/evssm/hybrid）" : "原版 rt");
}
void RtgiDiFinal::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D renderExtent) {
	fullExtent = sizeExtent;
	const auto* histRt = rtCache.find(std::string{kRtgiDiOutHistName});
	const uint64_t generation = histRt == nullptr ? 0u : histRt->generation;
	const bool histChanged = historyGenerationAdvanced(
		outHistEpoch, std::array<uint64_t, 1>{generation});
	// B2：首帧 / resize / 相机跳切与 TAA、去噪尾、FSR 同一份事件源。
	const bool eventsOk = !invalidatesTemporalHistory(sceneData.historyEvents());
	const uint32_t diLightHash = resources.diLightContentHash();
	const uint32_t previousLightHash = lastDiLightHash;
	const bool lightsChanged = previousLightHash != 0u && diLightHash != previousLightHash;
	lastDiLightHash = diLightHash;
	const RtgiDiFinalPush push{
		.fullW = renderExtent.width,
		.fullH = renderExtent.height,
		.historyValid = (frameIndex > 0u && !histChanged && eventsOk && !lightsChanged) ? 1u : 0u,
		.historyWeight = resources.diLightHistoryWeight(),
		.frameIndex = frameIndex,
	};
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups[0], groups[1], groups[2]);
	++frameIndex;
}

}  // namespace Knodax
