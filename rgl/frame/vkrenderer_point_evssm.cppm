module;
#include <vulkan/vulkan.h>  // VK_* 句柄类型 / VK_WHOLE_SIZE（rlvk 不含宏）
module vk_renderer:point_evssm;

/**
 * vk_renderer:point_evssm —— **点光阴影**在图外/图级的工作（I2 Phase 3b 自 :offgraph 拆出）。
 *
 * ## 这条缝按什么切（职责边界，不是文件余量）
 * `:offgraph` = IZB / 方向光 EVSSM / FSR 三类图外客户端的录制编舞；本分区 = 点光那一类：
 * ① 帧首懒构造点光 EVSSM 矩链的对象（`pointEvssmPreFrame`）；② `point_shadow` pass 前的
 * 图外录制（face 深度图集 → 矩 mip 链）与点光可见度 SSBO 的 pass 级同步
 * （`pointShadowPassPre`）。两者共享同一条门（`point_shadows` 档位）与同一套资源
 *（`PointEvssmShadow`），而它们的失效形态是「点光影子错」，与 IZB 的 mask、方向光的级联
 * 矩、FSR 的上采样不同轴。拆的直接触发 = `:offgraph` 加完挂点后 519/500 代码行，按硬规矩
 * 拆而不是压注释。
 *
 * 门关（off/rt/rt_ssp）= `pointEvssmShadow` 恒空 ⟹ 本分区全部函数只剩一次指针判空，
 * 命令流逐位不变。
 */

import vk_renderer;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import shadow_config;   // activeShadowFormPlan / shadowConfig / PointShadowPolicy
import frame_draw_list; // pointShadowEvssmDataActive
import pass_vocabulary; // kPointShadowState
import scene_data;      // SceneDataService（构造 PointEvssmShadow 要完整类型）
import vk_resources;
import point_evssm_shadow;
import profiler;        // zone

namespace RGL {

namespace {

/** warn-once 日志（与 :offgraph 的同名 helper 同型；分区之间匿名 namespace 不互通，故各自一份）。 */
void pointEvssmWarnOnce(bool& flag, const char* msg) {
	if (flag)
		return;
	flag = true;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("{}", msg);
}

}  // namespace

// I2 Phase 3b：点光 EVSSM 帧首段（声明注释见 vkrenderer.cppm；门关 = 一次谓词判断早退）。
void Renderer::pointEvssmPreFrame() {
	auto z = zone("drawFrame.pointEvssmPre");
	if (pointEvssmShadow)
		return;
	// 构造门 = 档位谓词（evssm/hybrid；与选灯、face 管线克隆同吃一条，单测在
	// test_point_shadow_evssm_data）。off/rt/rt_ssp 在这里就返回 = 零分配零命令。
	if (!pointShadowEvssmDataActive(activeShadowFormPlan().pointShadows))
		return;
	// 点光阴影 pass 是 face 段的唯一消费者，也是矩链的挂点；图里没有它 = 本图不可调度
	//（自定义图），不构造（录制点也不会被走到）。判据与帧末门位同源（graphHasPointShadowPass）。
	if (!graphHasPointShadowPass(renderGraph.passes))
		return;
	const auto momentsSlot = resources->ensurePointEvssmSampleSlot();
	if (!momentsSlot) {
		static bool warnedNoSlot = false;
		pointEvssmWarnOnce(warnedNoSlot,
			"PointEvssmShadow 依赖缺失（point moments slot），点光 EVSSM 关闭");
		return;
	}
	// 矩图/图集构造不得与在飞帧重叠（同 EvssmShadow/IzbShadow 规则）。
	vkDevice.getDevice().waitIdle();
	const PointShadowPolicy& policy = shadowConfig().pointShadowPolicy;
	pointEvssmShadow = std::make_unique<RGL::PointEvssmShadow>(vkDevice, *resources, *rtCache,
		*sceneData, policy.evssmMaxLights, policy.evssmFaceResolution,
		static_cast<float>(policy.evssmExponent), *momentsSlot, offGraphSync);
}

// P2-I I1 / I2 Phase 3b：点光 face 深度/矩链 + 点光可见度 SSBO 的 pass 级同步
//（见 vkrenderer.cppm 声明）。
void Renderer::pointShadowPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list) {
	// I2 Phase 3b：点光 EVSSM 矩链录在 point_shadow pass 之前、pass 外（face 段 → 矩 mip 链）。
	// 门关（pointEvssmShadow 恒空）⟹ 一次指针判空、零命令，off/rt/rt_ssp 命令流逐位不变。
	if (pass.state == kPointShadowState && pointEvssmShadow)
		pointEvssmShadow->recordFrame(cmd, list, registry, stateKit);
	if (!resources->pointVisibilityActive())
		return;
	const VkBuffer handle = resources->pointVisibilityBufferHandle();
	if (handle == VK_NULL_HANDLE)
		return;
	const auto emit = [&](vk::PipelineStageFlags2 srcStage, vk::AccessFlags2 srcAccess,
		vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
		vk::BufferMemoryBarrier2 bar{};
		bar.srcStageMask = srcStage;
		bar.srcAccessMask = srcAccess;
		bar.dstStageMask = dstStage;
		bar.dstAccessMask = dstAccess;
		bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bar.buffer = handle;
		bar.offset = 0;
		bar.size = VK_WHOLE_SIZE;
		vk::DependencyInfo dep{};
		dep.setBufferMemoryBarriers(bar);
		cmd.pipelineBarrier2(dep);
	};
	if (pass.state == kPointShadowState) {
		// 上一帧/本轮旧读者 → 本帧 fragment 写（WAR）。
		emit(vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead,
			vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderWrite);
	} else if (pass.state == "light") {
		// point_shadow 写 → light/transparent 读（RAW）。
		emit(vk::PipelineStageFlagBits2::eAllGraphics,
			vk::AccessFlagBits2::eShaderWrite,
			vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead);
	}
}

}  // namespace RGL
