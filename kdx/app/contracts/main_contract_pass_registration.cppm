module;
// main 接口分片（main:contract_pass_registration）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_pass_registration;
import kdxentt;  // 阶段 4b：RgFeatureBodyCtx 带场景 registry（训练 hook 读写 config ctx/共享状态）
import kdxvk;
import kdxstd;
import vk_device;
import vk_resources;
import render_target_cache;
import scene_data;
import compute_registry;
import vk_swapchain;
import sampler_library;
import rtgi_bake;
// 阶段 3b：渲染特性节点体静态钩子表的窄服务面（P3c 节点体登记阶段；只带引用/指针，不持所有权）。
import graphics_registry;
import offgraph_sync;
import izb_service;
import shader_registry;
import render_graph;
import meshlet_cull_service;

namespace Knodax {

/**
 * 渲染特性节点体登记阶段的**窄服务上下文**（阶段 3b / P3c）。
 *
 * 喂给 `kRendererFeatureHooks[]` 表里每个 `registerBodies` 回调：只暴露装配期节点体登记真正
 * 需要的服务引用（不传 RenderBackEnd / 不认识 Renderer / 不带子系统或装配主流程的大对象）。
 * 生命周期 = `assembleBackEnd` 构造期调用那一瞬间；各回调只能立即登记节点体，不许存这些引用。
 */
export struct RgFeatureBodyCtx {
	ComputeRegistry& compute;              ///< compute 节点体注册表（条目名 = compute pass state）
	GraphicsRegistry& graphics;            ///< graphics 节点体注册表（条目名 = graphics pass state）
	OffGraphSync& sync;                    ///< 图外同步发射账（节点体构造期申报 buffer/AS 边）
	DeviceContext& device;                 ///< 设备层（节点体构造 shader object / shader module）
	Resources& resources;                  ///< 资源层（堆槽 / buffer 句柄）
	RenderTargetCache& rtCache;            ///< RT 缓存（按名取/ensure RT 与槽）
	SceneDataService& sceneData;           ///< scene data 服务（节点体写各子区）
	ShaderRegistry& pipelines;             ///< 管线表（graphics 节点体重放按 vertex slot 反查条目）
	SamplerLibrary& samplers;              ///< sampler 库（共享/点采样槽领取）
	IzbService& izbService;                ///< IZB 数据层生命周期（create/mask 两节点体共享）
	const CompiledRenderGraph& graph;      ///< 终图编译产物（节点体登记的图事实判据）
	vk::Extent2D renderExtent;             ///< 当前渲染网格（RT 首建 / 半分辨率槽口径）
	const std::optional<std::array<uint32_t, 5>>& gbSlots;  ///< G-buffer 5 槽（nullopt = 无 deferred G-buffer）
	MeshletCullService* meshletCullService;  ///< 逐簇剔除服务（nullptr = 门关/无产物；节点体只持非拥有引用）
	bool materialDebugDecorated;           ///< 图事实：material_debug 是否落图（false = 零设备调用）
	uint32_t materialDebugViewCode;        ///< 材质标定 debug 视图 push 编码（0=off；1..4）
	entt::registry& registry;              ///< 场景 registry（阶段 4b：训练 hook 读写 SubsystemConfigs/共享状态）
	vk::Extent2D upscaleExtent;            ///< 上屏/输出分辨率（阶段 4b：训练 hook 的 GT 尺寸口径）
};

/** 渲染特性节点体登记回调：吃窄服务上下文，返回即完成该特性的全部节点体登记。 */
export using RgFeatureBodyFn = void (*)(RgFeatureBodyCtx&);

/** 渲染特性静态钩子表的一条：catalog implementation id + 节点体登记回调（nullptr = 不登记）。 */
export struct RendererFeatureHooks {
	std::string_view featureId;        ///< == `builtinFeatureCatalog()` 的 implementation id
	RgFeatureBodyFn registerBodies = nullptr;  ///< 节点体登记回调（空 = 该条无节点体要登记）
};

/**
 * 渲染特性静态钩子表（定义住 `main:subsystems` 的 registry zone，表序显式）。
 * @return 表视图（每条 = implementation id + 节点体登记回调）
 */
export std::span<const RendererFeatureHooks> rendererFeatureHooks();

/**
 * shadow.evssm 的图内节点体登记（定义住分区 main:shadow_slots；对应 catalog id `shadow.evssm`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerEvssmFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * shadow.izb 的图内节点体登记（定义住分区 main:shadow_slots；对应 catalog id `shadow.izb`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerIzbFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * point_shadows.evssm / hybrid 的图内节点体登记（定义住分区 main:shadow_slots；对应 catalog
 * id `point_shadows.evssm`，hybrid 复用同一回调）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerPointEvssmFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * shared Hi-Z 金字塔的节点体登记（定义住分区 main:hi_z；对应 catalog id `hi_z`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerHiZFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * di.raster 的 Tiled 剔除节点体登记（定义住分区 main:di；对应 catalog id `di.raster`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerDiTileCullFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * ao.gtao 的 GTAO trace 节点体登记（定义住分区 main:ao；对应 catalog id `ao.gtao`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerGtaoTraceFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * gi.ssgi 的 SSGI trace/temporal/spatial 节点体登记（定义住分区 main:ssgi；对应 catalog id `gi.ssgi`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerSsgiTraceFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * diagnostics.material_debug 的材质标定 debug 节点体登记（定义住分区 main:material_debug；
 * 对应 catalog id `diagnostics.material_debug`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerMaterialDebugFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * meshlet_cull 的图首逐簇剔除节点体登记（定义住分区 main:meshlets；对应 catalog id `meshlet_cull`）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerMeshletCullFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * upscale.train 的节点体登记（定义住 `main:subsystems` 的 app 侧薄包装；对应 catalog id
 * `upscale.train`）。转调 `kdxsub_training` 导出的普通参数签名函数（不传 `RgFeatureBodyCtx`
 * 跨 `.so`）；阶段 4b 起只做准备——训练激活时构造 `UpscaleFrameParityState` /
 * `UpscaleOptimizerState` 并放进 registry ctx（训练节点体登记在 `registerFsrBody` 之后经
 * `registerTrainingFeatureBodiesAfterUpscale` 完成，见该函数注释）。
 * `KDX_TRAINING=OFF` 时本表项不挂（定义条件编译为空）。
 * @param ctx 装配期窄服务上下文（节点体登记后即失效，不许存引用）
 */
export void registerTrainingFeatureBodies(RgFeatureBodyCtx& ctx);

/**
 * 阶段 4b：训练 loss+反向段节点体登记（定义住 `main:subsystems` 的 app 侧薄包装 → 转调
 * `kdxsub_training` 的 `training_feature_body::registerTrainingFeatureBodiesForGraph`；
 * `KDX_TRAINING=OFF` = 空操作）。必须在 `registerFsrBody` 之后调用（训练运行时依赖前向
 * `upscale_own` 先建好 `upscale_param_buffer` 句柄）；图无 `upscale_prepare_inputs` = 零动作。
 * 声明住本分片（而非 contract_render_backend）是为了不让 `main:subsystems` 为这一行
 * 拉进 contract_render_backend 的整条 import 闭包（+33 模块）。
 * @param registry       compute 条注册表
 * @param sceneRegistry  场景 registry（读 `SubsystemConfigs` 与共享 frameParity/optimizer）
 * @param device         设备层
 * @param resources      资源层
 * @param rtCache        RT 缓存
 * @param graph          终图编译产物
 * @param renderExtent   首建渲染网格
 * @param upscaleExtent  首建上屏/输出分辨率
 */
export void registerTrainingFeatureBodiesAfterUpscale(ComputeRegistry& registry,
	entt::registry& sceneRegistry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent);


/** A3d-1 材质标定 debug 视图片段装配（定义住分区 main:material_debug；门关 = 零设备调用）。 */
export void registerMaterialDebugPass(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, vk::Extent2D renderExtent,
	bool decorated, uint32_t viewCode);


/**
 * ReSTIR DI 链的节点体登记（定义住分区 main:gi，与那条链的其它登记同族）。
 * 抽的判据 = "被测对象是 GI 的时域语义"（与 assembleBackEnd 的后端装配顺序不同轴）；
 * 同时把 assembleBackEnd 的函数体压回接口瘦身阈值内。
 * I2 Phase 3c：点光策略档（rt_ssp/evssm/hybrid）时由本函数发号 EVSSM 采样面（矩图堆槽 +
 * 线性 clamp sampler 槽）；off/rt 传 0（原版 SPV 不声明，逐位不变）。
 */
export void registerDiChain(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, SamplerLibrary& samplers, RtgiBake* diBake,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, bool diDecorated,
	bool rtgiDiPairwise, bool rtgiDiRaytraced);

}  // namespace Knodax
