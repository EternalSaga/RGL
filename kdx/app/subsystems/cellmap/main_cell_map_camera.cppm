module;
/**
 * main:cell_map_camera —— CellMap 编辑器的**相机输入控制权**分区（模块 main 的分区实现单元）。
 *
 * ## 这条缝的判据（职责，不是"哪边有空位"）
 * CellMap 编辑器是自身相机（wx 视口轨道/缩放/平移）的 owner：本分区只负责声明这层所有权 ——
 * 在 registry ctx 注册中性 `CameraControlHook`。hook 内检查 `FollowRigActionGate`（试玩跟随
 * rig 接管时让位），然后调用公共层一份 `applyCameraActions` 消费 `InputActions`。
 *
 * 为什么独立于 `main:cell_map`（文档/会话/风格/驱动接线）与 `subsystem_playground`（另一 owner）：
 *   - 失效形态不同轴：这里错 = 相机输入被错误 owner 消费/没人消费（视口拖不动或抢键）；
 *     `main:cell_map` 错 = doc 没装载/摆放没应用；两者排查路径不重叠。
 *   - 与 playground 的 hook 同构、互斥（联合配置按过渡判据 cellmap 优先）：所有权注册应能
 *     在一处对照，而不是埋在会话接线末尾。
 * 拆的直接触发 = `main:cell_map.cppm` 加 hook 后实测 505/500 代码行（护栏红线按职责拆）。
 */
export module main:cell_map_camera;
import kdxentt;
import subsystem_camera_contract;  // CameraPoseTicketOwner（契约下沉自 main:contract_startup）

import kdxstd;
import camera;       // Camera / CameraControlHook / FollowRigActionGate / applyCameraActions
import editor_ticket;  // EditorOp / EditorResult（F1 机位回执）
import editor_camera_pose;  // executeEditorCameraPose（历史 [camera_saved] 口径）
import input_types; // InputActions
import kdxlogger;

namespace Knodax {

/**
 * 注册 CellMap 相机输入控制 hook（仅声明 `cellmap` 子系统时由 `main:cell_map` 的
 * `wireCellMapStartup` 成功建好状态后调用）。
 * 若已有 hook（联合配置/调用序变化）按既有过渡判据 cellmap 优先（`insert_or_assign` 覆盖），
 * 保证最终 owner 是编辑器 controller；`/camera` 侧同时已在 cellmap 活跃时明确 409。
 * @param registry 场景 registry（写 CameraControlHook ctx；hook 运行时读 InputActions）
 */
export void wireCellMapCameraHook(entt::registry& registry) {
	// F1 机位回执由 CellMap 相机 owner 子系统处理（回归历史日志 + 值回执）。
	registry.ctx().insert_or_assign<CameraPoseTicketOwner>(CameraPoseTicketOwner{
		.name = "cellmap",
		.execute = [](EditorTicket ticket, const EditorOp& op, const Camera& camera) {
			return executeEditorCameraPose(ticket, op, camera, KDXLogger::getInstance());
		},
	});
	registry.ctx().insert_or_assign<CameraControlHook>(CameraControlHook{
		.step = [](Camera& camera, entt::registry& rg, float dt) {
			const auto* actions = rg.ctx().find<InputActions>();
			if (actions == nullptr)
				return;
			if (const auto* gate = rg.ctx().find<FollowRigActionGate>();
				gate != nullptr && gate->active)
				return;  // 试玩跟随 rig 已接管动作
			applyCameraActions(camera, *actions, dt, KDXLogger::getInstance());
		},
	});
}

}  // namespace Knodax
