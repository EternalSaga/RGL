module;

// 入口模块 main 的分区实现单元（module main:vfx;）——VFX 特性的一整段装配。
// 从 main:scene 拆出的判据 = 职责边界：这里回答「VFX 的设备对象（运行时/池/节点体/帧槽）怎么
// 按图事实装起来」，与 main:scene 主干「按依赖序装配后处理链与执行器」不同轴；同时让
// main_scene.cppm 的代码行回到 500 红线内（不压行数，按职责搬）。
module main:vfx;
import kdxentt;
import kdxglm;
import :contract_common;
import kdxvk;

import kdxstd;
import vk_device;
import vk_resources;
import render_graph;  // CompiledRenderGraph / graphHasPassState / k*BufferName / registerBufferHandle
import render_graph_rt_slots;  // 运行期 RT 槽装配（ensure*Slot；阶段 4c 拆出）
import compute_registry;
import graphics_registry;
import offgraph_sync;
import pass_vocabulary;  // kVfxSimState / kVfxDrawState
import frame_hooks;      // FrameHooks / PreRenderListHook（时间轴的帧槽）
import frame_session;   // FrameSession::kFramesInFlight（池的 staging 环深）
import frame_time;      // FrameTime（帧槽回调的 dt）
import scene_context;    // RenderOrigin（帧槽取渲染原点）/ VfxFlashLight(s) / advanceVfxFlashLights / addVfxFlashLight
import game_events;       // 中性语义事件队列（marker/light_flash → vfx.*；无队列 = 仅 drain 清空）
import kdxlogger;         // 探针启动日志（P1 QA 探针的唯一出声点）
import vfx_runtime;
import vfx_particle_pool;
import vfx_pool_contract;  // VfxPoolBuffer
import vfx_sim_body;
import vfx_draw_body;
import shader_registry;    // ShaderRegistry（tonemap 变体条目：链尾接线）
import sampler_library;    // SamplerLibrary（tonemap 的共享 sampler）
import render_target_cache;  // RenderTargetCache（vfx_out 的 RT/采样槽）

namespace Knodax {

/**
 * VFX 链尾的槽与条目：ensure `vfx_out` → 烘 `tonemap_vfx` 变体条目 → 把链头推到 `vfx_out`。
 *
 * 拆在这里的判据 = 职责边界（与 main_scene 里 `wireBloomChain` 同一条拆法）：这是「VFX 这一
 * 条链尾怎么接进后处理链」，与主干「领基础 HDR/AO/阴影槽」不同轴；也让 main_scene 的 500
 * 代码行红线不被这一小段挤爆。
 *
 * 🔴 **两条通道必须同时换**：plan 的 `redirect_input` 只管 barrier/布局，tonemap 真正读哪张
 * 图由启动期烘死的描述符绑定决定（同 main_scene 里 TAA 色槽那段注释的既有教训）⟹ 这里把
 * `vfx_out` 的 sampled 槽烘进 `tonemap_vfx` 条目，图侧 `entryState` 由运行期资源计划选中
 * （`RgColorChainEnd::vfxOut`）。
 * @param rtCache        RT 缓存（ensure vfx_out）
 * @param pipelines      管线表（建 tonemap 变体条目）
 * @param samplers       共享 sampler（tonemap 的 binding 5）
 * @param graphColorSlot 进 = 链头（water 之后）；出 = vfx_out 的 sampled 槽
 * @param aoSlot         tonemap 的 AO 采样槽
 * @param renderExtent   全分辨率渲染网格
 * @param vfxDecorated   图事实：VFX 是否落图（false = 不 ensure、不改链，出厂逐位不变）
 */
void wireVfxChain(RenderTargetCache& rtCache, ShaderRegistry& pipelines,
	SamplerLibrary& samplers, uint32_t& graphColorSlot, uint32_t aoSlot,
	vk::Extent2D renderExtent, bool vfxDecorated) {
	if (!vfxDecorated)
		return;
	const uint32_t slot = orThrow(ensureVfxOutSlot(rtCache, renderExtent),
		"vfx_out RT 创建失败");
	[[maybe_unused]] auto tonemapVfxIdx = pipelines.addTonemapEntry(slot, aoSlot,
		samplers.ensureShared(), "tonemap_vfx");
	graphColorSlot = slot;
}

namespace {

/**
 * P1 QA 探针的固定锚点（米，绝对层世界坐标；yaw 0 = 效果局部 +Z 对齐世界 +Z）。
 *
 * caster 在左（−2, 0, 0）、target 在右（+2, 0, 0）：`between` 空间的投射物沿 +X 飞，
 * 命中爆发落在 target 原点上方 1 m。机位按这段取景 → `qa/configs/vfx_demo/camera.lua`
 * 头注（换锚点必须回来重算取景）。
 * @return 两枚锚点（脚底/地表基准）
 */
VfxAnchors qaProbeAnchors() {
	VfxAnchors anchors;
	anchors.caster.position = {-2.0, 0.0, 0.0};
	anchors.target.position = {2.0, 0.0, 0.0};
	return anchors;
}

/**
 * `KDX_VFX_PROBE` 的 P1 QA 触发：门开（图里有 `vfx_sim` pass）时按 env 起一个效果实例。
 *
 * **P1 QA 探针，P3 由 play_script 的 `play_vfx` 取代**（届时本函数删除）。形式照
 * `KDX_SCENE_PROBE` / `KDX_EDITOR_PROBE` 的无头探针先例：值 = 效果 id（如 `fireball` /
 * `ice_spike`），锚点用上面的固定 QA 坐标，不从 env 读坐标。
 *
 * 失效方向是响：未知 id 会在 `play` 的懒加载处失败（点名 id 与 `data/vfx/<id>.kdx.lua`
 * 路径），本函数把它原样抛出；`vfx.enabled=false` 时调用方根本走不到这里（assembleVfx
 * 首行早退）⟹ env 对默认路径零影响。
 * @param runtime 时间轴运行时（play 起实例）
 * @throw std::runtime_error 效果描述符缺失/校验失败或粒子池耗尽
 */
void playVfxProbeIfRequested(VfxRuntime& runtime) {
	const char* raw = std::getenv("KDX_VFX_PROBE");
	if (raw == nullptr || *raw == '\0')
		return;
	const std::string_view id{raw};
	auto played = runtime.play(id, qaProbeAnchors());
	if (!played)
		throw std::runtime_error(
			"KDX_VFX_PROBE='" + std::string{id} + "' 播放失败：" + played.error());
	if (auto* logger = KDXLogger::getInstance())
		logger->info("vfx probe: 已起效果 '{}'（句柄 {}；P1 QA 探针，P3 由 play_script "
			"play_vfx 取代）", std::string{id}, *played);
}

/** 把本帧事件转成中性语义队列事件（无 GameEventQueue = no-op，不影响调用方清空/闪光消费）。 */
void publishVfxGameEvents(entt::registry& rg, const VfxEvents& events) {
	auto* queue = rg.ctx().find<GameEventQueue>();
	if (queue == nullptr)
		return;
	for (const VfxMarkerEvent& marker : events.markers)
		queue->pushAt("vfx." + marker.marker, marker.position.x, marker.position.y,
			marker.position.z);
	for (const VfxLightFlashEvent& flash : events.lightFlashes)
		queue->pushAt("vfx.light_flash", flash.position.x, flash.position.y, flash.position.z);
}

/** light_flash → 活动点光表（按有效展示 dt 衰减；超容量丢弃并 warn 点名，不静默越界）。 */
void applyVfxFlashLights(entt::registry& rg, const VfxRuntime& runtime, const VfxEvents& events) {
	auto* flashes = rg.ctx().find<VfxFlashLights>();
	if (flashes == nullptr)
		return;
	advanceVfxFlashLights(*flashes, static_cast<double>(runtime.output().dtSeconds));
	uint32_t dropped = 0;
	for (const VfxLightFlashEvent& event : events.lightFlashes) {
		VfxFlashLight light;
		light.position = event.position;
		light.color = glm::vec3{event.color};
		light.intensity = static_cast<float>(event.intensity);
		light.range = static_cast<float>(event.range);
		light.duration = static_cast<float>(event.duration);
		light.remaining = light.duration;
		if (!addVfxFlashLight(*flashes, light))
			++dropped;
	}
	if (dropped > 0) {
		if (auto* logger = KDXLogger::getInstance())
			logger->warn("vfx: 活动闪光灯超过容量 kVfxMaxFlashLights={}，本帧丢弃 {} 枚",
				kVfxMaxFlashLights, dropped);
	}
}

/** 帧槽后处理：drain 事件 → 中性语义队列 + light_flash 活动点光表。 */
void publishVfxEvents(entt::registry& rg, const VfxRuntime& runtime, const VfxEvents& events) {
	publishVfxGameEvents(rg, events);
	applyVfxFlashLights(rg, runtime, events);
}

}  // namespace

/**
 * VFX 装配的产物：运行时（shared_ptr，帧槽 lambda 与节点体共享）与 GPU 粒子池
 * （unique_ptr，节点体只持引用；后端持有它并保证先于注册表析构）。
 */
struct VfxAssembly {
	std::shared_ptr<VfxRuntime> runtime;  ///< 时间轴运行时
	std::unique_ptr<VfxParticlePool> pool;  ///< GPU 粒子池
};

/**
 * VFX 特性的一整段装配（P1/P2 实现层）：时间轴运行时 + GPU 粒子池 + 两个节点体 + 帧槽。
 *
 * 判据 = **图事实**「终图里有 `vfx_sim` compute pass」，与 plan 装载的门是同一个表达式
 * （`main:graph` 只在 `runtime.vfx.enabled` 时挂 `vfx_plan.lua`）。门关 = 首行返回空装配
 * ⟹ 零 buffer、零槽、零 shader/pipeline、零命令、零文件访问（构造性，不是"建了不用"）。
 *
 * 池的 4 个 buffer 句柄在这里注册进图（图计划只存名字）；帧槽在绘制列表**之前**推进时间
 * 轴（`preRenderList`：RenderOrigin 已由 projection 产出，dt 与渲染原点都是本帧量；放在
 * renderlist 之后会让本帧产生的 `light_flash` 漏出本帧灯表 = 点光晚一帧）。
 *
 * @param device           设备层
 * @param resources        资源层
 * @param registry         场景注册表（FrameHooks ctx）
 * @param sync             图外同步发射账
 * @param computeRegistry  compute 节点注册表（vfx_sim）
 * @param graphicsRegistry graphics 节点注册表（vfx_draw）
 * @param graph            终图编译产物（pass 是判据）
 * @return 运行时 + 池（门关 = 两者皆空）
 * @throw std::runtime_error 池/节点体构造失败（容量、SPV、设备 mesh 规格等，各自点名）；
 *        或 `KDX_VFX_PROBE` 指定的效果播放失败（描述符缺失/校验错，点名 id 与路径）
 */
VfxAssembly assembleVfx(DeviceContext& device, Resources& resources, entt::registry& registry,
	OffGraphSync& sync, ComputeRegistry& computeRegistry,
	GraphicsRegistry& graphicsRegistry, const CompiledRenderGraph& graph) {
	VfxAssembly out;
	if (!graphHasPassState(graph.passes, RgPassKind::compute, kVfxSimState))
		return out;  // 门关：零分配零槽零条目（构造性早退）
	out.runtime = std::make_shared<VfxRuntime>(configDir() + "/data/vfx");
	// play_script / 编辑器预览经 registry ctx 取同一份运行时（门开才写；门关不带这个键）。
	std::shared_ptr<VfxRuntime> runtimeCtx = out.runtime;
	registry.ctx().insert_or_assign<std::shared_ptr<VfxRuntime>>(std::move(runtimeCtx));
	// 活动闪光灯表（P3-c）：门开才存在 ⟹ 门关 fillLightData 找不到 ctx 键 = 零追加、逐位不变。
	registry.ctx().insert_or_assign<VfxFlashLights>(VfxFlashLights{});
	out.pool = std::make_unique<VfxParticlePool>(device, resources,
		FrameSession::kFramesInFlight);
	registerBufferHandle(kVfxParticlesBufferName,
		out.pool->bufferHandle(VfxPoolBuffer::particles));
	registerBufferHandle(kVfxSpawnBufferName, out.pool->bufferHandle(VfxPoolBuffer::spawn));
	registerBufferHandle(kVfxEmittersBufferName, out.pool->bufferHandle(VfxPoolBuffer::emitters));
	registerBufferHandle(kVfxLutBufferName, out.pool->bufferHandle(VfxPoolBuffer::lut));
	computeRegistry.add(std::make_unique<VfxSimBody>(device, resources, *out.runtime,
		*out.pool, sync), std::string{kVfxSimState});
	graphicsRegistry.add(std::make_unique<VfxDrawBody>(device, resources, *out.runtime,
		*out.pool), std::string{kVfxDrawState});
	// 帧槽：绘制列表之前（renderlist / fillLightData 之前）、taa 之后推进展示时间。
	// 捕获 shared_ptr：registry 里的 lambda 可能活过后端。
	auto& hooks = ensureFrameHooks(registry);
	hooks.preRenderList = PreRenderListHook{.name = "vfx",
		.fn = [runtime = out.runtime](entt::registry& rg, const FrameTime& ft) {
			const auto& origin = rg.ctx().get<RenderOrigin>();
			runtime->update(VfxFrameUpdate{.dtSeconds = ft.dtSeconds,
				.renderOrigin = origin.position.value});
			// 单一事件取走方：marker/闪光 → 中性语义队列 + 活动闪光灯表（无队列也 drain 清空）。
			const VfxEvents events = runtime->drainEvents();
			publishVfxEvents(rg, *runtime, events);
		}};
	// P1 QA 探针（KDX_VFX_PROBE）：门已开 ⟹ 按 env 起一个效果实例。P3 由 play_script 取代。
	playVfxProbeIfRequested(*out.runtime);
	return out;
}

}  // namespace Knodax
