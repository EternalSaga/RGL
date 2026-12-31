module;
#include <vk_mem_alloc.h>  // vmaFlushAllocation（GT 宿主上传缓冲 flush 的唯一 C 入口）
module training_pass:impl;

/**
 * training_pass —— 阶段 3B-2a dev-only 训练图特性（`upscale.train`）的**图内 loss 段节点体**
 * （kdxframe；只在训练子系统声明且训练模式激活时由 `registerFsrBody` 调用）。
 *
 * ## 缝 = 图内 loss 段的运行时与录制所有权
 *
 * 图拥有 3 条 pass 的位置 / 4 图 + 2 buffer 附件规格（`render_graph` 的
 * `trainingImageAttachmentDescs` + `registerTrainingGraphAttachments` 单源）与布局链/
 * barrier；本模块拥有：
 *   · TrainingRuntime：GT 帧读取（`training_dataset`）、尺寸/有限性 fail-fast 校验、
 *     两枚 host-visible buffer（`training_gt_buffer` / `training_loss_scalar`）与描述符槽、
 *     4 枚图属附件 ensure 与槽表、3 个 shader object；
 *   · 3 条节点体：`training_gt_upload`（buffer→GT 图）/ `training_loss`（读 upscale_out
 *     + GT，写 dL/dout 与固定槽位块部分和）/ `training_loss_reduce`（bodyOwned 1×1，
 *     固定顺序二段归约 → 标量 buffer + 1×1 readout 镜像）。
 *
 * ## 占位 loss（可替换原语）
 *
 * 线性 HDR RGB L2（alpha 忽略）：`L = Σ(out-gt)² / (3WH)`，
 * `dL/dout = 2*(out-gt)/(3WH)`。数学定义与后续天空掩膜/时域项挂载钩子写在
 * `kdx/shaders/training_loss.comp.slang` 头注释；本文件只做装配/录制，不在 C++ 抄第二份算式。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有 `training_loss` / `training_gt_upload` / `training_loss_reduce` pass 时本模块
 * 首行返回，不分配 buffer/槽、不 ensure RT、不建 shader object（交付 `aa=fsr` 图零影响）。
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
import VmaRaii;               // VmaBuffer（两枚训练 buffer 的 RAII 持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap / allocSlot / access log）
import render_target_cache;   // RenderTargetCache + defaultAttachmentSpec（4 枚训练图附件规格单源）
import render_graph;          // trainingImageAttachmentDescs / resolveRgFormat / kTraining*Name
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // TrainingGtUploadPush / TrainingLossPush / TrainingLossReducePush
import training_dataset;      // TrainingGtImage / loadTrainingGtFrame
import runtime_config;        // TrainingConfig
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

/** ensure 4 枚训练图属附件并收集槽（规格 = 共享工厂 → rtSpecFor → RT 缓存）。 */
std::array<TrainingImageSlots, 4> ensureTrainingImages(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent) {
	const auto descs = trainingImageAttachmentDescs();
	if (descs.size() != 4)
		refuseTraining("trainingImageAttachmentDescs 返回 " + num(descs.size()) + " 枚 ≠ 4");
	std::array<TrainingImageSlots, 4> slots{};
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

/** 训练运行时：两枚 buffer + 4 图槽 + 3 shader object（3 条节点体共享）。 */
struct TrainingRuntime {
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	vk::Extent2D renderExtent{};
	vk::Extent2D upscaleExtent{};
	VmaBuffer gtBuffer{};
	VmaBuffer lossScalarBuffer{};
	uint32_t gtBufferSlot = 0;
	uint32_t lossScalarSlot = 0;
	std::array<TrainingImageSlots, 4> images{};
	uint32_t upscaleOutSampled = 0;
	/// 上一条 training_loss 录到的输出分辨率（reduce 的 bodyOwned push 来源；逐帧由 loss 填）
	vk::Extent2D lastOutputExtent{};
	std::optional<vk::raii::ShaderEXT> uploadShader;
	std::optional<vk::raii::ShaderEXT> lossShader;
	std::optional<vk::raii::ShaderEXT> reduceShader;

	/**
	 * 构造训练运行时：校验 GT 尺寸/加载附件槽、分配两枚 buffer + 描述符槽 + 3 shader object。
	 * @param dev 设备层
	 * @param res 资源层
	 * @param rtCache RT 缓存（4 枚训练图附件）
	 * @param render 首建渲染网格
	 * @param upscale 首建上屏/输出分辨率（GT 必须同尺寸）
	 * @param gt 已加载的 GT 帧（尺寸/有限性由训练数据集层与这里双检）
	 */
	TrainingRuntime(DeviceContext& dev, Resources& res, RenderTargetCache& rtCache,
		vk::Extent2D render, vk::Extent2D upscale, TrainingGtImage&& gt);
};

TrainingRuntime::TrainingRuntime(DeviceContext& dev, Resources& res,
	RenderTargetCache& rtCache, vk::Extent2D render, vk::Extent2D upscale,
	TrainingGtImage&& gt)
	: device(&dev), resources(&res), renderExtent(render), upscaleExtent(upscale) {
	if (gt.width != upscale.width || gt.height != upscale.height)
		refuseTraining("GT 尺寸 " + num(gt.width) + "x" + num(gt.height) + " ≠ 输出分辨率 "
			+ num(upscale.width) + "x" + num(upscale.height)
			+ "（GT 必须与 upscale_out/上屏同尺寸）");
	images = ensureTrainingImages(rtCache, renderExtent, upscaleExtent);
	if (!images[0].sampled || !images[0].storage || !images[1].storage || !images[2].sampled
		|| !images[2].storage || !images[3].storage)
		refuseTraining("训练图附件槽不齐（gt/dloss/partial/readout 的 sampled/storage 描述符缺失）");
	const auto upscaleOut = rtCache.heapSlot(std::string{kUpscaleOutName});
	if (!upscaleOut)
		refuseTraining("upscale_out 没有 SAMPLED 槽（前向 upscale_own 必须先 ensure，训练 loss 读它）");
	upscaleOutSampled = *upscaleOut;

	auto gtSlot = res.allocSlot(SlotSegment::Runtime, "training.gt_buffer");
	if (!gtSlot)
		refuseTraining("GT 缓冲描述符槽分配失败: " + gtSlot.error().describe());
	gtBufferSlot = *gtSlot;
	auto scalarSlot = res.allocSlot(SlotSegment::Runtime, "training.loss_scalar");
	if (!scalarSlot)
		refuseTraining("loss 标量槽分配失败: " + scalarSlot.error().describe());
	lossScalarSlot = *scalarSlot;

	const vk::DeviceSize gtBytes
		= static_cast<vk::DeviceSize>(upscale.width) * upscale.height * 16u;
	gtBuffer = makeTrainingBuffer(dev, res, gtBufferSlot, gtBytes, "training GT buffer",
		"training/training_gt_buffer");
	if (gt.pixels.size() * sizeof(float) != static_cast<size_t>(gtBytes))
		refuseTraining("GT 像素字节 " + num(gt.pixels.size() * sizeof(float)) + " ≠ "
			+ num(static_cast<uint64_t>(gtBytes)) + "（rgba32_sfloat）");
	const vk::DeviceSize scalarBytes = 16u;
	lossScalarBuffer = makeTrainingBuffer(dev, res, lossScalarSlot, scalarBytes,
		"training loss scalar buffer", "training/training_loss_scalar");
	registerBufferHandle(kTrainingGtBufferName, gtBuffer.buffer);
	registerBufferHandle(kTrainingLossScalarBufferName, lossScalarBuffer.buffer);
	if (auto bound = checkBufferWriteBound(kTrainingLossScalarBufferName, scalarBytes); !bound)
		refuseTraining("loss 标量写上界对账失败: " + bound.error().describe());

	// 把 GT 帧拷进 mapped buffer 并 flush（宿主一次写入；graph 每帧发 hostWrite→read 屏障）。
	std::memcpy(gtBuffer.getMappedData(), gt.pixels.data(),
		static_cast<size_t>(gtBytes));
	if (vmaFlushAllocation(gtBuffer.allocatorBlock->handle, gtBuffer.allocation, 0, gtBytes)
		!= VK_SUCCESS)
		refuseTraining("GT 缓冲 flush 失败");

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
	makeShader(uploadShader, "generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", gtBufferSlot}, {"g_gtImage", *images[0].storage}});
	makeShader(lossShader, "generated_shaders/training_loss.comp.spv",
		{{"g_upscaleOut", upscaleOutSampled}, {"g_gtImg", *images[0].sampled},
			{"g_dloss", *images[1].storage}, {"g_lossPartial", *images[2].storage}});
	makeShader(reduceShader, "generated_shaders/training_loss_reduce.comp.spv",
		{{"g_lossPartial", *images[2].sampled}, {"g_lossScalar", lossScalarSlot},
			{"g_lossReadout", *images[3].storage}});
}

/** 3 条 loss 段节点体共用一个类，按 stage 选 shader / push / dispatch。 */
class TrainingPassBody final : public ComputePassBody {
public:
	/** 3 条 loss 段节点体的角色（决定 shader / push / dispatch 归属）。 */
	enum class Stage : uint8_t { upload = 0, loss, reduce };

	/**
	 * 构造一条 loss 段节点体。
	 * @param runtime 3 条节点体共享的运行时
	 * @param stage 本节点体负责哪一步
	 */
	TrainingPassBody(std::shared_ptr<TrainingRuntime> runtime, Stage stage)
		: runtime(std::move(runtime)), stage(stage) {}

	/** reduce 是 bodyOwned（1×1 固定顺序二段归约）；upload/loss 由执行器按 sizeFrom 算组数。 */
	bool ownsDispatch() const override { return stage == Stage::reduce; }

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
		}
	}

private:
	std::shared_ptr<TrainingRuntime> runtime;
	Stage stage;
};

}  // namespace

/**
 * 登记训练 loss 段的 3 条图内 compute 节点体（契约见文件头）。
 * @param registry       compute 条注册表（条目名 = kTraining*State）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存（4 枚训练图附件托管）
 * @param graph          终图编译产物（图事实判据）
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率（GT 必须与它同尺寸）
 * @param config         训练子系统配置（null 或 !enabled 而图里有训练 pass = 硬失败）
 * @throw std::runtime_error 图有训练 pass 但配置缺失/GT 读不到/尺寸不符/非有限/槽缺失
 */
void registerTrainingBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, const TrainingConfig* config) {
	const bool hasUpload
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingGtUploadPassName);
	const bool hasLoss = graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossPassName);
	const bool hasReduce
		= graphHasPassState(graph.passes, RgPassKind::compute, kTrainingLossReducePassName);
	if (!hasUpload && !hasLoss && !hasReduce)
		return;  // 门关：交付图无训练 pass ⟹ 零分配零构造
	if (!hasUpload || !hasLoss || !hasReduce)
		refuseTraining("训练图 loss 段不完整（training_gt_upload / training_loss / "
			"training_loss_reduce 必须同时落图）");
	if (config == nullptr || !config->enabled)
		refuseTraining("图里有训练 loss 段但训练子系统未激活（TrainingConfig 缺失或 enabled=false）");
	auto gt = loadTrainingGtFrame(config->dataset, config->frameIndex);
	if (!gt)
		refuseTraining("GT 加载失败: " + gt.error().message);
	auto runtime = std::make_shared<TrainingRuntime>(
		device, resources, rtCache, renderExtent, upscaleExtent, std::move(*gt));
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::upload),
		std::string{kTrainingGtUploadPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::loss),
		std::string{kTrainingLossPassName});
	registry.add(std::make_unique<TrainingPassBody>(runtime, TrainingPassBody::Stage::reduce),
		std::string{kTrainingLossReducePassName});
}

}  // namespace Knodax
