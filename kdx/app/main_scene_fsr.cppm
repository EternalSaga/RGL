module;

/**
 * 入口模块 main 的分区（`main:scene_fsr`）——**FSR 装配接线**这一族：生效判据
 * （`computeFsrUsable`）、装配侧申报与抖动（`wireFsrAssembly` / `wireFsrJitter`）、
 * TAA 与 FSR 时域互斥（`resolveFsrTemporal`）、阶段 5 五枚运行期旋钮活值载体
 * （`wireFsrTunables`）。
 *
 * ## 这条缝按什么切（判据 = 职责，不是行数）
 * 本单元回答「FSR 这一路接不接、申报什么、时域要不要关」，输入是设备能力 + 图事实 + 配置，
 * 输出是 `fsrUsable` / SceneEnv 两枚申报位 / 抖动周期。`main:scene` 的 `assembleBackEnd`
 * 回答「按依赖序装配对象」，失效形态是悬空引用与构造期 throw。把 FSR 接线整体拆走，
 * `main:scene` 的 `assembleBackEnd` 只留一行调用（`wireFsrAssembly`）。
 * 触发条件 = 2026-12-28 主接口拆片后 `main:scene` 代码行涨到 503 > 500（新增 `import :contract_*`
 * 分片），按项目硬规矩找职责缝拆出，不压行数。
 */
module main:scene_fsr;

import kdxentt;
import kdxstd;
import kdxlogger;
import vk_device;
import vk_swapchain;
import scene_context;
import taa_jitter;
import render_graph;
import runtime_config;  // FsrTuning / FsrTunablesLive（阶段 5：fsr 块五枚运行期旋钮活值载体）

namespace Knodax {

/**
 * 阶段 5 第一步：FSR 五枚运行期旋钮的**活值载体**（唯一实例，emplace 进 registry.ctx()）。
 *
 * 为什么走 `shared_ptr` 载体（同 `RtgiDenoiseLive` 先例）：这五枚是每帧写进 CB/各 pass push
 * 的调参（不改图形态），runtime.lua 热重载回调只拿得到 registry ⟹ 载体必须住 ctx；同一个
 * shared_ptr 递给 `UpscaleOwnRuntime`（每帧 build 前同步进常量块）与 `/state`（fsr.tunables
 * 申报值 = 生效值）。缺 `fsr.tunables` 表/缺字段时 `fsrTuning` 已是 `FsrTuning{}`（vendor 基线），本条不填默认数。
 * @param registry   场景 registry（ctx 活值载体落点）
 * @param fsrTuning  启动期配置快照（`RuntimeConfig::fsrTuning` 原样透传）
 * @return 活值载体 shared_ptr（同一实例交给 `registerFsrBody`）
 */
std::shared_ptr<FsrTunablesLive> wireFsrTunables(entt::registry& registry, FsrTuning fsrTuning) {
	const float fixedFrameTimeMs = registry.ctx().get<SceneEnv>().fsrFixedFrameTimeMs;
	auto live = std::make_shared<FsrTunablesLive>(
		FsrTunablesLive{.value = fsrTuning, .fixedFrameTimeMs = fixedFrameTimeMs});
	registry.ctx().emplace<std::shared_ptr<FsrTunablesLive>>(live);
	return live;
}

/**
 * 批 14.5 第四批：把「抖动要不要开、序列周期是多少」写进 SceneEnv（抽函数控复杂度）。
 *
 * ⚠ 相位数**必须用与上采样节点体完全相同的两个尺寸**算：自家 8 节点体与 `FsrPassBody`
 * 构造传的都是 `swapchain.getRenderExtent()` / `swapchain.getExtent()`（fsr_body.cppm /
 * upscale_own_record.cppm），vendor 内部拿同一对尺寸自己算
 * `JitterSequenceLength()`（`ffx_fsr3upscaler.cpp:1010`）。
 * 两边不一致 ⟹ shader 里的历史寿命衰减按错的周期算，**不报错、不崩，只是糊得没道理**。
 * 这也是把这两行放在装配层、而不是塞进 taaSystem 的理由：尺寸来源只有一处，且 ecs
 * 不许 import FSR 模块（分层红线）。
 */
void wireFsrJitter(entt::registry& registry, Swapchain& swapchain, bool fsrUsable,
	bool fsrJitter) {
	auto& env = registry.ctx().get<SceneEnv>();
	env.fsrJitter = fsrUsable && fsrJitter;
	env.fsrJitterPeriod = env.fsrJitter
		? fsrJitterPhaseCount(swapchain.getRenderExtent().width, swapchain.getExtent().width)
		: 0u;
	if (!env.fsrJitter)
		return;
	if (auto* lg = KDXLogger::getInstance())
		lg->info("fsr_jitter: 抖动已接入投影并申报给 FSR（相位 {} = 渲染 {} / 上屏 {}）",
			env.fsrJitterPeriod, swapchain.getRenderExtent().width,
			swapchain.getExtent().width);
}

/** 批 14.5 第二批：FSR 生效判据（装配层一次算完，**不懒**）。四条全真才接：门 + velocity
 *  真的进了图（FSR 的 motionVectors 输入就是那张图）+ 设备有 shaderFloat16/Int16（FSR 的
 *  SPIR-V 声明了这两个 capability，见 vkdevice.cppm 同批注释）+ 三个输入附件齐备。
 *
 *  🔴 **第三条（齐备）的唯一来源 = `render_graph` 的图事实查询面 `graphFsrInputs`**
 *  （债-129 S1a 收口）。收口前这里自己写一份 `(has(taa_out) || has(scene_hdr)) && …`，
 *  **色输入那一档漏了 `ao_applied`**，与收口前 `Renderer::initFsr`（阶段 1 已退役）的
 *  三分支链条件集不同（4 条 vs 3 条）——两处判据各写一份策略，就是这次正交化要治的病本体。
 *
 *  🔴 **第一条与第二条不在查询面里**，且不是偷懒：velocity 附件在图里 ≠ 有人在写它
 *  （装饰落图才是），而「装饰落没落」今天只有装饰器知道 → S1b 把它变成图带出的来源记录。
 *  设备能力是设备事实（GateEnv 那一档）。
 *
 *  之所以不能留到运行期再判：装配层要把 `upscale_out` 的采样槽**烘进 tonemap 管线条目**，烘了
 *  却没人写描述符 = 读到未初始化描述符；`registerFsrBody` 按同一份图事实构造节点体（阶段 1
 *  起 `Renderer::initFsr` 已退役）——两处共享同一个 `graphFsrInputs`，漂移在**共享的那一半**
 *  上结构性不可能；剩下的两半本来就该只有一处判。
 *
 *  抽成函数而不是内联在 `assembleBackEnd` 里，是因为内联版把该函数的认知复杂度推到 20、
 *  函数体推到 101 行，双双超 style 红线。
 */
bool computeFsrUsable(DeviceContext& device, const CompiledRenderGraph& graph,
	bool fsrEnabled, bool velocityDecorated) {
	const bool inputsReady = graphFsrInputs(graph.attachments).complete();
	const bool usable = fsrEnabled && velocityDecorated && device.shader16Supported() && inputsReady;
	if (fsrEnabled && !usable) {
		if (auto* lg = KDXLogger::getInstance())
			lg->warn("aa=\"fsr\" 开门但接不起来（velocityDecorated={} shader16={} 输入齐备={})"
				" ⟹ 不接 FSR，tonemap 色输入保持图内色链终点（后处理链尾在场时 = 它的输出，"
				"water_out / bloom_out）",
				velocityDecorated, device.shader16Supported(), inputsReady);
	}
	return usable;
}

/**
 * FSR 的装配侧接线（判据 + 申报 + 抖动）：算 `fsrUsable`、把申报侧两枚写进 SceneEnv、
 * 按需开抖动。抽函数的判据 = 这一段是「FSR 这一路」的完整装配，与 `assembleBackEnd` 的
 * 主干「按依赖序造对象」不同轴（同 `wireFsrJitter` 的拆法）。
 * @return fsrUsable（后续 HDR 链 / tonemap 条目都吃它）
 */
bool wireFsrAssembly(DeviceContext& device, Swapchain& swapchain, entt::registry& registry,
	const CompiledRenderGraph& graph, bool fsrEnabled, bool fsrTemporal, bool fsrJitter,
	bool velocityDecorated) {
	const bool fsrUsable = computeFsrUsable(device, graph, fsrEnabled, velocityDecorated);
	// 能力观测批 2：FSR **申报侧**两枚进 SceneEnv（`/state` fsr 段的 gateOpen /
	// temporalConfig 唯一来源；生效侧由 Renderer 访问器现取，不记第二份）。
	registry.ctx().get<SceneEnv>().fsrGateOpen = fsrEnabled;
	registry.ctx().get<SceneEnv>().fsrTemporalConfig = fsrTemporal;
	// 批 14.5 第四批：抖动解耦（判据与"为什么在装配层算相位数"见 wireFsrJitter）
	wireFsrJitter(registry, swapchain, fsrUsable, fsrJitter);
	return fsrUsable;
}

/**
 * 批 14.5 第七批：**TAA 与 FSR 时域互斥**——这不是画质偏好，是结构关系。
 *
 * FSR3-upscaler 自己就是带累积的时域升频器 ⟹ 接在 TAA 后面 = 两个时域滤波器串联
 * = 双重模糊，**就算抖动簿记全修对也一样**。让它可配 = 等着被人配出"画面糊了"再当
 * 调参问题去调（本 phase 已在这上面烧掉一整批）。
 *
 * 🔴 **批 14.6 之后本函数的拦截路径已结构上不可达**：`fsrUsable` 蕴含 `aa == fsr`、
 * `taaDecorated` 蕴含 `aa == taa`，而 `aa` 是一个槽位只有一个值的 enum——「两个都开」
 * 这种配置**根本写不出来**（这正是三态取代两个布尔的目的：旧失效形态 = 引擎静默把
 * 配置里的 true 判关，申报值与生效值分家）。留着它是**防御性断言**而不是机制：若哪天
 * 有人把接线改回两个独立来源，本函数会当场 warn 出声，而不是让串联悄悄上线。
 *
 * 判据取 `taaDecorated`（**实际图形态**）而非配置推导值：配置为真但装饰
 * 失败时色输入并不是 taa_out，拦它属于误拦（先例 = AO 施加点、`fsrUsable` 本身）。
 *
 * @param fsrUsable    FSR 真的接进了图（含 velocity 装饰成功）
 * @param fsrTemporal  runtime.lua `fsr` 块的 temporal 调参
 * @param taaDecorated TAA pass 真的在编译图里
 * @return 实际生效的时域开关（被拦时 = false，并出 warn）
 */
bool resolveFsrTemporal(bool fsrUsable, bool fsrTemporal, bool taaDecorated) {
	// **生效锚点**：本函数曾在 TAA 在图时把调参**判关**，而配置里写的仍然是 `true`
	// ⟹ 只看配置会以为开着。与 `fsr_jitter` 那条同族：申报值与生效值必须现场可读。
	// 判据（`tools/smoke.py --fsr-temporal` 的双向核对）读的是 `/state` 的 fsr 段
	// （temporalEffective / temporalConfig，能力观测批 2）——本行给人读，改文案不弄坏判据；
	// 但「申报 vs 生效」这对事实**必须继续进 fsr 段**，那才是契约。
	// 为什么写在**本函数**而不是调用方：`assembleBackEnd` 的认知复杂度已经压线（实测加两行
	// 即超 15 被 source_checks 点名），而"生效状态"本来就是本函数的职责所在。
	const auto logState = [&](bool effective) {
		if (!fsrUsable)
			return;  // FSR 没接进图 ⟹ 本键无意义，不往启动日志里加噪声
		if (auto* lg = KDXLogger::getInstance())
			lg->info("fsr temporal: {}（配置键 fsr_temporal = {}，TAA 在图 = {}）",
				effective ? "开 = vendor 累积历史" : "关 = 纯空间 EASU+RCAS",
				fsrTemporal ? "true" : "false", taaDecorated ? "true" : "false");
	};
	if (!fsrUsable || !fsrTemporal || !taaDecorated) {
		logState(fsrTemporal);
		return fsrTemporal;
	}
	if (auto* lg = KDXLogger::getInstance())
		lg->warn("fsr_temporal 与 TAA 互斥（两个时域滤波器串联 = 双重模糊）："
				 "已强制时域关，退化为纯空间升频");
	logState(false);
	return false;
}

}  // namespace Knodax
