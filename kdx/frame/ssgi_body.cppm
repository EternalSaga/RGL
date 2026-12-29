export module ssgi_body;

/**
 * ssgi_body —— SSGI 半分辨率 trace 的**图内 compute 节点体**（docs/ssgi_gtao_plan.md
 * 阶段 3，批 3B；`gi` 单生产者槽的屏幕空间实现；kdxframe）。
 *
 * ## 缝 = dispatch 所有权那一半
 * 图拥有 pass 位置（deferred `light` 紧后）、`ssgi_raw` 图属附件与逻辑依赖边
 * （scene_hdr / depth / hi_z / gbuffer_normal sampleRead 入、ssgi_raw storageImageWrite 出），
 * 并产布局链/barrier；本节点体拥有 shader object、push（`SsgiTracePush`：半分辨率输出尺寸 +
 * 全分辨率守卫尺寸）与 `vkCmdDispatch`。`dispatch = imageExtent`、`sizeFrom = kSsgiRawName`
 * ⟹ 组数与 `sizeExtent`（= ssgi_raw 半分辨率）由执行器算好传进来，本节点体不再算第二遍
 * （`ownsDispatch() == false`）。
 *
 * ## 与图侧的契约
 *  · pass state = `pass_vocabulary::kSsgiTraceState`（ComputeRegistry 条目名）；
 *  · 输出 `ssgi_raw` 的 storageImageWrite / clear / store（`ensureSsgiRawSlot` 同规格）；
 *  · 输入 = scene_hdr / depth / `hi_z`（全 mip sampled 槽）/ `gbuffer_normal` 的 sampleRead；
 *  · 绑定面按**变量名**查 `compute_bindings_generated`：g_sceneHdr / g_depth / g_hiZ /
 *    g_normal / g_ssgiOut + sceneHeader(22) / sceneIrradiance(27) / sceneSsr(31) /
 *    rtgiParams(35) + rtgiGrid0..8(36..44) / rtgiGridSampler(45) /
 *    rtgiEmissiveGrid0..8(64..72)（统一场景辐亮度场 miss 回落 + 防双计口径）。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；构造由装配层 `registerSsgiTraceBody`
 * 在终图含 `ssgi_trace` pass 时调用（门关 = 不构造 = 零分配零命令）。
 */

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor/sampler heap 尺寸 + compute access log）
import scene_data;            // SceneDataService（header / irradiance / ssr / rtgi 子区）
import render_graph;          // RgPassPlan
import frame_draw_list;       // FrameDrawList（setFrameContext 注入确定性帧号）
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot / HeapSamplerSlot
import compute_push_types_generated;  // SsgiTracePush
import kdxlogger;

namespace Knodax {

namespace {

/// `rtgi_volume_field.slang` 的 9 枚 SH9 系数 3D 纹理绑定变量名（顺序 = SH 系数序，
/// 与 `Resources::ensureRtgiGridSlots` 返回的槽数组逐位对齐）。
constexpr std::array<std::string_view, Resources::kRtgiGridImageCount> kRtgiGridBindingNames{
	"rtgiGrid0", "rtgiGrid1", "rtgiGrid2", "rtgiGrid3", "rtgiGrid4",
	"rtgiGrid5", "rtgiGrid6", "rtgiGrid7", "rtgiGrid8"};
/// 自发光烘焙场 9 枚 3D 纹理的绑定变量名（`rtgi_volume_field.slang` 逐字声明；64..72）。
constexpr std::array<std::string_view, Resources::kRtgiGridImageCount> kRtgiEmissiveGridBindingNames{
	"rtgiEmissiveGrid0", "rtgiEmissiveGrid1", "rtgiEmissiveGrid2", "rtgiEmissiveGrid3",
	"rtgiEmissiveGrid4", "rtgiEmissiveGrid5", "rtgiEmissiveGrid6", "rtgiEmissiveGrid7",
	"rtgiEmissiveGrid8"};

}  // namespace

/**
 * `ssgi_trace` compute pass 的节点体（半分辨率 SSGI trace）。
 */
export class SsgiTraceBody final : public ComputePassBody {
public:
	/**
	 * @param device            设备层（raii device）
	 * @param resources         资源层（heap 尺寸 / compute access log）
	 * @param sceneData         scene data 服务（header / irradiance / ssr / rtgi 子区）
	 * @param sceneHdrSlot      `scene_hdr` 的 SAMPLED_IMAGE 槽（binding 0 `g_sceneHdr`）
	 * @param depthSlot         全分辨率主深度采样堆槽（binding 1 `g_depth`）
	 * @param hiZSlot           共享 Hi-Z 全 mip sampled 槽（binding 2 `g_hiZ`）
	 * @param normalSlot        G-buffer oct 法线采样堆槽（binding 3 `g_normal`）
	 * @param ssgiRawStorageSlot `ssgi_raw` 的 STORAGE_IMAGE 槽（binding 4 `g_ssgiOut`）
	 * @param gridSlots         `rtgiGrid0..8` 的堆槽数组（binding 36..44）
	 * @param emissiveSlots     `rtgiEmissiveGrid0..8` 的堆槽数组（binding 64..72）
	 * @param gridSamplerSlot   `rtgiGridSampler` 在 sampler heap 的槽号（binding 45）
	 * @throw std::runtime_error makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	SsgiTraceBody(DeviceContext& device, Resources& resources, SceneDataService& sceneData,
		uint32_t sceneHdrSlot, uint32_t depthSlot, uint32_t hiZSlot, uint32_t normalSlot,
		uint32_t ssgiRawStorageSlot,
		const std::array<uint32_t, Resources::kRtgiGridImageCount>& gridSlots,
		const std::array<uint32_t, Resources::kRtgiGridImageCount>& emissiveSlots,
		uint32_t gridSamplerSlot) {
		std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_sceneHdr", HeapSlot{sceneHdrSlot}},
			{"g_depth", HeapSlot{depthSlot}},
			{"g_hiZ", HeapSlot{hiZSlot}},
			{"g_normal", HeapSlot{normalSlot}},
			{"g_ssgiOut", HeapSlot{ssgiRawStorageSlot}},
			{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
			{"sceneIrradiance", HeapSlot{sceneData.irradianceSlot()}},
			{"sceneSsr", HeapSlot{sceneData.ssrSlot()}},
			{"rtgiParams", HeapSlot{sceneData.rtgiSlot()}},
		};
		static_assert(kRtgiGridBindingNames.size() == Resources::kRtgiGridImageCount,
			"rtgiGrid 名字表长度必须与 9 枚槽数组一致（漏一枚 = 某系数 3D 纹理永远读 0）");
		for (uint32_t i = 0; i < Resources::kRtgiGridImageCount; ++i)
			bindings.emplace_back(kRtgiGridBindingNames[i], HeapSlot{gridSlots[i]});
		for (uint32_t i = 0; i < Resources::kRtgiGridImageCount; ++i)
			bindings.emplace_back(kRtgiEmissiveGridBindingNames[i], HeapSlot{emissiveSlots[i]});
		const std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplerBindings{
			{"rtgiGridSampler", HeapSamplerSlot{gridSamplerSlot}},
		};
		shader.emplace(makeMappedCompute(device.getDevice(),
			"generated_shaders/ssgi_trace.comp.spv", bindings, samplerBindings,
			resources.getDescriptorHeap().getDescriptorSize(),
			resources.getSamplerHeap().getDescriptorSize(), &resources.computeAccessLog()));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("ssgi: trace shader ready（scene_hdr slot {} / depth slot {} / hi_z slot {} / "
				"normal slot {} / ssgi_raw storage slot {} / gridSampler slot {}）",
				sceneHdrSlot, depthSlot, hiZSlot, normalSlot, ssgiRawStorageSlot, gridSamplerSlot);
	}

	/**
	 * 注入本帧帧号（确定性时域抖动相位的唯一自变量；不吃墙钟 ⟹ V7）。
	 * @param list 本帧绘制列表（执行器在 record 前注入，引用只在本次 record 有效）
	 */
	void setFrameContext(const FrameDrawList& list) override { frameId = list.frameId; }

	/** 组数由执行器按 imageExtent + sizeFrom = ssgi_raw 算好 ⟹ 本节点体不 own dispatch。 */
	bool ownsDispatch() const override { return false; }

	/**
	 * 录一次 SSGI trace dispatch。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       执行器按 sizeExtent（ssgi_raw 半分辨率）与 workgroup 8×8×1 算好的组数
	 * @param sizeExtent   本 pass 输出附件（ssgi_raw）的 extent（半分辨率）
	 * @param renderExtent 本帧渲染网格（全分辨率，push 的 fullExtent）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		if (!shader)
			return;
		const SsgiTracePush push{
			.outExtent = {sizeExtent.width, sizeExtent.height},
			.fullExtent = {renderExtent.width, renderExtent.height},
			.frameIndex = frameId,
			.pad = 0u,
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
	uint32_t frameId = 0u;  ///< 本帧引擎确定性帧号（setFrameContext 注入）
};

}  // namespace Knodax
