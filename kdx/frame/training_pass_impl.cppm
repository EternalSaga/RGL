module;
#include <vk_mem_alloc.h>  // vmaFlushAllocation（GT 宿主上传缓冲 flush 的唯一 C 入口）
module training_pass:impl;

/**
 * training_pass —— 阶段 3B-2a/3B-2b-1 dev-only 训练图特性（`upscale.train`）的**图内 loss +
 * 反向段节点体**（kdxframe；只在训练子系统声明且训练模式激活时由 `registerFsrBody` 调用）。
 *
 * ## 缝 = 图内 loss+反向段的运行时与录制所有权
 *
 * 图拥有 5 条 pass 的位置 / 7 图 + 3 buffer 附件规格（`render_graph` 的
 * `trainingImageAttachmentDescs` + `registerTrainingGraphAttachments` 单源）与布局链/
 * barrier；本模块拥有：
 *   · TrainingRuntime：GT 帧读取（`training_dataset`）、尺寸/有限性 fail-fast 校验、
 *     三枚 host-visible buffer（`training_gt_buffer` / `training_loss_scalar` /
 *     `training_dparams`）与描述符槽、7 枚图属附件 ensure 与槽表、参数缓冲只读槽、
 *     6 个 shader object（loss 段 3 + rcas adjoint 双相位 2 + dparams reduce 1）；
 *   · 5 条节点体：`training_gt_upload` / `training_loss` / `training_loss_reduce` /
 *     `training_rcas_adjoint` / `training_dparams_reduce`。
 *   · rcas adjoint 相位选择 = 与 `UpscaleOwnRuntime` 共享的 `UpscaleFrameParityState`
 *     （写者 = 前向 `buildFrameIfNeeded`；不重推 frameId）。
 *
 * ## 占位 loss（可替换原语）
 *
 * 线性 HDR RGB L2（alpha 忽略）：`L = Σ(out-gt)² / (3WH)`，
 * `dL/dout = 2*(out-gt)/(3WH)`。数学定义与后续天空掩膜/时域项挂载钩子写在
 * `kdx/shaders/training_loss.comp.slang` 头注释；本文件只做装配/录制，不在 C++ 抄第二份算式。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 5 条 pass 时本模块首行返回，不分配 buffer/槽、不 ensure RT、不建 shader
 * object（交付 `aa=fsr` 图零影响）。
 *
 * ## 布局/同步纪律
 *
 *  · 图属附件的布局转换与 buffer barrier 全由图的 barrier 计划发；host 写 `training_gt_buffer`
 *    → `training_gt_upload` 读的 hostWrite→computeRead 屏障由图计划派生（`planTrainingGtBufferBarrier`），
 *    节点体不私下发训练 buffer 屏障；
 *  · 无 clear 动作：`training_loss` 每帧全量覆写每个被归约的块槽位与 dL 像素，`training_loss_reduce`
 *    每帧全量覆写标量槽位（无 float 原子、无残留）。未来若 loss 段需要历史/部分保留，由图的
 *    clear/reset 表或节点体在 owning pass 内显式清零，不绕过图 barrier。
 */

import training_pass;  // 分区实现单元必须显式 import 主接口
import kdxstd;
import kdxvk;
import VmaRaii;               // VmaBuffer（三枚训练 buffer 的 RAII 持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap / allocSlot / access log）
import render_target_cache;   // RenderTargetCache + defaultAttachmentSpec（7 枚训练图附件规格单源）
import render_graph;          // trainingImageAttachmentDescs / resolveRgFormat / kTraining*Name
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // TrainingGtUploadPush / TrainingLossPush / TrainingLossReducePush / TrainingRcasAdjointPush / TrainingDparamsReducePush
import training_dataset;      // TrainingGtImage / loadTrainingGtFrame
import runtime_config;        // TrainingConfig
import upscale_types;         // 3B-2b-1：UpscaleFrameParityState（跨模块相位共享）
import vkerror;               // Error / ErrorCode

namespace Knodax {

namespace {

/** 装配失败统一出口（消息前缀点名本模块）。 */
[[noreturn]] void refuseTraining(std::string message) {
	throw std::runtime_error("training_pass: " + std::move(message));
}

/** 数字转字符串（不引 fmt：本分区闭包预算 60 贴线，fmt 是外部叶 1 枚）。 */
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

/** 一枚训练图附件的 sampled / storage 槽（无对应描述符 = nullopt）。 */
struct TrainingImageSlots {
	std::optional<uint32_t> sampled;
	std::optional<uint32_t> storage;
};

/** ensure 7 枚训练图属附件并收集槽（规格 = 共享工厂 → rtSpecFor → RT 缓存）。 */
std::array<TrainingImageSlots, 7> ensureTrainingImages(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent) {
	const auto descs = trainingImageAttachmentDescs();
	if (descs.size() != 7)
		refuseTraining("trainingImageAttachmentDescs 返回 " + num(descs.size()) + " 枚 ≠ 7");
	std::array<TrainingImageSlots, 7> slots{};
	for (size_t i = 0; i < descs.size(); ++i) {
		const RgAttachmentDesc& desc = descs[i];
		// 四枚均为默认色附件规格（全 mip 采样 + storageImage 归一化），与 rtSpecFor 同源。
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

/** 训练运行时：三枚 buffer + 7 图槽 + 6 shader object（5 条节点体共享）。 */
struct TrainingRuntime {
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
	std::array<TrainingImageSlots, 7> images{};
	uint32_t upscaleOutSampled = 0;
	uint32_t defaultExposureSampled = 0;
	/// 前向 rcas 实际输入相位槽：[0] = 偶相位（internal_upscaled_2）、[1] = 奇相位（_1）
	std::array<uint32_t, 2> rcasInputSlots{};
	uint32_t paramBufferSlot = 0;
	/// 阶段 3B-2b-1：与 upscale 运行时共享的本帧 ping-pong 相位（决定 rcas 输入槽）
	std::shared_ptr<UpscaleFrameParityState> frameParity;
	/// 上一条 training_loss/adjoint 录到的输出分辨率（bodyOwned reduce 的 push 来源；逐帧填）
	vk::Extent2D lastOutputExtent{};
	std::optional<vk::raii::ShaderEXT> uploadShader;
	std::optional<vk::raii::ShaderEXT> lossShader;
	std::optional<vk::raii::ShaderEXT> reduceShader;
	/// rcas adjoint 双相位 shader object：[0] = 偶相位（读 _2）、[1] = 奇相位（读 _1）
	std::array<std::optional<vk::raii::ShaderEXT>, 2> rcasAdjointShaders;
	std::optional<vk::raii::ShaderEXT> dparamsReduceShader;

	/**
	 * 构造训练运行时：校验 GT 尺寸/加载附件槽、分配三枚 buffer + 描述符槽 + 6 shader object。
	 * @param dev 设备层
	 * @param res 资源层
	 * @param rtCache RT 缓存（7 枚训练图附件）
	 * @param render 首建渲染网格
	 * @param upscale 首建上屏/输出分辨率（GT 必须同尺寸）
	 * @param gt 已加载的 GT 帧（尺寸/有限性由训练数据集层与这里双检）
	 */
	TrainingRuntime(DeviceContext& dev, Resources& res, RenderTargetCache& rtCache,
		vk::Extent2D render, vk::Extent2D upscale, TrainingGtImage&& gt,
		std::shared_ptr<UpscaleFrameParityState> parity);
};

namespace {

/** 解析训练图 7 枚附件槽 + 前向外部输入槽（upscale_out / default_exposure / rcas 相位槽）。 */
void resolveTrainingSlots(TrainingRuntime& rt, RenderTargetCache& rtCache) {
	rt.images = ensureTrainingImages(rtCache, rt.renderExtent, rt.upscaleExtent);
	const auto& img = rt.images;
	if (!img[0].sampled || !img[0].storage || !img[1].sampled || !img[1].storage
		|| !img[2].sampled || !img[2].storage || !img[3].storage
		|| !img[4].storage || !img[5].sampled || !img[5].storage
		|| !img[6].storage)
		refuseTraining("训练图附件槽不齐（gt/dloss/partial/readout/rcas_dinput/"
			"dparams_partial/dparams_readout 的 sampled/storage 描述符缺失）");
	const auto upscaleOut = rtCache.heapSlot(std::string{kUpscaleOutName});
	if (!upscaleOut)
		refuseTraining("upscale_out 没有 SAMPLED 槽（前向 upscale_own 必须先 ensure，训练 loss 读它）");
	rt.upscaleOutSampled = *upscaleOut;
	const auto defaultExposure = rtCache.heapSlot(std::string{kUpscaleDefaultExposureName});
	if (!defaultExposure)
		refuseTraining("upscale_default_exposure 没有 SAMPLED 槽（前向 upscale_own 必须先 ensure）");
	rt.defaultExposureSampled = *defaultExposure;
	// 前向 rcas 输入相位槽（单源 = upscale_tables::upscaleResolveBindingId：rcasInput = uav 侧，
	// 偶相位 uav = internalUpscaledColor2、奇相位 uav = internalUpscaledColor1）。
	const auto slotEven = rtCache.heapSlot(std::string{kUpscaleInternalUpscaled2Name});
	const auto slotOdd = rtCache.heapSlot(std::string{kUpscaleInternalUpscaled1Name});
	if (!slotEven || !slotOdd)
		refuseTraining("前向 rcas 输入相位槽缺 SAMPLED（internal_upscaled_1/2 不在 RT 缓存）");
	rt.rcasInputSlots[0] = *slotEven;
	rt.rcasInputSlots[1] = *slotOdd;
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
	TrainingGtImage& gt) {
	const vk::DeviceSize gtBytes
		= static_cast<vk::DeviceSize>(rt.upscaleExtent.width) * rt.upscaleExtent.height * 16u;
	if (gt.pixels.size() * sizeof(float) != static_cast<size_t>(gtBytes))
		refuseTraining("GT 像素字节 " + num(gt.pixels.size() * sizeof(float)) + " ≠ "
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
	std::memcpy(rt.gtBuffer.getMappedData(), gt.pixels.data(), static_cast<size_t>(gtBytes));
	if (vmaFlushAllocation(rt.gtBuffer.allocatorBlock->handle, rt.gtBuffer.allocation, 0,
			gtBytes) != VK_SUCCESS)
		refuseTraining("GT 缓冲 flush 失败");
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

/** 构造训练 5 条节点体的 shader object（rcas adjoint 双相位各一枚）。 */
void buildTrainingShaders(TrainingRuntime& rt, DeviceContext& dev, Resources& res) {
	const uint32_t descSize = static_cast<uint32_t>(res.getDescriptorHeap().getDescriptorSize());
	const auto makeShader = [&](std::optional<vk::raii::ShaderEXT>& out, const char* spv,
		std::initializer_list<std::pair<std::string_view, uint32_t>> rows) {
		std::vector<std::pair<std::string_view, HeapSlot>> bindings;
		bindings.reserve(rows.size());
		for (const auto& [name, slot] : rows)
			bindings.emplace_back(name, HeapSlot{slot});
		// 图内 compute（非图外）：同步归图的 pass 计划，不登记图外 hazard 账（同 upscale_own）。
		out.emplace(makeMappedCompute(dev.getDevice(), spv, bindings, descSize, nullptr));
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
	}
	makeShader(rt.dparamsReduceShader, "generated_shaders/training_dparams_reduce.comp.spv",
		{{"g_dparamsPartial", *rt.images[5].sampled}, {"g_dparams", rt.dparamsBufferSlot},
			{"g_dparamsReadout", *rt.images[6].storage}});
}

}  // namespace

TrainingRuntime::TrainingRuntime(DeviceContext& dev, Resources& res,
	RenderTargetCache& rtCache, vk::Extent2D render, vk::Extent2D upscale,
	TrainingGtImage&& gt, std::shared_ptr<UpscaleFrameParityState> parity)
	: device(&dev), resources(&res), renderExtent(render), upscaleExtent(upscale),
	  frameParity(std::move(parity)) {
	if (gt.width != upscale.width || gt.height != upscale.height)
		refuseTraining("GT 尺寸 " + num(gt.width) + "x" + num(gt.height) + " ≠ 输出分辨率 "
			+ num(upscale.width) + "x" + num(upscale.height)
			+ "（GT 必须与 upscale_out/上屏同尺寸）");
	resolveTrainingSlots(*this, rtCache);
	allocateTrainingDescriptorSlots(*this, res);
	allocateTrainingBuffers(*this, dev, res, gt);
	bindTrainingParamRead(*this, dev, res);
	buildTrainingShaders(*this, dev, res);
}

/** 5 条训练段节点体共用一个类，按 stage 选 shader / push / dispatch。 */
class TrainingPassBody final : public ComputePassBody {
public:
	/** 5 条训练段节点体的角色（决定 shader / push / dispatch 归属）。 */
	enum class Stage : uint8_t { upload = 0, loss, reduce, rcasAdjoint, dparamsReduce };

	/**
	 * 构造一条 loss 段节点体。
	 * @param runtime 5 条节点体共享的运行时
	 * @param stage 本节点体负责哪一步
	 */
	TrainingPassBody(std::shared_ptr<TrainingRuntime> runtime, Stage stage)
		: runtime(std::move(runtime)), stage(stage) {}

	/** reduce/dparamsReduce 是 bodyOwned（1×1 固定顺序归约）；其余由执行器按 sizeFrom 算组数。 */
	bool ownsDispatch() const override {
		return stage == Stage::reduce || stage == Stage::dparamsReduce;
	}

	/**
	 * 录一次 dispatch（布局/buffer 屏障已由图 pass 计划发出）。
	 * @param cmd 本帧命令缓冲
	 * @param pass 编译 pass 计划（本节点体不读）
	 * @param groups 执行器算好的组数（reduce 为 bodyOwned 占位，本节点体发 1×1×1）
	 * @param sizeExtent upload/loss 的 sizeFrom 附件 extent（output 分辨率）
	 * @param renderExtent 本帧渲染网格（本节点体不读）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D /*renderExtent*/) override {
		const std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
		switch (stage) {
			case Stage::upload: {
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->uploadShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingGtUploadPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::loss: {
				runtime->lastOutputExtent = sizeExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->lossShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingLossPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::reduce: {
				vk::Extent2D extent = runtime->lastOutputExtent;
				if (extent.width == 0 || extent.height == 0)
					extent = runtime->upscaleExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->reduceShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingLossReducePush push{
					.width = extent.width, .height = extent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(1u, 1u, 1u);
				break;
			}
			case Stage::rcasAdjoint: {
				runtime->lastOutputExtent = sizeExtent;
				const bool odd = runtime->frameParity && runtime->frameParity->isOddFrame;
				const auto& shader = runtime->rcasAdjointShaders[odd ? 1u : 0u];
				if (!shader)
					refuseTraining("training_rcas_adjoint 缺相位 shader object（构造期半态）");
				const std::array<vk::ShaderEXT, 1> handles = {**shader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingRcasAdjointPush push{
					.width = sizeExtent.width, .height = sizeExtent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(groups[0], groups[1], groups[2]);
				break;
			}
			case Stage::dparamsReduce: {
				vk::Extent2D extent = runtime->lastOutputExtent;
				if (extent.width == 0 || extent.height == 0)
					extent = runtime->upscaleExtent;
				const std::array<vk::ShaderEXT, 1> handles = {**runtime->dparamsReduceShader};
				cmd.bindShadersEXT(stages, handles);
				const TrainingDparamsReducePush push{
					.width = extent.width, .height = extent.height};
				cmd.pushDataEXT(
					vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
				cmd.dispatch(1u, 1u, 1u);
				break;
			}
		}
	}

private:
	std::shared_ptr<TrainingRuntime> runtime;
	Stage stage;
};

}  // namespace

/**
 * 登记训练 loss+反向段的 5 条图内 compute 节点体（契约见文件头）。
 * @param registry       compute 条注册表（条目名 = kTraining*State）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（7 枚训练图附件托管）
 * @param graph          终图编译产物（图事实判据）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @param config         训练子系统配置（null 或 !enabled 而图里有训练 pass = 硬失败）
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失
 */
void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config,
	std::shared_ptr<UpscaleFrameParityState> frameParity) {
	const bool hasUpload
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingGtUploadPassName);
	const bool hasLoss = graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossPassName);
	const bool hasReduce
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossReducePassName);
	const bool hasAdjoint
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingRcasAdjointPassName);
	const bool hasDparamsReduce
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingDparamsReducePassName);
	if (!hasUpload && !hasLoss && !hasReduce && !hasAdjoint && !hasDparamsReduce)
		return;  // 门关：交付图无训练 pass ⟹ 零分配零构造
	if (!hasUpload || !hasLoss || !hasReduce || !hasAdjoint || !hasDparamsReduce)
		refuseTraining("训练图 loss/反向段不完整（training_gt_upload / training_loss / "
			"training_loss_reduce / training_rcas_adjoint / training_dparams_reduce 必须同时落图）");
	if (config == nullptr || !config->enabled)
		refuseTraining("图里有训练 loss/反向段但训练子系统未激活（TrainingConfig 缺失或 enabled=false）");
	auto gt = loadTrainingGtFrame(config->dataset, config->frameIndex);
	if (!gt)
		refuseTraining("GT 加载失败: " + gt.error().message);
	auto runtime = std::make_shared<TrainingRuntime>(device, resources, rtCache, renderExtent,
		upscaleExtent, std::move(*gt), std::move(frameParity));
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::upload),
		std::string{kTrainingGtUploadPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::loss),
		std::string{kTrainingLossPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::reduce),
		std::string{kTrainingLossReducePassName});
	registry.add(
		std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::rcasAdjoint),
		std::string{kTrainingRcasAdjointPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::dparamsReduce),
		std::string{kTrainingDparamsReducePassName});
}

}  // namespace Knodax
