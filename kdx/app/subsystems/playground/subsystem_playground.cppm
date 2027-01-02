module;
/**
 * subsystem_playground —— `shader_playground` 子系统实现模块（app 组合根；阶段 4a 独立模块）。
 *
 * ## 这条缝是什么
 *
 * `shader_playground` 是第 0 个编辑器 / 渲染研发工作台（定位 → `docs/架构.md` §3）。
 * 本模块是它在 app 侧的落点：
 *   - **默认运行 profile 解析/投影**：读 `playground.lua`（纯解析住 kdxbase 的
 *     `playground_config`），按当前 profile 解出完整启动信息（scene_profile/anchor/rtgi_di）返回给中性启动挂点；
 *   - **`/camera` 相机命令语义**（归 playground，见 `docs/编辑器运行时边界与API.md` §1.1）：请求子集解析、fps 下 target→`cameraAimAt` 反推、
 *     `yaw_at_frame` 锚点、`frameDolly`、回包姿态（`rpcCameraPoseJson` 唯一编码）。旧
 *     kdxframe 相机协议模块（已删除）的内容整体迁到这里，kdxframe 不再认识相机命令语义。
 * 清单驱动 shader 热重载机制留在公共内核 kdxframe（ShaderHotReloader），本模块只承接
 * playground 开关与锚点 profile 的结构性约束（subsystemShaderHotReloadAllowed）。
 *
 * 失效形态 = 声明了 `shader_playground` 但 profile 拼错/配置坏/档位引用不存在在启动期
 * 响亮失败；「未声明 `shader_playground`」则由 `main:subsystems` 直接返回空 optional、
 * 本模块一行都不进（核心不自行选择 bistro 或任何观察场景，/camera 也无服务可查 = 409）。
 */
export module subsystem_playground;
import kdxentt;
import kdxglm;
import kdxxjson;
import kdxfmt;
import subsystem_identity;        // StartupProfileSelection / ActiveSubsystems / StartupProfileState
import subsystem_camera_contract;  // CameraPoseTicketOwner（契约下沉自 main:contract_startup）
import subsystem_hooks;            // SubsystemHooks（本子系统静态描述符）
import subsystem_manifest;         // SubsystemEntry（启动 profile 回调形参）

import kdxstd;
import playground_config;
import camera;               // Camera / CameraMode / cameraAimAt / frameDrivenYawPin / CameraControlHook
import editor_ticket;        // EditorOp / EditorResult（F1 机位回执）
import editor_camera_pose;   // executeEditorCameraPose（历史 [camera_saved] 口径）
import camera_rpc;          // rpcCameraPoseJson / CameraRpcService（中性姿态编码与服务契约）
import input_types;         // InputActions（摄像头 hook 读动作，gate 由子系统控制）
import debug_rpc_payload;   // RpcOutcome / rpcOk / rpcFail
import rpc_schema_generated;  // rpc_field::camera / rpc_value::camera（字段与白名单唯一来源）
import vkerror;
import kdxlogger;

namespace Knodax {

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

/**
 * `/camera` 相机命令套用（从旧 kdxframe 相机协议模块整体搬来，逻辑逐字段不变）。
 * 任意子集套用（缺字段不改；形状错 → 400）。直接写 `Camera` ctx —— cameraSystem 只在
 * 有输入时改姿态，帧首套用本帧即生效。调用方已确认当前相机所有者是 playground。
 * @param registry 场景 registry（Camera ctx 所在）
 * @param frameNow 引擎当前帧计数（`RpcWiring::frame`，yaw_at_frame 锚点用）
 * @param body 请求体对象（已过 `rpcValidateRequest` 的形状校验）
 * @return 套用后姿态回显
 */
RpcOutcome rpcHandleCamera(entt::registry& registry, uint32_t frameNow,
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
	nlohmann::json out{ {"ok", true}, {"camera", rpcCameraPoseJson(cam)} };
	if (yawPinned != 0)
		out["yawPinnedFrame"] = yawPinned;  // 回显自证：客户端核对锚点帧号（没回显 = 没钉）
	return rpcOk(std::move(out));
}

/**
 * 回显当前 playground profile 的生效字段（含可选覆盖；抽函数守 resolve 的认知复杂度）。
 * @param profileName 选中的 profile 名
 * @param profile 解析后的 profile 值
 */
void logPlaygroundProfile(std::string_view profileName, const PlaygroundProfile& profile) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	std::string extras;
	if (profile.rtgiDi)
		extras += fmt::format(", rtgi_di={}", *profile.rtgiDi ? "true" : "false");
	if (profile.diProducer)
		extras += fmt::format(", di_producer={}", *profile.diProducer);
	if (profile.giProducer)
		extras += fmt::format(", gi_producer={}", *profile.giProducer);
	if (profile.aoProducer)
		extras += fmt::format(", ao_producer={}", *profile.aoProducer);
	if (profile.pointShadows)
		extras += fmt::format(", point_shadows={}", *profile.pointShadows);
	logger->info("playground profile: {} (scene_profile={}, anchor={}{})", profileName,
		profile.sceneProfile, profile.anchor ? "true" : "false", extras);
}

}  // namespace

/**
 * 读取 playground.lua 并按当前 profile 解析完整启动信息（scenario override / profile 名 /
 * anchor 标记 / 可选 rtgi_di 覆盖），交给中性启动流应用。
 * @param configPath playground.lua 的完整路径（调用方按 configDir + 声明 config 拼接）
 * @return 启动 profile 信息；失败 = ConfigLoadFailed（带路径与原因）
 */
export std::expected<StartupProfileSelection, Error> resolvePlaygroundProfile(
	const std::string& configPath) {
	auto config = loadPlaygroundConfig(configPath);
	if (!config)
		return std::unexpected(std::move(config.error()));
	const auto it = config->profiles.find(config->profile);
	if (it == config->profiles.end())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("playground config ({}): key 'profile' = '{}' does not name a profile in "
				"'profiles'", configPath, config->profile)});
	const PlaygroundProfile& profile = it->second;
	logPlaygroundProfile(config->profile, profile);
	return StartupProfileSelection{.profileName = config->profile,
		.sceneProfile = profile.sceneProfile, .anchor = profile.anchor,
		.rtgiDi = profile.rtgiDi, .diProducer = profile.diProducer,
		.giProducer = profile.giProducer, .aoProducer = profile.aoProducer,
		.pointShadows = profile.pointShadows};
}

/**
 * 装配 `shader_playground` 的相机命令服务与相机输入控制挂点（写入 registry ctx 的
 * `CameraRpcService` / `CameraControlHook`）。
 *
 * 只有 `ActiveSubsystems` 含 `shader_playground` 时由 `main:subsystems` 的
 * `wireSubsystemsAfterRenderer` 调用；未声明时本函数一行不进（`/camera` 无服务 = 409，
 * 相机输入也无 owner）。调用时机在帧循环之前。
 *
 * 相机所有权过渡判据（本批，不假装修了完整 ModeStack）：
 *   - 锚点 profile（`StartupProfileState::anchor`）= 结构性禁用交互相机输入：**不**注册
 *     `CameraControlHook`，`/camera` 的 `apply` 明确 409 + 原因（`snapshot` 保留供 `/state`）；
 *   - 否则 `ActiveSubsystems` 含 `cellmap` ⇒ CellMap 编辑器拥有相机（其 controller 在
 *     `main:cell_map_camera` 注册自己的 `CameraControlHook`；这里**不**注册 hook，`/camera`
 *     的 `apply` 也明确返回 409 + 原因，不绕过模式裁决直接写通用 `Camera`）；
 *   - 否则 playground 拥有相机并注册 hook（读 `InputActions`、`FollowRigActionGate`
 *     active 时让位给试玩跟随 rig、调一份通用的 `applyCameraActions`）。
 * 将来联合模式（cellmap 与 playground 同开）应由模式栈决定 owner，届时只改这里的所有权
 * 判据，`/camera` 命令语义、`CameraControlHook` 通用层与相机数学不动。
 * @param registry 场景 registry（读 ActiveSubsystems / StartupProfileState / Camera；
 *                 写 CameraRpcService / CameraControlHook ctx）
 */
export void wirePlaygroundSubsystem(entt::registry& registry) {
	const auto* active = registry.ctx().find<ActiveSubsystems>();
	const bool cellMapOwnsCamera = active != nullptr && active->contains("cellmap");
	const auto* startup = registry.ctx().find<StartupProfileState>();
	const bool anchor = startup != nullptr && startup->anchor;
	registry.ctx().emplace<CameraRpcService>(CameraRpcService{
		.snapshot = [&registry] {
			return rpcCameraPoseJson(registry.ctx().get<Camera>());
		},
		.apply = [&registry, cellMapOwnsCamera, anchor](uint32_t frameNow,
			const nlohmann::json& body) -> RpcOutcome {
			if (anchor)
				return rpcFail(409, "camera command disabled in anchor profile");
			if (cellMapOwnsCamera)
				return rpcFail(409,
					"camera command unavailable: camera is owned by cellmap editor "
					"(use its own camera semantics)");
			return rpcHandleCamera(registry, frameNow, body);
		},
	});
	if (anchor) {
		if (!cellMapOwnsCamera)
			registry.ctx().insert_or_assign<CameraPoseTicketOwner>(CameraPoseTicketOwner{
				.name = "shader_playground",
				.execute = [](EditorTicket ticket, const EditorOp& op, const Camera&) {
					return makeEditorRefusal(ticket, op, "camera.disabled.anchor",
						"camera pose receipt disabled in anchor profile");
				},
			});
		if (auto* logger = KDXLogger::getInstance())
			logger->info("anchor profile: 交互相机输入关闭（不注册 CameraControlHook）/camera 409");
		return;
	}
	if (cellMapOwnsCamera)
		return;  // cellmap 是相机 owner：它的 controller hook 已/将注册，playground 不抢
	registry.ctx().insert_or_assign<CameraPoseTicketOwner>(CameraPoseTicketOwner{
		.name = "shader_playground",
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
				return;  // 试玩跟随 rig 已接管动作，观察相机消费让位
			applyCameraActions(camera, *actions, dt, KDXLogger::getInstance());
		},
	});
}

namespace {

/**
 * 启动 profile 回调（原 main:subsystems 的 resolveSubsystemStartupProfile 里的
 * shader_playground 分支原样搬来）：缺 config 的 ConfigLoadFailed 文案逐字不变；
 * 路径拼接与旧 configPath 等价（dir 非空且末字符不是分隔符时加 '/'，再拼声明的 config）。
 */
std::expected<std::optional<StartupProfileSelection>, Error> playgroundStartupProfileHook(
	const SubsystemEntry& entry, std::string_view configDir) {
	if (!entry.config.has_value())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			"subsystems manifest: subsystem 'shader_playground' requires key 'config'"});
	std::string path{configDir};
	if (!path.empty() && path.back() != '/' && path.back() != '\\')
		path.push_back('/');
	path += *entry.config;
	auto resolved = resolvePlaygroundProfile(path);
	if (!resolved)
		return std::unexpected(std::move(resolved.error()));
	return std::optional<StartupProfileSelection>{std::move(*resolved)};
}

/** AfterRenderer 回调：装配 /camera 相机命令服务与相机输入控制挂点（纯转发）。 */
void playgroundAfterRendererHook(entt::registry& registry) {
	wirePlaygroundSubsystem(registry);
}

}  // namespace

/**
 * shader_playground 子系统的静态生命周期描述符（id = manifest 的 "shader_playground"）。
 * @return 描述符（startupProfile / afterRenderer 两个相位，其余 nullptr）
 */
export SubsystemHooks playgroundSubsystemHooks() {
	return SubsystemHooks{
		.id = "shader_playground",
		.afterRenderer = &playgroundAfterRendererHook,
		.startupProfile = &playgroundStartupProfileHook,
	};
}

}  // namespace Knodax
