module;
#include <glm/glm.hpp>        // 相机姿态与角度换算（degrees；vec3/dvec3 由 Camera 携带）
#include <nlohmann/json.hpp>  // 协议 JSON（第三方头，不受 GMF STL 白名单约束）

export module camera_rpc;

import kdxstd;
import debug_rpc_payload;  // RpcOutcome（相机命令服务 apply 的返回类型）
import camera;             // Camera / CameraMode（姿态快照读取的输入）

namespace Knodax {

/**
 * 相机姿态快照（/state 内嵌 + /camera 回显；角度字段一律**度**，与 camera.lua
 * `fovDegrees` 同语义）。生效字段随 mode 而异：trackball 看 position/target/up，
 * fps 看 position/yaw/pitch（见 cameraView），另一组字段照样回显。
 * fps 下的 `target` 经 cameraAimAt 与 yaw/pitch 保持一致（写入即换算朝向）。
 *
 * ## 这条缝是什么
 *
 * 这是 `/state` 与 `/camera` **共用**的一份相机姿态编码（同一结构不能有两份编码），
 * 也是 `shader_playground` 相机命令与通用场景 RPC 层之间唯一的姿态契约：中性层只认
 * `Camera`，不认识子系统名或相机所有权。拆的判据 = 输入输出类型：只吃一张 `Camera`
 * 吐 JSON，不碰 Renderer / ECS / 请求体；归 kdxbase（零设备）。
 *
 * @param cam 相机姿态（`Camera` ctx 或等价的当前状态）
 * @return 姿态快照 JSON（mode/position/target/up/yawDegrees/pitchDegrees/fovDegrees）
 */
export nlohmann::json rpcCameraPoseJson(const Camera& cam) {
	return nlohmann::json{
		{"mode", cam.mode == CameraMode::Trackball ? "trackball" : "fps"},
		{"position", {cam.position.x, cam.position.y, cam.position.z}},
		{"target", {cam.target.x, cam.target.y, cam.target.z}},
		{"up", {cam.up.x, cam.up.y, cam.up.z}},
		{"yawDegrees", glm::degrees(cam.yaw)},
		{"pitchDegrees", glm::degrees(cam.pitch)},
		{"fovDegrees", glm::degrees(cam.fov)},
	};
}

/**
 * 场景相机命令服务（registry ctx 值；由当前拥有相机的子系统装配）。
 *
 * ## 为什么放在这里（中性层）而不是某个子系统
 *
 * 场景 RPC 层（`debug_rpc_exec_impl`）只应认「有没有相机命令服务」这一条通用契约：
 * `snapshot` 供 `/state` 的 `camera` 段（未装配时回落 `rpcCameraPoseJson`，两份走同一
 * 编码），`apply` 承接 `/camera` 的完整命令语义。具体命令语义归 `shader_playground`
 * （`main:playground`）；本模块不 import kdxframe/app，也不认任何子系统名。
 *
 * 失效形态 = 未装配（未声明 playground）= `/camera` 明确拒绝（409 + 原因），不静默写
 * `Camera`；装配了但相机归别的编辑器拥有 = 由实现在 `apply` 内明确拒绝并给原因。
 */
export struct CameraRpcService {
	std::function<nlohmann::json()> snapshot;  ///< `/state` 的相机快照（与 /camera 回包同编码）
	/// `/camera` 命令套用（`frameNow` = 引擎当前帧计数，用于 `yaw_at_frame` 锚点）
	std::function<RpcOutcome(uint32_t frameNow, const nlohmann::json& body)> apply;
};

}  // namespace Knodax
