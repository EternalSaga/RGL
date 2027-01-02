module;
/**
 * subsystem_camera_contract —— 子系统与核心相机所有权交互的**纯契约类型**（kdxbase 上层
 * app contracts zone；纯值，零设备）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 从 `main:contract_startup` 原样搬出两枚被子系统（`subsystem_playground` / `main:cell_map_camera` /
 * `main:cell_style` / `main:play` / `main:mode`）与核心（`main:scene_world` / `main:wiring`）
 * 共用的 registry ctx 契约类型：
 *   - `CameraPoseTicketOwner`：当前相机 owner 子系统的 F1 机位回执处理器；
 *   - `FollowCameraState`：跟随相机 rig 的当前生效状态。
 * 它们不属于「启动配置包」，且 `main:*` 分区不能被独立/外部模块 import ⟹ 阶段 3a 下沉为
 * 独立契约模块；`main:contract_startup` 改为 `export import subsystem_camera_contract;`
 * ⟹ 既有 importer 零改动。
 */
export module subsystem_camera_contract;
import kdxstd;
import camera;        // Camera / CameraFollowRig
import editor_ticket;  // EditorTicket / EditorOp / EditorResult

namespace Knodax {

/**
 * 当前相机 owner 子系统的 F1 机位回执处理器（registry ctx；owner 注册，核心运行时输入桥调用）。
 *
 * `execute` 只在引擎线程帧边界执行：读当前 Camera、写 `[camera_saved]` 日志、返回成功/拒绝。
 * 没有该 ctx = 当前没有相机 owner（例如未声明 shader_playground / cellmap）。
 */
export struct CameraPoseTicketOwner {
	std::string name;  ///< owner 名（"shader_playground" / "cellmap"；归因/测试用）
	std::function<EditorResult(EditorTicket, const EditorOp&, const Camera&)> execute;
};


/**
 * 跟随相机 rig 的当前生效状态（registry ctx；场景档基线 → 子系统 style.camera 覆盖 →
 * 编辑器实时调整的唯一运行时值）。`enabled=false` = 不启用跟随（旧场景逐位不变）。
 * 实际姿态更新由 postCamera 尾部的跟随控制器执行，写 Camera 前经 ControlDispatcher 裁决。
 */
export struct FollowCameraState {
	bool enabled = false;            ///< 是否启用固定高度跟随 rig
	CameraFollowRig rig;             ///< 高度/距离/方位/俯仰/可旋转（rotate 缺省来自 camera.lua）
	std::string lastDecisionReason;  ///< 最近一次 dispatcher 裁决原因（拒绝/Drop 归因）
};

}  // namespace Knodax
