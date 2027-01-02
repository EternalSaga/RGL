/**
 * bloom_pass —— HDR bloom 后处理链的 compute 节点体（kdxframe，门 `bloom.enabled`）。
 *
 * ## 它做什么
 *
 * 四段一条链，每段一个实例（`BloomStage` 选 shader 与绑定面）：
 *   1. `prefilter`：读 tonemap 当前色输入（全分辨率）→ 4×4 box + 软阈值 → `bloom_prefiltered`
 *      （1/4 分辨率 storage）；
 *   2. `blurH`：`bloom_prefiltered` → 横向 Gaussian → `bloom_blur_h`；
 *   3. `blurV`：`bloom_blur_h` → 纵向 Gaussian → `bloom_blur_v`；
 *   4. `apply`：读当前色输入 + `bloom_blur_v` → 双线性上采样加回 → `bloom_out`（全分辨率）。
 * 图侧负责 pass 位置、附件、布局转换与 dispatch 组数；本模块只录自己的 dispatch。
 *
 * ## 门关 = 构造首行早退
 *
 * `enabled = false` 时构造函数一个 Vulkan 调用都不发：不取槽、不建 shader object。图里也没有
 * 这四条 pass（`planBloom` 只在 bloom 特性生效时插），所以出厂图逐位不变是构造性的。
 *
 * ## 与图侧的契约
 *
 *  · pass state = `pass_vocabulary` 的四条 `kBloom*State`（ComputeRegistry 条目名）；
 *  · 四张 RT 的 sampled/storage 双槽由 `assembleHdrAoChain` 构造前一次性 ensure
 *    （`ensureBloomSlots`），本类只借（不重复 ensure：重复会多一条启动日志，并把「谁负责
 *    建 RT」变成两处）；
 *  · 1/4 分辨率档的 extent 口径 = `resolvedRtExtent`（与执行器逐帧装配同一个函数）；
 *  · dispatch = imageExtent，sizeFrom = 自己的输出附件，workgroup = 8×8×1（shader 同值）。
 *
 * ## 参数
 *
 * `BloomTuning` 由装配层从 RuntimeConfig 传进来、构造期拷一份持有（不设全局单例）。
 * `radiusPx` 在这里换算成 1/4 texel 的 σ = clamp(radiusPx / 4, 0.5, 8)；shader 的核长固定，
 * 改半径不重编译。
 */

export module bloom_pass;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸 + compute access log）
import scene_data;            // SceneDataService（headerSlot，prefilter 读曝光）
import render_graph;          // BloomSlots / kBloomScale / resolvedRtExtent
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // BloomPrefilterPush / BloomBlurPush / BloomApplyPush
import runtime_config;        // BloomTuning

namespace Knodax {

/** bloom 链的四段（一段一个节点体实例；push/绑定面各不相同）。 */
export enum class BloomStage : uint8_t {
	prefilter = 0,  ///< 4×4 box 降采样 + 软阈值（读成片，写 1/4 图）
	blurH,          ///< 横向 Gaussian
	blurV,          ///< 纵向 Gaussian
	apply,          ///< 上采样加回（读成片 + 1/4 辉光，写全分辨率 bloom_out）
};

/** 装配层交给 bloom 节点体的槽集合：tonemap 当前色输入 + 四张 RT 的双槽。 */
export struct BloomPassInputs {
	uint32_t colorSlot = 0;  ///< 色输入的 SAMPLED_IMAGE 堆槽（= tonemap 当前色输入）
	BloomSlots slots;        ///< 四张 bloom RT 的 sampled/storage 槽（ensureBloomSlots 产物）
};

/**
 * HDR bloom 链的 compute 节点体（四段共用一个类，按 `BloomStage` 决定 shader 与绑定）。
 *
 * 析构只毁自己的 shader object；四张 RT 归 RenderTargetCache、堆槽归 Resources。
 */
export class BloomPass final : public ComputePassBody {
public:
	/**
	 * @param device       设备层（raii device）
	 * @param resources    资源层（descriptor heap 尺寸 / compute access log）
	 * @param sceneData    scene data 服务（prefilter 的 binding 22 头区）
	 * @param stage        本实例负责哪一段
	 * @param tuning       bloom 调参（构造期拷一份；`enabled` 是门）
	 * @param inputs       色输入槽 + 四张 RT 双槽（调用方先 ensureBloomSlots）
	 * @param renderExtent 全分辨率渲染网格（1/4 档由 resolvedRtExtent 现算）
	 * @param enabled      门位（= BloomTuning.enabled 的创建期值）。false = 首行早退
	 * @throw std::runtime_error 门开时：makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	BloomPass(DeviceContext& device, Resources& resources, SceneDataService& sceneData,
		BloomStage stage, const BloomTuning& tuning, const BloomPassInputs& inputs,
		vk::Extent2D renderExtent, bool enabled);

	/**
	 * 录一次 dispatch。线程/相位 = 图 pass 循环内、图属附件 barrier 之后、任何 render pass 之外。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       逐轴组数（执行器按 sizeFrom = 本段输出附件与 8×8×1 算好）
	 * @param sizeExtent   本段输出附件的 extent（prefilter/blur = 1/4，apply = 全分辨率）
	 * @param renderExtent 本帧渲染网格（本实现只作越界守卫旁证，不参与算式）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

private:
	BloomStage stage = BloomStage::prefilter;  ///< 本实例负责哪一段
	BloomTuning tuning;                        ///< 构造期拷的调参（门位含在内）
	/// bloom 链的 compute shader object（门关 = 空）。
	std::optional<vk::raii::ShaderEXT> shader;
};

BloomPass::BloomPass(DeviceContext& device, Resources& resources, SceneDataService& sceneData,
	BloomStage stage, const BloomTuning& tuning, const BloomPassInputs& inputs,
	vk::Extent2D /*renderExtent*/, bool enabled) {
	// 🔴 门关 = 首行早退（零分配、零 shader object、零设备调用）。
	if (!enabled)
		return;
	this->stage = stage;
	this->tuning = tuning;
	std::string_view spv;
	std::vector<std::pair<std::string_view, HeapSlot>> bindings;
	switch (stage) {
		case BloomStage::prefilter:
			spv = "generated_shaders/bloom_prefilter.comp.spv";
			bindings = {{"g_sceneColor", HeapSlot{inputs.colorSlot}},
				{"g_bloomPrefiltered", HeapSlot{inputs.slots.prefiltered.storage}},
				{"sceneHeader", HeapSlot{sceneData.headerSlot()}}};
			break;
		case BloomStage::blurH:
			spv = "generated_shaders/bloom_blur.comp.spv";
			bindings = {{"g_input", HeapSlot{inputs.slots.prefiltered.sampled}},
				{"g_bloomBlurred", HeapSlot{inputs.slots.blurH.storage}}};
			break;
		case BloomStage::blurV:
			spv = "generated_shaders/bloom_blur.comp.spv";
			bindings = {{"g_input", HeapSlot{inputs.slots.blurH.sampled}},
				{"g_bloomBlurred", HeapSlot{inputs.slots.blurV.storage}}};
			break;
		case BloomStage::apply:
			spv = "generated_shaders/bloom_apply.comp.spv";
			bindings = {{"g_sceneColor", HeapSlot{inputs.colorSlot}},
				{"g_bloomBlurred", HeapSlot{inputs.slots.blurV.sampled}},
				{"g_bloomOut", HeapSlot{inputs.slots.out.storage}}};
			break;
	}
	shader.emplace(makeMappedCompute(device.getDevice(), std::string{spv}, bindings,
		resources.getDescriptorHeap().getDescriptorSize(),
		&resources.computeAccessLog()));
}

void BloomPass::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
	vk::Extent2D /*renderExtent*/) {
	if (!shader)
		return;  // 门关兜底（正常路径构造函数已早退，图里也没有这些 pass）
	const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	const std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	// 每段的 push 只在自己那一支里声明（段间字段不同轴；pad 只加在真的需要 4B 对齐的位置）。
	switch (stage) {
		case BloomStage::prefilter: {
			const BloomPrefilterPush push{
				.outWidth = sizeExtent.width,
				.outHeight = sizeExtent.height,
				.threshold = tuning.threshold,
				.knee = tuning.knee,
			};
			cmd.pushDataEXT(vk::PushDataInfoEXT(0,
				vk::HostAddressRangeConstEXT(&push, sizeof(push))));
			break;
		}
		case BloomStage::blurH:
		case BloomStage::blurV: {
			const BloomBlurPush push{
				.width = sizeExtent.width,
				.height = sizeExtent.height,
				// 全分辨率像素 → 1/4 texel（一个 quarter texel = 4 全分辨率像素），clamp 成
				// 有意义的核宽（0 会让权重全 exp(0) = 盒式平均，> 8 已超出 17 tap 的支撑）。
				.sigma = std::clamp(tuning.radiusPx / 4.0f, 0.5f, 8.0f),
				.axis = stage == BloomStage::blurH ? 0u : 1u,
			};
			cmd.pushDataEXT(vk::PushDataInfoEXT(0,
				vk::HostAddressRangeConstEXT(&push, sizeof(push))));
			break;
		}
		case BloomStage::apply: {
			const BloomApplyPush push{
				.width = sizeExtent.width,
				.height = sizeExtent.height,
				.intensity = tuning.intensity,
			};
			cmd.pushDataEXT(vk::PushDataInfoEXT(0,
				vk::HostAddressRangeConstEXT(&push, sizeof(push))));
			break;
		}
	}
	cmd.dispatch(groups[0], groups[1], groups[2]);
}

}  // namespace Knodax
