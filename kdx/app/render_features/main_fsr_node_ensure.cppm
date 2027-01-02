module;

/**
 * 入口模块 main 的分区（`main:fsr_node_ensure`）——**上采样输出槽启动期 ensure**
 * （`ensureUpscaleOutSlot`）：tonemap 条目 binding 要先于 `addTonemapEntry` 拿到
 * `upscale_out` 的 sampled 槽（规格 = 共享工厂 `upscaleOutAttachmentDesc` →
 * `compiledAttachmentFromDesc` → `rtSpecFor`，extent = 上屏 extent）。
 *
 * ## 为什么从 `main:fsr_node` 再拆一条缝（判据 = 职责边界 + 闭包预算，不是文件余量）
 *
 * `main_fsr_node` 原先同时装 ① 启动期 ensure 槽 ② 节点体登记。阶段 3B-2b-2b 曾让
 * `registerFsrBody` 在装配层用 `training_dataset` 唯一入口加载 GT 帧（避免把数据解析
 * 依赖带进 `training_pass` 闭包），`main:fsr_node` 闭包实测 60/60 无余量；ensure 槽用的
 * `graph_rt_spec` 是它在节点体登记里唯一不用的依赖 ⟹ 按既有两条职责（先 ensure 槽、
 * 后登记节点体）拆出本分区，`main:fsr_node` 闭包回 59。阶段 4b 起训练分支（GT 加载 /
 * `registerTrainingBodies`）整体迁入 `kdxsub_training`，本分区仍只负责 ensure 槽。
 * 声明仍在 `contract_render_backend`（照 `main:hi_z` 先例），本分区不被显式 import。
 */
module main:fsr_node_ensure;

import kdxstd;
import kdxvk;
import vk_resources;
import render_target_cache;
import render_graph;
import graph_rt_spec;

namespace Knodax {

/**
 * 启动期 ensure `upscale_out` 图属 RT 并取其 sampled 槽（阶段 1；参照 `ensureLightHiZSlot`）。
 * 规格 = 共享工厂 `upscaleOutAttachmentDesc` → `compiledAttachmentFromDesc` → `rtSpecFor`
 * （与执行器逐帧 `ensureOffscreenAttachments` 同一份转换）；extent = 上屏 extent（与图里
 * `extentBase=swapchain` 同源）。槽号必须先于 addTonemapEntry 烘进 mapping。
 * @param rtCache         RT 缓存
 * @param swapchainExtent 上屏 extent
 * @param fsrUsable       图事实：上采样节点生效（false = 不 ensure、返回 nullopt）
 * @return `upscale_out` 的 SAMPLED_IMAGE 堆槽；未生效 = nullopt
 */
std::optional<uint32_t> ensureUpscaleOutSlot(RenderTargetCache& rtCache,
	vk::Extent2D swapchainExtent, bool fsrUsable) {
	if (!fsrUsable)
		return {};
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(upscaleOutAttachmentDesc());
	const RtAttachmentSpec spec = rtSpecFor(compiled);
	const vk::Format format = resolveRgFormat(std::string{kUpscaleFormat}, vk::Format::eUndefined);
	const std::string name{kUpscaleOutName};
	if (auto r = rtCache.ensure(name, swapchainExtent, format, spec); !r)
		throw std::runtime_error(
			"upscale_out RT 创建失败（tonemap 色输入提前领槽）: " + r.error().describe());
	const auto slot = rtCache.heapSlot(name);
	if (!slot)
		throw std::runtime_error("upscale_out 落图但 sampled 槽不在场（规格缺采样描述符）");
	return slot;
}

}  // namespace Knodax
