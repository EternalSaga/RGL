module controller_registry:impl;

import controller_registry;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

namespace {

// ─── 静态存储期的模式表 / 输入表（ControllerDesc 的 span 指向它们，绝不悬空）──────────

constexpr std::array<ControlMode, 1> kEditorModeOnly{ControlMode::Editor};
constexpr std::array<ControlMode, 1> kPlaytestModeOnly{ControlMode::Playtest};
constexpr std::array<ControlMode, 0> kNoFormalModes{};

// native.camera 声明的动作面：由当前相机所有者子系统 controller 注册的 CameraControlHook 经
// 通用 applyCameraActions（kdx/base/model/camera.cppm，一份，不复制；动作名按 configs/input.lua）
// 消费。F1 debug_log_pose 已随相机控制权解耦迁出内核（暂时失效，绑定暂留配置）。
constexpr std::array<std::string_view, 8> kCameraInputs{{
	"camera_forward", "camera_back", "camera_left", "camera_right",
	"look_x", "look_y", "orbit", "zoom",
}};

// CellMapUiDriver 当前读的原始量与 EditorUiLink 面板计数（动作迁移后目标 = editor.*）。
constexpr std::array<std::string_view, 15> kEditorToolInputs{{
	"mouse.left", "mouse.position",
	"editor.tool", "editor.place_asset", "editor.follow_selected",
	"editor.undo", "editor.redo", "editor.save", "editor.rotate",
	"editor.scale_up", "editor.scale_down", "editor.fit",
	"editor.level_up", "editor.level_down", "editor.delete",
}};

// play_demo.lua 实际读的动作（input_held/input_pressed）。迁移目标 = field.* 命名空间。
constexpr std::array<std::string_view, 5> kFieldPlayInputs{{
	"camera_forward", "camera_back", "camera_left", "camera_right", "interact",
}};

// physics_demo.lua 的 on_frame 收到的类型化动作实参（今天由 F/G/R 翻译而来）。
constexpr std::array<std::string_view, 3> kPhysicsDemoInputs{{
	"physics.throw", "physics.push", "physics.reset",
}};

// physicsInputSystem 读的动作（InputActions 的按下沿；F/G/R 是默认绑定）。
constexpr std::array<std::string_view, 3> kPhysicsInputs{{
	"physics.throw", "physics.push", "physics.reset",
}};

// 跟随相机 rig 消费的动作：rotate=true 时只吃 look_x（look_y 不参与——固定高度，输入
// 不许改高度/俯仰）；rotate=false 时控制器不声明消费，输入归当前模式其他 owner。
constexpr std::array<std::string_view, 1> kFollowCameraInputs{{
	"look_x",
}};

// ─── 清单本体（按 order 升序；order 是显式序，不靠容器序）────────────────────────

constexpr std::array<ControllerDesc, 6> kControllers{{
	{
		.id = "native.editor_tool",
		.domain = ControllerDomain::Native,
		.backend = ControllerBackend::NativeCpp,
		.tick = ControllerTick::Frame,
		.phase = ControllerPhase::FrameBoundary,
		.order = 10,
		.modes = kEditorModeOnly,
		.inputs = kEditorToolInputs,
		.consumer = "CellMapUiDriver (kdx/app/subsystems/cellmap/main_cell_map_ui.cppm) + mesh_cell_support "
			"(kdx/game/editor/cellmap/mesh_cell_support.cppm)：当前读 InputSnapshot 与 "
			"EditorUiLink 面板计数；Ctrl+Z/Y 已走 InputActions 的 editor.undo/redo，"
			"其余交互迁移后改读 editor.*",
	},
	{
		.id = "legacy.physics.input",
		.domain = ControllerDomain::Legacy,
		.backend = ControllerBackend::NativeCpp,
		.tick = ControllerTick::Frame,
		.phase = ControllerPhase::PreCamera,
		.order = 20,
		.modes = kNoFormalModes,
		.inputs = kPhysicsInputs,
		.consumer = "physicsInputSystem (kdx/scene/physics/physics_scene_impl.cppm)：InputActions 的 "
			"physics.* 按下沿 -> PhysicsActions（只读动作，不清空）",
		.legacyReason = "仍是演示/无明确消费者（没有正式模式）；动作层已迁完，"
			"等正式物理控制器出现后迁到对应域并从 Legacy 删除",
	},
	{
		.id = "native.camera",
		.domain = ControllerDomain::Native,
		.backend = ControllerBackend::NativeCpp,
		.tick = ControllerTick::Frame,
		.phase = ControllerPhase::Camera,
		.order = 30,
		.modes = kEditorModeOnly,
		.inputs = kCameraInputs,
		.consumer = "相机所有者子系统 controller hook（CameraControlHook：playground 或 "
			"CellMap 编辑器注册）→ applyCameraActions (kdx/base/model/camera.cppm)：读 "
			"InputActions、写 Camera；cameraSystem 只按 hook 调用，不再自带输入回落",
	},
	{
		.id = "legacy.physics.demo",
		.domain = ControllerDomain::Legacy,
		.backend = ControllerBackend::LuaScript,
		.script = "data/scripts/physics_demo.lua",
		.tick = ControllerTick::Frame,
		.phase = ControllerPhase::PostCamera,
		.order = 40,
		.modes = kNoFormalModes,
		.inputs = kPhysicsDemoInputs,
		.consumer = "physics_script host (kdx/scene/physics/physics_script.cppm) + "
			"kdx/data/scripts/physics_demo.lua；on_frame 的 action 实参来自 physics.* 动作"
			"（由 legacy.physics.input 翻译）",
		.legacyReason = "物理演示：消费者未明确、纯演示用途（没有正式模式）；"
			"等正式消费者出现后迁到对应域并从 Legacy 删除",
	},
	{
		.id = "field.play",
		.domain = ControllerDomain::Field,
		.backend = ControllerBackend::LuaScript,
		.script = "data/scripts/play_demo.lua",
		.tick = ControllerTick::Frame,
		.phase = ControllerPhase::PostCamera,
		.order = 50,
		.modes = kPlaytestModeOnly,
		.inputs = kFieldPlayInputs,
		.consumer = "play_script host (kdx/game/mesh_editor/play/play_script.cppm) + "
			"kdx/data/scripts/play_demo.lua；脚本当前读 camera_* 动作（迁移目标 field.*）",
	},
	{
		.id = "native.follow_camera",
		.domain = ControllerDomain::Native,
		.backend = ControllerBackend::NativeCpp,
		.tick = ControllerTick::Frame,
		// 在 field.play 写主角位姿**之后**更新跟随（顺序 = 显式 order 60，不靠容器序）：
		// 早一帧读旧位姿就会慢一拍（设计稿 §2.6 的时序条）。
		.phase = ControllerPhase::PostCamera,
		.order = 60,
		.modes = kPlaytestModeOnly,
		.inputs = kFollowCameraInputs,
		.consumer = "applyCameraFollowRig (kdx/base/model/camera.cppm)：固定高度跟随机位（height/"
			"distance 不变）；rotate=false（camera.lua follow.rotate）时不声明/不消费 look_*"
			"（不抢键），rotate=true 时只消费 look_x 绕目标转 yaw",
	},
}};

/** @return 带 '...' 的可读引用 */
[[nodiscard]] std::string quoted(std::string_view text) {
	std::string out;
	out += '\'';
	out += text;
	out += '\'';
	return out;
}

/** @return 前缀 + 十进制下标（错误消息归因用） */
[[nodiscard]] std::string withIndex(std::string_view prefix, size_t index) {
	std::string out(prefix);
	out += std::to_string(index);
	return out;
}

/** 域规则：Legacy 必须“无正式模式 + 有 legacyReason”；其余必须“有模式 + 有 consumer”。 */
void checkDomainRules(const ControllerDesc& desc, std::vector<ControllerIssue>& issues) {
	if (desc.domain == ControllerDomain::Legacy) {
		if (!desc.modes.empty())
			issues.push_back({ControllerIssueKind::LegacyHasFormalMode, desc.id,
				"legacy controller " + quoted(desc.id) + " must have no formal modes (found "
					+ std::to_string(desc.modes.size())
					+ "); migrate it out of Legacy when a real consumer exists"});
		if (desc.legacyReason.empty())
			issues.push_back({ControllerIssueKind::LegacyMissingReason, desc.id,
				"legacy controller " + quoted(desc.id) + " must state legacyReason"});
		return;
	}
	if (desc.modes.empty())
		issues.push_back({ControllerIssueKind::MissingFormalMode, desc.id,
			"controller " + quoted(desc.id) + " must declare at least one formal mode"});
	if (desc.consumer.empty())
		issues.push_back({ControllerIssueKind::MissingConsumer, desc.id,
			"controller " + quoted(desc.id) + " must state its consumer"});
}

/** 后端规则：Lua 必须有 script；C++ 必须没有。 */
void checkBackendRules(const ControllerDesc& desc, std::vector<ControllerIssue>& issues) {
	if (desc.backend == ControllerBackend::LuaScript && desc.script.empty())
		issues.push_back({ControllerIssueKind::LuaMissingScript, desc.id,
			"Lua controller " + quoted(desc.id) + " must name its script path"});
	if (desc.backend == ControllerBackend::NativeCpp && !desc.script.empty())
		issues.push_back({ControllerIssueKind::NativeHasScript, desc.id,
			"native controller " + quoted(desc.id) + " must not carry a Lua script ("
				+ quoted(desc.script) + ")"});
}

/** 模式集合自身：同一模式不许声明两次。 */
void checkModeRules(const ControllerDesc& desc, std::vector<ControllerIssue>& issues) {
	for (size_t later = 0; later < desc.modes.size(); ++later)
		for (size_t earlier = 0; earlier < later; ++earlier)
			if (desc.modes[later] == desc.modes[earlier]) {
				issues.push_back({ControllerIssueKind::DuplicateMode, desc.id,
					"controller " + quoted(desc.id) + " declares the same formal mode twice"});
				return;
			}
}

}  // namespace

std::span<const ControllerDesc> defaultControllers() {
	return kControllers;
}

const ControllerDesc* findController(std::string_view id) {
	for (const ControllerDesc& desc : kControllers)
		if (desc.id == id)
			return &desc;
	return nullptr;
}

std::vector<const ControllerDesc*> controllersForMode(ControlMode mode) {
	std::vector<const ControllerDesc*> active;
	for (const ControllerDesc& desc : kControllers)
		for (const ControlMode declared : desc.modes)
			if (declared == mode) {
				active.push_back(&desc);
				break;
			}
	return active;
}

std::vector<const ControllerDesc*> legacyControllers() {
	std::vector<const ControllerDesc*> legacy;
	for (const ControllerDesc& desc : kControllers)
		if (desc.domain == ControllerDomain::Legacy)
			legacy.push_back(&desc);
	return legacy;
}

std::vector<ControllerIssue> validateControllers(std::span<const ControllerDesc> controllers) {
	std::vector<ControllerIssue> issues;
	for (size_t index = 0; index < controllers.size(); ++index) {
		const ControllerDesc& desc = controllers[index];
		if (desc.id.empty()) {
			issues.push_back({ControllerIssueKind::EmptyId, {},
				withIndex("controller #", index) + " has an empty id"});
			continue;  // 后续检查都以 id 归因，没有 id 就到此为止
		}
		for (size_t prior = 0; prior < index; ++prior)
			if (controllers[prior].id == desc.id) {
				issues.push_back({ControllerIssueKind::DuplicateId, desc.id,
					"duplicate controller id " + quoted(desc.id) + " (entries #"
						+ std::to_string(prior) + " and #" + std::to_string(index) + ")"});
				break;
			}
		checkDomainRules(desc, issues);
		checkBackendRules(desc, issues);
		checkModeRules(desc, issues);
	}
	return issues;
}

}  // namespace Knodax
