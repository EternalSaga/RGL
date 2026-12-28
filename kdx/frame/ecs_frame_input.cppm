module;
#include <SDL3/SDL.h>
#include <SDL3/SDL_events.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>  // glm::vec2（Pointer 的逻辑点/像素点）
export module ecs:frame_input;

/**
 * ecs:frame_input —— 帧首的「外部世界 → registry」边界翻译（本刀自 :impl 拆出）
 *
 * ## 为什么这是一条职责边界（三条判据同时成立，不是"哪个文件有空位"）
 *
 * 本分区的九个函数共享同一件事：**每帧开头、system 链之前，把一个住在 registry 之外的
 * 源搬进 registry context**。三条独立判据都落在同一条缝上：
 *
 * 1. **生命周期阶段**：全部是"帧首"这一拍（renderSystem 里的调用序 = eventSystem →
 *    configReloadTick → pickingTick → resizeChecked），没有一个是 system 链成员。
 * 2. **数据流方向 + 输入输出类型**：输入是**外部源**（SDL 事件队列 / swapchain 实际
 *    尺寸 / 配置文件监视钩子 / GPU 异步回读槽），输出是 registry context；而留在
 *    `:impl` 的 animation/bounds/projection/taa 是 **registry → registry** 的纯几何变换
 *    （输入只有 registry 状态与 dt，没有任何外部源）。
 * 3. **可选性同构**：四个源全部"未装配/门未开 = 零调用早退"（headless 无窗口事件、
 *    InputFilter/ConfigReloadHook/PickingHook 钩子为空、探针帧号 0）。
 *
 * 可机械复核的推论（两条都验过）：本分区**不出现** ViewProjection / RenderOrigin /
 * FrameDrawList / SceneBounds（几何侧的输入输出全在 `:impl`）；SDL 事件队列的两端都在
 * 本分区：`SDL_PollEvent` 读取外部事件，`SDL_PushEvent` 注入脚本化探针的合成事件
 * （2026-11-26 T1a 从 `:impl` 纯搬入 `tickInputProbes`——两者是同一根管子的读写两头，
 * 且同为「帧首外部源 → registry/事件队列」这一拍）。
 *
 * ## 为什么不再往下切一刀
 *
 * 事件翻译 + resize 重建（147 代码行）与帧首可选钩子（51 代码行）各自都太小，且共享第 2
 * 条判据（外部源 → context）与同一个调用点；切开只会得到两个"半个边界"。
 *
 * ## 可见性
 *
 * 本分区是 `ecs` 的**接口分区**，五个函数用 `export` 只为让 `:impl`（renderSystem 与
 * resizeChecked）看见；主接口 `ecs` 不 `export import` 本分区 ⟹ 模块外不可见（等价于
 * 拆行之前的文件内可见性）。其余五个只被本分区内部调用，保持不导出。
 * 先例 = `ecs_frame_diag.cppm`（批 14.3 自 :impl 拆出，同款接口分区）。
 *
 * ## 搬移性质
 *
 * **纯搬移，非重写**：函数体逐行原样（脚本按行区间切片，非重打），只有四处函数签名
 * 加了 `export` 关键字、以及本分区的 import 面。
 */

import ecs;   // clang 不给 partition 隐式 import 主接口——必须显式
import kdxstd;
import vkerror;
import vk_swapchain;
import vk_resources;
import diagnostics;     // pickingProbeTick 的脚本化点选探针门（configs/diagnostics.lua）
import param_registry;   // DebugPanelState（批 10.7 点选跳页请求位）
import scene_context;   // SelectedObject / MeshRef / MaterialRef（applyPickedSlot）
import input_types;     // InputSnapshot / InputActions / Pointer / logicalToRenderPixel
import input_map;       // InputMap / resolveActions（动作映射的唯一求解入口）
import input_sdl;       // SdlInputDevice / keyToSdlKey（唯一认识 SDL 的设备层）
import input_probe;     // ProbeEvent / ProbeEventSink + uiClickProbeTick / cameraProbeTick
import kdxlogger;

namespace Knodax {

/**
 * Esc 取消点选（批 10.7；eventSystem 轮询循环内、**InputFilter 判定之前**调用）。
 *
 * 必须在 filter 之前判定：imgui 的 WantCaptureKeyboard 是**粘性**状态（点过面板后
 * 恒为真，见 git:调试历史 "面板吞键盘"事故），若让 Esc 先过 imgui 就会被吞掉、
 * 永远到不了这里。返回 true = 本事件是 Esc（调用方据此跳过 filter，键事件仍照常写快照——
 * Esc 非相机绑定键，相机自然无响应）。
 */
bool handleEscapeDeselect(entt::registry& rg, const SDL_Event& event) {
	if (event.type != SDL_EVENT_KEY_DOWN || event.key.key != SDLK_ESCAPE)
		return false;
	// ctx 未 emplace = 无选中可清（picking 门关）
	if (auto it = rg.ctx().find<SelectedObject>(); it != nullptr) {
		it->entity = static_cast<entt::entity>(entt::null);
		if (auto* logger = KDXLogger::getInstance())
			logger->info("picking: Esc 取消选中");
	}
	return true;
}

/**
 * 窗口 resize 事件的 extent 解析（eventSystem 的 RESIZED / PIXEL_SIZE_CHANGED 共用）：
 * 经 WindowPixelQuery 钩子**重新查询**像素尺寸写回——不信任事件携带的 data1/2
 *（RESIZED 带逻辑点、PIXEL_SIZE_CHANGED 带像素，Wayland 分数缩放下两者不同，而
 * swapchain/projection 口径是像素；同一次拖拽两条事件都会发，重查询幂等无害）。
 * 钩子未装配 / 查询结果非正 = 回落事件值（headless 兜底——headless 无 SDL 窗口恒不进本分支）。
 * @param rg registry（读 WindowPixelQuery，可未装配）
 * @param extent 写回目标（WindowExtent context）
 * @param event 触发本分支的 SDL 窗口事件（回落数据源）
 */
void applyWindowResizeExtent(entt::registry& rg, WindowExtent& extent, const SDL_Event& event) {
	auto* query = rg.ctx().find<WindowPixelQuery>();
	const std::optional<std::array<int, 2>> px =
		(query && query->pixels) ? query->pixels() : std::nullopt;
	if (px && (*px)[0] > 0 && (*px)[1] > 0) {
		extent.width = static_cast<uint32_t>((*px)[0]);
		extent.height = static_cast<uint32_t>((*px)[1]);
	} else {
		extent.width = static_cast<uint32_t>(event.window.data1);
		extent.height = static_cast<uint32_t>(event.window.data2);
	}
}

/**
 * 本帧指针（逻辑点 → 渲染像素的**唯一换算点**）：读 WindowScale / WindowExtent /
 * RenderExtent，调用 input_types 的共享函数 `logicalToRenderPixel`。
 * eventSystem 与点选请求共用它，不再各写一份公式。
 * @param rg registry（读 WindowScale/WindowExtent/RenderExtent）
 * @param logical 前端逻辑坐标
 * @return 同时带逻辑点与渲染像素点的 Pointer
 */
[[nodiscard]] Pointer pointerAt(entt::registry& rg, glm::vec2 logical) {
	const auto* scale = rg.ctx().find<WindowScale>();
	const auto& window = rg.ctx().get<WindowExtent>();
	const auto& render = rg.ctx().get<RenderExtent>();
	return Pointer{.logical = logical,
		.pixel = logicalToRenderPixel(logical, scale ? scale->value : 1.0f,
			{static_cast<float>(window.width), static_cast<float>(window.height)},
			{static_cast<float>(render.width), static_cast<float>(render.height)})};
}

/**
 * 左键点选请求（eventSystem 内联逻辑提出，控 eventSystem 认知复杂度）。
 * 坐标换算走 `pointerAt`（与帧首 Pointer 同一份公式）：SDL 鼠标事件是逻辑点，
 * 而点选回读的 objectID 附件按**渲染像素**索引。
 * 脚本化探针 pickingProbeTick 直接以像素坐标调钩子，故不经此处（否则会被二次缩放）。
 * 钩子未挂 = 零调用（与原内联写法等价）。
 */
void requestPickAtCursor(entt::registry& rg, float logicalX, float logicalY) {
	auto* pk = rg.ctx().find<PickingHook>();
	if (!pk || !pk->requestPick)
		return;
	const Pointer pointer = pointerAt(rg, glm::vec2{logicalX, logicalY});
	pk->requestPick(pointer.pixel.x, pointer.pixel.y);
}

/**
 * 中央事件轮询（唯一 SDL_PollEvent 调用点，设计稿 §0/§7 的事件流所有权）：
 *   · SDL 键/鼠标/手柄经 SdlInputDevice 翻成规范化 `InputSnapshot`（含修饰键与逻辑指针），
 *     再用 `InputMap` 求解出本帧 `InputActions`；
 *   · 本帧事件轮询之后、动作求解之前把 `Pointer` 的渲染像素换算一次（唯一换算点）；
 *   · 窗口状态（WindowExtent/AppExit）直接写入，不走事件；InputFilter 仍先手吞调试层事件；
 *   · 手柄热插拔事件先于 filter 处理（不涉及 UI 焦点）。
 * @param rg registry（写 WindowExtent/AppExit/InputSnapshot/InputActions；
 *   读 InputFilter/InputMap/SdlInputDevice）
 */
/** 翻译一条 SDL 事件；返回 true = 被 InputFilter 吞掉（不计入设备快照）。 */
[[nodiscard]] bool translateOneEvent(entt::registry& rg, const SDL_Event& event,
	InputSnapshot& snapshot, InputFilter* filter) {
	const bool isGamepad = event.type == SDL_EVENT_GAMEPAD_ADDED
		|| event.type == SDL_EVENT_GAMEPAD_REMOVED;
	const bool isFocusLost = event.type == SDL_EVENT_WINDOW_FOCUS_LOST;
	// Esc 取消点选必须排在 filter 之前（imgui WantCaptureKeyboard 是粘性状态）
	const bool isEscape = handleEscapeDeselect(rg, event);
	if (!isEscape && !isGamepad && !isFocusLost && filter && filter->consume && filter->consume(&event))
		return true;
	auto* deviceSlot = rg.ctx().find<std::shared_ptr<SdlInputDevice>>();
	switch (event.type) {
		case SDL_EVENT_QUIT:
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
			rg.ctx().get<AppExit>().requested = true;
			break;
		case SDL_EVENT_WINDOW_RESIZED:
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			applyWindowResizeExtent(rg, rg.ctx().get<WindowExtent>(), event);
			break;
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		case SDL_EVENT_MOUSE_MOTION:
		case SDL_EVENT_MOUSE_WHEEL:
		case SDL_EVENT_GAMEPAD_ADDED:
		case SDL_EVENT_GAMEPAD_REMOVED:
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			if (deviceSlot && *deviceSlot)
				(*deviceSlot)->handleEvent(event, snapshot);
			if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT)
				requestPickAtCursor(rg, event.button.x, event.button.y);
			break;
		default:
			break;
	}
	return false;
}

/** 帧尾一步：轮询手柄 + 用 InputMap 求解本帧动作（上一帧 held 参与边沿）。 */
void finishInputFrame(entt::registry& rg, const InputActions& prev) {
	auto* deviceSlot = rg.ctx().find<std::shared_ptr<SdlInputDevice>>();
	const auto* map = rg.ctx().find<InputMap>();
	auto& snapshot = rg.ctx().get<InputSnapshot>();
	if (deviceSlot && *deviceSlot)
		(*deviceSlot)->pollGamepad(snapshot, map ? map->deadzone : 0.15f);
	if (map)
		rg.ctx().get<InputActions>() = resolveActions(*map, prev, snapshot);
}

/**
 * 中央事件轮询（唯一 SDL_PollEvent 点，设计稿 §0/§7 的事件所有权）：
 * 轮询本帧 SDL 事件 → 填规范化 InputSnapshot（键鼠/手柄/修饰键/逻辑指针）→ 统一换算
 * Pointer 的渲染像素 → 经 InputMap 求解 InputActions（相机与各控制器的唯一输入源）。
 */
export void eventSystem(entt::registry& rg) {
	auto& snapshot = rg.ctx().get<InputSnapshot>();
	auto* filter = rg.ctx().find<InputFilter>();
	auto* logger = KDXLogger::getInstance();
	int swallowed = 0;

	beginInputFrame(snapshot);  // P0：只清冲量；按住的 level 跨帧保留
	const InputActions prev = rg.ctx().get<InputActions>();

	SDL_Event event;
	while (SDL_PollEvent(&event))
		if (translateOneEvent(rg, event, snapshot, filter))
			++swallowed;
	// 事件轮询之后、动作求解之前：指针换算一次（消费者只读 Pointer::pixel）
	snapshot.pointer = pointerAt(rg, snapshot.pointer.logical);
	finishInputFrame(rg, prev);
	if (swallowed > 0 && logger)
		logger->debug("eventSystem: 本帧 {} 个输入事件被 InputFilter（调试层）吞没", swallowed);
}

/**
 * 窗口尺寸变化（WindowExtent 与 swapchain 实际尺寸不一致）时重建 swapchain + 深度图。
 * 深度图必须与 swapchain extent 同步重建，否则 renderArea 会超出图像范围。
 * recreate 返回 false（窗口尺寸超出 swapchain 可达范围：maxImageExtent/compositor
 * 钳制，重建无益）时跳过深度重建——每帧 waitIdle + 销毁重建 = 持续 GPU 停顿，
 * 只 warn 一次。
 * @param rg registry（读 WindowExtent）
 * @param swapchain 交换链层（extent 比较 / recreate 重查 caps/format/presentMode）
 * @param resources 资源层（recreateDepthImage）
 * @return void；深度图重建失败 → Error
 */
export std::expected<void, Error> resizeSystem(entt::registry& rg, Knodax::Swapchain& swapchain,
	Knodax::Resources& resources) {
	auto& extent = rg.ctx().get<WindowExtent>();
	auto current = swapchain.getExtent();

	// 渲染尺寸每帧同步（批 14.3）：放在"尺寸没变就早退"**之前**——acquire/present 的
	// OUT_OF_DATE 路径会重建 swapchain 并改渲染 extent，却不改 WindowExtent，若挂在早退
	// 之后，那条路径下 RenderExtent 会永久停在旧值（投影比例与 RT 网格跨帧不一致）。
	// 两次 uint32 比较，正常帧成本可忽略。
	auto& renderExtent = rg.ctx().get<RenderExtent>();
	const auto newRender = swapchain.getRenderExtent();
	renderExtent.width = newRender.width;
	renderExtent.height = newRender.height;

	if (extent.width == current.width && extent.height == current.height) {
		return {};
	}

	// recreate 内部重查 caps/format/presentMode；窗口尺寸超出 swapchain 可达范围
	//（maxImageExtent/compositor 钳制）时返回 false = 重建无益，不得每帧重建深度图
	//（每帧 waitIdle + 销毁重建 = 持续 GPU 停顿）
	if (!swapchain.recreate()) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			if (auto logger = KDXLogger::getInstance())
				logger->warn("resizeSystem: window {}x{} but surface unchanged ({}x{}) — "
					"swapchain clamped, skipping depth rebuild",
					extent.width, extent.height, current.width, current.height);
		}
		return {};
	}
	// 深度图按**渲染** extent 重建（批 14.3）。上面的比较仍用交换链 extent——WindowExtent 的
	// 口径定义就是窗口像素，换成渲染 extent 会让"窗口没变但 scale 变了"误判成需要重建。
	auto result = resources.recreateDepthImage(swapchain.getRenderExtent());
	if (!result) {
		return std::unexpected(std::move(result).error());
	}
	// 重建成功可观测（2026-10-03）：swapchain extent 是 clamp 后值，与窗口像素并打——
	// 两者不等 = surface 可达范围钳制生效，拖窗口时一眼看到重建与最终尺寸。
	// 批 14.3 起再并打渲染 extent：三者不等 = renderScale 生效，resize 后网格一眼可核。
	if (auto* logger = KDXLogger::getInstance())
		logger->info("resizeSystem: swapchain rebuilt to {}x{}, render {}x{} (window pixel extent {}x{})",
			swapchain.getExtent().width, swapchain.getExtent().height,
			swapchain.getRenderExtent().width, swapchain.getRenderExtent().height,
			extent.width, extent.height);
	return {};
}

/** applyPickedSlot 前置声明（定义在 pickingTick 之后——pickingTick 只做「探针 → 取回读 →
 * 落 ctx」三步编排，落 ctx 的实体反查 + 跳页发信拆出以压低 pickingTick 认知复杂度）。 */
void applyPickedSlot(entt::registry& rg, uint32_t slot);

/** 配置热重载帧边界（Phase 10 批 10.3；renderSystem 帧首调用）：eventSystem 之后、
 * 本帧任何 system/draw 之前 = 上一帧已 submit、本帧未录制的换入点。钩子未挂
 * （config_reload 门默认关，main 不 emplace）= 空指针早退零开销。 */
export void configReloadTick(entt::registry& rg) {
	auto* hook = rg.ctx().find<ConfigReloadHook>();
	if (!hook || !hook->poll)
		return;
	hook->poll();
}

/**
 * appendConfigReloadHook 定义（契约见 ecs.cppm 同名声明）。住本分区而不是 `:impl`：
 * 它和 `configReloadTick` 是同一个挂点的两端（写链 / 读链），且 `:impl` 的代码行已贴
 * 500 行护栏。
 *
 * 🔴 不能靠 `ctx().emplace` 改已有钩子：entt 的 `registry_context::emplace` 走
 * `dense_map::try_emplace`，同类型已存在时**不替换**、返回旧对象。空钩子要补动作必须
 * 直接写 `hook->poll`，不能再来一次 emplace。
 */
void appendConfigReloadHook(entt::registry& registry, std::function<void()> poll) {
	if (!poll)
		return;
	auto* hook = registry.ctx().find<ConfigReloadHook>();
	if (hook == nullptr) {
		registry.ctx().emplace<ConfigReloadHook>(ConfigReloadHook{.poll = std::move(poll)});
		return;
	}
	if (!hook->poll) {
		hook->poll = std::move(poll);
		return;
	}
	auto prev = std::move(hook->poll);
	hook->poll = [prev = std::move(prev), next = std::move(poll)] {
		prev();
		next();
	};
}

/** 脚本化点选探针（diagnostics.picking_probe = {frame,x,y}）：第 frame 帧发一次请求
 *  ——headless 无鼠标验证全链（本帧 request → 帧末 record → 下帧 applyPickedSlot 处置集）。
 * 门关（frame=0）= 零行为。 */
void pickingProbeTick(PickingHook& hook) {
	static uint32_t frameCount = 0;
	const auto& probe = diagnostics().pickingProbeFrame;
	if (probe == 0 || !hook.requestPick || frameCount++ != probe)
		return;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("picking: probe 第 {} 帧请求 ({}, {})", probe, diagnostics().pickingProbeX,
			diagnostics().pickingProbeY);
	hook.requestPick(static_cast<float>(diagnostics().pickingProbeX),
		static_cast<float>(diagnostics().pickingProbeY));
}

/** picking 结果 tick（Phase 10 批 10.5；renderSystem 帧首调用，同 configReloadTick
 *  帧边界）：消费 PickingService 回读 → objectSlot 反查 MeshRef entity（点击触发，
 *  O(n) 扫一次可接受，不平行维护 slot→entity 映射表）→ 写 SelectedObject ctx。
 *  钩子未挂 = 空指针早退零开销；无新结果/空像素 = 保持上次选中（v1 不做清空）。 */
export void pickingTick(entt::registry& rg) {
	auto* hook = rg.ctx().find<PickingHook>();
	if (!hook || !hook->takeResult)
		return;
	pickingProbeTick(*hook);
	const auto slot = hook->takeResult();
	if (!slot)
		return;
	applyPickedSlot(rg, *slot);
}

/** 回读槽位落 SelectedObject ctx：反查 MeshRef.entity（同 objectSlot 唯一）。
 *  高亮的过滤键是实体/子树的 objectSlot（render_list 展开），这里只写身份，不再取材质。
 *  命中实体才发面板跳页请求（一次性）。 */
void applyPickedSlot(entt::registry& rg, uint32_t slot) {
	if (!rg.ctx().contains<SelectedObject>())
		rg.ctx().insert_or_assign<SelectedObject>(SelectedObject{});
	auto& sel = rg.ctx().get<SelectedObject>();
	sel.objectSlot = slot;
	sel.entity = static_cast<entt::entity>(entt::null);
	for (const auto entity : rg.view<MeshRef>())
		if (rg.get<MeshRef>(entity).objectSlot == slot) {
			sel.entity = entity;
			break;
		}
	// 批 10.7：跳页请求（构建器消费即清）。**只在真的命中实体时**置位——miss（点空处）
	// 不发跳转，否则会因「点空」把用户从灯光页弹到空的"选中"页。
	const bool hit = sel.entity != static_cast<entt::entity>(entt::null);
	if (hit)
		if (auto* panel = rg.ctx().find<DebugPanelState>())
			panel->pendingSelectJump = true;
	if (auto* logger = KDXLogger::getInstance())
		logger->info("picking: objectSlot {} → entity {}{}", slot,
			static_cast<std::uint32_t>(sel.entity),
			hit ? "" : "（无匹配 MeshRef，选中保持空）");
}

/**
 * 脚本化输入探针 tick（2026-09-28 输入链回归护栏；配置门控，默认关 = 早退零开销）。
 *
 * 拆的判据 = 生命周期阶段 + 数据流方向：与 eventSystem / pickingTick 同属「帧首外部源
 * → registry / 事件队列」这一拍；债-27 的 `input_probe` 住 kdxbase 不认识 SDL，合成事件
 * 在这里适配成 SDL_Event 入队（SDL3 include 面归属 = 拥有该 TU 的库层）。
 * 调用点在 `:impl` 的 pickingTick 之后、advanceFrame 之前，纯搬移不改帧内顺序。
 */
export void tickInputProbes(entt::registry& rg) {
	auto pushProbeEvent = [](const ProbeEvent& e) {
		SDL_Event ev{};
		switch (e.kind) {
			case ProbeEventKind::KeyDown:
				ev.type = SDL_EVENT_KEY_DOWN;
				ev.key.key = keyToSdlKey(static_cast<Key>(e.key));
				break;
			case ProbeEventKind::KeyUp:
				ev.type = SDL_EVENT_KEY_UP;
				ev.key.key = keyToSdlKey(static_cast<Key>(e.key));
				break;
			case ProbeEventKind::MouseLeftDown:
			case ProbeEventKind::MouseLeftUp:
				ev.type = e.kind == ProbeEventKind::MouseLeftDown
					? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
				ev.button.button = SDL_BUTTON_LEFT;
				ev.button.x = static_cast<Sint32>(e.x);
				ev.button.y = static_cast<Sint32>(e.y);
				break;
		}
		SDL_PushEvent(&ev);
	};
	uiClickProbeTick(pushProbeEvent);
	cameraProbeTick(rg, pushProbeEvent);
}

}  // namespace Knodax
