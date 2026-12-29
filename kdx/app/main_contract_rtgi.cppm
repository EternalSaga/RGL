module;
// main 接口分片（main:contract_rtgi）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_rtgi;
import :contract_assets;
import :contract_startup;
import kdxstd;
import kdxentt;
import scene_config;
import runtime_config;
import vk_device;
import vk_resources;
import asset_table;
import rt_assembly;
import rtgi_probe;
import rt_gt;
import rtgi_bake;
import rtgi_specular_bake;
import rtgi_surface_probe;
import rtgi_surface_bake;
import vk_renderer;

namespace Knodax {


/**
 * RTGI 批 1 刀 5b：遍历资产表的每个网格资产，逐个建一枚 BLAS，最后一次性提交（门开才执行）。
 *
 * 这条真实调用就是 `git:docs/rtgi批1_加速结构装配.md` §6b 的 **M3** 的堵法：「三条扩展照 push、特性结构
 * 不链」在 `vkCreateDevice` 上零报错，冒烟与单测都抓不到，只有第一次真正调 AS 构建入口才炸
 * （`VUID-vkCmdBuildAccelerationStructuresKHR-accelerationStructure-08923`）。
 *
 * 🔴 调用时序契约 = `uploadModelAssets` **成功返回之后**（它才把顶点/索引 buffer 建出来，
 * `MeshAsset::vertexBuffer` / `indexBuffer` 在此之前是空的）。
 *
 * @param rtAssembly 装配表（调用方保证其存活期覆盖本函数；见 main_impl 的声明处红线）
 * @param assets 资产表（只读 `meshSize()` / `get()`，不写回任何字段）
 * @note 任一资产构建失败或批量提交失败 → **抛** std::runtime_error（启动期 fail-fast：门是显式
 *       打开的，建不出来就是坏了，不许静默降级成"没建"）
 */
export void buildSceneBlas(RtAssembly& rtAssembly, const AssetTable& assets);


/**
 * 骨骼动画 C1：实体注册后、TLAS 构建前，为每个蒙皮实例建一枚动态 BLAS + 提交。
 *
 * 🔴 准入合同：`animation.enabled=true` ∧ RTGI 门开 ⟹ 必须 `rtgi.dynamic_tlas=true`；不满足
 * 即**启动抛并点名三者**（否则光追停在绑定姿态而光栅照常动，画面却"看起来正常"）。
 * 门关 = 零调用零分配零日志。
 */
export void buildSkinnedDynamicBlas(RtAssembly& rtAssembly, entt::registry& rg,
	const AssetTable& assets, const RuntimeConfig& runtime, const Knodax::DeviceContext& device);


/**
 * RTGI 批 2 刀 3：门开时扫 `view<MeshRef, Transform>` 建实例数组，调 `RtAssembly::buildTlas`
 * 接成一枚 TLAS，并把"真正建进去的那份世界矩阵"经 registry ctx `RtgiTlasSnapshot` 交给帧循环
 * 的首帧对账（决定 B）。门关 = 调用点整条不进，ctx 不 emplace = 对账零执行。
 *
 * 🔴 调用时序契约两条：① **实体注册之后**（`MeshRef` 那时才成形）；② `buildSceneBlas` 之后
 * （实例数组引用的是逐资产的 BLAS 设备地址）。
 *
 * @param rtAssembly 装配表（须已 `submitBuilds()`；本函数自带一次 submit + wait）
 * @param rg 场景 registry（只读 view + emplace 一个 ctx）
 * @param enablePreviousRing 骨骼动画 C2a：`rtgi.dynamic_tlas` 门值。**显式形参而不是装配表内部
 *       猜配置**——门关时连两枚 previous TLAS 都不分配（零分配零命令，出厂锚逐位不变），
 *       而装配表自己只有"RTGI 设备门"那一位，读不到逐帧 refit 的配置门。
 * @note 构建失败 → **抛** std::runtime_error（与 `buildSceneBlas` 同一条启动期 fail-fast 契约：
 *       门是显式打开的，接不出来就是坏了，不许静默降级成"没接"）
 */
export void buildSceneTlas(RtAssembly& rtAssembly, entt::registry& rg, const AssetTable& assets,
	bool enablePreviousRing);


/**
 * RTGI **逐帧 refit TLAS** 的生效接线（门 `rtgi.dynamic_tlas`，默认关）。把装配表挂给执行器
 * （`Renderer::setTlasRefitService`），并把同一个决定落进 registry ctx `RtgiTlasSnapshot::refitActive`
 * ——采集侧（`mirrorObjectTables` 要不要每帧现扫实例描述）读后者，因为它读不到执行器。
 *
 * 🔴 调用点必须在 `assembleBackEnd` **之后**（setter 要已构造好的 Renderer），照
 * `wireMeshletRendererServices` 的「装配后挂」惯例。门关 = 首行早退，零调用零日志。
 *
 * @param rg 场景 registry（读 / 写 `RtgiTlasSnapshot`）
 * @param renderer 已装配的后端
 * @param runtime 运行配置（读 `rtgiDynamicTlas` / `rtgiRealtime`）
 * @param rtAssembly 装配表（须已 `buildTlas`）
 * @note 蕴含关系不满足（`rtgi.realtime` 关）、或 TLAS 根本没建 → **抛**
 *       并点名缺哪一枚（启动期 fail-fast，与 `buildSceneTlas` 同一条契约；静默回落 = 本门的判据
 *       「对账 WARN 从有到无」失去意义）
 */
export void wireRtgiDynamicTlas(entt::registry& rg, Knodax::Renderer& renderer,
	const RuntimeConfig& runtime, RtAssembly& rtAssembly);


/**
 * RTGI 批 2 刀 4：门开时跑一次启动期 ray query 命中探针（引擎第一个追射线的 pass）。从
 * `RtAssembly` 取 TLAS 设备地址/尺寸/实例数，从 registry ctx 取相机（`Camera`）与渲染尺寸，
 * 喂给 `RtgiProbe::run`。门关 = 调用点整条不进（不建 shader object、不领 heap 槽、不 dispatch）。
 *
 * 🔴 债-164：eye/target 先经 `toRelative` 减 `rtAssembly.rtOrigin()`（RT 原点空间）——
 * 与 TLAS 实例矩阵同一个空间，不再有"绝对空间射线"的特殊路。
 * 🔴 调用时序契约：`buildSceneTlas` **之后**（探针既吃 TLAS 设备地址、也吃它记下的 RT 原点）。
 * 探针失败（门关误调 / TLAS 未建 / 分配提交失败）→ **抛** std::runtime_error（与 BLAS/TLAS
 * 同一条启动期 fail-fast 契约：门是显式打开的，追不出命中就是坏了，不许静默降级成"没追"）。
 * @param probe 探针（调用方保证其存活期；须与 rtAssembly 同作用域、声明在其后）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 设备地址/尺寸/实例数）
 * @param rg 场景 registry（只读 Camera / RenderExtent context）
 */
export void runRtgiProbe(RtgiProbe& probe, const RtAssembly& rtAssembly, entt::registry& rg);


/**
 * RTGI 批 2 刀 5：门开时跑一次启动期 SH9 探针网格烘焙（形式 1 的缓存本体，**零消费者**——
 * 不接光照、不改任何 frag、不动渲染图；brief → `git:docs/rtgi批2_场景TLAS.md` §1.11）。从
 * `RtAssembly` 取 TLAS 设备地址/尺寸/实例数，从 registry 取逐实例 baseColor（决定 C 的颜色
 * 来源 = `view<MeshRef, MaterialRef>` → `AssetTable::getMaterial`，与闭式侧读的
 * `kdx/data/presets/procedural_presets.lua` 同一来源），从 RuntimeConfig 取网格参数（决定 F），
 * 喂给 `RtgiBake::run`。门关 = 调用点整条不进（零分配零 shader object 零命令）。
 *
 * 🔴 调用时序契约：`buildSceneTlas` **之后**（烘焙吃 TLAS 设备地址；与 `runRtgiProbe` 互不
 * 依赖，同段先后无契约）。失败 → **抛** std::runtime_error（与探针同一条启动期 fail-fast：
 * 门是显式打开的，烘不出网格就是坏了，不许静默降级成"没烘"）。
 * @param bake 烘焙器（调用方保证其存活期；须与 rtAssembly 同作用域、声明在其后）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 设备地址/尺寸/实例数）
 * @param rg 场景 registry（只读 view<MeshRef, MaterialRef>）
 * @param assets 资产表（材质 baseColor 的单一数据源）
 * @param uploaded CPU 模型列表（方案 A：自发光发射样本采样的 `GltfPrimitive::vertices` 来源）
 * @param runtime 运行配置（`rtgi.grid` 网格参数，决定 F；自发光 scale/range/门位）
 * @param skyHdr 环境 HDR 路径（= `scene.lua` 的 `environment.hdr`；债-172 miss 回落的天空表）
 * @param tMax 射线远界（= `Camera::farPlane`，与刀 4 探针同源）
 * @return true = 自发光门开且有发射样本（方案 A 已前置并入 F0，调用方据此点亮
 *         `emissiveBakeConsume` / `volumeIncludesEmissive`）；false = 门关或无样本
 */
export bool runRtgiGridBake(RtgiBake& bake, Knodax::DeviceContext& vkDevice,
	Knodax::Resources& vkResources, std::optional<RtgiSpecularBake>& specularBake,
	const RtAssembly& rtAssembly, entt::registry& rg, AssetTable& assets, const UploadedAssets& uploaded,
	const RuntimeConfig& runtime, const std::string& skyHdr, float tMax);


/**
 * RTGI 表面探针（阶段 1）：门开（`rtgi.surface_probes`；RT 设备能力是硬前置）时跑一次
 * 启动期播种 pass——网格 AABB 内密格点射线追 TLAS，命中表面点解顶点几何法向，去重后落
 * `rtgi_surface_probes.bin`（**只播种不消费**：不接光照、不改任何 frag、不动渲染图）。
 *
 * 🔴 **门关态连 `RtgiSurfaceProbe` 对象都不构造，且判门在本函数内**（`runRtGt` 先例的两条理由
 * 原样成立）：① "门关 = 这条路上一个字节都没执行过"由这条路的入口自己保证，不靠调用点记得
 * 加 `if`；② main() 的认知复杂度已贴上限。故本函数吃 `std::optional<RtgiSurfaceProbe>&` 并
 * 自己 emplace；门关 = 恒空 optional（零分配零 shader object 零 dispatch，出厂锚逐位不变的
 * 构造性保证）。
 *
 * 播种盒 = 场景实体（`view<MeshRef, Transform, CullSphere>`）的**绝对层**并集 AABB，经
 * `toRelative(·, rtAssembly.rtOrigin())` 换成 RT 原点空间（债-164，与 `gridParamsFrom` 同一条
 * 路）；实例几何表与烘焙 M1 **同一份**（`collectRtgiInstanceGeometries`）。
 * 🔴 调用时序契约：`buildSceneTlas` **之后**（吃 TLAS 设备地址与 RT 原点）。
 * 失败 → **抛** std::runtime_error（与探针同一条启动期 fail-fast：门是显式打开的，播不出
 * 探针就是坏了，不许静默降级成"没播"）。
 * @param probe 播种器持有者（**声明在 main 的外层作用域**、本函数只负责填它——生命周期红线：
 *   它的 4 块 GPU buffer 不得在比渲染结束更早的作用域尾析构；门关态恒空）
 * @param device 设备层（门位 `rtgiEnabled()` + 构造入参）
 * @param resources 资源层（构造入参）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 设备地址/尺寸/实例数/RT 原点）
 * @param rg 场景 registry（只读 view<MeshRef, Transform, CullSphere> + Camera）
 * @param assets 资产表（实例几何表 = 顶点池 BDA 的单一数据源，与烘焙同一份）
 * @param runtime 运行配置（门位 `rtgiSurfaceProbes`）
 */
export void runRtgiSurfaceProbe(std::optional<RtgiSurfaceProbe>& probe,
	Knodax::DeviceContext& device, Knodax::Resources& resources, const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const RuntimeConfig& runtime);


/**
 * RTGI 表面探针（阶段 2）：门开（与阶段 1 **同一道门** `rtgi.surface_probes`）时跑一次启动期
 * SH9 烘焙——吃阶段 1 的**内存**探针表（🔴 不从 `rtgi_surface_probes.bin` 读回：文件是判据载体、
 * 内存表才是真相源，读回 = 第二个真相源），每探针沿网格烘焙同一份 golden 方向序列（高档 4R）追
 * TLAS 累加 SH9，落 `rtgi_surface_probe_cells.bin`（**只烘焙不消费**：不接光照、不改任何 frag、
 * 不动渲染图；判据 = 工具侧 DC 分位对照体探针 + 朝上/朝侧分离）。
 *
 * 🔴 **门关态连 `RtgiSurfaceBake` 对象都不构造，且判门在本函数内**（`runRtgiSurfaceProbe` 同型：
 * 门关 = 恒空 optional，零分配零 shader object 零 dispatch——出厂锚与三枚门关锚逐位不变的构造性
 * 保证）。门开但阶段 1 没跑 / 探针表为空 = **抛**（显式开的门不许静默降级成"没烘"）。
 *
 * 🔴 调用时序契约：`runRtgiSurfaceProbe` **之后**（读它的内存表——这是本函数唯一的时序依赖）。
 * 三张逐实例表与体烘焙**同一份装配层数据**（collect* 三件套）；🔴 不再调
 * `collectRtgiMaskAlphaMaps`——它**搬空**资产表 alpha 平面且体烘焙已先跑（本 pass 不做 alpha
 * 自检：同 shader 同表，已由体烘焙每次启动自检覆盖；MASK 拒绝计数仍进汇总行当阳性锚）。
 * @param bake 烘焙器持有者（**声明在 main 的外层作用域**、本函数只负责填它——生命周期红线：
 *   它的 15 块 GPU buffer 不得在比渲染结束更早的作用域尾析构；门关态恒空）
 * @param probe 阶段 1 播种器（读其内存探针表；门开时调用方保证已 run）
 * @param device 设备层（门位 `rtgiEnabled()` + 构造入参）
 * @param resources 资源层（构造入参）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 设备地址/尺寸/实例数）
 * @param rg 场景 registry（只读 view<MeshRef, MaterialRef/Transform> + Camera）
 * @param assets 资产表（三张逐实例表的数据源，与烘焙同一份）
 * @param runtime 运行配置（门位 `rtgiSurfaceProbes`；射线预算 = `rtgiGridRaysPerProbe` × 4 同体烘焙高档）
 * @param scene 场景配置（`environment.hdr` = 天空回落表输入，与体烘焙同张 env）
 */
export void runRtgiSurfaceBake(std::optional<RtgiSurfaceBake>& bake,
	std::optional<RtgiSurfaceProbe>& probe, Knodax::DeviceContext& device,
	Knodax::Resources& resources, const RtAssembly& rtAssembly, entt::registry& rg,
	const AssetTable& assets, const RuntimeConfig& runtime, const SceneConfig& scene);


/**
 * RTGI 表面探针（阶段 3，**消费端**）：门（`rtgi.surface_probes_consume`，默认 false）开时把
 * 阶段 1 的**内存**探针表 + 阶段 2 的**内存** SH9 cells 建成消费端查找结构（哈希格 + 记录表 +
 * 格参数，`rtgi_surface_consume::buildSurfaceConsumeLookup`），装进 binding 48..51
 * （`Resources::installRtgiSurfaceBuffers`），并点亮 scene data `surfaceParams.x`
 * （`RtgiGridTuning::surfaceConsume`）⟹ light/transparent 的 GI 项改走表面查找。
 *
 * 🔴 **判门在本函数内**（门关 = 直接返回、零分配零描述符写——四枚截图锚逐位不变的构造性保证）。
 * 🔴 **响亮失败，不静默回落**（consume 门的语义 = 显式授权）：`rtgi.surface_probes` 关
 * （点名那枚门）/ 上游 optional 或内存表为空 / 体网格不可消费（回退目标不在场）
 * / 建表或装表失败 —— 任一都**抛**。回落 = 图看起来正常但 GI 来源不明，本仓反复踩的假绿形态。
 *
 * 🔴 调用时序契约：`runRtgiSurfaceBake`（读它的内存 cells）与 `runRtgiGridBake`（对账
 * `RtgiGridTuning::consume`）**之后**。启动期一次性（表随进程，换表 = 重启）。
 * @param resources 资源层（装表落点；buffer 随其生命周期——生命周期红线）
 * @param rg 场景 registry（读写 ctx `RtgiGridTuning`）
 * @param runtime 运行配置（门位 `rtgiSurfaceProbesConsume` / `rtgiSurfaceProbes`）
 * @param probe 阶段 1 播种器（读其内存探针表；门开时调用方保证已 run）
 * @param bake 阶段 2 烘焙器（读其内存 cells；同上）
 */
export void runRtgiSurfaceConsume(Knodax::Resources& resources,
	entt::registry& rg, const RuntimeConfig& runtime,
	const std::optional<RtgiSurfaceProbe>& probe, const std::optional<RtgiSurfaceBake>& bake);


/**
 * GT 同探针 direct 的**表面探针档**（阶段 3 判据输入）：双门（`rtgi.reference && rtgi.surface_probes`）
 * 都开时，把 `RtGtProbe` 的探针坐标换成阶段 1 的**内存**表面探针集（🔴 RT 原点空间，零原点算术——
 * 内存表本来就在那，减原点只发生在「从 .bin 读回」那条被明令禁止的路上：文件是绝对空间，
 * 内存表是 RT 原点空间，消费内存表连一次减法都不需要），追同两条采样表，落
 * `rt_gt_probe_direct_surface.bin`（`GtProbeSource::Surface`；**不覆盖**体探针那份既有判据输入）。
 *
 * 🔴 **门关态连 `RtGtProbe` 对象都不构造，且判门在本函数内**（`runRtGt` / `runRtgiSurfaceProbe`
 * 同型）：任一门关 = 直接返回、零构造零分配零 dispatch、日志零行（门关阳性锚 =
 * `rt_gt_probe_direct_surface.bin` 不生成 + 日志无 `rtgt probe[surface]` 行）。
 * 双门开但天空项为空 / 播种器为空 / 探针表为空 = **抛**（显式开的门不许静默降级成"没追"）。
 *
 * 三张表与体探针那次 run **同一把尺子**：天空表 = `RtGtSky` 真正上传过的那份（消费同一记录）；
 * golden 方向表与颜色表 = 与 `runRtGt` 逐字同式的纯函数重算（`gridGoldenRay` /
 * `collectRtgiInstanceColors`，两次调用点之间 registry 不变 ⟹ 逐位相等，不是"两份实现看起来一样"）。
 * 🔴 调用时序契约：`runRtGt`（天空项）与 `runRtgiSurfaceProbe`（内存表）**之后**。
 * 失败 → **抛** std::runtime_error（启动期 fail-fast，同其余 GT 段）。
 * @param sky 天空项持有者（读其采样表；`rtgi.reference` 门开时调用方保证已 run）
 * @param probe 阶段 1 播种器（读其内存探针表；`rtgi.surface_probes` 门开时调用方保证已 run）
 * @param device 设备层（门位 `rtPipelineEnabled()` + 构造入参）
 * @param resources 资源层（构造入参）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 句柄）
 * @param rg 场景 registry（只读 Camera + 颜色表视图）
 * @param assets 资产表（颜色表数据源，与烘焙/体探针档同一份）
 * @param runtime 运行配置（门位 `rtgiSurfaceProbes` + 方向表档位 `rtgiGridRaysPerProbe`）
 */
export void runRtGtProbeSurface(std::optional<RtGtSky>& sky,
	std::optional<RtgiSurfaceProbe>& probe, Knodax::DeviceContext& device,
	Knodax::Resources& resources, const RtAssembly& rtAssembly, entt::registry& rg,
	const AssetTable& assets, const RuntimeConfig& runtime);


/**
 * 启动期**光追离线 pass 的依赖序**（`buildSceneTlas` → 探针 → 网格烘焙 → GT → 表面探针
 * 阶段 1/2/3 → GT 表面档），自 `main()` 搬出。**纯搬移零行为变化**：八步的先后与各步的
 * 门判据一个都没动。
 *
 * 为什么要有这个聚合（缝 = 生命周期阶段，不是"main() 满了找块地方塞"）：这一串是一个整体
 * ——「TLAS 装配 + 只消费 TLAS 的离线 pass」，失效形态是顺序错/门判错/上游为空还往下喂，
 * 与 `main()` 剩下的「进程怎么活起来」不同轴。直接触发条件 = `main()` 实测 **120/120**
 * 代码行贴线（实时单帧消费那一刀为 binding 52 领槽加两行顶满的），按项目硬规矩拆到有余量。
 * 🔴 五条时序契约与"门判据为什么除两条 rtgiEnabled 外不住本函数"逐条在定义处文件头
 * （`main_rtgi_boot.cppm`）。
 *
 * 参数名与 `main()` 的局部对象**逐字同名**，为的是让搬移可被 diff 直接验成无损（不改一个字符）。
 * @param vkDevice    设备层（两条 `rtgiEnabled()` 判据 + 各 run* 的构造入参）
 * @param vkResources 资源层（各 run* 的构造入参）
 * @param rtAssembly  已 `buildSceneBlas` 的装配表（本函数内 `buildSceneTlas` 填它）
 * @param registry    场景 registry（读 MeshRef / Camera；写 `RtgiGridTuning::consume`）
 * @param assetTable  资产表（烘焙/探针/GT 的颜色与几何数据源，同一份）
 * @param configs     启动配置（`runtime` 的门与网格参数 + `scene.environment.hdr` 的天空源）
 * @param rtgiProbe   刀 4 探针持有者（门开才构造内容）
 * @param rtgiBake    刀 5 网格烘焙持有者（🔴 必须比返回后的 `RenderBackEnd` **活得久**——
 *                    ReSTIR 生产段的节点体把它的槽号烘进了 shader object；契约在调用点的声明序）
 * @param rtGt rtGtSky rtGtBounce rtGtPixel GT 刀 6 的四个持有者（门关 = 保持空 optional）
 * @param rtgiSurfaceProbe rtgiSurfaceBake 表面探针阶段 1/2 的持有者
 */
export void runRtgiStartupPasses(Knodax::DeviceContext& vkDevice, Knodax::Resources& vkResources,
	RtAssembly& rtAssembly, entt::registry& registry, AssetTable& assetTable,
	const UploadedAssets& uploaded, const StartupConfigs& configs, RtgiProbe& rtgiProbe,
	RtgiBake& rtgiBake, std::optional<RtgiSpecularBake>& rtgiSpecularBake,
	std::optional<RtGt>& rtGt, std::optional<RtGtSky>& rtGtSky,
	std::optional<RtGtBounce>& rtGtBounce, std::optional<RtGtPixel>& rtGtPixel,
	std::optional<RtgiSurfaceProbe>& rtgiSurfaceProbe,
	std::optional<RtgiSurfaceBake>& rtgiSurfaceBake, bool diRasterDecorated);

/**
 * 静态点光八面体阴影图集（docs/raster_di_plan.md 阶段 2 批 2B）的启动期烘焙接线：
 * 从 registry 收集灯记录、对场景静态 mesh/transform 做 FNV-1a 64 指纹，取
 * `RtgiBake::traceSlots()->tlas` 与 `RtAssembly::rtOrigin()` 调 `runStaticPointShadowBake`
 * （缓存命中/GPU 烘焙/装槽全在 kdxgfx 那一侧）。定义在分区 main:static_point_shadow。
 * 🔴 只由 `runRtgiStartupPasses` 在 `diRasterDecorated=true`（`di.raster` 落图）时调用；
 * `di.restir` 不调 ⟹ 保持 fallback 占位、运行期零开销。
 * @param vkDevice    设备层（烘焙提交 + 资源装配）
 * @param vkResources 资源层（binding 82/83/84 三槽）
 * @param rg          场景 registry（只读 Light / MeshRef / Transform）
 * @param rtAssembly  已 buildTlas 的装配表（rtOrigin / TLAS 空间）
 * @param rtgiBake    网格烘焙（TLAS 堆槽的唯一来源 = traceSlots()->tlas）
 * @param assets      资产表（MeshAsset::geometryHash / triangleCount / vertexCount）
 * @throws std::runtime_error TLAS 槽缺失或烘焙/装槽失败（启动期 fail-fast）
 */
export void runStaticPointShadowStartupBake(Knodax::DeviceContext& vkDevice,
	Knodax::Resources& vkResources, entt::registry& rg, const RtAssembly& rtAssembly,
	const RtgiBake& rtgiBake, const AssetTable& assets);


/**
 * RTGI GT 刀 6-A：门开（`rtgi.reference`）时跑一次启动期 **RT pipeline** 追射线。从 registry ctx
 * 取相机（`Camera` 的绝对层 position/target/fov + farPlane），从 `RtAssembly` 取 TLAS 句柄与实例数，
 * 喂给 `RtGt::run`。门关 = **`gt` 保持空 optional、本函数直接返回**（零分配零 pipeline 零命令）。
 *
 * 🔴 **门关态连 `RtGt` 对象都不构造，且判门在本函数内**（不在 main 的调用点上）：
 *  ① GT 是引擎里第一处经典 descriptor set / 第一枚 `VkPipeline`，"门关 = 这条路上一个字节都没
 *     执行过"应当由**这条路的入口自己**保证，而不是靠调用点记得加 `if`——漏一次就静默破线，
 *     而破线的症状是三枚出厂截图锚漂移，得从图像反推；
 *  ② main() 的认知复杂度已贴上限（实测再加两个分支就 16 > 15 被 style-check 点名）。
 * 两个理由指向同一个落点，故本函数吃 `std::optional<RtGt>&` 并自己 emplace。
 *
 * 🔴 射线入参照**字面抄** `runRtgiProbe`：两条派发路径必须吃同一批射线，否则对拍的不是派发路径
 * （网格默认值也同源于 `kProbeWidth`/`kProbeHeight`，见 `RtGtInput` 的字段注释）。
 * 🔴 调用时序契约：`buildSceneTlas` **之后**（GT 吃 TLAS 句柄）；与 `runRtgiProbe` 互不依赖，
 * 但**排在它之后**是刻意的——两份 hits 的落盘与两行汇总在日志里同序出现，对拍时好并排读。
 * 失败 → **抛** std::runtime_error（与探针同一条启动期 fail-fast：门是显式打开的，追不出命中
 * 就是坏了，不许静默降级成"没追"）。
 * 刀 6-B 起本函数还跑**探针天空项**（`RtGtSky`）：同一道门、同一个时序（TLAS 之后），
 * 多一份输入——`RuntimeConfig` 的网格参数与 `SceneConfig` 的环境 HDR 路径。两者都从 main
 * 已有的配置对象取，不新开配置键。
 *
 * @param gt GT 持有者（**声明在 main 的外层作用域**、本函数只负责填它——AGENTS 生命周期红线：
 *   GT 的 6 块 GPU buffer 不得在比渲染结束更早的作用域尾析构；门关态恒空）
 * @param sky 天空项持有者（同一条生命周期红线：8 块 GPU buffer + 一套 RT 管线对象）
 * @param bounce 命中面项持有者（刀 6-C；九块 GPU buffer + 一套 RT 管线对象）
 * @param pixel 逐像素直接辐照度持有者（RPC `/gt-direct` 的 GPU 端；表 + 一套 RT 管线对象）。
 *   本函数只负责 `prepare`（上传表 + 建管线），真正的像素 run 由 RPC 在帧边界触发。
 * @param device 设备层（门位 `rtPipelineEnabled()` + GT 构造入参）
 * @param resources 资源层（GT 构造入参）
 * @param rtAssembly 已 `buildTlas` 的装配表（读 TLAS 句柄与实例数）
 * @param rg 场景 registry（只读 Camera context + `view<MeshRef, MaterialRef>` 颜色表）
 * @param assets 资产表（命中面颜色表 = 材质 baseColor 的单一数据源，与烘焙同一份）
 * @param runtime 运行配置（`rtgi.grid` 探针网格参数 + 每探针射线数档位）
 * @param scene 场景配置（`environment.hdr` = 天空项积分的 env 原图）
 */
export void runRtGt(std::optional<RtGt>& gt, std::optional<RtGtSky>& sky,
	std::optional<RtGtBounce>& bounce, std::optional<RtGtPixel>& pixel,
	Knodax::DeviceContext& device, Knodax::Resources& resources, const RtAssembly& rtAssembly,
	entt::registry& rg, const AssetTable& assets, const RuntimeConfig& runtime,
	const SceneConfig& scene);

}  // namespace Knodax
