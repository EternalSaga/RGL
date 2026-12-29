export module gtao_body;

/**
 * gtao_body —— GTAO 半分辨率 trace 的**图内 compute 节点体**（docs/ssgi_gtao_plan.md 阶段 2，
 * `ao` 单生产者槽的屏幕空间实现；kdxframe）。
 *
 * ## 缝 = dispatch 所有权那一半
 * 图拥有 pass 位置（`ao` 之前）、`gtao_raw` 图属附件与逻辑依赖边（depth / hi_z /
 * gbuffer_normal sampleRead 入、gtao_raw storageImageWrite 出），并产布局链/barrier；
 * 本节点体拥有 shader object、push（`GtaoTracePush`：半分辨率输出尺寸 + 全分辨率守卫尺寸）
 * 与 `vkCmdDispatch`。`dispatch = imageExtent`、`sizeFrom = kGtaoRawName` ⟹ 组数与
 * `sizeExtent`（= gtao_raw 半分辨率）由执行器算好传进来，本节点体不再算第二遍
 * （`ownsDispatch() == false`）。
 *
 * ## 与图侧的契约
 *  · pass state = `pass_vocabulary::kGtaoTraceState`（ComputeRegistry 条目名）；
 *  · 输出 `gtao_raw` 的 storageImageWrite / clear / store（`ensureGtaoRawSlot` 同规格）；
 *  · 输入 = depth / `hi_z`（全 mip sampled 槽）/ `gbuffer_normal` 的 sampleRead；
 *  · 绑定面按**变量名**查 `compute_bindings_generated`：g_depth / g_hiZ / g_normal /
 *    g_aoOut + sceneHeader(22) + sceneSsr(31)（shader 真引用的六条，其余 import scene 全局
 *    已被死代码消除，不映射）。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；构造由装配层 `registerGtaoTraceBody`
 * 在终图含 `gtao_trace` pass 时调用（门关 = 不构造 = 零分配零命令）。
 */

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute access log）
import scene_data;            // SceneDataService（headerSlot / ssrSlot）
import render_graph;          // RgPassPlan
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // GtaoTracePush
import kdxlogger;

namespace Knodax {

/**
 * `gtao_trace` compute pass 的节点体（半分辨率 GTAO trace）。
 */
export class GtaoTraceBody final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 / compute access log）
	 * @param sceneData    scene data 服务（headerSlot = binding 22 / ssrSlot = binding 31）
	 * @param depthSlot    全分辨率主深度采样堆槽（binding 0 `g_depth`）
	 * @param hiZSlot      共享 Hi-Z 全 mip sampled 槽（binding 1 `g_hiZ`；`rtCache.heapSlot(kHiZName)`）
	 * @param normalSlot   G-buffer oct 法线采样堆槽（binding 2 `g_normal`）
	 * @param gtaoRawStorageSlot `gtao_raw` 的 STORAGE_IMAGE 槽（binding 3 `g_aoOut`）
	 * @throw std::runtime_error makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	GtaoTraceBody(DeviceContext& device, Resources& resources, SceneDataService& sceneData,
		uint32_t depthSlot, uint32_t hiZSlot, uint32_t normalSlot,
		uint32_t gtaoRawStorageSlot) {
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_depth", HeapSlot{depthSlot}},
			{"g_hiZ", HeapSlot{hiZSlot}},
			{"g_normal", HeapSlot{normalSlot}},
			{"g_aoOut", HeapSlot{gtaoRawStorageSlot}},
			{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
			{"sceneSsr", HeapSlot{sceneData.ssrSlot()}},
		};
		shader.emplace(makeMappedCompute(device.getDevice(),
			"generated_shaders/gtao_trace.comp.spv", bindings,
			resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("gtao: trace shader ready（depth slot {} / hi_z slot {} / normal slot {} / "
				"gtao_raw storage slot {}）", depthSlot, hiZSlot, normalSlot, gtaoRawStorageSlot);
	}

	/** 组数由执行器按 imageExtent + sizeFrom = gtao_raw 算好 ⟹ 本节点体不 own dispatch。 */
	bool ownsDispatch() const override { return false; }

	/**
	 * 录一次 GTAO trace dispatch。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       执行器按 sizeExtent（gtao_raw 半分辨率）与 workgroup 8×8×1 算好的组数
	 * @param sizeExtent   本 pass 输出附件（gtao_raw）的 extent（半分辨率）
	 * @param renderExtent 本帧渲染网格（全分辨率，push 的 fullExtent）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		if (!shader)
			return;
		const GtaoTracePush push{
			.outExtent = {sizeExtent.width, sizeExtent.height},
			.fullExtent = {renderExtent.width, renderExtent.height},
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(groups[0], groups[1], groups[2]);
	}

private:
	std::optional<vk::raii::ShaderEXT> shader;  ///< 构造期建；空 = 未装配（不应走到 record）
};

}  // namespace Knodax
