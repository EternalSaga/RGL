module;
// main 接口分片（main:contract_graph）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_graph;
import :contract_assets;
import :contract_graph_types;
import kdxstd;
import kdxentt;
import kdxvk;
import render_graph_features;
import render_graph_feature_compiler;
import runtime_config;
import meshlet_cull_service;
import vk_device;

namespace Knodax {


/**
 * 渲染图编译器自检（无 GPU，纯 CPU 图算法回归守卫，Phase 6 批次 2）——失败 =
 * 编译器/默认图被改坏，启动期报错退出（早于建窗，headless 与窗口两条路径同样被覆盖）。
 * @return false = 自检失败（失败项已在本函数内日志）
 */
export bool checkRenderGraphSelfCheck();


/**
 * 加载 configs/render_graph.lua + `compileRenderGraph`（校验 + barrier 布局链推导）+
 * 按**图事实**求值 `deferredMode` + 六个装饰失败出口全部拒启动。定义在 main:graph
 * （渲染图这一族），调用点在 main:impl 的 `main()`；装饰次序契约与 warn→throw 的
 * 完整理由写在该定义处注释，搬动这条链前先读它。
 * @param path   render_graph.lua 的路径（调用点给 `configPath(...)`）
 * @param runtime 已解析的 runtime 配置（四个图形态开关的唯一来源）
 * @param capability 设备/装配能力快照（resolver 用；不读设备）
 * @return 编译图 + 各装饰是否落图（`CompiledGraphResult`；抛异常时调用方拿不到它）
 * @param includeMeshletCull S4b-3b 两段编译开关：false = 早图（C1 用，不含 cull pass）；
 *        true = 终图（cull 服务/items 就绪后重编，含图首 cull compute pass）。默认 false 保持
 *        旧调用语义，但唯一生产调用点必须**显式**传值。
 * @param sceneHasTransmission P2b：场景有任意 primitive transmission > 0（来自 uploadModelAssets
 *        的 UploadedAssets；调用点因此必须在它之后）。它是 `material.transmission` 自动激活的
 *        唯一判据；默认 false = 不插透射 pass、不领 RT，默认场景逐位不变。
 * @param trainingActive 训练子系统已声明且训练模式激活（`subsystemTrainingActive` 唯一判据）
 * @param trainingTemporalLoss 训练图形态位（`loss="l2_temporal"`；仅 trainingActive 时有意义）
 * @note 任何图错误、或任何「配置请求了本图接不了的能力」→ 抛 std::runtime_error
 */
export CompiledGraphResult compileGraphOrThrow(const char* path, const RuntimeConfig& runtime,
	const RgCapability& capability, bool includeMeshletCull = false,
	std::shared_ptr<const RgPlanProvider> planProvider = nullptr,
	bool sceneHasTransmission = false, bool trainingActive = false,
	bool trainingTemporalLoss = false);


/**
 * 按 runtime 的门装载 Lua plan provider（各自 `data/plans/<feature>_plan.lua`）：
 * water / vfx（water.enabled / vfx.enabled）+ 自家上采样前向（aa == fsr → `aa.fsr`）。
 * 全部门关 = 返回空（不读脚本）；任一门开但脚本装载失败 = 返回空 + error，调用方拒启动。
 * @param runtime 运行配置（只读 water.enabled / vfx.enabled / aa）
 * @param error 失败消息（多枚失败逐条累积）
 * @return provider（全部门关或任一失败时为空）
 */
export std::shared_ptr<const RgPlanProvider> loadPlanProvider(const RuntimeConfig& runtime,
	std::string& error, bool trainingActive = false);


/**
 * `loadPlanProvider` 的装配版本——任一特性门开而脚本装载失败 = 抛启动错误
 * （不回落 C++ plan；一个特性只能有一个 plan owner）。全部门关 = 返回空。
 * @param runtime 运行配置
 * @return provider（全部门关时为空）
 */
export std::shared_ptr<const RgPlanProvider> loadPlanProviderOrThrow(
	const RuntimeConfig& runtime, bool trainingActive = false);


/**
 * 编译图之前的**跨模块资源名注册**（P3a2c2 收口）：`scene_tlas` / `scene_tlas_prev` 两枚
 * AS 逻辑名 + DI 灯 buffer + IZB 三张 buffer + VFX 四张 buffer。它们都是「图按名认识、
 * 句柄归 owner」的声明面（`RtAssembly` / `Resources` / `IzbService` / VFX 粒子池仍是 owner），
 * 注册表进程级、幂等；收成一处 = main:impl 的启动流只留一行调用。定义在 main:graph。
 * @param lightCapacity 前向灯容量（DI 灯 buffer 字节数）
 * @param renderExtent 渲染网格（IZB nodes/mask 字节数）
 */
export void registerGraphResourceNames(uint32_t lightCapacity, vk::Extent2D renderExtent);


/**
 * S4b-3b：两段图编译的**终图收口**（定义在 main:meshlet_graph，调用点在 wireMeshletPostRegistration
 * 之后、assembleBackEnd 之前）。早图已给 C1 用过；这里在剔除服务与 items buffer 就绪后重编一张
 * 含图首 `meshlet_cull` compute pass 的终图，并对早图的**图像**附件名→slot 做跨图核对——终图只
 * 允许追加 buffer 附件 + 图首 compute pass，任何图像 slot 漂移/附件消失 = 抛并点名。
 * 门关 / 服务缺位 / 无剔除项 = 原地不动（早图即终图，四枚锚逐位不变）。
 * @param runtime 运行配置（meshlet 两道门的唯一来源）
 * @param capability 与早图共用的能力快照（终图解析同输入同结果）
 * @param registry 场景 registry（读 `MeshletSwitchOn` 生效事实：无消费者不插 cull pass）
 * @param cullService 剔除服务（装配层持有，可空）
 * @param graphResult 早图产物；成功时原地替换为终图（早图在核对前保持存活）
 * @throw std::runtime_error 终图编译失败或图像 slot 不兼容
 */
export void finalizeMeshletCullGraph(const RuntimeConfig& runtime,
	const RgCapability& capability, entt::registry& registry,
	const MeshletCullService* cullService, CompiledGraphResult& graphResult,
	bool trainingActive = false, bool trainingTemporalLoss = false);


/**
 * S3d：启动期把 `shadow.quality` 的解析结果写成装配事实（在 ShaderRegistry 之前调用一次）。
 * @param capability 与 compileGraphOrThrow 共用的能力快照
 * @param runtime 已解析的 runtime 配置
 * @throw std::runtime_error：槽未解析 / 目录实现漏声明 shadowMode（不静默换档）
 */
export void setResolvedShadowModeFromAssembly(const RgCapability& capability,
	const RuntimeConfig& runtime);


/**
 * 早图编译的装配段（runEngine 的一个生命周期阶段）：资源名注册 → Lua plan provider →
 * `compileGraphOrThrow`（早图，不含 cull pass）→ 门组合自检。定义在 main:graph。
 * 收成一步 = main() 120 代码行红线（先例 = main:startup 的各 phase helper）。
 * @param runtime 运行配置（water/vfx 门 + 图形态开关）
 * @param capability 设备/装配能力快照
 * @param device 设备上下文（门组合自检的事实来源）
 * @param assets 已上传资产（P2b：透射自动激活判据来自它）
 * @param renderExtent 渲染网格（IZB 的 buffer 附件字节数在首个图编译之前就要登记，而它们的
 *        尺寸随窗口；启动期这一份只作初值，resize 后由 IzbService 重注册）
 * @return 早图产物；任何图错误 = 抛 std::runtime_error（语义同 compileGraphOrThrow）
 */
export CompiledGraphResult compileEarlyGraph(const RuntimeConfig& runtime,
	const RgCapability& capability, DeviceContext& device, const UploadedAssets& assets,
	uint32_t lightCapacity, vk::Extent2D renderExtent, vk::Extent2D outputExtent,
	bool trainingActive = false, bool trainingTemporalLoss = false);

}  // namespace Knodax
