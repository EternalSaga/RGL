module;
/**
 * training_pass:shaders —— 阶段 3B-2a/3B-2b-1/3B-2b-2b/阶段 4 切片 2/切片 3a dev-only 训练图
 * 特性（`upscale.train`）的训练 shader 烘焙 + **通用 recipe 反向节点体**分区（阶段 4b 编入
 * `kdxsub_training` SHARED，文件仍住 frame/upscale zone；只在训练子系统声明且训练模式激活时
 * 由 `:impl` 在构造完 `TrainingRuntime` 后调用）。
 *
 * ## 缝 = 职责边界（shader 烘焙/slot 解析 vs 资源装配/保留专用节点体）
 *
 * 本分区做两件相邻的事：① 把已解析好的 heap 槽号/采样器槽翻成 `makeMappedCompute` shader
 * object（保留的 upload/loss/reduce/dparams/temporal/prev-out 烘焙）；② `RecipeBackwardBody`
 * —— 纯按 `RgComputeExecutionDesc` 驱动的通用 `ComputePassBody`（按 desc binding 表解析
 * RT 缓存/参数缓冲/采样器槽、相位建奇偶两套 shader object、反射 push 字节写入 + dispatch）。
 * 5 条 recipe 反向 pass 的 shader object 不再硬编码 binding 行，由通用体按描述自动建。
 * `training_pass:runtime` 只留资源装配/buffer/槽分配。
 *
 * ## 门关 = 零构造
 *
 * 终图里没有训练 pass 时调用方首行返回，不调用本分区；`temporalLoss` 为 false（l2 形态）
 * 时只烘焙保留的基础 shader object，时域/转置五枚一律不建。
 */

export module training_pass:shaders;

import kdxstd;
import kdxvk;
import :runtime;              // TrainingRuntime（槽号/采样器槽/输出 `optional<ShaderEXT>`）
import shader;                // makeMappedCompute / HeapSlot / HeapSamplerSlot
import training_compute_bindings_generated;  // Stage 6：训练自持 binding 表（extraTables 显式传表）
import compute_registry;      // ComputePassBody / ComputeRegistry
import render_graph;          // CompiledRenderGraph / graphFsrInputs / RgAttachmentKind
import render_target_cache;   // RenderTargetCache（按名解析 sampled/storage 槽）
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap 尺寸）
import upscale_types;         // UpscaleConstants / UpscaleFrameParityState
import math_view;             // Recipe* 角色/相位词表
import graph_compiler_recipe;  // 阶段 4b：RgComputeExecutionDesc / push 计划（training .so 显式链 kdxsub_graph_compiler）

namespace Knodax {

namespace {

/** 烘焙/装配失败统一出口（消息前缀点名本模块）。 */
[[noreturn]] void refuseRecipeBackward(std::string message) {
	throw std::runtime_error("training_pass: " + std::move(message));
}

/** 单表 shader object 烘焙（保留的专用 pass 共用）。 */
void makeTrainingShader(vk::raii::Device& device, uint32_t descSize,
	std::optional<vk::raii::ShaderEXT>& out, const char* spv,
	std::initializer_list<std::pair<std::string_view, uint32_t>> rows) {
	std::vector<std::pair<std::string_view, HeapSlot>> bindings;
	bindings.reserve(rows.size());
	for (const auto& [name, slot] : rows)
		bindings.emplace_back(name, HeapSlot{slot});
	out.emplace(makeMappedCompute(device, spv, bindings, descSize, nullptr,
		trainingComputeBindingTableRows()));
}

/** 阶段 4 切片 2/3a：时域形态的 7 枚 shader object（上传两枚复用 gt upload SPV；loss/dloss
 *  与转置三 pass）。 */
void buildTemporalShaders(TrainingRuntime& rt, vk::raii::Device& device, uint32_t descSize) {
	makeTrainingShader(device, descSize, rt.prevGtUploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.prevGtBufferSlot}, {"g_gtImage", *rt.images[15].storage}});
	makeTrainingShader(device, descSize, rt.velocityUploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.velocityBufferSlot}, {"g_gtImage", *rt.images[16].storage}});
	makeTrainingShader(device, descSize, rt.lossTemporalShader,
		"generated_shaders/training_loss_temporal.comp.spv",
		{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
			{"g_prevOut", *rt.images[14].sampled}, {"g_prevGt", *rt.images[15].sampled},
			{"g_velocity", *rt.images[16].sampled},
			{"g_lossPartial", *rt.images[2].storage},
			{"g_temporalDiff", *rt.images[17].storage}});
	makeTrainingShader(device, descSize, rt.temporalDlossShader,
		"generated_shaders/training_temporal_dloss.comp.spv",
		{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
			{"g_temporalDiff", *rt.images[17].sampled},
			{"g_lossReadout", *rt.images[3].sampled}, {"g_dloss", *rt.images[1].storage}});
	makeTrainingShader(device, descSize, rt.prevOutClearShader,
		"generated_shaders/training_temporal_prev_out_clear.comp.spv",
		{{"g_accum", rt.prevOutDgradAccumSlot}});
	makeTrainingShader(device, descSize, rt.prevOutAdjointShader,
		"generated_shaders/training_temporal_prev_out_adjoint.comp.spv",
		{{"g_temporalDiff", *rt.images[17].sampled},
			{"g_velocity", *rt.images[16].sampled},
			{"g_lossReadout", *rt.images[3].sampled},
			{"g_accum", rt.prevOutDgradAccumSlot}});
	makeTrainingShader(device, descSize, rt.prevOutFinalizeShader,
		"generated_shaders/training_temporal_prev_out_finalize.comp.spv",
		{{"g_accum", rt.prevOutDgradAccumSlot},
			{"g_lossReadout", *rt.images[3].sampled},
			{"g_dgrad", *rt.images[18].storage}});
}

}  // namespace

/** 构造保留的训练节点体 shader object（upload/loss/reduce/dparams 基础枚 + 时域/转置）。 */
void buildTrainingShaders(TrainingRuntime& rt, DeviceContext& device, Resources& res) {
	vk::raii::Device& dev = device.getDevice();
	const uint32_t descSize = static_cast<uint32_t>(res.getDescriptorHeap().getDescriptorSize());
	makeTrainingShader(dev, descSize, rt.uploadShader,
		"generated_shaders/training_gt_upload.comp.spv",
		{{"g_gtBuffer", rt.gtBufferSlot}, {"g_gtImage", *rt.images[0].storage}});
	if (rt.temporalLoss) {
		buildTemporalShaders(rt, dev, descSize);
	} else {
		makeTrainingShader(dev, descSize, rt.lossShader,
			"generated_shaders/training_loss.comp.spv",
			{{"g_upscaleOut", rt.upscaleOutSampled}, {"g_gtImg", *rt.images[0].sampled},
				{"g_dloss", *rt.images[1].storage},
				{"g_lossPartial", *rt.images[2].storage}});
	}
	makeTrainingShader(dev, descSize, rt.reduceShader,
		"generated_shaders/training_loss_reduce.comp.spv",
		{{"g_lossPartial", *rt.images[2].sampled}, {"g_lossScalar", rt.lossScalarSlot},
			{"g_lossReadout", *rt.images[3].storage}});
	makeTrainingShader(dev, descSize, rt.dparamsReduceShader,
		"generated_shaders/training_dparams_reduce.comp.spv",
		{{"g_dparamsPartial", *rt.images[5].sampled}, {"g_dparams", rt.dparamsBufferSlot},
			{"g_dparamsReadout", *rt.images[6].storage},
			{"g_accumPartial", *rt.images[7].sampled},
			{"g_reactivityPartial", *rt.images[12].sampled}});
}

namespace {

/** 通用 recipe 反向节点体的运行期上下文（指针/槽号由 `:impl` 从 TrainingRuntime 填）。 */
struct RecipeBackwardContext {
	UpscaleFrameParityState* frameParity = nullptr;
	vk::Extent2D* lastOutputExtent = nullptr;
	vk::Extent2D* lastRenderExtent = nullptr;
	RenderTargetCache* rtCache = nullptr;
	vk::raii::Device* device = nullptr;
	uint32_t resourceDescriptorSize = 0;
	uint32_t samplerDescriptorSize = 0;
	uint32_t paramBufferSlot = 0;
	bool paramBufferReady = false;
	uint32_t linearClampSamplerSlot = 0;
};

/** 构造期检查上下文必填项（缺 = 装配错，点名 throw）。 */
void requireRecipeContext(const RecipeBackwardContext& ctx, const RgComputeExecutionDesc& desc) {
	if (ctx.frameParity == nullptr || ctx.lastOutputExtent == nullptr
		|| ctx.lastRenderExtent == nullptr || ctx.rtCache == nullptr || ctx.device == nullptr)
		refuseRecipeBackward("recipe '" + desc.passState + "' 缺运行期上下文（相位/extent/RT 缓存/设备）");
	if (ctx.resourceDescriptorSize == 0u || ctx.samplerDescriptorSize == 0u)
		refuseRecipeBackward("recipe '" + desc.passState + "' 描述符槽尺寸为 0（配置漂移）");
}

/** 按名取 RT 缓存的 sampled 槽（缺 = 点名 throw）。 */
uint32_t requireSampledView(const RecipeBackwardContext& ctx, std::string_view view,
	const std::string& binding, const RgComputeExecutionDesc& desc) {
	const auto slot = ctx.rtCache->heapSlot(std::string{view});
	if (!slot)
		refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding + "' 的图附件 '"
			+ std::string{view} + "' 缺 sampled 槽");
	return *slot;
}

/** 按名取 RT 缓存的 storage 槽（缺 = 点名 throw）。 */
uint32_t requireStorageView(const RecipeBackwardContext& ctx, std::string_view view,
	const std::string& binding, const RgComputeExecutionDesc& desc) {
	const auto slot = ctx.rtCache->storageSlot(std::string{view});
	if (!slot)
		refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding + "' 的输出图附件 '"
			+ std::string{view} + "' 缺 storage 槽");
	return *slot;
}

/** 外部固定槽角色 → 物理图槽（唯一角色解析处；closed 词表）。 */
std::string_view externalSlotView(RecipeExternalSlot slot, const RgComputeExecutionDesc& desc) {
	switch (slot) {
	case RecipeExternalSlot::exposure: return kUpscaleDefaultExposureName;
	case RecipeExternalSlot::reactivityMask: return kUpscaleDefaultReactivityMaskName;
	case RecipeExternalSlot::none: break;
	}
	refuseRecipeBackward("recipe '" + desc.passState + "' externalSlot 角色 none（未声明）");
}

/** 解析一条 binding 行的槽（资源或采样器），返回 false = 采样器行。 */
bool resolveBindingSlot(const RgComputeBindingDesc& binding, bool oddPhase,
	const RecipeBackwardContext& ctx, const RgComputeExecutionDesc& desc,
	HeapSlot& outResource, HeapSamplerSlot& outSampler) {
	switch (binding.role) {
	case RgComputeBindingRole::graphAttachment: {
		if (binding.viewName.empty())
			refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding.name
				+ "' 缺图附件视图名");
		const uint32_t slot = binding.writable
			? requireStorageView(ctx, binding.viewName, binding.name, desc)
			: requireSampledView(ctx, binding.viewName, binding.name, desc);
		outResource = HeapSlot{slot};
		return true;
	}
	case RgComputeBindingRole::paramBuffer: {
		if (!ctx.paramBufferReady)
			refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding.name
				+ "' 缺参数缓冲读槽（upscale_param_buffer 未绑定）");
		outResource = HeapSlot{ctx.paramBufferSlot};
		return true;
	}
	case RgComputeBindingRole::phasePair: {
		const std::string_view view = oddPhase ? binding.phaseViewOdd : binding.phaseViewEven;
		if (view.empty())
			refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding.name
				+ "' 缺相位槽视图名");
		outResource = HeapSlot{requireSampledView(ctx, view, binding.name, desc)};
		return true;
	}
	case RgComputeBindingRole::externalSlot: {
		const std::string_view view = externalSlotView(binding.externalSlot, desc);
		outResource = HeapSlot{requireSampledView(ctx, view, binding.name, desc)};
		return true;
	}
	case RgComputeBindingRole::sampler: {
		if (binding.samplerRole != RecipeSamplerRole::linearClamp)
			refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding.name
				+ "' 采样器角色不是 linearClamp");
		outSampler = HeapSamplerSlot{ctx.linearClampSamplerSlot};
		return false;
	}
	}
	refuseRecipeBackward("recipe '" + desc.passState + "' binding '" + binding.name
		+ "' 未知绑定角色");
}

/** 为某一相位（奇/偶）建一份 shader object：按描述 binding 表解析槽 + makeMappedCompute。 */
vk::raii::ShaderEXT buildRecipeShader(const RgComputeExecutionDesc& desc, bool oddPhase,
	const RecipeBackwardContext& ctx) {
	std::vector<std::pair<std::string_view, HeapSlot>> resources;
	std::vector<std::pair<std::string_view, HeapSamplerSlot>> samplers;
	resources.reserve(desc.bindings.size());
	samplers.reserve(1);
	for (const RgComputeBindingDesc& binding : desc.bindings) {
		HeapSlot resource{};
		HeapSamplerSlot sampler{};
		const bool isResource = resolveBindingSlot(binding, oddPhase, ctx, desc, resource, sampler);
		if (isResource)
			resources.emplace_back(binding.name, resource);
		else
			samplers.emplace_back(binding.name, sampler);
	}
	return makeMappedCompute(*ctx.device, desc.spvPath, resources, samplers,
		ctx.resourceDescriptorSize, ctx.samplerDescriptorSize, nullptr,
		trainingComputeBindingTableRows());
}

/** 通用 recipe 反向 pass 节点体：纯按 `RgComputeExecutionDesc` 驱动（无 pass 名特判）。 */
class RecipeBackwardBody final : public ComputePassBody {
  public:
	/**
	 * 构造通用反向节点体：校验 push 计划 + 解全部 binding 槽 + 按相位建 shader object。
	 * @param desc 编译器纯值执行描述（构造期持有）
	 * @param ctx 运行期上下文（相位/共享 extent 指针/槽号/设备/RT 缓存）
	 */
	RecipeBackwardBody(RgComputeExecutionDesc desc, RecipeBackwardContext ctx)
		: desc(std::move(desc)), ctx(ctx) {
		requireRecipeContext(ctx, this->desc);
		std::string error;
		if (!validateRecipePushPlan(this->desc, sizeof(UpscaleConstants), error))
			refuseRecipeBackward("recipe '" + this->desc.passState + "' push 计划非法: " + error);
		pushBytes.assign(this->desc.pushSize, uint8_t{0});
		hasPhasePair = std::ranges::any_of(this->desc.bindings,
			[](const RgComputeBindingDesc& b) { return b.role == RgComputeBindingRole::phasePair; });
		shaders[0].emplace(buildRecipeShader(this->desc, false, ctx));
		if (hasPhasePair)
			shaders[1].emplace(buildRecipeShader(this->desc, true, ctx));
	}

	/** 组数由执行器按 sizeFrom 图附件算好（与旧训练 pass 同档：imageExtent）。 */
	bool ownsDispatch() const override { return false; }

	/**
	 * 录一次 dispatch（图发 barrier/layout；本节点体只绑 shader + push + dispatch）。
	 * @param cmd 本帧命令缓冲
	 * @param pass 编译 pass 计划（本节点体不读）
	 * @param groups 执行器算好的组数（直接用，不重算）
	 * @param sizeExtent 主输出附件本帧 extent（push 的 width/height + 共享 extent 更新来源）
	 * @param renderExtent 本帧渲染网格（本节点体不读）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& /*pass*/,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D /*renderExtent*/) override {
		updateSharedExtent(sizeExtent);
		const bool odd = ctx.frameParity->isOddFrame && hasPhasePair;
		const auto& shader = shaders[odd ? 1u : 0u];
		if (!shader)
			refuseRecipeBackward("recipe '" + desc.passState + "' 缺相位 shader object");
		std::string error;
		const std::span<const uint8_t> constants{
			reinterpret_cast<const uint8_t*>(&ctx.frameParity->constants), sizeof(UpscaleConstants)};
		const std::span<uint8_t> out{pushBytes.data(), pushBytes.size()};
		if (!packRecipePushBytes(desc, constants, sizeExtent.width, sizeExtent.height, out,
				error))
			refuseRecipeBackward("recipe '" + desc.passState + "' push 写入失败: " + error);
		const std::array<vk::ShaderStageFlagBits, 1> stages = {
			vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles = {*shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(
			0, vk::HostAddressRangeConstEXT(pushBytes.data(), pushBytes.size())));
		cmd.dispatch(groups[0], groups[1], groups[2]);
	}

  private:
	/** 按主输出 extent 分类更新共享 runtime extent（dparams_reduce/prev_out 的逐帧来源）。 */
	void updateSharedExtent(vk::Extent2D sizeExtent) {
		switch (desc.primaryExtentBase) {
		case RgComputeExtentBase::swapchain: *ctx.lastOutputExtent = sizeExtent; break;
		case RgComputeExtentBase::render: *ctx.lastRenderExtent = sizeExtent; break;
		case RgComputeExtentBase::fixed: break;
		}
	}

	RgComputeExecutionDesc desc;
	RecipeBackwardContext ctx;
	std::array<std::optional<vk::raii::ShaderEXT>, 2> shaders;
	std::vector<uint8_t> pushBytes;
	bool hasPhasePair = false;
};

/** 从编译产物构造纯值图视图（附件/分类/全部 pass state/链头色输入图事实）。 */
MathRecipeGraphView buildRecipeGraphView(const CompiledRenderGraph& graph,
	std::vector<MathRecipeGraphAttachment>& attachments,
	std::vector<std::string_view>& passes, std::string& chainColor) {
	for (const RgCompiledAttachment& att : graph.attachments) {
		const MathResourceKind kind = att.kind == RgAttachmentKind::buffer
			? MathResourceKind::buffer : MathResourceKind::image;
		RgComputeExtentBase base = RgComputeExtentBase::render;
		if (att.extentBase == RgAttachmentExtentBase::swapchain)
			base = RgComputeExtentBase::swapchain;
		attachments.push_back(MathRecipeGraphAttachment{
			.name = att.name, .kind = kind, .extentBase = base});
	}
	passes.reserve(graph.passes.size());
	for (const RgPassPlan& pass : graph.passes)
		if (!pass.state.empty())
			passes.push_back(pass.state);
	const RgFsrInputs inputs = graphFsrInputs(graph.attachments);
	if (inputs.color)
		chainColor = graph.attachments[static_cast<size_t>(inputs.color->slot)].name;
	return MathRecipeGraphView{.attachments = attachments, .passes = passes,
		.chainColorInput = chainColor};
}

}  // namespace

/**
 * 按编译图一次展开全部活跃 recipe 反向 pass 并登记通用节点体（构造期装配）。
 * 从图附件/分类/pass state/链头色输入构纯值图视图 → compiler 默认目录编译 → 对图里存在的
 * 每条 desc 建 `RecipeBackwardBody` 并登记（条目名 = passState，契约与旧专用体一致）。
 * @param registry compute 注册表
 * @param device 设备层
 * @param resources 资源层
 * @param rtCache RT 缓存（图附件 sampled/storage 槽解析）
 * @param graph 终图编译产物（图事实）
 * @param runtime 训练运行时（相位/extent/参数缓冲读槽/线性采样器槽）
 * @throw std::runtime_error 编译失败 / 缺槽 / 缺角色 / 描述符漂移 / makeMappedCompute 失败
 */
void registerRecipeBackwardBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	const std::shared_ptr<TrainingRuntime>& runtime) {
	std::vector<MathRecipeGraphAttachment> attachments;
	std::vector<std::string_view> passes;
	std::string chainColor;
	const MathRecipeGraphView view
		= buildRecipeGraphView(graph, attachments, passes, chainColor);
	const MathRecipeBackwardPlan plan = compileMathRecipeBackwardPlanForGraphView(view);
	if (!plan.ok)
		refuseRecipeBackward("recipe 反向段编译失败: " + plan.refusal.message);
	RecipeBackwardContext ctx;
	ctx.frameParity = runtime->frameParity.get();
	ctx.lastOutputExtent = &runtime->lastOutputExtent;
	ctx.lastRenderExtent = &runtime->lastRenderExtent;
	ctx.rtCache = &rtCache;
	ctx.device = &device.getDevice();
	ctx.resourceDescriptorSize
		= static_cast<uint32_t>(resources.getDescriptorHeap().getDescriptorSize());
	ctx.samplerDescriptorSize = runtime->samplerDescriptorSize;
	ctx.paramBufferSlot = runtime->paramBufferSlot;
	ctx.paramBufferReady = runtime->paramBufferReady;
	ctx.linearClampSamplerSlot = runtime->linearClampSamplerSlot;
	for (const RgComputeExecutionDesc& desc : plan.descs) {
		if (!graphHasPassState(graph.passes, RgPassKind::compute, desc.passState))
			continue;
		registry.add(std::make_unique<RecipeBackwardBody>(desc, ctx), desc.passState);
	}
}

}  // namespace Knodax
