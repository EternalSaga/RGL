module;
#include <glm/glm.hpp>
#include <fmt/format.h>
#include <filesystem>  // loadAndApplySceneProfile 拼 configDir/scenes/<name>.lua（GMF 例外清单成员）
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

import scene_config;              // SceneEntityDesc / SceneConfig / CameraPoseOverride
import scene_config_entity;       // parseEntityItem（entities 单条目解析，复用而非复制）
import scene_config_profile_parse;  // camera/cell_map/play 三段严格解析（拆出守 500 行）
import scene_context;             // Light（点光的落点类型）
import lua_config;                // LuaTable / loadLuaConfigFile
import lua_read;                  // readVec3（绝对层 dvec3 的唯一读取实现）
import vkerror;                   // Error / ErrorCode
import kdxlogger;
import kdxstd;

namespace Knodax {

namespace {

/** 顶层键严格白名单（未知键 = 错误，不静默；plan §3.2 归属表）。 */
constexpr std::string_view kProfileKeys[]{"entities", "lights", "spin", "camera", "cutaway",
	"cell_map", "play", "emissive_fixture_lights", "emissive_fixture_range", "rtgi_emissive_scale"};
constexpr std::string_view kEntityItemKeys[]{"type", "file", "position", "rotation", "scale", "physics", "motion",
	"visibility_group"};
constexpr std::string_view kLightItemKeys[]{"type", "position", "color", "intensity", "range", "radius",
	"orbit", "step"};
constexpr std::string_view kOrbitKeys[]{"center", "radius", "degrees_per_frame", "wobble"};
constexpr std::string_view kStepKeys[]{"frame", "position"};

/** 顶层表取 float 字段（缺失 = no-op 回落现值；与 :impl 同款本地 helper）。 */
void readFloat(const LuaTable& table, const char* key, float& into) {
	std::optional<float> v = table[key].asFloat();
	if (v)
		into = *v;
}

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

/**
 * lights[] 单条目键白名单。`direction` 刻意不在表内：点光不用方向量，写了就报错——
 * 静默忽略会让人以为「给这盏灯指了个方向」，而渲染侧根本不读它。
 * `orbit` 是可选的点光绕圈参数，形状与合法性在 parseOrbitTable 里单独校验。
 */
std::optional<Error> checkLightKeys(const LuaTable& item, int i) {
	for (auto&& kv : item.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !isKnown(*key, kLightItemKeys))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: lights[{}] 未知键 '{}'（type/position/color/intensity/range/radius/orbit；"
					"点光不用 direction）", i, key ? *key : std::string("<非字符串键>"))};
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

/** orbit 各段共用的报错构造：统一点名 lights[i].orbit 并列出合法键。 */
Error orbitError(int idx, std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("scene profile: lights[{}].orbit {}（center/radius/degrees_per_frame/wobble）",
			idx, message)};
}

/** orbit 表的键白名单检查。抽出的理由：它只回答「写了哪些键」，与取值/值域校验不同轴。 */
std::optional<Error> checkOrbitKeys(const LuaTable& orbit, int idx) {
	for (auto&& kv : orbit.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !isKnown(*key, kOrbitKeys))
			return orbitError(idx, fmt::format("未知键 '{}'",
				key ? *key : std::string("<非字符串键>")));
	}
	return {};
}

/**
 * center 读取：类型不对不能靠 readVec3 的缺省回落吞掉——写了 center 却拼错形状 = 报错，
 * 不是悄悄用灯的 position。读取本身仍只走 readVec3 一份实现，这里只加类型检查。
 */
std::expected<glm::dvec3, Error> readOrbitCenter(const LuaTable& orbit, int idx,
	const glm::dvec3& fallback) {
	const LuaValue raw = orbit["center"];
	if (raw.valid()) {
		const LuaTable center = asTable(raw);
		if (!center.valid() || !center[0].asDouble() || !center[1].asDouble()
			|| !center[2].asDouble())
			return std::unexpected(orbitError(idx, "center 须为 vec3 {x, y, z}"));
	}
	return readVec3(orbit, "center", fallback);
}

/**
 * lights[i].orbit 解析。表一出现就等于声明「这盏灯要绕圈」，所以参数必须真的能转：
 * radius > 0、degrees_per_frame 有限且非零；否则是写了却不动的空开关，看画面查不出原因。
 * center 缺省取该灯自己的 position。缺 orbit 键 = nullopt = 不绕圈。
 * 形状/键/center 三段各住一个 helper，本函数只做「按帧绕圈参数的值域」这一件事。
 * @param item lights 单条目
 * @param idx 1 起的灯序号（与报错里的 lights[i] 一致）
 * @param fallbackCenter center 缺省值（该灯解析出的 position）
 * @return orbit 值；无键 = nullopt；形状/类型/值域不对 = 报错并点名 lights[i]
 */
std::expected<std::optional<LightOrbit>, Error> parseOrbitTable(const LuaTable& item, int idx,
	const glm::dvec3& fallbackCenter) {
	const LuaValue raw = item["orbit"];
	if (!raw.valid())
		return std::optional<LightOrbit>{};
	const LuaTable orbit = asTable(raw);
	if (!orbit.valid())
		return std::unexpected(orbitError(idx, "须为表"));
	if (const auto error = checkOrbitKeys(orbit, idx))
		return std::unexpected(std::move(*error));
	LightOrbit result;
	auto center = readOrbitCenter(orbit, idx, fallbackCenter);
	if (!center)
		return std::unexpected(std::move(center).error());
	result.center = *center;
	// radius 在 LightOrbit 里是 double（绝对层的半径），直接用 Lua 的 double 数读，
	// 不先收成 float 再放宽——那会把 1.6 变成 1.60000002384。
	const std::optional<double> radius = orbit["radius"].asDouble();
	if (!radius || !std::isfinite(*radius) || !(*radius > 0.0))
		return std::unexpected(orbitError(idx, "radius 须为 > 0 的有限数"));
	result.radius = *radius;
	const std::optional<float> degrees = orbit["degrees_per_frame"].asFloat();
	if (!degrees || !std::isfinite(*degrees) || *degrees == 0.0f)
		return std::unexpected(orbitError(idx, "degrees_per_frame 须为有限且非零的数"));
	result.degreesPerFrame = *degrees;
	// 非均匀角速度（0 = 匀速）。合法域 [0,1)：1 会让某些相位角速度降到 0（灯停住），
	// 那不是「非匀速」而是「有停顿」，是另一件事。
	if (const std::optional<float> wobble = orbit["wobble"].asFloat();
		wobble && (!std::isfinite(*wobble) || *wobble < 0.0f || *wobble >= 1.0f))
		return std::unexpected(orbitError(idx, "wobble 须在 [0,1) 内（1 = 会出现停顿）"));
	else if (wobble)
		result.wobble = *wobble;
	return std::optional<LightOrbit>{result};
}

/** step 各段共用的报错构造：统一点名 lights[i].step 并列出合法键。 */
Error stepError(int idx, std::string_view message) {
	return Error{ErrorCode::ConfigLoadFailed,
		fmt::format("scene profile: lights[{}].step {}（frame/position）", idx, message)};
}

/**
 * lights[i].step 解析（实验激励：某一帧起把灯瞬移到新位置）。
 *
 * 表一出现就表示「这盏灯要跳一次」，所以两个参数都必须真的在：`frame`（uint）与 `position`
 * （vec3）缺一即报错——静默回落成"不跳"会让实验看起来跑过了而激励根本没发生。
 * 与 `orbit` 同时出现 = 报错（同一个灯不能既匀速转又跳一次，两种位置的合成没有定义）。
 * @param item lights 单条目
 * @param idx 1 起的灯序号
 * @param hasOrbit 该灯是否已经解析出 orbit（互斥判据）
 * @return step 值；无键 = nullopt；形状/值域/互斥不成立 = 报错
 */
std::expected<std::optional<LightStep>, Error> parseStepTable(const LuaTable& item, int idx,
	bool hasOrbit) {
	const LuaValue raw = item["step"];
	if (!raw.valid())
		return std::optional<LightStep>{};
	if (hasOrbit)
		return std::unexpected(stepError(idx, "与 orbit 互斥（不能既匀速转、又跳一次）"));
	const LuaTable step = asTable(raw);
	if (!step.valid())
		return std::unexpected(stepError(idx, "须为表"));
	for (auto&& kv : step.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !isKnown(*key, kStepKeys))
			return std::unexpected(stepError(idx, fmt::format("未知键 '{}'",
				key ? *key : std::string("<非字符串键>"))));
	}
	LightStep result;
	const std::optional<double> frame = step["frame"].asDouble();
	if (!frame || !std::isfinite(*frame) || *frame < 0.0 || *frame > 4294967295.0)
		return std::unexpected(stepError(idx, "frame 须为 >= 0 的整数"));
	result.frameIndex = static_cast<uint32_t>(*frame);
	const LuaTable pos = asTable(step["position"]);
	if (!pos.valid() || !pos[0].asDouble() || !pos[1].asDouble() || !pos[2].asDouble())
		return std::unexpected(stepError(idx, "position 须为 vec3 {x, y, z}"));
	result.position = readVec3(step, "position", glm::dvec3{0.0});
	return std::optional<LightStep>{result};
}

/**
 * lights 单条目解析（白名单 + 显式 type=1 + 点光外观字段 + 可选 orbit）。抽出来的判据 = 本函数
 * 只回答「这一条灯合不合法」，段调度（数组遍历/坏条目/长度）住 `parseProfileLights`——两者的
 * 认知复杂度分开算，别让条目校验的嵌套把段循环顶过护栏。
 */
std::expected<Light, Error> parseProfileLightItem(const LuaTable& item, int idx) {
	if (const auto error = checkLightKeys(item, idx))
		return std::unexpected(std::move(*error));
	const LuaValue typeValue = item["type"];
	const std::optional<float> type = typeValue.valid() ? typeValue.asFloat() : std::nullopt;
	if (!type || *type != 1.0f)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: lights[{}] {} —— 太阳是单数，场景档只允许 type=1 点光",
				idx, type ? fmt::format("type={}", *type) : std::string("缺 type"))});
	Light light;
	light.type = 1;
	light.position = readVec3(item, "position", light.position);  // 绝对层 dvec3
	light.color = glm::vec3(readVec3(item, "color", glm::dvec3(light.color)));  // 落库前收窄
	readFloat(item, "intensity", light.intensity);
	readFloat(item, "range", light.range);
	readFloat(item, "radius", light.radius);  // 灯球半径（米；0 = 理想点光 = 旧行为）
	auto orbit = parseOrbitTable(item, idx, light.position);
	if (!orbit)
		return std::unexpected(std::move(orbit).error());
	light.orbit = std::move(*orbit);  // 无 orbit 键 = nullopt = 出厂逐位不变
	auto step = parseStepTable(item, idx, light.orbit.has_value());
	if (!step)
		return std::unexpected(std::move(step).error());
	light.step = std::move(*step);
	return light;
}

/** lights 段解析：只允许显式 type=1 的点光，缺 type / type≠1 = Error。 */
std::expected<std::vector<Light>, Error> parseProfileLights(const LuaTable& root) {
	std::vector<Light> out;
	const LuaTable lights = root.getTable("lights");
	if (!lights.valid())
		return out;  // 缺段 = 没有附加点光（外景档的形态）
	for (uint32_t i = 0;; ++i) {
		const LuaTable item = lights.getTable(static_cast<int>(i));
		if (!item.valid()) {
			// 下标还在数组长度内却不是 table = 坏条目（例如 `lights = { 5 }`）。静默 break 会
			// 把后面的灯也一起吞掉，且报「没有点光」而不是「第 N 条不是表」。
			if (i < lights.size())
				return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
					fmt::format("scene profile: lights[{}] 应为 table（type/position/color/intensity/range/radius/orbit/step）",
						i + 1)});
			break;
		}
		auto light = parseProfileLightItem(item, static_cast<int>(i) + 1);
		if (!light)
			return std::unexpected(std::move(light).error());
		out.push_back(std::move(*light));
	}
	return out;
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
		std::ifstream probe{std::string(path)};
		if (!probe.is_open())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: 文件不存在 {}（scene_profile 拼错，或没拷进 build/kdx/configs/scenes/）",
					path)});
	}
	auto loaded = loadLuaConfigFile(path);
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
