module;
export module point_evssm_bodies;

/**
 * point_evssm_bodies —— 点光 EVSSM 的两枚图内节点体（下一批渲染图收口第 3 刀，kdxframe）。
 *
 * ## 缝 = 录制所有权的那一半
 * 图拥有两条 pass 的位置（`point_evssm_face` 在 `point_evssm_moments` 之前、两者都在
 * `point_shadow` 之前）、两枚图属 RT 附件（`point_evssm_depth` depthOffscreen /
 * `point_evssm_moments` 多 mip offscreen）与逻辑依赖边（depth→moments、moments→point_shadow），
 * 并产布局链/barrier 与 face 的 depth beginRendering 条目。本模块拥有两段录制：
 *  - `PointEvssmFaceBody`（graphics）：用 `GraphicsPassTargets::depth` 开一个整幅渲染实例 +
 *    逐 tile 动态态 + face 管线重放；
 *  - `PointEvssmMomentsBody`（compute，bodyOwned）：矩派生 + 逐级降采样 + mip 级间链边。
 *
 * ## 生命周期
 * 两个节点体共享同一个 `PointEvssmShadow`（`std::shared_ptr`）。构造发生在装配期
 * `registerPointEvssmPasses`，判据 = **终图里真有这两条 pass**（门关/rt 档 = 不构造，零分配
 * 零命令）。对象随最后一个节点体析构（注册表先于设备/资源/RT 缓存/同步账销毁，见
 * RenderBackEnd 的成员声明序）。`ShaderRegistry` / `StateKit` / `FrameDrawList` 的生命周期
 * 与 IZB mask 节点体同一条：注册表活过录制期、绘制列表只在本次 record 有效。
 */

import kdxstd;
import kdxvk;
import render_graph;         // RgPassPlan
import compute_registry;     // ComputePassBody
import graphics_registry;    // GraphicsPassBody
import point_evssm_shadow;   // PointEvssmShadow（两枚节点体共享）
import frame_draw_list;      // FrameDrawList
import shader_registry;      // face 重放的管线映射（构造期引用）
import state_kit;            // GraphicsPassBody::record 的动态状态表

namespace Knodax {

/**
 * `point_evssm_face` graphics pass 的节点体：写点光立方体面深度图集。
 *
 * 图给位置与 `point_evssm_depth` 的深度产出边：布局转换、barrier 与 depth beginRendering
 * 条目由图书产，执行器把解析好的 `targets.depth` 交进来；本类核验目标后交给数据层开合整幅
 * 渲染实例、逐 tile 设动态态、重放 face 段 draw。
 * 早退语义保持原样（无选中灯 = 零命令，矩链随后也不跑）。
 */
export class PointEvssmFaceBody final : public GraphicsPassBody {
public:
	/**
	 * @param shadow   两个节点体共享的数据层
	 * @param registry 管线表（face 克隆映射）
	 */
	PointEvssmFaceBody(std::shared_ptr<PointEvssmShadow> shadow, ShaderRegistry& registry)
		: shadow(std::move(shadow)), registry(registry) {}

	/** 保存本帧绘制列表（face 段在 record 时取）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/**
	 * 录制 face 深度图集（用图解析的 depth target 开一个整幅渲染实例 + 逐面 tile）。
	 * @param cmd 本帧命令缓冲（heap 已绑定）
	 * @param pass 编译 pass 计划（归因用；动态状态名由模块自己取）
	 * @param renderExtent 未使用（tile 网格来自图集布局）
	 * @param stateKit 执行器的动态状态表
	 * @param targets 图属渲染目标（必须含已解析的 depth：view + DepthStencilAttachmentOptimal）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		vk::Extent2D renderExtent, const StateKit& stateKit,
		const GraphicsPassTargets& targets) override {
		(void)pass;
		(void)renderExtent;
		if (frameList == nullptr)
			throw std::runtime_error(
				"point_evssm_face: 节点体被录但执行器没有注入帧上下文");
		if (!targets.depth)
			throw std::runtime_error(
				"point_evssm_face: graph 没有解析出 depth attachment（point_evssm_depth 必须由"
				"图声明 depthWrite 并产 beginRendering depth 条目）");
		const GraphicsDepthTarget& depth = *targets.depth;
		if (!depth.view)
			throw std::runtime_error(
				"point_evssm_face: 图解析的 depth attachment view 为空（执行器/图契约漂移）");
		if (depth.layout != vk::ImageLayout::eDepthStencilAttachmentOptimal)
			throw std::runtime_error(
				"point_evssm_face: 图解析的 depth layout 不是 DepthStencilAttachmentOptimal"
				"（图 barrier 与 depthWrite 角色不同源）");
		shadow->recordFaceTiles(cmd, *frameList, registry, stateKit, depth);
	}

private:
	std::shared_ptr<PointEvssmShadow> shadow;  ///< 与矩链节点体共享的数据层
	ShaderRegistry& registry;                 ///< 管线表（face 克隆映射）
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
};

/**
 * `point_evssm_moments` compute pass 的节点体（bodyOwned）：从深度图集派生矩并逐级降采样。
 *
 * 图给位置（face 之后、point_shadow 之前）与附件读写边/布局链；本类录 dispatch 与 mip
 * 级间 barrier（scene data copy→compute ⓪ 仍在数据层）。无选中灯 = 零命令（与 face 半边
 * 同一条输入事实）。
 */
export class PointEvssmMomentsBody final : public ComputePassBody {
public:
	/** @param shadow 两个节点体共享的数据层 */
	explicit PointEvssmMomentsBody(std::shared_ptr<PointEvssmShadow> shadow)
		: shadow(std::move(shadow)) {}

	/** 本节点体自己 dispatch（bodyOwned 契约）。 */
	bool ownsDispatch() const override { return true; }

	/** 保存本帧绘制列表（无选中灯时整段不录）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/**
	 * 录一次矩链（mip0 派生 + 逐级降采样 + 模块同步边）。
	 * @param cmd 本帧命令缓冲
	 * @param pass 编译 pass 计划（归因用）
	 * @param groups bodyOwned 占位（不使用）
	 * @param sizeExtent 未使用（dispatch 尺寸来自图集布局）
	 * @param renderExtent 未使用
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		(void)renderExtent;
		if (frameList == nullptr)
			throw std::runtime_error(
				"point_evssm_moments: 节点体被录但执行器没有注入帧上下文");
		shadow->recordMomentsChain(cmd, *frameList);
	}

private:
	std::shared_ptr<PointEvssmShadow> shadow;  ///< 与 face 节点体共享的数据层
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
};

}  // namespace Knodax
