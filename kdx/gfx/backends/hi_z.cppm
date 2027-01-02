module;
export module hi_z;

import kdxstd;
import kdxvk;
import vk_device;
import vk_resources;
import render_target_cache;  // 金字塔托管：RT 缓存规格入口（多 mip + 多描述符）
import offgraph_sync;        // 级间链边的发射账（barrier 由边表物化，本模块不写 mask）
import hi_z_math;            // kHiZMipLevels（金字塔固定 mip 层数，单一来源）

namespace Knodax {

/**
 * 共享 Hi-Z 深度金字塔的数据层（批 1D；docs/ssgi_gtao_plan.md 阶段 1 §4.2）。
 *
 * 金字塔是图内 `hi_z` compute 节点（plan = `planHiZ`，body = `HiZBody`）：主深度 D32
 * → rg32_sfloat 多 mip 图（每 texel = (minDepth, maxDepth) 区间）mip0 初始化 → 7 级
 * NPOT 保守降采样链。图拥有附件规格（多 mip / usage / 描述符链）、布局追踪、depth→compute
 * 与 compute→消费者的 barrier；本模块只拥有 compute shader object、push、dispatch 与
 * **mip 级间链边**（`hi_z_chain`）。
 *
 * 金字塔资源形态（RT 缓存托管，本模块**不持有任何 GPU 资源**）：图 / 视图 / 描述符 /
 * heap 槽全在 RenderTargetCache 侧；构造期由节点体把共享工厂的图附件声明经
 * `graph_rt_spec::rtSpecFor` 转成 `RtAttachmentSpec` 传入，本模块按同一份规格 ensure
 * （启动期首建，拿到逐 mip storage 槽与全 mip sampled 槽），**不再自拼规格、不做一次性
 * Undefined→General 布局转移**（布局链由图的 barrier 计划产生）。
 *
 * 生命周期 = 装配层 `registerHiZBody` 在终图有 `hi_z` pass 时构造；**门关 = 本对象根本
 * 不被构造**（逐位旁路红线）⟹ 金字塔（渲染分辨率 × 8 mip rg32_sfloat）只在门开时存在。
 */
export class HiZBuilder {
   public:
	/**
	 * @param vkDevice      设备层
	 * @param resources     descriptor heap（描述符尺寸 / compute 访问日志）
	 * @param rtCache       offscreen RT 缓存——**金字塔的持有者**（按传入规格 ensure，
	 *        拿到图句柄与逐 mip storage / 全 mip sampled 槽号；生命周期由 main 持有）
	 * @param depthSlot     主深度图采样 heap 槽（`Resources::ensureDepthSampleSlot`，只读复用）
	 * @param hiZSpec       图附件共享工厂 → `graph_rt_spec::rtSpecFor` 的唯一转换结果
	 *        （mip 数 / usage / 描述符链都来自它；本模块不自拼第二份规格）
	 * @param sync          图外同步发射账（构造期申报应发次数 = kHiZMipLevels−1）
	 * @param initialExtent 首建金字塔 extent（= 装配时渲染网格；后续 resize 由执行器退役重建）
	 * @param attachmentName RT 缓存 key / 图附件名（由能 import render_graph 的节点体传入
	 *        `kHiZName` 单一来源；kdxgfx 不能 import kdxscene，故不在此另写一份字面量）
	 */
	HiZBuilder(DeviceContext& vkDevice, Resources& resources, RenderTargetCache& rtCache,
		uint32_t depthSlot, const RtAttachmentSpec& hiZSpec, OffGraphSync& sync,
		vk::Extent2D initialExtent, std::string_view attachmentName);

	/**
	 * 录一次金字塔（`hi_z` compute 节点体内）：
	 * mip0 初始化 dispatch（depth → (min,max) 恒等区间）→ 逐级 NPOT 保守降采样（每级前发
	 * 级间边 `hi_z_chain`，compute→compute）。主深度→read 与金字塔 General→消费者的
	 * barrier/布局转换由渲染图的 pass barriers 在节点体前后发出，本模块不发跨 pass 边。
	 * 🔴 级间边的 stage/access **不在本模块写**——由 `offgraph_sync` 的 usage 词表物化。
	 * @param cmd          本帧命令缓冲（heap 已绑定）
	 * @param renderExtent 本帧渲染网格（= 主深度/mip0 尺寸；resize 后逐帧变化，不缓存启动值）
	 */
	void recordFrame(vk::raii::CommandBuffer& cmd, vk::Extent2D renderExtent);

	/** 金字塔全 mip sampled 槽（消费者采样 binding 用；布局由图的 pass barrier 转 SRO）。 */
	[[nodiscard]] uint32_t getSampleSlot() const { return sampleSlot; }
	/** 金字塔级数（含 mip0）。 */
	[[nodiscard]] uint32_t getMipLevels() const { return kHiZMipLevels; }

   private:
	/// 图外同步发射账（装配层持有，生命周期覆盖本模块）
	OffGraphSync& sync;
	/// 前 kHiZMipLevels 项 per-mip storage 槽（index = mip level）
	std::array<uint32_t, kHiZMipLevels> mipSlots{};
	/// 末项全 mip sampled 槽
	uint32_t sampleSlot = 0;
	/// 两个 push 布局（HiZInitPush / HiZDownPush）不进本接口 unit（反射生成物只被 impl import）。
	std::optional<vk::raii::ShaderEXT> initShader;
	std::vector<vk::raii::ShaderEXT> downShaders;  // index = level−1（level 1..kHiZMipLevels−1）
};

}  // namespace Knodax
