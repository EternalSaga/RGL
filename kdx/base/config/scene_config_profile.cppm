module;
/**
 * scene_config_profile —— 场景档（`configs/scenes/<name>.lua`）的解析与合并（kdxbase，零设备）。
 *
 * ## 为什么这是一条缝（不是「scene_config_impl 再加几段」）
 *
 * 输入/输出类型与生命周期阶段都和 :impl 不同轴：本模块吃「一个场景档路径」吐
 * `SceneProfile`（只含 entities / 附加点光 / spin / 机位 / 预览剖视 cutaway 这些「这一张图里有什么」的事实），
 * 并在装配期把它并进 `SceneConfig`；:impl 吃「全局 scene.lua 路径」吐整份 SceneConfig。
 * 触发点还有一条硬事实：scene_config_impl.cppm 实测贴着 500 代码行上限，继续往里塞
 * 解析 + 合并只会把结构问题藏起来（护栏纪律 = 拆，不压行数）。先例 =
 * `scene_config_entity.cppm` 从 :impl 拆出 entities[].physics 那一段。
 *
 * ## 合并只有这一条链
 *
 * `loadSceneConfig`（scene_config:impl）→ `loadAndApplySceneProfile`（本模块）→
 * `loadSceneProfile` + `applySceneProfile`。sidecar 的合并仍是 `scene_sidecar_defaults`，
 * 三者优先级只在 loadSceneConfig 这条调用链上实现一次（plan §6）。
 *
 * 🔴 不置 `cfg.lightsOverridden`：太阳（index 0）由 sidecar 的 scene.light 写，点光从
 * index 1 起 append 进 cfg.lights。若把标志置真，sidecar 会整块不合并（连太阳一起丢），
 * 这是 plan §3.5 点名的「这条时序里最容易写错的一格」。
 */
export module scene_config_profile;
import kdxfmt;

import scene_config_types;         // SceneEntityDesc / SceneConfig / CameraPoseOverride
import scene_config_entity;       // parseEntityItem（entities 单条目解析，复用而非复制）
import scene_config_profile_parse;  // camera/cell_map/play 三段严格解析（拆出守 500 行）
import scene_context;             // Light（点光的落点类型）
import lua_config;
import lua_roles_generated;                // LuaTable / loadLuaConfigFile
import vkerror;                   // Error / ErrorCode
import kdxlogger;
import kdxstd;
import file_io;  // 文件 IO 唯一出口（探测器 / 整读）

namespace Knodax {

namespace {

/** 顶层键严格白名单（未知键 = 错误，不静默；plan §3.2 归属表）。 */
constexpr std::string_view kProfileKeys[]{"entities", "lights", "spin", "camera", "cutaway",
	"cell_map", "play", "emissive_fixture_lights", "emissive_fixture_range", "rtgi_emissive_scale"};
constexpr std::string_view kEntityItemKeys[]{"type", "file", "position", "rotation", "scale", "physics", "motion",
	"visibility_group"};

/** 键在白名单里？数组按原生 C 数组推导尺寸，不用 std::array（N 写错会零填充的旧坑）。 */
template <size_t N>
bool isKnown(std::string_view key, const std::string_view (&keys)[N]) {
	return std::ranges::find(keys, key) != std::end(keys);
}

/** 顶层键白名单检查（含非字符串键）。@return 首个未知/非法键 = Error */
std::optional<Error> checkTopKeys(const LuaTable& root) {
	for (auto&& kv : root.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: 非字符串顶层键（只认 entities/lights/spin/camera/cutaway/cell_map/play/emissive_fixture_lights/emissive_fixture_range/rtgi_emissive_scale）")};
		if (!isKnown(*key, kProfileKeys))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: 未知顶层键 '{}'（只认 entities/lights/spin/camera/cutaway/cell_map/play/emissive_fixture_lights/emissive_fixture_range/rtgi_emissive_scale；拼错不放行）", *key)};
	}
	return {};
}

/** entities[] 单条目键白名单（type/file/position/rotation/scale/physics/motion/visibility_group）。 */
std::optional<Error> checkEntityKeys(const LuaTable& item, int i) {
	for (auto&& kv : item.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !isKnown(*key, kEntityItemKeys))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: entities[{}] 未知键 '{}'（type/file/position/rotation/scale/physics/motion/visibility_group）",
					i, key ? *key : std::string("<非字符串键>"))};
	}
	return {};
}

/** cutaway 表键白名单（enabled/auto/hidden_groups）。 */
std::optional<Error> checkCutawayKeys(const LuaTable& cut) {
	constexpr std::string_view kCutawayKeys[]{"enabled", "auto", "hidden_groups"};
	for (auto&& kv : cut.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !isKnown(*key, kCutawayKeys))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: cutaway 未知键 '{}'（enabled/auto/hidden_groups）",
					key ? *key : std::string("<非字符串键>"))};
	}
	return {};
}

/** 读 cutaway 的一个可选 bool 键（缺键 = 不动；非 bool = Error）。 */
std::optional<Error> readCutawayBool(const LuaTable& cut, const char* key,
	std::optional<bool>& out) {
	const LuaValue raw = cut[key];
	if (!raw.valid())
		return std::nullopt;
	const auto value = raw.asBool();
	if (!value)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: cutaway.{} 须为 bool", key)};
	out = *value;
	return std::nullopt;
}

/** 读 cutaway.hidden_groups（非空字符串数组；升序规范化；重复/空串 = Error）。 */
std::expected<std::optional<std::vector<std::string>>, Error> parseCutawayGroups(
	const LuaTable& cut) {
	const LuaValue raw = cut["hidden_groups"];
	if (!raw.valid())
		return std::optional<std::vector<std::string>>{};
	const LuaTable arr = LuaTable::fromValue(raw);
	if (!arr.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: cutaway.hidden_groups 必须是字符串数组")});
	std::vector<std::string> groups;
	groups.reserve(arr.size());
	for (size_t i = 0; i < arr.size(); ++i) {
		const auto text = arr[static_cast<int>(i)].asString();
		if (!text || text->empty())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: cutaway.hidden_groups[{}] 必须是非空字符串", i)});
		groups.push_back(*text);
	}
	std::ranges::sort(groups);
	for (size_t i = 1; i < groups.size(); ++i)
		if (groups[i - 1] == groups[i])
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: cutaway.hidden_groups 重复 '{}'", groups[i])});
	return std::optional<std::vector<std::string>>{std::move(groups)};
}

/** cutaway 段解析：enabled/auto 须为 bool，hidden_groups 为非空字符串数组（升序规范化，重复 = 错）。 */
std::expected<std::optional<SceneCutawayConfig>, Error> parseProfileCutaway(const LuaTable& root) {
	const LuaTable cut = root.getTable("cutaway");
	if (!cut.valid())
		return std::optional<SceneCutawayConfig>{};
	if (const auto error = checkCutawayKeys(cut))
		return std::unexpected(std::move(*error));
	SceneCutawayConfig out;
	if (auto e = readCutawayBool(cut, "enabled", out.enabled); e)
		return std::unexpected(std::move(*e));
	if (auto e = readCutawayBool(cut, "auto", out.autoRule); e)
		return std::unexpected(std::move(*e));
	auto groups = parseCutawayGroups(cut);
	if (!groups)
		return std::unexpected(std::move(groups).error());
	out.hiddenGroups = std::move(*groups);
	if (!out.hasAny())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: cutaway 不能为空表")});
	return std::optional<SceneCutawayConfig>{std::move(out)};
}

}  // namespace

/**
 * 场景档解析结果：只有这一张图的事实，不含 sidecar 的资产默认（环境/太阳/曝光/AO）。
 * pointLights 全部 type=1，append 在太阳之后；spin / camera / cutaway 的 nullopt = 档里没写
 * 这一键（「没写」与「写了 false」必须可区分，合并时前者不动 SceneConfig）。
 */
export struct SceneProfile {
	std::vector<SceneEntityDesc> entities;
	std::vector<Light> pointLights;
	std::optional<bool> spin;
	std::optional<CameraPoseOverride> camera;
	std::optional<SceneCutawayConfig> cutaway;
	std::optional<std::string> cellMap;
	std::optional<ScenePlayConfig> play;
	std::optional<bool> emissiveFixtureLights;
	std::optional<float> emissiveFixtureRange;
	std::optional<float> rtgiEmissiveScale;
};

/** 读场景档 entities 段（非空数组；逐条键白名单 + parseEntityItem）。 */
std::expected<std::vector<SceneEntityDesc>, Error> parseProfileEntities(const LuaTable& root,
	std::string_view path) {
	const LuaTable entities = root.getTable("entities");
	if (!entities.valid() || entities.size() == 0)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile ({}): entities 必须是非空数组", path)});
	std::vector<SceneEntityDesc> out;
	for (int i = 0; i < static_cast<int>(entities.size()); ++i) {
		const LuaTable item = entities.getTable(i);
		if (const auto error = checkEntityKeys(item, i + 1))
			return std::unexpected(std::move(*error));
		auto ent = parseEntityItem(item, i + 1);
		if (!ent)
			return std::unexpected(std::move(ent).error());
		out.push_back(std::move(*ent));
	}
	return out;
}

/** 读可选正有限 float 键（缺键 = 不动；类型/非有限/<=0 = Error 点名键与路径）。 */
std::optional<Error> readPositiveFiniteFloat(const LuaTable& root, const char* key,
	std::optional<float>& out, std::string_view path) {
	const LuaValue raw = root[key];
	if (!raw.valid())
		return std::nullopt;
	const std::optional<double> value = raw.asDouble();
	const float narrowed = value ? static_cast<float>(*value) : 0.0f;
	if (!value || !std::isfinite(*value) || !(*value > 0.0) || !std::isfinite(narrowed)
		|| !(narrowed > 0.0f))
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile ({}): {} 须为 > 0 的有限数", path, key)};
	out = narrowed;
	return std::nullopt;
}

/** 场景档简单标量键（spin / emissive_fixture_lights / emissive_fixture_range / rtgi_emissive_scale）严格解析。 */
std::optional<Error> parseProfileScalarOptions(const LuaTable& root, SceneProfile& profile,
	std::string_view path) {
	if (const LuaValue spin = root["spin"]; spin.valid()) {
		const std::optional<bool> value = spin.asBool();
		if (!value)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile ({}): spin 须为 bool", path)};
		profile.spin = *value;
	}
	if (const LuaValue raw = root["emissive_fixture_lights"]; raw.valid()) {
		const std::optional<bool> value = raw.asBool();
		if (!value)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile ({}): emissive_fixture_lights 须为 bool", path)};
		profile.emissiveFixtureLights = *value;
	}
	if (const auto error = readPositiveFiniteFloat(root, "emissive_fixture_range",
			profile.emissiveFixtureRange, path))
		return error;
	if (const LuaValue raw = root["rtgi_emissive_scale"]; raw.valid()) {
		const std::optional<double> value = raw.asDouble();
		if (!value || !std::isfinite(*value) || *value < 0.0)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile ({}): rtgi_emissive_scale 须为有限非负数", path)};
		profile.rtgiEmissiveScale = static_cast<float>(*value);
	}
	return std::nullopt;
}

/**
 * 读一份场景档（严格解析，未知键/非法结构 = ConfigLoadFailed，不静默回落）。
 * 缺文件 = 错误且点名完整路径（不回落默认场景：静默跑错图是本项目反复点名的假绿形态）。
 * @param path 场景档路径（调用方拼好 = configDir/scenes/<name>.lua）
 */
export [[nodiscard]] std::expected<SceneProfile, Error> loadSceneProfile(std::string_view path) {
	{
		if (!file_io::readable(path))
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: 文件不存在 {}（scene_profile 拼错，或没拷进 build/kdx/configs/scenes/）",
					path)});
	}
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigScene);
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile ({}): {}", path, loaded.error())});
	const LuaTable root = *loaded;
	if (const auto error = checkTopKeys(root))
		return std::unexpected(std::move(*error));

	SceneProfile profile;
	auto entities = parseProfileEntities(root, path);
	if (!entities)
		return std::unexpected(std::move(entities).error());
	profile.entities = std::move(*entities);
	auto lights = parseProfileLights(root);
	if (!lights)
		return std::unexpected(std::move(lights).error());
	profile.pointLights = std::move(*lights);

	if (const auto error = parseProfileScalarOptions(root, profile, path))
		return std::unexpected(std::move(*error));
	auto camera = parseProfileCameraSection(root);
	if (!camera)
		return std::unexpected(std::move(camera).error());
	profile.camera = std::move(*camera);
	auto cutaway = parseProfileCutaway(root);
	if (!cutaway)
		return std::unexpected(std::move(cutaway).error());
	profile.cutaway = std::move(*cutaway);
	auto cellMap = parseProfileCellMapSection(root);
	if (!cellMap)
		return std::unexpected(std::move(cellMap).error());
	profile.cellMap = std::move(*cellMap);
	if (root["play"].valid()) {
		auto play = parseProfilePlaySection(root);
		if (!play)
			return std::unexpected(std::move(play).error());
		profile.play = *play;
	}
	return profile;
}

namespace {

/**
 * 两来源冲突检查（entities/spin/lights 各一格）。抽出的理由 = 判据面单独可证：它只读
 * SceneConfig 的三枚 Overridden 标志 + SceneProfile 的三格，不写任何字段；与下面的「写字段」
 * 同处一个函数会让认知复杂度越过护栏（拆而不是压行数）。
 */
std::optional<Error> checkProfileConflicts(const SceneConfig& cfg, const SceneProfile& profile,
	std::string_view profileFile, std::string_view sceneFile) {
	auto conflict = [&](std::string_view key) {
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: '{}' 同时在全局 {} 与场景档 {} 写了"
				"（两份来源无合并规则；删掉其中一份）", key, sceneFile, profileFile)};
	};
	if (cfg.entitiesOverridden && !profile.entities.empty())
		return conflict("entities");
	if (cfg.spinOverridden && profile.spin.has_value())
		return conflict("spin");
	if (cfg.lightsOverridden && !profile.pointLights.empty())
		return conflict("lights");
	if (cfg.playOverridden && profile.play.has_value())
		return conflict("play");
	return {};
}

/** play 段覆盖：只写在场的键（缺省保持全局/默认）。 */
void applyProfilePlay(SceneConfig& cfg, const ScenePlayConfig& play) {
	if (play.script)
		cfg.playScript = *play.script;
	if (play.heroAsset)
		cfg.playHeroAsset = *play.heroAsset;
	if (play.chestAsset)
		cfg.playChestAsset = *play.chestAsset;
}

/** 第一个 model 实体的路径镜像（旧工具读 modelPath；引擎真正消费 entities）。 */
std::string firstModelPathMirror(const std::vector<SceneEntityDesc>& entities) {
	for (const auto& ent : entities)
		if (ent.type == "model")
			return ent.file;
	return {};
}

/** 合并后必填校验：开启灯具点光必须显式给衰减范围（缺 = 拒启动，无隐式 18m 兜底）。 */
std::optional<Error> checkEmissiveFixtureRangeRequired(const SceneConfig& cfg,
	std::string_view profileFile) {
	if (cfg.emissiveFixtureLights && !cfg.emissiveFixtureRange.has_value())
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile ({}): emissive_fixture_lights = true 时必须显式声明 "
				"emissive_fixture_range（正有限数，单位米）", profileFile)};
	return std::nullopt;
}

/** 生效日志（启动期一次，不每帧）：名字取 sceneProfileName，直接调用时回落到档名。 */
void logProfileApplied(const SceneConfig& cfg, size_t entities, size_t pointLights,
	std::string_view profileFile) {
	auto* logger = KDXLogger::getInstance();
	if (!logger)
		return;
	const std::string name = cfg.sceneProfileName.empty()
		? std::filesystem::path(std::string(profileFile)).stem().string()
		: cfg.sceneProfileName;
	logger->info("scene profile: {} 生效（entities={} pointLights={} spin={} camera={}）",
		name, entities, pointLights, cfg.spin, cfg.sceneCamera.has_value() ? "yes" : "no");
}

}  // namespace

/**
 * 把场景档并进全局 SceneConfig（冲突 = 错误，点名 sceneFile 与 profileFile 两个来源）。
 * 不置 lightsOverridden（理由见文件头）；modelPath 只是给旧消费者/工具的镜像，引擎以
 * entities 为准。机位不在这里作用于 Camera——它存进 cfg.sceneCamera，由 main_startup
 * 在相机加载后统一 applyCameraPose（机位是启动期量，见 plan §3.5）。
 */
export [[nodiscard]] std::expected<void, Error> applySceneProfile(SceneConfig& cfg,
	SceneProfile&& profile, std::string_view profileFile, std::string_view sceneFile) {
	if (const auto error = checkProfileConflicts(cfg, profile, profileFile, sceneFile))
		return std::unexpected(std::move(*error));

	const size_t entityCount = profile.entities.size();
	const size_t pointCount = profile.pointLights.size();
	// modelPath 镜像取第一个 model 实体（旧工具读它；引擎真正消费 entities）。
	std::string mirrorModelPath = firstModelPathMirror(profile.entities);

	cfg.entities = std::move(profile.entities);
	if (profile.spin.has_value())
		cfg.spin = *profile.spin;
	for (auto& light : profile.pointLights)
		cfg.lights.push_back(std::move(light));  // 太阳留 index 0，点光从 1 起
	// P2-I I1：灯数不再有编译期上限（旧 kMaxLights=8 拒绝已删）。运行期容量由 Resources
	// 按场景灯数分配；超真实资源预算时在 staging 写端显式报错（不在解析期写死槽数）。
	if (!mirrorModelPath.empty())
		cfg.modelPath = std::move(mirrorModelPath);
	if (profile.camera.has_value())
		cfg.sceneCamera = std::move(profile.camera);
	if (profile.cutaway.has_value())
		cfg.cutaway = std::move(*profile.cutaway);
	if (profile.cellMap.has_value())
		cfg.cellMapPath = *profile.cellMap;
	if (profile.play.has_value())
		applyProfilePlay(cfg, *profile.play);
	if (profile.emissiveFixtureLights.has_value())
		cfg.emissiveFixtureLights = *profile.emissiveFixtureLights;
	if (profile.emissiveFixtureRange.has_value())
		cfg.emissiveFixtureRange = *profile.emissiveFixtureRange;
	if (profile.rtgiEmissiveScale.has_value())
		cfg.rtgiEmissiveScale = *profile.rtgiEmissiveScale;
	// 必填校验（合并后最终态）：开启灯具点光却不给衰减范围 = 拒启动，不给隐式 18m 兜底。
	if (auto error = checkEmissiveFixtureRangeRequired(cfg, profileFile))
		return std::unexpected(std::move(*error));

	logProfileApplied(cfg, entityCount, pointCount, profileFile);
	return {};
}

/** 场景档顶层键表（与解析白名单同源；测试/文档据此做反向断言）。 */
export std::vector<std::string> sceneProfileKnownKeys() {
	return std::vector<std::string>(std::begin(kProfileKeys), std::end(kProfileKeys));
}

/**
 * `loadSceneConfig` 的最后一站：scene_profile 非空时拼 `scene.lua` 同目录的
 * `scenes/<name>.lua`，读档 + 合并，失败原样返回。空名字 = 门关（逐位今天）。
 * 抽到这里而不是留在 :impl：那文件贴 500 代码行上限，且路径拼接与合并本就属于本模块职责。
 */
export [[nodiscard]] std::expected<void, Error> loadAndApplySceneProfile(SceneConfig& cfg,
	std::string_view scenePath) {
	if (cfg.sceneProfileName.empty())
		return {};
	std::filesystem::path path{std::string(scenePath)};
	const std::filesystem::path profilePath =
		path.parent_path() / "scenes" / (cfg.sceneProfileName + ".lua");
	const std::string profileStr = profilePath.string();
	auto profile = loadSceneProfile(profileStr);
	if (!profile)
		return std::unexpected(std::move(profile).error());
	return applySceneProfile(cfg, std::move(*profile), profileStr, std::string(scenePath));
}

}  // namespace Knodax
