module;
#include <entt/entt.hpp>      // registry.ctx() 的 Camera
#include <glm/glm.hpp>        // 相机姿态与三维参数值（vec3 / dvec3 / degrees / radians）
#include <nlohmann/json.hpp>  // 协议 JSON（第三方头，不受 GMF STL 白名单约束）
export module debug_rpc_camera;

import rlstd;
import debug_rpc_payload;    // RpcOutcome / rpcOk / rpcFail（应答形状闸）
import rpc_schema_generated; // rpc_field::camera / rpc_value::camera（字段名与白名单的唯一来源）
import camera;               // Camera / CameraMode / cameraAimAt / frameDrivenYawPin

// 相机协议：姿态快照 JSON + `POST /camera` 的整套套用逻辑。
//
// ## 为什么从 debug_rpc_exec_impl 拆出来
//
// 这是 `/state` 与 `/camera` **共用**的一份相机契约（同一结构不能有两份编码），而分发宿主
// 的职责是「认领 + 分发 + 跨帧句柄生命周期」。拆的判据 = 输入输出类型：这一段只吃
// `Camera` / 请求体，产 JSON 或写 `Camera`，不碰 Renderer、不碰任何 pending 会话。
// 拆前分发宿主贴着 500 行红线（/readback 加一条路由就顶破），拆后有余量。

namespace RGL {

/**
 * 相机姿态快照（/state 内嵌 + /camera 回显；角度字段一律**度**，与 camera.lua
 * `fovDegrees` 同语义）。生效字段随 mode 而异：trackball 看 position/target/up，
 * fps 看 position/yaw/pitch（见 cameraView），另一组字段照样回显。
 * fps 下的 `target` 经 cameraAimAt 与 yaw/pitch 保持一致（写入即换算朝向）。
 */
export nlohmann::json rpcCameraJson(const Camera& cam) {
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

namespace {

/**
 * 读 `[x,y,z]` 字段（形状不符抛 json 异常 → `rpcDispatch` 统一转 400）。
 * 调用方先 `contains` 判存在——缺字段 = 不改，存在但畸形 = 400，二者不可混同。
 * 🔴 **返回 double**（批 2 第一刀）：nlohmann 的 number 本来就是 double，此前逐项
 * `get<float>()` 是把协议里现成的 double **先舍成 float** 再存进绝对层；现在原样取到
 * double，收窄（或不收窄）由调用方按字段的层归属决定（position/target 落绝对层，up 落
 * float 方向量）。形状闸 `rpcFieldTypeOk` 只看 `is_number()`，与精度无关，故不跟着改。
 * @param body 请求体对象
 * @param key 字段名（来自生成表的 `rpc_field::camera::*` 常量）
 * @return 三维值（double，未经 float 舍入）
 */
glm::dvec3 rpcVec3(const nlohmann::json& body, std::string_view key) {
	const auto& value = body.at(key);
	return glm::dvec3{value.at(0).get<double>(), value.at(1).get<double>(),
		value.at(2).get<double>()};
}

/**
 * `mode` 字段套用（仅 rpcHandleCamera 内部使用）：缺字段不改。
 *
 * 取值白名单与它的文案都在能力表里（`kind = "string"` + `oneOf`），所以走到这里 `mode`
 * 必是 trackball | fps 之一。分支吃**生成表的取值常量**而不是再抄一遍字面量——改 schema
 * 里的取值，这里当场编译不过（抄字面量就是第二份副本）。
 * @param body 请求体对象（已过形状校验）
 * @param cam 写入目标（仅命中已知值时改）
 */
void rpcApplyCameraMode(const nlohmann::json& body, Camera& cam) {
	if (!body.contains(rpc_field::camera::mode))
		return;
	const auto& mode = body.at(rpc_field::camera::mode).get_ref<const std::string&>();
	cam.mode = mode == rpc_value::camera::mode::trackball ? CameraMode::Trackball
	                                                      : CameraMode::Fps;
}

/**
 * `yaw_at_frame` 套用（债-89 机位锚点；从 `rpcHandleCamera` 拆出 = 认知复杂度红线）。
 *
 * 为什么必须在引擎侧（客户端预补偿必然失败）：`frame_yaw` 下写入落帧由 HTTP 时序决定，
 * 本机 headless ~6000fps 下落帧抖动 ±36 帧量级 = 0.125px/帧 × 36 ≈ 4.5px，与要消的噪声
 * 同源——只有把机位基准解成**绝对帧号的函数**（`frameDrivenYawPin`）才与落帧无关。
 *
 * 批 2 换血：本字段的**形状**（整数、[1, 2^32)）与那条 400 文案已进能力表；留在这里的
 * 两条是**运行期状态**判据（门红线 / 锚已过），它们要读 `Camera` 与帧计数，不是请求形状，
 * 因此本来也进不了 schema。
 * @param body 请求体（已过形状校验）
 * @param frameNow 引擎当前帧计数（`RpcWiring::frame`）
 * @param cam 已套用完本请求其他字段的相机（锚的是**套用后**的朝向）
 * @param pinned 通过时写入锚点帧号（0 = 本请求没带该字段）
 * @return 失败应答（锚点不可用 = 400、锚已过 = 409）；空 = 通过
 */
std::optional<RpcOutcome> rpcApplyYawAnchor(const nlohmann::json& body, uint32_t frameNow,
	Camera& cam, uint32_t& pinned) {
	pinned = 0;
	if (!body.contains(rpc_field::camera::yaw_at_frame))
		return {};
	const uint32_t n =
		static_cast<uint32_t>(body.at(rpc_field::camera::yaw_at_frame).get<int64_t>());
	// 门红线：`frame_yaw = 0` 时 yaw 不是帧号函数 ⟹ 无从钉，响亮拒绝，不静默忽略。
	if (cam.frameYaw == 0.0f)
		return rpcFail(400, "yaw_at_frame needs camera.lua frame_yaw != 0 —— yaw 不是帧号纯函数时无从钉");
	if (n < frameNow)
		return rpcFail(409, "yaw_at_frame " + std::to_string(n) + " already passed (frame "
			+ std::to_string(frameNow) + ") — 机位锚点是绝对帧号：更早发请求或抬高锚点");
	const YawPin pin = frameDrivenYawPin(cam.yaw, cam.frameYaw, cam.yawFrameIndex, frameNow, n);
	cam.yawBase = pin.yawBase;
	cam.yaw = pin.yaw;  // = 本帧期望值 ⟹ 紧随的 cameraSystem 不重定基（否则本针当场被抹）
	pinned = n;
	return {};
}

}  // namespace

/**
 * POST /camera：任意子集套用（缺字段不改；形状错 → 400）。
 * 直接写 `Camera` ctx —— cameraSystem 只在有输入时改姿态，帧首套用本帧即生效。
 * @param registry 场景 registry（Camera ctx 所在）
 * @param frameNow 引擎当前帧计数（`RpcWiring::frame`，yaw_at_frame 锚点用）
 * @param body 请求体对象（已过 `rpcValidateRequest` 的形状校验）
 * @return 套用后姿态回显
 */
export RpcOutcome rpcHandleCamera(entt::registry& registry, uint32_t frameNow,
	const nlohmann::json& body) {
	auto& cam = registry.ctx().get<Camera>();
	rpcApplyCameraMode(body, cam);
	// position 必须先于 target：fps 下的朝向反推要用到新 position
	if (body.contains(rpc_field::camera::position))
		cam.position = rpcVec3(body, rpc_field::camera::position);  // 绝对层，原样吃 double
	if (body.contains(rpc_field::camera::target)) {
		// fps 模式的 view 只看 yaw/pitch（cameraView），照直写 target 是死写入——回显会
		// 显示"已生效"而画面不动。故 fps 下（未显式给 yaw/pitch 时）走 cameraAimAt 反推，
		// 与 camera_config 初始机位同一约定。显式给了 yawDegrees/pitchDegrees 则尊重显式值。
		const bool explicitAngles = body.contains(rpc_field::camera::yawDegrees)
		    || body.contains(rpc_field::camera::pitchDegrees);
		if (cam.mode == CameraMode::Fps && !explicitAngles)
			// 绝对层 target 原样交给 cameraAimAt（债-151：这里此前先收窄成 float32，
			// 而 cameraAimAt 的减法就在 float 域做——收窄点与消费点各一半，两边都得改）
			cameraAimAt(cam, rpcVec3(body, rpc_field::camera::target));
		else
			cam.target = rpcVec3(body, rpc_field::camera::target);  // 绝对层，原样吃 double
	}
	if (body.contains(rpc_field::camera::up))
		// up 是**方向量**（不是位置）⟹ 不进绝对层，落库仍是 float：这里显式收窄
		cam.up = glm::vec3(rpcVec3(body, rpc_field::camera::up));
	if (body.contains(rpc_field::camera::yawDegrees))
		cam.yaw = glm::radians(body.at(rpc_field::camera::yawDegrees).get<float>());
	if (body.contains(rpc_field::camera::pitchDegrees))
		cam.pitch = glm::radians(body.at(rpc_field::camera::pitchDegrees).get<float>());
	if (body.contains(rpc_field::camera::fovDegrees))
		cam.fov = glm::radians(body.at(rpc_field::camera::fovDegrees).get<float>());
	if (body.contains(rpc_field::camera::frameDolly))
		// 帧驱动推拉速率（camera.lua `frame_dolly` 的运行期对应）。写 0 = 关掉引擎每帧
		// 补步：cameraSystem 的 applyFrameDrivenDolly/applyFrameDrivenMotion 首行早退，
		// 此后 /camera 写进来的 position/target 逐位不再被推。诊断激励的真冻结靠它，
		// 不是靠高频写 P 去和推拉抢时序（那会 0.167 m 振荡，见 §4.2.9）。
		// 落绝对 double 层（与 camera_config_impl 的 frameDolly 同类型）；本字段不在
		// hot_reload 的热套表内，运行期唯一写入口就是这里。
		cam.frameDolly = body.at(rpc_field::camera::frameDolly).get<double>();
	// 债-89：机位锚点（`yaw_at_frame = N` = 第 N 帧渲染出来的朝向 = 本请求套用后的朝向）。
	uint32_t yawPinned = 0;
	if (auto fail = rpcApplyYawAnchor(body, frameNow, cam, yawPinned); fail)
		return *fail;
	nlohmann::json out{ {"ok", true}, {"camera", rpcCameraJson(cam)} };
	if (yawPinned != 0)
		out["yawPinnedFrame"] = yawPinned;  // 回显自证：客户端核对锚点帧号（没回显 = 没钉）
	return rpcOk(std::move(out));
}

}  // namespace RGL
