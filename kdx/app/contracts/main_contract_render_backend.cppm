module;
// main 接口分片（main:contract_render_backend）——从 main.cppm 拆出的声明切片。
// 仅供 main 各分区按需 import；不要再让所有 main:* 分区 import 整个 main
// （那会让每个分区的 import 闭包都背上主接口的全部依赖）。
export module main:contract_render_backend;
import :contract_graph_types;
import :contract_scene_io;
import :contract_tlas_slots;
import kdxstd;
import kdxentt;
import :contract_assets;
import :contract_rtgi;
import :contract_pass_registration;
import :contract_pipeline_setup;
import runtime_config;
import upscale_types;  // UpscaleFrameParityState / UpscaleOptimizerState（阶段 4b 训练共享状态）
import restir_window;
import vk_device;
import vk_swapchain;
import vk_resources;
import scene_data;
import sampler_library;
import environment;
import render_target_cache;
import asset_table;
import rtgi_bake;
import rtgi_specular_bake;
import shader_registry;
import compute_registry;
import graphics_registry;
import izb_service;
import offgraph_sync;
import vfx_runtime;
import vfx_particle_pool;
import gpu_cull;
import vk_indirect_commands;
import vk_renderer;
import meshlet_cull_service;
import render_graph_assembly;
import render_graph_editor_service;
import editor_ticket;
import frame_perf;
import picking;
import shutdown_ledger;
import debug_rpc;

namespace Knodax {


/**
 * C3+deferred+DGC+Renderer 装配产物（成员析构逆序 renderer→dgcStatic→dgc→cull，与
 * 拆分前 main 局部变量声明序一致）。cull 堆分配：Renderer 持 GpuCull*，聚合返回时
 * 局部对象析构会悬空指针——堆地址跨 move 稳定（启动期一次分配，无每帧开销）。
 * dgc/dgcStatic 空 = 读回重放路。
 */
export struct RenderBackEnd {
	std::unique_ptr<GpuCull> cull;
	std::unique_ptr<DgcCommands> dgc;
	std::unique_ptr<DgcStaticCommands> dgcStatic;
	// 图外同步发射账的所有权在装配层（Renderer 与 compute 节点体都持引用）。声明在
	// computeRegistry/renderer **之前** ⟹ 逆序析构时 sync 晚于两者毁，引用不会悬空。
	std::unique_ptr<OffGraphSync> sync;
	// VFX（P1/P2 实现层）：时间轴运行时（帧槽 lambda 与节点体共享，registry 可能活过后端
	// ⟹ shared_ptr）与 GPU 粒子池（节点体只持引用）。声明在 compute/graphics 注册表**之前**
	// ⟹ 逆序析构时注册表（含节点体）先毁、池与运行时后毁，引用不悬空。
	std::shared_ptr<VfxRuntime> vfxRuntime;
	std::unique_ptr<VfxParticlePool> vfxPool;
	// compute pass 档第一刀：compute 条注册表（Renderer 持引用；堆分配同 cull 的理由——
	// 聚合返回时局部对象析构会悬空，堆地址跨 move 稳定）。动态 GI 门开时它装着 ReSTIR
	// 生产段与共享去噪尾的节点体。
	//
	// 🔴 生命周期契约「节点体必须先于 `RtgiBake` 析构」（判据本体见 `rtgi_restir.cppm` 文件头：
	// 它的 shader object 把烘焙的 TLAS/颜色表/天空表槽号烘死了，`vkCreateShadersEXT` 后不可改）
	// 由**两条既有事实**合起来保证，不需要在 RenderBackEnd 里另开一个成员持所有权：
	//  ① 所有权在注册表（`ComputeEntry::body` 是 unique_ptr，那张表的既定模型，不为本刀改）；
	//     注册表是本 struct 的成员，随本 struct 析构。
	//  ② 装配层（main）把 `RtgiBake` 声明在 `backEnd` **之前** ⟹ 逆序析构 = 先毁 backEnd
	//     （含注册表含节点体）、后毁烘焙。同 `assetTable` / `meshletGeometry` 那条红线同一手法。
	// 成员逆序毁：renderer → computeRegistry → sync → dgcStatic → dgc → cull（renderer 先于它
	// 引用的注册表毁；节点体也先于它们引用的 sync 毁，这条本来就有）。
	std::unique_ptr<ComputeRegistry> computeRegistry;
	// graphics 节点注册表（下一批收口第 2 刀）：与 computeRegistry 同一条堆分配/跨 move
	// 地址稳定/先于 Renderer 析构的理由。
	std::unique_ptr<GraphicsRegistry> graphicsRegistry;
	// IZB 数据层生命周期（下一批收口第 2 刀）：Renderer 与两个图内节点体各持引用；
	// 声明在 renderer 之前 ⟹ 逆序析构时它晚于 Renderer 毁，引用不悬空。
	std::unique_ptr<IzbService> izbService;
	Renderer renderer;
};



// ── GI 链装配的两个入口（定义在分区实现单元 main:gi / main_gi.cppm）──────────────────────
// 按 main:assets 的先例：接口单元只放声明，函数体在分区里。这两个是 `assembleBackEnd`
// 唯一需要跨分区看见的 GI 装配入口（两条 `register*Production` 只在 main:gi 内部互调，
// 所以不在此挂号——挂号 = 把它们变成模块对外契约的一部分，而它们不是）。
/**
 * 实时链的全部节点体登记：ReSTIR 生产段 + 去噪尾。
 * @param rtgiDenoise 降噪尾九枚可热载调参的**活值**载体（`rtgi.denoise`）。🔴 **同一个 shared_ptr
 *                 传给两条尾**（temporal 吃其中三枚 = 帽子两枚 + γ，à-trous 吃第四枚 = σ_l 的 K）：
 *                 唯一实例由 `assembleBackEnd` 创建并 emplace 进 `registry.ctx()`，本函数只往下
 *                 **递指针**——任何一处改成拷一份值，那条尾就当场退回"改档要重启"（2026-11-17
 *                 热载这一刀的全部理由 → `RtgiDenoiseLive` 声明处）。
 *                 装配层**不拆**也**不判**它们（值域在解析期点名拒绝 → `RtgiDenoiseTuning`），
 *                 这里再判一份 = 第二个真相源；把结构体拆成四个标量参数 = 把"哪一枚属于哪条尾"
 *                 这件事从类型里挪进调用点的填序（本仓 push 那边反复钉的就是这种静默错）。
 * @param restirWindowLive 运动自适应窗的**活值**载体（债-215）：唯一实例由 `assembleBackEnd`
 *                 emplace 进 ctx、帧循环每帧写 `reprojectionPx`，本函数只把同一个 shared_ptr
 *                 递给 `RtgiRestirTemporal`，由它 `record` 时现取。任何一处改成拷值或让节点体
 *                 自己读 ECS，都会破坏「位移只有一个生产点」这条红线（静止档逐位不变的前提）。
 * @param gridSamplerSlot 共享 LINEAR sampler 在 sampler heap 的槽号（`rtgiGridSampler` binding 45；
 *        调用方 = 装配层的 `samplers.ensureShared()`）。透传给 `registerRestirProduction` →
 *        `RtgiRestirInit`，与构造期幂等领取的 9 枚 `rtgiGrid0..8` 一起供体场查询。
 * @throw std::runtime_error 三条硬失败判据之一（详见定义处的文件头），无静默回落。
 */
export void assembleRtgiTrace(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Swapchain& swapchain, uint32_t gridSamplerSlot,
	const std::optional<std::array<uint32_t, 5>>& gbSlots,
	Knodax::RtgiBake* rtgiBake, uint32_t rtgiRestirCandidates, bool rtgiRestirSpatial,
	uint32_t rtgiRestirSpatialSamples, float rtgiRestirSpatialRadius,
	uint32_t rtgiRestirHistory, bool rtgiDenoiseShape,
	bool rtgiDenoiseSplitTail,
	std::shared_ptr<RtgiDenoiseLive> rtgiDenoise,
	std::shared_ptr<RestirHistoryLive> restirWindowLive);


/**
 * ReSTIR DI Stage 4b 的节点体登记（`RtgiDiInitial` / `RtgiDiTemporal` / `RtgiDiSpatial` /
 * `RtgiDiFinal`）：门 `rtgi.di` 开且图里确实插了四条 DI pass 时调一次。TLAS 取启动期
 * RTGI 烘焙（DI 不另建；initial 的初始可见性与 final 的 final visibility 用它）；
 * 灯 buffer 槽由 Stage 2 的 `Resources::diLightSlot()` 给；temporal 吃 scene data 的 TAA 区
 * （`prevViewProj`）；spatial 自持邻居偏移表。`rtgi_di_out` 由 deferred `light` pass
 * （binding 57）消费。
 * I2 Phase 3c：策略变体（rt_ssp/evssm/hybrid）另吃点光 EVSSM 采样面（矩图堆槽 + 线性 clamp
 * sampler 槽，由 registerDiChain 按档发号；off/rt 传 0，原版 SPV 不声明它们）。
 * @throw std::runtime_error 门开但没有烘焙产物 / makeMappedCompute 失败
 */
export void assembleRtgiDi(ComputeRegistry& computeRegistry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	Knodax::RtgiBake& rtgiBake, uint32_t depthSlot, uint32_t normalSlot, uint32_t albedoSlot,
	uint32_t metalroughSlot, uint32_t positionSlot, uint32_t diLightSlot,
	uint32_t pointEvssmSampleSlot, uint32_t pointEvssmSamplerSlot, vk::Extent2D renderExtent,
	bool pairwise, bool raytraced, bool enabled);



/**
 * C3+deferred+HDR+DGC+Renderer 装配（时序关键；运行期辅助 heap 槽走运行时段）：GPU culling
 * 候选表（守卫/迭代序与 render_list CPU 路径**逐位一致**——重放序 BIT-IDENTICAL 前提，
 * 透明段不入候选）→ GpuCull 构造（静态 DGC 流条目数快照 = 此刻管线表条目数，sky/light
 * 条目其后加入非 candidate）→ deferred
 * G-buffer RT 堆槽 + light 条目（deferredMode）→ scene_hdr RT + tonemap 条目（无条件）
 * → DGC 命令生成（能力门控，构造异常回落读回重放路）→ 选路日志 → Renderer 构造（构造期
 * 校验 drawLight pass 有 light 条目）。
 * （skybox 条目一步已随 forward 绘制机制删除，2026-10-18 刀②.2。）
 * @note G-buffer / scene_hdr RT 创建失败 → 抛 std::runtime_error
 *
 * @param rtgiBake 实时链 trace 的**资源来源**（nullptr = 门关）。非空 = `rtgi.realtime` 开且
 *                 `rtgiTraceDecorated` 为真 ⟹ 本函数登记 ReSTIR 生产段与去噪尾的节点体进 computeRegistry。
 *                 🔴 拿不到 trace 槽（烘焙没跑/失败）= **抛**，不静默不接（静默 = 图里有 pass
 *                 而注册表空 = Renderer 构造期 throw，消息不点名根因）。
 *                 生命周期：本指针指向的对象必须比返回的 RenderBackEnd **活得久**（装配层把
 *                 `RtgiBake` 声明在 backEnd 之前，逆序析构正好先毁后端再毁烘焙）。
 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse` SAMPLED_IMAGE 槽（透给 gBufferSlotsAndLightEntry
 *                 → light 条目 binding 52）。与 `bakePipelineEntries` 的实参是**同一枚**槽号，
 *                 由装配层在 C1 之前经 `ensureRtgiDiffuseFullSlot` 取一次（两个条目吃同一组堆槽）。
 * @param rtgiDiOutSlot ReSTIR DI 的 `rtgi_di_out` SAMPLED_IMAGE 槽（透给 gBufferSlotsAndLightEntry
 *                 → light 条目 binding 57）。图事实 `rtgiDiDecorated` 为真时由装配层在 C1 之前经
 *                 `ensureRtgiDiOutSlot` 取；为假时复用 `rtgiDiffuseSlot` 的 1×1 fallback
 *                 （shader 门位 0 一次都不读）。
 * @param rtgiRestirCandidates ReSTIR 初始候选数 K（`rtgi.restir_candidates`，默认 4）。透给
 *                 `assembleRtgiTrace` → `RtgiRestirInit` 的 push。🔴 合法域 1..8 的判点在
 *                 **那个构造函数**（唯一消费点），本函数与配置层都不校验 —— 理由逐字在
 *                 `RuntimeConfig::rtgiRestirCandidates` 声明处。
 * @param rtgiRestirSpatial 实验臂**第 3 段**（同帧空间重采样）门（`rtgi.restir_spatial`，默认
 *                 false）。透给 `assembleRtgiTrace` → 决定 `RtgiRestirSpatial` 注册不注册、以及
 *                 `RtgiRestirResolve` 吃 temporal 还是 spatial 的四张。🔴 与图侧
 *                 `planRtgiTrace` 的第三个入参同源（配置一处取）：注册与插 pass 不同源 =
 *                 图里有 pass 而注册表空 = 执行器构造期 throw；resolve 的名单不同源 = 本仓实测过
 *                 的那条静默错（描述符指 temporal 而图边指 spatial）。
 *                 蕴含判据（`restir_spatial` 而 `rtgi.realtime` 关）在 `computeFeatureActivation` 已拒过。
  * @param rtgiRestirSpatialSamples / rtgiRestirSpatialRadius spatial 的**邻居图案**两枚参数
  *                 （`rtgi.restir_spatial_samples` / `rtgi.restir_spatial_radius`，默认
  *                 **2 / 32** = 规格 §5.2 的默认档）。
  *                 透给 `RtgiRestirSpatial` 的 push。🔴 与下面 `rtgiRestirHistory` 同一条纪律：
  *                 合法域（samples 1..8、radius > 0）的判点在**那个构造函数**（唯一消费点），
  *                 本函数与配置层都不校验；shader 里那两个 `kSpatialSampleCount` /
  *                 `kSpatialRadius` 常量已删 ⟹ 这条路径是那两个值的唯一来源。
  *                 它们**不是**图门（不新增 pass、不新增附件，改的是那条 pass 采哪些邻居）。
 * @param rtgiRestirHistory 实验臂的**时域窗长**（`rtgi.restir_history`，默认 8 = 带时域复用，
 *                 合法域
 *                 0..20）。透给 `RtgiRestirTemporal` 的 push。🔴 合法域判点在**那个构造函数**
 *                 （唯一消费点），本函数与配置层都不校验；shader 里那个 `kMaxHistoryLength`
 *                 常量已删 ⟹ 这条路径是那个值的唯一来源。
 * @param rtgiDenoiseShape **denoise 形状去噪尾**门（`rtgi.denoise_shape`，默认 false）。透给
 *                 `assembleRtgiTrace`，决定它要不要登记 `rtgi_denoise_pack` / `rtgi_denoise_temporal` /
 *                 `rtgi_denoise_unpack` 三条节点体、以及 `RtgiAtrous` 的 `g_m1` 与 `RtgiUpsample` 的
 *                 `g_diffuse` 绑旧图还是绑那两张 denoise 新图（m1 从第二刀起绑 **`rtgi_denoise_accum`**
 *                 = temporal 的输出）。🔴 与图侧 `planRtgiTrace` 的第五个入参同源（配置
 *                 一处取）：注册与插 pass 不同源 = 图里有 pass 而注册表空 = 执行器构造期 throw；
	 * @param rtgiDenoiseSplitTail 门 `rtgi.denoise_split_tail`（P2a 自研尾分通道档，默认 false）。透给
	 *                 `assembleRtgiTrace` → `RtgiRestirResolve` 的 push 位与 `rtgi_fixed_variance`
	 *                 的领槽判点。🔴 与图侧 `planRtgiTrace` 的末实参**同一个配置源**。
	 *                 蕴含 `rtgi.realtime && denoise_shape`，判点在 `main_graph.cppm`
	 *                 的 `computeFeatureActivation`（跑在本函数之前），本函数不重复判。
 *                 绑槽不同源 = 描述符指一张图而 barrier 布局按另一张图转。蕴含判据
 *                 （`denoise_shape` 而 `rtgi.realtime` 关）在 `computeFeatureActivation` 已拒过，本函数不重复判。
 * @param rtaoTlasSlot RTAO 的 TLAS 堆槽（透给 `assembleHdrAoChain`：
 *                 有值 = 建 `rtao` 条目，nullopt = 图里没有 AO pass ⟹ 不建条目）。来源唯一 =
 *                 `RtgiBake::traceSlots()->tlas`，判点 = `rtaoTlasSlotOrThrow`（TLAS 不在场
 *                 即抛，不静默回落）。🔴 它必须在 `std::move(graphResult)` **之前**算好落局部量：
 *                 同一个调用里再读 `graphResult.rtaoDecorated` = 吃「实参求值序未指定」。
 * @param diBake ReSTIR DI 的 TLAS 来源（启动期 RTGI 烘焙；nullptr = 未烘焙）。
 *              DI initial sampling 与 `rtgi.realtime` 无关，只要求 RT 烘焙在场。
 * @param rtgiDi 门 `rtgi.di`（ReSTIR DI Stage 2/3a）：true = 装配期领独立灯 buffer 槽
 *               （`Resources::ensureDiLightSlot(capacity)`，容量按场景灯数运行期给出）+
 *               Renderer 每帧更新。门关 = 零分配。
 *               shader 消费者 = deferred `light` pass binding 57（点光源直出）；
 *               前向灯数组同样按场景灯数运行期分配（点光由 `fillLightData(pointLightsViaDi=true)`
 *               从前向数组移进 DI 数组，方向光仍走 `shadeLights`）。
 * @param postBakeSlots 烘焙后一次查完的两档阴影档位 + 三枚 TLAS 堆槽（rtao / 接触阴影 /
 *                 前向点光硬阴影）。档位来自 `activeShadowFormPlan()`，本函数把每一档
 *                 与对应图事实（`contactShadowDecorated` / `pointShadowDecorated`）做**合取**后
 *                 往下传（图事实决定「有没有」，档位决定「哪一份 SPV / 建不建条目」）。蕴含
 *                 判点在 `main:shadow_slots::*TlasSlotOrThrow`，不满足即抛、不静默回落。
 *                 🔴 它必须在 `std::move(graphResult)` **之前**算好落局部量，逐字同
 *                 `rtaoTlasSlot` 那条「实参求值序未指定」的理由——所以这里传的是那个局部量，
 *                 不在实参列表里现读 graphResult。
 * @param rtgiDenoise 降噪尾的九枚可热载调参（`configs/runtime.lua` 的 `rtgi.denoise` 块，
 *                 `configs.runtime.rtgiDenoise` 原样透传）= **起跑那一刻的快照**。本函数把它装进
 *                 `RtgiDenoiseLive` 活值载体（唯一实例）→ emplace 进 `registry.ctx()` → 把那个
 *                 shared_ptr 透给 `assembleRtgiTrace`，它再分给 `RtgiDenoiseTemporal`（帽子两枚 + γ）
 *                 与 `RtgiAtrous`（σ_l 的 K）。此后**权威值是那份活值**（热载写它、两条尾每帧读它），
 *                 本参数只负责给它的初值 ⟹ ctx 与节点体之间不可能出现两份真相。
 *                 🔴 **不是图门**：不新增 pass、不新增附件、不改任何槽号 ⟹ 本函数不为它做任何
 *                 图侧裁决，也不校验值域（判点在解析期 `readRtgiDenoiseBlock`，写第二个判点 =
 *                 两处可以各自判得不一样）。语义与档位来历 → `RtgiDenoiseTuning` 声明处。
 *                 ⚠ 本参数**没有**"省略 = 出厂档"这回事：签名末尾的 `= {}` 只是语法要求
 *                 （它排在一片默认值之后），唯一调用点必须显式传配置值。
 * @param bloomTuning HDR bloom 的调参与创建期门（`configs.runtime.bloom` 原样透传）。`enabled`
 *                 只是配置意图；图里到底有没有那四条 pass 由 `graphResult.bloomDecorated`
 *                 带出（取实际图形态的纪律），节点体只在这条为真时构造并持有本值。
 *                 语义 / 单位 / 默认值 → `BloomTuning` 声明处。
 */

export RenderBackEnd assembleBackEnd(DeviceContext& device, Swapchain& swapchain, Resources& resources,
									 SceneDataService& sceneData, SamplerLibrary& samplers, Environment& env,
									 RenderTargetCache& rtCache, AssetTable& assets,
									 ShaderRegistry& pipelines, CompiledGraphResult&& graphResult,
									 entt::registry& registry,
									 bool fsrEnabled = false, bool fsrTemporal = false,
									 bool fsrJitter = false,
									 Knodax::RtgiBake* rtgiBake = nullptr,
									 Knodax::RtgiBake* diBake = nullptr,
									 uint32_t rtgiDiffuseSlot = 0,
									 uint32_t rtgiDiOutSlot = 0,
									 uint32_t rtgiRestirCandidates = 4u,
									 bool rtgiRestirSpatial = false,
									 uint32_t rtgiRestirSpatialSamples = 2u,
									 float rtgiRestirSpatialRadius = 32.0f,
									 uint32_t rtgiRestirHistory = 0u,
									 bool rtgiDenoiseShape = false,
									 const RtgiDiModeConfig& diMode = {},
									 std::optional<uint32_t> rtaoTlasSlot = {},
									 const PostBakeTlasSlots& postBakeSlots = {},
									 // 降噪尾可调常数：追加在**默认值尾巴之后**而不是插进 rtgi 那一串
									 // ——本函数的 30 枚参数是位置传递，中间插一格要求三处同步改序
									 // （本仓 push 侧反复钉的就是那种"名对不上、位置照过"的静默错）。
									 // 🔴 `= {}` 只是为了「默认值尾巴之后必须有默认值」这条语法要求，
									 //    **不是**"可以省略本参数"：唯一调用点必须显式传
									 //    `configs.runtime.rtgiDenoise`，省略 = 量的是默认档。
									 RtgiDenoiseTuning rtgiDenoise = {},
									 bool rtgiDenoiseSplitTail = false,
								 // S4b-3b：`meshlet_cull` 节点体的服务来源（来自 meshletAssembly）。
								 // 🔴 排在默认值尾巴之后，唯一调用点必须显式传；所有权仍在装配层，
								 // 这里只用它注册 bodyOwned 节点体，Renderer 不持该指针。
								 MeshletCullService* meshletCullService = nullptr,
								 // G1：HDR bloom 的调参与创建期门（configs.runtime.bloom）。
								 // `enabled` 只是配置意图；图里到底有没有那四条 pass 由
								 // graphResult.bloomDecorated 带出（取实际图形态的纪律）。
								 // 节点体构造持有这份值，不设全局单例。
								 BloomTuning bloomTuning = {},
								 // 阶段 5：fsr 块五枚运行期旋钮（RuntimeConfig::fsrTuning 原样透传）。
								 // 本函数把它装进 FsrTunablesLive 活值载体（emplace 进 registry.ctx），
								 // 同一 shared_ptr 交给自家上采样 runtime 与 /state（申报值=生效值）。
								 FsrTuning fsrTuning = {});


/**
 * 配置热重载装配（Phase 10 批 10.3；git:docs/archive/phase10_plan.md §5）。门 =
 * `diagnostics.config_reload`（默认 false = 直接返回零变化）；监视源 = **源树**
 * configs/（编译期定义 KDX_SOURCE_CONFIG_DIR，D7——build 副本会被 just build 覆盖
 * 复原，监听无意义；目录缺失 warn + 关）。挂 `ConfigReloadHook`（ecs ctx）由
 * renderSystem 帧边界轮询 mtime，变更即重解析 + 套用 T1 字段：
 *   · scene.lua  → SceneSpin.speed（spin 开关）/ SceneEnv.exposure / SceneEnv.intensity
 *     （entities/灯/资产/环境贴图**不**热载——重注册牵动 heap 槽与管线表，超 T1 范围）
 *   · camera.lua → Camera 调参字段（fov/near/far/fpsSpeed/各灵敏度/键位）；
 *     **姿态与模式不套**（运行中相机已漂移，position/target 覆盖 = 瞬移；mode 切换
 *     涉及 basis 状态语义，重启生效）
 *   · runtime.lua → **只有两族调参**：`rtgi.denoise` 六枚（2026-11-17 加）与 `fsr` 五枚
 *     运行期旋钮（阶段 5，2026-12-31 加）。分别写进 `registry.ctx()` 里那个
 *     `shared_ptr<RtgiDenoiseLive>` / `shared_ptr<FsrTunablesLive>` 的 `value`，消费者每帧现取。
 *     🔴 **只此两族**：runtime.lua 的其余全部键（各道图门、`denoise_shape`、轮数、
 *     `aa`…）改的都是**图形态**，热套 = 描述符与 barrier 按两张不同的图走，只有重启才成立；
 *     日志的措辞因此必须点名"其余键不热载"，否则"runtime.lua 已热载"会被读成整份都生效了。
 *     值域判点仍在解析期（本回调先 `loadRuntimeConfig` 再搬）⟹ 非法档 = 解析失败 = warn +
 *     旧值保留，与 scene/camera 两条回调同一条纪律。
 *   · log_level.json → KDXLogger::reloadLevels（只改 sink level）
 * 解析失败 = warn + 保留旧值（不崩）。imgui 面板开关本身 = 启动期（需重建后端）。
 * @param registry 场景 registry（写回调捕获：SceneSpin/SceneEnv/Camera ctx +
 *                 `shared_ptr<RtgiDenoiseLive>` ctx；后者由 `assembleBackEnd` emplace，
 *                 调用序已在前面，取不到 = 装配漂了，回调如实 warn 不静默）
 */
export void wireHotReload(entt::registry& registry);


/**
 * 渲染参数弹窗的引擎侧接线（定义在 main:wiring）：registry ctx 里存在
 * `shared_ptr<ParamBridge>`（wx 外壳）时，往 ConfigReloadHook 链尾追加参数面板 tick
 * （取写请求 → 重建 ParamPage 并应用 → 发布整份快照 + 性能读数）。无 bridge =
 * 一行不接、零开销；不改变任何渲染路径。
 * @param registry 场景 registry（读 ParamBridge ctx；tick 读/写参数来源）
 * @param assets 资产表（材质写入通道）
 */
export void wireParamPanel(entt::registry& registry, AssetTable& assets);


/**
 * shader 热重载装配（Phase 10 批 10.4，L1 = D2 同签名才热换；设计稿 §4.4 清单驱动）。
 * 门 = `diagnostics.shader_reload`（默认 false = 直接返回零变化）；锚点 profile
 *（`subsystemShaderHotReloadAllowed` = false）= 即使诊断门开也不构造/不启动并打原因日志。
 * 独立于 config_reload
 * 但**复用同一 ConfigReloadHook 帧边界挂点**（已 emplace = 组合追加，未 emplace = 独占
 * emplace）。装配 = 构造 ShaderHotReloader（基线 = 在役 SPV hash+接口签名）+ init
 * （失败降级关：清单/编译期路径缺失或解析失败）；poll 时只重编清单内受影响 recipe
 * （含 specialize/-D 变体），按 output 逐项做契约守卫并同槽重建（pipelineIndex 不变 =
 * 资产表/cull 零改动）；compute/ray trace/未装配变体明确跳过并提示重启。
 * @param registry 场景 registry（ConfigReloadHook ctx 挂点）
 * @param pipelines 管线表（基线来源 + build/commitReplacement 宿主）
 * @param backEnd 后端（waitForIdle 宿主 + DGC 两路可空指针——换入前清 in-flight、
 *                execution set / 静态 shader 对刷成新句柄后才销毁旧句柄）
 */
export void wireShaderHotReload(entt::registry& registry, ShaderRegistry& pipelines,
	RenderBackEnd& backEnd);


/**
 * S5a 第三刀：图编辑服务的启动装配（定义在 main:wiring）。门 = `diagnostics.rpc` 或
 * `diagnostics.imgui` 任一开；全关 = 返回 nullptr、不 emplace、不挂 hook、零日志（红线：
 * 门关与今天逐位相同）。门开 = 用**启动那一次组装**的 seed 构造服务（不再 assembleGraph），
 * 把 `shared_ptr<RgGraphEditorService>` emplace 进 `registry.ctx()`（同一类型键 = S5a-4 RPC
 * 适配器要找的句柄），并打一条 INFO 报基线图规模。服务含 mutex 不可移动，故走 make_shared。
 * 🔴 调用序：必须在 `wireHotReload` / `wireShaderHotReload` 之后（ConfigReloadHook 链上它排
 * 在配置/shader 之后）、RPC 帧边界 tick 之前（RPC 的 /graph 路由要能找到它）。
 * @param registry 场景 registry（写 `ConfigReloadHook` ctx + 服务句柄 ctx）
 * @param seed 启动那一次组装的种子；按值进、move 进服务
 * @param sink commit 写出点（lambda 只借 Renderer；服务持有，渲染线程 drain 里调用）
 * @param paramSink hot 镜像写出点（只借 registry ctx 的 SceneEnv / SsrTuning；commit 成功后调）
 * @return 服务句柄（门关 = nullptr）；调用方持有以便在帧循环结束后 `cancelPending`
 */
export std::shared_ptr<RgGraphEditorService> wireGraphEditorService(
	entt::registry& registry, RgGraphServiceSeed seed, RgGraphCommitSink sink,
	RgNodeParamSink paramSink);


/**
 * S5 参数面：构造 hot 镜像写出点（只借 registry ctx 的 SceneEnv / SsrTuning）。
 * 缝 = 生命周期阶段：sink 装配属于挂点层（main:wiring），与后端装配 main:impl 分开；
 * 触发点 = main:impl 481/500 代码行，贴线放新逻辑就是把结构问题藏起来。
 */
export RgNodeParamSink wireHotParamSink(entt::registry& registry);


/**
 * S5a 第三刀：把 `service->drain()` **追加**到现有 `ConfigReloadHook` 组合链（定义在 main:wiring；
 * 无 hook 则 emplace）。排在 RPC tick 之后挂载 ⟹ 帧边界执行序 = 配置重载 → shader →
 * RPC settle+poll（本帧 `/graph` REST 写请求入队）→ 图 drain（同帧试算），兑现图编辑服务的帧边界
 * drain 契约（实现 → `kdx/scene/render_graph/render_graph_editor_service*.cppm`）。nullptr（门关）早退零日志；
 * 闭包捕获 shared_ptr，服务与 hook 同寿命。
 * `drain` 仅渲染线程调用（线程契约 §7.2），ConfigReloadHook 正是渲染线程帧首挂点。
 * @param registry 场景 registry（读/写 ConfigReloadHook ctx）
 * @param service 服务句柄（nullptr = 门关，早退）
 */
export void wireGraphEditorDrain(entt::registry& registry,
	const std::shared_ptr<RgGraphEditorService>& service);


/**
 * F1 机位票据接线（定义在 main:wiring）：核运行时输入边（SDL 动作 `debug_log_pose`）提交
 * `LogCameraPose` 到当前场景世界的相机 owner 通道，owner 帧边界 drain 后由本桥 poll 回执并清账。
 * 无相机 owner = owner handler 返回 `camera.no_owner` 拒绝；不替代输入准入。
 * @param registry 场景 registry（读 InputActions / Camera / CameraPoseTicketOwner）
 * @param channel 本场景世界的 F1 通道（owner = 当前相机子系统；退场由 runFrameLoop cancelPending）
 */
export void wireCameraPoseTicketDrain(entt::registry& registry,
	const std::shared_ptr<EditorTicketChannel>& channel);


/**
 * 性能汇总票据 drain 接线（定义在 main:wiring）：把 `QueryFramePerf` 交给本场景世界的
 * `FramePerfTracker` 汇总（不重算、不采样）；owner 是场景宿主持久帧边界。
 * @param registry 场景 registry（写 ConfigReloadHook 链）
 * @param tracker 引擎性能测量源（可为空 = 查询返回 perf.unavailable）
 * @param channel 持久性能票据通道（可为空 = 不挂 hook）
 */
export void wirePerfTicketDrain(entt::registry& registry,
	const std::shared_ptr<FramePerfTracker>& tracker,
	const std::shared_ptr<EditorTicketChannel>& channel);


/**
 * 场景世界票据接线（定义在 main:wiring）：重置引擎性能窗口、把 tracker 登记进 registry ctx、
 * 建 F1 相机票据通道并挂 F1/性能汇总 drain 钩子。返回相机通道句柄（退场结算用）。
 * @param io 当前场景世界入参（读 perfTracker / perfTicketChannel）
 * @param registry 场景 registry（写 tracker ctx + ConfigReloadHook 链）
 * @return F1 相机票据通道（随场景世界生灭）
 */
export std::shared_ptr<EditorTicketChannel> wireSceneTicketChannels(SceneWorldIo& io,
	entt::registry& registry);


/**
 * 场景世界退场收口（定义在 main:wiring）：未执行的 F1 相机票据结算为 cancelled。
 * @param channel F1 相机票据通道（可空）
 */
export void settleCameraTicketsOnShutdown(const std::shared_ptr<EditorTicketChannel>& channel);


/**
 * GPU id 点选装配（Phase 10 批 10.5，D3；git:docs/archive/phase10_plan.md §7）。
 * 门 = `diagnostics.picking`（默认关 = 返回 nullptr 零装配）。装配 = 构造服务 +
 * `Renderer::setPickingService` + `PickingHook`（registry ctx）双向函数桥：
 * requestPick = eventSystem 鼠标按下（未被 imgui InputFilter 消费的事件）→ 服务
 * 请求；takeResult = 帧边界 pickingTick 消费回读 objectSlot → 反查 MeshRef entity
 * → 写 `SelectedObject` ctx（面板实体上下文读）。编辑器会话（ctx 有 EditorUiLink）不装
 * requestPick：选中由 CellMap 驱动发布，GPU 点选只保留 highlight pass、不参与选中。
 * @param registry 场景 registry（hook ctx 挂点）
 * @param resources 资源层（服务 staging）
 * @param rts offscreen RT 缓存（服务定位 object_id RT）
 * @param renderer 渲染器（图访问 + 服务挂点）
 * @return 服务实例（nullptr = 门关）；所有权归调用方（main 栈，析构须早于 registry）
 */
export std::unique_ptr<PickingService> wirePicking(entt::registry& registry,
	Resources& resources, RenderTargetCache& rts, Renderer& renderer);


/**
 * 诊断账的**唯一登记处**（债-140 第四击 ③；定义在 main:wiring——诊断挂点装配同族，
 * 随本文件 500 行红线自 main:impl 挪来，登记语义不变）。加一笔账 = 在那里加一行
 * `add(...)`。
 *
 * 为什么放在 main 而不是各模块自己登记：静态自注册要赌初始化顺序、还要赌链接器不把
 * 无人引用的目标文件丢掉——两种失效都是静默的（账没了但没人红）。显式一张表 = 漏没漏
 * 一眼可见，而"漏登记"这件事恰好写不出静态判据（查的就是"没出现的那一处"）。
 * @param ledger 目标账本（生产侧传 `Knodax::shutdownLedger()`；测试传自己的实例）
 */
export void registerDiagnosticReporters(ShutdownLedger& ledger);


/**
 * 光栅直接光 Tiled 剔除节点体登记（`di_tile_cull`，docs/raster_di_plan.md 阶段 1 批 1B-2）。
 * 定义住分区 main:di（与 main_ao / main_ssgi 同一条拆法）；判据 = 终图里有 di_tile_cull pass，
 * 且必须在 registerHiZBody 之后调用（g_hiZ 绑共享 Hi-Z 全 mip sampled 槽）。门关 = 不构造 =
 * 零分配零命令。声明放本分片是因为 main:scene 已 import 它（不新增 import 闭包）。
 */
export void registerDiTileCullBody(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	OffGraphSync& sync, const CompiledRenderGraph& graph);

/**
 * 阶段 3 批 3B：light 条目 binding 85 的共享 `hi_z` 采样槽（定义住分区 main:hi_z）。
 * 图事实 hiZDecorated 为真 = 按图附件共享工厂 ensure 金字塔 RT 并取全 mip sampled 槽
 * （槽号先于 addLightEntry 烘进 mapping）；否则 nullopt（绑 1×1 fallback）。
 * 声明放本分片是因为 main:scene 已 import 它（不新增 import 闭包）。
 */
export std::optional<uint32_t> ensureLightHiZSlot(RenderTargetCache& rtCache,
	vk::Extent2D renderExtent, bool hiZDecorated);

/**
 * 共享 Hi-Z 深度金字塔节点体登记（定义住分区 main:hi_z；批 1D）。
 * 判据 = 终图里有 `hi_z` compute pass；门关 = 不构造 = 零分配零命令。
 */
export void registerHiZBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, OffGraphSync& sync, const CompiledRenderGraph& graph,
	vk::Extent2D renderExtent);

/**
 * 阶段 1：`upscale_out` 图属 RT 启动期 ensure + sampled 槽（定义住分区 main:fsr_node_ensure）。
 * 槽号必须先于 addTonemapEntry 烘进 mapping；未生效 = nullopt。
 */
export std::optional<uint32_t> ensureUpscaleOutSlot(RenderTargetCache& rtCache,
	vk::Extent2D swapchainExtent, bool fsrUsable);

/**
 * 阶段 1：上采样节点体登记（定义住分区 main:fsr_node）。判据 = 终图里有 `upscale`
 * compute pass（自家 `upscale_prepare_inputs` 或 vendor `upscale` 对照）；门关 = 不构造
 * = 零分配零命令。阶段 4b 起训练分支已迁 `kdxsub_training`：本函数只消费训练 hook 放进
 * registry ctx 的共享 `frameParity`/`optimizer`（缺失 = 自行创建 frameParity / 优化器关，
 * 交付路径行为不变）。
 */
export void registerFsrBody(ComputeRegistry& registry, DeviceContext& device, Resources& resources,
	RenderTargetCache& rtCache, const CompiledRenderGraph& graph, vk::Extent2D renderExtent,
	vk::Extent2D upscaleExtent, bool temporal,
	std::shared_ptr<FsrTunablesLive> fsrTunablesLive,
	std::shared_ptr<UpscaleFrameParityState> frameParity = nullptr,
	std::shared_ptr<UpscaleOptimizerState> optimizer = nullptr);

}  // namespace Knodax
