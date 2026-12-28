module;
#include <glm/glm.hpp>
export module izb_shadow;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import VmaRaii;
import offgraph_sync;  // 批次 B1b：同步发射账（buffer barrier 由边表物化）
import pass_vocabulary;  // 图可见的附件名（单一真相源在 kdxbase，目录也吃它）

namespace Knodax {

/**
 * IZB 每帧输入（批 11.3-1d；调用点从 FrameDrawList 取：skyInvViewProj + shadowViewProj[0]）。
 *
 * 光空间 = cascade-0 阴影 viewProj（正交 → 窗口 z 天然线性；与 CSM 光向同源，
 * 深度比较是仿射不变的 → 不需要 near/far，v1 语义见 git:docs/archive/hfts_izb_plan.md §4.1-1d）。
 */
export struct IzbFrameInput {
	glm::mat4 invViewProj{1.0f};  ///< scene data @64（clip→world）
	glm::mat4 lightViewProj{1.0f}; ///< shadowViewProj[cascade0]（world→光 ndc）
};

// ── B2-4③′ IZB 迁入渲染图：附件名 + 尺寸/写上界公式（**唯一真相源**）──────────────
// 图侧（kdxframe 的 registerIzbGraphAttachments / IzbService 重注册 + 对账）与模块侧
// （构造期分 buffer）**必须吃同一组公式**——抄两份就是两个真相源，extent 漂移时必漂其一
// （本仓「看起来已接线」的经典形态）。注册动作住 kdxframe 而不是本模块的理由：注册表在
// render_graph（kdxscene），kdxgfx 逆向 import 立刻链接失败（分层闸门）。

// 附件名（head = G² uint NONE 哨兵、nodes = W·H × 16B 链节点、mask = ⌈W·H/32⌉ word 位图）
// 的唯一真相源在 `pass_vocabulary`（kdxbase：特性目录在 kdxscene，不能 import 本模块）。
// 这里原样再导出，尺寸公式与既有消费者继续按 izb_shadow 的接口读。
export using Knodax::kIzbHeadAttachment;
export using Knodax::kIzbNodesAttachment;
export using Knodax::kIzbMaskAttachment;

/** head 字节数 = G² × 4B（与 buffer 分配同源；grid-of-lists 的 head 表）。 */
export constexpr vk::DeviceSize izbHeadBytes(uint32_t gridDim) {
	return static_cast<vk::DeviceSize>(gridDim) * gridDim * 4;
}

/** nodes 字节数 = W·H × 16B（u, v, lightDepth, next）。 */
export constexpr vk::DeviceSize izbNodesBytes(vk::Extent2D extent) {
	return static_cast<vk::DeviceSize>(extent.width) * extent.height * 16;
}

/** mask 字节数 = ⌈W·H/32⌉ word（1 bit/像素；FillBuffer 要求 4B 对齐天然满足）。 */
export constexpr vk::DeviceSize izbMaskBytes(vk::Extent2D extent) {
	const vk::DeviceSize pixels = static_cast<vk::DeviceSize>(extent.width) * extent.height;
	return (pixels + 31) / 32 * 4;
}

/**
 * head 的 dispatch 写上界 = 全表（create 的 atomic 目标恒 < G²，shader 守卫
 * `cell < gridDim²`；FillBuffer 清表也恰是全表）。
 */
export constexpr vk::DeviceSize izbHeadWriteBound(uint32_t gridDim) {
	return izbHeadBytes(gridDim);
}

/**
 * nodes 的 dispatch 写上界 = 全表（create 逐像素一线程，守卫 `p >= pixelW*pixelH`
 * 早退 ⟹ 写入下界 ≤ W·H 项 × 16B）。
 */
export constexpr vk::DeviceSize izbNodesWriteBound(vk::Extent2D extent) {
	return izbNodesBytes(extent);
}

/** mask 的写上界 = 全表（1 bit/像素，最多每个像素一位）。 */
export constexpr vk::DeviceSize izbMaskWriteBound(vk::Extent2D extent) {
	return izbMaskBytes(extent);
}

/**
 * FTIZB 硬阴影的 IZB 数据层（批 11.3-1d；git:docs/archive/hfts_izb_plan.md）。
 *
 * 下一批收口第 2 刀起**图内**：create/prime 是 `izb_create` compute pass 的节点体、
 * mask 重放是 `izb_mask` graphics pass 的节点体（位置/附件/逻辑边归图，录制与自己的
 * barrier 归本模块）。深度图（与 SSAO 共用 depthSampleSlot）由**图**转布局（create pass
 * 声明 sampleRead 输入）→ 光空间 grid-of-lists（head/nodes，「地址即像素 ID」布局 =
 * tests/test_izb_create.cppm 护栏同款）+ early-Z priming + 光空间保守光栅 mask。
 *
 * 生命周期 = `IzbService`（kdxframe）持有本对象；门开且图里真有 izb pass 时构造，
 * **门关 = 本对象根本不被构造**（逐位旁路红线：零分配零命令）。extent 漂移 =
 * 服务 waitIdle 后整体重建（旧对象销毁、新对象被节点体经服务重新取到，无悬空）。
 *
 * 描述符铁纪律（2026-10-01 用户拍板）：全部走 Resources 全量 descriptor heap
 * 用户槽（Runtime 段），老式 DescriptorPool 禁入（docs/DESCRIPTOR_HEAP_SPEC.md）。
 */
export class IzbShadow {
public:
	/**
	 * @param vkDevice 设备（shader object / barrier / fill 用 getDevice()）
	 * @param resources descriptor heap + depthSampleSlot（SSAO 同款深度采样描述符共享）
	 * @param extent 像素分辨率（深度图尺寸；resize 由调用方重建本对象）
	 * @param gridDim 光空间网格边长 G（shadow.lua 的 izb.grid）
	 * @param sync 图外同步发射账（批次 B1b：13 条 buffer barrier 的参数由 `offgraph_sync`
	 *        的 usage 词表物化，本模块只写边名 + buffer 句柄，不写 stage/access 字面量）
	 */
	IzbShadow(Knodax::DeviceContext& vkDevice, Knodax::Resources& resources,
		vk::Extent2D extent, uint32_t gridDim, OffGraphSync& sync);

	/**
	 * create/prime 段（`izb_create` compute pass 的节点体录它）：
	 * FillBuffer 清 head → create dispatch → 链 barrier → prime dispatch
	 * →（可选 dump 拷贝）→ **FillBuffer 清 mask（每帧无条件，债-32）**。
	 *
	 * 深度图的布局链**不在这里**：create pass 在图里声明 `depth` sampleRead 输入，
	 * 转换与还原由图的布局链负责（本模块不再发 sandwich，也不再需要 layoutDrift 断言）。
	 *
	 * mask 清零住这里是**刻意的**：本段是每帧在 mask pass 之前的固定入口，而 mask pass
	 * （`beginMaskPass`）会被整段跳过（shadow0 段为空）——清零跟着 pass 走 = 消费侧
	 * （light.frag 的 `izbShadowFactor`，它只看 izb flag）读到未初始化显存。
	 * @param cmd 本帧命令缓冲（heap 已绑定）
	 * @param input 本帧矩阵（见 IzbFrameInput）
	 * @param dumpHead true = 本帧 head/nodes/mask→staging 拷贝（下一帧 drainReadback 打日志）
	 */
	void recordCreateSegment(vk::raii::CommandBuffer& cmd, const IzbFrameInput& input,
		bool dumpHead);

	/** 上一帧 dump 的收割（帧首调用；fence 已过、映射可读）：无 pending 零开销。 */
	void drainReadback();

	/** mask 位图导出 PPM（批 11.3-1e 判据工具，dump 帧写 izb_mask.ppm；白=未遮
	 *  黑=遮——与 RPC 截图目检对位）。 */
	static void dumpMaskPpm(const uint32_t* words, uint32_t w, uint32_t h);

	/**
	 * 构造期钉死的像素分辨率（深度图尺寸 = swapchain extent；漂移由调用方重建）。
	 * @return 本实例的 extent
	 */
	[[nodiscard]] vk::Extent2D getExtent() const { return extent; }
	/** 光空间网格边长 G（mask pass viewport 同源）。 @return gridDim */
	[[nodiscard]] uint32_t getGridDim() const { return gridDim; }
	/** 光空间网格像素数 G²（beginRendering renderArea 用）。 @return G×G */
	[[nodiscard]] vk::Extent2D getGridExtent() const { return {gridDim, gridDim}; }

	/**
	 * mask pass 录制体（1d 后半；`izb_mask` graphics pass 的节点体：create/prime 之后
	 * begin，applyDynamicState + 重放 shadow0 段 draws，然后 end）。
	 * begin = head/nodes 的 compute→frag 读 barrier + beginRendering（**零附件**、
	 * renderArea = G×G）；end = endRendering + mask 写→读 barrier（light.frag 消费）。
	 * head/nodes/mask 的 buffer barrier 仍由本模块经 OffGraphSync 发：图只对 buffer 边做
	 * 逻辑排序与校验，不物化 barrier（plan-only 红线）。
	 * ⚠ mask 的每帧清零**不在本函数**（债-32）——本 pass 会被调用点整段跳过，
	 * 清零跟着 pass 走就等于「跳过 pass = 跳过清零 = shader 读未初始化显存」。
	 * @param cmd 命令缓冲（heap 已绑定）
	 */
	void beginMaskPass(vk::raii::CommandBuffer& cmd);
	/** mask pass 收尾（beginMaskPass 的配平 endRendering）。 */
	void endMaskPass(vk::raii::CommandBuffer& cmd);

private:
	/**
	 * 光空间数据两个 compute dispatch 的录制体（recordFrame 拆分；heap 已绑定前提）：
	 * create = 深度→IZB 链插入；prime = early-Z 每 cell 最大深度。
	 */
	void recordCreateDispatch(vk::raii::CommandBuffer& cmd, const IzbFrameInput& input);
	/** early-Z priming dispatch（语义护栏 = tests/test_izb_create.cppm 判据⑤）。 */
	void recordPrimeDispatch(vk::raii::CommandBuffer& cmd);
	/** head+nodes → staging[parity]（dump 帧专用；含 compute→transfer→host barrier 对）。 */
	void recordDumpCopy(vk::raii::CommandBuffer& cmd);

	Knodax::DeviceContext* deviceCtx = nullptr;
	Knodax::Resources* resources = nullptr;
	/// 图外同步发射账（批次 B1b；Renderer 持有，生命周期覆盖本模块）
	OffGraphSync& sync;
	vk::Extent2D extent{};
	uint32_t gridDim = 0;

	Knodax::VmaBuffer headBuffer;    ///< G² uint（NONE 哨兵；每帧 FillBuffer 清）
	Knodax::VmaBuffer nodesBuffer;   ///< W·H × 16B (u, v, lightDepth, next)
	Knodax::VmaBuffer primedBuffer;  ///< G² float
	Knodax::VmaBuffer maskBuffer;    ///< ⌈W·H/32⌉ word 位图（1 bit/像素 = 被遮；每帧由 recordFrame 清 0、mask pass 写）
	Knodax::VmaBuffer staging[2];    ///< head 回读 ring（host-visible mapped）
	void* stagingMapped[2] = {nullptr, nullptr};
	bool dumpPending[2] = {false, false};
	uint32_t parity = 0;

	uint32_t headSlot = 0;
	uint32_t nodesSlot = 0;
	uint32_t primedSlot = 0;
	uint32_t maskSlot = 0;
	uint32_t depthSlot = 0;

	// raii 无默认构造（工程红线），optional 承载「构造期分步初始化」
	std::optional<vk::raii::ShaderEXT> createShader;
	std::optional<vk::raii::ShaderEXT> primeShader;
};

}  // namespace Knodax
