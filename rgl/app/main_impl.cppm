module;
#include <entt/entt.hpp>
#include <SDL3/SDL_video.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>  // entity rootTransform（translate/rotate/scale 组装）
#include <fmt/format.h>
#include <filesystem>  // environment.hdr 本地素材存在性探测（GMF 例外清单成员）
#ifdef RGL_AFTERMATH  // 编译期开关（rgl/CMakeLists.txt option）：NVIDIA GPU crash dump 诊断
#include "GFSDK_Aftermath_GpuCrashDump.h"
#include "GFSDK_Aftermath_GpuCrashDumpDecoding.h"
#endif

// 入口模块 main 的分区实现单元（module main:impl;）——2026-09-14 由 main.cpp 转来，
// 纳入 stylecheck/doccheck 全规则管理。main() 合法于分区实现单元（标准仅禁模块接口
// 单元定义 main）；CMake FILE_SET 不收纯实现单元，主接口 = main.cppm 的声明单元。
// GMF 只放第三方头（entt/SDL/glm/fmt/filesystem + Aftermath SDK）；STL 走 import rlstd。
module main:impl;

import main;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import :rtgi;  // RTGI 装配数据准备分区（实例颜色/几何表；2026-11-01 M1 拆出）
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
import rtgi_surface_probe;  // RTGI 表面探针阶段 1：RtgiSurfaceProbe（启动期播种，门关恒空 optional）
import rtgi_surface_bake;   // RTGI 表面探针阶段 2：RtgiSurfaceBake（启动期 SH9 烘焙，门关恒空 optional）
import shader_registry;
import shader;  // 批 9.5：shaderObjectStats()（条目/句柄/创建耗时启动基线）
import vk_renderer;
import frame_draw_list;
import render_graph;
import ddgi_volume;  // DDGI M1-B：DdgiVolumeDesc / makeDdgiVolumeDesc / 四个 tile 常量
import render_graph_config;
import gate_lint;  // 门组合自检（启动期一次，docs/archive/gate_lint_plan.md §3-C）
import scene_config;
import gltf_loader;
import model_importer;
import texture_pool;
import scene_context;
import physics;        // PhysicsWorld（刚体世界；纯 CPU，registry ctx 持有）
import physics_scene;  // registerPhysicsBodies（scene.lua 有 physics 段时才建）
import physics_script; // PhysicsScript（scene.lua 的 physics.script；lua_cpp FFI 脚本 system）
import builtin_geometry;
import gpu_cull;  // Phase 7b：GPU culling 子系统（C3 候选表构建 + 构造，先于 Renderer）
import vk_indirect_commands;  // Phase 7b：DGC 命令生成（NVIDIA 路，管线表定后条件构造）
import material_types_generated;  // DrawArgs（push constant 尺寸契约检查）
import camera;
import camera_config;
import runtime_config;  // 2026-09-08 env→配置：runtime.lua（headless/窗口模式）
import diagnostics;      // diagnostics.lua 诊断单例（须先于一切 GPU 对象构造 setDiagnostics）
import shadow_config;    // 批 N6a：configs/shadow.lua（阴影路线枚举）——本批**只回显不回灌**
import profiler;         // Phase 9：帧循环 zone 收口 dump（docs/archive/phase9_plan.md 批 9.1）
import gpu_profiler;     // Phase 9.2：GPU 时间戳会话（main 栈持有 = device 生命周期内）
import imgui_layer;  // Phase 10 批 10.1：IMGUI 调试面板层（main 装配 = 唯一认识 imgui 的地方之一）
import picking;  // PickingService（Phase 10 批 10.5 装配）
import debug_rpc;       // DebugRpcServer（Phase 10b 批 11b.2 传输层：帧循环后显式 stop）
import debug_rpc_exec;  // wireDebugRpc（11b.2 执行层 + 装配，门 = diagnostics.rpc 默认关）
import param_registry;  // DebugPanelState ctx（面板跨帧 UI 态，10.2c）
import param_pages;  // buildDebugParamPages（参数页构建器，批 10.6 自 ecs 拆出）
import ecs;
import rllogger;
import vkerror;
using namespace RGL;

#ifdef RGL_AFTERMATH  // 编译期开关：回调体在模块 purview（std::FILE/vector 经 import rlstd）
namespace {
// Aftermath GPU crash dump 回调：崩溃时驱动回调本函数，落盘 .bin + 解码 .json（供离线分析）。
// 须早于任何 device 创建启用（见 main 顶部 EnableGpuCrashDumps）。
void rglAftermathDumpCb(const void* data, uint32_t size, void*) {
	std::FILE* f = std::fopen("aftermath_crash.bin", "wb");
	if (f) { std::fwrite(data, 1, size, f); std::fclose(f); }
	std::cerr << "[aftermath] crash dump " << size << " bytes\n";
	GFSDK_AFTERMATH_GpuCrashDump_Decoder dec = nullptr;
	if (GFSDK_AFTERMATH_SUCCEED(GFSDK_AFTERMATH_GpuCrashDump_CreateDecoder(
		    GFSDK_AFTERMATH_Version_API, data, size, &dec))) {
		uint32_t jsonSize = 0;
		GFSDK_AFTERMATH_GpuCrashDump_GenerateJSON(dec, 0x3fff, 2,
			nullptr, nullptr, nullptr, nullptr, &jsonSize);
		if (jsonSize > 0) {
			std::vector<char> buf(jsonSize);
			GFSDK_AFTERMATH_GpuCrashDump_GetJSON(dec, jsonSize, buf.data());
			std::FILE* jf = std::fopen("aftermath_crash.json", "wb");
			if (jf) { std::fwrite(buf.data(), 1, jsonSize, jf); std::fclose(jf); }
		}
		GFSDK_AFTERMATH_GpuCrashDump_DestroyDecoder(dec);
	}
}
}  // namespace
#endif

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

/** push data 容量契约检查（超限抛 std::runtime_error）。 */
void checkPushDataLimits(const DeviceContext& device) {
	// push data 契约（Phase 5）：shader object + descriptor heap 模式无 pipeline layout →
	// 无 VkPushConstantRange，per-draw push data（DrawArgs 4B——Phase 7b+ 仅 objectIndex，
	// vkCmdPushDataEXT，vkrenderer.cppm drawFrame）受设备硬限约束（双驱动实测 256B）：
	// ① maxPushDataSize（descriptor heap 模式专属 limit，VUID-VkPushDataInfoEXT-offset-11243：
	//    offset+size ≤ 本值）② maxPushConstantsSize（经典 VkPhysicalDeviceLimits，
	//    descriptor set 模式上限）。超限 = 设备不支持，启动期报错优于运行时布局错配
	//（shader 从 push constant 读垃圾非校验错误，是静默画面错）
	const auto [maxPushConstants, maxPushData] = device.getPushDataLimits();
	if (maxPushConstants < sizeof(DrawArgs) || maxPushData < sizeof(DrawArgs))
		throw std::runtime_error(fmt::format(
			"push data limit (maxPushConstantsSize={}, maxPushDataSize={}) < sizeof(DrawArgs) ({})",
			maxPushConstants, maxPushData, sizeof(DrawArgs)));
}


/**
 * 退出前的诊断收口（main 保持在 120 行红线内，本函数把三件"帧循环结束后才做"的事收一处）。
 *
 * 顺序有理由：① profiler dump 与 ② gpu profiler 解绑必须在 `gpuProfiler` 这个 main 栈对象
 * 析构之前（Phase 9 / 9.2 既有契约）；③ 轮询账**成功退出也要打**——否则"跑完 600 帧一条
 * masked 都没抓到"（结论）与"根本没开门"（配置）在日志里长得一样。
 *
 * 🔴 **device fault 的抓取不在这里**（曾在这里，2026-10-20 实测挪走）：设备 lost 之后收尾的
 * `waitIdle` 会抛 vk::SystemError，异常展开时 `vkDevice` 已析构，本函数根本执行不到——
 * hang 那次的日志停在「错误: vk::raii::Device::waitIdle: ErrorDeviceLost」而 device_fault
 * 一行未出，就是证据。抓取点 = `ecs_impl` 的 `drawFrameChecked`（帧循环所有 device-lost
 * 来源汇流的最早一点，且此刻 device 还活着）。
 */

void exitDiagnostics() {
	RGL::profilerDump();       // Phase 9：trace/stats/摘要收口（profiler=0 = 静默 no-op）
	bindGpuProfiler(nullptr);  // Phase 9.2：gpuProfiler 析构前解绑（帧循环已结束）
	// 诊断账结算（注册表 = 唯一清单，登记点见 registerDiagnosticReporters）。
	// 🔴 device-lost 之路上也调同一条：见 `ShutdownLedger` 的类注释（为什么必须两处都调）。
	RGL::shutdownLedger().run();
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
 *   decorateTaaPass 决定——两处读同一配置源，缺一就会出现「抖了但没滤波」或
 *   「有 pass 但没抖动」的半开状态。批 14.6 起两处读的都是 `RuntimeConfig::aaWantsTaa()`
 *   （原 scene.lua `taa.enabled` 键已删），本形参只是把它穿下来。
 * @param rg 场景 registry（ViewProjection 等基础 ctx 已 emplace）
 * @param scene configs/scene.lua 产物
 * @param taaEnabled 调用点传 `configs.runtime.aaWantsTaa()`（批 14.6 三态推导）
 * @param directGt 调用点传 `configs.runtime.rtgiDirectGt`（🔴 debug-only 门 `rtgi.direct_gt`，
 *                 默认 false = 出厂 bake 逐位不变；语义 → RuntimeConfig/SceneEnv 字段注释）
 * @param aoMode 调用点传 `configs.runtime.aoMode`（AO 双通道选路，默认 ssao = 出厂逐位不变；
 *               它决定**施加点**，语义 → `AoMode` / `SceneEnv::aoMode` 字段注释）
 */
void wireSceneEnvContexts(entt::registry& rg, const SceneConfig& scene, bool taaEnabled,
	bool directGt, AoMode aoMode) {
	auto& env = rg.ctx().emplace<SceneEnv>();
	env.exposure = scene.exposure;
	env.aoStrength = scene.aoStrength;
	// AO 通道（施加点的唯一来源）：编码只在 `aoModeSceneValue` 一处（SceneEnv 侧是 float，
	// scene_context 不 import 配置层的枚举类型）。
	env.aoMode = aoModeSceneValue(aoMode);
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
}

/**
 * 每帧调参 context（Phase 15 批 15.1 SSR 系数 + 批 15.2 子步 A 湿面参数）+ 渲染原点门
 * （相对坐标批 3）——configs/runtime.lua 的 `ssr`/`wet` 块与 `coordinate.rebase` 键 →
 * registry context 的映射。
 *
 * 抽 helper 的直接原因 = `main()` 的 120 行红线（wireSceneSpinContext 同款），顺手把
 * 「配置 → 每帧调参」收成一处。注意分工：这里搬的是**系数**（每帧量：引擎每帧现取现写
 * scene data）；`ssr.enabled` 是**创建期量**，走 configs.runtime.ssrEnabled 决定
 * decorateSsrPass 建不建 pass，不进本 ctx、也不进 scene data（湿面**没有**创建期开关：
 * 调制住在 deferred_geometry（G-buffer 调制），不改图形态，`strength = 0` 就是门关档）。缺块时 ctx 里
 * 就是结构体默认值 = 出厂系数（默认值唯一出处在 C++）。runtime.lua 无热重载
 * （RuntimeConfig 只在启动期 load() 一次）⟹ 两类改动都要重启进程才读到，区别只在
 * "生效"要不要重建 RT / 重建管线。
 * @param rg      场景 registry（尚未 emplace SsrTuning/WetTuning）
 * @param runtime configs/runtime.lua 产物
 */
void wireTuningContexts(entt::registry& rg, const RuntimeConfig& runtime) {
	rg.ctx().emplace<SsrTuning>(runtime.ssr);
	rg.ctx().emplace<WetTuning>(runtime.wet);
	// RTGI 网格消费参数（light.frag 的 GI 项）：AABB/分辨率与烘焙侧同一份配置；
	// `consume` 先 false，烘焙成功后由 main 置真（`RtgiBake::consumable`）。
	rg.ctx().emplace<RtgiGridTuning>(RtgiGridTuning{
		.aabbMin = {runtime.rtgiGridAabbMin[0], runtime.rtgiGridAabbMin[1],
			runtime.rtgiGridAabbMin[2]},
		.aabbMax = {runtime.rtgiGridAabbMax[0], runtime.rtgiGridAabbMax[1],
			runtime.rtgiGridAabbMax[2]},
		.res = {runtime.rtgiGridRes[0], runtime.rtgiGridRes[1], runtime.rtgiGridRes[2]},
		.consume = false});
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
 *  ①b 把「**哪条臂**在图里」灌进 `RtgiGridTuning::restirFinalBrdf`
 *     （= `rtgiTraceDecorated && rtgiRestir`，每帧搬进 scene data `finalParams.x`，
 *     读取面唯一 = `rtgi.slang::readRtgiFinalBrdf`）。2026-11-11 标准 BRDF final 那一刀加的：
 *     实验臂写**出射 radiance**、对照臂写**入射 L**，两条消费者分支互斥、不可双乘；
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
 * @param rtgiTraceDecorated 图事实：`rtgi_trace` 那条 compute pass 真的落图了。
 * @param rtgiRestir 配置 `rtgi.restir`（与装饰器 `decorateRtgiTracePass` 里选臂的**同一个 bool**）。
 *        它只用来把 `restirFinalBrdf` 折成「实验臂在图里」这一枚位，不参与领槽判据
 *        （binding 52 那张图两条臂共用，门关才是 1×1 fallback）。
 */
uint32_t wireRtgiRealtimeConsume(RenderTargetCache& rtCache, const Swapchain& swapchain,
	entt::registry& registry, bool rtgiTraceDecorated, bool rtgiRestir) {
	auto& tuning = registry.ctx().get<RtgiGridTuning>();
	tuning.realtimeConsume = rtgiTraceDecorated;
	// 🔴 ReSTIR 的 final 口径门 = **两枚图事实的合取**，不是配置意图 `rtgi.restir` 单独一个：
	//   · `rtgiTraceDecorated` 单独为真时跑的是**对照臂**（trace + temporal + history_fix），
	//     那条链写进 `rtgi_diffuse_full` 的仍是**入射 L**，消费者必须继续乘 π 与 albedo；
	//   · 只有实验臂（`restir_*` 四条 pass 在图里）才写出射 radiance。
	//   取错源 = 对照臂按出射口径消费入射 L = 少乘一个 albedo，画面只是"GI 亮了一点"，
	//   没有任何东西会红。装配层拿不到"哪条臂"这件事的另一个来源（装饰器判的），所以本位
	//   与装饰器必须吃同一个 bool —— 与上面 realtimeConsume 同一条纪律。
	tuning.restirFinalBrdf = rtgiTraceDecorated && rtgiRestir;
	const RtgiStorageTarget target = orThrow(ensureRtgiDiffuseFullSlot(rtCache,
		swapchain.getRenderExtent(), rtgiTraceDecorated),
		"rtgi_diffuse_full 采样槽（binding 52）领取失败");
	return target.sampled;
}

/**
 * 由 runtime 配置造 DDGI 体积描述（`rtgi.grid` 的三份参数，**不新增网格参数**）。
 * 非法输入（res 每维 < 2 / aabb 反向 / 探针数超上限）由 `makeDdgiVolumeDesc` 抛
 * `std::invalid_argument` 并点名具体是哪一项、为什么——本函数不包一层，消息已经够可归因。
 */
DdgiVolumeDesc ddgiVolumeFromRuntime(const RuntimeConfig& runtime) {
	return makeDdgiVolumeDesc(
		{runtime.rtgiGridAabbMin[0], runtime.rtgiGridAabbMin[1], runtime.rtgiGridAabbMin[2]},
		{runtime.rtgiGridAabbMax[0], runtime.rtgiGridAabbMax[1], runtime.rtgiGridAabbMax[2]},
		{static_cast<int32_t>(runtime.rtgiGridRes[0]), static_cast<int32_t>(runtime.rtgiGridRes[1]),
			static_cast<int32_t>(runtime.rtgiGridRes[2])});
}

/**
 * DDGI 消费者侧的**装配期三件事**（一次调用，返回 binding 53/54/55 的三枚堆槽）：
 *  ① 把「三条 `ddgi_*` pass 到底落图没有」这个**图事实**灌进 `RtgiGridTuning::ddgiConsume`
 *     （每帧由 `fillRtgiParams` 搬进 scene data `ddgiParams.x`，读取面唯一 =
 *     `ddgi_sample.slang::ddgiVolumeReady`）；顺手把 tile 铺法与两个采样偏移灌进同一个 ctx；
 *  ② 领两张图集的 **SAMPLED_IMAGE** 堆槽（门关 = 1×1 占位图，逐字同 binding 52 那条纪律）；
 *  ③ 领探针数据 buffer 的 storage 堆槽（门关也要——binding 55 恒声明）。
 *
 * 🔴 时序契约 = `bakePipelineEntries` **之前**（transparent 与 light 两个条目都要烘这三枚槽，
 * 而 mapping 一经烘进 descriptor set 就不能换槽）。与 binding 46/47/52 同一条既有纪律。
 * 🔴 门位取**图事实** `ddgiDecorated` 而不是配置意图 `runtime.giSource`：装饰器还多两条判据
 * （图里有没有 deferred 光照 pass、G-buffer 契约表齐不齐），取错源 = shader 去采两张
 * 没有生产者的图集（GI 无声变黑）。逐字同 `wireRtgiRealtimeConsume`。
 *
 * 门关（出厂 `gi_source = "sh9"`）：`ddgiConsume = false` + 两枚 1×1 占位 + 一枚 16B 零 buffer。
 * 这是门关路径**唯一**的新分配，shader 门位 0 一次都不读它们。
 * @throw std::runtime_error 任一槽领取失败
 */
DdgiConsumerSlots wireDdgiConsume(RenderTargetCache& rtCache, Resources& resources,
	entt::registry& registry, const DdgiVolumeDesc& volume, bool ddgiDecorated) {
	auto& tuning = registry.ctx().get<RtgiGridTuning>();
	tuning.ddgiConsume = ddgiDecorated;
	tuning.ddgiTexels = {static_cast<float>(kIrradianceTexels),
		static_cast<float>(kIrradianceInterior), static_cast<float>(kDistanceTexels),
		static_cast<float>(kDistanceInterior)};
	tuning.ddgiBiases = {kNormalBias, kSurfaceBias, 0.0f};
	const DdgiConsumerSlots slots{
		.irradiance = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiIrradianceName,
			kDdgiIrradianceFallbackName,
			{static_cast<uint32_t>(volume.irradianceAtlas.x),
				static_cast<uint32_t>(volume.irradianceAtlas.y)},
			kDdgiIrradianceFormat, ddgiDecorated),
			"ddgi_irradiance 采样槽（binding 53）领取失败").sampled,
		.distance = orThrow(ensureDdgiStorageSlot(rtCache, kDdgiDistanceName,
			kDdgiDistanceFallbackName,
			{static_cast<uint32_t>(volume.distanceAtlas.x),
				static_cast<uint32_t>(volume.distanceAtlas.y)},
			kDdgiDistanceFormat, ddgiDecorated),
			"ddgi_distance 采样槽（binding 54）领取失败").sampled,
		.probeData = orThrow(resources.ensureDdgiProbeSlot(
			static_cast<vk::DeviceSize>(volume.probeCount * 16)),
			"ddgi 探针数据槽（binding 55）领取失败"),
	};
	return slots;
}

/**
 * `ao.mode = "rtao"` 的**蕴含关系判点**（装配侧那一半；图侧一半在 `main:graph::decorateRtaoOrThrow`）：
 * 图事实 `rtaoDecorated` 为真时，RTAO 的射线要有 TLAS 可追，而那枚 TLAS **只有一条来路** =
 * `RtgiBake::traceSlots()->tlas`（烘焙持有的 `rtgi.bake.tlas` 槽，与 `rtgi_trace` 同一枚）。
 *
 * 🔴 不另建第二枚（不 allocSlot、不重写描述符）：逐帧 refit（门 `rtgi.dynamic_tlas`）打进的是
 * 烘焙那枚描述符背后的同一句柄，第二枚 = 第二个真相源，而它**不报错、只在被追时读旧几何**
 * （AGENTS 生命周期红线里"悬空指针不报错"的显存版，逐字同 `RtAssembly` 头注释那条）。
 *
 * 无值 = nullopt（ssao 档，零设备调用）。有值 = rtao 档且烘焙在场，装配层据此建 `rtao` 条目
 * （rtao.frag 那份 SPV + gbuffer_normal/TLAS 两条追加绑定）。
 *
 * 🔴 判据取**图事实** `rtaoDecorated` 而不是配置意图 `runtime.aoMode == AoMode::rtao`（同
 * `wireRtgiRealtimeConsume` / `taaDecorated` 那条既有纪律）：图里没把那条 pass 换成 rtao 通道
 * （缺 `ao` pass / 缺 gbuffer_normal）时照样建 rtao 条目 = shader 采一张从未转布局的图
 * （VVL 布局不符）。今天装饰器返回 false 会先拒启动，所以两者**暂时**等价；吃图形态 =
 * 把"暂时等价"变成"结构上不可能不等价"。
 *
 * @throw std::runtime_error rtao 档而 TLAS 不在场。消息点名三种来源（与 `assembleRtgiTrace`
 *         那条同形，因为坏法同形）：`rtgi.enabled=false`（本档蕴含它）/ `RtgiBake::run`
 *         返回 Error（烘焙失败）/ `buildSceneTlas` 没跑（TLAS 地址为 0）。
 *         **不静默回落 SSAO**——回落 = 画面照样出而"这块暗的到底是 SSAO 还是 RTAO"无从判断。
 */
std::optional<uint32_t> rtaoTlasSlotOrThrow(bool rtaoDecorated, const RtgiBake& rtgiBake) {
	if (!rtaoDecorated)
		return {};
	const auto slots = rtgiBake.traceSlots();
	if (!slots)
		throw std::runtime_error(
			"ao.mode = \"rtao\" 但拿不到 TLAS 堆槽——本档**蕴含** rtgi.enabled（射线追的是启动期"
			"烘焙持有的那枚 TLAS，与 rtgi_trace 同一枚，不另建第二份）。三种来源之一："
			"rtgi.enabled=false（烘焙根本没跑）；RtgiBake::run 返回 Error（看启动日志 rtgi 那几行）；"
			"buildSceneTlas 没跑（TLAS 地址为 0）。静默回落 SSAO 会让同一份配置在不同机器上出两种"
			"画面而日志上看不出来，所以这里硬失败并点名");
	return slots->tlas;
}

/**
 * 债-178 **接触阴影**的**蕴含关系判点**（装配侧那一半；图侧一半在 `main:graph::decorateContactShadowOrThrow`）：
 * 只有**光追档**（`"rt"`）需要一枚 TLAS 可追，而那枚 TLAS **只有一条来路**
 * = `RtgiBake::traceSlots()->tlas`（与 `rtgi_trace` / RTAO / DDGI 同一枚）。
 *
 * 🔴 **蕴含是档相关的**（2026-11-07 三档化的全部意义在这一行）：`"ss"` 档读本帧深度缓冲，
 * `rtgi.enabled=false` 是它的**正常用法**，本函数对它返回 nullopt 而**不抛**。把判据写成
 * 「接触阴影开了就要 TLAS」会让屏幕空间档在每一次不依赖 RT 的正常运行里拒启动 —— 而那正是
 * 用户选这一档的唯一理由。
 *
 * 🔴 **不另建第二枚**（不 allocSlot、不重写描述符）：逐帧 refit（门 `rtgi.dynamic_tlas`）打进的是
 * 烘焙那枚描述符背后的同一句柄，第二枚 = 第二个真相源，而它**不报错、只在被追时读旧几何**。
 * 这条与 `rtaoTlasSlotOrThrow` 逐字同一条理由，两枚 TLAS 的坑位在本仓已登记过不止一次。
 *
 * 无值 = nullopt（门关，或屏幕空间档：零设备调用、零 TLAS 依赖）。有值 = `rt` 档且烘焙在场，
 * 装配层据此建 `contact_shadow` 条目（那份 SPV + position/normal/TLAS 三条绑定）。
 *
 * ⚠ 入参是**配置档位**而不是图事实布尔：档 != off 而图没落图那种组合走不到本行
 * （`decorateContactShadowOrThrow` 在 compile 之前就拒启动并点名两条判据）。图事实的合取
 * 只做**一处** = `assembleBackEnd`（两处都做 = 两个判点，同一件事问两遍）。
 *
 * @throw std::runtime_error `"rt"` 档而 TLAS 不在场。消息点名**四种**来源（比 rtao
 *         那条多一格：接触阴影的门住在 shadow.lua，与 rtgi 那两扇门不同文件，指错门的代价实测
 *         更高）：`shadow.contact_shadow = "rt"` 但 `rtgi.enabled=false`（本档
 *         **蕴含**它）/
 *         `RtgiBake::run` 返回 Error（烘焙失败）/ `buildSceneTlas` 没跑（TLAS 地址为 0）/
 *         上面三条的混合。**不静默回落成「没有接触阴影」**——回落 = 画面照样出而"这块暗的到底是
 *         阴影图还是接触阴影"无从判断。想要不依赖 RT 的那一档，配置里写 `"ss"`。
 */
std::optional<uint32_t> contactTlasSlotOrThrow(ContactShadowMode mode,
	const RtgiBake* rtgiBake) {
	if (mode != ContactShadowMode::rayTraced)
		return {};
	const auto slots = rtgiBake ? rtgiBake->traceSlots() : std::optional<RtgiTraceSlots>{};
	if (!slots)
		throw std::runtime_error(
			"shadow.contact_shadow = \"rt\" 但拿不到 TLAS 堆槽——**rt 档**蕴含 rtgi.enabled"
			"（射线追的是启动期烘焙持有的那枚 TLAS，与 rtgi_trace / RTAO 同一枚，不另建第二份）。"
			"四种来源之一：① rtgi.enabled=false（烘焙根本没跑，本门在 shadow.lua、那扇门在 "
			"runtime.lua，两处在不同文件里配，最容易只开一边）；② RtgiBake::run 返回 Error"
			"（看启动日志 rtgi 那几行）；③ buildSceneTlas 没跑（TLAS 地址为 0）；"
			"④ 上面三条的组合。静默回落成「没有接触阴影」会让同一份配置在不同机器上出两种画面"
			"而日志上看不出来，所以这里硬失败并点名。不依赖 RT 的另一档 = contact_shadow = \"ss\"");
	return slots->tlas;
}

/**
 * 烘焙之后、Renderer 装配之前要查的三枚值（`wirePostBakeTlasSlots` 的返回载体）。
 * 三枚共享同一条时序契约，理由全文 → 那个函数的注释块。
 */
struct PostBakeTlasSlots {
	/** `ao.mode = "rtao"` 的 TLAS 堆槽（ssao 档 = nullopt = 建 SSAO 那份 SPV 的 `ao` 条目）。 */
	std::optional<uint32_t> rtao;
	/** 债-178 接触阴影的**档位**（与图装饰那一份同源，透给装配层建条目用）。 */
	ContactShadowMode contactShadow;
	/** 债-178 接触阴影的 TLAS 堆槽（门关 / 屏幕空间档 = nullopt = 不建 `contact_shadow` 条目）。 */
	std::optional<uint32_t> contact;
};

/**
 * 烘焙之后、Renderer 装配之前的**两枚 TLAS 堆槽 + 接触阴影档位**（一次查完）。
 *
 * ## 为什么这三枚是一句（拆的判据 = 三条同源判据，不是 main() 的行数余量）
 *
 * 三行代码共享**同一条**时序契约，而那条契约在两处的注释里已经各自说过一次、且说的是
 * 同一句话（接触阴影那条原文：「判点排在 `runRtgiStartupPasses` **之后**、且与上面 rtao
 * 那一条同一位置的理由逐字相同」）：
 *  ① 判据是**烘焙事实**（`RtgiBake::traceSlots()` 是那次烘焙的产物），排在
 *    `runRtgiStartupPasses` 之前会拿到 nullopt，把"通道选对了且配置正确"误抛成"烘焙没跑"；
 *  ② 必须在 `std::move(graphResult)` **之前**落成局部量 —— 同一个调用里既 move 又读成员
 *    = 吃"实参求值序未指定"，读到的可能是已 move 的对象；
 *  ③ 三枚都只被 `assembleBackEnd` 的实参消费，中间无人读（所以打包没有别名问题）。
 * 把 ①② 收进一个函数体 = 这两条契约从"两段必须同时读对的注释"变成"一个调用点的位置"：
 * 后来人挪其中一枚而漏另一枚的机会没了（要挪就得整段一起挪）。
 *
 * ## 为什么本函数**不**判门
 *
 * 逐字沿用两个 `*OrThrow` 的裁决：`rtaoDecorated` 是图事实、档位来自 `shadowFormPlan`
 * （与图装饰那一份同源，`decorateContactShadowOrThrow` 吃的就是它），两处各读一次
 * `shadowConfig()` 就是两个判点。本函数只做"取图事实 + 调那两个 helper + 把档位一起带出"，
 * 不新增第三个判点。
 *
 * @param graph 编译图产物（🔴 必须在调用方 move 走它**之前**调，见上面契约 ②）
 * @param bake 启动期烘焙（`traceSlots()` = 两枚 TLAS 堆槽的唯一来源；门关时它自己返回 nullopt）
 * @throw std::runtime_error 蕴含关系不满足（逐字同两个 `*OrThrow`：抛并点名，不静默回落）
 */
PostBakeTlasSlots wirePostBakeTlasSlots(const CompiledGraphResult& graph,
	const RtgiBake& bake) {
	// 求值序逐字照搬搬移之前的三行（rtao 先算：它可能抛，抛了就不该再去读 shadow 档位）。
	PostBakeTlasSlots slots{.rtao = rtaoTlasSlotOrThrow(graph.rtaoDecorated, bake)};
	slots.contactShadow = shadowFormPlan(shadowConfig()).contactShadow;
	slots.contact = contactTlasSlotOrThrow(slots.contactShadow, &bake);
	return slots;
}

/**
 * 管线烘焙（C1）之前必须领完的**三组消费者堆槽**（`wirePreBakeConsumerSlots` 的返回载体）。
 * 六枚值共享同一条时序契约，理由全文 → 那个函数的注释块。
 */
struct PreBakeConsumerSlots {
	/** 图事实「实时链是否落图」（🔴 必须在调用方 move 走 graphResult **之前**读，见契约 ②）。 */
	bool rtgiTraceDecorated = false;
	/** 实时 RTGI 的 binding 52 采样槽（门关 = 1×1 fallback 的槽号，仍然有值）。 */
	uint32_t rtgiDiffuseSlot = 0u;
	/** DDGI 体积描述（`rtgi.grid` 的**唯一**一次解析，尺寸往下与消费者槽共用同一份）。 */
	DdgiVolumeDesc ddgiVolume;
	/** 图事实「DDGI 是否落图」（同契约 ②）。 */
	bool ddgiDecorated = false;
	/** DDGI 消费者三枚堆槽（binding 53/54/55）。 */
	DdgiConsumerSlots ddgiSlots;
	/** AO 可见度槽（binding 46）。 */
	uint32_t aoSlot = 0u;
};

/**
 * C1（`bakePipelineEntries`）之前的三组消费者堆槽（一次领完）。
 *
 * ## 为什么这六枚是一句（拆的判据 = 一条共享的时序契约，不是 main() 的行数余量）
 *
 * 三段代码在搬之前各自带一条注释，而三条说的是**同一句话**（原文在两处出现：
 * 「🔴 **必须在 C1 之前领**，与上面 binding 52 同一条时序契约」）：
 *  ① 消费者 `transparent.frag` / `light.frag` 的 binding 46/52/53/54/55 是在 C1 由
 *    `addModelEntry` **烘进 mapping** 的，而 mapping 烘后不能换槽 ⟹ 槽号必须先于 C1 落定；
 *    领晚了不报错，只是条目里指的是另一张图（`ensureAoSlot` 按名缓存，同尺寸/格式返回同槽，
 *    所以"漂"的现场是拿到**不同规格**的那张，静默）。
 *  ② 两枚**图事实**（`rtgiTraceDecorated` / `ddgiDecorated`）必须在这里落成局部量：
 *    `assembleBackEnd` 的实参里有 `std::move(graphResult)`，同一个调用里再读它的成员
 *    = 吃「实参求值序未指定」（那条红线的原文在下面的调用点）。
 *  ③ `ddgiVolume` 全进程只解析**一次**（两处各调 `ddgiVolumeFromRuntime` = 两个 `rtgi.grid`
 *    的解析点，尺寸漂移不响，装配出的图集与消费者槽就会差一档）。
 * 收进一个函数体 = 这三条从"三段必须同时读对的注释"变成"一个调用点的位置"：后来人挪其中
 * 一枚而漏另一枚的机会没了（要挪就得整段一起挪）。形态先例 = 上面 `wirePostBakeTlasSlots`
 * （同一条「main() 贴 120 代码行上限 + 这几行是同一个生命周期阶段」的裁决）。
 *
 * @param graph 编译图产物（🔴 必须在调用方 move 走它**之前**调，见契约 ②）
 * @throw std::runtime_error `ao` RT 创建失败（逐字同搬移之前的 `orThrow`，消息一字未改）
 */
PreBakeConsumerSlots wirePreBakeConsumerSlots(RenderTargetCache& rtCache, Resources& resources,
	Swapchain& swapchain, entt::registry& registry, const CompiledGraphResult& graph,
	const RuntimeConfig& runtime) {
	// 顺序逐字照搬搬移之前的三段（rtgi → ddgi → ao）：三段之间无数据依赖，但 `ddgiSlots` 要读
	// 本函数刚算出的 `ddgiVolume`（契约 ③），而 ao 那枚在最末（它在日志里排在两组之后）。
	PreBakeConsumerSlots out;
	out.rtgiTraceDecorated = graph.rtgiTraceDecorated;
	out.rtgiDiffuseSlot = wireRtgiRealtimeConsume(rtCache, swapchain, registry,
		out.rtgiTraceDecorated, runtime.rtgiRestir);
	out.ddgiVolume = ddgiVolumeFromRuntime(runtime);
	out.ddgiDecorated = graph.ddgiDecorated;
	out.ddgiSlots = wireDdgiConsume(rtCache, resources, registry, out.ddgiVolume,
		out.ddgiDecorated);
	out.aoSlot = orThrow(ensureAoSlot(rtCache, swapchain), "ao RT 创建失败");
	return out;
}

/**
 * 门组合自检（gate_lint 批 §3-C，docs/archive/gate_lint_plan.md）：启动期跑一次全量表。
 * 门在进程内不可变（setDiagnostics 全仓仅此一处运行期调用）→ 结论对全程权威。
 * 时序契约 = compileGraphOrThrow 之后（要图事实）、GPU 大对象装配之前（findings
 * 早于一切渲染日志，先于问题现场）。lint **不阻止启动**（诊断门不该让程序起不来）。
 * @param runtime runtime.lua 产物（headless 消费前提 + meshlet 块生效值，债-106）
 * @param device 设备上下文（staticGraphicsIndirect 能力事实）
 * @param graphResult 编译图产物（passes = 图事实；2026-10-18 刀② 起 lint 只吃图事实——
 *   原 variant 参数 = 配置意图 + 两者交叉校验，随 `RgGraphVariant` 枚举一起删除）
 */
void runGateLint(const RuntimeConfig& runtime, const DeviceContext& device,
	const CompiledGraphResult& graphResult) {
	GateEnv gateEnv;
	gateEnv.headless = runtime.headless;
	gateEnv.staticGraphicsIndirect = device.getDgcSupport().staticGraphicsIndirect;
	// device fault 的 masked 上报是否**真的启用了**（探测事实，fault_poll 的生效前置）
	gateEnv.deviceFaultMasked = device.getDeviceFaultSupport().reportMasked;
	gateEnv.printfBufferSet = printfBufferEnabled();  // 债-140 A2 自证的生效前置（口径在 diagnostics）
	// 三份配置各带一份出厂默认（第二份 = 「只报偏离出厂值的门」的比对基准）；
	// shadow 侧与 diagnostics 侧同为「启动期单例」口径（loadAllConfigs 已回灌），
	// runtime 侧的基准 = `RuntimeConfig{}`（meshlet 块出厂态 assets + shadow_lod = 5，债-106）。
	const auto findings = lintDiagnosticsGates(diagnostics(), DiagnosticsConfig{},
		shadowConfig(), ShadowConfig{}, runtime, RuntimeConfig{},
		graphResult.graph.passes, gateEnv);
	const uint32_t errors = logGateFindings(findings);
	if (auto* logger = RLLogger::getInstance())
		logger->info("gate_lint: {} findings ({} error)", findings.size(), errors);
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
 * MeshletAssembly / RenderBackEnd / GpuProfiler / ImGuiLayer / PickingService / DebugRpcServer），
 * 它们的**声明序就是析构序就是生命周期契约**（AGENTS 生命周期红线：挪进函数 = 函数返回即析构
 * = 帧循环读到已释放的 VA；RenderBackEnd 内部序见其注释）。所以本刀只搬这三段纯装配，
 * 骨架里的 RAII 声明一行都不动 —— 这就是"搬哪个阶段、留哪个在 main()"的依据。
 *
 * @param registry 刚构造好的场景 registry（批量 emplace 每帧 ctx 的唯一落点）
 * @param configs  启动三配置（读 camera / scene / runtime）
 * @param pre      建窗派生量（WindowExtent 初值 + 窗口指针，headless 窗口为空）
 */
void wireStartupContexts(entt::registry& registry, StartupConfigs& configs,
	const PreWindow& pre) {
	// 窗口/应用状态（eventSystem 写）+ 每帧 system 的单例数据（context）：
	// WindowExtent/AppExit（ecs.cppm）、SceneSpin/SceneBounds/ViewProjection（scene.cppm）、
	// FrameDrawList（vkrenderer.cppm，渲染 system 产出、drawFrame 消费）、
	// InputEvents/CameraState（camera.cppm，输入事件流 + 相机自管 level 状态）
	wireWindowContexts(registry, pre);
	registry.ctx().emplace<AppExit>();
	registry.ctx().emplace<Camera>(std::move(configs.camera.camera));
	registry.ctx().emplace<InputEvents>();
	registry.ctx().emplace<InputFilter>();  // Phase 10 调试层输入先手过滤器（imgui 装配；缺省空 = 不过滤）
	registry.ctx().emplace<DebugPanelState>();  // 面板跨帧 UI 态（材质选择器等，10.2c）
	registry.ctx().emplace<CameraState>();
	wireSceneSpinContext(registry, configs.scene);  // SceneSpin（dt 累积 + 帧驱动门）
	registry.ctx().emplace<SceneBounds>();
	registry.ctx().emplace<ViewProjection>();
	registry.ctx().emplace<FrameDrawList>();
	registry.ctx().emplace<NextObjectSlot>();  // Phase 6 instancing：实例矩阵槽分配器
	// SceneEnv（曝光/AO/TAA）+ TaaState；TAA 开关 = aa 三态推导（批 14.6）；
	// directGt = debug-only 门 rtgi.direct_gt（默认 false = 出厂逐位不变，语义 → SceneEnv 字段注释）；
	// aoMode = AO 双通道选路（默认 "ssao" = 出厂逐位不变，施加点随通道走，语义 → AoMode）
	wireSceneEnvContexts(registry, configs.scene, configs.runtime.aaWantsTaa(),
		configs.runtime.rtgiDirectGt, configs.runtime.aoMode);
	// SSR 系数 + 湿面参数（批 15.1 参数面 + 批 15.2 子步 A）：configs/runtime.lua 的 ssr/wet 块 → ctx →
	// 每帧 fill*Params 写 scene data 尾区（湿面本步**零消费者**，写它不改像素，红线 A = regress ab）。
	// 创建期/每帧量的分工与"缺块 = 结构体默认值" → wireTuningContexts 注释。
	wireTuningContexts(registry, configs.runtime);
}

/**
 * IMGUI 调试面板装配 = `main()` 的**调试面阶段之一**（与 wireHotReload / wirePicking 同族）。
 * 三段挂载（consume 挂点 + 帧末钩子 + 参数页构建器）自 main() 逐字搬来，短路顺序与门判据
 * 零变化（门关 / 无窗 / init 失败三条路都不进 if 体 = 与拆前一致降级不崩）。
 * 🔴 `imguiLayer` 本体**留在 main() 声明**（声明序契约 → 调用点注释，此处不复述），
 * 本函数只接它的**引用**做 init + 挂两个钩子 + 装参数页构建器。
 * @param imguiLayer main() 栈上的面板层，本函数就地 init
 * @param registry   场景 registry（写 InputFilter.consume 挂点）
 * @param backEnd    已装配的后端（写 Renderer 帧末钩子）
 * @param pre        建窗派生量（headless 门 + 窗口句柄）
 * @param configs    启动配置（读 runtime 的 uiFont / uiFontSize）
 * @param assetTable 资产表（参数页构建器的第二入参——imgui 层不认识 ECS 与资产表）
 */
void wireImGuiLayer(RGL::ImGuiLayer& imguiLayer, entt::registry& registry,
	RenderBackEnd& backEnd, AppContext& vkInstance, DeviceContext& vkDevice,
	Swapchain& vkSwapchain, const PreWindow& pre, const StartupConfigs& configs,
	AssetTable& assetTable) {
	if (!pre.headless && RGL::diagnostics().imgui && pre.window
		&& imguiLayer.init(vkInstance, vkDevice, vkSwapchain, *pre.window,
			configs.runtime.uiFont, configs.runtime.uiFontSize)) {
		registry.ctx().get<InputFilter>().consume = [layer = &imguiLayer](const void* e) {
			return layer->handleEvent(e);
		};
		backEnd.renderer.setFrameEndHook([layer = &imguiLayer](
			vk::raii::CommandBuffer& cmd, vk::Extent2D extent, vk::ImageView view) {
			return layer->renderFrame(cmd, extent, view);
		});
		// 参数页构建器（10.2b/c）：imgui 层不认识 ECS，页 = buildDebugParamPages(registry, 资产表)
		imguiLayer.setPageBuilder([&registry, &assetTable] {
			return buildDebugParamPages(registry, assetTable);
		});
	}
}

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
 * 刚体物理装配（`main()` 的启动期一格；scene.lua 有 `entities[].physics` 才建）。
 *
 * 时序契约（三条都不是可选的）：
 * ① **实体注册之后**——`RigidBody` 组件由 `registerSceneEntities` 挂在 primitive 上；
 * ② **后端装配之前**——运行时球池实体要进 GpuCull 候选表快照（`assembleBackEnd` 读注册表）；
 * ③ 全部刚体创建失败 = 不留空世界（`physicsSystem` 的门是 "ctx 在不在"，不是配置意图）。
 *
 * @param registry 场景 registry（写 PhysicsWorld / 球池 / PhysicsActions ctx）
 * @param scene    场景配置（只读 `entities[].physics` 判门）
 */
void wirePhysicsScene(entt::registry& registry, const SceneConfig& scene) {
	bool sceneHasPhysics = false;
	for (const auto& ent : scene.entities) {
		if (ent.physics) {
			sceneHasPhysics = true;
			break;
		}
	}
	if (!sceneHasPhysics)
		return;
	auto& physicsWorld = registry.ctx().emplace<PhysicsWorld>();
	const uint32_t bodyCount = registerPhysicsBodies(registry, physicsWorld);
	if (bodyCount == 0) {
		registry.ctx().erase<PhysicsWorld>(); // 全部创建失败 = 门关，不留空世界
		return;
	}
	// 脚本 system（可选）：必须在 registerPhysicsBodies 之后（球池/网格模板就位）、
	// assembleBackEnd 之前（on_start 里 spawn 的实体要进 GpuCull 候选表快照）。
	// 配置点名了脚本却没跑 = 启动期抛（不静默降级成"场景少一座塔"）。
	if (scene.physicsScript.empty())
		return;
	auto& script = registry.ctx().emplace<PhysicsScript>();
	std::string error;
	if (!script.load(scene.physicsScript, registry, physicsWorld, error))
		throw std::runtime_error(fmt::format("physics script '{}': {}",
			scene.physicsScript, error));
	if (const uint32_t slots = registry.ctx().get<NextObjectSlot>().next;
		slots > kSceneMatrixCapacity)
		throw std::runtime_error(fmt::format(
			"physics script spawned entities beyond object matrix capacity ({} > {})",
			slots, kSceneMatrixCapacity));
}

}  // namespace RGL

#ifdef RGL_AFTERMATH
/** 崩溃转储挂钩（自 main() 抽出 = 装配层行数预算，纯搬移零行为变化；编译期开关须早于
 *  任何 device 创建 = 调用点仍在 main() 首行）。 */
void enableAftermath() {
	GFSDK_AFTERMATH_EnableGpuCrashDumps(GFSDK_AFTERMATH_Version_API,
		GFSDK_AFTERMATH_GpuCrashDumpWatchedApiFlags_Vulkan,
		GFSDK_AFTERMATH_GpuCrashDumpFeatureFlags_Default,
		rglAftermathDumpCb, nullptr, nullptr, nullptr, nullptr);
}
#endif

/**
 * 启动流主函数（逐段契约见体内块注释；全景对照 AGENTS.md "main 启动流" 节 /
 * docs/技术概念.md §main 启动流）：
 * 加载四配置（camera/scene/runtime/diagnostics；setDiagnostics 必须先于一切 GPU
 * 对象构造）→ renderGraphSelfCheck（纯 CPU 图算法回归守卫）→ 读 headless 与窗口尺寸 →
 * 建窗（headless 不建 SDL 窗，surface 走 vkCreateHeadlessSurfaceEXT）→ try 内：entt::registry（全部
 * 每帧 context）→ 初始化层 AppContext→DeviceContext（push data 容量契约检查）→
 * Swapchain→Resources→ShaderRegistry → 渲染图配置加载 + compileRenderGraph →
 * IBL 风格契约检查 → 资产四段（A0 内建 cube → A1 解析+顶点 → A2 纹理 → env
 * 上传（全部纹理槽后、管线烘焙前）→ C1 管线条目烘焙 → C2 实体注册 + 矩阵容量
 * 契约 → C3+deferred+DGC+Renderer 装配）→ renderSystem（onFrame DIAG 回调）。
 *
 * 长生命周期对象全部 RAII（按声明逆序析构；RenderBackEnd 内部序见其注释）；
 * 任何启动期错误 = 日志 + return -1。
 * @return 0 = 正常结束（含 RPC `/quit` 触发的干净退出）；-1 = 配置/自检/建窗/图编译/
 *   资产上传/渲染错误
 */
int main() {
#ifdef RGL_AFTERMATH  // 编译期开关：须早于任何 device 创建（Aftermath 文档要求）
	enableAftermath();
#endif
	// 诊断账登记（🔴 第一件事：任何一条退出/崩溃路都要已经能结算，包括配置加载失败）
	RGL::registerDiagnosticReporters(RGL::shutdownLedger());
	// 配置先于窗口：建窗本身要吃配置（headless 决定建不建窗、win_size / show_after 决定尺寸与隐藏）
	auto configsOpt = loadAllConfigs();
	if (!configsOpt)
		return -1;
	auto& configs = *configsOpt;
	// 自检 + 尺寸契约 + 建窗 + 派生量（契约细节见 prepareWindow 注释）
	auto preOpt = prepareWindow(configs);
	if (!preOpt)
		return -1;
	auto& pre = *preOpt;

	try {
		entt::registry registry;
		// 阶段：registry 每帧 context 装配（WindowExtent/AppExit/SceneSpin/SceneEnv/TaaState/
		// SsrTuning/WetTuning/RenderOrigin + 一批空 ctx）。为什么这段能搬、RAII 声明段不能搬
		// → wireStartupContexts 注释。
		wireStartupContexts(registry, configs, pre);

		AppContext vkInstance(pre.window.get(), pre.headless);
		// 第二参 = diagnostics.fault_poll（masked fault 轮询门）。🔴 传的是**门**不是"驱动支持"：
		// 启用 deviceFaultReportMasked 后驱动可以内部恢复故障而不报 device lost，默认不开。
		// 第三参 = runtime.rtgi.enabled（RTGI 设备创建期门）。同样🔴 传的是**门**不是"驱动支持"：
		// 门不开时一个 RT 扩展都不启用、一个 RT 特性结构都不链接（出厂设备形态与"RT 代码不存在"
		// 逐位相同）；门开而能力不齐 = 整体不启用，判定与三种形态的日志见 features.cppm / vkdevice.cppm。
		DeviceContext vkDevice(vkInstance, diagnostics().faultPoll, configs.runtime.rtgiEnabled,
			configs.runtime.rtgiReference);
		checkPushDataLimits(vkDevice);
		// 末位 = 内部渲染分辨率倍率（批 14.3，默认 1.0 = 交付路径逐位不变）
		Swapchain vkSwapchain(vkDevice, pre.window.get(), pre.headless, pre.headlessW,
			pre.headlessH, configs.runtime.presentMode, configs.runtime.renderScale);
		wireRenderExtentContext(registry, vkSwapchain);  // 渲染尺寸进 registry + 口径日志
		// heap 容量为固定裕量（与场景内容解耦，批次 3 E1.3）：CPU 解析模型不再需要
		// 先于 Vulkan 初始化
		Resources vkResources(vkInstance, vkDevice, vkSwapchain);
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
		RtgiBake rtgiBake(vkDevice, vkResources);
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
		// 管线表（Phase 4 批次 2：ShaderRegistry，零 entt）：规格来自 configs/scene.lua；
		// 条目全按需建（画不画 = entity 有无，数据驱动）——模型条目 C1 期 addModelEntry、
		// 内建 cube 条目 cube 资产上传后 addCubeEntry、天空盒/光源条目各自前提满足时建。
		// 先于 Renderer 构造（Renderer 持引用）
		ShaderRegistry shaderRegistry(vkDevice, vkResources, sceneData, env, assetTable, configs.scene.pipelines);
		// Phase 6 批次 3：渲染意图图 = configs/render_graph.lua（选路见下）；
		// compileRenderGraph 校验 + barrier 布局链推导，任何图错误启动期
		// 报错退出（Renderer 构造校验器兜底执行器可解析性）。
		// 选路（2026-10-18 图变体收敛刀②）：文件有 attachments/passes = 自定义图，
		// 否则 = 内建 deferred；variant 枚举与 forward 图本体已删（docs/archive/图变体收敛_plan.md）。
		// 批 14.6：TAA 图形态与 FSR 开关都是 aa 三态推导（原 scene.taaEnabled / fsr_upscaler
		// 键已删）；velocityField 是纯派生件，唯一置点 = 解析期 `deriveVelocityField`
		// （`aa=fsr` 或 `rtgi.nrd_shape`，两条来源）。
		// 批 15.1 前半：四个图形态开关（taa/velocity/fsr/ssr）改由 configs.runtime 一次传入
		// （派生点搬进 compileGraphOrThrow，见其函数头注释）。
		auto graphResult = compileGraphOrThrow(configPath("render_graph.lua").c_str(), configs.runtime);
		// 图来源/规模观测（排"配置没生效"类问题：pass 数与 configs/render_graph.lua 对账）
		if (auto* logger = RLLogger::getInstance())
			logger->info("RenderGraph: {} attachments / {} passes compiled",
				graphResult.graph.attachments.size(), graphResult.graph.passes.size());
		// 门组合自检（gate_lint 批，docs/archive/gate_lint_plan.md §3-C）
		runGateLint(configs.runtime, vkDevice, graphResult);
		// Renderer 构造下移至 deferred G-buffer RT / light 管线就绪之后（deferred 模式需在构造前
		// addLightEntry 供 Renderer 取 light 管线下标）；compiledGraph 此时保持存活（下方 move 进 Renderer）

		// Phase 5.5 契约检查（validateEnvironmentContract）已随刀②.2 删除——它吃的
		// styles 表与三条 forward 规格同刀消失（tombstone → main.cppm）。

		// CPU 解析 + GPU 上传 + 纹理 + ECS 注册：资产数据（buffer/slot/三角形数/管线条目引用、
		// 纹理资产、材质资产）全部在 Resources 资产表（初始化层 owner，生命周期不依赖
		// main 作用域——TexturePool 局部对象 UAF 教训，docs/archive/heap_texture_research.md §12.6/§12.7）
		// Phase 6 批次 5：scene.lua entities 列表 = 场景构成数据源（画不画 = entity 有无，
		// ECS 规范 3；缺段兼容合成见 scene_config loader）。三段时序：A 解析 + GPU 上传
		// 全部模型（顶点/纹理槽按段分配）→ B env 上传（**调用序契约 = 管线烘焙前**，
		// env 纹理仍走纹理段，白纹理首槽由段首固定校验）→ C 管线烘焙
		// + ECS 注册。CPU 解析产物（GltfModel）活到 C（unique_ptr 稳定地址）；资产数据
		// （buffer/slot/纹理/材质）全部在 Resources 资产表（初始化层 owner——TexturePool
		// 局部对象 UAF 教训，docs/archive/heap_texture_research.md §12.6/§12.7）
		auto assets = uploadModelAssets(vkDevice, vkResources, samplers, assetTable, configs.scene,
			configs.runtime.meshletAssets, meshletAssets, meshletGeometry);
		// RTGI 批 1 刀 5b：门开才真的建加速结构（门关一行都不执行）。这次真实调用是
		// docs/rtgi批1_加速结构装配.md §6b 那条 M3 缺口的堵法——"扩展照 push 而特性结构不链"在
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
		// C1 之前必须领完的三组**消费者堆槽**（实时 RTGI binding 52 / DDGI binding 53-54-55 /
		// AO binding 46）+ 两枚图事实 + DDGI 体积描述。三条时序契约（① 早于 C1 的 mapping 烘焙、
		// ② 图事实必须先于 `std::move(graphResult)` 落局部、③ `rtgi.grid` 全进程只解析一次）
		// 的完整论述在 `wirePreBakeConsumerSlots` 文件头（本段自 `main()` 抽出：`main()` 贴
		// 120 代码行上限，而这几行是同一个生命周期阶段，先例 = 下面 `wirePostBakeTlasSlots`
		// 那条同一条理由）。门关档各枚的回落形态（1×1 占位图 / 零 buffer）也在那边。
		const auto [rtgiTraceDecorated, rtgiDiffuseSlot, ddgiVolume, ddgiDecorated, ddgiSlots,
			aoSlot] = wirePreBakeConsumerSlots(rtCache, vkResources, vkSwapchain, registry,
				graphResult, configs.runtime);
		// C1：管线条目烘焙（per **unique 模型**——instancing 共享条目；addModelEntry
		// 按 (规格,顶点 slot,纹理 slot) 组合去重兜底）
		bakePipelineEntries(assets, configs.scene, shaderRegistry, vkResources, samplers,
			assetTable, rtCache, rtgiDiffuseSlot, aoSlot, ddgiSlots);
		// 克隆管线条目（Phase 10 批 10.5 picking / 10.7 highlight）：契约与门控见 helper
		// 注释；自 main() 抽出（★0-b2 装配层行数预算，纯代码搬移零行为变化）。
		addDiagnosticCloneEntries(shaderRegistry);
		// 簇化轴 ★1-a1ii-α：影子叠加装配（描述符接线 + 条目烘焙，顺序契约内聚在 helper）。
		// 时序 = 克隆段之后（picking/highlight 重放天然跳过）且先于 assembleBackEnd（GpuCull
		// 条目数快照 = 容量语义，多几条无害）。门关 = 两步各自首行早退（零条目零日志）。
		// ★1-a2-i / ★M-1a：返回装配持有者（🔴 所有权在装配层，声明序 = 本行 = backEnd 之前
		// ⟹ 析构序在其后；两格各持 GPU buffer，Renderer 只持裸指针，块尾析构 = 帧循环读到已销毁的 VA）。
		auto meshletAssembly = wireMeshletOverlay(vkResources, vkDevice, meshletGeometry, assets,
			configs.scene, shaderRegistry, assetTable, samplers, rtCache, configs.runtime, sceneData);
		// C2/C2b：场景实体注册（模型/cube/灯）+ 实例矩阵槽容量契约
		registerSceneEntities(registry, assets, configs.scene, vkResources, assetTable, shaderRegistry);
		// 刚体物理（scene.lua 有 entities[].physics 段才建）：世界住 registry ctx，
		// 生命周期随 registry（无 GPU 资源）。时序三条 → wirePhysicsScene 头注释。
		// 旧场景（无 physics 段）连 PhysicsWorld 都不 emplace ⟹ 帧循环里的两个 physics
		// system 首行早退，零行为变化。
		wirePhysicsScene(registry, configs.scene);
		// 簇化轴 ★1-a1i + ★1-a1ii-β-1：簇区间表装配 + 原位取代开关落地（**必须在实体注册之后**——
		// 两步都读 MeshRef，且开关的逐资产对账要读区间表；顺序契约内聚在 helper）。门关 = 两步
		// 各自首行返回，ctx 不建条目 ⟹ scene data 尾区 @724224 全 0（逐位不变）。
		// ★1-a2-i：扫出来的剔除项表就地交给 cull 服务（cullBase 与 items 同生共死）；
		// ★M-1a：第四步就地建 MDI 行表载体（容量读的是本函数 emplace 的选级表 = 生效事实）。
		wireMeshletPostRegistration(registry, assets, meshletAssets, assetTable, shaderRegistry,
			vkResources, configs.runtime, vkDevice, meshletAssembly);

		// 启动期**光追离线 pass 的依赖序**（TLAS 装配 → 探针 → 网格烘焙 → GT → 表面探针
		// 阶段 1/2/3 → GT 表面档）。自本函数搬出：`main()` 实测 120/120 代码行贴线，而这一串
		// 是一个完整的生命周期阶段，五条时序契约现在集中在 `runRtgiStartupPasses` 的文件头
		// （纯搬移零行为变化；门判据除两条 rtgiEnabled 外各自住在 run* 内）。
		runRtgiStartupPasses(vkDevice, vkResources, rtAssembly, registry, assetTable, configs,
			rtgiProbe, rtgiBake, rtGt, rtGtSky, rtGtBounce, rtGtPixel, rtgiSurfaceProbe,
			rtgiSurfaceBake);

		// 烘焙之后的**两枚 TLAS 堆槽 + 接触阴影档位**（rtao / 债-178 接触阴影）。三条同源判据
		// ——判据是烘焙事实（必须排在 `runRtgiStartupPasses` 之后）、必须在下面
		// `std::move(graphResult)` **之前**落成局部量、只被 `assembleBackEnd` 消费——
		// 的完整论述在 `wirePostBakeTlasSlots` 文件头（本段自 `main()` 抽出：`main()` 贴
		// 120 代码行上限，而这三行是同一个生命周期阶段，先例 = 上面 `runRtgiStartupPasses`
		// 那条同一条理由）。门关 = 三枚各 nullopt / off，四枚截图锚逐位不变。
		const PostBakeTlasSlots postBakeSlots = wirePostBakeTlasSlots(graphResult, rtgiBake);

		// C3 GPU culling 候选表 + GpuCull + deferred G-buffer/HDR + DGC + Renderer
		//（装配时序契约见 assembleBackEnd 接口注释；graph 在此 move 进 Renderer）
		// 🔴 末位实参 = 实时链 trace 的资源来源：门关传 nullptr（computeRegistry 恒空 = 出厂图
		// 无 compute pass = 四枚截图锚逐位不变）。门开传 &rtgiBake —— 它的**声明序在本行之前**
		// （见上面 `RtgiBake rtgiBake` 那行的生命周期红线注释），逆序析构因此是"先毁 backEnd
		// （含 computeRegistry 含节点体）、后毁烘焙"，正是 `RtgiRealtime` 要求的方向。
		// 这里传的是**配置门**（rtgiRealtime），而"图里到底有没有这条 pass"由 graphResult 带出
		// （`rtgiTraceDecorated`）——两者不一致时装饰器早就拒启动了（decorateRtgiTraceOrThrow），
		// 所以到得了本行的只有"门关"与"门开且已落图"两种。
		auto backEnd = assembleBackEnd(vkDevice, vkSwapchain, vkResources, sceneData, samplers, env, rtCache, assetTable, shaderRegistry,
			std::move(graphResult), registry,
			// 批 14.6：FSR 开关 = aa 三态推导（原 fsr_upscaler 键已删）；两枚调参留在 fsr 块
			configs.runtime.aaWantsFsr(), configs.runtime.fsrTemporal, configs.runtime.fsrJitter,
			rtgiTraceDecorated ? &rtgiBake : nullptr,
			// ReSTIR DI Stage 4b 的 TLAS 来源：门是 **rtgi.enabled**（不是 rtgiTraceDecorated）。
			// DI 与实时 GI 两条子系统独立；`rtgi.di=true` 而 `rtgi.enabled=false` 已在
			// `decorateRtgiDiOrThrow` 拒启动，这里再传 nullptr = 装配缺陷（assembleRtgiDi 会抛）。
			configs.runtime.rtgiEnabled ? &rtgiBake : nullptr,
			// 实时 RTGI 的 binding 52 采样槽（与 bakePipelineEntries 同一个槽号——light 与
			// transparent 条目吃同一组堆槽，36..45 / 48..51 同先例）
			rtgiDiffuseSlot, configs.runtime.rtgiHistoryFix, configs.runtime.rtgiSkyNee,
			// ReSTIR GI 第 1 段门（与图侧 decorateRtgiTraceOrThrow 同一个配置源）+ 候选数 K
			//（合法域判点在 RtgiRestirInit，这里只透传）。
			configs.runtime.rtgiRestir, configs.runtime.rtgiRestirCandidates,
			// 第 3 段（同帧空间重采样）门 + 时域窗长。🔴 与图侧 decorateRtgiTraceOrThrow 吃的
			// 是同一份配置（各读各的 = 两条路可以各自认为该自己上）；窗长的合法域判点在
			// RtgiRestirTemporal，这里只透传。
			configs.runtime.rtgiRestirSpatial,
			// spatial 的**邻居图案**两枚（默认 2 / 32 = 规格 §5.2 的默认档）。🔴 与窗长同一条
			// 纪律：不是图门（不新增 pass/附件，改的是那条 pass 采哪些邻居），读它的只有节点体
			// 一条路；合法域判点在 RtgiRestirSpatial，这里只透传。⚠ 旧的整数 3×3 档**不能**用
			// 8/1 配回来（归一化表乘 1 全部截成 0），理由 → `rtgiRestirSpatialSamples` 声明处。
			configs.runtime.rtgiRestirSpatialSamples, configs.runtime.rtgiRestirSpatialRadius,
			configs.runtime.rtgiRestirHistory,
			// NRD 形状去噪尾门（`rtgi.nrd_shape`）。🔴 同上：与图侧 decorateRtgiTraceOrThrow /
			// decorateRtgiTracePass 吃同一份配置，注册与插 pass 不同源 = 执行器构造期 throw。
			configs.runtime.rtgiNrdShape,
			// 真 NRD 门（`rtgi.nrd_external`）：图侧与装配侧同一个配置源。门开时用 adapter /
			// external / external_unpack 替换自研 tail；RGL_NRD=OFF 的构建里节点体不存在，
			// 门开会被 `assembleRtgiTrace` 的编译期条件挡下（见该处注释）。
			configs.runtime.rtgiNrdExternal,
			// ReSTIR DI Stage 2 门（`rtgi.di`）：只控制独立灯 buffer 的分配/每帧更新；本刀
			// 无 shader 消费者。门关 = 零分配。与图侧没有关系（不新增 pass/附件）。
			configs.runtime.rtgiDi,
			// DI 的**非默认档**（默认 false = 规格默认 mode）：pairwise MIS 选 spatial 的归一化
			// mode。它不改图。
			configs.runtime.rtgiDiPairwise,
			// `ao.mode = "rtao"` 的 TLAS 堆槽（ssao 档 = nullopt = 建 `ao` 条目，SSAO 那份 SPV）。
			// 🔴 上面那个 `std::move(graphResult)` 之后**不许**再读 graphResult 的成员（实参求值
			// 序未指定），所以本参数用上面落好的局部量算出的 `postBakeSlots.rtao`，不在这里现取图事实。
			postBakeSlots.rtao,
			// DDGI 要读的烘焙产物（TLAS / 颜色表 / 天空表）。🔴 门是 **`rtgi.enabled`**，不是上面
			// 那个 `rtgiTraceDecorated`（实时链的门 = `rtgi.realtime`）：两条蕴含不同，共用一个
			// 指针会让 `rtgi.realtime=false` + `gi_source="ddgi"` 被拒启动并**指错门**（实测：
			// 消息说 rtgi.enabled=false，而配置里它是 true、烘焙日志也在）。逐字同上面
			// rtaoTlasSlot 那条「实参求值序」的理由——本行读的也是先落好的配置量，不读 graphResult。
			configs.runtime.rtgiEnabled ? &rtgiBake : nullptr,
			// DDGI（M1-B）三件套：消费者堆槽 + 体积描述 + 图事实。三者都在 `std::move(graphResult)`
			// **之前**落好的局部量里（同上面 `postBakeSlots.rtao` 那条实参求值序的理由）。
			ddgiSlots, ddgiVolume, ddgiDecorated,
			// 债-178 接触阴影的**档位**与 TLAS 堆槽（门关 = off + nullopt = 不建 `contact_shadow`
			// 条目）。求值序的理由逐字同上面 `postBakeSlots.rtao` 那一条（读的是先落好的局部量）。
			postBakeSlots.contactShadow, postBakeSlots.contact,
			// 降噪尾的 4 枚可调常数（`rtgi.denoise`，2026-11-17）。**必须显式传**：签名末尾那个
			// `= {}` 只是"默认值尾巴之后还得有默认值"的语法要求，省略它 = 悄悄跑在默认档上，
			// 而本刀的存在理由就是"扫参要能落到引擎里"。它不改图形态（不新增 pass/附件），
			// 与上面那几枚 restir 调参同一条"装配层只透传、不判断"的纪律。
			// ⚠ 本参数 = **起跑快照**：`assembleBackEnd` 拿它装活值载体（`RtgiDenoiseLive`，
			//   emplace 进 ctx），此后权威值是那份活值——`wireHotReload` 的 runtime.lua 回调写它、
			//   两条尾每帧读它 ⟹ 扫一档不必重启（2026-11-17 热载这一刀）。
			configs.runtime.rtgiDenoise,
			// 自研尾分通道档门（`rtgi.nrd_split_tail`，P2a）。🔴 排在**最末**而不是插进上面那串
			// bool：那串全是 bool，中间插一格而漏改一处调用点 = 编译器不响、`rtgiDi` 拿到本门的值
			// （理由 → 声明处那条 ⚠）。与图侧 decorateRtgiTracePass 的末实参同一个配置源。
			configs.runtime.rtgiNrdSplitTail);
		// 簇化轴 ★0.5-b2 / ★1-a2-i / ★M-1b：「Renderer 装配后挂」三连（coplanar 双臂 INFO +
		// 逐簇剔除生效档 + MDI 行表载体指针；顺序契约与各自早退口径 → main:meshlets 定义处）。
		// 🔴 必须在 assembleBackEnd 之后（Renderer 已构造，与 wireMeshletOverlay 的「之前」
		// 契约互补）。门关 = 零调用零日志；门开 = INFO 打印生效档（四臂假绿的第二道机器护栏）。
		wireMeshletRendererServices(registry, backEnd.renderer, configs.runtime, meshletAssembly);

		// RTGI 逐帧 refit TLAS（门 `rtgi.dynamic_tlas`，默认关）：同「装配后挂」惯例，必须在
		// `assembleBackEnd` 之后。门关 = 首行早退零日志（`Renderer::tlasRefit` 恒 nullptr ⟹ 帧首
		// 零命令零分配，四枚截图锚的前提）；门开而蕴含不满足 = 抛并点名（不静默回落）。
		wireRtgiDynamicTlas(registry, backEnd.renderer, configs.runtime, vkDevice, rtAssembly);

		// Phase 9.2：GPU 时间戳会话（声明序在 backEnd/vkDevice 后 = 析构序其先，
		// query pool 不越过 device 生命周期——GPU 资源所有权规则；profiler=0 /
		// 校准扩展缺位 = 内部不建 pool，钩子全早退）
		GpuProfiler gpuProfiler(vkDevice);
		bindGpuProfiler(&gpuProfiler);

		// Phase 10 批 10.1：IMGUI 调试面板（docs/archive/phase10_plan.md §4）。装配门 = 有窗 &&
		// diagnostics.imgui（headless 天然关）；声明序在 backEnd 之后 = 析构序其先
		//（后端 shutdown 需 device/swapchain 存活）。init 失败 = 日志 + 无 UI 继续（降级不崩）。
		// 挂载点两处：InputFilter.consume（事件先手，WantCapture 门）+ Renderer 帧末扩展段
		//（UI 渲染段，布局推进由执行器负责，契约见 setFrameEndHook 注释）。
		// 本行只留声明（析构序契约），init + 两个钩子 + 参数页构建器在 wireImGuiLayer。
		RGL::ImGuiLayer imguiLayer;
		wireImGuiLayer(imguiLayer, registry, backEnd, vkInstance, vkDevice, vkSwapchain,
			pre, configs, assetTable);

		// 配置热重载（Phase 10 批 10.3）：门 = diagnostics.config_reload（默认关）；
		// 挂 ConfigReloadHook 由 renderSystem 帧边界轮询源 configs/。独立于 imgui 门。
		wireHotReload(registry);
		// shader 热重载（Phase 10 批 10.4）：门 = diagnostics.shader_reload（默认关）；
		// 复用同一 ConfigReloadHook 帧边界挂点（组合追加）。需 backEnd 已装配（waitForIdle/DGC）。
		wireShaderHotReload(registry, shaderRegistry, backEnd);

		// GPU id 点选（Phase 10 批 10.5）：门 = diagnostics.picking（wirePicking 内部
		// 判，关 = nullptr 零装配）。声明序在 backEnd 后 = Renderer 持裸指针存活契约；
		// 声明序在 registry 块内其后 = 逆序析构先释放服务再毁 registry ctx 闭包。
		auto pickingService = wirePicking(registry, vkResources, rtCache, backEnd.renderer);

		// HTTP POST RPC 调试通道（Phase 10b 批 11b.2，docs/archive/phase10b_plan.md）：门 =
		// diagnostics.rpc（默认关；与 imgui 门独立，headless 也可用）。门关 / bind 失败
		// 都降级 nullptr。声明序在 registry/assets/backEnd 之后 = 析构序其先 →
		// try 块退出（帧循环已结束，configReloadTick 不会再跑）时 ~DebugRpcServer =
		// stop() 收口：关监听线程、在途请求全 503，闭包里的裸服务指针绝不越权。
		auto debugRpc = wireDebugRpc(registry, assetTable, backEnd.renderer, configs.runtime);

		/**
		 * DIAG（可见窗 fault 排查）每帧回调：隐藏窗启动、frame == showAfter 时
		 * SDL_ShowWindow（恰好一次）——若显示瞬间开始 fault = present/合成期状态
		 * 触发；若全程不 fault = 可见性非根因。headless 或 showAfter < 0 时为空
		 * 回调（正常路径零变化）。
		 */
		auto onFrame = makeDiagShowWindowCallback(pre);
		// ===== 批 9.5 观测：启动基线两行（显存账 + shader object 条目账）=====
		// 动机与口径见 logStartupBaseline 注释（纯读统计，不改任何状态）。
		logStartupBaseline(vkResources, shaderRegistry, assetTable);

		auto renderResult = RGL::renderSystem(registry, backEnd.renderer, assetTable, onFrame);
		exitDiagnostics();
		if (!renderResult) {
			auto* logger = RLLogger::getInstance();
			if (logger) logger->error("错误: {}", renderResult.error().describe());
			return -1;
		}
	} catch (const std::exception& e) {
		RGL::profilerDump();  // 异常路径也收口（RAII 已展开，帧内记录完整）
		auto* logger = RLLogger::getInstance();
		if (logger) logger->error("错误: {}", e.what());
		return -1;
	}
	return 0;
}
