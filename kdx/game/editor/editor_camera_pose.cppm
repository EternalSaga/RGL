module;
#include <fmt/format.h>
#include <glm/glm.hpp>

export module editor_camera_pose;

import kdxstd;
import editor_ticket;
import camera;
import kdxlogger;

namespace Knodax {

/**
 * F1 机位回执执行器：读当前 `Camera`，按历史 `[camera_saved]` 口径写日志并返回值回执。
 *
 * 这是跨「核心运行时输入 → 当前相机 owner 子系统」边界的一次性语义操作；它不替代
 * `ControlDispatcher` / `CameraControlHook` 的输入准入，只由当前相机 owner 注册的 handler
 * 调用。fps 模式的 target 沿用历史口径：沿视线取 `max(|target−position|, 0.05)` 的假想远点，
 * 且减法/偏移全在 double 域（可直接抄回 camera.lua）。
 * @param ticket 原 ticket
 * @param op 必须是 LogCameraPose
 * @param camera 当前相机（owner 子系统的唯一真相源）
 * @param logger 日志器；nullptr = 只产出回执不写日志（测试/无日志环境）
 * @return 成功回执（含姿态）或结构化拒绝
 */
export EditorResult executeEditorCameraPose(EditorTicket ticket, const EditorOp& op,
	const Camera& camera, KDXLogger* logger) {
	if (op.kind != EditorOpKind::LogCameraPose)
		return makeEditorRefusal(ticket, op, "ticket.kind_mismatch",
			"camera pose handler only accepts LogCameraPose");
	const bool fps = camera.mode == CameraMode::Fps;
	const glm::dvec3 target = fps
		? camera.position + glm::dvec3(cameraForward(camera))
			* std::max(glm::length(camera.target - camera.position), 0.05)
		: camera.target;
	const double fovDegrees = static_cast<double>(glm::degrees(camera.fov));
	if (logger != nullptr)
		logger->info("[camera_saved] mode = \"{}\", position = {{ {:.6f}, {:.6f}, {:.6f} }}, "
			"target = {{ {:.6f}, {:.6f}, {:.6f} }}, fovDegrees = {:.4f}",
			fps ? "fps" : "trackball",
			camera.position.x, camera.position.y, camera.position.z,
			target.x, target.y, target.z, fovDegrees);
	EditorResult result;
	result.ticket = ticket;
	result.kind = op.kind;
	result.ok = true;
	result.pose.position[0] = camera.position.x;
	result.pose.position[1] = camera.position.y;
	result.pose.position[2] = camera.position.z;
	result.pose.target[0] = target.x;
	result.pose.target[1] = target.y;
	result.pose.target[2] = target.z;
	result.pose.fovDegrees = fovDegrees;
	result.pose.fpsMode = fps;
	return result;
}

}  // namespace Knodax
