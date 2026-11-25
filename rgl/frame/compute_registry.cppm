module;
#include <fmt/format.h>
export module compute_registry;

import rlstd;
import rlvk;
import render_graph;

// compute 条注册表（渲染图 compute pass 档第一刀；设计出处 = docs/rtgi_realtime_plan.md §3.2
// 第 7 条 + docs/compute_调研.md §6 D1 定案第 2 条「节点体仍由模块录」）。
//
// ## 为什么这是一条缝（拆的判据 = 职责边界，不是文件余量）
//
// 图与模块的分工在 compute 这一档是：**图**负责节点的位置（pass 循环内的槽位）、附件、
// 布局转换与校验；**模块**负责节点体（绑 shader object、填 push、发 dispatch）。本模块是
// 后者那一半的**登记处**——它不认识任何具体 pass（rtgi_trace 的 shader/描述符全在归属
// 模块里），只承载「名字 → 一段可录制的东西」这条映射。
//
// ## 为什么不并进 ShaderRegistry
//
// `shader_registry.cppm` 已 861 行（接口）+ 525 行（实现）+ 两个分区，且它的条目类型是
// 图形 `RenderPipeline`（shader object + 烘焙 binding mapping + push constant 元数据 +
// frag 输出签名……一整套 dynamic rendering 附件语义）。compute 条与它**共用的只有"按名查
// 条目"这一句话**，条目生命周期与消费路径都不同轴（compute 无管线对象、无克隆表、无热重载
// spec）。并进去 = 让 861 行的文件再长出第三种条目形态；独立成表后它可以薄到能被无设备
// 单测直接吃（fake body 断言 add/find/重名拒绝）。
//
// ## plan-only 红线在这张表上的形态
//
// `ComputePassBody::record` 只被允许**录自己的 dispatch 与其私有同步**；图属附件的布局转换
// 由图的 barrier 计划发（`RgPassPlan::barriers`），表不重复发、也不"代发"。模块真实发了
// 什么由 body 自己知道（`layoutDrift` 那类对账的独立性前提，docs/compute_调研.md §5.2）。
//
// ## 分层归属：rlframe
//
// 它 import render_graph（rlscene）与 rlvk（rlgfx），依赖只向下；消费者 = vk_renderer
// （rlframe）与将来的 rtgi 模块（rlframe/rlgfx 侧装配）。本模块自身**零设备调用**——
// `record` 的入参是调用方给的命令缓冲引用，注册表本体纯数据，所以无设备单测可测。

namespace RGL {

/**
 * compute pass 的**节点体**（模块实现并注册；执行器在 pass 循环的 compute 分支调用）。
 *
 * 实现方契约：`record` 内只准绑自己的 shader object / push / 描述符并发 dispatch；
 * `groups` 是执行器算好的逐轴组数（旧档按 `RgPassPlan::computeSizeSource` 的 extent 与
 * `computeWorkgroup`，口径 = `computeDispatchGroups`；S4b-2 显式档直接取
 * `RgPassPlan::computeGroups`），实现方**不要**再算一遍。
 */
export class ComputePassBody {
public:
	/** 虚析构：节点体经 `std::unique_ptr<ComputePassBody>` 持有，删除器必须经基类正确析构。 */
	virtual ~ComputePassBody() = default;
	/**
	 * 录制一次 dispatch（pass 循环内、任何 render pass 之外；图属附件的 barrier 已在此之前发射）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（name/state/barriers 只读；实现方按 name/state 归因日志）
	 * @param groups  逐轴 dispatch 组数 {x, y, z}（执行器现算，见类头契约）
	 * @param sizeExtent   旧档 = dispatch 尺寸来源附件**本帧**的 extent（= 执行器算 groups
	 *                     的那一份；窗口 resize 后每帧都会变，节点体**不许**缓存启动期的尺寸）。
	 *                     S4b-2 显式档 = renderExtent，**不是** dispatch 来源；节点体在该档
	 *                     不得拿它算组数（组数已由执行器从 compile-time groups 给出）。
	 * @param renderExtent 本帧渲染网格（全分辨率；半→全纹素换算/uv 归一化的基准，同样逐帧变）
	 */
	virtual void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) = 0;
};

/**
 * 一条登记：state 名 → 节点体所有权。
 * @see ComputeRegistry
 */
export struct ComputeEntry {
	std::string name;                       ///< = pass.state 名（pass_vocabulary::kComputePassStates）
	std::unique_ptr<ComputePassBody> body;  ///< 节点体所有权在注册表（随注册表析构）
};

/**
 * compute 条注册表：装配期（main / 归属模块构造处）登记，执行器构造期与录制期只读。
 *
 * 与 buffer 附件注册表（`render_graph_buffers`）同款纪律：进程级、装配线程写、无锁——
 * 写在启动期装配阶段，Renderer 构造后不再变（下一刀若做运行期插拔再按 D5 的脏驱动补）。
 */
export class ComputeRegistry {
public:
	/**
	 * 登记一条 compute 节点体。
	 * 🔴 重名 = **装配错，当场抛**（不是覆盖、不是忽略）：两个模块抢同一个 state 名，
	 * 后注册者静默顶掉前者 = 「图里有 pass、录的却是别人的活」，那是本项目反复登记的
	 * 「看起来已接线」形态。buffer 附件注册表的同名替换是**尺寸漂移的正常路径**（契约④），
	 * 语义不同轴，别照抄那边的宽松。
	 * @param body 节点体所有权（nullptr = 装配错，抛）
	 * @param name state 名（须 ∈ pass_vocabulary::kComputePassStates；本表**不查**词表——
	 *             词表判在 validateRenderGraphForExecutor（图侧）与构造期缺条目核对（表侧），
	 *             这里再查一遍就是第三个判定点）
	 */
	void add(std::unique_ptr<ComputePassBody> body, std::string name) {
		if (body == nullptr)
			throw std::invalid_argument(
				fmt::format("ComputeRegistry: entry '{}' has a null body", name));
		if (contains(name))
			throw std::invalid_argument(fmt::format(
				"ComputeRegistry: duplicate compute entry '{}' (two modules claiming one "
				"state name — the second add is rejected, ownership stays with the first)",
				name));
		entries.push_back(ComputeEntry{.name = std::move(name), .body = std::move(body)});
	}
	/**
	 * 按 state 名取节点体。
	 * @param name state 名
	 * @return 命中 = body 指针；未登记 = nullptr（调用方决定是错还是问句——执行器构造期
	 *         把它当错：图里有 compute pass 而表里无条目 = throw 点名 state）
	 */
	[[nodiscard]] ComputePassBody* find(std::string_view name) const {
		for (const auto& e : entries)
			if (e.name == name)
				return e.body.get();
		return nullptr;
	}
	/**
	 * 名字是否已登记（构造期「图里有 pass 但无条目」核对的判据）。
	 * @param name state 名
	 * @return true = 在册
	 */
	[[nodiscard]] bool contains(std::string_view name) const {
		return find(name) != nullptr;
	}

private:
	std::vector<ComputeEntry> entries;
};

}  // namespace RGL
