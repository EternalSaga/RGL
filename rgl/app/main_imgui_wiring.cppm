module;
#include <entt/entt.hpp>
/**
 * main:imgui_wiring —— ImGui 层的**装配分区**（module main:imgui_wiring;）：
 * `wireImGuiLayer` = 四段挂载（InputFilter.consume / Renderer 帧末钩子 / 参数页构建器 /
 * 编辑器叠加层绘制回调）。编辑器语义在 rlgame 产中性 `OverlayFrame`，rlframe 的
 * `makeOverlayDraw` 负责画；本分区只把两者注册到 `ImGuiLayer::setCustomDraw`，零 ImGui 类型。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * main:impl 的职责是"启动编排骨架"（按阶段排装配顺序）；本分区只做「imgui 层就绪后往谁身上
 * 挂钩子」这一件事，是骨架里的一个独立阶段。加编辑器叠加层后 main_impl 实测 505/500 代码行
 * （拆前 499，本就贴着上限），按职责拆而不是压行数：钩子装配与启动顺序互不影响，失效形态也
 * 不同轴（钩子没挂 = UI 不出现但引擎照跑 vs 启动顺序错 = 起不来）。先例 = main:cell_panel /
 * main:wiring 的"挂点装配"分家。
 *
 * ## 非编辑器路径零行为变化
 * 门关 / 无窗 / init 失败三条路都不挂钩子（短路顺序见函数注释）；编辑器模式（ctx 有非空
 * EditorUiLink）只是把门放宽一条，叠加回调为空时 ImGuiLayer 仍然一行不画
 *（setCustomDraw 的空回调判据）。
 */
export module main:imgui_wiring;

import main;  // PreWindow / StartupConfigs（clang 不给 partition 隐式 import 主接口）
import rlstd;
import rlvk;            // vk::raii::CommandBuffer / vk::Extent2D / vk::ImageView（帧末钩子形参）
import vulkan_window;  // SDLWindow（imguiLayer.init 的解引用实参）
import vk_instance;    // AppContext（init 形参）
import vk_device;      // DeviceContext（init 形参）
import vk_swapchain;   // Swapchain（init 形参）
import vk_renderer;    // RenderBackEnd / Renderer::setFrameEndHook
import imgui_layer;    // ImGuiLayer
import param_pages;    // buildDebugParamPages（参数页构建器）
import asset_table;    // AssetTable（参数页构建器第二入参）
import diagnostics;    // diagnostics().imgui（调试面板总门）
import editor_ui_link;  // EditorUiLink（编辑器叠加层命令面 / 门判据）
import mesh_cell_overlay;  // buildCellOverlayFrame（rlgame 的中性叠加原语）
import ecs;             // InputFilter（consume 挂点）
import rllogger;        // 叠加层挂上时的可见日志

namespace RGL {

/**
 * IMGUI 调试面板装配 = `main()` 的**调试面阶段之一**（与 wireHotReload / wirePicking 同族）。
 * 四段挂载（consume 挂点 + 帧末钩子 + 参数页构建器 + 叠加层绘制回调）自 main() 搬到此处，
 * 短路顺序与门判据对非编辑器路径零变化（门关 / 无窗 / init 失败三条路都不进 if 体 =
 * 与拆前一致降级不崩）。唯一的门变化 = 编辑器叠加层：ctx 里有非空 EditorUiLink 时即使
 * diagnostics.imgui 为假也起 imgui（只有三向箭头画在 Vulkan 画面上，见下）。
 * 🔴 `imguiLayer` 本体**留在 main() 声明**（声明序契约 → 调用点注释，此处不复述），
 * 本函数只接它的**引用**做 init + 挂钩子 + 装两个绘制来源。
 * @param imguiLayer main() 栈上的面板层，本函数就地 init
 * @param registry   场景 registry（写 InputFilter.consume 挂点；读 EditorUiLink 判门）
 * @param backEnd    已装配的后端（写 Renderer 帧末钩子）
 * @param pre        建窗派生量（headless 门 + 窗口句柄）
 * @param configs    启动配置（读 runtime 的 uiFont / uiFontSize）
 * @param assetTable 资产表（参数页构建器的第二入参——imgui 层不认识 ECS 与资产表）
 */
void wireImGuiLayer(RGL::ImGuiLayer& imguiLayer, entt::registry& registry,
	RenderBackEnd& backEnd, AppContext& vkInstance, DeviceContext& vkDevice,
	Swapchain& vkSwapchain, const PreWindow& pre, const StartupConfigs& configs,
	AssetTable& assetTable) {
	// 编辑器叠加层判据（与 main:cell_map 的 findUiLink 同口径，但这里自己 find，
	// 不跨分区调它的内部函数）：非空 EditorUiLink = --wx 编辑器模式。
	std::shared_ptr<EditorUiLink>* uiSlot =
		registry.ctx().find<std::shared_ptr<EditorUiLink>>();
	const bool editorUiPresent = uiSlot != nullptr && static_cast<bool>(*uiSlot);
	if (!pre.headless && pre.window && (RGL::diagnostics().imgui || editorUiPresent)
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
		// 画面内三向箭头 Gizmo：editor 语义在 rlgame 产中性原语，rlframe 的通用叠加层负责画。
		if (editorUiPresent) {
			const std::shared_ptr<EditorUiLink> ui = *uiSlot;
			imguiLayer.setCustomDraw(makeOverlayDraw(
				[ui] { return buildCellOverlayFrame(*ui); },
				[ui](bool captured) { ui->pointerCaptured = captured; }));
			if (auto* logger = RLLogger::getInstance())
				logger->info("imgui: 编辑器三向箭头已挂上（选中摆放旁 X/Z/Y，拖动挪位）");
		}
	}
}

}  // namespace RGL
