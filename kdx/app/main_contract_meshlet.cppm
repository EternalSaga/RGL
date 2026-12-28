module;
// main 接口分片（main:contract_meshlet）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_meshlet;
import kdxvk;
import :contract_assets;
import kdxstd;
import kdxentt;
import :contract_graph_types;
import :contract_tlas_slots;
import scene_config;
import runtime_config;
import vk_device;
import vk_resources;
import vk_swapchain;
import vk_renderer;
import scene_data;
import sampler_library;
import render_target_cache;
import asset_table;
import meshlet_asset;
import meshlet_ranges;
import meshlet_lod;
import meshlet_geometry;
import shader_registry;
import gltf_loader;
import meshlet_cull_service;
import meshlet_shadow_args;
import vk_indirect_commands;
import rt_assembly;

namespace Knodax {


/**
 * 簇化轴 ★1-a1ii-α：4 个簇 buffer 的 descriptor heap 槽号（装配层启动期领号一次，
 * 烘进 meshlet 管线条目的固定 binding 17-20；docs/mdi_plan.md §10.2「全局单例进固定
 * binding」）。字段序 = binding 升序（17/18/19/20）。
 *
 * ★1-a2-i 追加 `clusterVisible`（binding 21）：逐簇可见标志的槽号，**由 `MeshletCullService`
 * 领**（compute binding 3 与 mesh binding 21 同槽 ⟹ 读写两侧天然一致）。🔴 它不是「门
 * `meshlet.cull` 开才有」的可选槽——mesh SPV 只有一份、binding 21 无条件声明，门关时描述符
 * 照样必须有效（内容 = 全 1 = 全可见），所以它的生命周期跟着 `meshlet.assets` 走，不跟 cull。
 */
export struct MeshletBindingSlots {
	uint32_t vertexPool = 0;  ///< binding 17：顶点池（48B/顶点 ModelVertex 契约）
	uint32_t clusters = 0;    ///< binding 18：簇描述表（44B/条 DiskCluster）
	uint32_t tris = 0;        ///< binding 19：扁平 u8 三角索引流
	uint32_t remap = 0;       ///< binding 20：扁平 u32 顶点重映射流
	uint32_t clusterVisible = 0;  ///< binding 21：逐簇可见标志（★1-a2-i，MeshletCullService 的槽）
};


/**
 * 簇化轴的两个 **GPU 侧服务**持有者（★M-1a 起；🔴 装配层里那个变量的声明序 = 本结构的生命周期
 * 契约，见 `wireMeshletOverlay` 的 @return）。
 *
 * 为什么合成一份而不是两个 `auto`：`main()` 的代码行数已顶到红线（120），而两格的所有权规则
 * **完全相同**（都要比 Renderer 活得久）、时序却不同（cull 服务在注册**前**建、行表载体必须
 * 在注册**后**建 = 它要读选级表这个生效事实）。⟹ 一次装配出两格，各自在能算出闭式的那一刻填，
 * 而不是为第二格再要一行声明。
 *
 * ⚠ 两格都可以是 nullptr（门关 / 无产物 / 多产物回落 / 生效事实没成立）；「nullptr 是不是
 * 应该出声」由各接线函数自己判读（配置说开了而没跑 = 空开关，本项目反复踩的形态）。
 */
export struct MeshletAssembly {
	std::unique_ptr<MeshletCullService> cullService;       ///< ★1-a2-i 逐簇剔除的 GPU 载体
	std::unique_ptr<MeshletShadowArgsService> shadowArgs;  ///< ★M-1a 真 MDI 行表的 GPU 载体（零消费者）
	/** ★1-a1ii-α 的 4+1 簇 buffer heap 槽快照（★M-1b：第⑤步烘 MDI 条目要复用 binding 17-20，
	 *  而 slots 的产地在 `wireMeshletOverlay` 的局部——nullopt = 门关 / 无产物 / 多产物回落，
	 *  与 `bakeShadowMeshletEntries` 的早退判据同一个事实）。 */
	std::optional<MeshletBindingSlots> bindingSlots;
};


/**
 * 簇化轴 ★1-a1ii-α：影子叠加装配总入口 = ① 簇 buffer 描述符接线（领 4 个 Runtime 段
 * heap 槽 + 把 `MeshletGeometryStore` 四段 BDA 写成 storage buffer 描述符，binding
 * 17-20 固定；ensureIzbSlots fallback 同法 host 直写，单份产物前提与多产物回落 →
 * 定义处注释）→ ② `meshlet.mode != "off"` 时为**有簇产物的模型**逐 primitive 烘叠加管线条目
 * （与 bakePipelineEntries 同风格派生 = resolvePrimitiveSpecName 同一函数 = 同 frag；
 * addMeshletEntry 按纹理集去重）写回资产表 meshletPipelineIndex。
 *
 * 调用序契约 = `bakePipelineEntries` / `addDiagnosticCloneEntries` 之后（meshlet 条目
 * modelEntry=false 且晚于克隆调用 = picking/highlight 重放天然跳过）、`assembleBackEnd`
 * 之前；三个 sampler/RT 槽经各自幂等 ensure 重取 = 与模型条目同号。门关
 * （meshletAssets=false）= 连槽号都不领、一条条目都不建（逐位不变构造性成立）。
 * 🔴 P4：`meshlet.mode = "off"`（出厂默认）时叠加/取代条目**两个消费者都不在** ⟹ 整段不烘
 * （实测省 1.12 s）；`meshlet.cull = false` 时剔除服务的 compute shader object 也不建
 * （可见标志 buffer 与槽仍建，binding 21 无条件声明）。两者都不改画面。
 * @param cfg 运行配置（读 meshletAssets 门 + meshletInstrument 三态 SPV 变体位：
 *   offset = 阳性对照（判据 3），tint = ★0.5-b2 双臂阳性对照（债-129 S2 起一枚三值键，
 *   原 debug/tint 两布尔的让位规则已随合并消失）。
 *   🔴 债-105 起本键**只在 meshlet.mode = "overlay" 档**才被采纳——变体烘进的是原位取代
 *   共用的那批条目，叠加档不开也能改条目 = 诊断渗进产品路 ⟹ 不在档时强制 base + 偏离默认才 warn）
 * @param sceneData scene data 服务（★1-a2-i：`MeshletCullService` 要它的槽号与 buffer 句柄）
 * @return 簇化轴的 GPU 侧服务持有者 `MeshletAssembly`（★M-1a 起两格）：
 *   · `cullService`（★1-a2-i）= 逐簇视锥剔除服务；门不开 / 无产物 / 多产物回落 = nullptr。
 *     🔴 **构造判据是 `meshlet.assets` 而不是 `meshlet.cull`**——mesh SPV 只有一份、binding 21
 *     无条件声明 ⟹ 标志 buffer 与它的描述符在门关时也必须存在（内容 = 全 1 = 全可见）。
 *     「门开但要不要 dispatch」是另一件事，归 `wireMeshletCull`；`meshlet.cull = false` 时
 *     服务里的 compute shader object 不建（P4，启动期省一次 vkCreateShadersEXT）。
 *   · `shadowArgs`（★M-1a）**本函数恒留空**：行表载体的每段行数上界要读注册**之后**才 emplace
 *     的选级表（生效事实），填它的时机 = `wireMeshletPostRegistration` 第四步。
 *   🔴 所有权必须落到装配层里**先于 Renderer** 声明的变量（两格都持 GPU buffer，Renderer 只
 *   持裸指针；AGENTS 生命周期红线：块尾析构 = 帧循环里读到已销毁的 VA）。
 */
export MeshletAssembly wireMeshletOverlay(
	Resources& resources, DeviceContext& device,
	const MeshletGeometryStore& meshletGeometry, const UploadedAssets& uploaded,
	const SceneConfig& scene, ShaderRegistry& pipelines, AssetTable& assets,
	SamplerLibrary& samplers, RenderTargetCache& rtCache, const RuntimeConfig& cfg,
	SceneDataService& sceneData, std::optional<uint32_t> transmissionColorSlot,
	std::optional<uint32_t> pointShadowSlot);


/**
 * ★M-1a（docs/mdi_plan.md §19.5）：真 MDI 阴影段**行表 GPU 载体**的接线（零消费者，一条 draw 都不接）。
 * **调用点 = `wireMeshletPostRegistration` 第四步**（要读它 emplace 的 `MeshletShadowLodTable`
 * = 「阴影簇路径真生效」的事实），产物落进 `MeshletAssembly::shadowArgs`（🔴 声明序先于
 * Renderer = 析构序在其后；本服务持一张 GPU buffer，AGENTS 生命周期红线）。
 *
 * 建不建 = 宿主条件 `meshlet.assets` + `meshlet.shadow_lod ≥ 0` + 选级表在 ctx；门关 =
 * **连号都不领**（先例 `wireMeshletBindings`）。🔴 生效条件里**不含** `meshlet.mdi_shadow`
 * （§19.6 挂号那条：载体与「改用 MDI 形态」是两件事，后者才选 SPV 变体 / 选条目）。
 * @param registry 场景 registry（🔴 必须**实体注册之后**：读选级表这个生效事实）
 * @return 载体服务；门关 / 阴影簇路径未生效 / 每段行数上界为 0 = nullptr
 */
export std::unique_ptr<MeshletShadowArgsService> wireMeshletShadowArgs(entt::registry& registry,
	Resources& resources, DeviceContext& device, const RuntimeConfig& cfg);


/**
 * ★M-1b（docs/mdi_plan.md §19.2 D2 / §19.5）：真 MDI 阴影段的**条目烘焙 + 资产回填 + 生效标记**
 * （定义在 `main:meshlet_mdi`，与上一步的载体接线同分区）。
 * **调用点 = `wireMeshletPostRegistration` 第五步**（🔴 紧跟 `wireMeshletShadowArgs` 之后：条目
 * 要 `argSlot()` 的真值），而整个函数仍在 `assembleBackEnd` **之前**（DGC/GpuCull 的条目数快照
 * 口径 → 定义处头注释的雷 1 / 雷 2 逐条论证）。
 * @param registry 场景 registry（`MeshletMdiShadowActivation` 的 emplace 目标）
 * @param assembly 服务持有者（读第④步的 `shadowArgs` 与 α 的 `bindingSlots`）
 */
export void wireMeshletMdiShadowActivation(entt::registry& registry, ShaderRegistry& pipelines,
	const AssetTable& assets, MeshletAssembly& assembly, const RuntimeConfig& cfg,
	DeviceContext& device);


/**
 * 簇化轴 ★1-a2-i：逐簇视锥剔除的**生效开关**（`meshlet.cull` → Renderer 帧首 dispatch）。
 * **调用序契约 = `assembleBackEnd` 之后**（Renderer 已构造，与 `wireMeshletOverlayDepthCompare`
 * 同位同法），且**必须晚于** `wireMeshletPostRegistration`（第 ③ 步要读它 emplace 的
 * `MeshletSwitchOn`）。
 *
 * 四步：门关早退（零调用零日志）→ 服务缺位（多产物回落 / 无产物）时门开**出声**（配置说开而
 * 实际没跑 = 判据全绿而结论是假的，同 switch 的第二道机器护栏）→ 消费者缺位出声且不 dispatch →
 * setter + INFO 打印生效档。
 *
 * 🔴 第 ③ 步读的是 ctx 里的 `MeshletSwitchOn`（**生效**事实）而不是配置里的
 * `meshlet.mode = "switch"`（**意图**）：取代档有三条回落路（设备发射规格不够 / 非 cpu cull 档 /
 * 逐资产对账失败）都只
 * emplace 失败不写配置，读配置会让剔除在这些档下照跑而取代根本没发生 = 空转。判定只有一处的
 * 纪律同 `render_list_impl.cppm` 的 `meshletInPlace`。
 *
 * 🔴 门关的形态 = Renderer 成员恒 nullptr ⟹ 帧首**零新命令**（连 barrier 都不发）。逐位不变
 * 的构造性保证在这里，不在「dispatch 了但标志全是 1」。
 */
export void wireMeshletCull(Renderer& renderer, entt::registry& registry,
	const RuntimeConfig& cfg, MeshletCullService* cullService);


/**
 * 簇化轴 ★0.5-b2：共面双臂深度比较接线（`meshlet.coplanar` → Renderer 叠加段的动态
 * `depthCompareOp`）。**调用序契约 = `assembleBackEnd` 之后**（Renderer 已构造；与
 * `wireMeshletOverlay` 的「之前」契约互补，两步各自门早退）。
 *
 * 语义：off = 传 nullopt = 执行器**一条 setDepthCompareOp 都不发**（门关与 off 档的
 * 动态状态序列逐 bit 不变 = A1 判据的构造性保证）；equal/ne = 叠加那批 draw 的深度比较
 * 换成 eEqual/eNotEqual（只作用叠加 draw，pass 与旧路径状态不动）。
 *
 * 🔴 门开时 INFO 打印**生效**档（独立于图像的生效证据）：本批主判据 = 四臂截图哈希全同，
 * 若 coplanar 静默落回 off，四臂照样全绿 = 整批假绿——解析期 fail-fast 拦不住「Lua 里
 * 值写成裸标识符 = nil = 键缺失」这一种，故生效日志是第二道机器护栏。门关 = 零日志
 * （门关 grep meshlet = 0 的护栏）。
 * @param renderer 已装配的后端（setMeshletOverlayDepthCompareOp 目标）
 * @param cfg 运行配置（读 meshletAssets / meshletCoplanar 两字段）
 */
export void wireMeshletOverlayDepthCompare(Renderer& renderer, const RuntimeConfig& cfg);


/**
 * 「Renderer 装配后挂」三连（★M-1b；调用序契约 = assembleBackEnd 之后，main_impl 一次调用）：
 * coplanar 双臂 → 逐簇剔除生效档 → MDI 行表载体指针。成员函数各自的判据/出声口径不变，
 * 本入口只固定顺序与 main() 的行数预算（三行合一行；定义在 main:meshlets）。
 * @param registry 场景 registry（wireMeshletCull 读取代生效事实）
 * @param renderer 已装配的后端
 * @param cfg 运行配置
 * @param assembly 服务持有者（cullService / shadowArgs 裸指针的来源）
 */
export void wireMeshletRendererServices(entt::registry& registry, Renderer& renderer,
	const RuntimeConfig& cfg, MeshletAssembly& assembly);


/**
 * 簇化轴 ★1-a1ii-β-1：实体注册之后的簇轴装配合成一次调用（`main()` 已在 120 行代码
 * 红线，`wireSceneSpinContext` 同法抽 helper）= ① `wireClusterRangeTable`（簇区间表；★18-B2
 * 起同一个循环还建阴影远级联 LOD 选级表）→ ② `wireMeshletSwitch`（`meshlet.mode = "switch"`
 * 档落地）
 * → ③ `wireMeshletOverlayActivation`（债-105：`meshlet.mode = "overlay"` 档落地）。
 * 顺序契约内聚在定义处：区间表**先**建，
 * ② 的逐资产对账要读它的逐槽 l0Count；③ 只读配置 + 资产表里的**条目事实**。
 *
 * ② 的语义：`assets && mode = "switch"` 时，门开资产（有簇管线条目 + L0 簇数 > 0 + 非 blend）在主
 * opaque 段里由簇路径 draw **1:1 原位**顶掉旧 mesh draw（同 objectIndex / 同 pushData /
 * 同段内位置，只换管线条目与 task 数）。🔴 债-129 S2 起「同时清空 α 影子叠加段（互斥）」这句
 * **失效**——overlay/switch 合并成一枚三值 mode 后取代档的叠加段本就不存在，没有清空动作；
 * 三态语义与
 * 「为什么是原位而不是另开一段」→ `MeshletMode` 枚举注释；生效标记 = registry
 * ctx 里的 `MeshletSwitchOn`（存在即生效，消费者 = renderListSystem）。
 *
 * 两道**不生效**闸门（各自 warn 出声、保持旧路径，绝不静默半切）：
 *  · `diagnostics.cull_replay != "cpu"` → warn「mode = "switch" 在非默认 cull 档不生效」（gpu_sync 档
 *    的 opaque 段按候选表重放，段内换管线不在那条路上）；
 *  · 逐资产对账失败（有簇条目却无 L0 簇）→ warn 并停用（半切形态的画面可能逐位不变而结论假）。
 *
 * 🔴 门开且切档时 INFO 打印**生效**档（同 coplanar 的第二道机器护栏：主判据是截图哈希，
 * 开关静默不落地时哈希也可能全绿）。门关 = 零 ctx 零日志。
 *
 * ③ 的语义（**债-105**）：`mode = "overlay"` 档落地 = emplace `MeshletOverlayOn`，消费者 =
 * `collectMeshletOverlay` 的第五枚判据。生效条件**不含** `assets`（本档的宿主是叠加段自己），
 * 但 assets 关时条目没烘 ⟹ 该组合**合法但零条目可采**，按**事实**（有无资产带簇管线条目）
 * 出声，不静默空开关。
 *
 * 调用序契约 = `registerSceneEntities` 之后（三步都读 MeshRef）；与
 * `wireMeshletOverlayDepthCompare` 互不依赖。
 * @param registry   场景 registry（区间表与生效标记的 emplace 目标）
 * @param uploaded   已上传资产（区间表扫描输入）
 * @param meshlets   簇产物容器（区间表扫描输入）
 * @param assetTable 资产表（对账读 pipelineIndex / groupCount / meshletPipelineIndex）
 * @param cfg        运行配置（读 meshletAssets / meshletMode / meshletCoplanar）
 * @param device     设备上下文（**只读物理设备属性**：核对簇路径的发射规格，见 checkMeshletDeviceFit）
 * @param assembly   ★1-a2-i / ★M-1a：`wireMeshletOverlay` 装配出来的服务持有者（就地填两格）。
 *   `cullService` = 逐簇剔除服务，剔除项表扫出来后**就地上传**给它（同一处产出 cullBase 与
 *   items，分两处传 = 迟早漂）；`shadowArgs` = 本函数**第四步**新建的 MDI 行表载体（🔴 只能
 *   在这里建：它的每段行数上界要读第三步 emplace 的选级表 = 生效事实）。
 * @param pipelines  ★M-1b：管线表（第五步烘真 MDI 条目 + 逐资产回填的目标，
 *   `addShadowMeshletMdiEntry` 的槽号读 `assembly.shadowArgs->argSlot()`——时序接缝的解法
 *   是「条目烘焙排在载体建成之后（第⑤步）」而不是领槽前移，理由与雷 1/雷 2 的快照分析
 *   → wireMeshletMdiShadowActivation 头注释；本函数整体仍在 `assembleBackEnd` **之前**）。
 */
export void wireMeshletPostRegistration(entt::registry& registry, const UploadedAssets& uploaded,
	const MeshletAssetStore& meshlets, const AssetTable& assetTable, ShaderRegistry& pipelines,
	Resources& resources,
	const RuntimeConfig& cfg, DeviceContext& device, MeshletAssembly& assembly);


/**
 * 材质渲染模式 → 管线规格名派生的 **GltfPrimitive 适配层**（★1-a1ii-α 起 bakePipelineEntries 与
 * bakeMeshletEntries **共用**——叠加与本体必须走同一映射，否则 frag 静默接错；原为
 * bakePipelineEntries 内 lambda，抬出 = 单一真相源）。
 * 只搬 `prim.renderMode`（数值通道）/ `alphaModeBlend` / `transmission`；`prim.style` 只是显示标签。
 * 🔴 判据本体不在这里，在 `scene_config` 的 `resolvePipelineSpecName`（含 blend 走透明族的护栏）——
 * 本函数只把 prim 的三个字段搬过去。为什么搬：main 的 CXX_MODULES FILE_SET 只有可执行文件能
 * import，判据住在这里就**写不出单测**（透明混合管线刀1 实测撞到此墙）。
 */
export std::string resolvePrimitiveSpecName(const SceneConfig& scene, const GltfPrimitive& prim);


/**
 * 簇化轴 ★1-a1i：把簇产物的**逐 prim 簇区间**落到 per-objectSlot 表（registry ctx
 * `ClusterRangeTable`），供 renderListSystem 每帧搬进 `SceneFrameData::clusterRanges`
 * → scene data 尾区 `ObjectClusterRange` 表（@724224，stride 16）。
 *
 * **调用序契约 = `registerSceneEntities` 之后**：落表要读 `MeshRef{asset, objectSlot}` 与
 * `NextObjectSlot`，两者都在实体注册时才成形。区间本身来自
 * `meshlet_ranges::scanClusterRanges`（扫产物 groups，校验 §10.1 四条结构不变量）。
 *
 * 门 `meshlet.assets` 关 = 首行返回、ctx 不建条目 ⟹ 执行器把该区写成**全 0**（逐位不变）。
 * 门开但扫描/对账失败 = WARNING + 该模型回落现行路径（簇产物是可选加速资产，不砖引擎）。
 *
 * ★18-B2 起**同一个 MeshRef 落表循环还建第二张表**：阴影远级联 LOD 选级表
 * `MeshletShadowLodTable`（registry ctx，存在即生效）。前置三步 = 门（`meshlet.shadow_lod < 0`
 * = 零 ctx 零日志）→ 设备发射规格闸门（warnIfMeshletDeviceUnfit，理由同 β-1）→ 同一份扫描
 * 逐模型 `scanMeshletLod`；后置两步 = 逐资产对账（`auditMeshletSwitch` 形态，「半切」挡在
 * 生效之前）+ Σtask/派发上限机器对账 + emplace + INFO（§18.6 判据 6 的常驻输出）。任一步
 * 不过 = **不 emplace**（阴影全走旧路径，与门关逐位相同）；LOD 停用不连坐 ClusterRangeTable。
 * 定义在 main:meshlet_tables（区间表 + 那个落表循环）；**LOD 那三步的扫描/对账/日志本体在
 * main:shadow_lod**（★18-B2 近级分立后按职责拆出：近/远两档 D 让选级表要逐产物扫两遍，
 * 而区间表那半区一行都不改 → 该文件头）。
 * @param registry 已注册实体的 registry（读 MeshRef / NextObjectSlot，写 ctx）
 * @param assets 上传产物（`models[].file` 与 `meshlets` 同源；`assetIds` 与 prim 下标对齐）
 * @param meshlets 簇产物容器（★0-b2；门关 = 空）
 * @param meshletAssets 门 `runtime.lua meshlet.assets`（关 = 一行都不走）
 * @param meshletCull 门 `runtime.lua meshlet.cull`（★1-a2-i；关 = 不建剔除项表、cullBase 保持 0
 *        ⟹ scene data 该区与 β-1 逐位同，构造性保证不靠"读了但结果一样"）
 * @param cullService 逐簇剔除服务（★1-a2-i，可空 = 多产物回落）。门开时把刚扫出的剔除项表
 *        **就地**上传给它——cullBase 与 items 必须同生共死，分两处交出去迟早漂
 * @param assetTable 资产表（★18-B2 逐资产对账读 shadowPipelineIndex / shadowMeshletPipelineIndex）
 * @param cfg 运行配置（★18-B2 读 meshletShadowLod / meshletShadowLodNear / meshletShadowLodFallback）
 * @param device 设备上下文（★18-B2 只读物理设备属性：发射规格 + maxMeshWorkGroupCount.x 上限）
 */
export void wireClusterRangeTable(entt::registry& registry, const UploadedAssets& assets,
								  const MeshletAssetStore& meshlets, bool meshletAssets, bool meshletCull,
								  MeshletCullService* cullService, const AssetTable& assetTable,
								  const RuntimeConfig& cfg, const DeviceContext& device);


/**
 * ★18-B2 阴影簇路径**选级表**的逐模型扫描产物（跨分区共享：定义在此 = `main:meshlet_tables` 的
 * 落表循环与 `main:shadow_lod` 的扫描/对账两边都要吃它，先例 = 下面 `MeshletDeviceFit`）。
 *
 * 它是「模型视图」（一个产物一份选级），与 `MeshletShadowLodTable` 的「实例视图」（一个
 * objectSlot 一份）对账 = §18.6 判据 6；两边的 Σ簇数**同口径 = 远级 + 近级都算**，只算一侧
 * 会让「另一侧字段落漏」变成两边同时少一份、对账恒真的假绿。
 * 🔴 指针字段全部指向 `byFile` / `nearByFile` 的节点元素（std::map 不搬家），别换成 vector。
 */
export struct ShadowLodScans {
	/** 远级（c1..c3）逐模型扫描的稳定存储。 */
	std::map<std::string, MeshletLodScan> byFile;
	/** mesh 资产 id → 该 prim 的远级选级（与 rangeOfAsset 同一条反查路径，实例无关）。 */
	std::unordered_map<uint32_t, const MeshletLodPrimRange*> lodOfAsset;
	/** 🔴 近级（c0）反查。两种形态（→ `main:shadow_lod` 的 `scanShadowLodOneModel`）：
	 *  近/远同档时条目**指回 `byFile` 里的远级 perPrim**（不重扫 = 不造第二个真相源，
	 *  「同档 ⟹ 两套字段同值」由构造成立）；分立档时指向 `nearByFile` 自己的 perPrim。
	 *  两档都保证「lodOfAsset 命中 ⟹ nearLodOfAsset 命中」，落表循环因此不必处理缺项。 */
	std::unordered_map<uint32_t, const MeshletLodPrimRange*> nearLodOfAsset;
	/** 分立档时近级扫描的稳定存储（同档时**空着**：省启动时间，也不留一份没人读的表）。 */
	std::map<std::string, MeshletLodScan> nearByFile;
	/** Σ 远级 + Σ 近级 scan.drawnClusters（模型视图，与 ShadowLodFill::sumClusters 同口径）。 */
	uint64_t drawnClusters = 0;
	uint64_t l0Clusters = 0;     ///< Σ scan.l0Clusters（对账锚：bistro = 27,487；与 D 无关，取远级那份）
	uint64_t l0Triangles = 0;    ///< Σ scan.l0Triangles（对账锚：bistro = 2,832,120；同上）
	uint64_t fallbackPrims = 0;  ///< Σ scan.fallbackPrimCount（**远级 D** 超自身最深级而回落的 prim 数）
};


/**
 * ★18-B2 落表循环的实例视图聚合量（与上面的模型视图对账 = §18.6 判据 6 的机器形态）。
 * 累加点唯一 = `main:shadow_lod::fillShadowLodSlot`（别在别处再算一遍，两处真相源迟早漂）。
 */
export struct ShadowLodFill {
	uint32_t filled = 0;  ///< 落了非零条目的 objectSlot 数（按远级 count 判，与 auditShadowLod 同口径）
	/** Σ (bySlot.count + bySlot.nearCount)（实例视图；Σtask = kSlotsPerCluster × 本值。
	 *  🔴 同档时 nearCount == count ⟹ 本值 == 2 × 每槽簇数 = 「四级都画」的真实总账）。 */
	uint64_t sumClusters = 0;
	uint32_t maxClusters = 0;  ///< 两套字段里的最大单槽簇数（单 draw task 上限对账用，取严不取松）
	/** 🔴 远级 count > 0 而近级 nearCount == 0 的槽数 = **半切**（c0 会静默回落远级）。
	 *  判据与出声点 → `main:shadow_lod::guardShadowLodHalfSplit`。 */
	uint32_t nearHoles = 0;
};


/**
 * ★18-B2 步骤③：逐模型跑选级扫描（门开 + 设备规格过了才调）。定义在 `main:shadow_lod`。
 * 近级（`meshlet.shadow_lod_near`）与远级同档时**只扫一遍**、成本表只打一张；分立时逐模型扫
 * 两遍、另打一张近级成本表。任一步失败 = WARNING 出声并返回 false（调用方**整表不建** =
 * 阴影全走旧路径；「半切」挡在生效之前）。
 * @param scans 区间表那一步已扫好的**同一份** MeshletRangeScan（LOD 的 start 是相对其 base 的偏移）
 */
export bool wireShadowLodScans(const UploadedAssets& assets, const MeshletAssetStore& meshlets,
	const std::map<std::string, MeshletRangeScan>& scans, const RuntimeConfig& cfg,
	ShadowLodScans& out);


/**
 * ★18-B2 落**一个** objectSlot 的选级条目：一次同时落远级（`start/count`）与近级
 * （`nearStart/nearCount`）两套区间，并累加 `ShadowLodFill`。定义在 `main:shadow_lod`。
 * 🔴 调用点 = `wireClusterRangeTable` 的 MeshRef 循环内（与区间表同一次遍历；这里只传两个
 * **字段值**而不是整个 MeshRef，是为了让 scene_context 不成为 main 接口的依赖）。
 */
export void fillShadowLodSlot(const ShadowLodScans& scans, uint32_t assetId, uint32_t objectSlot,
	MeshletShadowLodTable& table, ShadowLodFill& fill);


/**
 * ★18-B2 步骤④⑤：逐资产对账 → Σtask 机器对账 → 单 draw task 上限 → emplace + INFO。
 * 定义在 `main:shadow_lod`。**对账失败 / task 上限超 / 全零表 = 不 emplace 并出声**（阴影全走
 * 旧路径，与门关逐位相同 = 「存在即生效」的构造性保证，不靠「建了但没人用」）。
 * @param maxGroupsX 设备 `maxMeshWorkGroupCount[0]`（调用方从 `MeshletDeviceFit` 取的读数；
 *        🔴 本入口因此不认识设备：规格查询只 `checkMeshletDeviceFit` 一处，不重复也不漏
 */
export void activateShadowLodTable(entt::registry& registry, MeshletShadowLodTable&& table,
	const ShadowLodScans& scans, const ShadowLodFill& fill, const AssetTable& assetTable,
	const RuntimeConfig& cfg, uint32_t maxGroupsX);


/**
 * N10 P2：阴影代理**钉段表**装配（门 `runtime.lua meshlet.shadow_proxy`，N10 P3 后**默认开**，
 * 2026-10-20 用户拍板）。定义在
 * main:shadow_proxy（拆出理由 = 500 代码行红线，见该文件头）。
 *
 * 门开 = 把簇产物 v2 尾部的 MustL0 段读成 per-objectSlot 的 `ShadowProxyTable`（建表本体 =
 * `shadow_proxy_types` 的纯函数，五条产物 invariant 任一不过 = **不 emplace** 并 error 出声）
 * + emplace 进 registry ctx + INFO 读数（条目数 / Σ 被钉簇数 / texel 门在 8 档 × 4 级联下的
 * 活跃条目数表）。门关 = 调用方（`wireClusterRangeTable` 第六步）**根本不调** = 连表都不建。
 *
 * 🔴 **P3 起有消费者**（画面会变）：`collectShadowCasters` 读本表填 `ShadowCandidate` 的钉段四
 * 字段，`emitShadowCasters` 对过 texel 门的候选在 c1..c3 各多发一条选级恒 0 的 draw。
 * ⟹ 门关态截图逐位不变（红线 A 那枚），出厂态 = 门开态（P3 后默认开）。转默认的依据 =
 * 数 8 四臂实测：净账 +0.12ms 为正（收益主体来自配对的 shadow_lod 7，钉段自身边际 +0.026ms）
 * + 画质判据全套不劣化。bistro 上画质收益为 0（找回量 ≈ 钉住份额，一比一）不是机制失效，是
 * 出厂态本无可救之物；机制价值在通用性（任何带 MustL0 段的产物自动获保护，零逐资产调参）
 * → `shadow_proxy_plan.md` §4 数 8 段 + §5 用户拍板行。
 *
 * @param registry 已注册实体的 registry（读 MeshRef / Transform / NextObjectSlot / Camera /
 *        RenderExtent，写 ctx）
 * @param scans **区间表那一步已经扫好的**逐产物扫描（🔴 不在此重扫：invariant 1 的对照面必须
 *        就是 `ClusterRangeTable` 实际吃的那份，两处各扫一遍 = 第二个真相源）
 */
export void wireShadowProxyTable(entt::registry& registry, const UploadedAssets& assets,
								  const MeshletAssetStore& meshlets,
								  const std::map<std::string, MeshletRangeScan>& scans);


/**
 * 设备发射规格核对的结果（★1-a2-i；★18-B2 抬出 = switch 与阴影 LOD 两条装配路径共用，
 * 定义在 main:meshlet_tables）。四个上限值供 warn 归因与「单 draw 最大 task」对账读取。
 */
export struct MeshletDeviceFit {
	bool ok = true;
	uint32_t maxOutputVertices = 0;
	uint32_t maxOutputPrimitives = 0;
	uint32_t maxWorkGroupInvocations = 0;
	uint32_t maxMeshWorkGroupCountX = 0;  ///< 单 draw task 派发上限（★18-B2 阴影 LOD 对账读它）
};


/** 查询设备是否吃得下簇路径的发射规格（口径 → 定义处注释；定义在 main:meshlet_tables）。 */
export MeshletDeviceFit checkMeshletDeviceFit(const vk::raii::PhysicalDevice& physicalDevice);


/** 规格不够就 warn 并返回 false（调用方必须停用簇路径保持旧路径；定义在 main:meshlet_tables）。 */
export bool warnIfMeshletDeviceUnfit(const DeviceContext& device);

}  // namespace Knodax
