module;
#include <vulkan/vulkan.h>  // VK_BLEND_FACTOR_* 宏 / VkColorBlendEquationEXT（kdxvk 不含宏）
module shader:state;

/**
 * shader:state —— `shader` 模块的动态状态命令发射分区（实现分区，非导出接口；声明仍住
 * `shader.cppm` 的 `export void applyDynamicState`）。
 *
 * 拆出判据 = import 闭包：`applyDynamicState` 是 vkcmd 计数点，要 `import profiler`（连带
 * `timing_util`）——而 `shader` 的其余出口（makeMappedCompute / resolve* / RenderPipeline）不需要
 * profiler。把本函数定义移进实现分区后，import `shader` 的单元不再被拖进 profiler/timing_util
 * （`training_pass` 闭包预算 62→60）；声明/调用点/行为逐位不变（纯搬移，函数体逐字不动）。
 */

import shader;  // RenderState / 公开声明
import kdxstd;
import kdxvk;
import profiler;  // profilerAddCommands（vkcmd.count 口径）

namespace Knodax {

/** 动态状态命令发射定义（完整契约/参数说明住 `shader.cppm` 的导出声明处）。 */
void applyDynamicState(vk::raii::CommandBuffer& cmd, const vk::Rect2D& area,
	const RenderState& state, bool depthClipDynamic, uint32_t colorAttachmentCount) {
	// Viewport & scissor（y 翻转：Vulkan 视口原点在左上，NDC y=+1 对应 area.y）
	const float x = static_cast<float>(area.offset.x);
	const float yTop = static_cast<float>(area.offset.y + area.extent.height);
	const float w = static_cast<float>(area.extent.width);
	const float h = static_cast<float>(area.extent.height);
	vk::Viewport viewport(x, yTop, w, -h, 0.0f, 1.0f);
	vk::Rect2D scissor(area.offset, area.extent);
	cmd.setViewportWithCount(viewport);
	cmd.setScissorWithCount(scissor);

	// Rasterization
	cmd.setPolygonModeEXT(state.polygonMode);
	cmd.setCullMode(state.cullMode);
	cmd.setFrontFace(state.frontFace);
	// 批 11.3 红线教训（2026-10-02 复盘）：曾在此加 conservativeDynamic 参数给**每个
	// pass** 显式写 conservative 模式——RADV 上「显式 set DISABLED」并非与「从不 set」
	// 逐位等价（污染 shadow 光栅 → CSM 影轮廓漂移），且「门开=门关」红线对这种共享
	// 代码污染天然瞎。正确形态 = IZB mask pass 内部一次性 set + 出 pass 复原（见
	// izb_pass_bodies.cppm 的 IzbMaskBody::record）。
	cmd.setRasterizerDiscardEnable(state.rasterizerDiscard);
	cmd.setDepthBiasEnable(state.depthBiasEnable);
	// 🔴 **形参顺序陷阱**（2026-10-18 实测）：`vkCmdSetDepthBias` 的签名是
	// (constantFactor, **clamp**, slopeFactor)——clamp 在 slope **前面**，与直觉相反。
	// 曾写成 `(scale, slope, 0)` ⟹ slope 字段被送进 clamp 位、真斜率恒 0 ⟹
	// slope-scaled depth bias **在 API 层面根本接不通**（填非零值时 VVL 立刻报
	// `depthBiasClamp is 1.0 (not 0.0f), but the depthBiasClamp feature was not enabled`，
	// 这也解释了为什么它一直停在"尚未调"：一调就红，红的是接线不是参数）。
	// 全 pass 的 slope/scale 默认 0 ⟹ 本行改前后逐位相同（门关红线不受影响，已实测）。
	cmd.setDepthBias(state.depthBiasScale, 0.0f, state.depthBiasSlope);

	// Depth & stencil
	cmd.setDepthTestEnable(state.depthTest);
	cmd.setDepthWriteEnable(state.depthWrite);
	cmd.setDepthCompareOp(state.depthCompareOp);
	cmd.setDepthBoundsTestEnable(state.depthBoundsTest);
	cmd.setStencilTestEnable(state.stencilTest);
	// edS3：depth clip enable 动态化（per-pass 控制；feature 可用才 set，缺失则 no-op）
	if (depthClipDynamic)
		cmd.setDepthClipEnableEXT(state.depthClipEnable);

	// Multisampling
	cmd.setRasterizationSamplesEXT(state.rasterizationSamples);
	cmd.setSampleMaskEXT(state.rasterizationSamples, state.sampleMask);
	cmd.setAlphaToCoverageEnableEXT(state.alphaToCoverage);
	cmd.setAlphaToOneEnableEXT(state.alphaToOne);

	// Color blending + 写掩码：多颜色附件（Phase 7 deferred geometry 4 MRT）须覆盖 [0, count)
	//（VVL 07476/07478：shader object 动态色态要求所有 active color attachment 均已设 blend enable
	// 与 write mask）。单色附件（count=1）与旧逐位一致（历史实测）。
	if (state.colorBlend && colorAttachmentCount > 0) {
		// hpp 包装类无聚合初始化（仅默认/拷贝/Vk* 构造）——裸 C 结构体逐字段填后包一层。
		// 注意 v341 头：单 colorBlendOp/alphaBlendOp 字段（非 src/dst 各一，新版头才拆分）
		VkColorBlendEquationEXT raw{};
		raw.srcColorBlendFactor = state.premultipliedBlend ? VK_BLEND_FACTOR_ONE
			: VK_BLEND_FACTOR_SRC_ALPHA;
		raw.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		raw.colorBlendOp = VK_BLEND_OP_ADD;
		raw.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		raw.dstAlphaBlendFactor = state.premultipliedBlend
			? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ZERO;
		raw.alphaBlendOp = VK_BLEND_OP_ADD;
		const std::vector<vk::ColorBlendEquationEXT> eqs(colorAttachmentCount,
			vk::ColorBlendEquationEXT(raw));
		cmd.setColorBlendEquationEXT(0, eqs);
	}
	// count == 0 = depth-only pass（阴影图，见 @param 注）→ 整段跳过，count ≥1 逐位不变
	if (colorAttachmentCount > 0) {
		const std::vector<vk::Bool32> blendEnable(colorAttachmentCount,
			state.colorBlend ? VK_TRUE : VK_FALSE);
		cmd.setColorBlendEnableEXT(0, blendEnable);
		const std::vector<vk::ColorComponentFlags> writeMasks(colorAttachmentCount,
			vk::ColorComponentFlags(state.colorWriteMask));
		cmd.setColorWriteMaskEXT(0, writeMasks);
	}
	cmd.setLogicOpEnableEXT(state.logicOp);
	// 批 9.5 vkcmd.count 口径：本函数 = 每 pass 一次的动态状态命令块。18 = 无条件 18 条
	// （viewport/scissor/polygonMode/cullMode/frontFace/rasterizerDiscard/depthBiasEnable/
	// depthBias/depthTest/depthWrite/depthCompareOp/depthBoundsTest/stencilTest/
	// rasterizationSamples/sampleMask/alphaToCoverage/alphaToOne/logicOpEnable），
	// 条件三项与各 if 同判据。**改上面的分支必须同步改这里**（漏改 = 计数悄悄失真）。
	profilerAddCommands(18u
		+ (depthClipDynamic ? 1u : 0u)
		+ (state.colorBlend && colorAttachmentCount > 0 ? 1u : 0u)
		+ (colorAttachmentCount > 0 ? 2u : 0u));
}

}  // namespace Knodax
