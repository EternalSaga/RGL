export module fsr_body;

/**
 * fsr_body —— 可替换上采样节点（阶段 1 `aa.fsr`）的**图内 compute 节点体**（kdxframe）。
 *
 * ## 缝 = dispatch / 黑盒实现所有权那一半
 *
 * 图拥有 pass 位置（tonemap 之前）、`upscale_out` 图属 RT 附件规格（extentBase=swapchain）与
 * 逻辑依赖边（输出 storageImageWrite、读链头色/velocity/depth sampleRead），并产布局链/barrier；
 * 本节点体持有 vendor `FsrUpscaler`（阶段 1 黑盒实现），拥有 dispatch 与 vendor 私有图/内部同步。
 * 阶段 3 换自家 Slang 实现只换本节点体与目录能力位，图拓扑不变。
 *
 * ## 布局与描述符纪律
 *
 *  · 图属附件（输入三图 + `upscale_out`）的布局转换全由图的 barrier 计划发；本节点体**不发**
 *    任何图属附件的 layout barrier（申报 state 与图布局成对一致：输入 SRO / 输出 GENERAL）。
 *  · vendor VK 后端逐 job 走 `vkCmdBindDescriptorSets`（切回 classic 模式）⟹ `recordFrame`
 *    之后**立即**重绑 descriptor heap（与 Renderer 共用 `vk_resources::bindDescriptorHeaps`）。
 *  · resize（渲染或上屏 extent 变化）：`preFrame` 里 waitIdle + 重建 `FsrUpscaler` +
 *    `dispatchedOnce=false`；`upscale_out` RT 由执行器 ensure/退役重建。
 *
 * ## 生命周期
 *
 * 所有权在 `ComputeRegistry`；只在终图有 `upscale` compute pass 时由 `registerFsrBody` 构造
 * （门关 = 无节点体 = 零分配零命令）。引用的 DeviceContext / Resources / RenderTargetCache
 * 由装配层保证活过录制期。
 */

import kdxstd;
import kdxglm;
import kdxvk;
import kdxlogger;
import vk_device;             // DeviceContext
import vk_resources;          // Resources / bindDescriptorHeaps
import render_target_cache;   // RenderTargetCache / RtAttachment
import render_graph;          // RgPassPlan / kUpscaleOutName
import compute_registry;      // ComputePassBody
import frame_draw_list;       // FrameDrawList（setFrameContext）
import fsr_upscaler;          // FsrUpscaler / FsrFrameInput
import taa_jitter;            // contentShiftPx / invalidatesTemporalHistory

namespace Knodax {

/**
 * `upscale` compute pass 的节点体（bodyOwned）。
 */
export class FsrPassBody final : public ComputePassBody {
public:
	/**
	 * @param device        设备层
	 * @param resources     资源层（descriptor heap 重绑 / 深度图）
	 * @param rtCache       RT 缓存（输入色/速度场与输出 upscale_out 的图属 RT）
	 * @param renderExtent  首建渲染分辨率（= FSR renderSize / maxRenderSize）
	 * @param upscaleExtent 首建上屏分辨率（= FSR upscaleSize / maxUpscaleSize）
	 * @param colorName     图里 upscale pass 的色输入附件名（链头）
	 * @param velocityName  图里 upscale pass 的速度场附件名
	 * @param colorBaseSpace 色输入是否已在基空间（taa_out 档 ⟹ 内容位移申报 0）
	 * @param temporal      时域累积开关（false = 每帧 reset 的纯空间）
	 */
	FsrPassBody(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, std::string colorName,
		std::string velocityName, bool colorBaseSpace, bool temporal)
		: device(device), resources(resources), rtCache(rtCache),
		  colorName(std::move(colorName)), velocityName(std::move(velocityName)),
		  colorBaseSpace(colorBaseSpace), temporal(temporal),
		  fsr(std::make_unique<FsrUpscaler>(device, resources, renderExtent, upscaleExtent,
			  temporal)) {}

	/** 本节点体自己 dispatch（bodyOwned 契约；执行器传的 groups 是占位，不消费）。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 取本帧标量（相机 near/far/fov、曝光、抖动、历史失效位）。引用只在本次 record 期间有效
	 * ⟹ 立刻拷标量，不存指针。
	 * @param list 本帧绘制列表
	 */
	void setFrameContext(const FrameDrawList& list) override {
		nearPlane = list.fsrNear;
		farPlane = list.fsrFar;
		fovVertical = list.fsrFovVertical;
		jitterPx = list.fsrJitterPx;
		exposure = list.sceneData.exposure;
		historyEvents = list.historyEvents;
	}

	/**
	 * 帧首重建（旧 `Renderer::fsrPreFrame` 的职责）：渲染或上屏 extent 变化 → waitIdle +
	 * 重建 `FsrUpscaler` + `dispatchedOnce=false`（vendor 共享图按 maxRenderSize 定尺寸，
	 * 时域历史全丢）。`upscale_out` RT 由执行器 ensure 正常退役/重建。
	 * @param renderExtent    本帧渲染网格
	 * @param swapchainExtent 本帧上屏 extent
	 */
	void preFrame(vk::Extent2D renderExtent, vk::Extent2D swapchainExtent) override {
		if (fsr && fsr->getRenderExtent() == renderExtent
			&& fsr->getUpscaleExtent() == swapchainExtent)
			return;
		device.getDevice().waitIdle();
		fsr = std::make_unique<FsrUpscaler>(device, resources, renderExtent, swapchainExtent,
			temporal);
		dispatchedOnce = false;
	}

	/**
	 * 录一次 vendor 上采样（bodyOwned；图属附件 barrier 已在此之前发射）。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（本节点体只作归因）
	 * @param groups       bodyOwned 占位 {0,0,0}（不使用）
	 * @param sizeExtent   不使用
	 * @param renderExtent 不使用
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override;

	/** @return 当前 vendor context 的渲染分辨率（`/state` fsr 段）。 */
	[[nodiscard]] vk::Extent2D getRenderExtent() const {
		return fsr ? fsr->getRenderExtent() : vk::Extent2D{};
	}
	/** @return 当前 vendor context 的上屏分辨率（`/state` fsr 段）。 */
	[[nodiscard]] vk::Extent2D getUpscaleExtent() const {
		return fsr ? fsr->getUpscaleExtent() : vk::Extent2D{};
	}

private:
	/** 按图附件名从 RT 缓存取图（缺失 = 装配错，throw 点名）。 */
	[[nodiscard]] vk::Image attachmentImage(std::string_view name) const;

	DeviceContext& device;
	Resources& resources;
	RenderTargetCache& rtCache;
	std::string colorName;
	std::string velocityName;
	bool colorBaseSpace = false;
	bool temporal = false;
	bool dispatchedOnce = false;
	// 本帧标量（setFrameContext 拷入）
	float nearPlane = 0.05f;
	float farPlane = 1000.0f;
	float fovVertical = 1.0f;
	glm::vec2 jitterPx{0.0f, 0.0f};
	float exposure = 1.0f;
	HistoryEvents historyEvents = 0u;
	std::unique_ptr<FsrUpscaler> fsr;
};

vk::Image FsrPassBody::attachmentImage(std::string_view name) const {
	// 图属附件由执行器 ensureOffscreenAttachments 在 pass 循环之前建好（缺 = 装配错）。
	auto* rt = rtCache.find(std::string{name});
	if (rt == nullptr)
		throw std::runtime_error("FsrPassBody: 图属附件 '" + std::string{name}
			+ "' 不在 RT 缓存（ensureOffscreenAttachments 未建或图/装配漂移）");
	return static_cast<vk::Image>(rt->image.image);
}

void FsrPassBody::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
	const std::array<uint32_t, 3>& /*groups*/, vk::Extent2D /*sizeExtent*/,
	vk::Extent2D /*renderExtent*/) {
	if (!fsr)
		return;
	FsrFrameInput in{};
	in.color = attachmentImage(colorName);
	in.velocity = attachmentImage(velocityName);
	in.output = attachmentImage(kUpscaleOutName);
	in.depth = *resources.getDepthImage();
	in.nearPlane = nearPlane;
	in.farPlane = farPlane;
	in.fovVertical = fovVertical;
	in.exposure = exposure;
	// 申报给 FSR 的是**内容位移**（不是投影注入量，Y 反号）；色输入已在基空间则位移为 0。
	const auto colorShift = contentShiftPx(jitterPx);
	const float shiftScale = colorBaseSpace ? 0.0f : 1.0f;
	in.contentShiftX = colorShift.x * shiftScale;
	in.contentShiftY = colorShift.y * shiftScale;
	// 时域重置：首帧（没 dispatch 过）+ 同一份 HistoryEvents 的失效位（首帧 / resize / 相机跳切）。
	in.reset = !dispatchedOnce || invalidatesTemporalHistory(historyEvents);
	if (!dispatchedOnce) {
		if (auto* lg = KDXLogger::getInstance())
			lg->info("FSRDIAG near={} far={} fov={} exposure={} contentShift=({},{})",
				in.nearPlane, in.farPlane, in.fovVertical, in.exposure,
				in.contentShiftX, in.contentShiftY);
		dispatchedOnce = true;
	}
	fsr->recordFrame(cmd, in);
	// vendor 的 VK 后端逐 job 走 `vkCmdBindDescriptorSets` ⟹ CB 被切回 classic 模式，heap
	// 绑定作废；立刻重绑（后续还有 tonemap / imgui 等 pass）。单源函数与 Renderer 共用。
	bindDescriptorHeaps(cmd, resources);
}

}  // namespace Knodax
