module;
#include <vulkan/vulkan.h>  // VK_* 句柄类型；rlvk 不含
#include <vk_mem_alloc.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <ranges>
#include <fmt/format.h>
module vk_renderer:passrec;

import vk_renderer;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import rlvk;
import rllogger;
import vkerror;
import vk_swapchain;
import vk_hdr_metadata;  // kScRgbCaptureScale（HDR 后缓冲回读的 80/203 折回）
import vk_resources;
import scene_data;  // kSceneData* 布局常量 + SceneDataService
import render_target_cache;  // RenderTargetCache/RtAttachment
import scene_forward_types_generated;  // 前向头 SceneLight
import shader_registry;
import shader;
import state_kit;
import gpu_cull;
import frame_capture;
import cull_driver;
import frame_session;
import gpu_profiler;
import profiler;  // 批 9.5：drawFrame 内 CPU 子 zone + 帧命令计数（phase9_plan 点名头寸）
import diagnostics;
import vulkan_utils;  // createImageBarrier（物化用）
import VmaRaii;
import frame_draw_list;  // FrameDrawList（pass 循环与节点体的逐帧上下文）
import features;
import render_graph;
import compute_registry;  // compute pass 档第一刀：pass 循环的 compute 分支按 state 名取节点体
import graphics_registry;  // graphics pass 档：节点体接口 + 图属目标解析（buildGraphicsPassTargets）
import evssm_shadow;  // 批 11.6d-2：EvssmShadow（门控构造，make_unique 需完整类型）

namespace RGL {

namespace {

/** uint32 → int32 显式转（vk::Rect2D::offset 是 int32，声明里的 viewport 是 uint32；
 *  聚合初始化列表里不能隐式缩宽，且 rlvk 的 Offset2D 类型在 GMF 头里不可见）。 */
int32_t asI32(uint32_t v) { return static_cast<int32_t>(v); }

}  // namespace

/**
 * attachment slot → VkImage/View 解析 + barrier 物化发射（手术 6：drawFrame 内 imageForSlot/viewForSlot/emitBarriers
 * 三个 lambda 改造为文件内 struct——搬移非重写、逐条命令等价；持 swapchain/depth 句柄 + offscreenRt
 * + 追踪布局表引用 + 本帧 cmd，生命周期 = drawFrame 一次调用）。
 *
 * ⚠ 手术 7 起它从匿名 namespace 挪到 **namespace RGL 作用域**（模块内链接）：`recordPassLoop`
 * 的成员函数声明住在主接口 vkrenderer.cppm，参数要按 `SlotResolver&` 前置声明它——匿名
 * namespace 是内部链接，前置声明会成两个不同实体。它**不进 export**：外部模块拿不到定义，
 * 主接口只多一个不完整类型名（私有方法的引用参数不需要完整类型）。
 */
struct SlotResolver {
	const std::vector<RgCompiledAttachment>& attachments;
	VkImage swapchainImage; VkImageView swapchainView;
	VkImage depthImage; VkImageView depthView;
	/** 后缓冲尺寸：写 swapchain 附件的 pass（tonemap / composite）按它铺满渲染区。 */
	vk::Extent2D swapchainExtent;
	/** 渲染尺寸：其余全部 pass 按它铺满。**也是深度图的尺寸**——深度图在
	 * `Resources` 构造期就按 `getRenderExtent()` 分配（批 14.3），故 extentForSlot
	 * 的 depth 分支直接返回本值，不另设成员（多一个字段 = 多一种失步可能）。 */
	vk::Extent2D renderExtent;
	const std::vector<RtAttachment*>& offscreenRt;
	std::vector<vk::ImageLayout>& layouts;
	vk::raii::CommandBuffer& cmd;
	/** slot → VkImage（五 kind 穷尽）。buffer 档没有 image 可给：它的资源归模块持有，
	 * 图侧只是名字申报（plan-only），且 buffer 附件的 usage 必然带 `layout == nullopt`
	 * ⟹ 根本进不了物化路径（materializeBarrier 只吃 image barrier 计划）。给 NULL 而不是
	 * 编一个句柄：真走到这里说明上面那条不变式被破，NULL 会让 VVL 立刻点名。 */
	VkImage imageForSlot(RgAttachmentSlot slot) const {
		switch (attachments[slot].kind) {
			case RgAttachmentKind::swapchain: return swapchainImage;
			case RgAttachmentKind::depth: return depthImage;
			case RgAttachmentKind::depthOffscreen:  // 阴影图类：同走 RT 缓存
			case RgAttachmentKind::offscreen: return offscreenRt[slot]->image.image;
			case RgAttachmentKind::buffer: return VK_NULL_HANDLE;  // 见函数注释：不可达
			case RgAttachmentKind::accelerationStructure: return VK_NULL_HANDLE;  // 非 image
			// externalImage：图没有它的 image 句柄（模块持有）⟹ 不可达，同 buffer 的理由。
			case RgAttachmentKind::externalImage: return VK_NULL_HANDLE;
		}
		return VK_NULL_HANDLE;  // 不可达（穷尽），消 warning
	}
	/** slot → VkImageView（offscreen 走 optional + raii 双重解引用）。 */
	VkImageView viewForSlot(RgAttachmentSlot slot) const {
		switch (attachments[slot].kind) {
			case RgAttachmentKind::swapchain: return swapchainView;
			case RgAttachmentKind::depth: return depthView;
			case RgAttachmentKind::depthOffscreen:  // 阴影图类：同走 RT 缓存
			case RgAttachmentKind::offscreen: return **offscreenRt[slot]->view;  /* optional 解引用 + raii handle */
			case RgAttachmentKind::buffer: return VK_NULL_HANDLE;  // buffer 档无 view，见 imageForSlot 注释
			case RgAttachmentKind::accelerationStructure: return VK_NULL_HANDLE;  // 同上：非 image
			case RgAttachmentKind::externalImage: return VK_NULL_HANDLE;  // 同上：句柄归模块
		}
		return VK_NULL_HANDLE;
	}
	/** slot → 该附件自己的 extent（批 14.3：blit 两端尺寸可不同，不能再假设 1:1 同尺寸。
	 * swapchain → 后缓冲尺寸；depth → 深度图（= 渲染 extent）；offscreen/depthOffscreen →
	 * RT 缓存里那份的实际尺寸）。 */
	vk::Extent2D extentForSlot(RgAttachmentSlot slot) const {
		switch (attachments[slot].kind) {
			case RgAttachmentKind::swapchain: return swapchainExtent;
			case RgAttachmentKind::depth: return renderExtent;  // 深度图按渲染 extent 分配（见成员注释）
			case RgAttachmentKind::depthOffscreen:  // 阴影图类：同走 RT 缓存
			case RgAttachmentKind::offscreen: return offscreenRt[slot]->extent;
			case RgAttachmentKind::buffer: return {};  // buffer 档无 extent（blit 两端只允许 image kind）
			case RgAttachmentKind::accelerationStructure: return {};  // AS 同 buffer：非 image
			case RgAttachmentKind::externalImage: return {};  // 图不持有它的尺寸（模块规格）
		}
		return {};  // 不可达（穷尽）
	}
	/**
	 * 本 pass 的渲染区域矩形（viewport/scissor + beginRendering.renderArea 共用）。
	 * 解析顺序：① pass 声明的子矩形（图集分块；同时限定 clear 与渲染区）
	 *   ② 否则 depthOffscreen（阴影图）**或写 extentScale > 0 的缩放 RT（批 15.3B
	 *     ssr_trace 半分辨率）**→ 用该 RT 自己的 extent（分辨率与窗口解耦/被缩放；若用
	 *     窗口尺寸会出现 viewport 与 renderArea 不一致 = 贴图比例错 + 边缘漏画）
	 *   ③ 否则**写 swapchain 附件的 pass** → 后缓冲尺寸（批 14.3：tonemap 是全屏大三角，
	 *     它必须铺满后缓冲；scene_hdr 若是渲染分辨率，归一化 uv 采样天然完成放大）
	 *   ④ 否则 → 渲染 extent（几何 / G-buffer / ao / taa 全在这一档）。
	 * renderScale = 1.0 时 ③④ 同值 ⟹ 既有全部 pass 逐位不变。
	 */
	vk::Rect2D renderRectFor(const RgPassPlan& pass) const {
		// Rect2D 的 offset 是 int32，而声明里是 uint32；显式转后归一构造
		// （rlvk 的 Offset2D 类型在 GMF 头里不可见，不能单独引用）。
		if (pass.viewport[2] != 0u)
			return vk::Rect2D{{asI32(pass.viewport[0]), asI32(pass.viewport[1])},
				{vk::Extent2D{pass.viewport[2], pass.viewport[3]}}};
		// 批 15.3B：写**跟随缩放** offscreen RT（extentScale > 0，= ssr_trace 半分辨率）的
		// pass → 渲染区域随该 RT 自己的 extent（viewport/renderArea 同源，depthOffscreen
		// 同档纪律）。既有 offscreen 颜色 RT 全恒 extentScale = 0 ⟹ 本分支不走 = 逐位不变。
		for (const auto& c : pass.colors)
			if (attachments[c.slot].extentScale > 0.0f)
				return {{0, 0}, offscreenRt[c.slot]->extent};
		if (pass.depth && attachments[pass.depth->slot].kind == RgAttachmentKind::depthOffscreen)
			return {{0, 0}, offscreenRt[pass.depth->slot]->extent};
		const bool writesSwapchain = std::ranges::any_of(pass.colors,
			[this](const auto& c) { return attachments[c.slot].kind == RgAttachmentKind::swapchain; });
		return {{0, 0}, writesSwapchain ? swapchainExtent : renderExtent};
	}
	/** 物化 + 发射一组 attachment barrier（单 DependencyInfo 批量）；oldLayout = 帧首丢弃（eUndefined）或跨帧/帧内追踪值，发射后推进 layouts 追踪。 */
	void emitBarriers(std::span<const RgBarrierPlan> barriers) {
		if (barriers.empty()) return;
		std::vector<vk::ImageMemoryBarrier2> materialized;
		materialized.reserve(barriers.size());
		for (const auto& plan : barriers) {
			const auto oldLayout = plan.oldLayoutDiscard ? vk::ImageLayout::eUndefined
			                                              : layouts[plan.attachment];
			materialized.push_back(RGL::materializeBarrier(plan, imageForSlot(plan.attachment),
				oldLayout));
		}
		vk::DependencyInfo depInfo;
		depInfo.setImageMemoryBarriers(materialized);
		cmd.pipelineBarrier2(depInfo);
		profilerAddCommands(1);  // 批 9.5：本函数每次调用恰发 1 条 vkCmdPipelineBarrier2
		for (const auto& plan : barriers)
			layouts[plan.attachment] = plan.newLayout;
	}
	/**
	 * 物化 + 发射本 pass 的**全局内存屏障**（全部条目装进一个 DependencyInfo）。
	 *
	 * 与 `emitBarriers` 同为「计划 → 命令」的物化点，区别 = 没有句柄要解析：四个掩码原样
	 * 搬进 `vk::MemoryBarrier2`（非 image / 非 buffer，执行器不解释资源名）。调用序固定为
	 * `emitBarriers` **之后**（理由 → `RgPassPlan::memoryBarriers` 注释）。
	 * @param barriers 本 pass 的内存屏障计划（空 = 零命令）
	 */
	void emitMemoryBarriers(std::span<const RgMemoryBarrierPlan> barriers) {
		if (barriers.empty()) return;
		std::vector<vk::MemoryBarrier2> materialized;
		materialized.reserve(barriers.size());
		for (const auto& plan : barriers) {
			vk::MemoryBarrier2 barrier{};
			barrier.srcStageMask = plan.srcStage;
			barrier.srcAccessMask = plan.srcAccess;
			barrier.dstStageMask = plan.dstStage;
			barrier.dstAccessMask = plan.dstAccess;
			materialized.push_back(barrier);
		}
		vk::DependencyInfo depInfo;
		depInfo.setMemoryBarriers(materialized);
		cmd.pipelineBarrier2(depInfo);
		profilerAddCommands(1);  // 一次调用恰发 1 条 vkCmdPipelineBarrier2（多条屏障合并在内）
	}
	/**
	 * 物化 + 发射本 pass 的 **buffer 屏障**（全部条目装进一个 DependencyInfo）。
	 *
	 * 与 `emitMemoryBarriers` 同为「计划 → 命令」的物化点，区别 = 每条要按 `plan.buffer`
	 * 向句柄注册表解析 VkBuffer（`materializeBufferBarrier`）。未登记 / 空句柄 = **抛出**，
	 * 不静默跳过：跳过等于这条屏障从未存在，而图计划里明明有它。调用序固定为
	 * `emitBarriers` → `emitMemoryBarriers` → 本函数（理由 → `RgPassPlan::bufferBarriers`）。
	 * @param barriers 本 pass 的 buffer 屏障计划（空 = 零命令）
	 */
	void emitBufferBarriers(std::span<const RgBufferBarrierPlan> barriers) {
		if (barriers.empty()) return;
		std::vector<vk::BufferMemoryBarrier2> materialized;
		materialized.reserve(barriers.size());
		for (const auto& plan : barriers) {
			auto resolved = RGL::materializeBufferBarrier(plan);
			if (!resolved)
				throw std::runtime_error(resolved.error().describe());
			materialized.push_back(*resolved);
		}
		vk::DependencyInfo depInfo;
		depInfo.setBufferMemoryBarriers(materialized);
		cmd.pipelineBarrier2(depInfo);
		profilerAddCommands(1);  // 一次调用恰发 1 条 vkCmdPipelineBarrier2（多条屏障合并在内）
	}
	/**
	 * ⑫ 帧末 present 转换（图派生 plan + **按追踪布局补上真实末次访问**）。
	 *
	 * 🔴 为什么要补：帧内捕获（⑪.5）会把后缓冲推进到 TransferSrcOptimal 并留下一次
	 * **Transfer 读**（回读拷贝），而图派生的 src 只覆盖 pass 里的最后一次写（CAO 写）
	 * ⟹ present 的布局转换与那次回读读之间没有依赖。syncval 实测（2026-10-09）：
	 * `WRITE_AFTER_READ hazard ... layout transition on the VkImage <后缓冲>, which was
	 * previously read by vkCmdCopyImageToBuffer`，Hint 直接点名 srcStageMask 须含 COPY。
	 * 处理方式与 ⑪.6 帧末叠加层同一条惯例（emitFrameEndOverlay 的"src 侧按当前布局精确
	 * 给"）：**并进** src 而不是替换——CAO 写仍是真值，丢了它就换成另一个 hazard。
	 * @param plan 图编译产物 presentTransition（原样不改，本地副本上补）
	 */
	void emitPresentBarrier(const RgBarrierPlan& plan) {
		auto widened = plan;
		if (layouts[widened.attachment] == vk::ImageLayout::eTransferSrcOptimal) {
			widened.srcStage |= vk::PipelineStageFlagBits2::eTransfer;
			widened.srcAccess |= vk::AccessFlagBits2::eTransferRead;
		}
		emitBarriers(std::span<const RgBarrierPlan>{&widened, 1});
	}
};

namespace {

/** 构造并发起一个 pass 的 dynamic rendering（手术 6：自 drawFrame 摘出——color/depth RenderingAttachmentInfo 逐字段构造 + beginRendering，命令参数逐字不变；动态状态/draw 分发留 drawFrame 因需 stateKit/registry 成员）。 */
void beginPassRendering(vk::raii::CommandBuffer& cmd, const SlotResolver& slots,
	const RgPassPlan& pass, vk::Rect2D renderRect) {
	std::vector<vk::RenderingAttachmentInfo> colorInfos;
	colorInfos.reserve(pass.colors.size());
	for (const auto& cp : pass.colors) {
		vk::RenderingAttachmentInfo info{};
		info.imageView = slots.viewForSlot(cp.slot);
		info.imageLayout = cp.layout;
		info.loadOp = cp.loadOp;
		info.storeOp = cp.storeOp;
		info.clearValue = cp.clearValue;
		colorInfos.push_back(info);
	}
	// 背景清深灰色 (0.1)/深度清 1.0 等清除值来自图计划（默认图 = 原 ⑤ 逐位一致，末段 DontCare 省带宽）
	std::optional<vk::RenderingAttachmentInfo> depthInfo;
	if (pass.depth) {
		vk::RenderingAttachmentInfo info{};
		info.imageView = slots.viewForSlot(pass.depth->slot);
		info.imageLayout = pass.depth->layout;
		info.loadOp = pass.depth->loadOp;
		info.storeOp = pass.depth->storeOp;
		info.clearValue = pass.depth->clearValue;
		depthInfo = info;
	}
	vk::RenderingInfo renderingInfo{};
	renderingInfo.renderArea = renderRect;
	renderingInfo.layerCount = 1;
	renderingInfo.setColorAttachments(colorInfos);
	if (depthInfo)
		renderingInfo.setPDepthAttachment(&*depthInfo);
	cmd.beginRendering(renderingInfo);
	profilerAddCommands(1);  // 批 9.5：每 pass 恰 1 条 vkCmdBeginRendering
}

/**
 * blit pass 的整幅缩放拷贝（批次 4 语义；批次 B1 随 drawFrame 越 100 行红线提为文件内函数，
 * 命令流与参数逐条不变，口径同本文件 `beginPassRendering` 的「手术 6」摘出）。
 *
 * 两端布局转换**不在这里**——已由 `pass.barriers` 完成（scene_rt CAO→TransferSrc、
 * swapchain 帧首 Undefined→TransferDst）。
 *
 * @param cmd       录制中的命令缓冲
 * @param srcImage  源（transferRead 侧）
 * @param dstImage  目标（transferWrite 侧）
 * @param srcExtent 源 slot 自己的 extent（批 14.3：renderScale≠1 时两端不再等尺寸）
 * @param dstExtent 目标 slot 自己的 extent
 */
void recordBlitPass(vk::raii::CommandBuffer& cmd, VkImage srcImage, VkImage dstImage,
	vk::Extent2D srcExtent, vk::Extent2D dstExtent) {
	vk::ImageBlit blitRegion{};
	blitRegion.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	blitRegion.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	// 两端尺寸**各取自自己那个 slot**（批 14.3）：renderScale≠1 时源（scene_rt，渲染分辨率）
	// 与目标（后缓冲，窗口分辨率）不再等尺寸，旧的"1:1 同尺寸"假设会把放大静默截成左上角
	// 拷贝。LINEAR + 满幅两端 = 双线性缩放。
	// hpp ArrayWrapper1D 不接受 brace 整体赋值，逐元素填（同旧 DIAG 通路写法）
	blitRegion.srcOffsets[0] = vk::Offset3D{0, 0, 0};
	blitRegion.srcOffsets[1] = vk::Offset3D{asI32(srcExtent.width), asI32(srcExtent.height), 1};
	blitRegion.dstOffsets[0] = vk::Offset3D{0, 0, 0};
	blitRegion.dstOffsets[1] = vk::Offset3D{asI32(dstExtent.width), asI32(dstExtent.height), 1};
	::vkCmdBlitImage(*cmd, srcImage,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dstImage,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
		reinterpret_cast<const VkImageBlit*>(&blitRegion),
		// 🔴 **filter 按两端是否等尺寸选**（去噪第一刀加 rtgi_commit2 时改）：LINEAR 要求源格式
		// 可过滤（VUID-VkCmdBlitImage-filter-00239），而 rgba32_sfloat **不可过滤**（32-bit 浮点
		// 没有 SAMPLED_IMAGE_FILTER_LINEAR 位，VVL 必查）——历史提交这类 blit 全是同尺寸 1:1，
		// NEAREST 在 1:1 下与 LINEAR 逐位同（texel 中心权重 1，无插值），既放过 rgba32f 的
		// commit2，也让 rgba16f 的 taa/rtgi commit 少一个"驱动对 1:1 LINEAR 做别的事"的面。
		// 缩放档（现存唯一消费者 = renderScale≠1 的 scene_rt→swapchain 上屏，两端格式都可过滤）
		// 保持 LINEAR，逐位不变。
		(srcExtent.width == dstExtent.width && srcExtent.height == dstExtent.height)
			? VK_FILTER_NEAREST
			: VK_FILTER_LINEAR);
	profilerAddCommands(1);  // 批 9.5：blit pass 恰 1 条 vkCmdBlitImage
}

}  // namespace

// ===== Phase 11 批 11.2（2026-09-29）：将 drawFrame 录制主流程与其原语从 vkrenderer_impl.cppm 整块搬出到本
// partition（主因：那个文件碰到 500 代码行红线，而本块内容内联、与其余部分无关）。
// 命令录制顺序、每条 vk 调用参数、错误路径逐字不变（逐块搬移，非重写）。

// ④⑥⑥.5⑦ 数据通路固定段（heap barrier + scene staging 拷贝/屏障 + heap/sampler heap
// 绑定，Phase 6 起不入图——非 attachment 状态同步；手术 6：块体提为 recordFixedDataPath
// 私有方法，命令流逐条不变）。旧 color/depth attachment barrier 已由图 passes[0].barriers
// 推导发射、与此处 heap barrier 相互独立、命令流先后对换无语义影响。
// ★M-1b：本函数尾部追加 `prepareMdiShadowRows`（**host 直写**行表进 ring 本帧槽，
// 一条 vkCmd 都不发、fixedCmds 计数不动；位置仍在 pass 循环前 = 图首阴影段的行表先于
// 任何 draw 落位）。门关/回落 = mdiSegments 空 = 首行早退（逐位不变的构造性保证）。
void Renderer::recordFixedDataPath(vk::raii::CommandBuffer& cmd, const FrameDrawList& list,
	uint32_t frameSlot) {
	auto z = zone("drawFrame.dataPath");  // 批 9.5 观测：heap barrier + staging 拷贝 + heap 绑定
	// ⑥ Descriptor heap 同步：描述符此前由 vkWriteResourceDescriptorsEXT 写进
	// CPU mapped 区域（vkresources.cppm），GPU 读取前需要 host write →
	// resource heap read 的内存 barrier。eHost stage 不能在 render pass 内部使用，
	// 故该 barrier 必须放在 beginRendering 之前（见 docs/DESCRIPTOR_HEAP_SPEC.md 坑 8）。
	vk::MemoryBarrier2 heapBarrier{};
	heapBarrier.srcAccessMask = vk::AccessFlagBits2::eHostWrite;
	// 两个 heap 的读访问 flag 相互独立（spec：resource heap 与 sampler heap 各有专属
	// access bit）——只设 eResourceHeapReadEXT 时 sampler 描述符的 host write 未同步到
	// GPU，sampler 描述符读到未初始化内存 → 采样恒 garbage（7e1abce 内修复，当时注释
	// "Phase 3 黑屏根因"；2026-08-28 G 实验：当前启动期 fence/waitIdle 已掩盖该缺位
	// 的影响，spec 层面仍必须保留，见 git:docs/archive/heap_texture_research.md §12）
	// eTransferRead：⑥.5 的 vkCmdCopyBuffer 在 eTransfer 阶段读 host-mapped staging
	// buffer（scene data 源），本 eHost→eAllGraphics barrier 是该读之前唯一的
	// host write → device read 排序点，dstAccess 须覆盖具体读（VVL sync validation）
	heapBarrier.dstAccessMask = vk::AccessFlagBits2::eResourceHeapReadEXT |
		vk::AccessFlagBits2::eSamplerHeapReadEXT | vk::AccessFlagBits2::eTransferRead;
	heapBarrier.srcStageMask = vk::PipelineStageFlagBits2::eHost;
	heapBarrier.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics;
	vk::DependencyInfo heapDepInfo{};
	heapDepInfo.setMemoryBarriers(heapBarrier);
	cmd.pipelineBarrier2(heapDepInfo);
	// 批 9.5 vkcmd.count 口径：本函数固定段 = heap barrier 1 + [scene 写前依赖 barrier +
	// staging 拷贝 + barrier] 3 + heap/sampler heap 绑定 2（改本函数命令流须同步改这里的计数）。
	uint32_t fixedCmds = 1;

	// ⑥.5 scene data staging → device buffer 拷贝（Phase 5 批次 2）+ Transfer 写 →
	// 图形阶段 shader 读 barrier（storage buffer 的写/读即使同 cmd 也须显式依赖，
	// VVL BUFFER_SYNC 检查项）。目标未创建（无模型场景 = SceneDataService::ensure
	// 未被调用）则跳过（无模型实体就没有 scene data；旧内建几何条目不绑它，已删）。
	//
	// 🔴 拷贝**前**先发一条"写前依赖"barrier（syncval 实测 2026-10-09：缺它每帧 2 条
	// WRITE_AFTER_WRITE hazard）。理由：scene data 是**单份跨帧共享**的 device buffer，
	// 而每帧有两个写者（本函数 = 主 CB、GpuCull::recordCullPass = cull CB，同队列），
	// kFramesInFlight=2 下"上一帧的 shader/compute 读"与"上一帧或另一 CB 的 copy 写"
	// 同本帧的 copy 写之间**没有任何依赖**——post-copy 那条 barrier 的 dst 只覆盖 shader
	// 读，覆盖不到下一次 copy 的 TransferWrite（VVL 原话：to prevent this hazard, it must
	// allow TRANSFER_WRITE_BIT accesses at COPY_BIT）。pipeline barrier 的 first scope 含
	// "同队列更早提交"的命令（跨 submission，见 planBarrier 里同一条 spec 论证），故本条
	// 一次补齐 RAW（上一帧读→本帧写）与 WAW（上一份写→本帧写）。
	// src 侧必须含 **Compute**：cull compute 读对象矩阵表 @128（只给 AllGraphics 漏掉它）。
	{
		const auto& sceneBuffer = sceneData->getBuffer();
		if (sceneBuffer.buffer != VK_NULL_HANDLE) {
			vk::BufferMemoryBarrier2 preBarrier{};
			preBarrier.srcStageMask = vk::PipelineStageFlagBits2::eAllGraphics
				| vk::PipelineStageFlagBits2::eComputeShader
				| vk::PipelineStageFlagBits2::eTransfer;
			preBarrier.srcAccessMask = vk::AccessFlagBits2::eShaderRead
				| vk::AccessFlagBits2::eTransferWrite;
			preBarrier.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
			preBarrier.dstAccessMask = vk::AccessFlagBits2::eTransferWrite;
			preBarrier.buffer = sceneBuffer.buffer;
			preBarrier.size = kSceneDataBytes;
			vk::DependencyInfo preDep{};
			preDep.setBufferMemoryBarriers(preBarrier);
			cmd.pipelineBarrier2(preDep);
			++fixedCmds;  // 写前依赖 barrier（与下面的 copy + post barrier 各计 1）
			VkBufferCopy region{0, 0, static_cast<VkDeviceSize>(kSceneDataBytes)};
			::vkCmdCopyBuffer(*cmd, *sceneStaging[frameSlot],
				sceneBuffer.buffer, 1, &region);
			vk::BufferMemoryBarrier2 sceneBarrier{};
			sceneBarrier.srcStageMask = vk::PipelineStageFlagBits2::eTransfer;
			sceneBarrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
			sceneBarrier.dstStageMask = vk::PipelineStageFlagBits2::eAllGraphics;
			sceneBarrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead;
			sceneBarrier.buffer = sceneBuffer.buffer;
			sceneBarrier.size = kSceneDataBytes;
			vk::DependencyInfo sceneDepInfo;
			sceneDepInfo.setBufferMemoryBarriers(sceneBarrier);
			cmd.pipelineBarrier2(sceneDepInfo);
			fixedCmds += 2;  // 批 9.5：vkCmdCopyBuffer + vkCmdPipelineBarrier2
		}
	}

	// ⑥.6 DI 灯 staging → device buffer（门 rtgi.di；门关 = false、零命令）。位置必须在
	// pass 循环之前（DI 的 initial/temporal/spatial 都用它），且**写的是单份 device buffer**
	// ⟹ 老路径的 host 直写会踩上一帧仍在跑的 DI pass，改成帧内拷贝后写入落在本帧 GPU
	// 时间线上（`docs/在飞帧_plan.md` §2.2 第 2 条）。
	if (resources->recordForwardLightCopy(cmd, forwardLightStaging[frameSlot]))
		fixedCmds += 3;  // 前 barrier + copy + 写后 barrier（运行期前向灯 buffer，无图属条目）
	if (resources->recordDiLightCopy(cmd, diLightStaging[frameSlot]))
		fixedCmds += 2;  // 前 barrier + vkCmdCopyBuffer（后 barrier 已归图，P3b-BUF）

	// ⑥.7 D 批：上一帧历史 staging → device buffer（门 velocity.object_motion；门关 = 裸指针
	// nullptr 首行早退、零命令）。同样在 pass 循环之前，prepass 的 binding 60/61 才读得到本帧
	// 写入的上一帧调色板/矩阵。
	if (velocityHistory != nullptr
		&& resources->recordVelocityHistoryCopy(cmd, velocityHistoryStaging[frameSlot]))
		fixedCmds += 3;  // 前 barrier + vkCmdCopyBuffer + 后 barrier

	// ⑦ 把两个 descriptor heap 绑定到命令缓冲（必须在 beginRendering 之前）
	bindDescriptorHeaps(cmd);
	profilerAddCommands(fixedCmds + 2);  // 批 9.5：+2 = bindResourceHeapEXT + bindSamplerHeapEXT
	// ★M-1b 真 MDI 行表落 GPU（host memcpy+flush 进 ring 本帧槽，**不进命令流**，上面计数
	// 不含它；此时 beginFrame 的 fence wait 已完成 = 写本槽不踩在途读）。fail-fast 四道与
	// 理由 → prepareMdiShadowRows 定义；采集期预检（同源对账/容量/轮转）在 render_list:mdi。
	prepareMdiShadowRows(list, frameSlot);
}

// 坑 9（docs/DESCRIPTOR_HEAP_SPEC.md §坑 9）的正主。抽成函数是因为它现在有**第二个**
// 调用者：FSR 的 VK 后端走 `vkCmdBindDescriptorSets`，会把 CB 切进 classic 模式并**作废**
// 这里的绑定（VVL 原话："The command buffer is currently in 'Classic Descriptor' mode
// from previous call to vkCmdBindDescriptorSets which invalidated the previous
// 'Descriptor Heap' mode"）⟹ 每帧 FSR dispatch 之后必须重绑，否则同帧其后的
// vkCmdDrawMeshTasksEXT 全部报「heap was not bound」（实测 10 条）。
void Renderer::bindDescriptorHeaps(vk::raii::CommandBuffer& cmd) const {
	// heapRange.size 用 getHeapSize()（已扣除内部对齐偏移），而非
	// descriptorSize * capacity——原因见 VmaBuffer.cppm。
	// reservedRange = [0, reservedSlots * descriptorSize)：实现保留区域
	//（如 NVIDIA 保留 6048 槽），在此声明为不可用。
	vk::DeviceAddressRangeEXT heapRange{};
	heapRange.address = heapAddress;
	heapRange.size = resources->getDescriptorHeap().getHeapSize();
	cmd.bindResourceHeapEXT(vk::BindHeapInfoEXT(
		heapRange,
		resources->getReservedRangeOffset(),
		resources->getReservedRangeSize()));
	// sampler heap 同法绑定（Phase 3：OpTypeSampler 的 sampler 描述符；每帧无条件，
	// 与 resource heap 一致——未引用时绑定无副作用）
	vk::DeviceAddressRangeEXT samplerHeapRange{};
	samplerHeapRange.address = resources->getSamplerHeap().getGpuAddress();
	samplerHeapRange.size = resources->getSamplerHeap().getHeapSize();
	cmd.bindSamplerHeapEXT(vk::BindHeapInfoEXT(
		samplerHeapRange,
		0,
		resources->getSamplerReservedRangeSize()));
}

// 图外 compute 编舞（FSR / 点光 EVSSM / TLAS refit 与各帧首段）住 vkrenderer_offgraph.cppm
// （批 14.3 文件长度红线；职责边界 = 图内 pass 录制 vs 图外编舞）。IZB 与方向光 EVSSM 自
// 下一批收口第 1/2 刀起是图内节点体，不在此列。

// 图内 draw 执行原语（executePassDraws / drawOne / prepareMdiShadowRows / replayClonedPass /
// executeMeshletOverlay / recordMeshTasksIndirectEXT）已拆至 vk_renderer:draws 分区
//（compute pass 档第一刀：:passrec 实测 497/500 代码行贴线，按「编舞 vs draw 原语」的
// 职责缝拆出；**纯搬移零行为改动**，函数体逐字未动，判据 = 四枚截图锚逐位不变）。

// ⑪.6 帧末扩展段（Phase 10 批 10.1，接口注释见 vkrenderer.cppm emitFrameEndOverlay）：
// 布局推进（含追踪表更新）→ hook。src 侧按当前布局精确给（blit 写 = Transfer/TransferWrite、
// 捕获读 = Transfer/TransferRead）；其余布局兜底全命令同步（仅调试路径付代价）。
void Renderer::emitFrameEndOverlay(vk::raii::CommandBuffer& cmd, VkImage swapchainImage,
	vk::ImageView swapchainView, vk::Extent2D swapchainExtent) {
	auto z = zone("drawFrame.overlay");  // 批 9.5 观测：imgui 帧末段（headless 无 hook ≈ 0）
	if (swapchainExtent.width == 0 || swapchainExtent.height == 0)
		return;
	RgAttachmentSlot uiSwapchainSlot = kRgNoAttachment;
	for (uint32_t s = 0; s < renderGraph.attachments.size(); ++s) {
		if (renderGraph.attachments[s].kind == RgAttachmentKind::swapchain) {
			uiSwapchainSlot = static_cast<RgAttachmentSlot>(s);
			break;
		}
	}
	if (uiSwapchainSlot == kRgNoAttachment)
		return;  // 纯离屏图无 swapchain 附件（headless 图外路径）
	auto& uiLayout = attachmentLayouts[uiSwapchainSlot];
	if (uiLayout != vk::ImageLayout::eColorAttachmentOptimal) {
		vk::PipelineStageFlags2 uiSrcStage = vk::PipelineStageFlagBits2::eAllCommands;
		vk::AccessFlags2 uiSrcAccess = vk::AccessFlagBits2::eMemoryRead
			| vk::AccessFlagBits2::eMemoryWrite;
		if (uiLayout == vk::ImageLayout::eTransferDstOptimal) {
			uiSrcStage = vk::PipelineStageFlagBits2::eTransfer;
			uiSrcAccess = vk::AccessFlagBits2::eTransferWrite;
		} else if (uiLayout == vk::ImageLayout::eTransferSrcOptimal) {
			uiSrcStage = vk::PipelineStageFlagBits2::eTransfer;
			uiSrcAccess = vk::AccessFlagBits2::eTransferRead;
		}
		vk::ImageMemoryBarrier2 toCao = RGL::createImageBarrier(swapchainImage, uiLayout,
			vk::ImageLayout::eColorAttachmentOptimal, vk::ImageAspectFlagBits::eColor,
			uiSrcStage, vk::PipelineStageFlagBits2::eColorAttachmentOutput,
			uiSrcAccess, vk::AccessFlagBits2::eColorAttachmentWrite);
		vk::DependencyInfo uiDep{};
		uiDep.setImageMemoryBarriers(toCao);
		cmd.pipelineBarrier2(uiDep);
		uiLayout = vk::ImageLayout::eColorAttachmentOptimal;
	}
	frameEndHook(cmd, swapchainExtent, swapchainView);
}

// picking 回读录制（Phase 10 批 10.5）：服务未挂 = 零调用（drawFrame 复杂度预算内
// 收拢判空）。布局推进/未装饰图 warn 语义见 PickingService::record。
void Renderer::pickingRecord(vk::raii::CommandBuffer& cmd) {
	auto z = zone("drawFrame.picking");  // 批 9.5 观测：门 = diagnostics.picking（默认关 ≈ 0）
	if (pickingService)
		pickingService->record(cmd, attachmentLayouts);
}

// executePassDraws / executeMeshletOverlay / drawOne / replayClonedPass /
// prepareMdiShadowRows 已拆至 vk_renderer:draws 分区（拆分区理由与"纯搬移零改动"的
// 判据声明 → 该文件头注释块）。

// compute pass 档第一刀：图内 compute 节点的录制（接口契约见 vkrenderer.cppm::recordComputePass）。
// 图只把「位置 + 附件 + 布局转换 + 校验」管到这里；绑 shader object / 填 push / 发 dispatch
// 全在模块的 ComputePassBody::record 里（plan-only 边界的 image 侧形态：barrier 是图本来就
// 发的，dispatch 始终由模块发出）。
void Renderer::recordComputePass(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list, vk::Extent2D sizeExtent, vk::Extent2D renderExtent) const {
	auto* body = computeRegistry.find(pass.state);
	if (body == nullptr)
		throw std::runtime_error(fmt::format(
			"Renderer: compute pass '{}' (state '{}') has no ComputePassBody at record time "
			"(ctor / recompile entry checks should have rejected this graph — if you see this, "
			"an entry was withdrawn behind the graph's back)", pass.name, pass.state));
	// 档位由编译器透传（RgPassPlan::computeDispatch），执行器只读不按字段反推——反推会吞掉
	// 「imageExtent 忘了 sizeFrom」的编译期错误，让旧节点体静默 dispatch 0 组。
	std::array<uint32_t, 3> groups{0u, 0u, 0u};
	switch (pass.computeDispatch) {
	case RgComputeDispatch::imageExtent:
		// 按本帧 extent 现算组数（口径 = computeDispatchGroups，唯一落点不在这里抄）。
		groups = computeDispatchGroups(sizeExtent, pass.computeWorkgroup);
		break;
	case RgComputeDispatch::explicitGroups:
		groups = pass.computeGroups;  // 编译期组数，sizeExtent 只是 renderExtent
		break;
	case RgComputeDispatch::bodyOwned:
		// 图给占位组数；节点体必须声明接手 dispatch，否则帧内显式失败（构造期也已核对同一判据）。
		if (!bodyOwnsDispatchFor(pass, *body))
			throw std::runtime_error(fmt::format(
				"Renderer: compute pass '{}' (state '{}') is bodyOwned but its ComputePassBody "
				"does not override ownsDispatch()==true — graph/body contract mismatch (the body "
				"must own its dispatch and buffer/AS barriers)", pass.name, pass.state));
		break;
	}
	body->setFrameContext(list);  // 每次 record 前注入；引用仅本次 record 有效（默认空不伤旧体）
	body->setFrameSlot(session.currentFrameSlot());  // per-frame 环下标（默认空不伤旧体）
	body->record(cmd, pass, groups, sizeExtent, renderExtent);
}

// graphics pass（下一批收口第 2 刀）：图内自定义图形节点的录制（契约见
// vkrenderer.cppm::recordGraphicsPass）。图只把「位置 + 附件 + 依赖边 + 校验」管到这里；
// beginRendering / 动态状态 / draw / endRendering / 自己的同步全在模块的
// GraphicsPassBody::record 里。StateKit 是执行器的同一份表（节点体不持第二份）。
// 图属 colors/depth 目标由 `buildGraphicsPassTargets` 按同一套 SlotResolver 解析（view/
// layout/load-store/clear/renderRect 全部来自编译图，不自己算尺寸、不猜 view）。
void Renderer::recordGraphicsPass(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
	const FrameDrawList& list, SlotResolver& slots) const {
	auto* body = graphicsRegistry.find(pass.state);
	if (body == nullptr)
		throw std::runtime_error(fmt::format(
			"Renderer: graphics pass '{}' (state '{}') has no GraphicsPassBody at record time "
			"(ctor / recompile entry checks should have rejected this graph — if you see this, "
			"an entry was withdrawn behind the graph's back)", pass.name, pass.state));
	body->setFrameContext(list);  // 引用仅本次 record 有效
	// targets（含 colors 向量）只活本函数栈帧：节点体只能当次 record 读，不许缓存。
	const GraphicsPassTargets targets = buildGraphicsPassTargets(pass,
		slots.renderRectFor(pass),
		[&slots](RgAttachmentSlot slot) { return slots.viewForSlot(slot); });
	body->record(cmd, pass, slots.renderExtent, stateKit, targets);
}

// ⑤ pass 循环（手术 7：块体自 drawFrame 摘出为私有方法，命令录制顺序、每条 vk 调用参数、
// 错误路径**逐字不变**；拆的判据与红线读数 → vkrenderer.cppm::recordPassLoop 声明注释）。
// attachment barrier（布局链推导物化）→ 非渲染分支（blit 整幅拷贝 / compute 节点体，
// 录完 continue）→ beginRendering（逐 pass 附件）→ applyDynamicState(pass.state) → 段内逐
// draw（pass.drawSource）→ endRendering。执行器盲消费——barrier/load/store/布局全部来自
// 编译图，手写布局转换清零。
void Renderer::recordPassLoop(vk::raii::CommandBuffer& cmd,
	const FrameDrawList& list, uint32_t frameSlot, SlotResolver& slots) {
	// P3b：本帧图内存屏障读数清零（紧接本函数之后的 offGraphEndFrame 消费它）。
	graphMemoryBarrierEmissions = 0;
	// 批 9.5：CPU 侧逐 pass zone（GPU 侧 9.2 早有同名时间戳，CPU 侧此前整块无计时）。
	// label 直接复用 pass.name（RgPassPlan.name 是 std::string，活在编译图里 ≥ dump，满足
	// ZoneRecord.name 生命周期要求）→ 热循环零分配零字符串构造，profiler 关时只多一次分支。
	// stats JSON 里按 kind=cpu / kind=gpu 区分同名两侧（Perfetto 也天然分轨）。
	for (uint32_t passIndex = 0; passIndex < static_cast<uint32_t>(renderGraph.passes.size());
			++passIndex) {
		const auto& pass = renderGraph.passes[passIndex];
		auto z = zone(pass.name);
		// 批次 B1：推进到「第 passIndex 个 pass 之前」相位（图外工作按相位对账，
		// 单调递增 ⟹ 挂点被挪到循环内/循环后都会与申报相位对不上）。
		offGraph.advanceTo(offGraph.beforePassPhase(passIndex));
		gpuProfilerBegin(cmd, pass.name);  // Phase 9.2：pass 时间戳（barrier 段计入）
		slots.emitBarriers(pass.barriers);
		// P3b：图计划的内存屏障（当前客户 = AS build → 首个 ray query 读者 pass）。
		// 固定排在图像 barrier 之后、buffer barrier 之前；条数进本帧读数供帧末覆盖判据。
		slots.emitMemoryBarriers(pass.memoryBarriers);
		graphMemoryBarrierEmissions += static_cast<uint32_t>(pass.memoryBarriers.size());
		// P3b-BUF：图计划的 buffer 屏障（当前客户 = DI 灯 buffer 的 copy→首个 storageRead
		// 读者）。固定排在 image / memory barrier 之后、pass 工作之前；句柄按名解析。
		slots.emitBufferBarriers(pass.bufferBarriers);
		pointVisibilityPassPre(cmd, pass);
		fsrTonemapPassPre(cmd, pass, list);  // 批 14.5 FSR（图外 compute，录在 tonemap
		                                     // 之前；门关 = fsr 恒空，本调用零命令）
		// blit pass（批次 4，offscreen 图变体的 composite）：transferRead 源 → transferWrite
		// 目标整幅拷贝；两端布局转换已由 pass.barriers 完成，无绘制、无动态状态。
		if (pass.kind == RgPassKind::blit) {
			recordBlitPass(cmd, slots.imageForSlot(*pass.blitSource),
				slots.imageForSlot(*pass.blitTarget), slots.extentForSlot(*pass.blitSource),
				slots.extentForSlot(*pass.blitTarget));
			gpuProfilerEnd(cmd);  // blit 无渲染段，pass 时间戳就地收口
			continue;
		}
		// compute pass（渲染图 compute pass 档第一刀）：与 blit 同形——barrier 已发射、节点体
		// 录完即 continue；**不调** renderRectFor / beginRendering / applyDynamicState
		//（compute 无图形动态状态）。旧档 dispatch 尺寸来自 sizeFrom 附件自己的 extent；
		// 显式档 / bodyOwned 没有图像源，sizeExtent 回落 renderExtent（执行器不拿它算组数）。
		if (pass.kind == RgPassKind::compute) {
			const auto sizeExtent = pass.computeSizeSource == kRgNoAttachment
			                        ? slots.renderExtent : slots.extentForSlot(pass.computeSizeSource);
			recordComputePass(cmd, pass, list, sizeExtent, slots.renderExtent);
			gpuProfilerEnd(cmd);  // compute 无渲染段，pass 时间戳就地收口
			continue;
		}
		// graphics pass（下一批收口第 2 刀）：与 compute 同形——节点体自己开合 render pass，
		// 执行器只发图 barrier 并注入上下文，录完 continue。
		if (pass.kind == RgPassKind::graphics) {
			recordGraphicsPass(cmd, pass, list, slots);
			gpuProfilerEnd(cmd);
			continue;
		}
		// 本 pass 的渲染区域：普通 pass = 窗口尺寸（逐位不变），写 depthOffscreen（阴影图）
		// 的 pass = 该 RT 自己的 extent，并受 pass.viewport 子矩形约束（图集分块；见 SlotResolver::renderRectFor）
		const auto renderRect = slots.renderRectFor(pass);
		beginPassRendering(cmd, slots, pass, renderRect);
		// 批次 B1：进入「本 pass 体内」相位。分这一档是为了让「sandwich 挂点从 pass 外
		// 漂进 pass 内」可归因——IZB 自己 beginMaskPass、FSR 发 barrier + compute，这些命令
		// 都不能出现在 dynamic rendering 实例里，而只按 pass 分档的话那种漂移完全 invisible。
		offGraph.advanceTo(offGraph.inPassPhase(passIndex));
		// 动态状态在 draw 时采样（spec chapters/shaders.adoc "Setting State"），与
		// bindShadersEXT 先后无约束；段首各 applyDynamicState 一次（Phase 5 语义，
		// 状态对象经 pass.state 名解析（成员表 = StateKit kStateSlots，名字 = pass_vocabulary）；
		// viewport/scissor 尺寸随 passExtent，与上面 beginRendering.renderArea 同源）
		RGL::applyDynamicState(cmd, renderRect,
			stateKit.stateFor(pass.state), stateKit.depthClipDynamicEnabled(),
			static_cast<uint32_t>(pass.colors.size()));
		// draw 三路分发（手术 6：提为 executePassDraws 私有方法——drawLight 全屏 /
		// opaque GPU-culling / 普通段逐 draw）
		executePassDraws(cmd, pass, list, frameSlot);
		cmd.endRendering();
		profilerAddCommands(1);  // 批 9.5：每 pass 恰 1 条 vkCmdEndRendering
		gpuProfilerEnd(cmd);  // Phase 9.2：pass 时间戳收口（render 段完整窗口）
	}
}

std::expected<void, Error> Renderer::drawFrame(const FrameDrawList& list) {
		// ①②③ 帧会话开场（Phase 10 批次 0 手术 4：双 fence wait/reset + acquire 分类 +
		// 命令缓冲 begin 全迁 FrameSession::beginFrame；skipped/recreated = 本帧不渲染）
		// 批 9.5 观测（phase9_plan 点名"drawFrame 内 ~95% CPU 时间无子 zone"）：黑洞各段一律
		// zone 化，命名统一 "drawFrame." 前缀 → **未归因 = drawFrame − Σ 前缀段 − 四个原有
		// 子段（fenceWait/acquire/submit/present）**，可直接从 stats JSON 算出。zone 埋点尽量
		// 落在**被调方法首行**（本函数有 100 代码行红线，逐段加花括号必超）。
		auto start = session.beginFrame();
		if (!start)
			return std::unexpected(start.error());
		if (*start != FrameSession::FrameStart::began)
			return {};
		const uint64_t frame = session.frameNumber();  // DIAG：device lost 帧号定位
		auto& device = vkDevice.getDevice();
		auto& cmd = session.commandBuffer();           // 本帧命令缓冲（录制期）
		const uint32_t frameSlot = session.currentFrameSlot();
		const uint32_t imageIndex = session.imageIndex();
		// B2-4③′（D5 第一刀）**安全点**：围栏后（beginFrame 的 fence wait 已完成）、任何
		// 录制前（gpuProfilerFrameBegin 会录命令）——脏则重编译，相位表随新图重建后再继续
		// （offGraph.beginFrame 因此跑在新表上）。失败只出声不中断：本帧继续用旧图，
		// 脏位保留下帧重试（重编译失败 = 编程错，日志点名后由测试/冒烟收口）。
		// B2-5：pass 级开关的复合事务落在**同一个安全点**、重编译之前——图在这里变，
		// 紧随其后的重编译才吃得到新 desc（≤1 帧延迟）。两者合起来才是"一个安全点"：
		// 分开调就变成两个事务，中间那一帧会拿着「新申报 + 旧图」建相位表。
		applyPassToggles();  // 无在途意图 = 一次 optional 判空（出厂档零成本）
		recompileGraphIfNeeded();  // 失败内部出声（void 返回 = drawFrame 零分支，认知复杂度不转嫁）
		// 批次 B1：图外工作申报面本帧记账清零（相位归 0；位置/覆盖两条判据的现场都从这里起）
		offGraph.beginFrame();
		// 批次 B1b：图外同步发射账清零（应发次数是启动期事实，跨帧保留）
		offGraphSync.beginFrame();

	// Phase 9.2：GPU 时间戳——读回本槽上一轮两段（beginFrame 已等完 fence → 必就绪）+
	// 主段复位记入主 CB 头（cull 段复位在 cull CB，两段不相交）+ gpu.frame 跨度起点
	//（覆盖 staging→capture 全录制段；error return 天残的未闭合区域由该槽下一次
	// frameBegin 复位，不进报告）
	// 批 9.5：本行的 query 读回成本由 zone "drawFrame.gpuStamp" 覆盖（在 gpuProfilerFrameBegin 内）
	gpuProfilerFrameBegin(cmd, frameSlot);
	gpuProfilerBegin(cmd, "gpu.frame");

	// ③.5 scene data 上传（Phase 5 批次 2；手术 5：块体提为 writeSceneStaging 私有方法）
	// 批 9.5：zone "drawFrame.staging" 在 writeSceneStaging 首行
	if (auto r = writeSceneStaging(list, frameSlot); !r)
		return std::unexpected(std::move(r).error());
	// 去噪尾的相机快照是 CPU 侧字段（不进 scene data buffer）：在这里交给服务，pass 循环里的
	// 自研 temporal 节点体在 record 时读。门关时也写（纯 CPU 拷贝，零 GPU 调用）。
	sceneData->setDenoiseCamera(DenoiseCameraSnapshot{
		.viewToClip = list.sceneData.denoiseViewToClip,
		.viewToClipPrev = list.sceneData.denoisePrevViewToClip,
		.worldToView = list.sceneData.denoiseView,
		.worldToViewPrev = list.sceneData.denoiseWorldToViewPrev,
		.jitter = list.sceneData.denoiseJitter,
		.jitterPrev = list.sceneData.denoisePrevJitter,
	});
	// B2：历史 reset 事件的单一来源（taaSystem → FrameDrawList → 这里 → 各消费者）。
	// 同帧、同 pass 循环之前写；门关时也写（纯 CPU 拷贝，零 GPU 调用）。
	sceneData->setHistoryEvents(list.historyEvents);

	// ④c GPU culling 数据通路（Phase 7b 批次 5；手术 3：块体迁 CullDriver::runFrame——
	// cull CB 录制/提交/同步等待/读回/对账 + 三档驱动方式与 fence 时序契约见其类注释）
	// 批 9.5：本段内含一次**无限超时** waitForFences（Phase 9 当年落在未归因段里从未被量过），
	// 其单独 zone = cull.fenceWait，见 cull_driver_impl.cppm::harvest。
	// 债-30 方案 C：判据是 gpuPassRuns() 而非 active()——`cull_replay=cpu`（默认）时本段整体
	// 不执行（连 zone 都不出现，别在 trace 里留一条 0 时间的假段）。
	if (cullDriver.gpuPassRuns()) {
		auto z = zone("drawFrame.cull");
		if (auto r = cullDriver.runFrame(frameSlot, frame, list, sceneStaging[frameSlot],
				session.frameWaitSemaphore(), session.frameWaitValue()); !r)
			return std::unexpected(std::move(r).error());
	}

	// ④⑥⑥.5⑦ 数据通路固定段（heap barrier + scene staging 拷贝/屏障 + heap/sampler heap
	// 绑定，Phase 6 起不入图——非 attachment 状态同步；手术 6：块体提为 recordFixedDataPath
	// 私有方法，命令流逐条不变）
	// 批 9.5：zone "drawFrame.dataPath" 在 recordFixedDataPath 首行
	recordFixedDataPath(cmd, list, frameSlot);
	// 批次 B1：进入「帧首段」相位——帧首图外工作（TLAS refit / FSR；IZB/EVSSM 已在图内）的申报挂点
	// 就在这里（heap 已绑定、scene data 已拷完，且任何 render pass 之外）。
	// S4b-3b：逐簇剔除已纳图（图首 bodyOwned compute pass，节点体在 pass 循环内录 dispatch），
	// 帧首不再有 recordMeshletCullDispatch 调用、也不再 offGraphEnter(kWorkMeshletCull)。
	// 位置契约仍成立：图首 compute pass 在 recordFixedDataPath 之后、geometry pass 之前；
	// buffer barrier 仍由 MeshletCullService 经 OffGraphSync 发（图只发图像 barrier）。
	offGraph.advanceTo(offGraph.prologuePhase());

	// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`，定义在 :offgraph）。与上一条**同相位**，多两条
	// 自己的硬约束：① 必须在 `rtgi_trace`（pass 循环内的 compute pass）之前——它追的就是本帧这次
	// 构建的结果；② 必须在 `recordFixedDataPath` 之后（barrier 的 eHost stage 不能在 pass 内）。
	// 门关 = tlasRefit 恒 nullptr ⟹ 一次指针判空、零新命令（逐位不变的构造性保证）。
	recordTlasUpdate(cmd, list, frameSlot);

	// 11.3-1d IZB 帧首段（dump 收割 + 门控构造/重建；门关 = 一次布尔判断）
	// 批 9.5：图外帧首段各自成 zone（drawFrame.izbPre）
	izbPreFrame();
	fsrPreFrame();  // 批 14.5 FSR（同在此之后、统计之前：懒构造的要进 first_frame 账）
	logFirstFrameMemory();

	// 批 14.3：两个 extent 分叉。renderExtent = 内部渲染网格（几何 / G-buffer / ao / taa /
	// 深度图 / IzbShadow）；swapchainExtent = 后缓冲（写 swapchain 的 pass、imgui 叠加层、
	// 捕获到后缓冲的口径）。renderScale = 1.0 时两者逐像素相等 ⟹ 交付路径逐位不变。
	// 本帧后缓冲句柄与两个 extent 在这里取好（捕获/帧末叠加层/present 都还要用），
	// pass 循环经参数消费（手术 7 随块体一起定形）。
	const auto renderExtent = swapchain->getRenderExtent();
	const auto swapchainExtent = swapchain->getExtent();
	VkImage swapchainImage = swapchain->getImages()[imageIndex];
	VkImageView swapchainView = *swapchain->getImageViews()[imageIndex];
	VkImage depthImage = *resources->getDepthImage();
	VkImageView depthView = *resources->getDepthImageView();

	// offscreen attachment RT（批次 4）：幂等 ensure + generation 漂移重置布局（手术 6：
	// 块体提为 ensureOffscreenAttachments 私有方法）
	// 批 9.5：zone "drawFrame.offscreen" 在 ensureOffscreenAttachments 首行
	std::vector<RtAttachment*> offscreenRt;
	if (auto r = ensureOffscreenAttachments(renderExtent, frame, offscreenRt); !r)
		return std::unexpected(std::move(r).error());

	// slot → VkImage/View 解析 + barrier 物化（手术 6：三个 lambda 改造为文件内 struct；
	// 手术 7 后它**留在 drawFrame**——⑫ 帧末 present barrier 与 pass 循环共用同一个解析器，
	// 布局追踪表是它的成员引用，两处消费同一份追踪状态）
	SlotResolver slots{renderGraph.attachments, swapchainImage, swapchainView, depthImage,
		depthView, swapchainExtent, renderExtent, offscreenRt, attachmentLayouts, cmd};

	// ⑤ pass 循环（执行序 = 图线性序，Phase 6）：块体提为 recordPassLoop 私有方法
	//（手术 7：compute pass 档把 blit/compute 两分支加进循环后，drawFrame 本体顶破
	// 100 代码行 / 认知复杂度 15 两条红线；命令流逐条不变，口径同手术 5/6）。
	recordPassLoop(cmd, list, frameSlot, slots);
	// 批次 B1：帧末覆盖对账（申报了却没录 = 静默旁路；门关了却录了 = 破逐位不变红线）。
	// 放在这里而不是 CB end 之后：四个图外工作的挂点全在 pass 循环之内/之前，此刻门位已定。
	offGraphEndFrame(list);

	// ⑪.5 帧内捕获（Phase 10 批次 0 手术 2：块体迁 FrameCapturer::record——后缓冲/
	// GB 通道两分支的布局追踪推进语义见 frame_capture.cppm 声明注释）。
	// acquire 超时跳帧的 return 在本段之前 = 请求保持 pending 至真正录制的帧。
	// 批 9.5：zone "drawFrame.capture" / "drawFrame.collect" 分别在 FrameCapturer::record /
	// ::collect 首行（collect 内含本帧 fence 等待 = 真截图帧才有的大段）。
	const float captureScale = swapchain->isScRgb() ? kScRgbCaptureScale : 1.0f;
	capturer.record(cmd, swapchainImage, swapchainExtent,
		swapchain->getFormat().format, attachmentLayouts, captureScale);

	// picking 回读（Phase 10 批 10.5）：请求帧录 object_id RT 1-texel → staging
	//（布局推进/未装饰图 warn/nullptr 早退语义见方法体与 picking.cppm）
	pickingRecord(cmd);  // 批 9.5：zone "drawFrame.picking" 在 pickingRecord 首行

	// ⑪.6 帧末扩展段（Phase 10 批 10.1：imgui 调试面板；**空 hook = 零调用零 barrier，
	// 正常路径逐位不变**）。布局推进与 hook 调用体见 emitFrameEndOverlay。
	if (frameEndHook)
		emitFrameEndOverlay(cmd, swapchainImage, swapchainView, swapchainExtent);  // zone 在其首行

	// ⑫ swapchain → PresentSrcKHR（图 presentTransition——src 阶段/访问由最后
	// usage 推导：直渲 = CAO 写、blit 上屏 = Transfer 写，等价旧手工分支；
	// 无 swapchain 写入的离屏图 = nullopt 跳过）。帧内捕获读过后缓冲时由
	// SlotResolver::emitPresentBarrier 补上那次 Transfer 读（理由写在那儿）。
	{
		auto z = zone("drawFrame.cmdEnd");  // 批 9.5：present barrier + gpu.frame 收口 + CB end
		// surface-less：没有真实交换链图像，ePresentSrcKHR 对自建 VkImage 非法，跳过这次转换
		// （下一帧首写仍走 oldLayoutDiscard=undefined，布局追踪不受影响）。
		if (renderGraph.presentTransition && !swapchain->isSurfaceLess())
			slots.emitPresentBarrier(*renderGraph.presentTransition);

		gpuProfilerEnd(cmd);  // Phase 9.2：gpu.frame 收口（终点 eAllCommands = 全命令完成）

		// 录制完毕
		cmd.end();
	}

	// ⑬ 提交（手术 4：块体迁 FrameSession::submit——waitStage = 图派生 swapchain
	// 首用阶段；DEVICE_LOST → Error 退出帧循环，其余失败留观测）
	// 批 9.5：CPU 成本由原有 zone "submit" 覆盖（在 FrameSession::submit 首行）
	if (auto r = session.submit(renderGraph.swapchainWaitStage); !r)
		return std::unexpected(std::move(r).error());

	// 帧内捕获收口（手术 2：块体迁 FrameCapturer::collect——等本帧 fence、搬 mapped
	// 字节进结果；fence 不 reset（下帧 ① 照常），停顿只在请求帧，正常帧零影响）
	capturer.collect(device, session.currentInFlightFence());

	// picking 收口（批 10.5）：等本帧 fence 读回 raw id（+1 还原在 PickingService 内）
	if (pickingService)
		pickingService->collect(device, session.currentInFlightFence());

	// ⑭⑮ 上屏 + 帧 slot 推进（手术 4：块体迁 FrameSession::present/advance——
	// present fence 追踪、out-of-date 重建、noPresent 跳 present 语义全保留）
	// 批 9.5：CPU 成本由原有 zone "present" 覆盖（在 FrameSession::present 首行）
	if (auto r = session.present(); !r)
		return std::unexpected(std::move(r).error());
	session.advance();

	profilerFlushFrameCounters();  // 批 9.5：draw.count / vkcmd.count 落账（关 = 静默丢）

	return {};
}

}  // namespace RGL
