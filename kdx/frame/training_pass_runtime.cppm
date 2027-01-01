module;
#include <vk_mem_alloc.h>  // vmaFlushAllocation（GT 宿主上传缓冲 flush 的唯一 C 入口）
export module training_pass:runtime;

/**
 * training_pass:runtime —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c/阶段 4 切片 2 dev-only 训练图特性
 * （`upscale.train`）的**训练运行时构造/资源装配面**（kdxframe；只在训练子系统声明且训练
 * 模式激活时构造）。
 *
 * ## 缝 = 生命周期阶段（构造期装配 vs 逐帧节点体录制 vs shader 烘焙）
 *
 * 本分区做一次构造期工作：宿主已加载的 GT（以及 `loss="l2_temporal"` 时的 prev GT / velocity）
 * 校验/分配 host-visible buffer + 描述符槽、ensure 训练图属附件（l2 = 14 枚；l2_temporal 追加
 * 末尾 5 枚 ↔ 19 枚）并收集 sampled/storage 槽、解析前向 external 输入槽、领一份线性 clamp
 * sampler、分配切片 3a 的 GPU-only 定点累加缓冲。shader object 烘焙住独立分区
 * `training_pass:shaders`（`:impl` 在构造完 runtime 后调它，避免 `:runtime ↔ :shaders` 互相
 * import 的环）。失效形态 = 槽缺失/规格漂移/构造期 throw，与节点体录制期（push/dispatch
 * 归属）不同轴。
 *
 * 拆出触发 = 3B-2b-2b 给训练段加 pass7 adjoint 后 `training_pass_impl.cppm` 从 HEAD 457 代码行
 * 越过 500 代码行护栏；阶段 4 切片 2 再按「资源装配 vs shader 烘焙」把 shader object 构造搬去
 * `:shaders`（不压行数）。接口分区式样照 `upscale_own:core`：主接口不 re-export `:runtime`
 * ⟹ 公开面零增长，只有同模块的 `:impl` 兄弟分区 import。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 pass 时调用方首行返回，不调用本分区（不分配 buffer/槽、不 ensure RT、
 * 不建 shader object）⟹ 交付 `aa=fsr` 图零影响。
 */

import kdxstd;
import kdxvk;
import VmaRaii;               // VmaBuffer（三枚训练 buffer 的 RAII 持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap / sampler heap / allocSlot）
import render_target_cache;   // RenderTargetCache + defaultAttachmentSpec（训练图附件规格单源）
import render_graph;          // trainingImageAttachmentDescs / resolveRgFormat / kTraining*Name / kUpscale*Name
import upscale_types;         // UpscaleFrameParityState / UpscaleOptimizerState（共享状态）
import vkerror;               // Error / ErrorCode

namespace Knodax {

/** 一枚训练图附件的 sampled / storage 槽（无对应描述符 = nullopt）。 */
export struct TrainingImageSlots {
	std::optional<uint32_t> sampled;
	std::optional<uint32_t> storage;
};

/**
 * 训练运行时（l2 9 条 / l2_temporal 13 条 pass 共享：buffer + 图槽 + shader object + 外部输入槽）。
 */
export struct TrainingRuntime {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	vk::Extent2D renderExtent{};
	vk::Extent2D upscaleExtent{};
	/// 形态位（= TrainingConfig.loss=="l2_temporal"）：true 时所有时域资源/槽/shader 才装配。
	bool temporalLoss = false;
	float temporalWeight = 0.0f;
	VmaBuffer gtBuffer{};
	VmaBuffer lossScalarBuffer{};
	VmaBuffer dparamsBuffer{};
	/// 阶段 4 切片 2：prev GT（输出分辨率）与 velocity（render 网格）宿主上传缓冲（仅时域形态）。
	VmaBuffer prevGtBuffer{};
	VmaBuffer velocityBuffer{};
	/// 阶段 4 切片 3a：时间维 warp 转置的确定性定点累加缓冲（GPU-only，仅时域形态）。
	VmaBuffer prevOutDgradAccumBuffer{};
	uint32_t gtBufferSlot = 0;
	uint32_t lossScalarSlot = 0;
	uint32_t dparamsBufferSlot = 0;
	uint32_t prevGtBufferSlot = 0;
	uint32_t velocityBufferSlot = 0;
	uint32_t prevOutDgradAccumSlot = 0;
	/// 图槽：0..13 = 基础 14 枚；14..17 = 时域 4 枚（prev_out / prev_gt / velocity / temporal_diff）；
	/// 18 = 切片 3a 的 `training_prev_out_dgrad`。
	std::array<TrainingImageSlots, 19> images{};
	/// velocity 输入尺寸（render 网格；shader 的 outRes/velRes 缩放来源）。
	uint32_t velocityWidth = 0;
	uint32_t velocityHeight = 0;
	uint32_t upscaleOutSampled = 0;
	uint32_t defaultExposureSampled = 0;
	uint32_t defaultReactivityMaskSampled = 0;
	/// 前向 rcas / pass7 当前相位槽：[0] = 偶相位（internal_upscaled_2）、[1] = 奇相位（_1）
	std::array<uint32_t, 2> rcasInputSlots{};
	/// 前向 pass5 的 accumulation srv 相位槽：[0] = 偶相位（accumulation_1）、
	/// [1] = 奇相位（accumulation_2）
	std::array<uint32_t, 2> accumulationInputSlots{};
	/// 前向 pass6 的 luma_history srv 相位槽：[0] = 偶（_1）、[1] = 奇（_2）
	std::array<uint32_t, 2> lumaHistorySlots{};
	/// 前向 pass6 的 currentLuma srv 相位槽：[0] = 偶（_1）、[1] = 奇（_2）
	std::array<uint32_t, 2> currentLumaSlots{};
	uint32_t paramBufferSlot = 0;
	/// pass7 adjoint 的前向输入槽（链头色输入名由图事实解析，存在 `inputColorName`）
	std::string inputColorName;
	uint32_t dilatedReactiveMasksSampled = 0;
	uint32_t dilatedMotionVectorsSampled = 0;
	uint32_t farthestDepthMip1Sampled = 0;
	uint32_t intermediateFp16x1Sampled = 0;
	uint32_t inputColorSampled = 0;
	/// 阶段 3B-2b-2c：pass5 adjoint 重放的输入图槽
	uint32_t reconstructedPrevNearestDepthSampled = 0;
	uint32_t dilatedDepthSampled = 0;
	uint32_t shadingChangeSampled = 0;
	/// 线性 clamp sampler（与 pass 5/7 同款：LINEAR/LINEAR/CLAMP_TO_EDGE）
	uint32_t linearClampSamplerSlot = 0;
	uint32_t samplerDescriptorSize = 0;
	vk::SamplerCreateInfo linearClampSamplerInfo{};
	/// 阶段 3B-2b-1/3B-2b-2b：与 upscale 运行时共享的本帧相位 + 常量快照
	std::shared_ptr<UpscaleFrameParityState> frameParity;
	/// 上一条 training_loss/rcas/accum 录到的输出分辨率（bodyOwned reduce 的 push 来源；逐帧填）
	vk::Extent2D lastOutputExtent{};
	/// 上一条 LR pass（accum LR / reactivity）录到的 render 分辨率（reduce 的 render 块数来源）
	vk::Extent2D lastRenderExtent{};
	std::optional<vk::raii::ShaderEXT> uploadShader;
	std::optional<vk::raii::ShaderEXT> lossShader;
	/// 阶段 4 切片 2（仅 temporal 形态烘焙）：prev GT / velocity 上传（复用 gt upload SPV）、
	/// l2_temporal loss 与 temporal dloss。
	std::optional<vk::raii::ShaderEXT> prevGtUploadShader;
	std::optional<vk::raii::ShaderEXT> velocityUploadShader;
	std::optional<vk::raii::ShaderEXT> lossTemporalShader;
	std::optional<vk::raii::ShaderEXT> temporalDlossShader;
	/// 阶段 4 切片 3a（仅 temporal 形态烘焙）：clear / adjoint / finalize 三枚转置 shader。
	std::optional<vk::raii::ShaderEXT> prevOutClearShader;
	std::optional<vk::raii::ShaderEXT> prevOutAdjointShader;
	std::optional<vk::raii::ShaderEXT> prevOutFinalizeShader;
	std::optional<vk::raii::ShaderEXT> reduceShader;
	/// rcas adjoint 双相位 shader object：[0] = 偶相位（读 _2）、[1] = 奇相位（读 _1）
	std::array<std::optional<vk::raii::ShaderEXT>, 2> rcasAdjointShaders;
	/// pass7 adjoint 双相位 shader object：[p] 读**相反**相位的 internal_upscaled 历史
	/// （p=0 偶相位当前 = _2 ⟹ 历史 _1；p=1 奇相位当前 = _1 ⟹ 历史 _2）
	std::array<std::optional<vk::raii::ShaderEXT>, 2> accumAdjointShaders;
	std::optional<vk::raii::ShaderEXT> accumLrAdjointShader;
	/// pass6 adjoint 双相位 shader object：[p] 读前向 pass6 的 luma/luma_history srv 相位
	/// （p=0 偶 → _1；p=1 奇 → _2）
	std::array<std::optional<vk::raii::ShaderEXT>, 2> instabilityAdjointShaders;
	/// pass5 4 旋钮 adjoint 双相位 shader object：[p] 读前向 pass5 的 accumulation srv 相位
	/// （p=0 偶 → _1；p=1 奇 → _2）
	std::array<std::optional<vk::raii::ShaderEXT>, 2> reactivityAdjointShaders;
	std::optional<vk::raii::ShaderEXT> dparamsReduceShader;

	/**
	 * 构造训练运行时：校验 GT 尺寸/加载附件槽、分配三枚 buffer + 描述符槽 + 8 个 shader
	 * object（含采样器与 pass7 输入槽）。
	 * @param dev 设备层
	 * @param res 资源层
	 * @param rtCache RT 缓存（14 枚训练图附件）
	 * @param render 首建渲染网格
	 * @param upscale 首建上屏/输出分辨率（GT 必须同尺寸）
	 * @param gtPixels 宿主已加载的 GT 像素（`rgba32_sfloat` 行紧凑；装配层用
	 *                 `training_dataset` 唯一入口加载后传入，本分区不背数据解析依赖）
	 * @param gtWidth/gtHeight GT 尺寸（与输出分辨率双检）
	 * @param temporal 阶段 4 切片 2：true = l2_temporal 形态（装配时域槽/缓冲；false = 零挂载）
	 * @param temporalWeight λ_T（仅 temporal 时有意义）
	 * @param prevGtPixels 上一帧 GT 像素（`rgba32_sfloat`，输出分辨率；temporal 时必填）
	 * @param velocityPixels 当前帧 velocity 像素（4 通道 float，render 分辨率；temporal 时必填）
	 * @param velocityWidth/velocityHeight velocity 尺寸（必须 = render 网格）
	 * @param parity 与 upscale 运行时共享的帧相位/常量快照（必须非空）
	 * @param colorName 图事实解析出的链头色输入附件名（pass7 adjoint replay 用；不硬编码）
	 */
	TrainingRuntime(DeviceContext& dev, Resources& res, RenderTargetCache& rtCache,
		vk::Extent2D render, vk::Extent2D upscale, std::vector<float> gtPixels,
		uint32_t gtWidth, uint32_t gtHeight, bool temporal, float temporalWeight,
		std::vector<float> prevGtPixels, std::vector<float> velocityPixels,
		uint32_t velocityWidth, uint32_t velocityHeight,
		std::shared_ptr<UpscaleFrameParityState> parity, std::string colorName);
};

namespace {

/** 装配失败统一出口（消息前缀点名本模块）。 */
[[noreturn]] void refuseTraining(std::string message) {
	throw std::runtime_error("training_pass: " + std::move(message));
}

/** 数字转字符串（不引 fmt：本分区闭包预算贴线，fmt 是外部叶 1 枚）。 */
[[nodiscard]] std::string num(uint64_t value) {
	return std::to_string(value);
}

/** 写一条 storage buffer 描述符到资源堆槽（读/写方向由 shader 反射表决定，描述符同档）。 */
void writeStorageBufferDesc(Resources& resources, const vk::raii::Device& dev, uint32_t slot,
	uint64_t address, vk::DeviceSize bytes, const char* what) {
	const vk::DeviceAddressRangeEXT range{address, bytes};
	vk::ResourceDescriptorInfoEXT desc{};
	desc.type = vk::DescriptorType::eStorageBuffer;
	desc.data.pAddressRange = &range;
	auto slotAddr = resources.getDescriptorHeap().getSlotCpuAddress(slot);
	if (!slotAddr)
		refuseTraining(std::string{what} + " 描述符槽地址解析失败: "
			+ slotAddr.error().describe());
	dev.writeResourceDescriptorsEXT(desc,
		vk::HostAddressRangeEXT{*slotAddr, resources.getDescriptorHeap().getDescriptorSize()});
}

/** ensure 训练图属附件并收集槽（规格 = 共享工厂 → RT 缓存；l2 = 14 枚 / temporal = 19 枚）。 */
std::array<TrainingImageSlots, 19> ensureTrainingImages(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, bool temporal) {
	const auto descs = trainingImageAttachmentDescs(temporal);
	const size_t expected = temporal ? 19u : 14u;
	if (descs.size() != expected)
		refuseTraining("trainingImageAttachmentDescs 返回 " + num(descs.size()) + " 枚 ≠ "
			+ num(expected));
	std::array<TrainingImageSlots, 19> slots{};
	for (size_t i = 0; i < descs.size(); ++i) {
		const RgAttachmentDesc& desc = descs[i];
		// 与 rtSpecFor 同源（全 mip 采样 + storageImage 归一化；prev_out 无 storage）。
		const RtAttachmentSpec spec = defaultAttachmentSpec(vk::ImageAspectFlagBits::eColor,
			desc.mipLevels, vk::ImageUsageFlags{}, desc.storageImage);
		const vk::Format format = resolveRgFormat(desc.format, vk::Format::eUndefined);
		if (format == vk::Format::eUndefined)
			refuseTraining("附件 '" + desc.name + "' 格式 '" + desc.format + "' 不在图格式词表");
		const vk::Extent2D base = desc.extentBase == RgAttachmentExtentBase::swapchain
			? upscaleExtent : renderExtent;
		const vk::Extent2D extent = resolvedRtExtent(desc.extent, desc.extentScale, base);
		auto ensured = rtCache.ensure(desc.name, extent, format, spec);
		if (!ensured)
			refuseTraining("附件 '" + desc.name + "' RT ensure 失败: "
				+ ensured.error().describe());
		const RtAttachment& att = **ensured;
		if (const auto* sampled = att.sampleDescriptor())
			slots[i].sampled = sampled->heapSlot;
		if (const auto storage = rtCache.storageSlot(desc.name))
			slots[i].storage = *storage;
	}
	return slots;
}

/** 构建期：分配并初始化一枚 host 可见的 BDA storage buffer + 描述符槽 + 句柄登记。 */
VmaBuffer makeTrainingBuffer(DeviceContext& device, Resources& resources, uint32_t slot,
	vk::DeviceSize bytes, const char* kind, const char* debugName) {
	auto& dev = device.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
	fa.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
		| VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
	VmaAllocationInfo fad{};
	auto made = resources.getAllocator().createBufferWithAddress(dev, fi, fa, &fad, debugName);
	if (!made)
		refuseTraining(std::string{kind} + " 分配失败: " + made.error().describe());
	VmaBuffer buffer = std::move(*made);
	if (buffer.getMappedData() == nullptr)
		refuseTraining(std::string{kind} + " 分配成功但映射指针为空");
	std::memset(buffer.getMappedData(), 0, static_cast<size_t>(bytes));
	if (vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, bytes)
		!= VK_SUCCESS)
		refuseTraining(std::string{kind} + " flush 失败");
	writeStorageBufferDesc(resources, dev, slot, buffer.getDeviceAddress(), bytes, kind);
	return buffer;
}

/** 构建期：分配一枚 **GPU-only** 的 BDA storage buffer + 描述符槽（切片 3a 的定点累加缓冲；
 *  无 host 映射，内容每帧由 clear pass 覆写，检查设备地址非 0）。 */
VmaBuffer makeDeviceTrainingBuffer(DeviceContext& device, Resources& resources, uint32_t slot,
	vk::DeviceSize bytes, const char* kind, const char* debugName) {
	auto& dev = device.getDevice();
	vk::BufferCreateInfo fi{};
	fi.size = bytes;
	fi.usage = vk::BufferUsageFlagBits::eStorageBuffer
		| vk::BufferUsageFlagBits::eShaderDeviceAddress;
	fi.sharingMode = vk::SharingMode::eExclusive;
	VmaAllocationCreateInfo fa{};
	fa.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	auto made = resources.getAllocator().createBufferWithAddress(dev, fi, fa, nullptr,
		debugName);
	if (!made)
		refuseTraining(std::string{kind} + " 分配失败: " + made.error().describe());
	VmaBuffer buffer = std::move(*made);
	if (buffer.getDeviceAddress() == 0)
		refuseTraining(std::string{kind} + " 分配成功但设备地址为 0（无 BDA）");
	writeStorageBufferDesc(resources, dev, slot, buffer.getDeviceAddress(), bytes, kind);
	return buffer;
}

/** 按名取图属附件的 SAMPLED 槽（缺 = 装配/图漂移，点名 throw）。 */
uint32_t requireSampledSlot(RenderTargetCache& rtCache, std::string_view name, const char* what) {
	const auto slot = rtCache.heapSlot(std::string{name});
	if (!slot)
		refuseTraining(std::string{what} + "（附件 '" + std::string{name}
			+ "'）不在 RT 缓存或没有 SAMPLED 槽");
	return *slot;
}

/** 解析训练图附件槽 + 前向外部输入槽（upscale_out / 缺省槽 / 相位槽 / pass5·7·6 输入）。 */
void resolveTrainingSlots(TrainingRuntime& rt, RenderTargetCache& rtCache) {
	rt.images = ensureTrainingImages(rtCache, rt.renderExtent, rt.upscaleExtent,
		rt.temporalLoss);
	const auto& img = rt.images;
	const size_t expected = rt.temporalLoss ? 19u : 14u;
	for (size_t i = 0; i < expected; ++i) {
		const bool needsStorage = i != 14u;  // 14 = training_prev_out（history、无 storage）
		if (!img[i].sampled || (needsStorage && !img[i].storage))
			refuseTraining("训练图附件槽不齐（第 " + num(i)
				+ " 枚缺 sampled/storage 描述符——"
				   "gt/dloss/loss_partial/loss_readout/rcas_dinput/dparams_partial/"
				   "dparams_readout/accum_partial/dmask_local/dluma_local/dmask/dluma/"
				   "reactivity_partial/instability_dmask；temporal 追加 prev_out/prev_gt/"
				   "velocity/temporal_diff/prev_out_dgrad）");
	}
	rt.upscaleOutSampled = requireSampledSlot(rtCache, kUpscaleOutName, "upscale_out 缺 SAMPLED 槽");
	rt.defaultExposureSampled = requireSampledSlot(rtCache, kUpscaleDefaultExposureName,
		"upscale_default_exposure 缺 SAMPLED 槽（前向 upscale_own 必须先 ensure）");
	rt.defaultReactivityMaskSampled = requireSampledSlot(rtCache,
		kUpscaleDefaultReactivityMaskName,
		"upscale_default_reactivity_mask 缺 SAMPLED 槽（pass5 adjoint external 输入）");
	// 前向 rcas / pass7 当前相位槽（单源 = upscale_tables::upscaleResolveBindingId：当前 uav
	// 偶相位 = internalUpscaledColor2、奇相位 = internalUpscaledColor1）。
	const auto slotEven = rtCache.heapSlot(std::string{kUpscaleInternalUpscaled2Name});
	const auto slotOdd = rtCache.heapSlot(std::string{kUpscaleInternalUpscaled1Name});
	if (!slotEven || !slotOdd)
		refuseTraining("前向 internal_upscaled_1/2 相位槽缺 SAMPLED（不在 RT 缓存）");
	rt.rcasInputSlots[0] = *slotEven;
	rt.rcasInputSlots[1] = *slotOdd;
	// 前向 pass5 的 accumulation srv 相位槽（偶 → _1、奇 → _2，同 upscaleParitySlots）。
	const auto accumEven = rtCache.heapSlot(std::string{kUpscaleAccumulation1Name});
	const auto accumOdd = rtCache.heapSlot(std::string{kUpscaleAccumulation2Name});
	if (!accumEven || !accumOdd)
		refuseTraining("前向 accumulation_1/2 相位槽缺 SAMPLED（不在 RT 缓存）");
	rt.accumulationInputSlots[0] = *accumEven;
	rt.accumulationInputSlots[1] = *accumOdd;
	// 前向 pass6 的 lumaHistory / currentLuma srv 相位槽（偶 → _1、奇 → _2，同
	// upscaleParitySlots：lumaHistorySrv/currentLumaSrv）。
	const auto histEven = rtCache.heapSlot(std::string{kUpscaleLumaHistory1Name});
	const auto histOdd = rtCache.heapSlot(std::string{kUpscaleLumaHistory2Name});
	if (!histEven || !histOdd)
		refuseTraining("前向 luma_history_1/2 相位槽缺 SAMPLED（不在 RT 缓存）");
	rt.lumaHistorySlots[0] = *histEven;
	rt.lumaHistorySlots[1] = *histOdd;
	const auto lumaEven = rtCache.heapSlot(std::string{kUpscaleLuma1Name});
	const auto lumaOdd = rtCache.heapSlot(std::string{kUpscaleLuma2Name});
	if (!lumaEven || !lumaOdd)
		refuseTraining("前向 luma_1/2 相位槽缺 SAMPLED（不在 RT 缓存）");
	rt.currentLumaSlots[0] = *lumaEven;
	rt.currentLumaSlots[1] = *lumaOdd;
	// 阶段 3B-2b-2b/2c：pass7/pass5 adjoint 的前向输入图槽（全部已由前向 8 pass 产出）。
	rt.dilatedReactiveMasksSampled = requireSampledSlot(rtCache,
		kUpscaleDilatedReactiveMasksName, "pass7 adjoint 输入 dilated_reactive_masks 缺槽");
	rt.dilatedMotionVectorsSampled = requireSampledSlot(rtCache,
		kUpscaleDilatedMotionVectorsName, "pass7/pass5 adjoint 输入 dilated_motion_vectors 缺槽");
	rt.farthestDepthMip1Sampled = requireSampledSlot(rtCache, kUpscaleFarthestDepthMip1Name,
		"pass7 adjoint 输入 farthest_depth_mip1 缺槽");
	rt.intermediateFp16x1Sampled = requireSampledSlot(rtCache, kUpscaleIntermediateFp16x1Name,
		"pass7 adjoint 输入 intermediate_fp16x1 缺槽");
	rt.inputColorSampled = requireSampledSlot(
		rtCache, rt.inputColorName, "pass7 adjoint 链头色输入缺 SAMPLED 槽");
	rt.reconstructedPrevNearestDepthSampled = requireSampledSlot(rtCache,
		kUpscaleReconstructedPrevNearestDepthName,
		"pass5 adjoint 输入 reconstructed_prev_nearest_depth 缺槽");
	rt.dilatedDepthSampled = requireSampledSlot(rtCache, kUpscaleDilatedDepthName,
		"pass5 adjoint 输入 dilated_depth 缺槽");
	rt.shadingChangeSampled = requireSampledSlot(rtCache, kUpscaleShadingChangeName,
		"pass5 adjoint 输入 shading_change 缺槽");
}

/** 分配 runtime 描述符槽（GT / loss 标量 / dParams / 参数只读；temporal 追加两枚上传缓冲）。 */
void allocateTrainingDescriptorSlots(TrainingRuntime& rt, Resources& res) {
	const auto alloc = [&](const char* name, const char* what) {
		auto slot = res.allocSlot(SlotSegment::Runtime, name);
		if (!slot)
			refuseTraining(std::string{what} + "描述符槽分配失败: " + slot.error().describe());
		return *slot;
	};
	rt.gtBufferSlot = alloc("training.gt_buffer", "GT 缓冲");
	rt.lossScalarSlot = alloc("training.loss_scalar", "loss 标量");
	rt.dparamsBufferSlot = alloc("training.dparams", "dParams 缓冲");
	rt.paramBufferSlot = alloc("training.param_read", "参数缓冲读");
	if (rt.temporalLoss) {
		rt.prevGtBufferSlot = alloc("training.prev_gt_buffer", "prev GT 缓冲");
		rt.velocityBufferSlot = alloc("training.velocity_buffer", "velocity 缓冲");
		rt.prevOutDgradAccumSlot = alloc("training.prev_out_dgrad_accum",
			"prev-out 转置定点累加缓冲");
	}
}

/** 把宿主像素拷进一张已分配 buffer 并 flush（一次写入；graph 每帧发 hostWrite→read 屏障）。 */
void copyHostPixels(VmaBuffer& buffer, const std::vector<float>& pixels, vk::DeviceSize bytes,
	const char* what) {
	std::memcpy(buffer.getMappedData(), pixels.data(), static_cast<size_t>(bytes));
	if (vmaFlushAllocation(buffer.allocatorBlock->handle, buffer.allocation, 0, bytes)
		!= VK_SUCCESS)
		refuseTraining(std::string{what} + " flush 失败");
}

/** 阶段 4 切片 2/3a：分配时域两个宿主上传缓冲 + GPU-only 定点累加缓冲并登记句柄/对账。 */
void allocateTemporalBuffers(TrainingRuntime& rt, DeviceContext& dev, Resources& res,
	const std::vector<float>& prevGtPixels, const std::vector<float>& velocityPixels,
	vk::DeviceSize gtBytes) {
	// 阶段 4 切片 2：prev GT（输出分辨率）与 velocity（render 网格）上传缓冲。
	if (prevGtPixels.size() * sizeof(float) != static_cast<size_t>(gtBytes))
		refuseTraining("prev GT 像素字节 " + num(prevGtPixels.size() * sizeof(float)) + " ≠ "
			+ num(static_cast<uint64_t>(gtBytes)) + "（rgba32_sfloat，输出分辨率）");
	rt.prevGtBuffer = makeTrainingBuffer(dev, res, rt.prevGtBufferSlot, gtBytes,
		"training prev GT buffer", "training/training_prev_gt_buffer");
	registerBufferHandle(kTrainingPrevGtBufferName, rt.prevGtBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingPrevGtBufferName, gtBytes); !bound)
		refuseTraining("prev GT 写上界对账失败: " + bound.error().describe());
	const vk::DeviceSize velBytes
		= static_cast<vk::DeviceSize>(rt.renderExtent.width) * rt.renderExtent.height * 16u;
	if (velocityPixels.size() * sizeof(float) != static_cast<size_t>(velBytes))
		refuseTraining("velocity 像素字节 " + num(velocityPixels.size() * sizeof(float)) + " ≠ "
			+ num(static_cast<uint64_t>(velBytes)) + "（rgba32_sfloat，render 分辨率）");
	if (rt.velocityWidth != rt.renderExtent.width || rt.velocityHeight != rt.renderExtent.height)
		refuseTraining("velocity 尺寸 " + num(rt.velocityWidth) + "x" + num(rt.velocityHeight)
			+ " ≠ render 网格 " + num(rt.renderExtent.width) + "x"
			+ num(rt.renderExtent.height));
	rt.velocityBuffer = makeTrainingBuffer(dev, res, rt.velocityBufferSlot, velBytes,
		"training velocity buffer", "training/training_velocity_buffer");
	registerBufferHandle(kTrainingVelocityBufferName, rt.velocityBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingVelocityBufferName, velBytes); !bound)
		refuseTraining("velocity 写上界对账失败: " + bound.error().describe());
	copyHostPixels(rt.prevGtBuffer, prevGtPixels, gtBytes, "prev GT 缓冲");
	copyHostPixels(rt.velocityBuffer, velocityPixels, velBytes, "velocity 缓冲");
	// 阶段 4 切片 3a：时间维 warp 转置的 GPU-only 定点累加缓冲（每帧 clear pass 全量清零，
	// 无需 host 初值；句柄登记给图的外部 barrier 物化；字节数来自图注册表单源）。
	const auto accumBytesOpt = bufferAttachmentBytes(kTrainingPrevOutDgradAccumName);
	if (!accumBytesOpt || *accumBytesOpt == 0)
		refuseTraining("training_prev_out_dgrad_accum 未注册字节数（registerTrainingGraphAttachments 未先调用）");
	rt.prevOutDgradAccumBuffer = makeDeviceTrainingBuffer(dev, res, rt.prevOutDgradAccumSlot,
		*accumBytesOpt, "training prev-out dgrad accum buffer",
		"training/training_prev_out_dgrad_accum");
	registerBufferHandle(kTrainingPrevOutDgradAccumName, rt.prevOutDgradAccumBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingPrevOutDgradAccumName, *accumBytesOpt);
		!bound)
		refuseTraining("prev-out 转置累加缓冲写上界对账失败: " + bound.error().describe());
}

/** 分配训练 host-visible buffer（基础 3 枚 + temporal 2 枚）并登记句柄/写上界对账。 */
void allocateTrainingBuffers(TrainingRuntime& rt, DeviceContext& dev, Resources& res,
	std::vector<float>& gtPixels, std::vector<float>& prevGtPixels,
	std::vector<float>& velocityPixels) {
	const vk::DeviceSize gtBytes
		= static_cast<vk::DeviceSize>(rt.upscaleExtent.width) * rt.upscaleExtent.height * 16u;
	if (gtPixels.size() * sizeof(float) != static_cast<size_t>(gtBytes))
		refuseTraining("GT 像素字节 " + num(gtPixels.size() * sizeof(float)) + " ≠ "
			+ num(static_cast<uint64_t>(gtBytes)) + "（rgba32_sfloat）");
	rt.gtBuffer = makeTrainingBuffer(dev, res, rt.gtBufferSlot, gtBytes, "training GT buffer",
		"training/training_gt_buffer");
	const vk::DeviceSize scalarBytes = 16u;
	rt.lossScalarBuffer = makeTrainingBuffer(dev, res, rt.lossScalarSlot, scalarBytes,
		"training loss scalar buffer", "training/training_loss_scalar");
	registerBufferHandle(kTrainingGtBufferName, rt.gtBuffer.buffer);
	registerBufferHandle(kTrainingLossScalarBufferName, rt.lossScalarBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingLossScalarBufferName, scalarBytes); !bound)
		refuseTraining("loss 标量写上界对账失败: " + bound.error().describe());
	const auto gradsBytesOpt = bufferAttachmentBytes(kTrainingDparamsBufferName);
	if (!gradsBytesOpt || *gradsBytesOpt == 0)
		refuseTraining("training_dparams 未注册字节数（registerTrainingGraphAttachments 未先调用）");
	rt.dparamsBuffer = makeTrainingBuffer(dev, res, rt.dparamsBufferSlot, *gradsBytesOpt,
		"training dparams buffer", "training/training_dparams");
	registerBufferHandle(kTrainingDparamsBufferName, rt.dparamsBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingDparamsBufferName, *gradsBytesOpt); !bound)
		refuseTraining("dParams 写上界对账失败: " + bound.error().describe());
	copyHostPixels(rt.gtBuffer, gtPixels, gtBytes, "GT 缓冲");
	if (!rt.temporalLoss) {
		if (!prevGtPixels.empty() || !velocityPixels.empty())
			refuseTraining("loss='l2' 路径不应收到时域输入（prev GT / velocity 必须为空）");
		return;
	}
	allocateTemporalBuffers(rt, dev, res, prevGtPixels, velocityPixels, gtBytes);
}

/** 给 upscale_param_buffer 领只读描述符槽（按名取句柄 + 查 BDA，不改其 owner）。 */
void bindTrainingParamRead(TrainingRuntime& rt, DeviceContext& dev, Resources& res) {
	const auto paramHandle = bufferHandle(kUpscaleParamBufferName);
	if (!paramHandle)
		refuseTraining("upscale_param_buffer 句柄未登记（前向 upscale_own 必须先构造）");
	vk::BufferDeviceAddressInfo paramAddrInfo{};
	paramAddrInfo.buffer = *paramHandle;
	const vk::DeviceAddress paramAddr = dev.getDevice().getBufferAddress(paramAddrInfo);
	if (paramAddr == 0)
		refuseTraining("upscale_param_buffer 的设备地址为 0（缓冲无 BDA 或句柄无效）");
	const auto paramBytesOpt = bufferAttachmentBytes(kUpscaleParamBufferName);
	if (!paramBytesOpt || *paramBytesOpt == 0)
		refuseTraining("upscale_param_buffer 未注册字节数（registerUpscaleParamBufferAttachment 未先调用）");
	writeStorageBufferDesc(res, dev.getDevice(), rt.paramBufferSlot, paramAddr, *paramBytesOpt,
		"参数缓冲读槽");
}

}  // namespace

TrainingRuntime::TrainingRuntime(DeviceContext& dev, Resources& res,
	RenderTargetCache& rtCache, vk::Extent2D render, vk::Extent2D upscale,
	std::vector<float> gtPixels, uint32_t gtWidth, uint32_t gtHeight, bool temporal,
	float temporalWeight, std::vector<float> prevGtPixels, std::vector<float> velocityPixels,
	uint32_t velocityWidth, uint32_t velocityHeight,
	std::shared_ptr<UpscaleFrameParityState> parity, std::string colorName)
	: device(&dev), resources(&res), renderExtent(render), upscaleExtent(upscale),
	  temporalLoss(temporal), temporalWeight(temporalWeight),
	  velocityWidth(velocityWidth), velocityHeight(velocityHeight),
	  inputColorName(std::move(colorName)), frameParity(std::move(parity)) {
	if (!frameParity)
		refuseTraining("训练运行时缺帧相位/常量共享状态（UpscaleFrameParityState 为空）");
	if (gtWidth != upscale.width || gtHeight != upscale.height)
		refuseTraining("GT 尺寸 " + num(gtWidth) + "x" + num(gtHeight) + " ≠ 输出分辨率 "
			+ num(upscale.width) + "x" + num(upscale.height)
			+ "（GT 必须与 upscale_out/上屏同尺寸）");
	resolveTrainingSlots(*this, rtCache);
	allocateTrainingDescriptorSlots(*this, res);
	allocateTrainingBuffers(*this, dev, res, gtPixels, prevGtPixels, velocityPixels);
	bindTrainingParamRead(*this, dev, res);
}

}  // namespace Knodax
