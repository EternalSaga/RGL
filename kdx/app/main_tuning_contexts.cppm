module;
#include <entt/entt.hpp>  // entt::registry（ctx 写入；不碰视图）
#include <glm/glm.hpp>    // glm::dvec3（RtgiGridTuning AABB 成员初始化）
module main:tuning_contexts;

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
import main;  // 分区 impl 单元显式 import 主接口（clang 不给隐式）
import kdxstd;
import scene_context;  // SsrTuning / WetTuning / WaterTuning / MaterialEpoch / RtgiGridTuning / RenderOrigin
import scene_config;   // SceneConfig / shouldExportEmissiveFixtureLights
import runtime_config; // RuntimeConfig（ssr/wet/water/rtgiGrid/coordinateRebase）
import kdxlogger;

namespace Knodax {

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
	// 门开态的**回显行**（门关一行都不打 = 出厂日志逐字不变）。为什么必须有它：配置覆写器的写后
	// 读回只证明「文件里是 true」，证明不了「引擎按这个值跑」；而「键没被读到」与「原点恒零」两种
	// 失效在图像上都长得像绿（同 `shadow: mode=` / `csm.force_cascade=` 两条回显的既有纪律）。
	// 消费方 = `imgqa shadow-edge-rebase` 的 G3 第 4 查。
	if (auto* l = runtime.coordinateRebase ? KDXLogger::getInstance() : nullptr)
		l->info("coordinate.rebase = true（原点每帧 snap 到级联纹素粒度；算不出即拒启动）");
}

}  // namespace Knodax
