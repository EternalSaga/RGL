module;
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <fmt/format.h>
/**
 * main:cell_style —— CellMap「基础风格」doc → 渲染器运行期状态的**唯一单向适配层**（P5）。
 *
 * ## 这条缝的判据（职责 + 单向依赖）
 * doc / 协议 / wx 面板都住 rlgame/rleditor，不认识 Vulkan / registry / SceneEnv / Light；
 * 渲染器内核（rlbase/rlscene/rlframe）也不认识 CellMap。本分区是两者之间唯一的翻译点：
 *   - `captureCellStyleBaseline`：装配期（实体注册之后）记下场景档/资产默认的基线
 *     （exposure / aoStrength / envIntensity / 太阳四件套 / 环境来源）+ 房间中心；
 *   - `applyCellMapStyle`：每份 doc 应用时，把 `CellMapStyle` 的在场字段投影到
 *     `SceneEnv` / 主 `Light` 实体（hot）/ `SceneVisibilityPolicy` ctx（hot）；缺省字段
 *     回到基线（清除覆盖 = 等价于不覆盖）；环境来源切换走 P6 运行期实时重载
 *     （`reloadEnvCubeMapHdr`：CPU 解码/重投影/上传成功 → 复用旧 env 堆槽原子替换；
 *     失败保留旧环境并在 ApplyReport/状态行给归因）。
 *   - `installCellStyleVisibilityProjection`：把 `SceneVisibilityPolicy` + 当前相机按
 *     `scene_visibility` 纯函数解析成 `HiddenObjectSlots`（objectSlot 升序列表）投影给
 *     渲染器；渲染器只消费该中性掩码，不读策略/组名。Editor CellMap style 改策略→下一帧
 *     投影生效；场景档 `cutaway` 块只作为运行时预览的基线策略，不是渲染器输入。
 *
 * ## 已知边界（v1）
 * - 风格只覆盖 v1 白名单字段；材质物理参数仍只来自 glb 标准扩展。
 * - 环境来源切换（P6）：RTGI 烘焙内嵌启动期天空表（`rtgi.enabled` 且烘焙在场）时**明确
 *   拒绝**并提示代价（已保留旧环境；需关闭 `rtgi.enabled` 重启或保持当前 HDR）——运行期
 *   天空表重烘焙未接入；hot 字段仍应用。同值重复写入不触发重载。
 * - 主光 = 场景里 `Light::index == 0` 的实体（`registerSceneEntities` 的 index 0 契约）；
 *   点光不在基础风格范围内。
 * - 剖视 `cutaway.enabled` 未显式写、但写了 auto/hidden_groups 时按 enabled=true 解释
 *   （写了规则即意图启用）；显式 `enabled=false` 始终优先。
 */
export module main:cell_style;

import rlstd;
import main;                 // partition impl unit 必须显式 import 主接口
import scene_config;        // SceneConfig / EnvironmentConfig
import scene_context;       // SceneEnv / Light / SceneEnv
import scene_visibility;    // SceneVisibilityPolicy / sceneObjectHidden（编辑器/运行时策略纯函数）
import asset_table;         // AssetTable / MeshAsset::visibility
import camera;              // Camera（投影隐藏槽位时取本帧主相机位置）
import frame_hooks;         // postCamera 帧槽（相机后、renderlist 前投影隐藏槽位）
import frame_time;          // FrameTime（PostCameraHook 回调签名）
import mesh_cell_map;       // CellMap / CellMapStyle
import control_dispatch;    // ControlDispatcher / ControlRequest（相机覆盖经控制收敛）
import :mode;               // ModeHost（有外壳时的 dispatcher）
import environment;         // Environment（P6 环境重载上下文）
import env_cube_reload;     // reloadEnvCubeMapHdr（P6）
import vk_device;           // DeviceContext（waitIdle / 上传）
import vk_resources;        // Resources（VMA/heap 上传）
import rllogger;

namespace RGL {

/** 一次基础风格应用的结果（供 ApplyReport / 状态行归因）。 */
export struct CellStyleApplyResult {
	bool ok = true;             ///< 应用是否成功（当前 hot 字段不失败；保 fail-fast 形态）
	bool needsReload = false;   ///< 环境来源切换失败（保留旧环境；原因在 detail）或待重载
	std::string detail;         ///< 一行可读归因（空 = 没有风格 / 无变化）
};

namespace {

/** entt ctx 赋值（存在则覆写，缺则 emplace；值语义，不走 entt 的 rvalue-only insert_or_assign）。 */
template <typename T>
void assignCtx(entt::registry& rg, T value) {
	if (auto* slot = rg.ctx().find<T>())
		*slot = std::move(value);
	else
		rg.ctx().emplace<T>(std::move(value));
}

/** 风格基线（装配期从场景档/注册后的 ECS 状态读取；清除覆盖时回到这里）。 */
struct CellStyleBaseline {
	float exposure = 1.0f;
	float aoStrength = 0.0f;
	float envIntensity = 0.0f;
	glm::vec3 lightDirection{0.35f, -1.0f, 0.25f};
	glm::vec3 lightColor{1.0f, 0.98f, 0.95f};
	float lightIntensity = 3.0f;
	glm::vec3 lightAmbient{0.03f, 0.03f, 0.035f};
	std::string envHdr;
	uint32_t envHdrSize = 2048;
	glm::dvec3 roomCenter{0.0, 0.0, 0.0};
	SceneVisibilityPolicy cutawayPolicy;  ///< 场景档/默认基线剖视策略（style 缺省字段回这里）
	FollowCameraState followBaseline;     ///< 场景档基线跟随 rig（style.camera 缺省回这里）
	CameraMode cameraModeBaseline = CameraMode::Fps;  ///< 场景档/相机基线模式
};

/** registry ctx 里的适配层状态（分区私有；只有本分区读写）。 */
struct CellStyleState {
	CellStyleBaseline baseline;
	std::string currentEnvHdr;       ///< 当前生效来源（P6 重载成功后更新）
	uint32_t currentEnvHdrSize = 2048;
	bool hadStyle = false;           ///< 上一次应用是否有 style（用于“清除覆盖”归因）
	// P6 重载上下文（服务生命周期覆盖 registry 存活期；只在 apply 时调用）
	DeviceContext* device = nullptr;
	Resources* resources = nullptr;
	Environment* environment = nullptr;
	const AssetTable* assets = nullptr;  ///< 资产表（投影隐藏槽位时查 MeshAsset::visibility；装配期捕获）
	bool rtgiSkyFrozen = false;      ///< RTGI 烘焙内嵌启动期天空表 → 拒绝运行期换源
};

/** 从实体 + CullSphere 算可隐藏建筑组（wall/ceiling）的水平包围盒中心。 */
glm::dvec3 computeRoomCenter(const entt::registry& rg, const AssetTable& assets) {
	double minX = std::numeric_limits<double>::infinity();
	double maxX = -std::numeric_limits<double>::infinity();
	double minZ = std::numeric_limits<double>::infinity();
	double maxZ = -std::numeric_limits<double>::infinity();
	bool any = false;
	rg.view<MeshRef, Transform, CullSphere>().each(
		[&](const MeshRef& meshRef, const Transform& tf, const CullSphere& cull) {
			const auto& vis = assets.get(meshRef.asset).visibility;
			if (!vis.hideable || vis.hideGroup.empty())
				return;
			if (vis.hideKind != "wall" && vis.hideKind != "ceiling")
				return;
			const glm::dvec3 centerAbs = glm::dvec3(tf.absolute * glm::dvec4(cull.center, 1.0));
			const double sx = glm::length(glm::dvec3(tf.absolute[0]));
			const double sy = glm::length(glm::dvec3(tf.absolute[1]));
			const double sz = glm::length(glm::dvec3(tf.absolute[2]));
			const double r = static_cast<double>(cull.radius) * std::max({sx, sy, sz});
			minX = std::min(minX, centerAbs.x - r);
			maxX = std::max(maxX, centerAbs.x + r);
			minZ = std::min(minZ, centerAbs.z - r);
			maxZ = std::max(maxZ, centerAbs.z + r);
			any = true;
		});
	if (!any)
		return glm::dvec3{0.0, 0.0, 0.0};
	return glm::dvec3{(minX + maxX) * 0.5, 0.0, (minZ + maxZ) * 0.5};
}

/** 找主光实体（Light::index == 0）；返回可写组件指针（不存在 = nullptr）。 */
Light* primaryLight(entt::registry& rg) {
	Light* found = nullptr;
	rg.view<Light>().each([&](const entt::entity, Light& light) {
		if (light.index == 0u)
			found = &light;
	});
	return found;
}

/** 从当前运行时状态建基线（正常路径由 capture 提供 SceneConfig；这里只兜底缺失）。 */
CellStyleBaseline baselineFromRuntime(entt::registry& rg) {
	CellStyleBaseline base;
	if (const auto* env = rg.ctx().find<SceneEnv>()) {
		base.exposure = env->exposure;
		base.aoStrength = env->aoStrength;
		base.envIntensity = env->intensity;
	}
	if (const Light* light = primaryLight(rg)) {
		base.lightDirection = light->direction;
		base.lightColor = light->color;
		base.lightIntensity = light->intensity;
		base.lightAmbient = light->ambient;
	}
	return base;
}

/** 主光四件套写回（只写 style 在场的字段）。 */
void applyLightFields(Light& light, const CellMapStyle& style) {
	if (style.lightDirection) {
		light.direction = glm::vec3{static_cast<float>((*style.lightDirection)[0]),
			static_cast<float>((*style.lightDirection)[1]),
			static_cast<float>((*style.lightDirection)[2])};
	}
	if (style.lightColor) {
		light.color = glm::vec3{static_cast<float>((*style.lightColor)[0]),
			static_cast<float>((*style.lightColor)[1]),
			static_cast<float>((*style.lightColor)[2])};
	}
	if (style.lightIntensity)
		light.intensity = static_cast<float>(*style.lightIntensity);
	if (style.lightAmbient) {
		light.ambient = glm::vec3{static_cast<float>((*style.lightAmbient)[0]),
			static_cast<float>((*style.lightAmbient)[1]),
			static_cast<float>((*style.lightAmbient)[2])};
	}
}

/** 恢复主光基线四件套。 */
void restoreLightBaseline(entt::registry& rg, const CellStyleBaseline& base) {
	if (Light* light = primaryLight(rg)) {
		light->direction = base.lightDirection;
		light->color = base.lightColor;
		light->intensity = base.lightIntensity;
		light->ambient = base.lightAmbient;
	}
}

/**
 * P6 环境来源同步：目标与当前生效值不同才重载；成功复用旧 env 槽原子替换并更新
 * SceneEnv::mipRange；失败保留旧环境并返回归因（needsReload=true）。RTGI 烘焙内嵌启动期
 * 天空表时明确拒绝（运行期未接入重烘焙），不表面换 HDR 而 GI 仍用旧天空。
 * @return 空 = 同值无需动作或重载成功（detail 需要时由调用方拼）；非空 = 归因短语
 */
std::string syncEnvSource(CellStyleState& state, entt::registry& registry,
	const std::string& desiredHdr, uint32_t desiredSize, bool& needsReload) {
	if (desiredHdr == state.currentEnvHdr && desiredSize == state.currentEnvHdrSize)
		return {};
	needsReload = true;
	if (desiredHdr.empty())
		return "环境来源切换失败：目标 hdr 为空（已保留旧环境）";
	if (state.rtgiSkyFrozen)
		return "环境来源切换被拒绝：RTGI 烘焙内嵌启动期天空表（rtgi.enabled），运行期未接入"
			"重烘焙；需关闭 rtgi.enabled 后重启或保持当前 HDR（已保留旧环境）";
	if (state.device == nullptr || state.resources == nullptr || state.environment == nullptr)
		return "环境来源切换失败：重载服务未装配（已保留旧环境）";
	auto reloaded = reloadEnvCubeMapHdr(*state.resources, *state.environment, *state.device,
		desiredHdr, desiredSize, "scene.environment.reload");
	if (!reloaded)
		return fmt::format("环境来源切换失败：{}（已保留旧环境）", reloaded.error().describe());
	state.currentEnvHdr = desiredHdr;
	state.currentEnvHdrSize = desiredSize;
	if (auto* env = registry.ctx().find<SceneEnv>(); env != nullptr && reloaded->mipLevels > 0u)
		env->mipRange = static_cast<float>(reloaded->mipLevels - 1u);
	needsReload = false;
	return fmt::format("环境来源已重载 '{}'（hdr_size={}）", desiredHdr, desiredSize);
}

/** 三枚 cutaway 可选字段 → 中性主相机隐藏策略（CellMapStyle 与场景档剖视共用同一语义）。 */
SceneVisibilityPolicy cutawayPolicyFrom(std::optional<bool> enabled, std::optional<bool> autoRule,
	const std::optional<std::vector<std::string>>& hiddenGroups, const glm::dvec3& roomCenter) {
	SceneVisibilityPolicy policy;
	policy.roomCenter = roomCenter;
	if (!enabled && !autoRule && !hiddenGroups)
		return policy;
	// 写了 auto/hidden_groups 但没写 enabled：按“写了规则即启用”解释；显式 enabled 优先。
	policy.enabled = enabled.value_or(autoRule.has_value() || hiddenGroups.has_value());
	policy.autoRule = autoRule.value_or(true);
	if (hiddenGroups)
		policy.manualHiddenGroups = *hiddenGroups;
	return policy;
}

/** 把 style 的 cutaway 字段翻成中性主相机隐藏策略（未写任何 cutaway 字段 = 关）。 */
SceneVisibilityPolicy cutawayPolicyOf(const CellMapStyle& style, const glm::dvec3& roomCenter) {
	return cutawayPolicyFrom(style.cutawayEnabled, style.cutawayAuto, style.cutawayHiddenGroups,
		roomCenter);
}

/** CellMap style 在场时取剖视策略：style 写了 cutaway 字段走 style，否则沿用场景档基线。 */
SceneVisibilityPolicy visibilityPolicyForStyle(const CellMapStyle& style,
	const SceneVisibilityPolicy& baseline, const glm::dvec3& roomCenter) {
	if (style.cutawayEnabled || style.cutawayAuto || style.cutawayHiddenGroups)
		return cutawayPolicyOf(style, roomCenter);
	return baseline;
}

/** 覆盖 mode 字符串 → CameraMode（未知值返回 nullopt）。 */
std::optional<CameraMode> parseCameraMode(const std::optional<std::string>& mode) {
	if (!mode)
		return std::nullopt;
	if (*mode == "fps")
		return CameraMode::Fps;
	if (*mode == "trackball")
		return CameraMode::Trackball;
	return std::nullopt;
}

/** 基线跟随状态 + style.camera.follow 覆盖 → 目标 FollowCameraState。 */
FollowCameraState followStateWithOverride(const FollowCameraState& base,
	const CellMapFollowCamera* follow) {
	FollowCameraState out = base;
	if (follow == nullptr)
		return out;
	if (follow->enabled)
		out.enabled = *follow->enabled;
	if (follow->height)
		out.rig.height = *follow->height;
	if (follow->distance)
		out.rig.distance = *follow->distance;
	if (follow->yaw)
		out.rig.yaw = static_cast<float>(*follow->yaw);
	if (follow->pitch)
		out.rig.pitch = static_cast<float>(*follow->pitch);
	if (follow->rotate)
		out.rig.rotate = *follow->rotate;
	return out;
}

/** 写 Camera.mode 前过 dispatcher（有 ModeHost 时）；被拒返回可读原因。 */
std::optional<std::string> dispatchCameraMode(entt::registry& registry, CameraMode desired) {
	const auto* host = registry.ctx().find<std::shared_ptr<ModeHost>>();
	if (host == nullptr || *host == nullptr)
		return std::nullopt;
	ControlRequest request;
	request.source = ControlSource::EditorControl;
	request.target = ControlTarget::CameraView;
	request.owner = ControlOwner{ControlMode::Editor, "editor.camera_override"};
	request.continuity = ControlContinuity::Snapshot;
	request.droppable = true;
	request.channel = "camera.mode";
	request.importance = 100;
	const auto routed = (*host)->dispatcher().dispatch(request, desired);
	if (routed)
		return std::nullopt;
	if (auto* logger = RLLogger::getInstance())
		logger->warn("cell_style: camera.mode 覆盖被拒绝：{}", routed.error().reason);
	return fmt::format("camera.mode 覆盖被拒绝：{}", routed.error().reason);
}

/**
 * 把 CellMap style.camera 的覆盖投影到运行期（基线 → 覆盖）：更新 FollowCameraState ctx；
 * 模式写 Camera.mode 前过 ControlDispatcher（有 ModeHost 时），被拒/被 Drop 不写并记原因。
 * @return 可读归因（空 = 没有 camera 覆盖）
 */
std::string applyCameraOverride(entt::registry& registry, const CellStyleBaseline& baseline,
	const CellMapCameraOverride* override) {
	const CellMapFollowCamera* follow = override != nullptr && override->follow
		? &*override->follow : nullptr;
	FollowCameraState desired = followStateWithOverride(baseline.followBaseline, follow);
	assignCtx<FollowCameraState>(registry, desired);
	Camera* camera = registry.ctx().find<Camera>();
	if (camera == nullptr)
		return {};
	const CameraMode desiredMode = (override != nullptr
		&& parseCameraMode(override->mode).has_value())
		? *parseCameraMode(override->mode) : baseline.cameraModeBaseline;
	if (camera->mode != desiredMode) {
		if (const auto refusal = dispatchCameraMode(registry, desiredMode))
			return *refusal;
		camera->mode = desiredMode;
	}
	if (desired.enabled && desired.rig.rotate)
		camera->yaw = desired.rig.yaw;
	return override != nullptr ? std::string{"camera"} : std::string{};
}

/** 构造一行风格应用归因（hot 字段 / 环境来源同步结果 / 主光缺失警告）。 */
std::string styleDetail(const CellMapStyle& style, const std::string& envNote,
	bool pressedLight) {
	std::string applied;
	auto add = [&](const char* name) {
		if (!applied.empty())
			applied += "/";
		applied += name;
	};
	if (style.environmentIntensity) add("environment.intensity");
	if (style.lightDirection || style.lightColor || style.lightIntensity || style.lightAmbient)
		add("light");
	if (style.exposure) add("exposure");
	if (style.aoStrength) add("ao.strength");
	if (style.cutawayEnabled || style.cutawayAuto || style.cutawayHiddenGroups)
		add("cutaway");
	if (style.camera) add("camera");
	std::string detail = applied.empty()
		? std::string{"仅声明环境来源（hot 字段无覆盖）"}
		: fmt::format("已应用 hot 字段 {}", applied);
	if (!pressedLight
		&& (style.lightDirection || style.lightColor || style.lightIntensity || style.lightAmbient))
		detail += "（警告：场景没有 index=0 主光实体）";
	if (!envNote.empty())
		detail += "；" + envNote;
	return detail;
}

}  // namespace

/**
 * 装配期基线捕获（调用点 = main_impl 的 registerSceneEntities 之后、wireFrameBoundaryServices 之前）。
 * 记录 SceneEnv / 主光 / 环境来源 / 可隐藏建筑组的房间中心；纯 CPU、零命令。
 * @param registry 场景 registry（读 SceneEnv/Light/MeshRef/Transform/CullSphere）
 * @param scene 已合并 sidecar 默认的场景配置（环境来源基线）
 * @param assets 资产表（MeshAsset::visibility 元数据）
 * @param device/resource/environment P6 重载上下文（可空 = 不接运行期重载，切换给拒绝归因）
 */
export void captureCellStyleBaseline(entt::registry& registry, const SceneConfig& scene,
	const AssetTable& assets, DeviceContext* device = nullptr,
	Resources* resources = nullptr, Environment* environment = nullptr) {
	CellStyleState state;
	state.baseline = baselineFromRuntime(registry);
	state.baseline.envHdr = scene.environment.hdr;
	state.baseline.envHdrSize = scene.environment.hdrSize;
	state.baseline.roomCenter = computeRoomCenter(registry, assets);
	state.baseline.cutawayPolicy = cutawayPolicyFrom(scene.cutaway.enabled,
		scene.cutaway.autoRule, scene.cutaway.hiddenGroups, state.baseline.roomCenter);
	if (const auto* follow = registry.ctx().find<FollowCameraState>())
		state.baseline.followBaseline = *follow;
	if (const auto* camera = registry.ctx().find<Camera>())
		state.baseline.cameraModeBaseline = camera->mode;
	state.currentEnvHdr = state.baseline.envHdr;
	state.currentEnvHdrSize = state.baseline.envHdrSize;
	state.hadStyle = false;
	state.device = device;
	state.resources = resources;
	state.environment = environment;
	state.assets = &assets;
	state.rtgiSkyFrozen = false;
	assignCtx<CellStyleState>(registry, std::move(state));
	// 剖视基线 = 场景档 cutaway 块（缺省关；CellMap style 在场时由 apply 覆盖，缺省字段回这里）。
	assignCtx<SceneVisibilityPolicy>(registry,
		registry.ctx().get<CellStyleState>().baseline.cutawayPolicy);
	const auto& stored = registry.ctx().get<CellStyleState>();
	if (auto* logger = RLLogger::getInstance())
		logger->info("cell_style: 基线捕获 exposure={:.4g} ao={:.4g} env_intensity={:.4g} "
			"env_source='{}' hdr_size={} room_center=({:.3f},{:.3f})",
			stored.baseline.exposure, stored.baseline.aoStrength, stored.baseline.envIntensity,
			stored.currentEnvHdr, stored.currentEnvHdrSize,
			stored.baseline.roomCenter.x, stored.baseline.roomCenter.z);
}

/** 每帧投影（postCamera）：策略 + 当前相机 → 主相机隐藏 objectSlot 列表（升序去重）。
 *  渲染器只消费 HiddenObjectSlots；阴影/TLAS/GI/灯不受影响。策略关闭/缺资产表 = 空列表。 */
void projectCellStyleVisibility(entt::registry& registry) {
	const auto* state = registry.ctx().find<CellStyleState>();
	const auto* policy = registry.ctx().find<SceneVisibilityPolicy>();
	const auto* camera = registry.ctx().find<Camera>();
	HiddenObjectSlots hidden;
	if (state != nullptr && state->assets != nullptr && policy != nullptr && camera != nullptr) {
		registry.view<MeshRef>().each([&](entt::entity entity, const MeshRef& meshRef) {
			const auto& meta = state->assets->get(meshRef.asset).visibility;
			const auto* group = registry.try_get<VisibilityGroup>(entity);
			const std::string_view entityGroup = group != nullptr
				? std::string_view{group->name} : std::string_view{};
			if (sceneObjectHidden(*policy, meta, camera->position, entityGroup))
				hidden.slots.push_back(meshRef.objectSlot);
		});
		std::ranges::sort(hidden.slots);
		hidden.slots.erase(std::unique(hidden.slots.begin(), hidden.slots.end()),
			hidden.slots.end());
	}
	assignCtx<HiddenObjectSlots>(registry, std::move(hidden));
}

/** P6：RTGI 烘焙完成后登记“天空表已冻结”（true = 运行期换 HDR 明确拒绝并提示代价）。 */
export void setCellStyleRtgiSkyFrozen(entt::registry& registry, bool frozen) {
	if (auto* state = registry.ctx().find<CellStyleState>(); state != nullptr)
		state->rtgiSkyFrozen = frozen;
}

/**
 * 当前**生效**的环境来源 HDR 路径（`CellStyleState` 的只读投影；空 = 适配层未装配）。
 *
 * 消费者 = RTGI 启动期天空表的来源判据（main:rtgi_boot）。天空表与 env cubemap 必须同源：
 * 首版 doc 在 RT 装配之前应用（main:scene_world 的启动序），style 若换了 HDR，env 已是新的，
 * 天空表再读 scene.lua 的静态值就会让 GI 与可见环境各指一份（静默分叉）。
 * 只在装配期/帧边界读（单线程），不跨帧缓存。
 */
export std::string cellStyleEnvSource(entt::registry& registry) {
	const auto* state = registry.ctx().find<CellStyleState>();
	return state != nullptr ? state->currentEnvHdr : std::string{};
}

/**
 * 安装剖视隐藏槽位投影（postCamera 尾部追加；不覆盖已有物理/玩法/音频钩子）。
 * 必须在实体注册与 `captureCellStyleBaseline` 之后、帧循环之前调用一次。
 * 投影时机 = cameraSystem 之后、renderlist 之前：编辑器改风格或相机移动同帧生效。
 * @param registry 场景 registry（读策略/相机/实体/资产表，写 HiddenObjectSlots ctx）
 */
export void installCellStyleVisibilityProjection(entt::registry& registry) {
	auto& hooks = ensureFrameHooks(registry);
	if (!hooks.postCamera) {
		hooks.postCamera = PostCameraHook{.name = "cell_visibility",
			.fn = [](entt::registry& rg, const FrameTime&) { projectCellStyleVisibility(rg); }};
		return;
	}
	const std::string_view previousName = hooks.postCamera->name;
	auto previous = std::move(hooks.postCamera->fn);
	hooks.postCamera = PostCameraHook{.name = previousName,
		.fn = [previous = std::move(previous)](entt::registry& rg, const FrameTime& ft) {
			previous(rg, ft);
			projectCellStyleVisibility(rg);
		}};
}

namespace {

/** 清除 style 覆盖：所有受控字段回基线（剖视/相机/环境源同步）。 */
void clearStyleOverrides(entt::registry& registry, CellStyleState& state,
	CellStyleApplyResult& result) {
	auto& env = registry.ctx().get<SceneEnv>();
	env.exposure = state.baseline.exposure;
	env.aoStrength = state.baseline.aoStrength;
	env.intensity = state.baseline.envIntensity;
	restoreLightBaseline(registry, state.baseline);
	const std::string envNote = syncEnvSource(state, registry, state.baseline.envHdr,
		state.baseline.envHdrSize, result.needsReload);
	assignCtx<SceneVisibilityPolicy>(registry, state.baseline.cutawayPolicy);
	const std::string cameraNote = applyCameraOverride(registry, state.baseline, nullptr);
	state.hadStyle = false;
	result.detail = "基础风格已清除（恢复场景档/资产默认）";
	if (!envNote.empty())
		result.detail += "；" + envNote;
	if (!cameraNote.empty())
		result.detail += "；相机覆盖已恢复基线";
}

/** 基线 → 在场字段覆盖（hot 字段/环境源/剖视/相机）。 */
void applyStyleOverrides(entt::registry& registry, CellStyleState& state,
	const CellMapStyle& style, CellStyleApplyResult& result) {
	auto& env = registry.ctx().get<SceneEnv>();
	env.exposure = state.baseline.exposure;
	env.aoStrength = state.baseline.aoStrength;
	env.intensity = state.baseline.envIntensity;
	restoreLightBaseline(registry, state.baseline);
	if (style.exposure)
		env.exposure = static_cast<float>(*style.exposure);
	if (style.aoStrength)
		env.aoStrength = static_cast<float>(*style.aoStrength);
	if (style.environmentIntensity)
		env.intensity = static_cast<float>(*style.environmentIntensity);
	bool pressedLight = false;
	if (Light* light = primaryLight(registry)) {
		applyLightFields(*light, style);
		pressedLight = true;
	}
	const std::string envNote = syncEnvSource(state, registry,
		style.environmentHdr.value_or(state.baseline.envHdr),
		style.environmentHdrSize.value_or(state.baseline.envHdrSize), result.needsReload);
	assignCtx<SceneVisibilityPolicy>(registry,
		visibilityPolicyForStyle(style, state.baseline.cutawayPolicy, state.baseline.roomCenter));
	result.detail = styleDetail(style, envNote, pressedLight);
	const std::string cameraNote = applyCameraOverride(registry, state.baseline,
		style.camera ? &*style.camera : nullptr);
	if (!cameraNote.empty())
		result.detail += "；" + cameraNote;
}

}  // namespace

/**
 * 应用一份 CellMap 的基础风格（幂等；doc.style 缺省/清除 = 回到基线）。
 * 每次应用按“基线 → 覆盖在场字段”重建，避免 `patchStyle` 删字段后旧值残留。
 * @param registry 场景 registry
 * @param map 刚解析的 CellMap（读 map.style）
 * @return 应用结果（ok / needsReload / detail）
 */
export CellStyleApplyResult applyCellMapStyle(entt::registry& registry, const CellMap& map) {
	CellStyleApplyResult result;
	CellStyleState* state = registry.ctx().find<CellStyleState>();
	if (state == nullptr) {
		// 兜底：正常装配路径必有 capture；缺失时用当前运行时值当基线（不崩）。
		CellStyleState fallback;
		fallback.baseline = baselineFromRuntime(registry);
		assignCtx<CellStyleState>(registry, std::move(fallback));
		state = registry.ctx().find<CellStyleState>();
	}
	if (!map.style) {
		if (state->hadStyle)
			clearStyleOverrides(registry, *state, result);
		return result;
	}
	state->hadStyle = true;
	applyStyleOverrides(registry, *state, *map.style, result);
	if (auto* logger = RLLogger::getInstance()) {
		if (result.needsReload)
			logger->warn("cell_style: {}", result.detail);
		else
			logger->info("cell_style: {}", result.detail);
	}
	return result;
}

}  // namespace RGL
