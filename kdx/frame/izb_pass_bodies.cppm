module;
#include <fmt/format.h>
export module izb_pass_bodies;

/**
 * izb_pass_bodies —— IZB 两个图内节点体（下一批渲染图收口第 2 刀，kdxframe）。
 *
 * ## 缝 = 录制所有权的那一半
 * 图拥有两条 pass 的位置（都在 deferred light 之前、create 在 mask 之前）、附件
 * （`izb_head` / `izb_nodes` / `izb_mask` buffer 档）与逻辑依赖边（depth→create、
 * head/nodes→mask、mask→light）。本模块拥有两段录制：
 *  - `IzbCreateBody`（compute，bodyOwned）：create/prime dispatch + dump 拷贝 + mask 清零；
 *  - `IzbMaskBody`（graphics）：零附件 `beginRendering(G×G)` + `izb_mask` 动态状态 +
 *    shadow0 段逐 draw 重放。
 * 两段里模块自己的 buffer barrier 仍经 `OffGraphSync` 的边名发（图对 buffer 只排序校验、
 * 不物化 barrier）；深度图的布局链自本刀起归图（create pass 声明 sampleRead 输入）。
 *
 * ## 生命周期
 * `IzbShadow` 归 `IzbService`（节点体持服务引用，每次 record 经服务现取 ⟹ resize 重建后
 * 自动看到新对象，无悬空/UAF）。`ShaderRegistry` / `StateKit` 由 Renderer 侧持有并活过
 * 录制期；`FrameDrawList` 每帧由执行器注入，引用只在本次 record 有效。
 */

import kdxstd;
import kdxvk;
import render_graph;
import compute_registry;   // ComputePassBody
import graphics_registry;  // GraphicsPassBody
import izb_service;        // IzbService（对象生命周期与图附件注册）
import izb_shadow;         // IzbShadow / IzbFrameInput
import frame_draw_list;    // FrameDrawList / segmentSpan / ShadowDrawArgs
import scene_data;         // SceneData 成员访问（skyInvViewProj / shadowViewProj）
import scene_context;      // shadowDrawSource（段名单一来源）
import shader;             // RenderState（StateKit::stateFor 的返回类型）
import shader_registry;    // izbMaskEntryFor / entry
import state_kit;          // applyDynamicState / StateKit
import kdxlogger;           // warn-once 出声
import profiler;           // profilerAddDraws（与图外路径同口径的 draw 计数）
import pass_vocabulary;    // kIzbMaskState

namespace Knodax {

/**
 * `izb_create` compute pass 的节点体（bodyOwned）。
 *
 * 录 create/prime 两段 dispatch 与模块自己的 buffer barrier；深度布局由图的
 * `RgPassPlan::barriers` 在进入本节点体之前发完（本类不再碰深度图布局）。
 */
export class IzbCreateBody final : public ComputePassBody {
public:
	/** @param service IZB 数据层生命周期（extent 漂移重建对它透明） */
	explicit IzbCreateBody(IzbService& service) : service(service) {}

	/** 本节点体自己 dispatch（bodyOwned 契约）。 */
	bool ownsDispatch() const override { return true; }

	/** 保存本帧绘制列表（矩阵输入在 record 时取）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/**
	 * 录 create/prime 段（dispatch 组数由 IzbShadow 按 extent 决定，图传占位）。
	 * @param cmd 本帧命令缓冲（录制期）
	 * @param pass 编译 pass 计划（归因用）
	 * @param groups bodyOwned 占位（不使用）
	 * @param sizeExtent 未使用（dispatch 尺寸不来自图像附件）
	 * @param renderExtent 未使用（IzbShadow 自己的 extent 是真相源）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		(void)renderExtent;
		if (frameList == nullptr)
			throw std::runtime_error("izb_create: 节点体被录但执行器没有注入帧上下文");
		auto& izb = service.requireShadow();
		izb.recordCreateSegment(cmd,
			IzbFrameInput{frameList->sceneData.skyInvViewProj,
				frameList->sceneData.shadowViewProj[0]},
			service.dumpDue());
	}

private:
	IzbService& service;                 ///< 生命周期所有者（不拥有）
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
};

/**
 * `izb_mask` graphics pass 的节点体：零附件渲染 + shadow0 段重放。
 *
 * 与图的分工：图给位置（create 之后、light 之前）与 head/nodes 读边、mask 写边；
 * 本类自己开合 render pass、设动态状态（保守光栅只在 pass 内开关）、重放 draw。
 * 早退语义保持原样（段空 = 不录 pass，mask 已由 create 段清零 = 无遮挡）。
 */
export class IzbMaskBody final : public GraphicsPassBody {
public:
	/**
	 * @param service  IZB 数据层生命周期
	 * @param registry 管线表（按源 draw 的 vertex slot 反查 izb_mask 条目）
	 */
	IzbMaskBody(IzbService& service, ShaderRegistry& registry)
		: service(service), registry(registry) {}

	/** 保存本帧绘制列表（shadow0 段在 record 时取）。 */
	void setFrameContext(const FrameDrawList& list) override { frameList = &list; }

	/**
	 * 录制零附件 mask pass 并重放 shadow0 段。
	 * @param cmd 本帧命令缓冲（heap 已绑定）
	 * @param pass 编译 pass 计划（归因用；动态状态名取 pass.state）
	 * @param renderExtent 本帧渲染网格（未使用：mask 的 renderArea 是光空间 G×G）
	 * @param stateKit 执行器的动态状态表
	 * @param targets 图属渲染目标（本 pass 零附件声明 = 空；节点体自持 render pass）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		vk::Extent2D renderExtent, const StateKit& stateKit,
		const GraphicsPassTargets& targets) override {
		(void)pass;
		(void)renderExtent;
		(void)targets;
		if (frameList == nullptr)
			throw std::runtime_error("izb_mask: 节点体被录但执行器没有注入帧上下文");
		const auto seg = segmentSpan(shadowDrawSource(0), *frameList);
		if (seg.empty()) {
			// 债-32：mask 的每帧清零已在 create 段发生，所以这里早退不会让 light.frag
			// 读到未初始化显存（mask 此刻恒为全 0 = 「无遮挡」）。组合本身无意义由
			// gate_lint 启动期 error 喊（判据 = `izb.on × mode == "none"`）。
			if (!segmentWarned) {
				segmentWarned = true;
				if (auto* lg = KDXLogger::getInstance())
					lg->warn("izb: shadow0 段为空（shadow.mode = \"none\" 或无投影体）→ 本帧 mask 无内容 = 无遮挡");
			}
			return;
		}
		auto& izb = service.requireShadow();
		const uint32_t gridDim = izb.getGridDim();
		izb.beginMaskPass(cmd);
		const vk::Rect2D gridRect{{0, 0}, {gridDim, gridDim}};
		const RenderState& state = stateKit.stateFor(kIzbMaskState);
		Knodax::applyDynamicState(cmd, gridRect, state, stateKit.depthClipDynamicEnabled(), 0);
		// 保守光栅（EDS3 动态位）：**只在 mask pass 内 set、出 pass 立即复原 DISABLED**
		// ——不在 applyDynamicState 里给所有 pass 写（RADV 显式 DISABLED ≠ 从不 set，
		// 会污染 shadow 光栅红线，2026-10-02 复盘）；能力缺失 = 永不 set = 逐位不变
		const bool conservative = stateKit.conservativeDynamicEnabled() && state.conservative;
		if (conservative)
			cmd.setConservativeRasterizationModeEXT(
				vk::ConservativeRasterizationModeEXT::eOverestimate);
		uint32_t maskDraws = 0;  // 批 9.5：本段 draw 数（循环外一次性入账）
		for (const auto& call : seg)
			if (replayOneDraw(cmd, call, gridDim))
				++maskDraws;
			else
				warnClusterOnce(call);
		profilerAddDraws(maskDraws);
		// OVERESTIMATE 复原必须在 mask pass 内（动态态命令不可出 renderpass）
		if (conservative)
			cmd.setConservativeRasterizationModeEXT(
				vk::ConservativeRasterizationModeEXT::eDisabled);
		izb.endMaskPass(cmd);
	}

private:
	/**
	 * 重放单条 draw（旧形态唯一正确解）：push 前 8B 原样 = `ShadowDrawArgs`，追加 4B
	 * gridDim；管线按源条目的 `slotVertex` 换成 izb_mask 形态；task 数沿用源 draw 的
	 * `groupCount`。MASK cutout 在 mask pass 里会退化成实心（条目拿不到 baseColor 贴图）
	 * ——不是本刀引入的结构性缺陷（docs/shadow_routes_plan.md §7）。
	 * @return true = 画了一条；false = 非旧形态（12B 簇 draw）或 mask 条目未建（门关）
	 */
	bool replayOneDraw(vk::raii::CommandBuffer& cmd, const DrawCall& call,
		uint32_t gridDim) {
		if (call.pushData.size() < sizeof(ShadowDrawArgs))
			return false;  // 契约破裂防御（同 replayClonedPass 的越界跳策略）
		if (call.pushData.size() != sizeof(ShadowDrawArgs))
			return false;  // 12B 簇 draw：调用方出声
		const auto maskIdx =
			registry.izbMaskEntryFor(registry.entry(call.pipeline).bindings.slotVertex);
		if (!maskIdx)
			return false;  // 门关（条目未建）
		const auto& entry = registry.entry(*maskIdx);
		std::array<std::byte, 12> push{};
		std::ranges::copy_n(call.pushData.begin(), 8, push.begin());
		*reinterpret_cast<uint32_t*>(push.data() + 8) = gridDim;
		cmd.pushDataEXT(vk::PushDataInfoEXT(entry.pushDataSet,
			vk::HostAddressRangeConstEXT(push.data(), push.size())));
		entry.pipeline.bindShaders(cmd);
		cmd.drawMeshTasksEXT(call.groupCount, 1, 1);
		return true;
	}

	/**
	 * 12B 簇 draw 的 warn-once：本重放只认旧形态，喂进去 = 用错的 group 数重放错的几何
	 * （画面可能只表现为「IZB 遮得少了」= 静默），故跳过并出声一次。
	 */
	void warnClusterOnce(const DrawCall& call) {
		if (clusterWarned || call.pushData.empty()
		    || call.pushData.size() == sizeof(ShadowDrawArgs))
			return;
		clusterWarned = true;
		if (auto* lg = KDXLogger::getInstance())
			lg->warn("izb: shadow0 段含簇 draw（12B push）——IZB mask 重放只覆盖旧形态，"
				"这些投影体不进 mask（非静默：本条只打一次）");
	}

	IzbService& service;      ///< 生命周期所有者（不拥有）
	ShaderRegistry& registry;  ///< 管线表（条目按 vertex slot 反查）
	const FrameDrawList* frameList = nullptr;  ///< 仅本次 record 有效
	bool segmentWarned = false;  ///< shadow0 段空 warn-once
	bool clusterWarned = false;  ///< 簇 draw 跳过 warn-once
};

}  // namespace Knodax
