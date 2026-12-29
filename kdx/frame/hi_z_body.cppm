export module hi_z_body;

/**
 * hi_z_body —— 共享 Hi-Z 深度金字塔的**图内 compute 节点体**（批 1D，kdxframe）。
 *
 * ## 缝 = dispatch 所有权的那一半
 * 图拥有 pass 位置（geometry 之后）、`hi_z` 图属多 mip RT 附件规格与逻辑依赖边
 * （depth sampleRead 入 / hi_z storageImageWrite 出），并产布局链/barrier；本节点体拥有
 * 金字塔的 shader object、push、dispatch 与 **mip 级间链**（`HiZBuilder::recordFrame` 经
 * `OffGraphSync` 的 `hi_z_chain` 边名发）。
 *
 * 金字塔（rg32_sfloat × kHiZMipLevels mip）由 RT 缓存托管；图附件声明来自共享工厂
 * `hiZAttachmentDesc`，本节点体用 `compiledAttachmentFromDesc` + `rtSpecFor` 转成启动期
 * ensure 规格交给 `HiZBuilder`（构造期首建拿到逐 mip storage 槽与全 mip sampled 槽）。
 * 模块不自拼第二份规格、不做一次性 layout 转移。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；`HiZBuilder` 由本节点体持有
 * （`std::unique_ptr`，构造期建）。它引用的 DeviceContext / Resources / RenderTargetCache /
 * OffGraphSync 都由装配层保证活过录制期（OffGraphSync 与注册表同在 `assembleBackEnd`
 * 的作用域里；析构期本对象不再触碰它们）。门关 = 没有节点体 = 零分配零命令（逐位红线不变）。
 */

import kdxstd;
import kdxvk;
import render_graph;          // RgPassPlan / kHiZName / hiZAttachmentDesc
import compute_registry;      // ComputePassBody
import hi_z;                  // 金字塔数据层（本节点体持有）
import vk_device;             // DeviceContext
import vk_resources;          // Resources
import render_target_cache;   // RenderTargetCache / RtAttachmentSpec
import graph_rt_spec;         // rtSpecFor（图附件 → RT 缓存规格的唯一转换器）
import offgraph_sync;         // OffGraphSync（发射账）

namespace Knodax {

/**
 * `hi_z` compute pass 的节点体（bodyOwned）。
 */
export class HiZBody final : public ComputePassBody {
public:
	/**
	 * @param device       设备层
	 * @param resources    descriptor heap / compute 访问日志
	 * @param rtCache      金字塔托管者（HiZBuilder 构造期按图规格 ensure）
	 * @param sync         图外同步发射账（构造期申报级间应发次数、每帧发射）
	 * @param depthSlot    主深度图采样堆槽（ensureDepthSampleSlot）
	 * @param hiZSpec      图附件共享工厂 → rtSpecFor 的唯一转换结果
	 * @param initialExtent 首建金字塔 extent（当前渲染网格）
	 */
	HiZBody(DeviceContext& device, Resources& resources, RenderTargetCache& rtCache,
		OffGraphSync& sync, uint32_t depthSlot, const RtAttachmentSpec& hiZSpec,
		vk::Extent2D initialExtent)
		: builder(std::make_unique<HiZBuilder>(device, resources, rtCache, depthSlot, hiZSpec,
			  sync, initialExtent, kHiZName)) {}

	/** 本节点体自己 dispatch（bodyOwned 契约；执行器传的 groups 是占位，不消费）。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 录一次金字塔（mip0 初始化 + 逐级降采样 + 级间链同步边；跨 pass 布局/同步归图）。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（本节点体不用它改图，只作归因）
	 * @param groups       bodyOwned 占位 {0,0,0}（不使用）
	 * @param sizeExtent   未使用（bodyOwned 的 dispatch 尺寸不来自图像附件）
	 * @param renderExtent 本帧渲染网格（= 主深度 / mip0 尺寸；resize 后逐帧变化）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		builder->recordFrame(cmd, renderExtent);
	}

	/** 金字塔数据层（诊断 / 测试读槽号；所有权在本节点体）。 */
	[[nodiscard]] const HiZBuilder& hiZ() const { return *builder; }

private:
	std::unique_ptr<HiZBuilder> builder;  ///< 金字塔数据层（构造期建，门开才有本节点体）
};

}  // namespace Knodax
