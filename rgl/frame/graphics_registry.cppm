module;
#include <fmt/format.h>
export module graphics_registry;

import rlstd;
import rlvk;
import render_graph;
import frame_draw_list;  // setFrameContext 的逐帧上下文（rlframe → rlscene 单向，无环）
import state_kit;       // 动态状态表（节点体自己开 render pass，状态值由执行器同一份表提供）

// graphics 节点注册表（下一批渲染图收口第 2 刀；与 compute_registry 同形）。
//
// ## 为什么这是一条缝（判据 = 职责边界，不是文件余量）
//
// `RgPassKind::graphics` 把 pass 切成两半：**图**拥有位置、附件、依赖边与校验；
// **模块**拥有整段图形录制（beginRendering、动态状态、draw、endRendering、模块自己的
// 同步）。本模块是后一半的登记处——它不认识任何具体 pass（IZB mask 的 ShaderRegistry
// 条目、StateKit 动态状态全在归属模块里），只承载「名字 → 一段可录制的东西」这条映射。
//
// ## 为什么与 ComputeRegistry 分成两个注册表
//
// 条目类型不同轴：compute 条目录的是一段 dispatch（无 render pass、无动态状态），
// graphics 条目录的是一整段渲染（自带 begin/endRendering 与动态状态）。合成一张表只会
// 让执行器的两个分支都要先按 kind 过滤一遍，还会允许「把图形录制注册成 compute 条目」
// 这种编译期本可避免的错。两张表各自薄到能被无设备单测直接吃（fake body 断言
// add/find/重名拒绝）。
//
// ## 分层归属：rlframe
//
// 它 import render_graph（rlscene）与 rlvk（rlgfx），依赖只向下；消费者 = vk_renderer
// （rlframe）与 main 的装配层。本模块自身**零设备调用**，注册表本体纯数据。

namespace RGL {

/**
 * 一个**图属颜色附件**交给节点体的解析结果（执行器填，节点体读）。
 *
 * 字段与 `RgAttachmentPlan` 一一对应，只多了执行器解析出的 view：图拥有 slot/layout/
 * load-store/clear，执行器拥有「slot → 本帧真实句柄」这一步。
 */
export struct GraphicsColorTarget {
	vk::ImageView view;  ///< 已解析的图像视图（解析失败 = 执行器 throw，绝不给空句柄）
	vk::ImageLayout layout = vk::ImageLayout::eUndefined;  ///< 本 pass 内的布局（barrier 之后）
	vk::AttachmentLoadOp loadOp = vk::AttachmentLoadOp::eDontCare;  ///< beginRendering 的 load 语义
	vk::AttachmentStoreOp storeOp = vk::AttachmentStoreOp::eStore;  ///< store 语义
	vk::ClearColorValue clear{};  ///< loadOp=eClear 时的清除值（图计划的 color 分量）
};

/**
 * 一个**图属深度附件**交给节点体的解析结果。
 * 只在 `RgPassPlan::depth` 有值时填（graphics pass 声明了 depthWrite 的图属深度附件）。
 */
export struct GraphicsDepthTarget {
	vk::ImageView view;  ///< 已解析的图像视图（解析失败 = 执行器 throw）
	vk::ImageLayout layout = vk::ImageLayout::eUndefined;  ///< 本 pass 内的布局（barrier 之后）
	vk::AttachmentLoadOp loadOp = vk::AttachmentLoadOp::eDontCare;  ///< load 语义
	vk::AttachmentStoreOp storeOp = vk::AttachmentStoreOp::eStore;  ///< store 语义
	vk::ClearDepthStencilValue clear{};  ///< loadOp=eClear 时的深度/模板清除值
};

/**
 * 一条 graphics pass 的全部图属渲染目标（执行器解析后交给 `GraphicsPassBody::record`）。
 *
 * 🔴 **生命周期 = 本次 `record` 调用**（与 `setFrameContext` 的注入同口径）：只能在当次
 * record 里读，不许存指针/引用/副本到下一 pass 或下一帧。`colors` 是拥有型向量而不是 span：
 * 本结构按值从 `buildGraphicsPassTargets` 返回，span 会指向已析构的局部存储；节点体消费它
 * 时只读。
 */
export struct GraphicsPassTargets {
	/// 顺序 = `RgPassPlan::colors` 顺序 = color attachment index。
	std::vector<GraphicsColorTarget> colors;
	/// 仅当 pass 有 depth 条目时填（graph-owned depth）；节点体自持深度时为空。
	std::optional<GraphicsDepthTarget> depth;
	/// 本 pass 渲染区域（执行器 `SlotResolver::renderRectFor` 的同一结果，不是自己算的）。
	vk::Rect2D renderRect{};
};

/**
 * slot → 已解析图像 view 的回调（执行器传 `SlotResolver::viewForSlot` 的适配 lambda；
 * 无设备测试传假表）。返回空 view = 该 slot 不可解析，由 buildGraphicsPassTargets 抛。
 */
export using GraphicsViewLookup = std::function<vk::ImageView(RgAttachmentSlot)>;

/**
 * 纯映射：`RgPassPlan` 的 beginRendering 条目 → `GraphicsPassTargets`。
 *
 * 执行器与无设备单测共用本函数（执行器传 `SlotResolver::viewForSlot`，测试传假表），
 * 别在测试里另写一份映射。
 *
 * 🔴 空 view = 该 slot 不是本 pass 可解析的图像（buffer/AS/externalImage 档，或槽表错位）：
 * **当场 throw** 点名 pass 与 slot，不静默给空句柄（空 view 进 beginRendering = VVL 或崩）。
 *
 * @param pass       编译 pass 计划（colors/depth 顺序即 color index）
 * @param renderRect 本 pass 渲染区域（与普通 pass 同一套解析结果）
 * @param viewFor    slot → 已解析 view 的回调
 * @return 目标集合；生命周期 = 调用方持有它的那条语句（只在本次 record 期间有效）
 */
export [[nodiscard]] GraphicsPassTargets buildGraphicsPassTargets(const RgPassPlan& pass,
	vk::Rect2D renderRect, const GraphicsViewLookup& viewFor) {
	GraphicsPassTargets targets;
	targets.renderRect = renderRect;
	targets.colors.reserve(pass.colors.size());
	for (const auto& cp : pass.colors) {
		const vk::ImageView view = viewFor(cp.slot);
		if (!view)
			throw std::runtime_error(fmt::format(
				"GraphicsPassTargets: pass '{}' color attachment slot {} has no resolved image "
				"view (buffer / AS / external image slots never reach a graphics color target)",
				pass.name, cp.slot));
		targets.colors.push_back(GraphicsColorTarget{.view = view, .layout = cp.layout,
			.loadOp = cp.loadOp, .storeOp = cp.storeOp, .clear = cp.clearValue.color});
	}
	if (pass.depth) {
		const vk::ImageView view = viewFor(pass.depth->slot);
		if (!view)
			throw std::runtime_error(fmt::format(
				"GraphicsPassTargets: pass '{}' depth attachment slot {} has no resolved image "
				"view (module-owned external images cannot be handed to the node body)",
				pass.name, pass.depth->slot));
		targets.depth = GraphicsDepthTarget{.view = view, .layout = pass.depth->layout,
			.loadOp = pass.depth->loadOp, .storeOp = pass.depth->storeOp,
			.clear = pass.depth->clearValue.depthStencil};
	}
	return targets;
}

/**
 * graphics pass 的**节点体**（模块实现并注册；执行器在 pass 循环的 graphics 分支调用）。
 *
 * 实现方契约：`record` 内自己录 beginRendering / 动态状态 / draw / endRendering，并只发
 * **自己的**同步（图属附件的 barrier 仍由图的 `RgPassPlan::barriers` 发）。图对 graphics
 * pass 的产物 = 位置 + 依赖边 + 校验；节点体对命令流负责。
 */
export class GraphicsPassBody {
public:
	/** 虚析构：节点体经 `std::unique_ptr<GraphicsPassBody>` 持有，删除器必须经基类正确析构。 */
	virtual ~GraphicsPassBody() = default;
	/**
	 * 注入本帧绘制上下文：执行器在**每次** `record` 之前调用（IZB mask 重放要 shadow0 段）。
	 * 默认空实现。🔴 引用只在本次 `record` 期间有效：允许保存指针/引用当帧用，**不许**留到下一帧。
	 * @param list 本帧绘制列表（执行器持有，生命周期盖住本次 `record`）
	 */
	virtual void setFrameContext(const FrameDrawList&) {}
	/**
	 * 录制一次完整的图形段（pass 循环内、barrier 之后；本函数负责 render pass 的开合）。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（name/state/inputs/outputs 只读；实现方按 name/state 归因）
	 * @param renderExtent 本帧渲染网格（viewport/renderArea 的基准；resize 后每帧变，不许缓存）
	 * @param stateKit     执行器的动态状态表（state 名 → RenderState；节点体不持有它，
	 *                     避免出现第二份与执行器不同步的状态值）
	 * @param targets      图属渲染目标（colors/depth/renderRect 已由执行器解析；空 = 本 pass
	 *                     没有图属目标）。🔴 只在本次 record 期间有效，不许缓存（同 setFrameContext）
	 */
	virtual void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		vk::Extent2D renderExtent, const StateKit& stateKit,
		const GraphicsPassTargets& targets) = 0;
};

/**
 * 一条登记：state 名 → 节点体所有权。
 * @see GraphicsRegistry
 */
export struct GraphicsEntry {
	std::string name;                        ///< = pass.state 名（pass_vocabulary::kGraphicsPassStates）
	std::unique_ptr<GraphicsPassBody> body;   ///< 节点体所有权在注册表（随注册表析构）
};

/**
 * graphics 条注册表：装配期（main / 归属模块构造处）登记，执行器构造期与录制期只读。
 *
 * 与 ComputeRegistry 同款纪律：进程级、装配线程写、无锁——写在启动期装配阶段，
 * Renderer 构造后不再变。
 */
export class GraphicsRegistry {
public:
	/**
	 * 登记一条 graphics 节点体。
	 * 🔴 重名 = **装配错，当场抛**（不是覆盖、不是忽略）：两个模块抢同一个 state 名，
	 * 后注册者静默顶掉前者 = 「图里有 pass、录的却是别人的活」。
	 * @param body 节点体所有权（nullptr = 装配错，抛）
	 * @param name state 名（须 ∈ pass_vocabulary::kGraphicsPassStates；本表**不查**词表
	 *             ——词表判在执行器校验与构造期缺条目核对，这里再查一遍就是第三个判定点）
	 */
	void add(std::unique_ptr<GraphicsPassBody> body, std::string name) {
		if (body == nullptr)
			throw std::invalid_argument(
				fmt::format("GraphicsRegistry: entry '{}' has a null body", name));
		if (contains(name))
			throw std::invalid_argument(fmt::format(
				"GraphicsRegistry: duplicate graphics entry '{}' (two modules claiming one "
				"state name — the second add is rejected, ownership stays with the first)",
				name));
		entries.push_back(GraphicsEntry{.name = std::move(name), .body = std::move(body)});
	}
	/**
	 * 按 state 名取节点体。
	 * @param name state 名
	 * @return 命中 = body 指针；未登记 = nullptr（执行器构造期把它当错：图里有 graphics
	 *         pass 而表里无条目 = throw 点名 state）
	 */
	[[nodiscard]] GraphicsPassBody* find(std::string_view name) const {
		for (const auto& e : entries)
			if (e.name == name)
				return e.body.get();
		return nullptr;
	}
	/**
	 * 名字是否已登记。
	 * @param name state 名
	 * @return true = 在册
	 */
	[[nodiscard]] bool contains(std::string_view name) const { return find(name) != nullptr; }

private:
	std::vector<GraphicsEntry> entries;
};

}  // namespace RGL
