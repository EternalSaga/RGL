module;
#include <entt/entt.hpp>  // 启动流 helper 签名含 entt::registry
#include <fmt/format.h>  // orThrow（本接口**唯一**的函数定义，理由见其注释）

// 入口模块 main 的主接口单元——2026-09-14 由 main.cpp 转模块（CMake CXX_MODULES FILE_SET
// 只收接口单元/分区，不收纯实现单元，故 main() 放分区实现单元 main_impl.cppm）。
// 形状：本接口 = 启动流 helper 声明 + 轻量 struct（接口瘦身惯例）；重定义在分区
// main:scene（main_scene.cppm）/ main:assets（main_assets.cppm），轻定义 + main() 在分区
// main:impl（main_impl.cppm）。
// 本模块无外部 importer（入口叶子），导出仅为分区间可见性走接口声明惯例。
export module main;

import kdxstd;
import camera_config;       // CameraConfig
import camera;              // CameraFollowRig（跟随相机 rig 基线/状态）
import audio_config;        // AudioConfig（可选 audio.lua；缺失/关闭 = 不挂载）
import input_map;           // InputMap（configs/input.lua；动作映射的唯一真相源）
import editor_ui_link;      // EditorUiLink（引擎内部 gizmo/叠加层/状态面）
import editor_protocol;     // EditorProtocol（wx 面板 ↔ 内核的类型化协议）
import editor_ticket;       // EditorTicketChannel / EditorPerfTicketClient（一次性操作回执通道）
import frame_perf;          // FramePerfTracker（引擎性能汇总的唯一测量源）
import param_bridge;        // ParamBridge（wx 参数弹窗 ↔ 引擎的线程安全值通道）
import external_viewport;   // ExternalViewport（wx 原生 Wayland 的 wl_subsurface → 外部 VkSurfaceKHR）
import scene_config;        // SceneConfig
import runtime_scene;       // SceneActivationMailbox（持久层玩法激活车道）
import sim_config;          // SimTuning（T1a 时间参数包）
import runtime_config;      // RuntimeConfig
import restir_window;       // RestirHistoryLive（债-215 运动自适应窗的单一真相源载体；assembleRtgiTrace 入参）
import shadow_config;       // ContactShadowMode（接触阴影三档：gBufferSlotsAndLightEntry / assembleBackEnd 入参）
import vulkan_window;       // SDLWindow
import render_graph;        // CompiledRenderGraph
import render_graph_features;  // RgCapability（compileGraphOrThrow 的能力快照入参）
import render_graph_feature_compiler;  // RgPlanProvider（W2b：外部 Lua plan）
import render_graph_assembly;  // RgGraphServiceSeed（启动那一次组装的基线种子）
import render_graph_editor_service;  // RgGraphEditorService（帧边界装配返回的服务句柄）
import offgraph_contract;  // RgOffGraphWorkDecl（CompiledGraphResult 带出的特性图外申报）
import vk_device;           // DeviceContext
import vk_instance;         // AppContext（runSceneHost 持久层形参）
import kdxvk;               // vk::raii::PhysicalDevice（checkMeshletDeviceFit 入参）
import vk_swapchain;        // Swapchain
import vk_resources;        // Resources
import scene_data;          // SceneDataService（架构债务续账步骤 1）
import sampler_library;    // SamplerLibrary（架构债务续账步骤 4a/4b）
import environment;        // Environment（架构债务续账步骤 3）
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）
import asset_table;        // AssetTable（装配 helper 参数，F 拆出）
import rt_assembly;        // RtAssembly（RTGI 刀 5b：buildSceneBlas 入参，启动期 BLAS 装配表）
import rtgi_probe;          // RtgiProbe（RTGI 刀 4：runRtgiProbe 入参，启动期一次性 ray query 命中探针）
import rt_gt;               // RtGt（RTGI GT 刀 6-A：runRtGt 入参，启动期一次性 RT pipeline 追射线）
import rtgi_bake;           // RtgiBake / RtgiBakeInput / RtgiGridParams（RTGI 刀 5：runRtgiGridBake 入参）
import rtgi_specular_bake;  // C2c：RtgiSpecularBake（镜面探针 atlas 烘焙，启动期排在漫反射场安装之后）
import rtgi_surface_probe;   // RtgiSurfaceProbe（RTGI 表面探针阶段 1：runRtgiSurfaceProbe 入参，启动期一次性播种）
import rtgi_surface_bake;    // RtgiSurfaceBake（RTGI 表面探针阶段 2：runRtgiSurfaceBake 入参，启动期一次性 SH9 烘焙）
import asset_profile;      // AssetProfile（UploadedModel::profile，债-161 批 B 的 sidecar 装载产物）
import meshlet_asset;       // MeshletAsset（★0-b2 簇产物容器元素，纯 CPU 只读视图）
import meshlet_ranges;       // MeshletRangeScan（N10 P2 wireShadowProxyTable 入参：与区间表同一份扫描）
import meshlet_lod;           // ★18-B2 ShadowLodScans / ShadowLodFill 的两个成员类型 + MeshletShadowLodTable
import meshlet_geometry;     // MeshletGeometryStore（★1-a0 簇产物 4 段的 GPU 侧持有者）
import gltf_loader;         // GltfModel
import texture_pool;        // ModelTextureIds
import shader_registry;     // ShaderRegistry
import gpu_cull;            // GpuCull
import meshlet_cull_service;  // MeshletCullService（★1-a2-i 逐簇剔除的 GPU 侧载体，装配层持有）
import meshlet_shadow_args;   // MeshletShadowArgsService（★M-1a 真 MDI 行表的 GPU 载体，装配层持有）
import vk_indirect_commands;  // DgcCommands / DgcStaticCommands
import compute_registry;       // ComputeRegistry（compute pass 档第一刀：RenderBackEnd 持有，先于 Renderer 构造）
import graphics_registry;      // GraphicsRegistry（下一批收口第 2 刀：同上，graphics 节点体）
import izb_service;            // IzbService（同上：IZB 数据层生命周期，Renderer 与节点体共享）
import offgraph_sync;           // OffGraphSync（图外同步发射账：装配层持有，Renderer 持引用）
import vfx_runtime;            // VfxRuntime（VFX 时间轴运行时；RenderBackEnd 持有）
import vfx_particle_pool;      // VfxParticlePool（VFX GPU 粒子池；RenderBackEnd 持有）
import picking;              // PickingService（wirePicking 签名，Phase 10 批 10.5）
import shutdown_ledger;      // ShutdownLedger（registerDiagnosticReporters 签名，债-140 第四击 ③）
import vk_renderer;         // Renderer
import debug_rpc;           // RpcProvider（场景作用域 RPC provider 的值类型，SceneWorldIo 成员）

export import :subsystem_contract;  // 通用子系统挂点与启动 profile 契约（见该分区头注释）

namespace Knodax {

// 用 `export { }` 包一块：doc 检查的"可跳过 template 引入行"只认行首 `template`，
// 而 `export template` 同一行写法会漏判（先例 = pass_vocabulary.cppm 同款注释）。
export {

/**
 * 解包启动期 expected：失败即抛，消息 = 「标签: 底层描述」。
 *
 * 定义放在主接口单元是**被迫的例外**（本文件其余全是声明）：它是个模板，而 main:scene 与
 * main:assets 两侧都要用（拆分区前它住 main:scene 的匿名 namespace）。模板要么写在接口里，
 * 要么每个分区各抄一份——后者正是它当初要治的病（见下一段），所以选前者。
 *
 * main:scene 此前有 **10 处**逐字同构的四行段 `if (!x) throw std::runtime_error(fmt::format(
 * "{} …失败: {}", x.error().describe()))`。批 14.4 加第 11 处（velocity RT）时收成一处——
 * 十份副本意味着"改错误消息口径"要改十处，而漏改的那处**只在失败路径上被读到**，
 * 正是最不容易被发现的那条路径（本项目在日志文案上漂过不止一次）。
 * 消息格式与旧代码逐字一致（`"{}: {}"` + 原标签），启动失败输出零变化。
 */
template <class Exp>
auto orThrow(Exp&& result, const char* what) {
	if (!result)
		throw std::runtime_error(fmt::format("{}: {}", what, result.error().describe()));
	return *result;
}

}  // export

/** 启动配置包（camera/input/scene/runtime/sim 按值持有；diagnostics 在 loadAllConfigs 内应用）。 */
export struct StartupConfigs {
	CameraConfig camera;
	InputMap input;  ///< configs/input.lua 的动作映射；缺文件 = 内置默认表
	SceneConfig scene;
	RuntimeConfig runtime;
	SimTuning sim;  ///< T1a：sim.lua 的解析结果，装配物理/帧循环的唯一来源
	std::optional<AudioConfig> audio;  ///< 仅当 subsystems.lua 声明 audio 且解析成功时非空；nullopt = 零挂载
	std::vector<std::string> subsystems;  ///< subsystems.lua 声明的子系统名（保声明顺序；空 = 零挂载；供启动日志与后续挂载点消费）
	std::string startupProfile;  ///< 启动 profile 名（子系统 profile 挂点给出；空 = 无 profile）
	bool anchorProfile = false;  ///< 锚点 profile 标记（结构性关闭交互输入与 shader 热重载）
};

/**
 * 引擎启动方式（`main()` 决定走哪条；空结构 = 今天的普通窗口路径，逐位不变）。
 *
 * `x11Window != 0` 是 **wx 外壳**路径：SDL 不建自己的窗口，而是包装 wx 视口已有的
 * X11 窗口（`SDLWindow::wrapX11`），渲染线程照旧在独立线程跑；GUI 主循环住在 wx。
 * 此时 `editorInput=true` 让启动配置读 `input_editor.lua`（左键 = 当前工具，右键 = 轨道），
 * 并把 `editorUi` 挂进 registry ctx，供 `main:cell_map_ui` 的 CellMap 交互驱动读写。
 */
export struct EngineLaunchOptions {
	std::shared_ptr<EditorUiLink> editorUi;  ///< 空 = 没有外壳（探针/普通运行）
	std::shared_ptr<EditorProtocol> editorProtocol;  ///< wx 面板协议；空 = 没有外壳
	std::shared_ptr<ParamBridge> paramBridge;  ///< wx 参数弹窗值通道；空 = 无参数面板
	/// 性能汇总票据客户端（wx 侧持有；引擎 owner 启动时 attach 自己的通道）。空 = 无消费者。
	std::shared_ptr<EditorPerfTicketClient> perfTickets;
	bool editorInput = false;                ///< true = 读 input_editor.lua（缺文件回落 input.lua）
	uintptr_t x11Window = 0;                 ///< 非 0 = 包装该 X11 窗口（wx 视口，XWayland 兜底）
	int windowWidth = 0;                     ///< 包装窗口的像素宽（兜底/日志）
	int windowHeight = 0;                    ///< 包装窗口的像素高（兜底/日志）
	std::shared_ptr<ExternalViewport> externalViewport;  ///< 非空 = 外部 present surface（原生 Wayland）
};

/**
 * 配置目录（相对 CWD）。**默认 `"configs"`**；环境变量 `KDX_CONFIG_DIR` 可覆盖为
 * 另一目录（绝对或相对 CWD 均可），供自动化测试把配置放到一次性目录里跑（现成使用者 =
 * `tools/smoke.py`，入口 `just smoke` / `just shot`；imgqa 的 profile 目录同款）。
 * 反面做法是改 `build/kdx/configs/` 副本：那份**不会**被下次 `just build` 自动复原
 * （`copy_if_different` 只在源更新时才覆盖，见 cmake/KdxRuntimeAssets.cmake），于是
 * 配置出现两个真相源且"忘复原"是静默的——本 env 覆盖正是为绕开它而存在。
 *
 * **只覆盖配置目录**：资产路径（`models/` `env/` `skybox/` `generated_shaders/`）
 * 仍按 CWD 相对解析，契约不变（见 AGENTS.md「CWD 必须是 build/kdx/」）。
 * @return 配置目录路径（不带尾分隔符；env 未设 = `"configs"`）
 */
export std::string configDir();

/**
 * 配置文件完整路径 = `configDir() + "/" + fileName`。
 * @param fileName 配置文件名（如 `"scene.lua"`）
 * @return 拼接后的路径字符串
 */
export std::string configPath(const char* fileName);

/**
 * 当前相机 owner 子系统的 F1 机位回执处理器（registry ctx；owner 注册，核心运行时输入桥调用）。
 *
 * `execute` 只在引擎线程帧边界执行：读当前 Camera、写 `[camera_saved]` 日志、返回成功/拒绝。
 * 没有该 ctx = 当前没有相机 owner（例如未声明 shader_playground / cellmap）。
 */
export struct CameraPoseTicketOwner {
	std::string name;  ///< owner 名（"shader_playground" / "cellmap"；归因/测试用）
	std::function<EditorResult(EditorTicket, const EditorOp&, const Camera&)> execute;
};

/**
 * 跟随相机 rig 的当前生效状态（registry ctx；场景档基线 → 子系统 style.camera 覆盖 →
 * 编辑器实时调整的唯一运行时值）。`enabled=false` = 不启用跟随（旧场景逐位不变）。
 * 实际姿态更新由 postCamera 尾部的跟随控制器执行，写 Camera 前经 ControlDispatcher 裁决。
 */
export struct FollowCameraState {
	bool enabled = false;            ///< 是否启用固定高度跟随 rig
	CameraFollowRig rig;             ///< 高度/距离/方位/俯仰/可旋转（rotate 缺省来自 camera.lua）
	std::string lastDecisionReason;  ///< 最近一次 dispatcher 裁决原因（拒绝/Drop 归因）
};

/**
 * 加载启动配置：先读必需文件 subsystems.lua（校验子系统子集），再读 camera/input/scene/
 * runtime/diagnostics/shadow/sim，并仅在声明了 audio 时按其配置路径读 audio.lua；最后应用
 * 诊断单例（setDiagnostics 必须先于一切 GPU 对象构造——vkinstance 建 instance 时读 no_vvl）。
 * @param editorInput true = 优先读 `input_editor.lua`（wx 编辑器：左键笔画/右键轨道）；
 *        缺文件回落 `input.lua` 并 warn 一次。普通运行传 false。
 * @return 空 optional = 任一配置加载失败（错误已在本函数内日志）
 */
export std::optional<StartupConfigs> loadAllConfigs(bool editorInput = false);

/**
 * 输入层 context 装配（输入 map + 每帧快照 + 动作 + 跟随目标槽 + 手柄设备）。
 * 从 wireStartupContexts 按职责拆出：那一段管窗口/渲染 context，这一段管「外部设备 → 动作」，
 * 失效形态不同轴（前者画面错，后者输入没到）；main:impl 已贴 500 行代码上限。
 */
export void wireInputContexts(entt::registry& registry, StartupConfigs& configs,
	bool headless);

/** 渲染意图图编译产物（图 + deferred 路线标志 + 路线意图枚举，按 variant 求值）。
 *  variant 随产物带出供 gate_lint 交叉校验（意图 vs 图事实，git:docs/archive/gate_lint_plan.md §3-A）。 */
export struct CompiledGraphResult {
	CompiledRenderGraph graph;
	// B2-4③′（D5 第一刀）：图描述本体随产物带出 → move 进 Renderer::DynamicRenderGraph。
	// 图自此是脏驱动派生件；`graph` 只是**首编译**产物（main 已校验，Renderer 不重复编译）。
	RgGraphDesc desc;
	/// deferred 装配路径开关（G-buffer 槽 / light 条目 / HDR 链）。2026-10-18 刀② 起
	/// 取值 = **图事实** `graphHasDeferredLight(compiled.passes)`（原 = 配置层 variant，
	/// 那枚"没有消费者的真相源"已删）——自定义图手写了 light pass，装配就给它建条目，
	/// 装配与图对账不再靠配置意图。
	bool deferredMode = false;
	/// 批 12.6：TAA 装饰是否落图（门开且图形态支持）。装配层据此决定 TAA RT/条目
	/// 是否领建——装饰失败时条目建了也无人执行，不如整套不建。
	bool taaDecorated = false;
	/// 批 14.4：逐像素速度场装饰是否落图（门开且图形态支持）。装配层据此决定 velocity
	/// RT / velocity 条目是否领建。与 taaDecorated 同构，但**互相独立**：速度场是 FSR
	/// 的前置，不是 TAA 的一部分（判据全文 → docs/phase14_plan.md §1.10）。
	bool velocityDecorated = false;
	/// 批 14.5 第三批：AO 施加专用 pass 是否落图（FSR 门开**且** taa 不在图里**且**有 ao
	/// 附件）。装配层据此决定 ao_applied RT / ao_apply 条目是否领建，并把「AO 已在 tonemap
	/// 之前施加」这个标志置真（tonemap 据此跳过自己的乘法）。与 taaDecorated **互斥**：
	/// 两条路各有一个施加点，绝不双施。判据全文 → `shaders/ao_apply.frag.slang` 头注释。
	bool aoApplyDecorated = false;
	/// 批 15.1 前半：SSR pass 是否落图（门开**且**图里有 G-buffer position 附件 = deferred
	/// 形态）。批 15.3B 起 = trace + apply **两个 pass 一起**落图。装配层据此决定
	/// ssr_trace / ssr_applied RT 与两条目是否领建，并把色输入优先级链的
	/// 「ssr_applied 档」接上（taa / ao_apply / tonemap 的色输入槽跟着换）。与 taaDecorated
	/// 是**串联**关系（SSR 先合成、TAA 后滤波），不互斥。判据全文 → `shaders/ssr_trace.frag.slang`。
	bool ssrDecorated = false;
	/// 水面 v0 compute pass 是否落图（门 `water.enabled` 且 `planWater` 未拒绝）。装配层据此
	/// 决定 water_out RT / `tonemap_water` 变体条目 / WaterPass 节点体是否领建；水面是后处理
	/// 链尾（TAA/FSR/SSR/ao_apply 之后、tonemap 之前），读 tonemap 的当前色输入。
	bool waterDecorated = false;
	/// HDR bloom 后处理链是否落图（门 `bloom.enabled` 且 `planBloom` 未拒绝）。装配层据此
	/// 领四张 bloom RT、建 `tonemap_bloom` 变体条目、注册四条 BloomPass 节点体；bloom 是
	/// water 之后、tonemap 之前的最后一段（读 tonemap 当前色输入并 redirect 到 bloom_out）。
	bool bloomDecorated = false;
	/// VFX 粒子图是否落图（门 `vfx.enabled` 且 `vfx_plan.lua` 未拒绝）。装配层据此把
	/// `vfx_out` 的采样槽烘进 `tonemap_vfx` 变体条目（图侧 redirect 只管布局，真正换读图
	/// 的还有描述符这一条通道）。与 `assembleVfx` 的判据同一图事实表达式。
	bool vfxDecorated = false;
	/// 标准透射（P2b）是否落图：场景有 transmission>0 的 primitive（builtinIntent 自动激活）
	/// 且 `planMaterialTransmission` 未拒绝。装配层据此决定 transmission_color RT 的
	/// sampled 槽是否在 C1 前领、TransmissionCopyPass 节点体是否构造并登记进 ComputeRegistry；
	/// false = 图里没有 transmission_copy / 透明段条目绑白纹理槽 / 默认场景逐位不变。
	bool transmissionDecorated = false;
	/// A3d-1：材质标定 debug 视图是否落图（`diagnostics.material_debug != "off"` 且
	/// planMaterialDebug 未拒绝）。装配层据此领 material_debug RT + 构造 MaterialDebugPass。
	bool materialDebugDecorated = false;
	/// 动态 GI 生产段是否落图（门 `rtgi.realtime` 开 **且**图里有 deferred 光照 pass +
	/// 完整 G-buffer 契约）。装配层据此决定 ReSTIR 生产段与共享去噪尾的节点体是否构造并
	/// 登记进 `ComputeRegistry`。
	///
	/// 🔴 **为什么必须带出这一个布尔**（而不是让装配层自己读 `runtime.rtgiRealtime`）：
	/// 图里有 compute pass 而注册表里没有条目 = `Renderer` 构造期 throw（那条核对是
	/// compute pass 档第一刀立的）。两个判据若一个吃配置、一个吃实际图形态，"装饰器返回了
	/// false"这一格就会分家——而今天它返回 false 会先拒启动，所以两者**暂时**等价。
	/// 带出实际图形态 = 把"暂时等价"变成"结构上不可能不等价"（同 `taaDecorated` /
	/// `fsrUsable` 那条"取实际图形态而非配置推导值"的既有纪律）。
	bool rtgiTraceDecorated = false;
	/// ReSTIR DI Stage 4b：四条 DI compute pass 是否落图（门 `rtgi.di` 开 **且**图里
	/// 有 deferred light + 完整 G-buffer 契约）。装配层据此决定 `RtgiDiInitial` 节点体是否注册；
	/// 该 pass 写 `rtgi_di_out`，消费者 = deferred `light` pass（binding 57）。
	bool rtgiDiDecorated = false;
	/// AO（只剩 RTAO 一条通道）是否落图（图里有 `ao` pass **且**有 `gbuffer_normal` 附件）。
	/// 落图 = `ao.rtao` plan 已把那条 pass 的 name/state 改成 `"rtao"`。装配层据此决定建
	/// AO 条目：true = `addRtaoEntry`（条目 "rtao"，rtao.frag.spv，多绑 gbuffer_normal + TLAS），
	/// false = 图里没有 AO pass（自定义图）⟹ 不建条目。
	///
	/// 🔴 与 `rtgiTraceDecorated` 同一条「带出**实际图形态**而非配置意图」的纪律：装饰没落图时，
	/// 装配若照样建 rtao 条目 = 图上没有 state="rtao" 的 pass（该条目白建）。今天 plan 的结构化拒绝
	/// （`missingAnchor` / `missingRole`）会先拒启动，所以两者**暂时**等价；带出图形态 = 把
	/// "暂时等价"变成"结构上不可能不等价"。
	bool rtaoDecorated = false;
	/// 债-178 **接触阴影**（门 configs/shadow.lua 顶层 `contact_shadow`，三档 off/ss/rt）是否落图
	/// （档 != off **且**图里有 deferred 光照 pass **且** G-buffer 契约表齐）。落图 = 图里多了一条
	/// `contact_shadow` 全屏 pass + 一张 R8 附件，且 light 多了一条 sampleRead 输入。装配层据此决定：
	///  · 建 `contact_shadow` 条目（`addContactShadowEntry`，SPV 由**档位**选，见下面那条）；
	///  · `ensureContactShadowSlot` 领那张图的采样槽（light 条目 binding 17）；
	/// 关（出厂默认 `"off"`）= false = 两件事一件都不做，而 light 条目 binding 17 指向 1×1 白纹理。
	/// 🔴 本字段只回答「**有没有**」，「**哪一份 SPV**」由档位回答（`"ss"` 采深度、`"rt"` 追 TLAS，
	/// 两者的绑定面不同）。两个源必须合取使用（`assembleBackEnd` 里做）：只看档位而忽略本字段 =
	/// 建了一条没有 pass 执行的条目；只看本字段而不知道档位 = 选错 frag。
	/// 🔴 与 `rtaoDecorated` 同一条「带出**实际图形态**而非配置意图」的纪律：门开而装饰没落图时
	/// 装配若照样建条目 = 建了一条没有 pass 执行的条目，而图上那条 light 又没声明输入 =
	/// 采一张从未转布局的图（VVL 布局不符）。今天 plan 的结构化拒绝（`missingAnchor` /
	/// `missingRole`）会先拒启动，所以两者**暂时**等价；带出图形态 = 把"暂时等价"变成
	/// "结构上不可能不等价"。
	bool contactShadowDecorated = false;
	/// 前向点光硬阴影（门 configs/shadow.lua 顶层 `point_shadows`，两档 off/rt）是否落图
	/// （档 = "rt" 且图里有 deferred light pass 且 G-buffer 契约表齐）。落图 = 图里多了一条
	/// `point_shadow` 全屏 pass + 一张 RGBA8 附件（旧图形态兼容），可见度经按灯数伸缩的
	/// storage buffer（binding 63）由 `shadeLights` 点光分支读取；`planPointShadowRt` 保留
	/// legacy sampleRead 图边以维持既有图形态/测试契约。装配层据此建 `point_shadow` 条目并
	/// 分配可见度 buffer；关 = false = 这一段不建，scene header `pointShadowWords = 0` 精确旁路。
	/// 带出**实际图形态**的纪律同 contactShadowDecorated。
	bool pointShadowDecorated = false;
	/**
	 * B2-5：highlight 装饰**实际落图的那张申报单**（`applicable = false` = 门没开或图形态
	 * 不支持，与图里没有 highlight 一一对应）。
	 *
	 * 为什么必须随产物带出（而不是让装配层事后"重新算一遍"）：撤回这个 pass 时要还原的
	 * 跨 pass 补丁**原值**只存在于「装饰落图之前」的那一刻，事后重算问不到（图已经是
	 * 装饰后的样子）。装配层拿它调 `DynamicRenderGraph::adoptPass` 把它登记成可撤 ——
	 * 于是「启动期装饰」与「运行期插拔」吃的是同一张单子，A→B→A′ 往返判据不是自证。
	 */
	RgHighlightPlan highlightPlan;
	/**
	 * S4a：特性目录声明的图外工作项；S4b-1 起是四项（含 rtgi_tlas_refit）。
	 * 申报集稳定、不按 active 过滤；Renderer 构造时与自己的 meshlet_cull 合并，
	 * 相位/覆盖/门位机制完全沿用既有实现。
	 */
	std::vector<RgOffGraphWorkDecl> offGraphWork;
	/**
	 * S5a 第三刀：**启动那一次** `assembleGraph` 的七枚事实（种子），供建图编辑服务当基线。
	 * 它在 `compileGraphOrThrow` 里 move `desc` 之前拷出；`finalizeMeshletCullGraph` 替换
	 * `graphResult` 时随整个产物换成终图那份。调用点必须在 `assembleBackEnd` 整体 move
	 * `graphResult` **之前**把它取成局部量。
	 */
	RgGraphServiceSeed serviceSeed;
};

/**
 * 启动前置产物（loadAllConfigs 之后、registry 之前）：渲染图自检 + 建窗 + 派生量
 * （窗口 extent / show_after 诊断门控）。
 */
export struct PreWindow {
	bool headless = false;
	uint32_t headlessW = 0, headlessH = 0;  // 配置 headless_size（日志与 WindowExtent 初值用）
	uint32_t extentW = 0, extentH = 0;      // WindowExtent 初值（headless 用配置，窗口用实测像素尺寸）
	int showAfter = -1;
	bool diagShow = false;                  // show_after 诊断门控（showAfter ≥ 0 且非 headless）
	std::unique_ptr<SDLWindow> window;         // headless = nullptr
};

/**
 * 渲染图编译器自检（无 GPU，纯 CPU 图算法回归守卫，Phase 6 批次 2）——失败 =
 * 编译器/默认图被改坏，启动期报错退出（早于建窗，headless 与窗口两条路径同样被覆盖）。
 * @return false = 自检失败（失败项已在本函数内日志）
 */
export bool checkRenderGraphSelfCheck();

/**
 * 建交互窗：headless = 不建 SDL 窗返回 nullptr（日志窗口尺寸；surface 由
 * Swapchain 走 vkCreateHeadlessSurfaceEXT）；show_after ≥ 0 = 隐藏窗启动（DIAG 可见窗
 * fault 排查）。headlessW/H = 配置尺寸（日志用）。
 * @return 窗口（headless = nullptr）
 * @note 建窗失败 → 抛 std::runtime_error
 */
export std::unique_ptr<SDLWindow> createAppWindow(const RuntimeConfig& runtime,
												  bool headless, uint32_t headlessW, uint32_t headlessH);

/**
 * 启动前置（loadAllConfigs 之后、registry 之前）：渲染图自检 → 建窗 → 派生量
 * （extent / show_after 诊断门控）。
 * @param options 启动方式；`x11Window != 0` 时包装已有 X11 窗口（wx 视口），不新建 SDL 窗口
 * @return 空 optional = 自检失败（错误已在本函数内日志）
 */
export std::optional<PreWindow> prepareWindow(const StartupConfigs& configs,
	const EngineLaunchOptions& options);

/**
 * 引擎主体：配置 → 窗口/设备 → 装配 → 帧循环（`main()` 与 wx 外壳的引擎线程共用）。
 * @param options 启动方式（空 = 普通窗口路径）
 * @return 进程退出码（0 = 正常；-1 = 配置/装配/渲染失败，错误已日志）
 */
export int runEngine(const EngineLaunchOptions& options);

/**
 * 单个场景世界的一次装配 + 帧循环的入参（实现与逐段契约 = main:scene_world）。
 * 全部字段都是引用或可空回调；调用方（main:scene_host）保证它们活过本次调用。
 */
export struct SceneWorldIo {
	StartupConfigs& configs;  ///< 本场景配置（camera 会被 move 进 registry；调用方持有）
	const PreWindow& pre;     ///< 建窗派生量（持久）
	const EngineLaunchOptions& options;  ///< 启动方式（编辑器协议/外壳链接口）
	AppContext& instance;     ///< Vulkan 实例（持久）
	DeviceContext& device;    ///< 设备（持久）
	Swapchain& swapchain;     ///< 交换链（持久）
	Resources& resources;     ///< 资源层（持久；场景槽作用域由宿主开关）
	/// 玩法/脚本侧场景激活车道（持久层；空 = 旧路径不接线）。世界装配期放进 registry ctx，
	/// `play_script` 的 `request_portal` 写它，场景宿主在帧边界 drain。
	std::shared_ptr<SceneActivationMailbox> sceneMailbox;
	/// 引擎侧高频性能测量源（场景宿主持久持有；场景世界帧尾喂样本，场景切换时 reset）。
	std::shared_ptr<FramePerfTracker> perfTracker;
	/// 性能汇总票据通道（owner = 持久帧边界；跨场景存活，场景世界只挂 drain 钩子）。
	std::shared_ptr<EditorTicketChannel> perfTicketChannel;
	/// RPC 场景作用域 provider 的注册口（app 持久层提供；空 = RPC 未启用/打包排除）。
	/// 场景装配时 set(provider)，卸载析构前 set(nullptr)：无场景世界时宿主回 503。
	std::function<void(std::shared_ptr<RpcProvider>)> rpcSetProvider;
	/// 帧边界 poll（app 持久 RPC 宿主；空 = 不 poll）。钩子内先 settle 再 poll。
	std::function<void()> rpcPoll;
	std::function<bool()> frameBoundaryLeave;  ///< 帧边界退出判据（场景宿主；空 = 不询问）
	std::function<void()> onSceneReady;        ///< 世界装配完成、帧循环前回调（可空）
};

/**
 * 装配并运行一个场景世界，直到 AppExit / frameBoundaryLeave / 渲染错误。
 * 返回即整个场景世界已析构（换场/卸载的下一个动作因此安全）。
 * @return 0 = 正常收尾；-1 = 装配/渲染错误（已日志）
 */
export int runSceneWorld(SceneWorldIo& io);

/**
 * 运行期场景宿主：持久设备层之上驱动初始场景 → 换场/卸载 → 退出的外层循环。
 * 命令来源 = 编辑器协议单槽意图（latest-wins）或无头探针 `KDX_SCENE_PROBE`；
 * 换场前在 CPU 侧完整校验目标场景，失败保留旧场景（详见 main:scene_host 文件头）。
 * @return 0 = 正常退出；-1 = 场景装配/渲染错误
 */
export int runSceneHost(AppContext& instance, DeviceContext& device, Swapchain& swapchain,
	Resources& resources, const StartupConfigs& configs, const PreWindow& pre,
	const EngineLaunchOptions& options);

/**
 * wx 编辑器外壳入口（定义在 `main:wx`）：建 wxFrame/视口/操作面板，在引擎线程上调用
 * `runEngine`（`x11Window` = 视口 XID）。`main()` 见到 `--wx` 时调用本函数。
 * @param argc/argv 原样透传（wxEntry 需要）
 * @return 进程退出码
 */
export int runWxEditor(int argc, char** argv);

// ── 编辑器外壳的非 wx 支撑状态（定义在分区 main:shell_state；wx 控件只在 main:wx）──

/**
 * 一个项目的检查结果（项目大厅/直接启动共用）：清单事实 + 健康检查摘要。
 * 由 `inspectEditorProject` 从 `project_model` / `project_model_health` 的产物整理成
 * 可直接显示的文本行；它不承载 doc 内容，也不做任何写盘。
 */
export struct EditorProjectInfo {
	std::string rootDir;              ///< 项目根（绝对路径 = 运行期 configDir）
	std::string name;                 ///< 显示名（清单 name，隐式项目 = 目录名）
	bool explicitManifest = false;    ///< 是否有（且成功解析了）project.lua
	std::string entryScene;           ///< 入口场景 id（空 = 单场景默认）
	std::string entrySource;          ///< 入口裁决来源名（manifest/scene_profile/default）
	std::vector<std::string> sceneLines;  ///< 场景清单展示行（id (label, kind)）
	std::vector<std::string> issueLines;  ///< 健康检查 issue 行（severity scope file:field: message）
	size_t errors = 0;                ///< Error 条数（>0 默认不许打开，见设计 §2.4）
	size_t warnings = 0;              ///< Warning 条数
	size_t infos = 0;                 ///< Info 条数

	/** 没有 Error（Warning/Info 不阻止打开项目）。 */
	[[nodiscard]] bool ok() const { return errors == 0; }
};

/**
 * 打开并检查一个项目目录（不启动引擎）：`loadProjectCatalog` + `checkProjectHealth`。
 * 模型文件存在性只在 CWD 下确实有 models/ 时按运行期口径检查（项目目录不是模型根）。
 * @param projectDir 项目根目录（相对路径按 CWD 解析）
 * @return 检查结果；错误 = 项目打不开（清单不合法/目录不存在），消息点名文件与字段
 */
export std::expected<EditorProjectInfo, std::string> inspectEditorProject(
	const std::string& projectDir);

/**
 * 检查结果的多行简报（大厅详情框 / 启动日志）：名称、清单类型、入口、场景列表、健康计数与 issue。
 * @param info inspectEditorProject 的产物
 * @return UTF-8 多行文本（末尾带换行）
 */
export std::string formatProjectSummary(const EditorProjectInfo& info);

/**
 * 项目目录绝对化（去尾分隔符、规范化）；失败时原样返回。打开项目前统一走这里，
 * 保证 `KDX_CONFIG_DIR` 与最近项目列表存的是同一个路径。
 * @param dir 目录（可相对 CWD）
 * @return 绝对路径（不保证存在）
 */
export std::string absoluteEditorProjectDir(const std::string& dir);

/**
 * 最近项目列表的用户级状态文件：`$XDG_CONFIG_HOME/kdx/editor_recent.txt`，
 * 未设 XDG 时 `$HOME/.config/kdx/editor_recent.txt`（Windows 回退 `%APPDATA%`）。
 * 它不是项目文档（设计 §2.2「编辑器本地状态」），不进项目目录。
 * @return 文件路径；无可用用户目录 = 空串（调用方只提示，不崩）
 */
export std::string editorRecentProjectsPath();

/** 读最近项目列表（一行一个绝对路径；`#` 开头 = 注释；读失败 = 空列表）。 */
export std::vector<std::string> loadRecentProjects();

/**
 * 写最近项目列表（必要时创建父目录）。
 * @return false = 路径不可用或写失败（调用方只提示，不崩）
 */
export bool saveRecentProjects(const std::vector<std::string>& projects);

/**
 * 把一个项目放到最近列表最前（去重、封顶 12 条）；只改内存列表，不写盘。
 * @param projects 列表（原地修改）
 * @param dir 项目目录（已绝对化）
 */
export void rememberRecentProject(std::vector<std::string>& projects, const std::string& dir);

/**
 * 引擎线程入口（定义在 main:shell_state）：跑 `runEngine` 并把退出结果写回协议的外壳生命周期；
 * 异常落在状态行与日志，不让 std::terminate 带走整个编辑器。
 * @param options 启动方式（编辑器协议/外壳链接口）
 */
export void runEngineThread(EngineLaunchOptions options);

/**
 * wx 编辑器命令行解析结果（`--project DIR` / `--config-dir DIR` / 位置项目目录三者等价；
 * 其余参数保留给 wxEntry）。编辑器没有默认项目：project 空 = 进项目大厅。
 */
export struct WxLaunchArgs {
	std::vector<std::string> storage;  ///< 过滤后的参数本体（保持指针稳定）
	std::vector<char*> argv;           ///< 给 wxEntry 的 argv（末尾 nullptr）
	std::string project;               ///< 启动项目目录；空 = 项目大厅
	std::string error;                 ///< 解析错误（例如 --project 缺值）
};

/**
 * 解析 wx 编辑器命令行（定义在 main:shell_state；非 wx，可被外壳单独复核）。
 * @param argc/argv 进程参数
 * @return 保留参数 + 启动项目目录（project 空且 error 空 = 无默认项目，进大厅）
 */
export WxLaunchArgs parseWxLaunchArgs(int argc, char** argv);

/**
 * 启动项目目录裁决（定义在 main:shell_state）：命令行显式目录优先，其次
 * `KDX_CONFIG_DIR`（自动化/`just wx-editor DIR`）；都空 = 无默认项目（进大厅）。
 * @param explicitDir 命令行传入的项目目录（空 = 未传）
 * @return 绝对化项目目录；空 = 进项目大厅
 */
export std::string resolveLaunchProject(const std::string& explicitDir);

/**
 * 项目大厅详情框的预览文本（定义在 main:shell_state）：检查目录并格式化简报；
 * 目录打不开 = 显示可归因错误。
 * @param dir 待预览项目目录
 * @return UTF-8 文本
 */
export std::string formatProjectPreview(const std::string& dir);

/**
 * 项目/场景/资产目录 → 协议观测（定义在 main:shell_state；与 scriptsDir 同一个发布处、
 * 同一个单写者）。sceneDir = configDir/scenes（不存在 = 项目根），assetDir = CWD/models
 * 的绝对路径；面板的「打开目录」按钮只读这三个字段。
 * @param protocol 编辑器协议（引擎线程启动期调用一次）
 */
export void publishSessionPaths(EditorProtocol& protocol);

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
 * @note 任何图错误、或任何「配置请求了本图接不了的能力」→ 抛 std::runtime_error
 */
export CompiledGraphResult compileGraphOrThrow(const char* path, const RuntimeConfig& runtime,
	const RgCapability& capability, bool includeMeshletCull = false,
	std::shared_ptr<const RgPlanProvider> planProvider = nullptr,
	bool sceneHasTransmission = false);

/**
 * 按 runtime 的 water / vfx 门装载 Lua plan provider（各自 `data/plans/<feature>_plan.lua`）。
 * 全部门关 = 返回空（不读脚本）；任一门开但脚本装载失败 = 返回空 + error，调用方拒启动。
 * @param runtime 运行配置（只读 water.enabled / vfx.enabled）
 * @param error 失败消息（多枚失败逐条累积）
 * @return provider（全部门关或任一失败时为空）
 */
export std::shared_ptr<const RgPlanProvider> loadPlanProvider(const RuntimeConfig& runtime,
	std::string& error);

/**
 * `loadPlanProvider` 的装配版本——任一特性门开而脚本装载失败 = 抛启动错误
 * （不回落 C++ plan；一个特性只能有一个 plan owner）。全部门关 = 返回空。
 * @param runtime 运行配置
 * @return provider（全部门关时为空）
 */
export std::shared_ptr<const RgPlanProvider> loadPlanProviderOrThrow(
	const RuntimeConfig& runtime);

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
	const MeshletCullService* cullService, CompiledGraphResult& graphResult);

/**
 * S3d：启动期把 `shadow.quality` 的解析结果写成装配事实（在 ShaderRegistry 之前调用一次）。
 * @param capability 与 compileGraphOrThrow 共用的能力快照
 * @param runtime 已解析的 runtime 配置
 * @throw std::runtime_error：槽未解析 / 目录实现漏声明 shadowMode（不静默换档）
 */
export void setResolvedShadowModeFromAssembly(const RgCapability& capability,
	const RuntimeConfig& runtime);

/**
 * push data 容量契约（Phase 5）：shader object + descriptor heap 模式无 pipeline
 * layout，per-draw push data（DrawArgs 4B——Phase 7b+ 仅 objectIndex，vkCmdPushDataEXT）
 * 受设备硬限约束
 *（双驱动实测 256B）：① maxPushDataSize（descriptor heap 专属 limit，
 * VUID-VkPushDataInfoEXT-offset-11243）② maxPushConstantsSize（经典
 * VkPhysicalDeviceLimits）。超限 = 设备不支持，启动期报错优于运行时静默布局错配。
 * @note 超限 → 抛 std::runtime_error
 */
export void checkPushDataLimits(const DeviceContext& device);

/** Phase 5.5 IBL 风格契约检查（validateEnvironmentContract）已删（2026-10-18 图变体
 *  收敛刀②.2）：它检查的是「styles 表引用 model_pbr_ibl/model_vegetation/model_light
 *  而未启用 environment」，这三条 forward 规格与 styles 表同刀删除；deferred 路的 env
 *  消费在 light 条目侧本就有占位回落（env 未上传 = 槽 0 + mipRange=0 恒不采样），
 *  无「声明未映射」形态可校验。
 */
/** 按 file 去重的已上传模型（instancing：同文件一次解析一次上传，entities 共享资产）。 */
export struct UploadedModel {
	std::string file;
	std::unique_ptr<GltfModel> model;
	std::vector<uint32_t> assetIds;    // per-primitive 网格资产 id
	ModelTextureIds textureIds;        // per-primitive 纹理资产 id 四元组（base/normal/orm/emissive，Phase 8 ③）
	uint32_t instances = 0;            // entities 引用计数（日志）
	/**
	 * 该模型的资产 sidecar（`models/<name>.kdx.lua`，债-161 批 B；nullopt = 无 sidecar = 门关）。
	 * 键与 `file` 一对一（A6），装载点 = `uploadModelFile`（对账 + 风格合并都在那里，失败即拒启动）。
	 * 🔴 **它不是风格的第二份真相**：管线条目吃的是装载期已并进 `GltfPrimitive::style` 的投影，
	 * 本字段现存的消费 = `asset.unitScale`（rootTransform）+ 后续 Phase 的 bounds/pack 对账
	 * （plan §4）。aa_target（内存合成模型）恒 nullopt。
	 */
	std::optional<AssetProfile> profile;

	/**
	 * 该模型的**资产单位修正**（rootTransformOf 的 unitScale 入参）。无 sidecar = 1.0f
	 * ⟹ applyUnitScale 恒等早退 ⟹ 逐位不变。读法收在本函数一处：消费侧（main:scene）不必
	 * import asset_profile 就能拿到那枚数，"profile 缺省语义"因此只有一个拼写处。
	 */
	float unitScale() const { return profile ? profile->asset.unitScale : 1.0f; }
};

/** A0+A1+A2 上传产物（资产数据在 Resources 资产表；GltfModel 活到 C 阶段管线烘焙）。 */
export struct UploadedAssets {
	std::vector<UploadedModel> models;
	std::map<std::string, size_t> modelOf;  // file → models 下标
	// 批 12.6 T4 细线靶**不在此另立字段**：它是内存合成的 GltfModel，走的就是 models
	// 那条去重表（键 = aaTarget::kModelKey），字段化 = 第二份真相。
};

/**
 * 簇产物容器（★0-b2，装配层持有；docs/mdi_plan.md §9 ★0-b2）。
 *
 * 🔴 **为什么不进 UploadedAssets**（ECS 规范 5，"第二份真相"红线）：UploadedAssets 的
 * 语义是"**已上传 GPU** 的东西"，而 ★0-b2 只加载、只校验、只打日志，**什么都没上传**
 * ——放进去会让"uploaded"一词同时指两件事。落点 = 装配层独立持有（main_impl 与
 * AssetTable 同层声明）；解析出的 MeshletAsset 在这里**活着**，★1-a 直接消费本容器，
 * 不再走一遍装配管线。
 * 键 = 模型路径（SceneEntityDesc.file，CWD 相对，与产物路径约定同源）；
 * 值 = 经校验的只读视图（meshlet_asset 读取侧）。门开且加载成功才有条目——
 * 门关 = 空容器零装配（逐位不变构造性成立）。
 */
export struct MeshletAssetStore {
	std::map<std::string, MeshletAsset> byFile;
};

/**
 * A1 模型解析+顶点上传 + A2 纹理上传（A0 内建 cube 上传已随内建几何删除）。段契约：几何分配走几何段，
 * 纹理分配走纹理段；几何段期望槽号仍由 AssetTable::expectedGeometrySlot 校验，纹理首槽
 * = 白由纹理段首槽校验。
 * ★0-b2：A1 去重循环里挂簇产物**加载**（门 = `meshletAssets` **AND** 该模型路径旁有
 * `.meshlets.bin`）；★1-a0：加载成功后同处挂 **4 段 GPU 上传**（`meshletGeometry`，
 * 键与 `meshlets` 同源 = 模型路径；🔴 容器元素是 `VmaBuffer`，调用方必须让它在
 * `MeshletAssetStore` 同一作用域存活——AGENTS 生命周期红线）。
 * 门关 = 两者一行都不执行（逐位不变构造性成立）；门开 = 只多分配 buffer + 日志，
 * 不碰上传路径、不建条目、不领 heap slot、不写描述符 ⟹ 图像仍逐位不变。
 * @note 任一加载/上传失败 → 抛 std::runtime_error（启动期 catch 退出）；
 *       簇产物是**可选加速资产**，其加载失败与 GPU 上传失败**都不抛**（WARNING + 回落，
 *       见 meshlet_asset / meshlet_geometry）
 */
export UploadedAssets uploadModelAssets(DeviceContext& device, Resources& resources,
								 SamplerLibrary& samplers, AssetTable& assets, const SceneConfig& scene,
								 bool meshletAssets, MeshletAssetStore& meshlets,
								 MeshletGeometryStore& meshletGeometry);

/**
 * entity → 它在 `UploadedAssets::modelOf` 去重表里的**键**；不走模型路（未知类型）= nullopt。
 *
 * 键的来源只有两种：`"model"` = 文件路径（`ent.file`），其余（`aa_target` 与全部 `proc_*`
 * 预设，清单 = `procedural_presets.cppm`）= 内存合成模型的**模块常量键**——合成模型没有路径，
 * 拿 `ent.file`（空串）当键会让所有合成类型互相撞键，第二枚起直接复用第一枚的几何。
 *
 * 🔴 **为什么提到主接口而不是两个分区各写一份**：`main:assets` 的上传循环与 `main:scene` 的注册
 * 循环**必须算出同一个键**——两处各写一份 `type ==` 三元链，加类型时漏改一处就是「上传了两份
 * 几何」或 `modelOf.at()` 当场抛（`UploadedAssets` 注释里那条「不另立字段 = 第二份真相」是同一条
 * 理由）。先例 = `orThrow` 因同样的跨分区共用而提到本接口。
 *
 * @param ent scene.lua 解析出的实体描述
 * @return 去重键；nullopt = 该实体不走模型路
 */
export std::optional<std::string> modelDedupKeyOf(const SceneEntityDesc& ent);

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
export void buildSceneTlas(RtAssembly& rtAssembly, entt::registry& rg, bool enablePreviousRing);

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
	std::optional<RtgiSurfaceBake>& rtgiSurfaceBake);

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

/**
 * Phase 5.5 环境 cubemap 上传（scene.lua environment 段，faces 按 Vulkan 层序 0-5）+
 * SceneEnv 回填（intensity/mipRange）。**调用序契约**：env 纹理走纹理段，白纹理首槽由段
 * 首固定校验；env 上传仍须在管线烘焙前完成（addModelEntry 查 getEnvTexture 烘焙 binding 4/5）。
 * environment.hdr 非空 = 优先 Radiance .hdr 路径（.hdr 属 gitignore 本地素材，缺失告警
 * 回落 faces 六面 PNG，干净 checkout 仍可运行）。
 * @note 文件读取 / cubemap 创建失败 → 抛 std::runtime_error
 */
export void uploadEnvironment(Resources& resources, Environment& env, DeviceContext& device,
							  const SceneConfig& scene, entt::registry& registry);

/**
 * sidecar 场景默认的**装配期接线**（规则本体不在这里，在 `scene_sidecar_defaults`）：
 * 从 `assets.models[].profile` 收集带 `scene` 段的 sidecar → 合并进 `scene`（就地改写）→
 * 把收集结果 emplace 进 registry ctx（热重载要重放的那份输入）→ **补写** `SceneEnv` 的
 * exposure / aoStrength。
 *
 * 🔴 调用时序契约 = `uploadModelAssets` **之后**（profile 是它的产物）、`uploadEnvironment`
 * 与 `registerSceneEntities` **之前**（那两步才是吃 `environment` / `lights` 的人）。
 * 为什么还要补写 ctx：`SceneEnv` 由 `wireSceneEnvContexts` 在**建后端之前**就 emplace 了，
 * 那时 scene.lua 里还没有这些值（出厂态它们已搬进 sidecar）——不补写 = 出厂 AO 强度停在
 * 引擎默认 0 = 截图锚必红（时序与六枚覆盖标志的完整论述 → docs/场景配置下沉_plan.md）。
 * @note 多模型都带 scene 段 = 抛（拒启动，消息点名两个 sidecar；orThrow 口径）
 */
export void applySceneDefaultsFromSidecars(SceneConfig& scene, const UploadedAssets& assets,
	entt::registry& registry);

/**
 * 装配期「**sidecar 派生事实**」这一段的唯一入口：把通用的步骤按固定次序串起来——
 * ① `applySceneDefaultsFromSidecars`（sidecar `scene` 段 → SceneConfig + SceneEnv 补写）
 * ② `buildPlayRequestFromSceneConfig`（scene.lua 的 `play` 块 → PlayRequest ctx）
 * ③ RTGI 网格 AABB 落地（显式 `rtgi.grid` > 模型 sidecar `asset.aabb` × 实体摆位推导 > 默认）。
 * 🔴 为什么包成一步：两者是同一条缝的两半（吃同一份 `UploadedAssets.models[].profile`，
 * 时序契约逐字相同 = uploadModelAssets 之后、wireHotReload 之前），**分开调就会有人只调一半**——
 * 少了 ① 是出厂 AO/曝光回默认（画面漂，看得见），少了 ② 是试玩静默不接（看不见）。
 * 次序在这里定死，调用点一行。
 * 子系统专属的派生事实（如可摆放资产目录）由 `main:subsystems` 的通用挂点
 * `wireSubsystemsAfterAssets` 接在 `uploadModelAssets` 之后、`registerSceneEntities` 之前；
 * 本接口不点名任何子系统。
 * @note 两步各自的三态与失败口径（合并冲突 = 抛 / 无登记 = 不建）在各自的声明与定义处，
 *       本函数不加任何判据。
 */
export void applySidecarDerivedFacts(SceneConfig& scene, const RuntimeConfig& runtime, const UploadedAssets& assets, entt::registry& registry);

/** 场景档 emissive_fixture_lights：真实发光图元 → 点光（追加进 scene.lights）；同时应用
 *  rtgi_emissive_scale 覆盖；必须在 uploadModelAssets 后、灯容量/实体注册前调用。 */
export void appendEmissiveFixtureLights(SceneConfig& scene, RuntimeConfig& runtime, const UploadedAssets& uploaded);

// ── 通用子系统生命周期挂点（定义在 main:subsystems；声明保持中性，不含任何子系统专属类型/名）──
// 主路径只调用这些固定阶段函数；是否分发到某子系统完全由 registry ctx 的 ActiveSubsystems
// （来自 subsystems.lua 声明）决定，且只有 main:subsystems 知道具体子系统实现。

/**
 * 资产上传之后、实体注册之前的子系统阶段挂点。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx）
 * @param assets 已上传资产（UploadedAssets 产物）
 */
export void wireSubsystemsAfterAssets(entt::registry& registry, const UploadedAssets& assets);

/**
 * 实体注册之后、物理场景接线之前的子系统阶段挂点。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx）
 * @param scene 场景配置（子系统基线/默认来源）
 * @param assets 资产表（子系统投影读资产元数据）
 * @param device 设备上下文（可空：子系统只借指针，不持有；空 = 不接运行期重载）
 * @param resources 资源层（可空：同上）
 * @param environment 环境服务（可空：同上）
 */
export void wireSubsystemsAfterEntities(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device, Resources* resources,
	Environment* environment);

/**
 * 物理场景接线之后的子系统阶段挂点（帧循环之前一次；子系统在帧钩子上装投影）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可挂帧钩子/写 ctx）
 */
export void wireSubsystemsAfterPhysicsScene(entt::registry& registry);

/**
 * RTGI 启动 pass 之前的子系统阶段挂点（子系统首版数据在此就地应用到场景）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx/实体组件）
 * @param scene 场景配置（子系统文档路径/data 来源）
 */
export void wireSubsystemsBeforeRtgi(entt::registry& registry, const SceneConfig& scene);

/**
 * RTGI 烘焙之后、后端装配之前的子系统阶段挂点。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可写 ctx）
 * @param rtgiSkyFrozen true = RTGI 烘焙已内嵌启动期天空表
 */
export void wireSubsystemsAfterRtgiBake(entt::registry& registry, bool rtgiSkyFrozen);

/**
 * 渲染后端装配之后、帧循环之前的子系统阶段挂点（`assembleBackEnd` 之后由 `main:scene_world`
 * 调一次）。按 registry ctx 的 `ActiveSubsystems` 声明顺序分发；当前 = 声明了
 * `shader_playground` 时装配 `/camera` 相机命令服务（`CameraRpcService` 写入 registry ctx）。
 * `renderer` / `shaderRegistry` 预留给后续热重载挂点，本批服务不消费它们（只借引用，不持有）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统写 ctx）
 * @param renderer 已装配的渲染器（调用序契约 = `assembleBackEnd` 之后）
 * @param shaderRegistry 已装配的管线表（同上）
 */
export void wireSubsystemsAfterRenderer(entt::registry& registry, Renderer& renderer,
	ShaderRegistry& shaderRegistry);

/**
 * 帧边界装配阶段的子系统挂点（插在 wireHotReload 之后，由 wireFrameBoundaryServices 调一次）。
 * @param registry 场景 registry（读 ActiveSubsystems；子系统可追加 ConfigReloadHook）
 */
export void wireSubsystemsFrameBoundary(entt::registry& registry);

/**
 * 场景换场前的子系统 CPU 预检（不碰 GPU；返回可读错误串则拒绝换场、保留旧场景）。
 * @param scene 目标场景配置（子系统配置来源）
 * @param activeSubsystems 本次启动声明的子系统名（保声明顺序）
 * @return nullopt = 通过；有值 = 第一个子系统的可读错误原因
 */
export std::optional<std::string> precheckSubsystemsScene(const SceneConfig& scene,
	const std::vector<std::string>& activeSubsystems);

/**
 * 子系统对「当前生效环境来源」的只读投影（空串 = 未装配/无覆盖）；供需要与
 * 子系统环境同源的启动期消费者使用，主路径不感知具体子系统语义。
 * @param registry 场景 registry（读 ActiveSubsystems 与子系统 ctx）
 * @return 生效来源路径；空串 = 回落场景配置
 */
export std::string subsystemEffectiveEnvSource(entt::registry& registry);

/**
 * P2b：场景是否需要标准透射（任意 primitive 的 `transmissionFactor > 0`）——`material.transmission`
 * 自动激活的唯一判据。判据源 = `UploadedAssets` 的 `GltfPrimitive`（图编译在 C1 之前，材质表
 * 那时还不存在）。不看 `alphaModeBlend`（既有透明路径不需要背景色副本）。定义在 main:assets。
 * @param uploaded 已解析/上传的资产
 * @return true = 图里要插 transmission_copy、领 transmission_color
 */
export bool sceneNeedsTransmission(const UploadedAssets& uploaded);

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
	uint32_t lightCapacity, vk::Extent2D renderExtent);

/**
 * BLEND 图元的**装配期对账**（透明混合管线刀2）：有 BLEND 图元而 ① 图里没人画透明段
 * 或 ② 没有 env cubemap ⟹ **抛**（拒启动），两条的症状与"为什么必须早于 C1"的实测
 * 全在定义处注释（main_scene.cppm）。
 * 🔴 调用时序契约 = `uploadEnvironment` 之后、`bakePipelineEntries` **之前**。
 */
export void validateBlendSupport(const UploadedAssets& uploaded, const Environment& env,
	const CompiledRenderGraph& graph);

/**
 * C1：管线条目烘焙（per **unique 模型**——instancing 共享条目；addModelEntry 按
 * (规格,顶点 slot,base/normal/orm/emissive 纹理 slot,sampler slot) 组合去重兜底）。
 * 渲染模式路由（2026-12-24 收敛）：CPU 装载边界解析好的数值 `RenderMode`（sidecar 显式
 * `render_mode` 覆盖 + 物理事实回落）→ resolvePipelineSpecName 按数值查族表；不再有 style/
 * 材质名 pattern 字符串匹配（`material_styles` 兜底已删除）。forward 的 styles 表半边已随刀②.2 删除。
 * DIAG style_dist/tex_dist：per-模型渲染模式/纹理 slot 分布日志。
 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse` **SAMPLED_IMAGE** 槽（透给 addModelEntry 的
 *        binding 52；transparent 条目 = addModelEntry 路，故本刀必须拿到它）。来源 =
 *        `ensureRtgiDiffuseFullSlot`，🔴 **必须早于本函数**（mapping 烘后不能换槽）；门关 = 1×1
 *        fallback 的槽号（**不是** 0——0 号槽是白纹理那类合法资源，随便指会撞 VVL 描述符类型不符）
 * @param aoSlot AO 可见度（r8_unorm）的 **SAMPLED_IMAGE** 槽（透给 addModelEntry 的 **binding 46**；
 *        `transparent.frag` 自 2026-11-06 起采它，rtao 档乘在 GI 项上）。来源 = `ensureAoSlot`，
 *        🔴 **必须早于本函数**（同 binding 52 那条：mapping 烘后不能换槽）。`ensureAoSlot` 幂等 ⟹
 *        后面 light 条目与 ao/tonemap/taa/ao_apply 条目再 ensure 拿到的是**同一枚**号。
 * @param transmissionColorSlot P2b：透射背景副本的 **SAMPLED_IMAGE** 槽（addModelEntry 的
 *        **binding 55**）。nullopt = `material.transmission` 没落图 ⟹ 条目绑白纹理首槽
 *        （SampleLevel 恒 1.0）；有值 = `ensureTransmissionColorSlot` 的 sampled 槽，
 *        🔴 **必须早于本函数**（同 binding 52/46 的时序契约）。
 * @param pointShadowSlot P2b：点光硬阴影旧 RGBA8 附件的 **SAMPLED_IMAGE** 槽（历史
 *        addModelEntry binding 14；P2-I I1 后 shader 改读 binding 63 可见度 SSBO，参数保留
 *        以兼容既有 descriptor 条目/图形态；SPV 未声明时过滤不烘）。nullopt = 不落图。
 */
export void bakePipelineEntries(UploadedAssets& uploaded, const SceneConfig& scene,
								ShaderRegistry& pipelines, Resources& resources,
								SamplerLibrary& samplers, AssetTable& assets,
								RenderTargetCache& rtCache, uint32_t rtgiDiffuseSlot,
								uint32_t aoSlot, std::optional<uint32_t> transmissionColorSlot,
								std::optional<uint32_t> pointShadowSlot);

/**
 * 克隆管线条目（Phase 10 批 10.5 picking / 10.7 highlight，门 = `diagnostics.picking`
 * 默认关 = 零条目追加）。契约 = **模型条目烘焙完成后立即调用**（克隆只认 modelEntry 位，
 * 天空盒/光等后续条目在不在表内无关）。两个用途同门——高亮依赖点选出结果，单独开高亮
 * 无意义。★0-b2 起自 main() 抽出（main 行数红线 120，装配层预算被簇容器占满；
 * 纯代码搬移零行为变化）。
 */
export void addDiagnosticCloneEntries(ShaderRegistry& pipelines);

/**
 * G-buffer 领槽 + light 条目（Phase 7 D1；批 15.1 前半把领槽条件放宽到
 * `deferredMode || ssrDecorated` 后抽成 helper 控 assembleBackEnd 行数）。
 * 领槽 = ensureDeferredGBufferSlots（幂等，light / ssr 条目复用同一组槽号）；light
 * 条目仅 deferred 建（无 G-buffer 附件的自定义图接不了 light pass，ssr 装饰器的跳过条件 3
 * 也保证 ssrDecorated ⟹ 图里 kGBufferAttachments 契约表全部通道都在 ⟹ 槽可领）。
 * 定义在 main:assets（与 bakePipelineEntries 同属"烘画东西/打光的条目"，且共用
 * evssmMomentsSlotOf 这个幂等发号 helper）；调用点在 main:scene 的 assembleBackEnd。
 * @param rtgiDiffuseSlot 实时 RTGI 的 `rtgi_diffuse_full` SAMPLED_IMAGE 槽（light 条目 binding 52；
 *        来源 = `ensureRtgiDiffuseFullSlot`，与 bakePipelineEntries 拿到的是**同一枚**槽号——两个
 *        条目吃同一组堆槽，36..45 / 48..51 同先例）
 * @param rtgiDiOutSlot ReSTIR DI 直出 `rtgi_di_out` 的 SAMPLED_IMAGE 槽（light 条目 binding 57；
 *        来源 = `ensureRtgiDiOutSlot`（图事实 `rtgiDiDecorated`）或复用 fallback）
 * @param contactShadow 债-178 **接触阴影档位**（三档枚举）。🔴 调用点传的是**图事实与档位的合取**：
 *        图里没落那条 pass（`contactShadowDecorated == false`）就传 `off`，落图了才传配置那一档
 *        ——图事实决定「有没有」，配置只决定「哪一份 SPV」。两个源分开的后果 = 建了一条没有
 *        pass 执行的条目（今天 `contact_shadow.*` plan 的结构化拒绝会先拒启动，两者**暂时**
 *        等价；吃图形态 = 把"暂时等价"变成"结构上不可能不等价"，逐字同 `rtaoTlasSlotOrThrow`
 *        那条纪律）。
 * @param contactTlasSlot 接触阴影 pass 的 TLAS 堆槽（**只有 `rayTraced` 档读**；其余档 = nullopt，
 *        判点在 `main:shadow_slots::contactTlasSlotOrThrow`）。两张阴影 RT 槽由本函数无条件领
 *        （reserved 附件常驻）；基础 light 条目绑白纹理，带 flag 的变体绑真槽。
 * @param assets 资产表（取 1×1 白纹理槽作基础 light 的 binding 17/19 回落）
 * @param pointShadows 前向点光硬阴影档位（调用点传**图事实与档位的合取**，同 contactShadow）
 * @param pointTlasSlot 点 shadow pass 的 TLAS 堆槽（只有 `"rt"` 档读；判点在
 *        `main:shadow_slots::pointShadowTlasSlotOrThrow`）
 * @return G-buffer 5 个堆槽号；既非 deferred 也非 ssr 时为空 optional（此时不建 light 条目）
 * @note G-buffer RT 创建失败 → 抛 std::runtime_error
 */
export std::optional<std::array<uint32_t, 5>> gBufferSlotsAndLightEntry(
	Resources& resources, SamplerLibrary& samplers, RenderTargetCache& rtCache,
	Swapchain& swapchain, ShaderRegistry& pipelines, AssetTable& assets, bool deferredMode,
	bool ssrDecorated, uint32_t rtgiDiffuseSlot, uint32_t rtgiDiOutSlot,
	ContactShadowMode contactShadow = ContactShadowMode::off,
	std::optional<uint32_t> contactTlasSlot = {}, PointShadowMode pointShadows = PointShadowMode::off,
	std::optional<uint32_t> pointTlasSlot = {});

/** A3d-1 材质标定 debug 视图片段装配（定义住分区 main:material_debug；门关 = 零设备调用）。 */
export void registerMaterialDebugPass(ComputeRegistry& registry, DeviceContext& device,
	Resources& resources, RenderTargetCache& rtCache, SceneDataService& sceneData,
	const std::optional<std::array<uint32_t, 5>>& gbSlots, vk::Extent2D renderExtent,
	bool decorated, uint32_t viewCode);

// ── 烘焙后光追槽解析（定义住分区 main:shadow_slots；判据 = 生命周期阶段 + 输入输出类型，
//    文件头注释在那里）。四个函数/结构在 main.cppm 声明、main:impl 的 main() 经主接口可见。 ──

/** RTAO 的 TLAS 蕴含判点（rtao 落图而 TLAS 不在场即抛，未落图 = nullopt）。 */
export std::optional<uint32_t> rtaoTlasSlotOrThrow(bool rtaoDecorated,
	const RtgiBake& rtgiBake);
/** 接触阴影档位的 TLAS 蕴含判点（"rt" 档而 TLAS 不在场即抛，off/ss = nullopt）。 */
export std::optional<uint32_t> contactTlasSlotOrThrow(ContactShadowMode mode,
	const RtgiBake* rtgiBake);
/** 前向点光硬阴影档位的 TLAS 蕴含判点（"rt" 档而 TLAS 不在场即抛，off = nullopt）。 */
export std::optional<uint32_t> pointShadowTlasSlotOrThrow(PointShadowMode mode,
	const RtgiBake* rtgiBake);

/** 烘焙后一次查完的 TLAS 槽 + 两档阴影档位（时序契约 → main:shadow_slots 定义处）。 */
export struct PostBakeTlasSlots {
	std::optional<uint32_t> rtao;
	ContactShadowMode contactShadow = ContactShadowMode::off;
	std::optional<uint32_t> contact;
	PointShadowMode pointShadows = PointShadowMode::off;
	std::optional<uint32_t> point;
};

/** 取图事实 + 调三个 *OrThrow + 带出两档档位；必须在 move(graphResult) 之前调。 */
export PostBakeTlasSlots wirePostBakeTlasSlots(const CompiledGraphResult& graph,
	const RtgiBake& bake);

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

/**
 * ReSTIR DI 的**档位三元组**（门 + 两个互斥的非默认 mode）。
 *
 * 🔴 为什么是一枚 struct 而不是三个散 bool：`assembleBackEnd` 的实参是一长串同型 bool，
 * 中间插一格而漏改一处调用点 = 编译器不响、后面的 bool 整体串位（本仓实测过）。把这三枚
 * 由同一个配置源收敛成一个具名值，既堵住串位，又给"mode 的互斥/蕴含判点在哪一层"一个
 * 明确的落点（判点仍在 `assembleRtgiDi`，本结构只负责**带值**）。
 */
export struct RtgiDiModeConfig {
	bool di = false;         ///< `rtgi.di`：子系统门
	bool pairwise = false;   ///< `rtgi.di_pairwise`：spatial 的 pairwise MIS
	bool raytraced = false;  ///< `rtgi.di_raytraced`：temporal + spatial 的 ray-traced 纠正
};

/** 三枚键 → 一枚档位值的**唯一**读取点（散在调用点各读各的 = 串位的入口）。 */
export inline RtgiDiModeConfig diModeFromConfig(const RuntimeConfig& cfg) {
	return {.di = cfg.rtgiDi, .pairwise = cfg.rtgiDiPairwise,
		.raytraced = cfg.rtgiDiRaytraced};
}

/**
 * C2/C2b：场景实体注册——per **entity**：模型 / proc_* 预设 entity（rootTransform =
 * T·Rx·Ry·Rz·S，旋转应用序 X→Y→Z）+ 独立实例矩阵槽；灯 entity（index = lights 列表位，
 * 正序契约：deferred 全数组按 index 落槽）。矩阵容量契约：实例槽超
 * kSceneMatrixCapacity → 抛 std::runtime_error（对象矩阵表越界写，启动期先拦截）。
 */
export void registerSceneEntities(entt::registry& registry, const UploadedAssets& assets,
								  const SceneConfig& scene, Resources& resources, AssetTable& table);

/**
 * 刚体物理装配（启动期一格；`scene.lua` 的 `entities[].physics` 或 `physics.script` 才建）。
 *
 * 时序契约三条（理由与失效形态 → `main:physics` 文件头）：
 * ① `registerSceneEntities` **之后**（`RigidBody` 组件那时才挂上）；
 * ② `assembleBackEnd` **之前**（脚本 `on_start` spawn 的实体要进 GpuCull 候选表快照）；
 * ③ 全部刚体创建失败 = 擦掉 `PhysicsWorld`（不留"有 ctx 但没刚体"的空世界）。
 *
 * @param registry 场景 registry（写 PhysicsWorld / 球池 / PhysicsActions / PhysicsScript ctx）
 * @param scene    场景配置（只读 `entities[].physics` 与 `physics.script` 判门）
 * @param sim      sim.lua 的解析结果（固定步 / 追步上限，T1a 必填）
 * @note 脚本点名了却装载/执行失败 → 抛 std::runtime_error（启动期 fail-fast，不静默少一座塔）
 */
export void wirePhysicsScene(entt::registry& registry, const SceneConfig& scene,
	const SimTuning& sim);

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
								 BloomTuning bloomTuning = {});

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
 *   · runtime.lua → **只有 `rtgi.denoise` 那九枚**（2026-11-17 加，扫参不重启）。写的是
 *     `registry.ctx()` 里那个 `shared_ptr<RtgiDenoiseLive>` 的 `value`，消费者每帧现取。
 *     🔴 **只此九枚**：runtime.lua 的其余全部键（各道图门、`denoise_shape`、轮数、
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
 * drain 契约（实现 → `kdx/scene/render_graph_editor_service*.cppm`）。nullptr（门关）早退零日志；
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

}  // namespace Knodax
