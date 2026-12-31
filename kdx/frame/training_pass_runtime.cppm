module;
#include <vk_mem_alloc.h>  // vmaFlushAllocation（GT 宿主上传缓冲 flush 的唯一 C 入口）
export module training_pass:runtime;

/**
 * training_pass:runtime —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/3B-2b-2c dev-only 训练图特性（`upscale.train`）
 * 的**训练运行时构造/资源装配面**（kdxframe；只在训练子系统声明且训练模式激活时构造）。
 *
 * ## 缝 = 生命周期阶段（构造期装配 vs 逐帧节点体录制）
 *
 * 本分区只做一次构造期工作：GT 帧读取后校验/分配 host-visible buffer + 描述符槽、ensure
 * 14 枚训练图属附件并收集 sampled/storage 槽、解析前向 external 输入槽（upscale_out /
 * default_exposure / default_reactivity_mask / rcas 当前相位 internal_upscaled_1/2 /
 * accumulation 相位 2 / luma 与 luma_history 相位 2 / pass7 链头色输入与 pass5/7/6 输入图）、
 * 领一份线性 clamp sampler、烘 13 个 shader object（loss 段 3 + rcas adjoint 双相位 2 +
 * accum adjoint 双相位 2 + accum LR 转置 1 + instability adjoint 双相位 2 +
 * reactivity adjoint 双相位 2 + dparams reduce 1）。失效形态 = 槽缺失/规格漂移/构造期
 * throw，与节点体录制期（push/dispatch 归属）不同轴。
 *
 * 拆出触发 = 3B-2b-2b 给训练段加 pass7 adjoint（第 8 枚图附件 + 双相位 shader + 采样器 +
 * 4 枚前向输入槽）后 `training_pass_impl.cppm` 从 HEAD 457 代码行越过 500 代码行护栏；
 * 按职责边界
 * （构造期装配 vs 逐帧录制与登记）拆开，接口分区式样照 `upscale_own:core`：主接口不
 * re-export `:runtime` ⟹ 公开面零增长，只有同模块的 `:impl` 兄弟分区 import。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 9 条 pass 时调用方首行返回，不调用本分区（不分配 buffer/槽、不 ensure
 * RT、不建 shader object）⟹ 交付 `aa=fsr` 图零影响。
 */

import kdxstd;
import kdxvk;
import VmaRaii;               // VmaBuffer（三枚训练 buffer 的 RAII 持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap / sampler heap / allocSlot）
import render_target_cache;   // RenderTargetCache + defaultAttachmentSpec（13 枚训练图附件规格单源）
import render_graph;          // trainingImageAttachmentDescs / resolveRgFormat / kTraining*Name / kUpscale*Name
import shader;                // makeMappedCompute / HeapSlot / HeapSamplerSlot
import upscale_types;         // UpscaleFrameParityState / UpscaleOptimizerState（共享状态）
import vkerror;               // Error / ErrorCode

namespace Knodax {

/** 一枚训练图附件的 sampled / storage 槽（无对应描述符 = nullopt）。 */
export struct TrainingImageSlots {
	std::optional<uint32_t> sampled;
	std::optional<uint32_t> storage;
};

/**
 * 训练运行时（9 条 pass 共享：三枚 buffer + 14 图槽 + 13 个 shader object + 外部输入槽）。
 */
export struct TrainingRuntime {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	vk::Extent2D renderExtent{};
	vk::Extent2D upscaleExtent{};
	VmaBuffer gtBuffer{};
	VmaBuffer lossScalarBuffer{};
	VmaBuffer dparamsBuffer{};
	uint32_t gtBufferSlot = 0;
	uint32_t lossScalarSlot = 0;
	uint32_t dparamsBufferSlot = 0;
	std::array<TrainingImageSlots, 14> images{};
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
	 * @param parity 与 upscale 运行时共享的帧相位/常量快照（必须非空）
	 * @param colorName 图事实解析出的链头色输入附件名（pass7 adjoint replay 用；不硬编码）
	 * @param optimizer 阶段 3B-2b-4：host 优化器共享上下文（非空时构造期挂 dparams 映射源；
	 *                  nullptr = 优化器关）
	 */
	TrainingRuntime(DeviceContext& dev, Resources& res, RenderTargetCache& rtCache,
		vk::Extent2D render, vk::Extent2D upscale, std::vector<float> gtPixels,
		uint32_t gtWidth, uint32_t gtHeight, std::shared_ptr<UpscaleFrameParityState> parity,
		std::string colorName, std::shared_ptr<UpscaleOptimizerState> optimizer);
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

/** ensure 14 枚训练图属附件并收集槽（规格 = 共享工厂 → RT 缓存）。 */
std::array<TrainingImageSlots, 14> ensureTrainingImages(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent) {
	const auto descs = trainingImageAttachmentDescs();
	if (descs.size() != 14)
		refuseTraining("trainingImageAttachmentDescs 返回 " + num(descs.size()) + " 枚 ≠ 14");
	std::array<TrainingImageSlots, 14> slots{};
	for (size_t i = 0; i < descs.size(); ++i) {
		const RgAttachmentDesc& desc = descs[i];
		// 十四枚均为默认色附件规格（全 mip 采样 + storageImage 归一化），与 rtSpecFor 同源。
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

/** 按名取图属附件的 SAMPLED 槽（缺 = 装配/图漂移，点名 throw）。 */
uint32_t requireSampledSlot(RenderTargetCache& rtCache, std::string_view name, const char* what) {
	const auto slot = rtCache.heapSlot(std::string{name});
	if (!slot)
		refuseTraining(std::string{what} + "（附件 '" + std::string{name}
			+ "'）不在 RT 缓存或没有 SAMPLED 槽");
	return *slot;
}

/** 解析训练图 14 枚附件槽 + 前向外部输入槽（upscale_out / 缺省槽 / 相位槽 / pass5·7·6 输入）。 */
void resolveTrainingSlots(TrainingRuntime& rt, RenderTargetCache& rtCache) {
	rt.images = ensureTrainingImages(rtCache, rt.renderExtent, rt.upscaleExtent);
	const auto& img = rt.images;
	for (size_t i = 0; i < img.size(); ++i) {
		if (!img[i].sampled || !img[i].storage)
			refuseTraining("训练图附件槽不齐（第 " + num(i)
				+ " 枚缺 sampled/storage 描述符——"
				   "gt/dloss/loss_partial/loss_readout/rcas_dinput/dparams_partial/"
				   "dparams_readout/accum_partial/dmask_local/dluma_local/dmask/dluma/"
				   "reactivity_partial/instability_dmask）");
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

/** 分配四枚 runtime 描述符槽（GT / loss 标量 / dParams / 参数只读）。 */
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
}

/** 分配训练三枚 host-visible buffer（GT / loss 标量 / dParams）并登记句柄/写上界对账。 */
void allocateTrainingBuffers(TrainingRuntime& rt, DeviceContext& dev, Resources& res,
	std::vector<float>& gtPixels) {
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
	// 把 GT 帧拷进 mapped buffer 并 flush（宿主一次写入；graph 每帧发 hostWrite→read 屏障）。
	std::memcpy(rt.gtBuffer.getMappedData(), gtPixels.data(), static_cast<size_t>(gtBytes));
	if (vmaFlushAllocation(rt.gtBuffer.allocatorBlock->handle, rt.gtBuffer.allocation, 0,
			gtBytes) != VK_SUCCESS)
		refuseTraining("GT 缓冲 flush 失败");
}

/**
 * 梯度映射失效转发（`VmaBuffer::invalidate`；上下文 = 训练运行时的 dparams VmaBuffer*）。
 * @param context VmaBuffer 指针
 * @return true = 失效成功（一致内存由 VMA 短路）
 */
bool invalidateDparamsTrampoline(void* context) {
	return static_cast<VmaBuffer*>(context)->invalidate();
}

/**
 * 阶段 3B-2b-4：训练运行时把 `training_dparams` 映射源挂到 host 优化器共享上下文。
 * @param rt        训练运行时（dparams 缓冲已分配）
 * @param optimizer 优化器共享上下文（nullptr = 优化器关，直接返回）
 */
void attachOptimizerGradientSource(TrainingRuntime& rt,
	const std::shared_ptr<UpscaleOptimizerState>& optimizer) {
	if (!optimizer)
		return;
	const auto bytesOpt = bufferAttachmentBytes(kTrainingDparamsBufferName);
	if (!bytesOpt || *bytesOpt == 0)
		refuseTraining("优化器挂接 training_dparams 时字节数未登记");
	optimizer->dparamsMapped = rt.dparamsBuffer.getMappedData();
	optimizer->dparamsBytes = *bytesOpt;
	optimizer->invalidateDparams = &invalidateDparamsTrampoline;
	optimizer->invalidateContext = &rt.dparamsBuffer;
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

/**
 * 领取并写入训练 pass7 adjoint 的线性 clamp sampler（= 前向 `s_LinearClamp`：
 * LINEAR/LINEAR/LINEAR、CLAMP_TO_EDGE、maxLod=1000；create info 存 runtime 成员）。
 */
void setupTrainingLinearClampSampler(TrainingRuntime& rt) {
	auto slot = rt.resources->claimSamplerSlot("sampler.trainingAccumClamp");
	if (!slot)
		refuseTraining("训练线性 clamp sampler 槽分配失败: " + slot.error().describe());
	rt.linearClampSamplerSlot = *slot;
	auto& samplerHeap = rt.resources->getSamplerHeap();
	auto slotAddr = samplerHeap.getSlotCpuAddress(rt.linearClampSamplerSlot);
	if (!slotAddr)
		refuseTraining("训练线性 clamp sampler 槽地址失败: " + slotAddr.error().describe());
	vk::SamplerCreateInfo info{};
	info.magFilter = vk::Filter::eLinear;
	info.minFilter = vk::Filter::eLinear;
	info.mipmapMode = vk::SamplerMipmapMode::eLinear;
	info.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	info.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	info.anisotropyEnable = false;
	info.compareEnable = false;
	info.minLod = 0.0f;
	info.maxLod = 1000.0f;
	info.unnormalizedCoordinates = false;
	info.borderColor = vk::BorderColor::eIntTransparentBlack;
	rt.linearClampSamplerInfo = info;
	rt.samplerDescriptorSize = static_cast<uint32_t>(samplerHeap.getDescriptorSize());
	rt.device->getDevice().writeSamplerDescriptorsEXT(rt.linearClampSamplerInfo,
		vk::HostAddressRangeEXT{*slotAddr, samplerHeap.getDescriptorSize()});
}

/** 构造训练 9 条节点体的 shader object（rcas/accum/instability/reactivity adjoint 各双相位）。 */
void buildTrainingShaders(TrainingRuntime& rt, DeviceContext& dev, Resources& res) {
	const uint32_t descSize = static_cast<uint32_t>(res.getDescriptorHeap().getDescriptorSize());
	const auto makeShader = [&](std::optional<vk::raii::ShaderEXT>& out, const char* spv,
		std::initializer_list<std::pair<std::string_view, uint32_t>> rows) {
		std::vector<std::pair<std::string_view, HeapSlot>> bindings;
		bindings.reserve(rows.size());
		for (const auto& [name, slot] : rows)
			bindings.emplace_back(name, HeapSlot{slot});
		out.emplace(makeMappedCompute(dev.getDevice(), spv, bindings, descSize, nullptr));
	};
	const auto makeSampledShader = [&](std::optional<vk::raii::ShaderEXT>& out, const char* spv,
		std::initializer_list<std::pair<std::string_view, uint32_t>> rows, uint32_t samplerSlot) {
		std::vector<std::pair<std::string_view, HeapSlot>> bindings;
		bindings.reserve(rows.size());
		for (const auto& [name, slot] : rows)
			bindings.emplace_back(name, HeapSlot{slot});
		const std::array<std::pair<std::string_view, HeapSamplerSlot>, 1> samplers{
			{{"g_linearClampSampler", HeapSamplerSlot{samplerSlot}}}};
		out.emplace(makeMappedCompute(dev.getDevice(), spv, bindings, samplers, descSize,
			rt.samplerDescriptorSize, nullptr));
	};
	makeShader(rt.uploadShader, "generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.gtBufferSlot}, {"g_gtImage", *rt.images[0].storage}});
	makeShader(rt.lossShader, "generated_shaders/training_loss.comp.spv",
		{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
			{"g_dloss", *rt.images[1].storage}, {"g_lossPartial", *rt.images[2].storage}});
	makeShader(rt.reduceShader, "generated_shaders/training_loss_reduce.comp.spv",
		{{"g_lossPartial", *rt.images[2].sampled}, {"g_lossScalar", rt.lossScalarSlot},
			{"g_lossReadout", *rt.images[3].storage}});
	for (size_t p = 0; p < 2; ++p) {
		makeShader(rt.rcasAdjointShaders[p], "generated_shaders/training_rcas_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_rcasInput", rt.rcasInputSlots[p]}, {"g_dloss", *rt.images[1].sampled},
				{"g_dAdjoint", *rt.images[4].storage},
				{"g_dparamsPartial", *rt.images[5].storage},
				{"g_trainableParams", rt.paramBufferSlot}});
		// pass7 历史采样读**相反**相位（当前相位 = rcasInputSlots[p]）。
		makeSampledShader(rt.accumAdjointShaders[p],
			"generated_shaders/training_accum_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_dilatedReactiveMasks", rt.dilatedReactiveMasksSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_historyInternal", rt.rcasInputSlots[1u - p]},
				{"g_farthestDepthMip1", rt.farthestDepthMip1Sampled},
				{"g_lumaInstability", rt.intermediateFp16x1Sampled},
				{"g_inputColor", rt.inputColorSampled},
				{"g_dseed", *rt.images[4].sampled},
				{"g_accumPartial", *rt.images[7].storage},
				{"g_trainableParams", rt.paramBufferSlot},
				{"g_dmaskLocal", *rt.images[8].storage},
				{"g_dlumaLocal", *rt.images[9].storage}},
			rt.linearClampSamplerSlot);
		makeSampledShader(rt.instabilityAdjointShaders[p],
			"generated_shaders/training_instability_adjoint.comp.spv",
			{{"g_inputExposure", rt.defaultExposureSampled},
				{"g_dilatedReactiveMasks", rt.dilatedReactiveMasksSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_lumaHistorySrv", rt.lumaHistorySlots[p]},
				{"g_currentLuma", rt.currentLumaSlots[p]},
				{"g_dseed", *rt.images[11].sampled},
				{"g_dmask", *rt.images[13].storage}},
			rt.linearClampSamplerSlot);
		makeSampledShader(rt.reactivityAdjointShaders[p],
			"generated_shaders/training_reactivity_adjoint.comp.spv",
			{{"g_accumDmask", *rt.images[10].sampled},
				{"g_instabilityDmask", *rt.images[13].sampled},
				{"g_inputReactiveMask", rt.defaultReactivityMaskSampled},
				{"g_reconstructedPrevNearestDepth", rt.reconstructedPrevNearestDepthSampled},
				{"g_dilatedMotionVectors", rt.dilatedMotionVectorsSampled},
				{"g_dilatedDepth", rt.dilatedDepthSampled},
				{"g_shadingChange", rt.shadingChangeSampled},
				{"g_accumulationSrv", rt.accumulationInputSlots[p]},
				{"g_reactivityPartial", *rt.images[12].storage},
				{"g_trainableParams", rt.paramBufferSlot}},
			rt.linearClampSamplerSlot);
	}
	makeShader(rt.accumLrAdjointShader, "generated_shaders/training_accum_lr_adjoint.comp.spv",
		{{"g_dmaskLocal", *rt.images[8].sampled},
			{"g_dlumaLocal", *rt.images[9].sampled},
			{"g_dmask", *rt.images[10].storage}, {"g_dluma", *rt.images[11].storage}});
	makeShader(rt.dparamsReduceShader, "generated_shaders/training_dparams_reduce.comp.spv",
		{{"g_dparamsPartial", *rt.images[5].sampled}, {"g_dparams", rt.dparamsBufferSlot},
			{"g_dparamsReadout", *rt.images[6].storage},
			{"g_accumPartial", *rt.images[7].sampled},
			{"g_reactivityPartial", *rt.images[12].sampled}});
}

}  // namespace

TrainingRuntime::TrainingRuntime(DeviceContext& dev, Resources& res,
	RenderTargetCache& rtCache, vk::Extent2D render, vk::Extent2D upscale,
	std::vector<float> gtPixels, uint32_t gtWidth, uint32_t gtHeight,
	std::shared_ptr<UpscaleFrameParityState> parity, std::string colorName,
	std::shared_ptr<UpscaleOptimizerState> optimizer)
	: device(&dev), resources(&res), renderExtent(render), upscaleExtent(upscale),
	  inputColorName(std::move(colorName)), frameParity(std::move(parity)) {
	if (!frameParity)
		refuseTraining("训练运行时缺帧相位/常量共享状态（UpscaleFrameParityState 为空）");
	if (gtWidth != upscale.width || gtHeight != upscale.height)
		refuseTraining("GT 尺寸 " + num(gtWidth) + "x" + num(gtHeight) + " ≠ 输出分辨率 "
			+ num(upscale.width) + "x" + num(upscale.height)
			+ "（GT 必须与 upscale_out/上屏同尺寸）");
	resolveTrainingSlots(*this, rtCache);
	allocateTrainingDescriptorSlots(*this, res);
	allocateTrainingBuffers(*this, dev, res, gtPixels);
	attachOptimizerGradientSource(*this, optimizer);
	bindTrainingParamRead(*this, dev, res);
	setupTrainingLinearClampSampler(*this);
	buildTrainingShaders(*this, dev, res);
}

}  // namespace Knodax
