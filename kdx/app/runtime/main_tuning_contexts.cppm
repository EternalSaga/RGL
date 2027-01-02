module;
module main:tuning_contexts;
import kdxentt;
import kdxglm;

/**
 * main 的**调参上下文映射分区**（`main:tuning_contexts`，方案 A 自 `main:scene_world` 拆出）。
 *
 * ## 这条缝按什么切
 * 职责边界 = 「配置 → registry 的每帧调参 ctx」这一跳，与 `main:scene_world` 的「单个场景
 * 世界装配 + 帧循环」（窗口/设备/交换链/图/渲染器/资产上传）失效形态不重叠：本文件坏 =
 * 系数/门位映射错（画面参数漂/回显缺失），scene_world 坏 = 装配顺序/生命周期。它也不持有
 * 任何 GPU 对象，只写值类型 ctx。直接触发条件 = `main:scene_world` 原本正好 500/500 代码行
 * 贴线，方案 A 需要让 `RtgiGridTuning::emissiveFixtureLights` 与灯具点光导出吃同一条纯函数
 * 判据（多一行即 501）⟹ 按项目硬规矩把本就独立成段的 `wireTuningContexts` 整体拆出（不压
 * 行数、不塞进职责不符的模块）。
 * 搬移是纯的（函数体与注释逐字不动，仅把原文的「抽 helper 守 main 120 行」说明保留）；
 * 生产点 = `main:scene_world` 调用 `wireTuningContexts(registry, configs.scene, configs.runtime)`。
 */
import kdxstd;
import scene_context;  // SsrTuning / WetTuning / WaterTuning / MaterialEpoch / RtgiGridTuning / RenderOrigin
import scene_config;   // SceneConfig / shouldExportEmissiveFixtureLights
import runtime_config; // RuntimeConfig（ssr/wet/water/rtgiGrid/coordinateRebase）
import kdxlogger;

namespace Knodax {

/**
 * SceneEnv 上下文（scene.lua 的 exposure / aoStrength / TAA 族）写进 registry（装配期一次）。
 * TAA 运行参数（feedback / jitterScale / motionCompensation）搭 SceneEnv 同路，imgui 参数页
 * 可调（同 aoStrength 先例）。`taaEnabled` 只是**每帧抖动**开关，**图形态**由
 * compileGraphOrThrow 的 `aa.taa` plan 落不落图决定。
 *
 * 纯搬移自 `main:scene_world`（阶段 4 切片 2 给训练图调用加参数后该文件 502/500 贴线）：
 * 判据 = 职责边界（配置值 → registry ctx 映射），本分区本来就是这一族；函数体逐字不动。
 * @param rg 场景 registry（ViewProjection 等基础 ctx 已 emplace）
 * @param scene configs/scene.lua 产物
 * @param taaEnabled 调用点传 `configs.runtime.aaWantsTaa()`（批 14.6 三态推导）
 * @param directGt 调用点传 `configs.runtime.rtgiDirectGt`（debug-only 门 `rtgi.direct_gt`）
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
	env.taaJitterOnlyPeriod = scene.taaJitterOnlyPeriod;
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
 * 纯搬移自 `main:scene_world`（该文件实测 500/500 代码行贴线，批 3B 的 SSGI 消费门要加
 * 一行）；判据 = 职责边界——本分区本来就是「配置值 → registry ctx 映射」，SceneSpin /
 * SceneLightClock 是同一族的两个值类型 ctx，与 main:scene_world 的世界装配/帧循环不同轴。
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
	// 让主表面自发光抑制与灯具点光导出同源（不是两处各自读配置）：判定口径 =
	// `shouldExportEmissiveFixtureLights`（纯烘焙模式 rtgi.realtime=false 不导出点光 ⟹ y=0）。
	rg.ctx().emplace<RtgiGridTuning>(RtgiGridTuning{
		.aabbMin = {runtime.rtgiGridAabbMin[0], runtime.rtgiGridAabbMin[1],
			runtime.rtgiGridAabbMin[2]},
		.aabbMax = {runtime.rtgiGridAabbMax[0], runtime.rtgiGridAabbMax[1],
			runtime.rtgiGridAabbMax[2]},
		.res = {runtime.rtgiGridRes[0], runtime.rtgiGridRes[1], runtime.rtgiGridRes[2]},
		.consume = false,
		.emissiveFixtureLights = shouldExportEmissiveFixtureLights(scene.emissiveFixtureLights,
			runtime.rtgiRealtime)});
	// 渲染原点（相对坐标批 3 装配置门；批 5 第 1 刀起 position 由 projectionSystem 每帧写）：
	// 这里**只搬配置门**，一个数都不算。门关（需显式 `rebase = false`）= position 恒 (0,0,0)
	// ⟹ toRelative 减法恒等 ⟹ 逐位不变；门开（**出厂默认**）= projectionSystem 把相机位置
	// snap 到级联纹素粒度（粒度 NaN 才抛错拒跑）。
	// 它是 **渲染这一个消费者的参数**，不是引擎级全局原点（→ scene_context 的 RenderOrigin 注释）。
	rg.ctx().emplace<RenderOrigin>(RenderOrigin{.enabled = runtime.coordinateRebase});
	// 阶段 1B：dev-only 固定 FSR frameTimeDelta 门（0 = 墙钟）；SceneEnv 是已 emplace 的
	// 每帧配置 ctx，`wireFsrTunables`（main:scene_fsr）与 readback manifest 都从它读同一份值。
	rg.ctx().get<SceneEnv>().fsrFixedFrameTimeMs = runtime.fsrFixedFrameTimeMs;
	// 门开态的**回显行**（门关一行都不打 = 出厂日志逐字不变）。为什么必须有它：配置覆写器的写后
	// 读回只证明「文件里是 true」，证明不了「引擎按这个值跑」；而「键没被读到」与「原点恒零」两种
	// 失效在图像上都长得像绿（同 `shadow: mode=` / `csm.force_cascade=` 两条回显的既有纪律）。
	// 消费方 = `imgqa shadow-edge-rebase` 的 G3 第 4 查。
	if (auto* l = runtime.coordinateRebase ? KDXLogger::getInstance() : nullptr)
		l->info("coordinate.rebase = true（原点每帧 snap 到级联纹素粒度；算不出即拒启动）");
}

}  // namespace Knodax
