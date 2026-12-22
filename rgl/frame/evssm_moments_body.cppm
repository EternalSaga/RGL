export module evssm_moments_body;

/**
 * evssm_moments_body —— 方向光 EVSSM 矩链的**图内 compute 节点体**（下一批渲染图收口第 1 刀，rlframe）。
 *
 * ## 缝 = dispatch 所有权的那一半
 * 图拥有 pass 位置（deferred light 之前）、`evssm_moments` 外部图像附件与逻辑依赖边
 * （shadow_map sampleRead 入 / evssm_moments storageImageWrite 出）；本节点体拥有矩链的
 * shader object、push、dispatch 与**模块自己的同步**（`EvssmShadow::recordFrame` 经
 * `OffGraphSync` 的边名发）。
 *
 * 🔴 图对 `RgAttachmentKind::externalImage` 是 plan-only：不分配、不转布局、不发 barrier。
 * 矩图（RGBA16F × 8 mip、全程 GENERAL）与它的描述符归 `EvssmShadow`（RT 缓存托管）；
 * 本节点体只持构造期拿到的引用与槽号，不拥有 RT。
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

import rlstd;
import rlvk;
import render_graph;          // RgPassPlan
import compute_registry;      // ComputePassBody
import evssm_shadow;          // 矩链数据层（本节点体持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources
import render_target_cache;   // RenderTargetCache
import offgraph_sync;         // OffGraphSync（发射账）

namespace RGL {

/**
 * `evssm_moments` compute pass 的节点体（bodyOwned）。
 */
export class EvssmMomentsBody final : public ComputePassBody {
public:
	/**
	 * @param device  设备层
	 * @param resources descriptor heap / 矩图采样槽
	 * @param rtCache 矩图托管者（EvssmShadow 构造期按规格 ensure）
	 * @param sync    图外同步发射账（EvssmShadow 构造期申报级间应发次数、每帧发射）
	 * @param mapSize 阴影图集整幅边长
	 * @param cols    级联分块列数
	 * @param mipLevels 矩链级数（含 mip0）
	 * @param exponent EVSM 指数 c
	 * @param shadowMapSlot 阴影图集采样堆槽
	 * @param momentsSampleSlot 矩图全 mip 采样堆槽（light binding 15 预发号）
	 */
	EvssmMomentsBody(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		OffGraphSync& sync, uint32_t mapSize, uint32_t cols, uint32_t mipLevels, float exponent,
		uint32_t shadowMapSlot, uint32_t momentsSampleSlot)
		: moments(std::make_unique<EvssmShadow>(device, resources, rtCache, mapSize, cols,
			  mipLevels, exponent, shadowMapSlot, momentsSampleSlot, sync)) {}

	/** 本节点体自己 dispatch（bodyOwned 契约；执行器传的 groups 是占位，不消费）。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 录一次矩链（moments dispatch + 逐级 downsample + 模块自己的三条同步边）。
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

}  // namespace RGL
