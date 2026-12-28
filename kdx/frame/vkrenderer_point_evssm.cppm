module;
#include <vulkan/vulkan.h>  // VK_* 句柄类型 / VK_WHOLE_SIZE（kdxvk 不含宏）
module vk_renderer:point_evssm;

/**
 * vk_renderer:point_evssm —— **点光可见度**在图级的最小同步钩子（I2 Phase 3b 自 :offgraph 拆出；
 * 下一批渲染图收口第 3 刀起不再含任何 EVSSM 录制）。
 *
 * ## 这条缝按什么切（职责边界，不是文件余量）
 * 点光 EVSSM 的 face 深度图集与矩链现在是图内节点体（`point_evssm_bodies`：graphics face +
 * compute 矩链），图拥有它们的位置与附件依赖，模块拥有命令流与自己的 barrier。本分区只剩
 * 一件图插不进去的事：`point_shadow` 写、`light`/`transparent` 读的那枚**按灯数伸缩的
 * pointVisibility storage buffer** 的 pass 级 WAR/RAW。它的失效形态（点光可见度读到半写
 * 或上一帧）与矩图错不同轴，故单独一档。
 *
 * 门关（`resources->pointVisibilityActive()` 为假）= 一次谓词判断、零命令：off/rt/rt_ssp/
 * evssm/hybrid 五档命令流在这一点上逐位不变（可见度 buffer 的在场由档位决定，不由本分区）。
 */

import vk_renderer;  // clang 不给分区 impl unit 隐式 import 主接口——必须显式
import kdxstd;
import kdxvk;
import vk_resources;
import pass_vocabulary;  // kPointShadowState / kDeferredLightState（挂点状态名，不写字面量）

namespace Knodax {

// P2-I I1：点光可见度 SSBO 的 pass 级同步（声明见 vkrenderer.cppm）。
void Renderer::pointVisibilityPassPre(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass) {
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
	} else if (pass.state == kDeferredLightState) {
		// point_shadow 写 → light/transparent 读（RAW）。
		emit(vk::PipelineStageFlagBits2::eAllGraphics,
			vk::AccessFlagBits2::eShaderWrite,
			vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader,
			vk::AccessFlagBits2::eShaderRead);
	}
}

}  // namespace Knodax
