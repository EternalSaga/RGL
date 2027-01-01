module;
// GMF 归属判据：本分区只用 fmt::format 拼可归因报错消息。
module upscale_own:record;
import kdxfmt;

import upscale_own;        // registerUpscaleOwnBodies 主接口声明
import :core;              // UpscaleOwnRuntime / UpscaleOwnPassBody
import kdxstd;
import kdxvk;
import kdxglm;             // glm::ivec2 / vec2 / vec4 / uvec2（push 生成物字段）
import kdxlogger;
import vk_device;          // DeviceContext（register 的构造入参）
import vk_resources;       // Resources
import frame_draw_list;    // FrameDrawList（setFrameContext/preFrame 逐帧标量宿主）
import render_target_cache;  // RenderTargetCache / RtAttachment（清值目标图像现取）
import render_graph;       // graphFsrInputs / graphHasPassState / kUpscaleOwnSpdMipLevels
import compute_registry;   // ComputeRegistry
import pass_vocabulary;    // kUpscalePrepareInputsState（登记判据）
import upscale_types;      // UpscaleBinding / UpscalePass / UpscaleClearOp 字段
import upscale_params;     // upscaleBuildFrame / upscaleParitySlots
import upscale_tables;     // upscalePassSpecs
import upscale_actions;    // upscaleClearOpsForPass（清值决策纯逻辑）
import runtime_config;     // FsrTunablesLive（阶段 5：fsr 块五枚运行期旋钮活值载体）
import compute_push_types_generated;  // Upscale*Push（反射产物，布局有出处）
import taa_jitter;         // contentShiftPx / invalidatesTemporalHistory

// upscale_own:record —— 自家上采样运行时的**逐帧状态机 + 清值 + dispatch**（kdxframe）。
//
// 与 :setup 分家（判据 = 生命周期阶段 + 失效形态）：本分区回答「这一帧常量/相位是什么、
// 哪些资源在哪个 pass 清、清完怎么同步、绑哪个奇偶 shader object 发几组」；构造期槽表 /
// shader object 建立归 :setup。清值决策本体在 kdxbase 的 `upscale_actions`（无设备可测），
// 本分区只把它翻译成 `vkCmdClearColorImage` + General→General 自屏障（不改图属布局）。

namespace Knodax {

namespace {

/** 清值目标 → 实际 vk::Image（图属附件由执行器每帧 ensure；缺 = 装配/图漂移，点名 throw）。 */
vk::Image clearTargetImage(const UpscaleOwnRuntime& rt, UpscaleBinding target) {
	const int32_t id = static_cast<int32_t>(target);
	if (id < 0 || static_cast<size_t>(id) >= rt.bindingToIndex.size())
		throw std::runtime_error(fmt::format(
			"upscale_own: 清值目标 binding {} 越出槽表", id));
	const int16_t idx = rt.bindingToIndex[static_cast<size_t>(id)];
	if (idx < 0)
		throw std::runtime_error(fmt::format(
			"upscale_own: 清值目标 binding {} 不在 23 附件槽表", id));
	const auto& slot = rt.attachments[static_cast<size_t>(idx)];
	RtAttachment* att = rt.rtCache->find(slot.name);
	if (att == nullptr)
		throw std::runtime_error(fmt::format(
			"upscale_own: 清值目标附件 '{}' 不在 RT 缓存（ensureOffscreenAttachments 未建或图漂移）",
			slot.name));
	return static_cast<vk::Image>(att->image.image);
}

/** 清值目标的 mip 范围（spdMips 全 mip；其余 baseMip 0/1 级）。 */
vk::ImageSubresourceRange clearRange(UpscaleBinding target) {
	const uint32_t levels = target == UpscaleBinding::spdMips ? kUpscaleOwnSpdMipLevels : 1u;
	return vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0u, levels, 0u, 1u};
}

/** 一次 pipelineBarrier2（多条 image barrier 合并成一条命令）。 */
void emitImageBarriers(vk::raii::CommandBuffer& cmd,
	const std::vector<vk::ImageMemoryBarrier2>& barriers) {
	if (barriers.empty())
		return;
	vk::DependencyInfo dep{};
	dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
	dep.pImageMemoryBarriers = barriers.data();
	cmd.pipelineBarrier2(dep);
}

/**
 * 在 dispatch 前发清命令：
 *  1) 前屏障 General→General（AllCommands/MemoryWrite → Transfer/TransferWrite）：图 barrier
 *     只把图像带到 GENERAL + Shader 阶段，transfer clear 要可见于其前序写（尤其 history）；
 *  2) `vkCmdClearColorImage`（GENERAL 布局允许；整数格式走 uint32 路径）；
 *  3) 后屏障 General→General（Transfer/TransferWrite → ComputeShader/ShaderRead|Write）。
 */
void issueClears(const UpscaleOwnRuntime& rt, vk::raii::CommandBuffer& cmd,
	const std::vector<UpscaleClearOp>& ops) {
	if (ops.empty())
		return;
	std::vector<vk::Image> images;
	images.reserve(ops.size());
	std::vector<vk::ImageMemoryBarrier2> pre;
	pre.reserve(ops.size());
	for (const auto& op : ops) {
		const vk::Image image = clearTargetImage(rt, op.target);
		const vk::ImageSubresourceRange range = clearRange(op.target);
		images.push_back(image);
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
		b.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
		b.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
		b.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
		b.oldLayout = vk::ImageLayout::eGeneral;
		b.newLayout = vk::ImageLayout::eGeneral;
		b.image = image;
		b.subresourceRange = range;
		pre.push_back(b);
	}
	emitImageBarriers(cmd, pre);
	for (size_t i = 0; i < ops.size(); ++i) {
		const auto& op = ops[i];
		const vk::ClearColorValue value = op.kind == UpscaleClearValueKind::uint32
			? vk::ClearColorValue(op.uintValue) : vk::ClearColorValue(op.floatValue);
		cmd.clearColorImage(images[i], vk::ImageLayout::eGeneral, value, clearRange(op.target));
	}
	std::vector<vk::ImageMemoryBarrier2> post;
	post.reserve(ops.size());
	for (size_t i = 0; i < ops.size(); ++i) {
		vk::ImageMemoryBarrier2 b{};
		b.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
		b.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		b.dstStageMask = vk::PipelineStageFlagBits2::eComputeShader;
		b.dstAccessMask
			= vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
		b.oldLayout = vk::ImageLayout::eGeneral;
		b.newLayout = vk::ImageLayout::eGeneral;
		b.image = images[i];
		b.subresourceRange = clearRange(ops[i].target);
		post.push_back(b);
	}
	emitImageBarriers(cmd, post);
}

/** 8 个 push 结构统一按生成物字段从 `UpscaleFrame` 单源填（指定初始化 = 换序编译红）。 */
UpscalePrepareInputsPush pushPrepareInputs(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.motionVectorScale = {c.motionVectorScale[0], c.motionVectorScale[1]},
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}

/** luma_pyramid：SPD 输入 + 自动曝光次级常量（字段来自 `UpscaleFrame` 单源）。 */
UpscaleLumaPyramidPush pushLumaPyramid(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]}, .deltaTime = c.deltaTime,
		.spdMips = f.spd.mips, .spdNumWorkGroups = f.spd.numworkGroups,
		.spdWorkGroupOffset = {f.spd.workGroupOffset[0], f.spd.workGroupOffset[1]},
		.spdRenderSize = {f.spd.renderSize[0], f.spd.renderSize[1]}};
}

/** shading_change_pyramid：上下帧 luma 差+抖动+deltaPreExposure+SPD 次级常量。 */
UpscaleShadingChangePyramidPush pushShadingChangePyramid(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.deltaPreExposure = c.deltaPreExposure, .spdMips = f.spd.mips,
		.spdNumWorkGroups = f.spd.numworkGroups,
		.spdWorkGroupOffset = {f.spd.workGroupOffset[0], f.spd.workGroupOffset[1]},
		.spdRenderSize = {f.spd.renderSize[0], f.spd.renderSize[1]}};
}

/** shading_change：明暗变化聚合（renderSize + jitterOffset）。 */
UpscaleShadingChangePush pushShadingChange(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]}};
}

/** prepare_reactivity：遮挡/反应性/新锁累积量（可训练参数已迁参数缓冲）。 */
UpscalePrepareReactivityPush pushPrepareReactivity(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}

/** luma_instability：亮度不稳定判据（含 previousFrameJitterOffset/deltaPreExposure）。 */
UpscaleLumaInstabilityPush pushLumaInstability(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.deltaPreExposure = c.deltaPreExposure,
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor};
}

/** accumulate_sharpen：重投影/时域累积/锐化时域项（velocityFactor 已迁参数缓冲）。 */
UpscaleAccumulateSharpenPush pushAccumulateSharpen(const UpscaleFrame& f) {
	const auto& c = f.constants;
	return {.renderSize = {c.renderSize[0], c.renderSize[1]},
		.previousFrameRenderSize = {c.previousFrameRenderSize[0], c.previousFrameRenderSize[1]},
		.upscaleSize = {c.upscaleSize[0], c.upscaleSize[1]},
		.previousFrameUpscaleSize = {c.previousFrameUpscaleSize[0],
			c.previousFrameUpscaleSize[1]},
		.maxRenderSize = {c.maxRenderSize[0], c.maxRenderSize[1]},
		.deviceToViewDepth = {c.deviceToViewDepth[0], c.deviceToViewDepth[1],
			c.deviceToViewDepth[2], c.deviceToViewDepth[3]},
		.jitterOffset = {c.jitterOffset[0], c.jitterOffset[1]},
		.previousFrameJitterOffset
		= {c.previousFrameJitterOffset[0], c.previousFrameJitterOffset[1]},
		.downscaleFactor = {c.downscaleFactor[0], c.downscaleFactor[1]},
		.deltaPreExposure = c.deltaPreExposure,
		.viewSpaceToMetersFactor = c.viewSpaceToMetersFactor, .frameIndex = c.frameIndex,
		.jitterPhaseCount = c.jitterPhaseCount};
}

/** 一条 push + dispatch（bodyOwned 组数来自 `UpscaleFrame::dispatch`）。 */
template <typename Push>
void pushAndDispatch(vk::raii::CommandBuffer& cmd, const Push& push,
	const UpscalePassDispatch& groups) {
	cmd.pushDataEXT(vk::PushDataInfoEXT(0, vk::HostAddressRangeConstEXT(&push, sizeof(push))));
	cmd.dispatch(groups.x, groups.y, groups.z);
}

/**
 * 阶段 5/3B-2b-4：把活值载体（热重组可写）的五枚 FSR 旋钮同步进本 runtime 的
 * `tunables` / `ctx.tunables`；优化器接管参数写者时**跳过** live 覆盖（训练中改
 * `runtime.lua` 不静默覆盖优化器参数——需显式重置/改配置重启，写者互斥口径）。
 *
 * 每帧 build 前调一次 + extent 重建前调一次：`upscaleBuildFrame` 从 `ctx.tunables` 拷进
 * `UpscaleConstants` 再进各 pass push；热重组在两帧之间赋值 ⟹ 下一帧即生效。默认缺键时
 * 载体里就是 `FsrTuning{}`（与 `UpscaleTunables{}` 逐位相等）⟹ 不改默认不产生任何变化。
 */
void syncTunablesFromLive(UpscaleOwnRuntime& rt) {
	if (!upscaleOwnOptimizerOwnsParams(rt) && rt.fsrTunablesLive)
		applyFsrTuningToUpscaleTunables(rt.tunables, rt.fsrTunablesLive->value);
	rt.ctx.tunables = rt.tunables;
	// 阶段 3B-1：同值写入 GPU 参数缓冲（值未变 = 零操作；写者语义 = 交付/配置热重载）。
	// 阶段 3B-2b-4：优化器步进后也经这一行写缓冲（不造第二份写入公式）。
	rt.syncTrainableParams(rt.tunables);
}

/**
 * 每帧推进一次状态机（引擎帧号判据 + preFrame 的 extent 复位）：把 `FrameDrawList` 标量
 * 喂成 `UpscaleDispatchDesc`（口径逐条同 vendor：内容位移 / 墙钟帧间隔钳 [1,1000]ms /
 * preExposure 下限 / motionVectorScale (1,1) / viewSpaceToMetersFactor 0 / reset 判据）。
 */
void buildFrameIfNeeded(UpscaleOwnRuntime& rt) {
	if (rt.frameValid && rt.builtFrameId == rt.pending.frameId)
		return;
	if (!rt.pending.valid)
		throw std::runtime_error(
			"upscale_own: record 前没有 setFrameContext（执行器契约被绕过）");
	// 阶段 3B-2b-4：优化器启用时在本帧常量生产前读上帧梯度并步进（写者接管；门关不调用）。
	if (upscaleOwnOptimizerOwnsParams(rt))
		upscaleOwnOptimizerStep(rt);
	syncTunablesFromLive(rt);  // 阶段 5：热重载/配置旋钮每帧现取（下一帧生效）
	// 阶段 1B：固定 frameTimeDelta（dev-only 采集档，0 = 关）时不读墙钟；否则沿用原墙钟算法。
	float frameMs = 16.667f;
	const float fixedMs = rt.fsrTunablesLive ? rt.fsrTunablesLive->fixedFrameTimeMs : 0.0f;
	if (fixedMs > 0.0f) {
		frameMs = fixedMs;
	} else {
		const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
		frameMs = rt.lastDispatchNs
			? static_cast<float>(nowNs - *rt.lastDispatchNs) / 1.0e6f
			: 16.667f;
		rt.lastDispatchNs = nowNs;
	}
	// 内容位移（不是投影注入量）：与 FsrPassBody 同源（contentShiftPx；基空间档归 0）
	const glm::vec2 shift = contentShiftPx(
		glm::vec2{rt.pending.jitterPx[0], rt.pending.jitterPx[1]});
	const float shiftScale = rt.colorBaseSpace ? 0.0f : 1.0f;
	UpscaleDispatchDesc d{};
	d.jitterOffset[0] = shift.x * shiftScale;
	d.jitterOffset[1] = shift.y * shiftScale;
	d.motionVectorScale[0] = 1.0f;
	d.motionVectorScale[1] = 1.0f;
	d.frameTimeDelta = std::clamp(frameMs, 1.0f, 1000.0f);
	d.preExposure = std::max(rt.pending.exposure, 1e-4f);
	d.cameraNear = rt.pending.nearPlane;
	d.cameraFar = rt.pending.farPlane;
	d.cameraFovAngleVertical = rt.pending.fovVertical;
	d.viewSpaceToMetersFactor = 0.0f;
	d.renderSize = UpscaleExtent{rt.renderExtent.width, rt.renderExtent.height};
	d.upscaleSize = UpscaleExtent{rt.upscaleExtent.width, rt.upscaleExtent.height};
	d.flags = 0u;
	d.reset = !rt.temporal || !rt.dispatchedOnce
		|| invalidatesTemporalHistory(rt.pending.historyEvents);
	// 上下文 flags：HDR（与 vendor FsrUpscaler cd.flags 同源；无 jitter cancellation /
	// depth inverted / infinite / auto exposure）。
	const uint32_t contextFlags = static_cast<uint32_t>(UpscaleContextFlag::highDynamicRange);
	rt.frameFirstExecution = rt.ctx.firstExecution;
	// 阶段 4 切片 2：本帧是否为上采样运行时首帧（必须在下面 `dispatchedOnce = true` 之前取）。
	const bool wasFirstDispatch = !rt.dispatchedOnce;
	rt.frame = upscaleBuildFrame(rt.ctx, d, contextFlags);
	if (rt.frameParity) {
		rt.frameParity->isOddFrame = rt.frame.isOddFrame;
		// 阶段 4 切片 2：训练时域项首帧跳过标志（不依赖 constants.frameIndex 的 reset 语义）。
		rt.frameParity->isFirstFrame = wasFirstDispatch;
		// 阶段 3B-2b-2b：训练 pass7 adjoint 复算同一组 push 标量（单源 = 本帧 constants）。
		rt.frameParity->constants = rt.frame.constants;
	}
	rt.frameValid = true;
	rt.frameBuilt = true;
	rt.builtFrameId = rt.pending.frameId;
	rt.dispatchedOnce = true;
	if (rt.frameFirstExecution) {
		if (auto* lg = KDXLogger::getInstance())
			lg->info("upscale_own: 首帧 near={} far={} fov={} exposure={} contentShift=({},{})",
				d.cameraNear, d.cameraFar, d.cameraFovAngleVertical, d.preExposure,
				d.jitterOffset[0], d.jitterOffset[1]);
	}
}

/** 绑指定 pass/相位的 shader object，按表填 push，发 dispatch（0 组 = 跳过，如 RCAS 关）。 */
void dispatchPass(const UpscaleOwnRuntime& rt, UpscalePass pass, const UpscaleFrame& f,
	vk::raii::CommandBuffer& cmd) {
	const size_t p = static_cast<size_t>(pass);
	const uint32_t parityIdx = f.isOddFrame ? 1u : 0u;
	const auto& shaderOpt = rt.shaders[p][parityIdx];
	if (!shaderOpt)
		throw std::runtime_error(fmt::format(
			"upscale_own: pass {} 相位 {} 缺 shader object（构造期半态）", p, parityIdx));
	const UpscalePassDispatch groups = f.dispatch[p];
	if (groups.x == 0u || groups.y == 0u)
		return;  // 例：enableSharpening=false 时 RCAS 组数为 0（vendor 同样不派发）
	const vk::raii::ShaderEXT& shader = *shaderOpt;
	std::array<vk::ShaderStageFlagBits, 1> stages = {vk::ShaderStageFlagBits::eCompute};
	std::array<vk::ShaderEXT, 1> handles = {*shader};
	cmd.bindShadersEXT(stages, handles);
	switch (pass) {
		case UpscalePass::prepareInputs: {
			const auto push = pushPrepareInputs(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::lumaPyramid: {
			const auto push = pushLumaPyramid(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::shadingChangePyramid: {
			const auto push = pushShadingChangePyramid(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::shadingChange: {
			const auto push = pushShadingChange(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::prepareReactivity: {
			const auto push = pushPrepareReactivity(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::lumaInstability: {
			const auto push = pushLumaInstability(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::accumulateSharpen: {
			const auto push = pushAccumulateSharpen(f);
			pushAndDispatch(cmd, push, groups);
			break;
		}
		case UpscalePass::rcas: {
			// 阶段 3B-1：rcas 无 push constant（rcasConfig 迁参数缓冲），只发 dispatch。
			cmd.dispatch(groups.x, groups.y, groups.z);
			break;
		}
	}
}

}  // namespace

/** 注入本帧标量（`setFrameContext` 契约见 :core；同帧 8 条 pass 调 8 次幂等）。 */
void UpscaleOwnRuntime::setFrameContext(const FrameDrawList& list) {
	pending.valid = true;
	pending.frameId = list.frameId;
	pending.nearPlane = list.fsrNear;
	pending.farPlane = list.fsrFar;
	pending.fovVertical = list.fsrFovVertical;
	pending.jitterPx[0] = list.fsrJitterPx.x;
	pending.jitterPx[1] = list.fsrJitterPx.y;
	pending.exposure = list.sceneData.exposure;
	pending.historyEvents = list.historyEvents;
}

/** 帧首 extent 变化重建（`preFrame` 契约见 :core；等价 vendor 重建 context）。 */
void UpscaleOwnRuntime::preFrame(vk::Extent2D render, vk::Extent2D upscale) {
	// 阶段 3B-1：热重载/配置活值在帧边界同步进参数组与 GPU 参数缓冲（extent 未变也要做）。
	// 阶段 3B-2b-4：优化器接管参数写者时跳过 live 覆盖（训练中热重载不静默覆盖）。
	if (!upscaleOwnOptimizerOwnsParams(*this) && fsrTunablesLive)
		applyFsrTuningToUpscaleTunables(tunables, fsrTunablesLive->value);
	syncTrainableParams(tunables);
	if (render == renderExtent && upscale == upscaleExtent)
		return;
	renderExtent = render;
	upscaleExtent = upscale;
	ctx = upscaleCreateContext(UpscaleExtent{render.width, render.height},
		UpscaleExtent{upscale.width, upscale.height}, tunables);
	dispatchedOnce = false;
	frameValid = false;
	frameBuilt = false;
}

/** 录一条 pass：建帧（首 pass）/ 清值决策 + clear + 自屏障 + push/dispatch。 */
void UpscaleOwnRuntime::recordPass(UpscalePass pass, vk::raii::CommandBuffer& cmd,
	vk::Extent2D /*renderExtent*/) {
	if (pass == UpscalePass::prepareInputs)
		buildFrameIfNeeded(*this);
	else if (!frameValid)
		throw std::runtime_error(fmt::format(
			"upscale_own: pass {} 先于 prepare_inputs 录制（帧快照未建）",
			static_cast<int>(pass)));
	// 清值决策 = kdxbase 纯逻辑（动作表 + 首帧/reset/相位）；discardAliasable 无 GPU 命令
	const auto clearOps = upscaleClearOpsForPass(pass, frame.parity, frameFirstExecution,
		frame.resetAccumulation, /*depthInverted=*/false);
	issueClears(*this, cmd, clearOps);
	dispatchPass(*this, pass, frame, cmd);
}

/** 自家上采样 8 条节点体登记（契约见 `upscale_own` 主接口声明）。 */
void registerUpscaleOwnBodies(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent, vk::Extent2D upscaleExtent, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive,
	std::shared_ptr<UpscaleFrameParityState> frameParity,
	std::shared_ptr<UpscaleOptimizerState> optimizer) {
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kUpscalePrepareInputsState))
		return;
	const RgFsrInputs inputs = graphFsrInputs(graph.attachments);
	if (!inputs.complete())
		throw std::runtime_error(
			"upscale_prepare_inputs 落图但图事实输入不齐（graphFsrInputs 缺 color/velocity/depth）");
	const std::string colorName
		= graph.attachments[static_cast<size_t>(inputs.color->slot)].name;
	const std::string velocityName
		= graph.attachments[static_cast<size_t>(*inputs.velocity)].name;
	auto runtime = std::make_shared<UpscaleOwnRuntime>(device, resources, rtCache, renderExtent,
		upscaleExtent, colorName, velocityName, inputs.color->baseSpace, temporal,
		std::move(fsrTunablesLive), std::move(frameParity), std::move(optimizer));
	const auto specs = upscalePassSpecs();
	for (size_t p = 0; p < kUpscalePassCount; ++p) {
		const UpscalePassSpec& ps = specs[p];
		if (!graphHasPassState(graph.passes, RgPassKind::compute, ps.stateName))
			throw std::runtime_error(fmt::format(
				"upscale_own: 图里有 upscale_prepare_inputs 但缺 pass '{}'（8 pass 骨架不完整）",
				ps.stateName));
		registry.add(std::make_unique<UpscaleOwnPassBody>(runtime, static_cast<UpscalePass>(p)),
			std::string{ps.stateName});
	}
}

}  // namespace Knodax
