module;
export module compute_registry;
import kdxfmt;

import kdxstd;
import kdxvk;
import render_graph;
import frame_draw_list;  // S4b-3a：bodyOwned 节点体的逐帧录制上下文（kdxframe → kdxscene 单向，无环）

// compute 条注册表（渲染图 compute pass 档第一刀；设计出处 = docs/rtgi_plan.md §3.2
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
// ## 分层归属：kdxframe
//
// 它 import render_graph（kdxscene）与 kdxvk（kdxgfx），依赖只向下；消费者 = vk_renderer
// （kdxframe）与将来的 rtgi 模块（kdxframe/kdxgfx 侧装配）。本模块自身**零设备调用**——
// `record` 的入参是调用方给的命令缓冲引用，注册表本体纯数据，所以无设备单测可测。

namespace Knodax {

/**
 * compute pass 的**节点体**（模块实现并注册；执行器在 pass 循环的 compute 分支调用）。
 *
 * 实现方契约：`record` 内只准绑自己的 shader object / push / 描述符并发 dispatch。
 * 图与节点体在 dispatch 组数上分三档（档位 = `RgComputeDesc::dispatch` 显式字段）：
 *  - 旧档（sizeFrom 非空）：`groups` 由执行器按 `RgPassPlan::computeSizeSource` 的 extent 与
 *    `computeWorkgroup` 算好（口径 = `computeDispatchGroups`），实现方**不要**再算一遍；
 *  - 显式档（groups 全 >0）：`groups` = `RgPassPlan::computeGroups` 编译期组数，同样现成；
 *  - bodyOwned（`dispatch=bodyOwned`）：`groups = {0,0,0}` 只是占位，节点体**自己决定**
 *    组数并 `vkCmdDispatch`。图仍拥有 pass 位置 / 附件 / 图像 barrier，节点体拥有 shader /
 *    push / dispatch 与 buffer / AS barrier。
 */
export class ComputePassBody {
public:
	/** 虚析构：节点体经 `std::unique_ptr<ComputePassBody>` 持有，删除器必须经基类正确析构。 */
	virtual ~ComputePassBody() = default;
	/**
	 * 注入本帧绘制上下文（S4b-3a）：执行器在**每次** `record` 之前调用，bodyOwned 节点体可
	 * 据此取逐帧输入（如 meshlet cull 的 `cullInput.planes`）并当场决定组数。
	 * 默认空实现——旧节点体不覆盖，逐字不受影响。
	 * 🔴 引用只在本次 `record` 期间有效：允许保存指针/引用当帧用，**不许**留到下一帧。
	 * @param list 本帧绘制列表（执行器持有，生命周期盖住本次 `record`）
	 */
	virtual void setFrameContext(const FrameDrawList&) {}

	/**
	 * 注入本帧帧槽（`FrameSession::currentFrameSlot()`；per-frame 环的下标）。
	 *
	 * 存在理由 = 节点体自己持有 host 写 staging 环时必须按帧槽分槽（跨帧 WAR 的判据 →
	 * `vfx_particle_pool.cppm` 文件头）；帧槽的唯一来源是帧会话，节点体不许自己从帧号
	 * 取模重推（跳帧时帧号与槽会分家）。默认空实现——旧节点体一行不动。
	 * @param slot 本帧帧槽（0..kFramesInFlight−1）
	 */
	virtual void setFrameSlot(uint32_t) {}
	/**
	 * 帧首准备（旧 `Renderer::fsrPreFrame` 的通用化）：Renderer 在帧首段（pass 循环之前、
	 * 首次显存统计之前）对全部已登记节点体各调一次。节点体可在此做 resize 重建等帧首
	 * 工作（例：`FsrPassBody` 在渲染或上屏 extent 变化时 waitIdle 后重建 vendor context）。
	 * 默认空实现——旧节点体零改动。
	 * @param renderExtent    本帧渲染网格
	 * @param swapchainExtent 本帧上屏 extent
	 */
	virtual void preFrame(vk::Extent2D, vk::Extent2D) {}
	/**
	 * 本节点体是否自己拥有 dispatch（S4b-3a）：默认 false，旧节点体一行不动。
	 * 🔴 bodyOwned 节点体**必须** override 返回 true——图把组数交回节点体时，它同时接手
	 * `vkCmdDispatch` 与自己的 buffer/AS barrier；忘了 override = 图与节点体契约不一致，
	 * 构造期核对与执行器兜底都要显式拒绝，绝不能让它静默 dispatch 0 组。
	 */
	virtual bool ownsDispatch() const { return false; }
	/**
	 * 录制一次 dispatch（pass 循环内、任何 render pass 之外；图属附件的 barrier 已在此之前发射）。
	 * @param cmd     本帧命令缓冲（录制期）
	 * @param pass    编译 pass 计划（name/state/barriers 只读；实现方按 name/state 归因日志）
	 * @param groups  逐轴 dispatch 组数 {x, y, z}：旧档/显式档由执行器算好直接用；bodyOwned
	 *                档 = {0,0,0} 占位，节点体自定组数（见类头三档说明）
	 * @param sizeExtent   旧档 = dispatch 尺寸来源附件**本帧**的 extent（= 执行器算 groups
	 *                     的那一份；窗口 resize 后每帧都会变，节点体**不许**缓存启动期的尺寸）。
	 *                     S4b-2 显式档 / S4b-3a bodyOwned = renderExtent，**不是** dispatch 来源；
	 *                     节点体在这两档不得拿它算组数（显式档组数已由编译期给出，bodyOwned 由自己定）。
	 * @param renderExtent 本帧渲染网格（全分辨率；半→全纹素换算/uv 归一化的基准，同样逐帧变）
	 */
	virtual void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) = 0;
};

/**
 * 图-节点体的 dispatch 所有权契约（纯判据、零设备依赖）：bodyOwned pass 必须由
 * `ownsDispatch()==true` 的 body 接；imageExtent / explicitGroups 两档不要求。
 * 🔴 抽成单一落点是为了让构造期核对、执行器兜底与无设备单测吃同一份判据——三处各抄一遍
 * 时改了一处另外两处就静默失守，正是本项目反复登记的判据退化形态。
 * @param pass 编译 pass 计划（只读 computeDispatch）
 * @param body 已解析的节点体（调用方保证非空；缺条目由 ComputeRegistry 核对另行报错）
 * @return true = 契约成立；false = 档位与节点体能力不匹配
 */
export inline bool bodyOwnsDispatchFor(const RgPassPlan& pass, const ComputePassBody& body) {
	return pass.computeDispatch != RgComputeDispatch::bodyOwned || body.ownsDispatch();
}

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
	 * 帧首准备：对全部已登记节点体调一次 `preFrame`（顺序 = 注册序；默认空实现无副作用）。
	 * @param renderExtent    本帧渲染网格
	 * @param swapchainExtent 本帧上屏 extent
	 */
	void preFrame(vk::Extent2D renderExtent, vk::Extent2D swapchainExtent) {
		for (auto& entry : entries)
			entry.body->preFrame(renderExtent, swapchainExtent);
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

}  // namespace Knodax
