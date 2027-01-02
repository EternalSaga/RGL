export module ssgi_temporal_body;

/**
 * ssgi_temporal_body —— SSGI 时域重投影/累积与空间 à-trous 滤波的**图内 compute 节点体**
 * （docs/ssgi_gtao_plan.md 阶段 4，批 4B；kdxframe）。
 *
 * ## 缝 = 与 trace 分开的「过滤阶段」所有权
 * `ssgi_body` 管无状态的逐帧 trace（scene_hdr + depth + hi_z + normal → ssgi_raw，依赖统一场
 * 槽）；本模块管**带跨帧历史状态**的过滤阶段：`SsgiTemporalBody` 持有两张历史 RT 的世代基准
 * 与 `dispatchedOnce`（`ssgi_temp` / `ssgi_guide` 写、`ssgi_hist` / `ssgi_guide_hist` 读），
 * `SsgiSpatialBody` 无跨帧状态（`ssgi_temp` / `ssgi_guide` → `ssgi_filtered`）。失效形态不同轴：
 * trace 错 = 命中/回落能量错；temporal 错 = 历史失效判据（首帧 / 换代 / 跳切）或重投影口径错；
 * spatial 错 = 边权核错。所有资源都是借来的槽号，零自有 GPU 资源。
 *
 * ## 与图侧的契约
 *  · state 名 = `pass_vocabulary::kSsgiTemporalState` / `kSsgiSpatialState`（ComputeRegistry 条目名）；
 *  · 绑定面按**变量名**查 `compute_bindings_generated`：
 *    - temporal：g_ssgiRaw / g_depth / g_normal / g_velocity / g_ssgiHist / g_ssgiGuideHist /
 *      g_ssgiTempOut / g_ssgiGuideOut + sceneHeader(22) + sceneTaa(30)；
 *    - spatial：g_ssgiTemp / g_ssgiGuide / g_ssgiFilteredOut（不 import scene）。
 *  · `historyValid` 三操作数（与 `RtgiDenoiseTemporal` 同口径）：`dispatchedOnce`（首帧）、
 *    `!histChanged`（两张历史 generation 任一变）、`!invalidatesTemporalHistory(...)`（事件位集）。
 */

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 / compute access log）
import scene_data;            // SceneDataService（header / taa 子区 + historyEvents）
import render_target_cache;   // RenderTargetCache（record 每帧读历史 generation）
import history_events;        // historyGenerationAdvanced / invalidatesTemporalHistory
import render_graph;          // RgPassPlan / RtgiHistoryTarget / kSsgiHistNames
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // SsgiTemporalPush / SsgiSpatialPush
import kdxlogger;

namespace Knodax {

/**
 * `ssgi_temporal` compute pass 的节点体（时域重投影 + variance box clamp）。
 */
export class SsgiTemporalBody final : public ComputePassBody {
public:
	/**
	 * @param device          设备层（raii device）
	 * @param resources       资源层（heap 尺寸 / compute access log）
	 * @param rtCache         RT 缓存（`record` 每帧按名读两张历史 generation）
	 * @param sceneDataService scene data 服务（sceneHeader / sceneTaa 子区 + CPU 侧历史事件）
	 * @param ssgiRawSlot     `ssgi_raw` 的 SAMPLED_IMAGE 槽（binding 0 `g_ssgiRaw`）
	 * @param depthSlot       全分辨率主深度采样槽（binding 1 `g_depth`）
	 * @param normalSlot      G-buffer oct 法线采样槽（binding 2 `g_normal`）
	 * @param velocitySlot    `velocity` 采样槽（binding 3 `g_velocity`）
	 * @param tempStorageSlot `ssgi_temp` 的 STORAGE_IMAGE 槽（binding 6 `g_ssgiTempOut`）
	 * @param guideStorageSlot `ssgi_guide` 的 STORAGE_IMAGE 槽（binding 7 `g_ssgiGuideOut`）
	 * @param hist            `ssgi_hist` 采样槽 + generation（binding 4 `g_ssgiHist`）
	 * @param guideHist       `ssgi_guide_hist` 采样槽 + generation（binding 5 `g_ssgiGuideHist`）
	 * @throw std::runtime_error makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	SsgiTemporalBody(DeviceContext& device, Resources& resources, RenderTargetCache& rtCacheSource,
		SceneDataService& sceneDataService, uint32_t ssgiRawSlot, uint32_t depthSlot,
		uint32_t normalSlot, uint32_t velocitySlot, uint32_t tempStorageSlot,
		uint32_t guideStorageSlot, const RtgiHistoryTarget& hist,
		const RtgiHistoryTarget& guideHist)
		: rtCache(rtCacheSource), sceneData(sceneDataService) {
		histEpoch = historyGenerationEpoch(std::array<uint64_t, kSsgiHistNames.size()>{
			hist.generation, guideHist.generation});
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_ssgiRaw", HeapSlot{ssgiRawSlot}},
			{"g_depth", HeapSlot{depthSlot}},
			{"g_normal", HeapSlot{normalSlot}},
			{"g_velocity", HeapSlot{velocitySlot}},
			{"g_ssgiHist", HeapSlot{hist.sampled}},
			{"g_ssgiGuideHist", HeapSlot{guideHist.sampled}},
			{"g_ssgiTempOut", HeapSlot{tempStorageSlot}},
			{"g_ssgiGuideOut", HeapSlot{guideStorageSlot}},
			{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
			{"sceneTaa", HeapSlot{sceneData.taaSlot()}},
		};
		shader.emplace(makeMappedCompute(device.getDevice(),
			"generated_shaders/ssgi_temporal.comp.spv", bindings,
			resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("ssgi: temporal shader ready（raw slot {} / depth slot {} / normal slot {} / "
				"velocity slot {} / hist slot {} / guide_hist slot {} / temp storage {} / "
				"guide storage {}）",
				ssgiRawSlot, depthSlot, normalSlot, velocitySlot, hist.sampled, guideHist.sampled,
				tempStorageSlot, guideStorageSlot);
	}

	/** 组数由执行器按 imageExtent + sizeFrom = ssgi_temp 算好 ⟹ 本节点体不 own dispatch。 */
	bool ownsDispatch() const override { return false; }

	/**
	 * 录一次 ssgi_temporal dispatch。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       执行器按 sizeExtent（ssgi_temp 半分辨率）与 workgroup 8×8×1 算好的组数
	 * @param sizeExtent   本 pass 输出附件（ssgi_temp）的 extent（半分辨率）
	 * @param renderExtent 本帧渲染网格（全分辨率，push 的 fullExtent）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		if (!shader)
			return;
		std::array<uint64_t, kSsgiHistNames.size()> currentGenerations{};
		for (size_t i = 0; i < kSsgiHistNames.size(); ++i) {
			const auto* rt = rtCache.find(std::string{kSsgiHistNames[i]});
			currentGenerations[i] = rt == nullptr ? 0u : rt->generation;
		}
		const bool histChanged = historyGenerationAdvanced(histEpoch, currentGenerations);
		const bool eventsOk = !invalidatesTemporalHistory(sceneData.historyEvents());
		// 首帧 / 换代 / 跳切任一成立 ⟹ historyValid = 0（shader 走只用本帧分支）。
		const uint32_t historyValid = (dispatchedOnce && !histChanged && eventsOk) ? 1u : 0u;
		const SsgiTemporalPush push{
			.halfExtent = {sizeExtent.width, sizeExtent.height},
			.fullExtent = {renderExtent.width, renderExtent.height},
			.historyValid = historyValid,
			.pad = 0u,
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(groups[0], groups[1], groups[2]);
		dispatchedOnce = true;
	}

private:
	RenderTargetCache& rtCache;      ///< 每帧按名读两张历史 generation（换代判据）
	SceneDataService& sceneData;     ///< CPU 侧历史事件位集 + sceneHeader / sceneTaa 槽
	HistoryGenerationEpoch<kSsgiHistNames.size()> histEpoch{};  ///< 两张历史的世代基准
	bool dispatchedOnce = false;     ///< 首帧判据（记录过至少一帧 ⟹ 可能有历史）
	std::optional<vk::raii::ShaderEXT> shader;  ///< 构造期建；空 = 未装配
};

/**
 * `ssgi_spatial` compute pass 的节点体（5×5 step=2 à-trous 联合双边滤波）。
 */
export class SsgiSpatialBody final : public ComputePassBody {
public:
	/**
	 * @param device            设备层（raii device）
	 * @param resources         资源层（heap 尺寸 / compute access log）
	 * @param ssgiTempSlot      `ssgi_temp` 的 SAMPLED_IMAGE 槽（binding 0 `g_ssgiTemp`）
	 * @param ssgiGuideSlot     `ssgi_guide` 的 SAMPLED_IMAGE 槽（binding 1 `g_ssgiGuide`）
	 * @param ssgiFilteredSlot  `ssgi_filtered` 的 STORAGE_IMAGE 槽（binding 2 `g_ssgiFilteredOut`）
	 * @throw std::runtime_error makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	SsgiSpatialBody(DeviceContext& device, Resources& resources, uint32_t ssgiTempSlot,
		uint32_t ssgiGuideSlot, uint32_t ssgiFilteredSlot) {
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_ssgiTemp", HeapSlot{ssgiTempSlot}},
			{"g_ssgiGuide", HeapSlot{ssgiGuideSlot}},
			{"g_ssgiFilteredOut", HeapSlot{ssgiFilteredSlot}},
		};
		shader.emplace(makeMappedCompute(device.getDevice(),
			"generated_shaders/ssgi_spatial.comp.spv", bindings,
			resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("ssgi: spatial shader ready（temp slot {} / guide slot {} / "
				"filtered storage slot {}）", ssgiTempSlot, ssgiGuideSlot, ssgiFilteredSlot);
	}

	/** 组数由执行器按 imageExtent + sizeFrom = ssgi_filtered 算好 ⟹ 本节点体不 own dispatch。 */
	bool ownsDispatch() const override { return false; }

	/**
	 * 录一次 ssgi_spatial dispatch。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       执行器按 sizeExtent（ssgi_filtered 半分辨率）与 workgroup 8×8×1 算好的组数
	 * @param sizeExtent   本 pass 输出附件（ssgi_filtered）的 extent（半分辨率）
	 * @param renderExtent 本帧渲染网格（未用；本 pass 只吃半分辨率）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)renderExtent;
		if (!shader)
			return;
		const SsgiSpatialPush push{
			.halfExtent = {sizeExtent.width, sizeExtent.height},
			.pad = {0u, 0u},
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(groups[0], groups[1], groups[2]);
	}

private:
	std::optional<vk::raii::ShaderEXT> shader;  ///< 构造期建；空 = 未装配
};

}  // namespace Knodax
