module;
// 本模块无 GMF 头：Vulkan 类型全部经 `import kdxvk;` 来（同 rtgi_di / rtgi_realtime）。
export module meshlet_cull_body;

/**
 * meshlet_cull_body —— 逐簇视锥剔除的**图内 compute 节点体**（S4b-3b，kdxframe）。
 *
 * ## 缝 = dispatch 所有权的那一半
 * 图拥有 pass 位置（图首）、两张 buffer 附件与图像 barrier；本节点体拥有 shader object / push /
 * dispatch 组数 / **buffer barrier**。剔除项数 `nItems` 启动期才由 `uploadItems` 得到，所以
 * `RgComputeDesc::dispatch=bodyOwned`、`groups={0,0,0}` 只是执行器给的占位——真实组数由
 * `MeshletCullService::recordDispatch` 按 `nItems` 现算（见该服务头注释）。
 *
 * 🔴 图侧只发**图像** barrier；本 pass 是 buffer-only（没有图像附件），因此它的
 * `RgPassPlan::barriers` 恒空。四条 buffer/依赖边仍由服务经 `OffGraphSync::emit` 发——
 * "图把 barrier 代发了"会让服务无从返回真相，B1b 的发射账也会恒真（plan-only 红线）。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；本类只持 `MeshletCullService&` 与
 * `OffGraphSync&` 裸引用/指针，**不拥有 GPU 资源**。装配方保证两者活过 Renderer
 * （meshletAssembly 声明序 = backEnd 之前；OffGraphSync 在 assembleBackEnd 内与注册表同寿命）。
 * `setFrameContext` 保存的 `FrameDrawList*` 只在本次 record 有效，绝不留到下一帧。
 */

import kdxstd;
import kdxvk;
import render_graph;          // RgPassPlan / RgComputeDispatch
import frame_draw_list;       // FrameDrawList（逐帧 cullInput.planes）
import compute_registry;      // ComputePassBody
import meshlet_cull_service;  // 逐簇剔除服务（buffer barrier + dispatch 的唯一发射者）
import offgraph_sync;         // OffGraphSync（发射账）
import profiler;              // profilerAddCommands（vkcmd.count 口径：本 dispatch 7 条）

namespace Knodax {

/**
 * 图首 `meshlet_cull` compute pass 的节点体（bodyOwned）。
 */
export class MeshletCullBody final : public ComputePassBody {
public:
	/**
	 * @param service 剔除服务（装配层持有所有权，必须活过本节点体）
	 * @param sync    图外同步发射账（Renderer 侧，同样必须活过本节点体）
	 */
	MeshletCullBody(MeshletCullService& service, OffGraphSync& sync)
		: service(service), sync(sync) {}

	/** 本节点体自己 dispatch（bodyOwned 契约；执行器传的 groups 是占位，不消费）。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 注入本帧绘制列表（执行器在每次 record 前调用）。只保存当帧指针，不许跨帧留。
	 * @param list 本帧绘制列表（引用只在本次 record 期间有效）
	 */
	void setFrameContext(const FrameDrawList& list) override { frame = &list; }

	/**
	 * 录一次剔除 dispatch。`groups` 是执行器占位，被显式忽略；真实组数由服务按 nItems 算。
	 * 🔴 `frame == nullptr` = 执行器没注入上下文（装配/调用序错）。这里**抛**而不是早退：
	 * 早退会让这一帧静默不剔除、画面照出（标志表还是启动期填的全 1），正是本项目反复要消掉的
	 * 「看起来已接线」。该路径只有绕过执行器的 `setFrameContext` 才会到，属于程序错误。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（本节点体只用它做归因，不改图）
	 * @param groups       bodyOwned 占位 {0,0,0}（不使用）
	 * @param sizeExtent   未使用（bodyOwned 的 dispatch 尺寸不来自图像附件）
	 * @param renderExtent 未使用（组数由 nItems 决定，不从渲染尺寸反推）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		(void)renderExtent;
		if (frame == nullptr)
			throw std::runtime_error("MeshletCullBody: 执行器未在 record 前注入本帧 FrameDrawList"
				"（setFrameContext 契约被绕过）——拒绝静默跳过剔除");
		service.recordDispatch(cmd, frame->cullInput.planes, sync);
		// vkcmd.count 口径 = 原 recordMeshletCullDispatch 的 7 条（3 条前置 barrier + bindShaders
		// + pushData + dispatch + 1 条后置 barrier）；命令流搬家不改统计口径（见服务头注释）。
		profilerAddCommands(7);
	}

private:
	MeshletCullService& service;  ///< 剔除服务（非拥有；装配层持有）
	OffGraphSync& sync;           ///< 发射账（非拥有；RenderBackEnd 持有）
	const FrameDrawList* frame = nullptr;  ///< 本帧绘制列表（只在本帧 record 期间有效）
};

}  // namespace Knodax
