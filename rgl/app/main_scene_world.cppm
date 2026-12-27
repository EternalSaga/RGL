module;
#include <entt/entt.hpp>
#include <SDL3/SDL_video.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // entity rootTransform（translate/rotate/scale 组装）
#include <fmt/format.h>
#include <filesystem>  // environment.hdr 本地素材存在性探测（GMF 例外清单成员）

// 入口模块 main 的分区实现单元（module main:scene_world;）：**单个场景世界**的一次装配 +
// 帧循环。装配体自 main:impl 的 runEngine 按「进程活得久 vs 场景可重建」这条生命周期缝整体
// 搬来（声明序 = 析构序契约逐字保留），main:impl 只留持久层。
// GMF 只放第三方头（entt/SDL/glm/fmt/filesystem）；STL 走 import rlstd。
module main:scene_world;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :animation;  // 启动期动画预检（容量 + clip 存在性；本文件顶到 500 行代码上限后拆出）
import :rtgi;  // RTGI 装配数据准备分区（实例颜色/几何表；2026-11-01 M1 拆出）
import :shadow_resolve;  // S3d：启动期 shadow 解析 → 装配事实（在 ShaderRegistry 之前调用）
import :audio;  // 音频生命周期挂载点（Runtime Host 分区；必须在 wireHotReload/wirePlay 之后接帧槽）
import :imgui_wiring;  // ImGui 层钩子装配（调试面板 + 编辑器叠加层；自 main:impl 按职责拆出）
import rlstd;
import rlvk;  // vk::raii::CommandBuffer 等（imgui hook lambda 形参类型）
import vulkan_window;
import vk_instance;
import vk_device;
import device_fault;  // GPU fault 诊断通路（device lost 出口抓一次；纯旁路）
import meshlet_shadow_args;  // heap 槽审计执行账（登记进诊断账注册表）
import shutdown_ledger;       // 诊断账注册表（登记 + 两条路结算）
import vk_swapchain;
import vk_resources;
import scene_data;  // SceneDataService（架构债务续账步骤 1）
import sampler_library;  // SamplerLibrary（架构债务续账步骤 4a/4b）
import environment;  // Environment（架构债务续账步骤 3）
import render_target_cache;  // RenderTargetCache（架构债务续账步骤 2）
import asset_table;
import rt_assembly;  // RTGI 刀 5b：RtAssembly / BlasInput（启动期 BLAS 装配表，门控构造）
import rtgi_probe;   // RTGI 刀 4：RtgiProbe / RtgiProbeInput（启动期一次性 ray query 命中探针）
import rt_gt;        // RTGI GT 刀 6-A：RtGt / RtGtInput（启动期一次性 RT pipeline 追射线，第二条派发路径）
import rtgi_bake;    // RTGI 刀 5：RtgiBake / RtgiBakeInput / RtgiGridParams（启动期 SH9 网格烘焙）
import rtgi_specular_bake;  // C2c：RtgiSpecularBake（镜面探针 atlas 烘焙）
import rtgi_surface_probe;  // RTGI 表面探针阶段 1：RtgiSurfaceProbe（启动期播种，门关恒空 optional）
import rtgi_surface_bake;   // RTGI 表面探针阶段 2：RtgiSurfaceBake（启动期 SH9 烘焙，门关恒空 optional）
import shader_registry;
import shader;  // 批 9.5：shaderObjectStats()（条目/句柄/创建耗时启动基线）
import vk_renderer;
import frame_draw_list;
import render_graph;
import render_graph_features;  // RgCapability（图编译的能力快照；S1 起 resolver 吃它）
import render_graph_config;
import render_graph_assembly;       // RgGraphServiceSeed（从 CompiledGraphResult 取基线种子）
import render_graph_runtime_plan;   // completeResidencyFromAppFacts（装配层看不见的四枚应用事实）
import render_graph_editor_service; // RgGraphEditorService（帧边界装配 + 停机 cancelPending）
import gate_lint;  // 门组合自检（启动期一次，git:docs/archive/gate_lint_plan.md §3-C）
import scene_config;
import gltf_loader;
import model_importer;
import texture_pool;
import scene_context;
import gpu_cull;  // Phase 7b：GPU culling 子系统（C3 候选表构建 + 构造，先于 Renderer）
import vk_indirect_commands;  // Phase 7b：DGC 命令生成（NVIDIA 路，管线表定后条件构造）
import material_types_generated;  // DrawArgs（push constant 尺寸契约检查）
import runtime_scene;  // SceneActivationMailbox（持久层玩法激活车道）
import camera;
import camera_config;
import editor_ui_link;  // EditorUiLink（引擎内部状态面；普通路径为空、零行为变化）
import editor_protocol; // EditorProtocol（wx 协议；普通路径为空、零行为变化）
import editor_ticket;   // EditorTicketChannel（F1 相机机位 / 性能汇总的帧边界票据通道）
import param_bridge;    // ParamBridge（wx 参数弹窗值通道；普通路径为空、零行为变化）
import runtime_config;  // 2026-09-08 env→配置：runtime.lua（headless/窗口模式）
import audio_config;    // 可选 audio.lua 解析结果（wireFrameBoundaryServices 传给 main:audio）
import diagnostics;      // diagnostics.lua 诊断单例（须先于一切 GPU 对象构造 setDiagnostics）
import shadow_config;    // 批 N6a：configs/shadow.lua（阴影路线枚举）——本批**只回显不回灌**
import profiler;         // Phase 9：帧循环 zone 收口 dump（git:docs/archive/phase9_plan.md 批 9.1）
import gpu_profiler;     // Phase 9.2：GPU 时间戳会话（main 栈持有 = device 生命周期内）
import editor_imgui;  // 编辑器 ImGui 宿主（game/editor 包装：editor::imgui::Layer）
import picking;  // PickingService（Phase 10 批 10.5 装配）
import debug_rpc;       // RpcProvider（场景作用域 provider 值类型）
import rpc_host;        // RpcProviderLease（注销 RAII：先结算在途再清槽）
import debug_rpc_exec;  // makeSceneRpcProvider（11b.2 执行层 + 场景装配；门由 app 持久层控）
import param_registry;  // DebugPanelState ctx（面板跨帧 UI 态，10.2c）
import ecs;
import rllogger;
import vkerror;

namespace RGL {

/**
 * 窗口相关 registry context 装配（main 启动流，替代原 emplace 行以控 main 行数）：
 * ① WindowExtent 初值 = prepareWindow 实测的窗口**物理像素**尺寸（headless = 配置尺寸）；
 * ② WindowPixelQuery 查询钩子（eventSystem resize 重查 extent 用；headless 窗口为空 =
 *   不装配 = 兜底走事件值，且 headless 恒无 SDL 窗口事件。像素口径理由 → ecs.cppm）。
 * @param rg 场景 registry（写入 context）
 * @param pre 建窗派生量（extent 初值 + 窗口指针，headless 窗口为空）
 */
void wireWindowContexts(entt::registry& rg, const PreWindow& pre) {
	rg.ctx().emplace<WindowExtent>(pre.extentW, pre.extentH);
	if (!pre.window)
		return;
	SDLWindow* window = pre.window.get();
	rg.ctx().emplace<WindowPixelQuery>(WindowPixelQuery{
		[window] { return std::optional{window->pixelSize()}; }});
	// 鼠标逻辑点 → 帧缓冲像素的换算倍数（点选口径；为什么必须换算 → ecs.cppm WindowScale）
	rg.ctx().emplace<WindowScale>(WindowScale{window->displayScale()});
}

/**
 * 渲染尺寸 context 装配 + 口径日志（Phase 14 批 14.3）。
 *
 * 为什么走 context 而不是把 Swapchain 传进 system：`ecs` 不 import `vk_swapchain`
 * （分层红线，假边会让慢模块进本不该等它的编译前置），而 projectionSystem / taaSystem
 * 的像素口径必须是渲染网格 ⟹ 以 context 组件为界。
 *
 * 只装**初值**：之后每帧由 `resizeSystem` 帧首从 swapchain 同步（那条覆盖 OUT_OF_DATE
 * 重建路径——它改渲染 extent 却不改 WindowExtent）。
 *
 * 本行给人读；生效核对（`tools/smoke.py --render-scale`）读的是 `/state` 的 render 段
 * （能力观测批 2），改这行文案不会弄坏任何判据——但也别删，三机排障都靠它。
 * @param rg registry（写 RenderExtent）
 * @param swapchain 已构造的交换链（渲染 extent 的唯一来源）
 */
void wireRenderExtentContext(entt::registry& rg, const Swapchain& swapchain) {
	const auto r = swapchain.getRenderExtent();
	rg.ctx().emplace<RenderExtent>(r.width, r.height);
	if (auto* logger = RLLogger::getInstance()) {
		const auto s = swapchain.getExtent();
		logger->info("render scale = {} → render {}x{} (swapchain {}x{})",
			swapchain.getRenderScale(), r.width, r.height, s.width, s.height);
	}
}


/** Phase 5.5 IBL 风格契约检查（validateEnvironmentContract）已随刀②.2 删除，理由见
 *  main.cppm 的 tombstone 注释。 */

/**
 * SceneEnv + TaaState context 装配（main 启动流调用；三处配置读取收一处，main 保持
 * 在 120 行红线内）。
 *
 * - **SceneEnv**（Phase 5.5）：曝光（Phase 8 收尾）与 SSAO 强度（批 11.4）都与 env
 *   开关无关（任何变体的图都有 tonemap / ao pass），故在此直填；env cubemap 自身的
 *   intensity/mipRange 由 env 上传成功后回填（见 main_scene 的装配函数；skybox 字段
 *   已随 forward 绘制机制删除，刀②.2）。
 * - **TaaState**（批 12.6）= 本项目第一个**跨帧 CPU context**（与 GPU 侧 `taa_hist`
 *   附件同生死）；默认值语义 = 「首帧无历史」（frameIndex 0 ⇒ historyValid false ⇒
 *   shader 逐位旁路）。运行参数（feedback / jitterScale / motionCompensation）搭
 *   SceneEnv 同路，imgui 参数页可调（同 aoStrength 先例）。
 *   `taaEnabled` 在这里只是**每帧抖动**开关，**图形态**由 compileGraphOrThrow 的
 *   `aa.taa` plan 落不落图决定——两处读同一配置源，缺一就会出现「抖了但没滤波」或
 *   「有 pass 但没抖动」的半开状态。批 14.6 起两处读的都是 `RuntimeConfig::aaWantsTaa()`
 *   （原 scene.lua `taa.enabled` 键已删），本形参只是把它穿下来。
 * @param rg 场景 registry（ViewProjection 等基础 ctx 已 emplace）
 * @param scene configs/scene.lua 产物
 * @param taaEnabled 调用点传 `configs.runtime.aaWantsTaa()`（批 14.6 三态推导）
 * @param directGt 调用点传 `configs.runtime.rtgiDirectGt`（🔴 debug-only 门 `rtgi.direct_gt`，
 *                 默认 false = 出厂 bake 逐位不变；语义 → RuntimeConfig/SceneEnv 字段注释）
 */
void wireSceneEnvContexts(entt::registry& rg, const SceneConfig& scene, bool taaEnabled,
	bool directGt) {
	auto& env = rg.ctx().emplace<SceneEnv>();
	env.exposure = scene.exposure;
	env.aoStrength = scene.aoStrength;
	env.directGt = directGt;  // debug-only（rtgi.direct_gt）：GI 项改采屏幕空间逐像素直接辐照度
	env.taaEnabled = taaEnabled;
	env.taaFeedback = scene.taaFeedback;
	env.taaJitterScale = scene.taaJitterScale;
	env.taaMotionCompensation = scene.taaMotionCompensation;
	env.taaBaseSpace = scene.taaBaseSpace;  // 批 13.5 基空间累积（唯一消费者 = taa.frag）
	// 重投影消融 + 历史拒收诊断（均默认 = 逐位今天；语义 → SceneEnv 字段注释）
	env.taaReprojection = scene.taaReprojection;
	env.taaDiagReject = scene.taaDiagReject;
	// 输入侧重建核（批 13.8；默认 0 = 双线性 = 逐位今天；判据消费方 = imgqa --kernel）
	env.taaInputKernel = scene.taaInputKernel;
	// 历史裁剪消融门（批 13.11；默认 0 = 现行 = 逐位今天；判据消费方 = imgqa --clip）
	env.taaClipMode = scene.taaClipMode;
	env.taaClipSoft = scene.taaClipSoft;
	rg.ctx().emplace<TaaState>();
}

/**
 * SceneSpin（全场景同一旋转）——scene.lua 三键 → registry context 的映射。
 *
 * 抽 helper 的直接原因 = `main()` 的 120 行红线，顺手把「配置 → 旋转态」收成一处。
 * 三键里 `spin_frame_angle` / `spin_axis` 是**诊断激励门**（默认 0 = 关 = 逐位今天；
 * 判据本体 = `frameDrivenSpinAngle`），消费方 = `imgqa temporal-motion`。热重载侧的
 * 同名映射见 main_scene.cppm::wireHotReload（与 `spin` 键的既有做法一致）。
 * @param rg 场景 registry（尚未 emplace SceneSpin）
 * @param scene configs/scene.lua 产物
 */
void wireSceneSpinContext(entt::registry& rg, const SceneConfig& scene) {
	auto& spin = rg.ctx().emplace<SceneSpin>();
	spin.speed = scene.spin ? 1.0f : 0.0f;  // 0 = 静止（configs/scene.lua 的 spin 开关）
	spin.frameAngle = scene.spinFrameAngle;  // rad/帧；0 = 帧驱动门关（dt 累积路径照旧）
	spin.axis = scene.spinAxis;              // 默认 (0.5,1,0) = SceneSpin 现值
	// 点光绕圈的帧号钟与 SceneSpin 同处装配（同一个 helper、同一份帧号来源）。
	// 没有绕圈灯时它只是空转，不改任何已有 ctx 字段。
	rg.ctx().emplace<SceneLightClock>();
}

/**
 * 每帧调参 context（Phase 15 批 15.1 SSR 系数 + 批 15.2 子步 A 湿面参数）+ 渲染原点门
 * （相对坐标批 3）——configs/runtime.lua 的 `ssr`/`wet` 块与 `coordinate.rebase` 键 →
 * registry context 的映射。
 *
 * 抽 helper 的直接原因 = `main()` 的 120 行红线（wireSceneSpinContext 同款），顺手把
 * 「配置 → 每帧调参」收成一处。注意分工：这里搬的是**系数**（每帧量：引擎每帧现取现写
 * scene data）；`ssr.enabled` 是**创建期量**，走 configs.runtime.ssrEnabled 决定
 * `ssr` 特性落不落图（plan 产不产 pass），不进本 ctx、也不进 scene data（湿面**没有**创建期开关：
 * 调制住在 deferred_geometry（G-buffer 调制），不改图形态，`strength = 0` 就是门关档）。缺块时 ctx 里
 * 就是结构体默认值 = 出厂系数（默认值唯一出处在 C++）。runtime.lua 无热重载
 * （RuntimeConfig 只在启动期 load() 一次）⟹ 两类改动都要重启进程才读到，区别只在
 * "生效"要不要重建 RT / 重建管线。
 * @param rg      场景 registry（尚未 emplace SsrTuning/WetTuning）
 * @param runtime configs/runtime.lua 产物
 */
void wireTuningContexts(entt::registry& rg, const SceneConfig& scene,
	const RuntimeConfig& runtime) {
	rg.ctx().emplace<SsrTuning>(runtime.ssr);
	rg.ctx().emplace<WetTuning>(runtime.wet);
	rg.ctx().emplace<WaterTuning>(runtime.water);
	// 材质修订号 SSOT（A3c-4 第二刀）：默认 0 = 静态运行无材质变更（默认双基线零漂移）；
	// 运行期真实材质/水面写入口经 bumpMaterialEpoch / MaterialEpoch::bump 推进。
	rg.ctx().emplace<MaterialEpoch>();
	// RTGI 网格消费参数（light.frag 的 GI 项）：AABB/分辨率与烘焙侧同一份配置；
	// `consume` 先 false，烘焙成功后由 main 置真（`RtgiBake::consumable`）。
	// `emissiveFixtureLights` 从场景档一路带进 tuning（fillRtgiParams → reservedGi0.y），
	// 让主表面自发光抑制与灯具点光导出同源（不是两处各自读配置）。
	rg.ctx().emplace<RtgiGridTuning>(RtgiGridTuning{
		.aabbMin = {runtime.rtgiGridAabbMin[0], runtime.rtgiGridAabbMin[1],
			runtime.rtgiGridAabbMin[2]},
		.aabbMax = {runtime.rtgiGridAabbMax[0], runtime.rtgiGridAabbMax[1],
			runtime.rtgiGridAabbMax[2]},
		.res = {runtime.rtgiGridRes[0], runtime.rtgiGridRes[1], runtime.rtgiGridRes[2]},
		.consume = false,
		.emissiveFixtureLights = scene.emissiveFixtureLights});
	// 渲染原点（相对坐标批 3 装配置门；批 5 第 1 刀起 position 由 projectionSystem 每帧写）：
	// 这里**只搬配置门**，一个数都不算。门关（需显式 `rebase = false`）= position 恒 (0,0,0)
	// ⟹ toRelative 减法恒等 ⟹ 逐位不变；门开（**出厂默认**）= projectionSystem 把相机位置
	// snap 到级联纹素粒度（粒度 NaN 才抛错拒跑）。
	// 它是 **渲染这一个消费者的参数**，不是引擎级全局原点（→ scene_context 的 RenderOrigin 注释）。
	rg.ctx().emplace<RenderOrigin>(RenderOrigin{.enabled = runtime.coordinateRebase});
	// 门开态的**回显行**（门关一行都不打 = 出厂日志逐字不变）。为什么必须有它：配置覆写器的写后
	// 读回只证明「文件里是 true」，证明不了「引擎按这个值跑」；而「键没被读到」与「原点恒零」两种
	// 失效在图像上都长得像绿（同 `shadow: mode=` / `csm.force_cascade=` 两条回显的既有纪律）。
	// 消费方 = `imgqa shadow-edge-rebase` 的 G3 第 4 查。
	if (auto* l = runtime.coordinateRebase ? RLLogger::getInstance() : nullptr)
		l->info("coordinate.rebase = true（原点每帧 snap 到级联纹素粒度；算不出即拒启动）");
}

/**
 * 实时 RTGI 单帧消费的**装配期三件事**（一次调用，返回 binding 52 的采样槽号）：
 *  ① 把「`rtgi_trace` 到底落图没有」这个**图事实**灌进 `RtgiGridTuning::realtimeConsume`
 *     （每帧由 `fillRtgiParams` 搬进 scene data `aoParams.z`，shader 侧唯一读取面 =
 *     `rtgi.slang::readRtgiRealtime`）；
 *  ①b 把「**ReSTIR 生产段在图里**」灌进 `RtgiGridTuning::restirFinalBrdf`
 *     （= `rtgiTraceDecorated`，每帧搬进 scene data `finalParams.x`，
 *     读取面唯一 = `rtgi.slang::readRtgiFinalBrdf`）。2026-11-11 标准 BRDF final 那一刀加的：
 *     ReSTIR 写出射 radiance（legacy 臂的入射 L 已随 2026-12-08 退役消失），不可双乘；
 *  ② 领 `rtgi_diffuse_full` 的 **SAMPLED_IMAGE** 堆槽（light / model 条目的 binding 52）。
 *
 * 🔴 **全分辨率上采样那一刀起 binding 52 指向 `rtgi_diffuse_full`（联合双边上采样后的全分辨率
 * L）；上一刀是半分辨率 `rtgi_diffuse`，再上一刀是 `rtgi_accum` / `rtgi_signal`**。两件事的
 * **时序契约与门位来源一个 bit 都没动**：仍是「图事实 → 门 + 槽」这一对必须同生同死的动作，
 * 只是那枚槽又换了一张图（"稳定名"就稳在这条链的末端，将来加轮次/换滤波这里不再动）。
 * 消费者侧的算术也跟着换了轴：从「半分辨率 + `pixel*scale`」变成「全分辨率 + 像素中心 uv」，
 * 那条 0.5 全像素偏移随之消失（理由 → `rtgi_upsample.comp.slang` 文件头）。
 *
 * 🔴 **时序契约 = `bakePipelineEntries` 之前**（transparent 模型条目要烘 binding 52，而
 * mapping 一经烘进 descriptor set 就不能换槽）。与 `ensureDirectGtSlot`（binding 47）
 * 「门关也必须在 addLightEntry 之前调用」同一条纪律，先例逐字在那边。
 *
 * 🔴 门位取**图事实** `rtgiTraceDecorated` 而不是配置意图 `runtime.rtgiRealtime`：装饰器判据
 * 还多两条（图里有没有 deferred 光照 pass、G-buffer 契约表齐不齐），取错源 = shader 去采一张
 * 没有生产者的图（GI 无声变黑）。同 `taaDecorated` / `fsrUsable` 那条既有纪律。
 *
 * 门关（出厂默认）：`realtimeConsume = false`（ctx 里本来就是默认值，写一次是**显式**写）+
 * 领一枚 1×1 `rtgi_diffuse_full_fallback` 的槽（binding 52 恒声明 ⟹ 恒要合法描述符）。这是门关
 * 路径**唯一**的新分配，shader 门位 0 一次都不读它（占位图跟着 binding 52 走到第三张）。
 *
 * 抽 helper 的直接原因 = `main()` 的 120 行红线（`wireTuningContexts` 同款），顺手把
 * 「图事实 → ctx」与「领槽」这对必须同生同死的动作收在一处（分开写 = 允许"门开了但没领槽"
 * 或"领了槽但门没开"的半装配状态）。
 * @throw std::runtime_error 槽领取失败（RT 创建 / 无采样描述符）
 * @param rtgiTraceDecorated 图事实：ReSTIR 生产段那条 compute pass 真的落图了。
 */
uint32_t wireRtgiRealtimeConsume(RenderTargetCache& rtCache, const Swapchain& swapchain,
	entt::registry& registry, bool rtgiTraceDecorated) {
	auto& tuning = registry.ctx().get<RtgiGridTuning>();
	tuning.realtimeConsume = rtgiTraceDecorated;
	// 🔴 ReSTIR 的 final 口径门 = **图事实**：ReSTIR 生产段在图里时它写出射 radiance
	//   （legacy 臂的入射 L 已随 2026-12-08 退役消失）。取错源 = 按入射口径消费出射
	//   radiance = 多乘一个 albedo，画面只是"GI 暗了一点"，没有任何东西会红。
	tuning.restirFinalBrdf = rtgiTraceDecorated;
	const RtgiStorageTarget target = orThrow(ensureRtgiDiffuseFullSlot(rtCache,
		swapchain.getRenderExtent(), rtgiTraceDecorated),
		"rtgi_diffuse_full 采样槽（binding 52）领取失败");
	return target.sampled;
}

/**
 * 管线烘焙（C1）之前必须领完的**消费者堆槽**（`wirePreBakeConsumerSlots` 的返回载体）。
 * 四枚值共享同一条时序契约，理由全文 → 那个函数的注释块。
 */
struct PreBakeConsumerSlots {
	/** 图事实「实时链是否落图」（🔴 必须在调用方 move 走 graphResult **之前**读，见契约 ②）。 */
	bool rtgiTraceDecorated = false;
	/** 实时 RTGI 的 binding 52 采样槽（门关 = 1×1 fallback 的槽号，仍然有值）。 */
	uint32_t rtgiDiffuseSlot = 0u;
	/** ReSTIR DI 直出的 binding 57 采样槽（门关 = 复用 fallback 槽，shader 门位 0 不读）。 */
	uint32_t rtgiDiOutSlot = 0u;
	/** AO 可见度槽（binding 46）。 */
	uint32_t aoSlot = 0u;
	/** 透射背景副本的 binding 55 采样槽（P2b；nullopt = 特性没落图 ⟹ 条目绑白纹理）。 */
	std::optional<uint32_t> transmissionColorSlot;
	/** 点光硬阴影旧 RGBA8 附件的采样槽（P2-I I1 后 shader 改读 binding 63 可见度 SSBO；
	 *  参数保留作 legacy 条目映射，nullopt = 点光阴影没落图 ⟹ 不传槽）。 */
	std::optional<uint32_t> pointShadowSlot;
};

/**
 * C1（`bakePipelineEntries`）之前的消费者堆槽（一次领完）。
 *
 * ## 为什么这几枚是一句（拆的判据 = 一条共享的时序契约，不是 main() 的行数余量）
 *
 * 三段代码在搬之前各自带一条注释，而三条说的是**同一句话**（原文在两处出现：
 * 「🔴 **必须在 C1 之前领**，与上面 binding 52 同一条时序契约」）：
 *  ① 消费者 `transparent.frag` / `light.frag` 的 binding 46/52/57/63（P2b 透明段另有 55）、
 *    旧点光 RGBA8 兼容槽 14/19，是在 C1 由 `addModelEntry` / `addLightEntry` **烘进 mapping**
 *    的，而 mapping 烘后不能换槽 ⟹
 *    槽号必须先于 C1 落定；领晚了不报错，只是条目里指的是另一张图
 *    （`ensureAoSlot` 按名缓存，同尺寸/格式返回同槽，所以"漂"的现场是拿到**不同规格**的
 *    那张，静默）。
 *  ② 图事实 `rtgiTraceDecorated` 必须在这里落成局部量：
 *    `assembleBackEnd` 的实参里有 `std::move(graphResult)`，同一个调用里再读它的成员
 *    = 吃「实参求值序未指定」（那条红线的原文在下面的调用点）。
 * 收进一个函数体 = 这两条从"两段必须同时读对的注释"变成"一个调用点的位置"：后来人挪其中
 * 一枚而漏另一枚的机会没了（要挪就得整段一起挪）。形态先例 = `main:shadow_slots::wirePostBakeTlasSlots`
 * （同一条「main() 贴 120 代码行上限 + 这几行是同一个生命周期阶段」的裁决，定义已搬到那个分区）。
 *
 * @param graph 编译图产物（🔴 必须在调用方 move 走它**之前**调，见契约 ②）
 * @throw std::runtime_error `ao` / `transmission_color` / `point_shadow` RT 创建失败
 */
PreBakeConsumerSlots wirePreBakeConsumerSlots(RenderTargetCache& rtCache,
	Swapchain& swapchain, RGL::Resources& resources, entt::registry& registry,
	const CompiledGraphResult& graph) {
	PreBakeConsumerSlots out;
	// C2c：场景辐亮度场消费槽（binding 75..79）先于管线条目烘焙占位（两段式；烘焙后
	// installSceneRadianceField 覆写同槽）。设备缺能力也占位（header 全零 → notReady 回落）。
	if (auto slots = resources.ensureSceneRadianceFieldSlots(); !slots)
		throw std::runtime_error(fmt::format("rtgi: 场景辐亮度场槽领取失败：{}",
			slots.error().describe()));
	out.rtgiTraceDecorated = graph.rtgiTraceDecorated;
	out.rtgiDiffuseSlot = wireRtgiRealtimeConsume(rtCache, swapchain, registry,
		out.rtgiTraceDecorated);
	// ReSTIR DI 点光源直出门（`light.frag` binding 57 / scene data `finalParams.y`）：
	// 真值 = **图事实** `rtgiDiDecorated`（四条 DI pass 真的落图），不是配置意图
	// `rtgi.di`——门开而装饰没落图 = shader 去采一张没人写的 `rtgi_di_out`。同一枚位
	// 也让 `fillLightData` 把点光从前向数组移进 DI 数组（不双计）。
	registry.ctx().get<RtgiGridTuning>().diConsume = graph.rtgiDiDecorated;
	// DI 直出图的采样槽在 **C1 之前**领（light 条目在 assembleBackEnd 里烘 binding 57，
	// 槽号一经烘进 mapping 即终身有效；与 binding 52 同一条时序纪律）。门关 = 占位槽
	// 由 `rtgiDiffuseSlot`（1×1 fallback）兜底，shader 门位 0 一次都不读。
	if (graph.rtgiDiDecorated) {
		const RtgiStorageTarget diOut = orThrow(
			ensureRtgiDiOutSlot(rtCache, swapchain.getRenderExtent()),
			"rtgi_di_out 采样槽（binding 57）领取失败");
		out.rtgiDiOutSlot = diOut.sampled;
	} else {
		out.rtgiDiOutSlot = out.rtgiDiffuseSlot;
	}
	out.aoSlot = orThrow(ensureAoSlot(rtCache, swapchain), "ao RT 创建失败");
	// P2b：透射背景副本的 sampled 槽必须在 C1 之前领（transparent.frag 的 binding 55 在
	// addModelEntry 烘进 mapping，烘后不能换槽）。只有图事实落图时才领 ⟹ 没透射的场景不多
	// 领槽、不建 RT（默认场景逐位不变）。storage 槽由 TransmissionCopyPass 构造期取。
	if (graph.transmissionDecorated)
		out.transmissionColorSlot = orThrow(
			ensureTransmissionColorSlot(rtCache, swapchain.getRenderExtent()),
			"transmission_color 采样槽（binding 55）领取失败").sampled;
	// P2b：点光可见度旧 RGBA8 附件槽同理提前（历史 binding 14 在 C1 烘进映射；该槽已不被
	// 新 SPV 采样，保留仅为图/条目兼容）。幂等：assembleBackEnd 的 wirePostBakeTlasSlots
	// 之后还会 ensure 同名同尺寸，命中缓存返回同槽。
	if (graph.pointShadowDecorated)
		out.pointShadowSlot = orThrow(ensurePointShadowSlot(rtCache, swapchain),
			"point_shadow RT 创建失败");
	return out;
}

/**
 * 图编译的**能力快照**（装配事实 → 值类型；resolver 不读设备）。
 * S1 只填今天有消费者的四项：RT 门、加速结构、GI 烘焙在场位、FSR 请求。
 * @param device 设备上下文（rtgiEnabled = 设备 RT 能力；RT 是硬前置，能力不齐启动就失败）
 * @param runtime runtime.lua 产物（aa 三态）
 * @return 只读能力快照
 */
RgCapability graphCapabilityOf(const DeviceContext& device, const RuntimeConfig& runtime) {
	RgCapability capability;
	capability.set(RgCapabilityKey::rayTracing, device.rtgiEnabled());
	capability.set(RgCapabilityKey::accelerationStructure, device.rtgiEnabled());
	// RTGI 是硬前置：设备建成 ⟹ 烘焙能力在位（旧 rtgi.enabled 配置门已删）。
	capability.set(RgCapabilityKey::rtgiBake, device.rtgiEnabled());
	capability.set(RgCapabilityKey::fsrUpscaler, runtime.aaWantsFsr());
	return capability;
}

/**
 * 启动基线两行（批 9.5 观测面；调用点 = 全部 GPU 资源装配完、进帧循环前）。
 *
 * 立这两行的动机：① 全仓此前**没有任何显存总量读数**（vmaBuildStatsString /
 * GetHeapStatistics / CalcAllocationStats 零命中，VMA 泄漏检测未开），各 RT 预算只
 * 散在四份文档注释里（EVSSM 44.7MB / 阴影图集 16MB / …）→ 先做成可回归的启动日志；
 * ② shader object 条目基线（312 条目 / 1252 句柄 / ≈2.3s）是 2026-09-28 那次
 * forward + picking 临时开运行的数，此后加了 TAA/EVSSM binding 且默认路改 deferred，
 * 条目数与 mapping 条数都可能漂移——CONSTANT_OFFSET 那条债的收益（顶点块调大 →
 * 条目 312→≈132）没有现行基线就无法评估。
 *
 * 纯读统计，不改任何状态；开销 = VMA 全块遍历一次 + 计数器读取，启动期一次可忽略。
 * 顶点块数另有现成日志行（model_importer_impl.cppm "model: N primitives → M 块"），
 * 本行的 geometrySlots = 几何段总槽数（模型块 + 内建几何顶点/索引槽）。
 * @param res 资源层（VMA 分配器宿主）
 * @param registry 管线表（条目数读数）
 * @param assets 资产表（几何槽计数读数）
 */
void logStartupBaseline(const Resources& res, const ShaderRegistry& registry,
	const AssetTable& assets) {
	res.logMemoryStats("startup");
	auto* logger = RLLogger::getInstance();
	if (!logger)
		return;
	const auto so = shaderObjectStats();
	logger->info(
		"shader_object baseline: registryEntries={} pipelinesCreated={} handles={} mappings={} "
		"createTotal={:.2f}s avgPerEntry={:.2f}ms geometrySlots={}",
		registry.entriesView().size(), so.pipelines, so.handles, so.mappings,
		static_cast<double>(so.createNs) / 1e9,
		so.pipelines ? static_cast<double>(so.createNs) / 1e6 / static_cast<double>(so.pipelines)
			: 0.0,
		assets.getGeometrySlotCount());
}


/**
 * 启动期 registry context 装配 = `main()` 的**第一个阶段**（AGENTS 构造顺序骨架里
 * "entt::registry（全部每帧 context）"那一格）。
 *
 * 【为什么能整体搬出 main()，而别的阶段不能】本函数只做"往已经存在的 registry 里填东西"：
 * 15 条 emplace / wire*Context 调用，**不构造任何需要活在 main 作用域的对象**。
 * 🔴 反面上限：`main()` 里剩下的每一段几乎都是在声明 RAII 对象（AppContext / DeviceContext /
 * Swapchain / Resources / SceneDataService / SamplerLibrary / Environment / RenderTargetCache /
 * AssetTable / 两个簇容器 / ShaderRegistry / CompiledGraphResult / UploadedAssets /
 * MeshletAssembly / RenderBackEnd / GpuProfiler / ImGuiLayer / PickingService / RPC provider），
 * 它们的**声明序就是析构序就是生命周期契约**（AGENTS 生命周期红线：挪进函数 = 函数返回即析构
 * = 帧循环读到已释放的 VA；RenderBackEnd 内部序见其注释）。所以本刀只搬这三段纯装配，
 * 骨架里的 RAII 声明一行都不动 —— 这就是"搬哪个阶段、留哪个在 main()"的依据。
 *
 * @param registry 刚构造好的场景 registry（批量 emplace 每帧 ctx 的唯一落点）
 * @param configs  启动三配置（读 camera / scene / runtime）
 * @param pre      建窗派生量（WindowExtent 初值 + 窗口指针，headless 窗口为空）
 */
void wireStartupContexts(entt::registry& registry, StartupConfigs& configs,
	const PreWindow& pre, const std::shared_ptr<EditorUiLink>& editorUi,
	const std::shared_ptr<EditorProtocol>& editorProtocol,
	const std::shared_ptr<ParamBridge>& paramBridge,
	const std::shared_ptr<SceneActivationMailbox>& sceneMailbox) {
	if (sceneMailbox)
		registry.ctx().emplace<std::shared_ptr<SceneActivationMailbox>>(sceneMailbox);
	// 窗口/应用状态（eventSystem 写）+ 每帧 system 的单例数据（context）：
	// WindowExtent/AppExit（ecs.cppm）、SceneSpin/SceneBounds/ViewProjection（scene.cppm）、
	// FrameDrawList（vkrenderer.cppm，渲染 system 产出、drawFrame 消费）
	//（规范化快照/动作/跟随槽见 wireInputContexts）
	wireWindowContexts(registry, pre);
	// wx 外壳命令/状态面（编辑器交互驱动与 main:wx 共用同一枚）；
	// 必须在子系统启动挂点与帧边界装配之前进 ctx。
	if (editorUi)
		registry.ctx().emplace<std::shared_ptr<EditorUiLink>>(editorUi);
	if (editorProtocol)
		registry.ctx().emplace<std::shared_ptr<EditorProtocol>>(editorProtocol);
	if (paramBridge)
		registry.ctx().emplace<std::shared_ptr<ParamBridge>>(paramBridge);
	registry.ctx().emplace<AppExit>();
	registry.ctx().emplace<Camera>(std::move(configs.camera.camera));
	// 本次启动声明的子系统名（通用挂点按名分发；清单子集校验已在 loadAllConfigs 完成）。
	registry.ctx().emplace<ActiveSubsystems>(ActiveSubsystems{.names = configs.subsystems});
	// 本次启动 profile 状态（中性查询/挂点：相机 owner 与 shader 热重载结构性约束读它）。
	registry.ctx().emplace<StartupProfileState>(StartupProfileState{
		.profileName = configs.startupProfile, .anchor = configs.anchorProfile});
	// 跟随相机 rig 基线（场景档 camera.follow 给姿态参数；camera.lua 给 rotate/sensitivity）。
	FollowCameraState followState;
	followState.rig.rotate = configs.camera.followRotate;
	followState.rig.rotateSensitivity = configs.camera.followSensitivity;
	if (configs.scene.sceneCamera && configs.scene.sceneCamera->follow) {
		const SceneCameraFollow& follow = *configs.scene.sceneCamera->follow;
		followState.enabled = follow.enabled;
		followState.rig.height = follow.height;
		followState.rig.distance = follow.distance;
		followState.rig.yaw = static_cast<float>(follow.yaw);
		followState.rig.pitch = static_cast<float>(follow.pitch);
	}
	registry.ctx().emplace<FollowCameraState>(std::move(followState));
	registry.ctx().emplace<FollowRigActionGate>();
	if (auto* camera = registry.ctx().find<Camera>()) {
		if (const auto* follow = registry.ctx().find<FollowCameraState>();
			follow != nullptr && follow->enabled && follow->rig.rotate)
			camera->yaw = follow->rig.yaw;
	}
	registry.ctx().emplace<InputFilter>();  // Phase 10 调试层输入先手过滤器（imgui 装配；缺省空 = 不过滤）
	registry.ctx().emplace<DebugPanelState>();  // 面板跨帧 UI 态（材质选择器等，10.2c）
	// 输入层（InputMap/InputSnapshot/InputActions/CameraFollowTarget/SdlInputDevice）
	// 按职责拆到 main:wiring 的 wireInputContexts（本文件贴 500 行代码上限）。
	wireInputContexts(registry, configs, pre.headless);
	wireSceneSpinContext(registry, configs.scene);  // SceneSpin（dt 累积 + 帧驱动门）
	// 骨骼动画 B1b：总门（runtime.lua animation.enabled，默认 false = 出厂逐位不变）
	auto& animation = registry.ctx().emplace<SceneAnimation>();
	animation.enabled = configs.runtime.animationEnabled;
	animation.clipName = configs.runtime.animationClip;
	animation.speed = configs.runtime.animationSpeed;
	animation.frameDriven = configs.runtime.animationFrameDriven;
	animation.frameSeconds = configs.runtime.animationFrameSeconds;
	animation.velocityObjectMotion = configs.runtime.velocityObjectMotion;
	registry.ctx().emplace<SceneBounds>();
	registry.ctx().emplace<ViewProjection>();
	registry.ctx().emplace<FrameDrawList>();
	registry.ctx().emplace<NextObjectSlot>();  // Phase 6 instancing：实例矩阵槽分配器
	// SceneEnv（曝光/AO/TAA）+ TaaState；TAA 开关 = aa 三态推导（批 14.6）；
	// directGt = debug-only 门 rtgi.direct_gt（默认 false = 出厂逐位不变，语义 → SceneEnv 字段注释）
	wireSceneEnvContexts(registry, configs.scene, configs.runtime.aaWantsTaa(),
		configs.runtime.rtgiDirectGt);
	// SSR 系数 + 湿面参数（批 15.1 参数面 + 批 15.2 子步 A）：configs/runtime.lua 的 ssr/wet 块 → ctx →
	// 每帧 fill*Params 写 scene data 尾区（湿面本步**零消费者**，写它不改像素，红线 A = regress ab）。
	// 创建期/每帧量的分工与"缺块 = 结构体默认值" → wireTuningContexts 注释。
	wireTuningContexts(registry, configs.scene, configs.runtime);
}

/**
 * IMGUI 调试面板装配已按职责拆到 main:imgui_wiring（`wireImGuiLayer`）。加编辑器叠加层后
 * 本文件实测 505/500 代码行（拆前 499 本就贴线），钩子装配与启动编排互不影响、失效形态
 * 不同轴（UI 不出现但引擎照跑 vs 起不来）——拆的判据写在 main_imgui_wiring.cppm 文件头。
 * 调用点仍在本文件 runEngine 里，声明序契约不变（imguiLayer 是本文件栈上的 RAII 对象）。
 */

/**
 * DIAG 可见窗 fault 排查的每帧回调工厂 = `main()` 的**调试面阶段之二**。
 * 整段（含 `onFrame` 的声明形态）自 main() 逐字搬来，零行为变化；判据与解读口径
 * → 调用点注释，此处不复述。
 * @param pre 建窗派生量（diagShow 门 + showAfter 帧号 + 窗口句柄）
 * @return 每帧回调；门关 = 空 std::function（= 正常路径零变化）
 */
std::function<void(uint32_t)> makeDiagShowWindowCallback(const PreWindow& pre) {
	std::function<void(uint32_t)> onFrame;
	if (pre.diagShow) {
		SDL_Window* sdlWindow = *pre.window;
		onFrame = [sdlWindow, showAfter = pre.showAfter](uint32_t frame) {
			if (static_cast<int>(frame) == showAfter) {
				auto* logger = RLLogger::getInstance();
				if (logger) logger->info("DIAG: frame {} → SDL_ShowWindow", frame);
				SDL_ShowWindow(sdlWindow);
			}
		};
	}
	return onFrame;
}

/**
 * D 批（债-35 ②）：上一帧历史 buffer + 蒙皮速度 prepass 克隆条目的装配（从 main() 拆出）。
 * 拆的判据 = 职责边界：main() 管「按什么顺序装配各子系统」，本函数只管「门 velocity.object_motion
 * 这一个子系统」的资源与条目，失败形态 = 槽分配/克隆条目缺位，与其余装配阶段不重叠。
 * 门关 = 一次都不调 ⟹ 零分配、零条目、零命令（逐位不变是结构性的）。
 * 调用序契约 = 模型条目注册完成后、light 等杂项条目之前（remap 下标稳定性，同克隆段纪律）。
 */
static void wireVelocityHistory(ShaderRegistry& shaderRegistry, Resources& vkResources,
	bool enabled) {
	if (!enabled)
		return;
	auto slots = orThrow(vkResources.ensureVelocityHistorySlots(),
		"velocity 历史 buffer 槽分配失败");
	shaderRegistry.addVelocitySkinnedEntries(slots.paletteSlot, slots.matrixSlot);
}

/**
 * 帧边界服务装配产物。所有权持有者集中在一个栈对象里，析构序 = 声明逆序
 * （rpcLease 先于 picking/graphEditor：先结算并注销 RPC，再拆其它服务；
 * 而 ConfigReloadHook 闭包本身也持 provider shared_ptr，钩子实际活到 registry 析构）。
 */
struct FrameBoundaryServices {
	std::shared_ptr<RgGraphEditorService> graphEditor;
	/// F1 相机机位通道（owner = 当前相机 owner 子系统；随场景世界生灭，退场 cancelPending）。
	std::shared_ptr<EditorTicketChannel> cameraTickets;
	std::unique_ptr<PickingService> picking;
	RpcProviderLease rpcLease;
};

/**
 * S5b 第一刀：把装配层不知道的应用事实补进 seed 的常驻快照，返回补齐后的 seed。
 *
 * 缝 = 生命周期阶段：`tlas`（烘焙槽）、FSR 模块、rtao / 实时 GI 节点体都在 `assembleBackEnd`
 * 里才建好，因此调用点必须在 assembleBackEnd 之后（`fsrUsable()` 才可信）、服务拿到 seed 之前。
 * 唯一补点仍是被调的纯函数 `completeResidencyFromAppFacts`；这里只做实参收集与搬运。
 * 抽成 helper 的理由与 `wirePostBakeTlasSlots` 同一条：`main()` 已顶 120 代码行上限。
 */
RgGraphServiceSeed completeGraphSeedResidency(RgGraphServiceSeed seed, const RtgiBake& rtgiBake,
	const Renderer& renderer) {
	completeResidencyFromAppFacts(seed.residency, seed.resolution.activeFeatures,
		rtgiBake.traceSlots().has_value(), renderer.fsrUsable());
	return seed;
}

/**
 * 帧边界装配段（自 main() 抽出，判据 = 生命周期阶段 + main() 120 代码行硬红线）：
 * 接线次序即执行次序 = 配置重载 → 编辑器 doc drain → shader → 图编辑服务（入 ctx）→
 * RPC poll（入队）→ 图 drain（同帧试算），与图编辑服务的帧边界 drain 契约一致（实现 →
 * `rgl/scene/render_graph_editor_service*.cppm`）。
 * 本函数只做接线，不碰 GPU 资源、不改 registry 结构。
 */
FrameBoundaryServices wireFrameBoundaryServices(SceneWorldIo& io, entt::registry& registry,
	ShaderRegistry& shaderRegistry, RenderBackEnd& backEnd, AssetTable& assetTable,
	const RuntimeConfig& runtime, const std::optional<AudioConfig>& audio,
	Resources& resources, RenderTargetCache& rts, RgGraphServiceSeed seed) {
	FrameBoundaryServices out;
	wireHotReload(registry);
	// 帧边界票据：性能 tracker 入 ctx、F1 相机通道（owner = 当前相机子系统）与性能汇总 drain。
	// 两者共用 ConfigReloadHook 组合链，排在 system 链之前；F1 owner handler 已在子系统阶段注册。
	out.cameraTickets = wireSceneTicketChannels(io, registry);
	wireSubsystemsFrameBoundary(registry);
	// 音频挂载必须排在 wireHotReload（→ 子系统帧边界挂点 → wirePlay 装 postCamera 钩子）之后：
	// 同帧玩法发事件 → 音频消费。没有 audio.lua / enabled=false 时 wireAudio 第一行返回（零副作用）。
	wireAudio(registry, audio, runtime.headless);
	wireParamPanel(registry, assetTable);
	wireShaderHotReload(registry, shaderRegistry, backEnd);
	// commit 的唯一写出点：借 Renderer（不持有、不延长其寿命）。服务只在帧边界 drain 里调
	// sink；停机走 cancelPending，不调 sink，因此没有生命周期窗口。
	out.graphEditor = wireGraphEditorService(registry, std::move(seed),
		[&renderer = backEnd.renderer](RgGraphCommitRequest&& req) {
			auto r = renderer.commitGraph(std::move(req.desc), std::move(req.graph));
			return r ? RgRefusal{}
			         : RgRefusal{.code = RgRefusalCode::compileFailed,
			             .feature = "renderer commit", .anchor = "commit",
			             .message = r.error().describe()};
		}, wireHotParamSink(registry));
	// hot 镜像 sink 的装配在 main:wiring（本文件贴 500 行红线，按职责拆出去）。
	out.picking = wirePicking(registry, resources, rts, backEnd.renderer);
	// RPC 的传输宿主是 app 持久层（SceneHost），场景只登记/注销 provider。门关或无宿主 =
	// 一行都不做（零 dlopen、零线程、零帧钩子）；门开时钩子顺序 = 结算跨帧端点 → poll 收单。
	if (io.rpcSetProvider) {
		auto provider = std::make_shared<RpcProvider>(
			makeSceneRpcProvider(registry, assetTable, backEnd.renderer, runtime));
		io.rpcSetProvider(provider);
		appendConfigReloadHook(registry, [provider, poll = io.rpcPoll] {
			if (provider->settle)
				provider->settle();
			if (poll)
				poll();
		});
		out.rpcLease = RpcProviderLease(provider, io.rpcSetProvider);
	}
	wireGraphEditorDrain(registry, out.graphEditor);
	return out;
}

/**
 * `cancelPending` 的唯一真实消费者：帧循环正常退出后收口未执行 ticket（停机取消）。
 * 自 main() 抽出同上（120 行红线）；门关（无服务）早退零日志。
 */
void settleGraphEditsOnShutdown(const std::shared_ptr<RgGraphEditorService>& service) {
	if (!service)
		return;
	const size_t cancelled = service->cancelPending();
	if (cancelled > 0)
		if (auto* logger = RLLogger::getInstance())
			logger->info("S5a: 停机取消 {} 条未执行的图编辑", cancelled);
}

/**
 * 帧循环失败出口：把渲染循环的 Error 记成与其余启动失败逐字相同的日志，并给 shell -1。
 * 拆的判据 = 职责边界（错误归因/退出码 ↔ 启动编排）：main() 加上 sim 传参后正好顶到
 * 120 行函数上限，按职责把这一格搬出来，不靠合并语句或删注释压行。
 * @param error renderSystem 返回的错误
 * @return 固定 -1（调用点直接 return 本函数）
 */
int reportRenderError(const Error& error) {
	auto* logger = RLLogger::getInstance();
	if (logger)
		logger->error("错误: {}", error.describe());
	return -1;
}

/**
 * 帧回调 = DIAG 显示窗（原有）+ wx 外壳的停止旗标/运行状态。
 *
 * 为什么单独成函数：runEngine 受 120 代码行红线约束（加 wx 分支后实测 134/120），
 * 而这三件事是同一个"帧尾通知"语义，搬出去不影响启动流顺序。
 * · Running 每帧写一次（原子量，廉价）：启动期外壳显示 Starting，首帧起显示 Running；
 * · stopRequested 由 wx 关窗置位 → 下一帧把 AppExit.requested 打开，走正常收尾。
 * Stopped/Failed 不在这里写：`runEngineThread` 按 runEngine 的返回码统一写，
 * 避免"帧循环退出"和"装配失败"两条路各写一套口径。
 */
std::function<void(uint32_t)> makeEditorFrameCallback(const PreWindow& pre,
	const EngineLaunchOptions& options, entt::registry& registry) {
	auto diag = makeDiagShowWindowCallback(pre);
	return [diag = std::move(diag), &registry, ui = options.editorUi,
		protocol = options.editorProtocol](uint32_t frame) {
		if (diag)
			diag(frame);
		if (protocol)
			protocol->setEngineState(EditorEngineState::Running);
		if (!ui)
			return;
		if (ui->stopRequested.load())
			registry.ctx().get<AppExit>().requested = true;
	};
}

/**
 * 装配完成后的帧循环段（DIAG 回调 → 启动基线 → 宿主就绪回调 → renderSystem → 停机收口）。
 * 从 runSceneWorld 拆出：那个函数体回到 100 行阈值内（拆的判据 = 生命周期阶段
 * 「世界已装配、只差跑」，不是压行数）。
 * @return 0 = 正常收尾；-1 = 渲染错误（已日志）
 */
int runFrameLoop(entt::registry& registry, RenderBackEnd& backEnd, AssetTable& assetTable,
	ShaderRegistry& shaderRegistry, Resources& vkResources, const StartupConfigs& configs,
	const PreWindow& pre, const EngineLaunchOptions& options, SceneWorldIo& io,
	FrameBoundaryServices& frameServices) {
	/**
	 * DIAG（可见窗 fault 排查）每帧回调：隐藏窗启动、frame == showAfter 时 SDL_ShowWindow
	 *（恰好一次）——若显示瞬间开始 fault = present/合成期状态触发；若全程不 fault = 可见性
	 * 非根因。headless 或 showAfter < 0 时为空回调（正常路径零变化）。
	 * wx 外壳路径在同一回调里检查 `stopRequested`（外壳关窗 → 引擎下一帧退出）。
	 * 为什么不推 SDL_EVENT_QUIT：外壳关窗时引擎可能还在启动（SDL 尚未初始化），而原子量
	 * 不依赖 SDL 生命周期；也避免与 SDL 自己的事件队列谁先谁后。
	 */
	auto onFrame = makeEditorFrameCallback(pre, options, registry);
	// ===== 批 9.5 观测：启动基线两行（显存账 + shader object 条目账）=====
	// 动机与口径见 logStartupBaseline 注释（纯读统计，不改任何状态）。
	logStartupBaseline(vkResources, shaderRegistry, assetTable);
	// 世界装配完成、帧循环开始前的宿主回调（提交 generation/activeScene；可空）。
	if (io.onSceneReady)
		io.onSceneReady();
	auto renderResult = RGL::renderSystem(registry, backEnd.renderer, assetTable,
		configs.sim, onFrame, io.frameBoundaryLeave);
	if (!renderResult) {
		settleCameraTicketsOnShutdown(frameServices.cameraTickets);
		return reportRenderError(renderResult.error());
	}
	// 帧循环正常退出后、debugRpc 析构前的唯一一次停机收口：未执行的 edit 全标 cancelled，
	// 让每个 ticket 恰好兑现一次（成功/拒绝/取消三选一，见计划 §7.2）。
	settleGraphEditsOnShutdown(frameServices.graphEditor);
	settleCameraTicketsOnShutdown(frameServices.cameraTickets);
	return 0;
}

/**
 * P2-I I1：确保前向灯 storage buffer（容量 = 场景灯数；vfx 门开时追加 VFX 闪光灯余量
 * `kVfxMaxFlashLights`，门关不预留 ⟹ 逐位不变）并返回容量。
 */
uint32_t ensureForwardLightStorage(Resources& vkResources, const SceneConfig& scene, bool vfxEnabled) {
	const uint32_t lightCapacity = std::max<uint32_t>(1u, static_cast<uint32_t>(scene.lights.size())) + (vfxEnabled ? kVfxMaxFlashLights : 0u);
	orThrow(vkResources.ensureForwardLightBuffer(lightCapacity), "lights.forward 灯 buffer 创建失败");
	return lightCapacity;
}

/** P2-I I1：确保点光可见度 storage buffer（规格随图事实/渲染网格）。 */
void ensurePointVisibilityStorage(Resources& vkResources, Swapchain& vkSwapchain,
	uint32_t lightCapacity, bool pointShadowDecorated) {
	orThrow(vkResources.ensurePointVisibilityBuffer(vkSwapchain.getRenderExtent(), lightCapacity,
		pointShadowDecorated), "lights.point_visibility buffer 创建失败");
}

/**
 * 渲染后端装配之后的「装配后挂」阶段（Renderer 已构造、帧循环之前一次；从
 * `runSceneWorld` 抽出 = 其函数体 100 行接口瘦身红线，纯搬移调用序逐位不变）：
 *   ① 簇化轴 ★0.5-b2 / ★1-a2-i / ★M-1b 三连（coplanar 双臂 INFO + 逐簇剔除生效档 +
 *     MDI 行表载体指针；顺序契约与各自早退口径 → main:meshlets 定义处）。必须在
 *     assembleBackEnd 之后（Renderer 已构造）；门关 = 零调用零日志；
 *   ② RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`，默认关）：同「装配后挂」惯例，
 *     门关 = 首行早退零日志（`Renderer::tlasRefit` 恒 nullptr ⟹ 帧首零命令零分配），
 *     门开而蕴含不满足 = 抛并点名（不静默回落）；
 *   ③ 通用子系统阶段挂点（`wireSubsystemsAfterRenderer`）：声明 shader_playground 时
 *     装配 `/camera` 相机命令服务（registry ctx 的 CameraRpcService）；未声明 = 一行
 *     不执行（/camera 无服务 = 409，/state 回落同一编码）。
 * @param registry 场景 registry
 * @param renderer 已装配渲染器（assembleBackEnd 之后）
 * @param shaderRegistry 已装配管线表（同上）
 * @param runtime 运行配置（读 meshlet/tlas 门）
 * @param meshletAssembly 簇化轴服务持有者
 * @param rtAssembly 装配表（须已 buildTlas）
 */
void wireAfterBackEndStages(entt::registry& registry, Renderer& renderer,
	const RuntimeConfig& runtime, MeshletAssembly& meshletAssembly, RtAssembly& rtAssembly,
	ShaderRegistry& shaderRegistry) {
	wireMeshletRendererServices(registry, renderer, runtime, meshletAssembly);
	wireRtgiDynamicTlas(registry, renderer, runtime, rtAssembly);
	wireSubsystemsAfterRenderer(registry, renderer, shaderRegistry);
}

/**
 * 单个场景世界的**一次装配 + 帧循环**（运行期换场的最小单元；本分区 = main:scene_world）。
 *
 * 除持久层（设备/窗口/交换链/Resources/编辑器协议，见 runEngine）外的一切都住本函数：
 * 每个场景实例对象都是本函数的局部量，声明序 = 析构序契约（与一次性启动时逐字相同，
 * 理由见 wireStartupContexts 与各声明处红线注释）。函数返回 ⟹ 整个场景世界已析构完毕，
 * 换场/卸载的下一个动作（回收描述符槽、装配下一个世界）因此是安全的。
 *
 * 三条正常退出：① `AppExit`（窗口 / RPC `/quit` / 外壳停止）；② `io.frameBoundaryLeave`
 * 在帧边界返回 true（场景宿主已把一条意图置为 accepted，世界整体退出后由宿主处置）；
 * ③ 渲染错误（返回 -1）。
 *
 * @param io 持久层引用 + 本场景配置 + 两个宿主回调（契约见 main.cppm 的 SceneWorldIo）
 * @return 0 = 正常收尾（世界已析构）；-1 = 装配/渲染错误（已日志）
 */
int runSceneWorld(SceneWorldIo& io) {
	// 持久层引用按原名落地：下面整段装配是从一次性 runEngine 逐字搬来的，改名会掩盖搬移。
	auto& configs = io.configs;
	const PreWindow& pre = io.pre; const EngineLaunchOptions& options = io.options;
	AppContext& vkInstance = io.instance;
	DeviceContext& vkDevice = io.device;
	Swapchain& vkSwapchain = io.swapchain;
	Resources& vkResources = io.resources;

	// 场景重建边界：compute 访问日志按场景记账（槽号跨场景回收复用，留着旧记录会派生出
	// 现实中不存在的 hazard）。首个场景时它是空表 ⟹ 默认路径零变化。
	vkResources.computeAccessLog().clear();

	entt::registry registry;
	// 阶段：registry 每帧 context 装配（WindowExtent/AppExit/SceneSpin/SceneEnv/TaaState/
	// SsrTuning/WetTuning/RenderOrigin + 一批空 ctx）。为什么这段能搬、RAII 声明段不能搬
	// → wireStartupContexts 注释。
	wireStartupContexts(registry, configs, pre, options.editorUi, options.editorProtocol,
		options.paramBridge, io.sceneMailbox);

	wireRenderExtentContext(registry, vkSwapchain);  // 渲染尺寸进 registry + 口径日志
	// SceneData 服务（架构债务续账步骤 1：buffer/槽自 Resources 拆出，构造紧随内核）
	SceneDataService sceneData(vkResources, vkDevice);
	// 内容服务层（架构债务续账步骤 3/4a/4b：共享 sampler+mip-gen 供给 / env-IBL 拆自内核）
	SamplerLibrary samplers(vkResources, vkDevice);
	Environment env(vkResources, vkDevice, samplers);
	RenderTargetCache rtCache(vkResources, vkDevice);
	// 资产表（ECS 规范 5 单一数据源；架构债务续账 F：所有权自 Resources 移入装配层，
	// 声明序在 Renderer（backEnd）之前 = 析构序其后，表内 GPU 资源不在渲染器存活期释放）
	AssetTable assetTable;
	// 簇产物容器（★0-b2）：与 assetTable 同层由装配层持有——**不进 UploadedAssets**
	//（那是"顶点/纹理已上传 GPU 的东西"，本容器只有 CPU 只读视图；理由全文 →
	// MeshletAssetStore 注释）。声明序紧随 assetTable：纯 CPU 数据无 GPU 生命周期契约。
	MeshletAssetStore meshletAssets;
	// 簇产物 GPU 侧持有者（★1-a0）：键与 meshletAssets 同源（模型路径），门开才有条目。
	// 🔴 声明序必须与 meshletAssets 同作用域且在其后（AGENTS 生命周期红线：元素是 VmaBuffer，
	// 放进 main() 局部块 = 块尾析构 = GPU 侧引用已释放的 VA）。本批无人消费，★1-a1 起
	// 若被 Renderer 引用，须按 assetTable 的同一条规则挪到 backEnd 之前声明。
	MeshletGeometryStore meshletGeometry;
	// RTGI 批 1 刀 5b：启动期 BLAS 装配表（门开才有条目；门关 = 空容器、零 Vulkan 调用）。
	// 🔴 声明序必须与 meshletGeometry 同作用域且紧随其后（AGENTS 生命周期红线：元素是 AS 句柄 +
	// 其背身 VmaBuffer，放进 main() 更内层的局部块 = 块尾析构 = 之后 GPU 侧引用已释放的 VA；
	// 而它也不得比 vkDevice 活得更久——本行在 vkDevice 之后 ⟹ 析构序正好相反）。
	// 门关态构造**不碰设备**：命令缓冲 / scratch / 背身 buffer 全部惰性到第一次 buildBlas，
	// 因此出厂设备形态与"本模块不存在"逐位相同（判据 = 门关态冒烟里没有 BLAS 汇总行）。
	RtAssembly rtAssembly(vkDevice, vkResources);
	// RTGI 批 2 刀 4：启动期一次性 ray query 命中探针（第一个追 TLAS 的消费者）。门关 = 构造
	// 只存引用零 Vulkan 调用、且下面的 run 调用点整条不进（不建 shader object、不领 heap 槽、
	// 不 dispatch）。🔴 声明序必须在 rtAssembly **之后**（同作用域）：本类描述符引用 TLAS 的
	// 设备地址，逆序析构才是"先毁探针、再毁它追的那枚 TLAS"（AGENTS 生命周期红线）。
	RtgiProbe rtgiProbe(vkDevice, vkResources);
	// RTGI 批 2 刀 5：启动期一次性 SH9 探针网格烘焙（形式 1 的缓存本体，**零消费者**）。门关 =
	// 构造只存引用零 Vulkan 调用、下面的 run 调用点整条不进（"网格烘焙产生零命令"的构造性保证，
	// 三枚截图锚逐位不变的前提）。🔴 声明序同 rtgiProbe：在 rtAssembly **之后**（描述符引用 TLAS
	// 设备地址，逆序析构才是"先毁烘焙器、再毁它追的那枚 TLAS"，AGENTS 生命周期红线）。
	RtgiBake rtgiBake(vkDevice, vkResources); std::optional<RtgiSpecularBake> rtgiSpecularBake;
	// C2c：镜面探针 atlas 烘焙（启动期一次性；门 = rtgi.specular.enabled，门关/能力不足保持空
	// optional 或跳过）。声明序同 rtgiProbe：在 rtAssembly/rtgiBake 之后，持有 atlas image 与
	// host-mapped buffer，生命周期必须覆盖整个渲染循环（AGENTS 生命周期红线）。
	// RTGI GT 刀 6-A：启动期一次性 **RT pipeline** 追射线（第二条派发路径，对拍 ray_query 那一侧）。
	// 这里**只声明、不构造**：判门与 emplace 都在 `runRtGt` 里（门关 = 恒空 optional，见那里的
	// 两条理由）。但声明位必须在**这里**——GT 持有 6 块 VmaBuffer，AGENTS 生命周期红线要求它的
	// 作用域覆盖到渲染结束（放进更内层的局部块 = 块尾析构 = GPU 侧引用已释放的 VA）。
	// 🔴 声明序同 rtgiProbe：在 rtAssembly **之后**（描述符引用 TLAS 句柄，逆序析构才是"先毁 GT、
	// 再毁它追的那枚 TLAS"）。
	std::optional<RtGt> rtGt;
	// RTGI GT 刀 6-B：探针天空项（同一道 `rtgi.reference` 门、同一个 TLAS）。生命周期红线同
	// rtGt：8 块 GPU buffer + 两套 RT 管线对象，声明必须覆盖到渲染结束、且晚于 rtAssembly。
	std::optional<RtGtSky> rtGtSky;
	// RTGI GT 刀 6-C：命中面项（单次弹射）。生命周期红线同 rtGtSky：九块 GPU buffer + 一套 RT
	// 管线对象，声明覆盖到渲染结束、晚于 rtAssembly。
	std::optional<RtGtBounce> rtGtBounce;
	// GT 逐像素直接辐照度（RPC /gt-direct 的 GPU 端）：表 + 一套 RT 管线对象，声明覆盖到渲染
	// 结束、晚于 rtAssembly。门关 = 恒空 optional（runRtGt 内判门）；服务只持非拥有指针。
	std::optional<RtGtPixel> rtGtPixel;
	// RTGI 表面探针（阶段 1）：启动期一次性播种 pass（只播种不消费）。这里**只声明、不构造**：
	// 判门与 emplace 都在 `runRtgiSurfaceProbe` 里（门关 = 恒空 optional，连对象都不构造——
	// 「门关零分配」比 rtgiProbe 的"构造但零调用"更强一档，理由同 runRtGt 的两条）。声明位
	// 必须在**这里**——本类持有 4 块 VmaBuffer，AGENTS 生命周期红线要求其作用域覆盖到渲染
	// 结束；🔴 声明序同 rtgiProbe：在 rtAssembly **之后**（描述符引用 TLAS 设备地址）。
	std::optional<RtgiSurfaceProbe> rtgiSurfaceProbe;
	// RTGI 表面探针（阶段 2）：启动期一次性 SH9 烘焙（吃阶段 1 的内存探针表，只烘焙不消费）。这里
	// **只声明、不构造**：判门与 emplace 都在 `runRtgiSurfaceBake` 里（门关 = 恒空 optional，连对象
	// 都不构造——同 rtgiSurfaceProbe）。声明位必须在**这里**——本类持有 15 块 VmaBuffer，AGENTS 生命
	// 周期红线要求其作用域覆盖到渲染结束；🔴 声明序同 rtgiProbe：在 rtAssembly **之后**（描述符引用
	// TLAS 设备地址），且在 rtgiSurfaceProbe **之后**（读它的内存表——析构逆序 = 先毁烘焙器再毁播种器）。
	std::optional<RtgiSurfaceBake> rtgiSurfaceBake;
	// S3d：shadow 是行为性实现（没有 plan，图拓扑不变），它的效果住在 ShadowFormPlan。
	// ShaderRegistry 构造期就会读这张表，所以必须在它之前把解析结果变成装配事实
	// （具体判据/日志在 :shadow_resolve）；同一份能力快照也给下面的 compileGraphOrThrow。
	const RgCapability graphCapability = graphCapabilityOf(vkDevice, configs.runtime);
	setResolvedShadowModeFromAssembly(graphCapability, configs.runtime);
	// 管线表（Phase 4 批次 2：ShaderRegistry，零 entt）：规格来自 configs/scene.lua；
	// 条目全按需建（画不画 = entity 有无，数据驱动）——模型 / proc_* 预设条目 C1 期
	// addModelEntry、天空盒/光源条目各自前提满足时建。
	// 先于 Renderer 构造（Renderer 持引用）
	ShaderRegistry shaderRegistry(vkDevice, vkResources, sceneData, env, assetTable, configs.scene.pipelines, vkSwapchain.isScRgb(), configs.runtime.tonemapCurve);
	// Phase 6 批次 3：渲染意图图 = configs/render_graph.lua（选路见下）；
	// compileRenderGraph 校验 + barrier 布局链推导，任何图错误启动期
	// 报错退出（Renderer 构造校验器兜底执行器可解析性）。
	// 选路（2026-10-18 图变体收敛刀②）：文件有 attachments/passes = 自定义图，
	// 否则 = 内建 deferred；variant 枚举与 forward 图本体已删（git:docs/archive/图变体收敛_plan.md）。
	// 批 14.6：TAA 图形态与 FSR 开关都是 aa 三态推导（原 scene.taaEnabled / fsr_upscaler
	// 键已删）；velocityField 是纯派生件，唯一置点 = 解析期 `deriveVelocityField`
	// （`aa=fsr` 或 `rtgi.denoise_shape`，两条来源）。
	// 批 15.1 前半：四个图形态开关（taa/velocity/fsr/ssr）改由 configs.runtime 一次传入
	// （派生点搬进 compileGraphOrThrow，见其函数头注释）。
	// S1：特性层的能力快照 = **装配事实**（设备 RT 门 + 配置门），图侧只读这份值类型，
	// 不 import DeviceContext。resolver 用它判断替换项可不可用（不静默降级）。
	// P2b：资产解析/上传**前移到图编译之前**（它不依赖图产物）——`material.transmission`
	// 的自动激活判据（任意 primitive transmission > 0）只能从 UploadedAssets 读，而图编译
	// 必须先知道这个场景事实。后续 `applySidecarDerivedFacts`、BLAS、env、validate、C1 的
	// 相对顺序全部保持不变（只移动这一段）。
	auto assets = uploadModelAssets(vkDevice, vkResources, samplers, assetTable, configs.scene,
		configs.runtime.meshletAssets, meshletAssets, meshletGeometry);
	// 场景档 `emissive_fixture_lights=true`：真实发光图元 → 点光（追加在显式灯之后），
	// 必须在灯容量分配与 registerSceneEntities 之前（两处都读同一份 configs.scene.lights）。
	appendEmissiveFixtureLights(configs.scene, configs.runtime, assets);
	// P2-I I1：灯存储容量 = 场景灯数（运行期容量；无编译期 8/16 槽上限）；vfx 门开时
	// 追加 kVfxMaxFlashLights 余量供 light_flash 点光（门关不预留）。
	const uint32_t lightCapacity = ensureForwardLightStorage(vkResources, configs.scene, configs.runtime.vfx.enabled);
	// 早图（含资源名注册 / water plan / 门组合自检，定义在 main:graph）。
	auto graphResult = compileEarlyGraph(configs.runtime, graphCapability, vkDevice, assets,
		lightCapacity, vkSwapchain.getRenderExtent());
	// 点光可见度 storage buffer（binding 63）按渲染网格 × 灯容量分配；未落图 = 16B 占位。
	ensurePointVisibilityStorage(vkResources, vkSwapchain, lightCapacity,
		graphResult.pointShadowDecorated);
	// Renderer 构造下移至 deferred G-buffer RT / light 管线就绪之后（deferred 模式需在构造前
	// addLightEntry 供 Renderer 取 light 管线下标）；compiledGraph 此时保持存活（下方 move 进 Renderer）

	// Phase 5.5 契约检查（validateEnvironmentContract）已随刀②.2 删除——它吃的
	// styles 表与三条 forward 规格同刀消失（tombstone → main.cppm）。

	// 资产解析/上传（原 A 段）已在图编译之前完成（P2b：图要读 sceneHasTransmission 这个
	// 场景事实，见上方 uploadModelAssets 调用点）。CPU 解析产物（GltfModel）活到 C
	//（unique_ptr 稳定地址）；资产数据（buffer/slot/纹理/材质）全部在 Resources 资产表
	// （初始化层 owner，生命周期不依赖 main 作用域——TexturePool 局部对象 UAF 教训，
	// git:docs/archive/heap_texture_research.md §12.6/§12.7）。以下保持原 B → C 时序。
	// 装配期「**sidecar 派生事实**」这一段（两步同一条缝、次序在定义处钉死）：
	// ① 场景默认的第二来源 = 资产 sidecar 的 `scene` 段（值在 models/*.rgl.lua，规则与判据
	//    → docs/场景配置下沉_plan.md）。🔴 **两条时序契约**：必须在 uploadModelAssets 之后
	//    （profile 是它的产物）、在下面 uploadEnvironment 与 C2 的 registerSceneEntities
	//    **之前**（那两步才是吃 environment 的人）。SceneEnv 的两枚 ctx 由它补写
	//    （wireSceneEnvContexts 早于此处）——漏了就等于出厂 AO 强度回到引擎默认 0。
	//    门关（无 sidecar scene 段）= 一条都不改。
	// ② 子系统专属的派生事实（资产目录等）由通用子系统挂点分发：时序契约同样是
	//    uploadModelAssets 之后、registerSceneEntities 之前；未声明子系统 = 挂点一行不执行。
	applySidecarDerivedFacts(configs.scene, configs.runtime, assets, registry);
	// RTGI 批 1 刀 5b：门开才真的建加速结构（门关一行都不执行）。这次真实调用是
	// git:docs/rtgi批1_加速结构装配.md §6b 那条 M3 缺口的堵法——"扩展照 push 而特性结构不链"在
	// vkCreateDevice 上零报错，只有第一次调 AS 构建入口才炸。
	// 🔴 时序契约两条：① 必须在 uploadModelAssets **之后**（它才把顶点/索引 buffer 建出来，
	//    MeshAsset::vertexBuffer 在此之前是空的）；② 与后面的管线烘焙 / ECS 注册 / Renderer
	//    **无依赖关系**（本批没有任何 shader 消费这些 BLAS，第一个消费者是批 2 的 ray query
	//    pass，届时才建 TLAS）——这是刻意的，不是漏接线。
	if (vkDevice.rtgiEnabled())
		buildSceneBlas(rtAssembly, assetTable);
	if (configs.scene.environment.enabled)
		uploadEnvironment(vkResources, env, vkDevice, configs.scene, registry);  // 时序契约见定义处注释

	// 透明混合管线刀2：BLEND 图元的装配期对账（两条不过即拒启动）。🔴 **必须在 C1 之前**：
	// env 缺失时的真实崩溃点就是 C1 的 vkCreateShadersEXT（实测放在 C3 的对账根本没跑到）。
	validateBlendSupport(assets, env, graphResult.graph);
	// C1 之前必须领完的**消费者堆槽**（实时 RTGI binding 52 / DI binding 57 / AO binding 46）
	// + 图事实。两条时序契约（① 早于 C1 的 mapping 烘焙、② 图事实必须先于
	// `std::move(graphResult)` 落局部）的完整论述在 `wirePreBakeConsumerSlots` 文件头。
	const auto preBake = wirePreBakeConsumerSlots(rtCache, vkSwapchain, vkResources, registry, graphResult);
	// C1：管线条目烘焙（per **unique 模型**——instancing 共享条目；addModelEntry
	// 按 (规格,顶点 slot,纹理 slot) 组合去重兜底）
	bakePipelineEntries(assets, configs.scene, shaderRegistry, vkResources, samplers,
		assetTable, rtCache, preBake.rtgiDiffuseSlot, preBake.aoSlot,
		preBake.transmissionColorSlot, preBake.pointShadowSlot);
	// 克隆管线条目（Phase 10 批 10.5 picking / 10.7 highlight）：契约与门控见 helper
	// 注释；自 main() 抽出（★0-b2 装配层行数预算，纯代码搬移零行为变化）。
	addDiagnosticCloneEntries(shaderRegistry);
	wireVelocityHistory(shaderRegistry, vkResources, configs.runtime.velocityObjectMotion);
	// 簇化轴 ★1-a1ii-α：影子叠加装配（描述符接线 + 条目烘焙，顺序契约内聚在 helper）。
	// 时序 = 克隆段之后（picking/highlight 重放天然跳过）且先于 assembleBackEnd（GpuCull
	// 条目数快照 = 容量语义，多几条无害）。门关 = 两步各自首行早退（零条目零日志）。
	// ★1-a2-i / ★M-1a：返回装配持有者（🔴 所有权在装配层，声明序 = 本行 = backEnd 之前
	// ⟹ 析构序在其后；两格各持 GPU buffer，Renderer 只持裸指针，块尾析构 = 帧循环读到已销毁的 VA）。
	auto meshletAssembly = wireMeshletOverlay(vkResources, vkDevice, meshletGeometry, assets,
		configs.scene, shaderRegistry, assetTable, samplers, rtCache, configs.runtime, sceneData,
		preBake.transmissionColorSlot, preBake.pointShadowSlot);
	// C2/C2b：场景实体注册（模型/预设/灯）+ 实例矩阵槽容量契约
	registerSceneEntities(registry, assets, configs.scene, vkResources, assetTable);
	// 子系统适配层基线（风格/环境来源/可隐藏组房间中心等）：必须在实体注册之后捕获；
	// 未声明子系统 = 通用挂点一行不执行。
	wireSubsystemsAfterEntities(registry, configs.scene, assetTable, &vkDevice, &vkResources, &env);
	// 骨骼动画 B1b/B2：容量 + clip 存在性启动预检（本体在 main:animation 分区，门关零开销）
	precheckAnimation(registry, assetTable, configs.runtime, configs.scene);
	// 刚体物理（scene.lua 有 entities[].physics 段才建）：世界住 registry ctx，
	// 生命周期随 registry（无 GPU 资源）。时序三条 → wirePhysicsScene 头注释。
	// 旧场景（无 physics 段）连 PhysicsWorld 都不 emplace ⟹ 帧循环里的两个 physics
	// system 首行早退，零行为变化。
	wirePhysicsScene(registry, configs.scene, configs.sim);
	// 子系统帧投影挂点（如剖视隐藏槽位投影）：挂在所有 postCamera 既有钩子之后
	// （物理/玩法/音频先跑），本帧相机更新后、renderlist 前生效；未声明子系统 = 一行不接。
	wireSubsystemsAfterPhysicsScene(registry);
	// 簇化轴 ★1-a1i + ★1-a1ii-β-1：簇区间表装配 + 原位取代开关落地（**必须在实体注册之后**——
	// 两步都读 MeshRef，且开关的逐资产对账要读区间表；顺序契约内聚在 helper）。门关 = 两步
	// 各自首行返回，ctx 不建条目 ⟹ scene data 尾区 @724224 全 0（逐位不变）。
	// ★1-a2-i：扫出来的剔除项表就地交给 cull 服务（cullBase 与 items 同生共死）；
	// ★M-1a：第四步就地建 MDI 行表载体（容量读的是本函数 emplace 的选级表 = 生效事实）。
	wireMeshletPostRegistration(registry, assets, meshletAssets, assetTable, shaderRegistry,
		vkResources, configs.runtime, vkDevice, meshletAssembly);
	// S4b-3b 两段编译收口：items 已上传、buffer 已登记、取代生效事实已在 registry ctx；
	// 此时才重编含图首 cull pass 的终图并核对早图图像 slot（门关 = 原地不动）。
	finalizeMeshletCullGraph(configs.runtime, graphCapability, registry,
		meshletAssembly.cullService.get(), graphResult);

	// 子系统首版数据必须在下面这串 RT 启动 pass **之前**就地应用。
	// 为什么是这里（而不是更早/更晚）：更早会波及与 RT 无关的启动消费者（物理刚体、阴影
	// proxy 钉段表、meshlet 表都读 Transform），更晚则 TLAS 实例矩阵、RTGI 探针/网格烘焙、
	// RTAO 与 RT 阴影射线已经按应用前的场景定型。放在这一段 = 只改 RT 启动 pass 看到的
	// Transform 与子系统基础环境。前提已在上方成立：实体注册后的子系统基线挂点（基线必须先于
	// 首版应用）与 registerSceneEntities（建池要读 MeshRef 分布）。未声明子系统 = 挂点一行不执行。
	wireSubsystemsBeforeRtgi(registry, configs.scene);
	// 启动期**光追离线 pass 的依赖序**（TLAS 装配 → 探针 → 网格烘焙 → GT → 表面探针
	// 阶段 1/2/3 → GT 表面档）。自本函数搬出：`main()` 实测 120/120 代码行贴线，而这一串
	// 是一个完整的生命周期阶段，五条时序契约现在集中在 `runRtgiStartupPasses` 的文件头
	// （纯搬移零行为变化；门判据除两条 rtgiEnabled 外各自住在 run* 内）。
	runRtgiStartupPasses(vkDevice, vkResources, rtAssembly, registry, assetTable, assets,
		configs, rtgiProbe, rtgiBake, rtgiSpecularBake, rtGt, rtGtSky, rtGtBounce, rtGtPixel,
		rtgiSurfaceProbe, rtgiSurfaceBake);
	// RTGI 烘焙完成后通知子系统冻结其天空表来源（运行期换 HDR 由子系统给明确拒绝归因并保留
	// 旧环境）；未声明子系统 = 挂点一行不执行。
	wireSubsystemsAfterRtgiBake(registry, rtgiBake.traceSlots().has_value());

	// 烘焙之后的**三枚 TLAS 堆槽 + 两档阴影档位**（rtao / 接触阴影 / 点光硬阴影）。四条同源判据
	// ——判据是烘焙事实（必须排在 `runRtgiStartupPasses` 之后）、必须在下面
	// `std::move(graphResult)` **之前**落成局部量、只被 `assembleBackEnd` 消费——
	// 的完整论述在 `main:shadow_slots::wirePostBakeTlasSlots` 文件头（本段自 `main()` 抽出：`main()` 贴
	// 120 代码行上限，而这几行是同一个生命周期阶段，先例 = 上面 `runRtgiStartupPasses`
	// 那条同一条理由）。门关 = 三枚槽 nullopt + 两档 off，四枚截图锚逐位不变。
	const PostBakeTlasSlots postBakeSlots = wirePostBakeTlasSlots(graphResult, rtgiBake);

	// S5a 第三刀：服务基线种子必须在 `assembleBackEnd` 整体 move graphResult **之前**取成
	// 局部量（与上面 postBakeSlots 同一条求值序纪律）。构造服务本身排在帧边界装配段里。
	auto graphSeed = std::move(graphResult.serviceSeed);

	// C3 GPU culling 候选表 + GpuCull + deferred G-buffer/HDR + DGC + Renderer
	//（装配时序契约见 assembleBackEnd 接口注释；graph 在此 move 进 Renderer）
	// 🔴 末位实参 = 实时链 trace 的资源来源：门关传 nullptr（computeRegistry 恒空 = 出厂图
	// 无 compute pass = 四枚截图锚逐位不变）。门开传 &rtgiBake —— 它的**声明序在本行之前**
	// （见上面 `RtgiBake rtgiBake` 那行的生命周期红线注释），逆序析构因此是"先毁 backEnd
	// （含 computeRegistry 含节点体）、后毁烘焙"，正是 `RtgiRealtime` 要求的方向。
	// 这里传的是**配置门**（rtgiRealtime），而"图里到底有没有这条 pass"由 graphResult 带出
	// （`rtgiTraceDecorated`）——两者不一致时装饰器早就拒启动了（computeFeatureActivation），
	// 所以到得了本行的只有"门关"与"门开且已落图"两种。
	auto backEnd = assembleBackEnd(vkDevice, vkSwapchain, vkResources, sceneData, samplers, env, rtCache, assetTable, shaderRegistry,
		std::move(graphResult), registry,
		// 批 14.6：FSR 开关 = aa 三态推导（原 fsr_upscaler 键已删）；两枚调参留在 fsr 块
		configs.runtime.aaWantsFsr(), configs.runtime.fsrTemporal, configs.runtime.fsrJitter,
		preBake.rtgiTraceDecorated ? &rtgiBake : nullptr,
		// ReSTIR DI Stage 4b 的 TLAS 来源：RTGI 是硬前置，烘焙恒在场（旧 rtgi.enabled 门已删）。
		// DI 与实时 GI 两条子系统独立；`rtgi.di` 的 RT 能力要求已由 `compileFeatures` 裁决。
		&rtgiBake,
		// 实时 RTGI 的 binding 52 采样槽（与 bakePipelineEntries 同一个槽号——light 与
		// transparent 条目吃同一组堆槽，36..45 / 48..51 同先例）
		preBake.rtgiDiffuseSlot,
		// ReSTIR DI 点光源直出的 binding 57 采样槽（图事实 rtgiDiDecorated；门关 = 复用
		// rtgiDiffuseSlot 的 1×1 fallback，shader 门位 0 不读）
		preBake.rtgiDiOutSlot,
		// ReSTIR GI 第 1 段门（与 planRtgiTrace 的 plan 输入同源）+ 候选数 K
		//（合法域判点在 RtgiRestirInit，这里只透传）。
		configs.runtime.rtgiRestirCandidates,
		// 第 3 段（同帧空间重采样）门 + 时域窗长。🔴 与 planRtgiTrace 的 plan 输入吃的
		// 是同一份配置（各读各的 = 两条路可以各自认为该自己上）；窗长的合法域判点在
		// RtgiRestirTemporal，这里只透传。
		configs.runtime.rtgiRestirSpatial,
		// spatial 的**邻居图案**两枚（默认 2 / 32 = 规格 §5.2 的默认档）。🔴 与窗长同一条
		// 纪律：不是图门（不新增 pass/附件，改的是那条 pass 采哪些邻居），读它的只有节点体
		// 一条路；合法域判点在 RtgiRestirSpatial，这里只透传。⚠ 旧的整数 3×3 档**不能**用
		// 8/1 配回来（归一化表乘 1 全部截成 0），理由 → `rtgiRestirSpatialSamples` 声明处。
		configs.runtime.rtgiRestirSpatialSamples, configs.runtime.rtgiRestirSpatialRadius,
		configs.runtime.rtgiRestirHistory,
		// denoise 形状去噪尾门（`rtgi.denoise_shape`）。🔴 同上：与图侧 computeFeatureActivation /
		// planRtgiTrace 吃同一份配置，注册与插 pass 不同源 = 执行器构造期 throw。
		configs.runtime.rtgiDenoiseShape,
		// DI 档位三元组：门 + 两个非默认 mode 的读取收敛在 diModeFromConfig 一处。
		RGL::diModeFromConfig(configs.runtime),
		// RTAO 的 TLAS 堆槽（AO 只剩 RTAO 一条通道；图里没有 AO pass 时 = nullopt = 不建条目）。
		// 🔴 上面那个 `std::move(graphResult)` 之后**不许**再读 graphResult 的成员（实参求值
		// 序未指定），所以本参数用上面落好的局部量算出的 `postBakeSlots.rtao`，不在这里现取图事实。
		postBakeSlots.rtao,
		// 烘焙后一次查完的**两档阴影档位 + 三枚 TLAS 堆槽**（rtao / 接触阴影 / 前向点光
		// 硬阴影）。求值序的理由逐字同上面 `postBakeSlots.rtao` 那一条：读的是 move 之前
		// 落好的局部量，不在这里现读 graphResult 的成员。门关 = 对应档 off + 槽 nullopt
		// （不建 contact_shadow / point_shadow 条目、light 两个 binding 指白纹理）。
		postBakeSlots,
		// 降噪尾的九枚可热载调参（`rtgi.denoise`，2026-11-17 起四枚 → P4c 八枚 → P4d 九枚）。**必须显式传**：签名末尾那个
		// `= {}` 只是"默认值尾巴之后还得有默认值"的语法要求，省略它 = 悄悄跑在默认档上，
		// 而本刀的存在理由就是"扫参要能落到引擎里"。它不改图形态（不新增 pass/附件），
		// 与上面那几枚 restir 调参同一条"装配层只透传、不判断"的纪律。
		// ⚠ 本参数 = **起跑快照**：`assembleBackEnd` 拿它装活值载体（`RtgiDenoiseLive`，
		//   emplace 进 ctx），此后权威值是那份活值——`wireHotReload` 的 runtime.lua 回调写它、
		//   两条尾每帧读它 ⟹ 扫一档不必重启（2026-11-17 热载这一刀）。
		configs.runtime.rtgiDenoise,
		// 自研尾分通道档门（`rtgi.denoise_split_tail`，P2a）。🔴 排在**最末**而不是插进上面那串
		// bool：那串全是 bool，中间插一格而漏改一处调用点 = 编译器不响、`rtgiDi` 拿到本门的值
		// （理由 → 声明处那条 ⚠）。与图侧 planRtgiTrace 的末实参同一个配置源。
		configs.runtime.rtgiDenoiseSplitTail,
		// S4b-3b：meshlet_cull 节点体的服务来源；所有权仍在 meshletAssembly（声明序先于
		// backEnd），这里只借裸指针在 ComputeRegistry 注册 bodyOwned 节点体。
		meshletAssembly.cullService.get(),
		// G1：HDR bloom 的调参与创建期门（configs.runtime.bloom）。图里到底有没有那四条
		// pass 由 graphResult.bloomDecorated 带出，本参数只给节点体持有值。
		configs.runtime.bloom);

	// 后端装配后挂阶段（Renderer / ShaderRegistry 就绪、帧循环之前一次）：簇化轴三连 →
	// RTGI 逐帧 refit TLAS → 通用子系统阶段挂点（shader_playground 在此装配相机命令服务）。
	// 必须在 assembleBackEnd 之后；细节与门控见 helper 文件头。
	wireAfterBackEndStages(registry, backEnd.renderer, configs.runtime, meshletAssembly,
		rtAssembly, shaderRegistry);

	// 编辑器 ImGui 宿主（game/editor 的 editor::imgui 包装；只有 --wx 编辑器路径装配）。
	// 声明序在 backEnd 之后 = 析构序其先（后端 shutdown 需 device/swapchain 存活）。
	// 本行只留声明（析构序契约），init + 两个钩子 + 叠加层注册在 wireImGuiLayer。
	editor::imgui::Layer imguiLayer;
	wireImGuiLayer(imguiLayer, registry, backEnd, vkInstance, vkDevice, vkSwapchain,
		pre, configs);

	// 帧边界服务装配（配置/shader 热重载 → 图编辑服务 → picking → RPC poll（入队）→ 图 drain
	// 同帧试算）。三个所有权持有者的声明/析构序契约见 `FrameBoundaryServices`；门全关 = 链上
	// 没有新项（两个 wire 均早退），与今天逐位相同。
	// S5b 第一刀：seed 的常驻快照在此补上应用事实（assembleBackEnd 已完成 ⟹ FSR 可信）。
	// 用 helper 的返回值直接当实参，main() 代码行不增（仍 ≤120）。
	auto frameServices = wireFrameBoundaryServices(io, registry, shaderRegistry, backEnd, assetTable,
		configs.runtime, configs.audio, vkResources, rtCache, completeGraphSeedResidency(std::move(graphSeed), rtgiBake, backEnd.renderer));

	return runFrameLoop(registry, backEnd, assetTable, shaderRegistry, vkResources,
		configs, pre, options, io, frameServices);
	return 0;
}

}  // namespace RGL
