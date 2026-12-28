export module evssm_moments_body;

/**
 * evssm_moments_body —— 方向光 EVSSM 矩链的**图内 compute 节点体**（下一批渲染图收口第 1 刀，kdxframe）。
 *
 * ## 缝 = dispatch 所有权的那一半
 * 图拥有 pass 位置（deferred light 之前）、`evssm_moments` 图属多 mip RT 附件规格与逻辑
 * 依赖边（shadow_map sampleRead 入 / evssm_moments storageImageWrite 出 / light 采样读），
 * 并产布局链/barrier；本节点体拥有矩链的 shader object、push、dispatch 与 **mip 级间链**
 * （`EvssmShadow::recordFrame` 经 `OffGraphSync` 的 `evssm_moments_chain` 边名发）。
 *
 * 矩图（RGBA16F × kEvssmMipLevels mip）由 RT 缓存托管；图附件声明来自共享工厂
 * `evssmMomentsAttachmentDesc`，本节点体用 `compiledAttachmentFromDesc` + `rtSpecFor`
 * （预发 sampled 槽）转成启动期 ensure 规格交给 `EvssmShadow`（构造期首建拿到逐 mip storage
 * 槽与 sampled 槽）。模块不自拼第二份规格、不做一次性 layout 转移。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；`EvssmShadow` 由本节点体持有
 * （`std::unique_ptr`，构造期建）。它引用的 DeviceContext / Resources / RenderTargetCache /
 * OffGraphSync 都由装配层保证活过录制期（OffGraphSync 与注册表同在 `assembleBackEnd`
 * 的作用域里；析构期本对象不再触碰它们）。
 *
 * ## 为什么可以在构造期就建 EvssmShadow
 * 旧路径在 `Renderer::evssmPreFrame` 首帧懒构造（waitIdle + RT ensure）。现在节点体只在
 * 「图里真的有 `evssm_moments` compute pass」时登记（`assembleBackEnd` 的图事实判据），
 * 门关 = 没有节点体 = 零分配零命令（逐位红线不变）；门开时构造发生在帧循环之前，
 * 设备空闲，不需要 waitIdle。运行期切到 evssm 由 `requiresResidency`（evssmModule）挡住，
 * 不存在"pass 热插进来而节点体没有"的形态。
 */

import kdxstd;
import kdxvk;
import render_graph;          // RgPassPlan
import compute_registry;      // ComputePassBody
import evssm_shadow;          // 矩链数据层（本节点体持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources
import render_target_cache;   // RenderTargetCache / RtAttachmentSpec
import graph_rt_spec;         // rtSpecFor（图附件 → RT 缓存规格的唯一转换器）
import offgraph_sync;         // OffGraphSync（发射账）

namespace Knodax {

namespace {

/** 共享工厂 → 编译附件视图 → rtSpecFor（预发 sampled 槽）→ EvssmShadow 构造期 ensure。 */
std::unique_ptr<EvssmShadow> makeEvssmShadow(DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, OffGraphSync& sync, uint32_t cols, float exponent,
	uint32_t shadowMapSlot, uint32_t momentsSampleSlot) {
	const RgAttachmentDesc desc = evssmMomentsAttachmentDesc();
	const RgCompiledAttachment compiled = compiledAttachmentFromDesc(desc);
	const RtAttachmentSpec spec = rtSpecFor(compiled, momentsSampleSlot);
	return std::make_unique<EvssmShadow>(device, resources, rtCache, desc.extent[0], cols,
		exponent, shadowMapSlot, momentsSampleSlot, spec, sync);
}

}  // namespace

/**
 * `evssm_moments` compute pass 的节点体（bodyOwned）。
 */
export class EvssmMomentsBody final : public ComputePassBody {
public:
	/**
	 * @param device  设备层
	 * @param resources descriptor heap / 矩图采样槽
	 * @param rtCache 矩图托管者（EvssmShadow 构造期按图规格 ensure）
	 * @param sync    图外同步发射账（EvssmShadow 构造期申报级间应发次数、每帧发射）
	 * @param cols    级联分块列数
	 * @param exponent EVSM 指数 c
	 * @param shadowMapSlot 阴影图集采样堆槽
	 * @param momentsSampleSlot 矩图全 mip 采样堆槽（light binding 15 预发号）
	 */
	EvssmMomentsBody(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		OffGraphSync& sync, uint32_t cols, float exponent, uint32_t shadowMapSlot,
		uint32_t momentsSampleSlot)
		: moments(makeEvssmShadow(device, resources, rtCache, sync, cols, exponent,
			  shadowMapSlot, momentsSampleSlot)) {}

	/** 本节点体自己 dispatch（bodyOwned 契约；执行器传的 groups 是占位，不消费）。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 录一次矩链（moments dispatch + 逐级 downsample + 级间链同步边；跨 pass 布局/同步归图）。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（本节点体不用它改图，只作归因）
	 * @param groups       bodyOwned 占位 {0,0,0}（不使用）
	 * @param sizeExtent   未使用（bodyOwned 的 dispatch 尺寸不来自图像附件）
	 * @param renderExtent 未使用（矩链尺寸来自模块规格）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		(void)renderExtent;
		moments->recordFrame(cmd);
	}

	/** 矩链数据层（诊断 / 测试读槽号；所有权在本节点体）。 */
	[[nodiscard]] const EvssmShadow& evssm() const { return *moments; }

private:
	std::unique_ptr<EvssmShadow> moments;  ///< 矩图数据层（构造期建，门开才有本节点体）
};

}  // namespace Knodax
