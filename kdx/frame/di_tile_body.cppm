export module di_tile_body;

/**
 * di_tile_body —— 光栅直接光 Tiled 光源剔除的**图内 compute 节点体**（docs/raster_di_plan.md
 * 阶段 1 批 1B-2；`di.raster` 的 tile 剔除；kdxframe）。
 *
 * ## 缝 = dispatch 所有权 + buffer 边的那一半
 * 图拥有 pass 位置（deferred `light` 之前、`hi_z` 之后）、`di_tile_lights` buffer 附件的逻辑
 * 依赖边（`hi_z` sampleRead 入、`di_tile_lights` storageWrite 出）与消费侧 storageRead 边；
 * 本节点体拥有 shader object、`DiTileCullPush`（全分辨率尺寸 + tile 网格 + Hi-Z mip4 尺寸）
 * 与 `vkCmdDispatch`，并在 dispatch 之后发 `di_tile_cull_to_readers` buffer 边（compute 写 →
 * light/transparent fragment 读；buffer 档对图是 plan-only，真实 barrier 必须由节点体发）。
 *
 * ## 与图侧的契约
 *  · pass state = `pass_vocabulary::kDiTileCullState`（= `kDiTileCullPassName`）；
 *  · 绑定面按**变量名**查 `compute_bindings_generated`：g_hiZ(0) / g_diTileOut(1) /
 *    sceneHeader(22) / lightArray(24) / diTileLightBuffer(81)（声明面随 import lights 带出，
 *    本 pass 不读；与 g_diTileOut 同槽，同实例不算 hazard）；
 *  · dispatch = bodyOwned：组数 = tile 网格（`diTileGridExtent(renderExtent)`），逐帧现算
 *    （resize 后 renderExtent 变，不缓存启动期尺寸）；
 *  · 输出 buffer = `Resources::diTileLightSlot()`（`ensureDiTileLightBuffer` 分配，active 时
 *    为设备本地零初始化 storage buffer）。
 *
 * ## 生命周期
 * 所有权在 `ComputeRegistry`（RenderBackEnd 成员）；构造由装配层 `registerDiTileCullBody`
 * 在终图含 `di_tile_cull` pass 时调用（门关 = 不构造 = 零分配零命令）。引用的 DeviceContext /
 * Resources / SceneDataService / OffGraphSync 由装配层保证活过录制期。
 */

import kdxstd;
import kdxvk;
import vk_device;             // DeviceContext
import vk_resources;          // Resources（descriptor heap / compute access log / diTile 槽）
import scene_data;            // SceneDataService（headerSlot）
import render_graph;          // RgPassPlan
import compute_registry;      // ComputePassBody
import shader;                // makeMappedCompute / HeapSlot
import compute_push_types_generated;  // DiTileCullPush
import di_tile_math;          // diTileGridExtent
import offgraph_sync;         // OffGraphSync / RgSyncEdgeId::diTileCullToReaders
import kdxlogger;

namespace Knodax {

/**
 * `di_tile_cull` compute pass 的节点体（bodyOwned）。
 */
export class DiTileCullBody final : public ComputePassBody {
public:
	/**
	 * @param device     设备层（raii device）
	 * @param resources  资源层（descriptor heap 尺寸 / compute access log / diTile 槽与 buffer）
	 * @param sceneData  scene data 服务（binding 22 sceneHeader）
	 * @param sync       图外同步发射账（dispatch 后发 di_tile_cull_to_readers buffer 边）
	 * @param hiZSlot    共享 Hi-Z 全 mip sampled 槽（binding 0 `g_hiZ`）
	 * @throw std::runtime_error makeMappedCompute 的构造期抛（binding 名/表错误）
	 */
	DiTileCullBody(DeviceContext& device, Resources& resources, SceneDataService& sceneData,
		OffGraphSync& sync, uint32_t hiZSlot) : resources(resources), sync(sync) {
		const uint32_t diTileSlot = resources.diTileLightSlot();
		const std::vector<std::pair<std::string_view, HeapSlot>> bindings{
			{"g_hiZ", HeapSlot{hiZSlot}},
			{"g_diTileOut", HeapSlot{diTileSlot}},
			{"sceneHeader", HeapSlot{sceneData.headerSlot()}},
			{"lightArray", HeapSlot{resources.forwardLightSlot()}},
			{"diTileLightBuffer", HeapSlot{diTileSlot}},
		};
		shader.emplace(makeMappedCompute(device.getDevice(),
			"generated_shaders/di_tile_cull.comp.spv", bindings,
			resources.getDescriptorHeap().getDescriptorSize(), &resources.computeAccessLog()));
		if (auto* logger = KDXLogger::getInstance())
			logger->info("di_tile_cull: shader ready（hi_z slot {} / di_tile_lights slot {} = "
				"binding 1+81）", hiZSlot, diTileSlot);
	}

	/** 组数由本节点体按 tile 网格决定 ⟹ bodyOwned 契约要求 ownsDispatch()==true。 */
	bool ownsDispatch() const override { return true; }

	/**
	 * 录一次 tile 剔除 dispatch + 写→读 buffer 边。
	 * @param cmd          本帧命令缓冲（录制期）
	 * @param pass         编译 pass 计划（本实现不读）
	 * @param groups       bodyOwned 占位 {0,0,0}（不使用）
	 * @param sizeExtent   bodyOwned 占位（不使用；渲染网格以 renderExtent 为准）
	 * @param renderExtent 本帧渲染网格（tile 网格 / push / hi-Z mip4 尺寸来源；resize 后逐帧变）
	 */
	void record(vk::raii::CommandBuffer& cmd, const RgPassPlan& pass,
		const std::array<uint32_t, 3>& groups, vk::Extent2D sizeExtent,
		vk::Extent2D renderExtent) override {
		(void)pass;
		(void)groups;
		(void)sizeExtent;
		if (!shader)
			return;
		const DiTileGrid grid = diTileGridExtent(renderExtent.width, renderExtent.height);
		const std::array<uint32_t, 2> hiZMip4{std::max(1u, renderExtent.width >> 4u),
			std::max(1u, renderExtent.height >> 4u)};
		const DiTileCullPush push{
			.fullExtent = {renderExtent.width, renderExtent.height},
			.tileCount = {grid.tilesX, grid.tilesY},
			.hiZMip4Extent = {hiZMip4[0], hiZMip4[1]},
		};
		const std::array<vk::ShaderStageFlagBits, 1> stages{vk::ShaderStageFlagBits::eCompute};
		const std::array<vk::ShaderEXT, 1> handles{*shader};
		cmd.bindShadersEXT(stages, handles);
		cmd.pushDataEXT(vk::PushDataInfoEXT(0,
			vk::HostAddressRangeConstEXT(&push, sizeof(push))));
		cmd.dispatch(grid.tilesX, grid.tilesY, 1u);
		// buffer 档对图 plan-only ⟹ 真实写→读 barrier 由本节点体在 dispatch 之后、消费 pass
		// （light / transparent）之前发；整块句柄 = 同一份 di_tile_lights buffer。
		sync.emit(cmd, RgSyncEdgeId::diTileCullToReaders, resources.diTileLightBuffer());
	}

private:
	Resources& resources;  ///< 资源层（非拥有；buffer 句柄与槽号来源）
	OffGraphSync& sync;    ///< 图外同步发射账（非拥有；RenderBackEnd 持有）
	std::optional<vk::raii::ShaderEXT> shader;  ///< 构造期建；空 = 未装配（不应走到 record）
};

}  // namespace Knodax
