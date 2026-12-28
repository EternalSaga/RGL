module;
#include <entt/entt.hpp>
/**
 * main:imgui_wiring —— 编辑器 ImGui 层的**装配分区**（module main:imgui_wiring;）：
 * `wireImGuiLayer` = 两段挂载（InputFilter.consume / Renderer 帧末钩子）+ 编辑器叠加层
 * 绘制回调注册。编辑器 ImGui 包装在 `game/editor` 的 `editor::imgui`（kdxgame）里，
 * 本分区只做接线，零 ImGui 类型、零编辑器语义（债-226 与 2026-12-16 编辑器 UI 归位）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * main:impl 的职责是"启动编排骨架"（按阶段排装配顺序）；本分区只做「宿主就绪后往谁身上
 * 挂钩子」这一件事，是骨架里的一个独立阶段。
 *
 * ## 非编辑器路径零行为变化
 * 门关 / 无窗 / init 失败三条路都不挂钩子；编辑器模式（ctx 有非空 EditorUiLink）才
 * 初始化宿主并注册 `editor::imgui::makeOverlayDraw`（三向箭头/辅助线）。
 */
export module main:imgui_wiring;

import main;  // PreWindow / StartupConfigs / EngineLaunchOptions（clang 不给 partition 隐式 import 主接口）
import kdxstd;
import kdxvk;            // vk::raii::CommandBuffer / vk::Extent2D / vk::ImageView（帧末钩子形参）
import vulkan_window;  // SDLWindow（init 的解引用实参）
import vk_instance;    // AppContext（init 形参）
import vk_device;      // DeviceContext（init 形参）
import vk_swapchain;   // Swapchain（init 形参）
import vk_renderer;    // RenderBackEnd / Renderer::setFrameEndHook
import editor_imgui;   // editor::imgui::Layer / makeOverlayDraw（game/editor 包装）
import editor_ui_link;  // EditorUiLink（编辑器叠加层命令面 / 门判据）
import mesh_cell_overlay;  // buildCellOverlayFrame（kdxgame 的中性叠加原语）
import ecs;             // InputFilter（consume 挂点）
import kdxlogger;        // 叠加层挂上时的可见日志

namespace Knodax {

/**
 * 编辑器 ImGui 宿主装配：只在 `--wx` 编辑器路径启动（ctx 有非空 EditorUiLink）；
 * 普通场景/无头/无窗一条都不进（不初始化 ImGui、不挂钩子、零日志）。
 * @param imguiLayer main() 栈上的编辑器 ImGui 宿主（声明序契约 → main_impl）
 * @param registry   场景 registry（写 InputFilter.consume 挂点；读 EditorUiLink 判门）
 * @param backEnd    已装配的后端（写 Renderer 帧末钩子）
 * @param pre        建窗派生量（headless 门 + 窗口句柄）
 * @param configs    启动配置（读 runtime 的 uiFont / uiFontSize）
 */
void wireImGuiLayer(editor::imgui::Layer& imguiLayer, entt::registry& registry,
	RenderBackEnd& backEnd, AppContext& vkInstance, DeviceContext& vkDevice,
	Swapchain& vkSwapchain, const PreWindow& pre, const StartupConfigs& configs) {
	std::shared_ptr<EditorUiLink>* uiSlot =
		registry.ctx().find<std::shared_ptr<EditorUiLink>>();
	const bool editorUiPresent = uiSlot != nullptr && static_cast<bool>(*uiSlot);
	if (!editorUiPresent || pre.headless || !pre.window
		|| !imguiLayer.init(vkInstance, vkDevice, vkSwapchain, *pre.window,
			configs.runtime.uiFont, configs.runtime.uiFontSize))
		return;
	registry.ctx().get<InputFilter>().consume = [layer = &imguiLayer](const void* e) {
		return layer->handleEvent(e);
	};
	backEnd.renderer.setFrameEndHook([layer = &imguiLayer](
		vk::raii::CommandBuffer& cmd, vk::Extent2D extent, vk::ImageView view) {
		return layer->renderFrame(cmd, extent, view);
	});
	const std::shared_ptr<EditorUiLink> ui = *uiSlot;
	imguiLayer.setCustomDraw(editor::imgui::makeOverlayDraw(
		[ui] { return buildCellOverlayFrame(*ui); },
		[ui](bool captured) { ui->pointerCaptured = captured; }));
	if (auto* logger = KDXLogger::getInstance())
		logger->info("editor::imgui: 编辑器三向箭头已挂上（选中摆放旁 X/Z/Y，拖动挪位）");
}

}  // namespace Knodax
