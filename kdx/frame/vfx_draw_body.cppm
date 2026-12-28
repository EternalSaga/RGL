module;
#include <fmt/format.h>  // 构造期错误消息（GMF 例外清单成员）
#include <glm/glm.hpp>    // push 的矩阵/向量列（值类型，import 不传递）

/**
 * vfx_draw_body —— VFX 粒子绘制的 graphics 节点体（kdxframe，门 `vfx.enabled`）。
 *
 * ## 它录什么
 *
 * `vfx_draw` graphics pass（图属颜色附件 `vfx_out`，load/store；深度只是 sampleRead 输入）：
 * beginRendering（color attachment 由执行器解析好的 `GraphicsPassTargets.colors` 建，**无
 * depth attachment**）→ 动态状态（StateKit 的 `vfx_draw` 档：测深开/不写深/混合/不剔面）
 * → 绑 task+mesh+frag shader object → 逐活动批直派 `vkCmdDrawMeshTasksEXT` → endRendering。
 *
 * ## 组数从哪来
 *
 * CPU 从**活动实例槽位表**（`VfxRuntime` 的 draw 批）算 task 组数：每批覆盖区间长度是
 * CPU 已知的预留上界，每组 `kVfxTaskGroupParticles` 个粒子 ⟹ 组数 = ⌈区间/16⌉。task shader
 * 对空组/死粒子早退（`gcX==0` 不发 `EmitMeshTasksEXT`）⟹ CPU 不需要知道存活数，也不需要
 * 间接参数 buffer（plan §4.2 的直派主线）。
 *
 * ## push / 矩阵口径
 *
 * `VfxDrawPush` 只在 task 入口声明（契约 → vfx_particles.slang）。视图投影取
 * `FrameDrawList::sceneData.ssrViewProj`（本帧**抖动后 proj·view**，与深度缓冲配套——软粒子
 * 与场景深度必须同测度）；相机基取 `denoiseView` 的行（world→view 的第 0/1 行 = 右/上）；
 * near/far 取 `fsrNear/fsrFar`（投影实际生效值）。这些字段都是 FrameDrawList 的既有逐帧量，
 * 本类不另算、不缓存跨帧。
 *
 * ## 混合/深度
 *
 * frag 恒输出预乘色，管线固定 (ONE, ONE_MINUS_SRC_ALPHA)，add 档由 frag 输出 alpha=0 退化
 * 成纯加色（契约 → vfx_draw.frag.slang 头注释）。深度测试 LESS_OR_EQUAL、写关（粒子互相
 * 不遮挡，只被不透明几何遮挡）。
 *
 * ## 门关 = 装配层根本不构造本类
 *
 * 与 VfxSimBody 同：`vfx.enabled=false` 时终图没有 `vfx_draw` pass，main_scene 不建池/
 * 运行时/本类 ⟹ 零 shader object、零管线、零 draw。
 */

export module vfx_draw_body;

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext（物理设备能力查询）
import vk_resources;          // Resources（descriptor heap 尺寸 + 深度采样槽）
import vulkan_utils;          // queryMeshTaskDeviceCaps（设备 mesh/task 能力现读口）
import shader;                // RenderPipeline / ShaderEffect / PipelineBindings / applyDynamicState
import graphics_registry;     // GraphicsPassBody / GraphicsPassTargets
import state_kit;             // StateKit（动态状态表）
import render_graph;          // RgPassPlan
import frame_draw_list;       // FrameDrawList（相机矩阵/近远面）
import vfx_runtime;           // VfxRuntime（本帧 draw 批）
import vfx_particle_pool;     // VfxParticlePool（粒子/emitter 槽）
import vfx_pool_contract;     // VfxPoolBuffer
import vfx_particles_types_generated;  // VfxDrawPush / kVfxTaskGroupParticles / kVfxMeshMax*
import profiler;              // profilerAddCommands / profilerAddDraws

namespace Knodax {

/**
 * `vfx_draw` graphics pass 的节点体。
 *
 * 构造期建一条 task+mesh+frag shader object 管线并烘 binding mapping（槽号来自池 = 终身
 * 固定）；录制期只读运行时输出与当帧 FrameDrawList。
 */
export class VfxDrawBody final : public GraphicsPassBody {
public:
	/**
	 * 建管线并核对设备 mesh 能力。
	 * @param device    设备层
	 * @param resources 资源层（descriptor 尺寸 + 深度采样槽）
	 * @param runtime   时间轴运行时（本帧 draw 批）
	 * @param pool      GPU 粒子池（粒子/emitter 槽）
	 * @throw std::runtime_error SPV 加载失败 / 深度槽失败 / 设备 mesh 规格不够（点名读数）
	 */
	VfxDrawBody(DeviceContext& device, Resources& resources, VfxRuntime& runtime,
		VfxParticlePool& pool);

	/** 保存本帧绘制列表（相机矩阵/近远面在 record 时取；引用只活当帧）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/**
	 * 录一整段粒子绘制。
	 * @param cmd          本帧命令缓冲
	 * @param pass         编译 pass 计划（state 名取动态状态）
	 * @param renderExtent 本帧渲染网格（不使用：renderArea 来自 targets）
	 * @param stateKit     执行器的动态状态表
	 * @param targets      图属渲染目标（colors[0] = vfx_out；无 depth attachment）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		vk::Extent2D renderExtent, const StateKit& stateKit,
		const GraphicsPassTargets& targets) override;

private:
	std::optional<RenderPipeline> pipeline;  ///< task+mesh+frag（门关不构造本类）
	VfxRuntime& runtime;                    ///< 时间轴运行时（不拥有）
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
};

namespace {

/** 组装失败统一出口（消息前缀点名本门，与同层节点体各带自己前缀同一条纪律）。 */
[[noreturn]] void refuseVfxDraw(std::string message) {
	throw std::runtime_error("vfx_draw: " + std::move(message));
}

/** 读 SHADER 阶段 SPV（失败即抛，点名阶段与路径）。 */
std::vector<uint32_t> loadStage(const char* path, const char* stage) {
	auto spv = loadShaderSpv(path);
	if (!spv)
		refuseVfxDraw(fmt::format("{} 阶段 SPV 加载失败（{}）：{}", stage, path,
			spv.error().describe()));
	return std::move(*spv);
}

}  // namespace

VfxDrawBody::VfxDrawBody(DeviceContext& device, Resources& resources, VfxRuntime& runtimeCtx,
	VfxParticlePool& pool)
	: runtime(runtimeCtx) {
	// 设备规格核对（plan §4.2 的 mesh 边界）：三机最小值口径，不满足就点名停用（不静默画垃圾）。
	const MeshTaskDeviceCaps caps = queryMeshTaskDeviceCaps(device.getPhysicalDevice());
	if (caps.maxMeshOutputVertices < kVfxMeshMaxVerts
		|| caps.maxMeshOutputPrimitives < kVfxMeshMaxPrims
		|| caps.maxMeshWorkGroupInvocations < kVfxMeshThreads
		|| caps.maxTaskWorkGroupInvocations < 1u) {
		refuseVfxDraw(fmt::format(
			"设备 mesh/task 规格不够：需要 verts≥{} prims≥{} meshInvocations≥{} taskInvocations≥1，"
			"本机 maxMeshOutputVertices={} maxMeshOutputPrimitives={} maxMeshWorkGroupInvocations={} "
			"maxTaskWorkGroupInvocations={}",
			kVfxMeshMaxVerts, kVfxMeshMaxPrims, kVfxMeshThreads, caps.maxMeshOutputVertices,
			caps.maxMeshOutputPrimitives, caps.maxMeshWorkGroupInvocations,
			caps.maxTaskWorkGroupInvocations));
	}
	auto depthSlot = resources.ensureDepthSampleSlot();
	if (!depthSlot)
		refuseVfxDraw("深度采样槽分配失败：" + depthSlot.error().describe());

	const ShaderEffect effect{
		.meshStageSpv = loadStage("generated_shaders/vfx_draw.mesh.spv", "mesh"),
		.fragStageSpv = loadStage("generated_shaders/vfx_draw.frag.spv", "fragment"),
		.taskStageSpv = loadStage("generated_shaders/vfx_draw.task.spv", "task"),
	};
	// binding 0 = 粒子池、1 = emitter 参数表（基础映射 0/1 走 resource heap 槽），
	// binding 2 = 场景深度（frag 的 Texture2D，Load 直取，无 sampler）经 extra 映射。
	PipelineBindings bindings{};
	bindings.descriptorSize = resources.getDescriptorHeap().getDescriptorSize();
	bindings.slotVertex = pool.slot(VfxPoolBuffer::particles);
	bindings.slotIndex = pool.slot(VfxPoolBuffer::emitters);
	bindings.extra.push_back(PipelineExtraBinding{
		.binding = 2,
		.sampler = false,
		.heapSlot = *depthSlot,
		.samplerHeapOffset = 0,
	});
	pipeline.emplace(device.getDevice(), effect, bindings, "vfx_draw");
}

void VfxDrawBody::record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	vk::Extent2D /*renderExtent*/, const StateKit& stateKit,
	const GraphicsPassTargets& targets) {
	if (frameList == nullptr)
		throw std::runtime_error("vfx_draw: 节点体被录但执行器没有注入帧上下文");
	const VfxFrameOutput& out = runtime.output();
	if (out.drawBatches.empty())
		return;  // 无活动实例 = 零 draw（图仍走布局链）
	if (targets.colors.empty())
		refuseVfxDraw("图属颜色附件为空（vfx_out 应作为 colorWrite 输出交给本节点体）");
	if (!pipeline)
		refuseVfxDraw("管线未构造（门开却空 optional = 装配错）");

	// 颜色附件：view/layout/load-store/clear 全部来自图计划（不自己猜尺寸、不造 view）。
	std::vector<vk::RenderingAttachmentInfo> colorInfos;
	colorInfos.reserve(targets.colors.size());
	for (const GraphicsColorTarget& color : targets.colors) {
		vk::RenderingAttachmentInfo info{};
		info.imageView = color.view;
		info.imageLayout = color.layout;
		info.loadOp = color.loadOp;
		info.storeOp = color.storeOp;
		info.clearValue = color.clear;
		colorInfos.push_back(info);
	}
	// 无 depth attachment：深度只是 sampleRead 输入（frag 的 sceneDepth.Load）。
	vk::RenderingInfo renderingInfo{};
	renderingInfo.renderArea = targets.renderRect;
	renderingInfo.layerCount = 1;
	renderingInfo.setColorAttachments(colorInfos);
	cmd.beginRendering(renderingInfo);
	profilerAddCommands(1);

	applyDynamicState(cmd, targets.renderRect, stateKit.stateFor(pass.state),
		stateKit.depthClipDynamicEnabled(), static_cast<uint32_t>(colorInfos.size()));
	pipeline->bindShaders(cmd);

	// push 的常量部分：矩阵/相机基/近远面（字段语义 → vfx_particles.slang 的 VfxDrawPush）。
	const glm::mat4& vp = frameList->sceneData.ssrViewProj;
	const glm::mat4& view = frameList->sceneData.denoiseView;  // world→view（非抖动）：行 0/1 = 右/上
	VfxDrawPush push{};
	push.vpC0 = vp[0];
	push.vpC1 = vp[1];
	push.vpC2 = vp[2];
	push.vpC3 = vp[3];
	push.cameraRight = glm::vec4{view[0][0], view[1][0], view[2][0], 0.0f};
	push.cameraUp = glm::vec4{view[0][1], view[1][1], view[2][1], 0.0f};
	push.nearZ = frameList->fsrNear;
	push.farZ = frameList->fsrFar;
	push.pad0 = 0u;

	uint32_t draws = 0;
	for (const VfxDrawBatch& batch : out.drawBatches) {
		const uint32_t totalGroups = (batch.particleCount + kVfxTaskGroupParticles - 1u)
			/ kVfxTaskGroupParticles;
		uint32_t done = 0;
		while (done < totalGroups) {
			const uint32_t groups = std::min(kVfxMaxTaskGroupsPerDraw, totalGroups - done);
			const uint32_t covered = done * kVfxTaskGroupParticles;
			push.taskBase = batch.taskBase + covered;
			push.particleCount = std::min(batch.particleCount - covered,
				groups * kVfxTaskGroupParticles);
			push.emitterCount = batch.emitterCount;
			cmd.pushDataEXT(vk::PushDataInfoEXT(0,
				vk::HostAddressRangeConstEXT(&push, sizeof(push))));
			cmd.drawMeshTasksEXT(groups, 1, 1);
			++draws;
			done += groups;
		}
	}
	profilerAddDraws(draws);

	cmd.endRendering();
	profilerAddCommands(1);
}

}  // namespace Knodax
