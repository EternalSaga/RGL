module;
/**
 * scene_config_profile_parse —— 场景档里可选的 camera/cell_map/play/lights[] 段严格解析
 * （kdxbase，零设备）。从 scene_config_profile 拆出（触发点 = 文件代码行 > 500）：
 * 这些段只吃根表吐值、与 entities/cutaway 的解析互不依赖，单独成模块便于守行数
 *（lights[] 于 docs/raster_di_plan.md 阶段 0 加 mobility 后并入本模块——并入既有模块而非新模块，
 *  避免给 scene_config_profile 及下游增加 import 闭包节点）。
 */
export module scene_config_profile_parse;
import kdxglm;
import kdxfmt;

import kdxstd;
import scene_config_types;  // CameraPoseOverride / SceneCameraFollow / ScenePlayConfig
import scene_context;  // Light / LightMobility / LightOrbit / LightStep（lights[] 段）
import lua_config;    // LuaTable / LuaValue
import lua_read;      // readVec3
import vkerror;       // Error / ErrorCode

namespace Knodax {

namespace {

/** 键是否在静态白名单里。 */
template <size_t N>
bool knownKey(std::string_view key, const std::string_view (&keys)[N]) {
	return std::ranges::find(keys, key) != std::end(keys);
}

constexpr std::string_view kCameraKeys[]{"mode", "position", "target", "follow"};
constexpr std::string_view kCameraFollowKeys[]{
	"enabled", "height", "distance", "yaw", "pitch", "rotate"};
constexpr std::string_view kPlayKeys[]{"script", "hero_asset", "chest_asset"};

/** camera.follow 表解析（enabled/height/distance/yaw/pitch/rotate；严格类型与有限值）。 */
std::expected<SceneCameraFollow, Error> parseCameraFollow(const LuaTable& root) {
	const LuaTable follow = root.getTable("follow");
	if (!follow.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: camera.follow 必须是表")});
	for (auto&& kv : follow.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !knownKey(*key, kCameraFollowKeys))
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: camera.follow 未知键 '{}'（enabled/height/distance/yaw/pitch/rotate）",
					key ? *key : std::string("<非字符串键>"))});
	}
	SceneCameraFollow out;
	auto readBool = [&](const char* key, bool& dst) -> std::optional<Error> {
		const LuaValue raw = follow[key];
		if (!raw.valid())
			return std::nullopt;
		const std::optional<bool> value = raw.asBool();
		if (!value)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: camera.follow.{} 须为 bool", key)};
		dst = *value;
		return std::nullopt;
	};
	auto readDouble = [&](const char* key, double& dst) -> std::optional<Error> {
		const LuaValue raw = follow[key];
		if (!raw.valid())
			return std::nullopt;
		const std::optional<double> value = raw.asDouble();
		if (!value || !std::isfinite(*value))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: camera.follow.{} 须为有限数", key)};
		dst = *value;
		return std::nullopt;
	};
	if (auto e = readBool("enabled", out.enabled); e)
		return std::unexpected(std::move(*e));
	if (auto e = readBool("rotate", out.rotate); e)
		return std::unexpected(std::move(*e));
	if (auto e = readDouble("height", out.height); e)
		return std::unexpected(std::move(*e));
	if (auto e = readDouble("distance", out.distance); e)
		return std::unexpected(std::move(*e));
	if (out.distance < 0.0)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: camera.follow.distance 必须 >= 0（got {}）",
				out.distance)});
	if (auto e = readDouble("yaw", out.yaw); e)
		return std::unexpected(std::move(*e));
	if (auto e = readDouble("pitch", out.pitch); e)
		return std::unexpected(std::move(*e));
	return out;
}

/** play 资产 id 读取（非负整数）。 */
std::optional<Error> readPlayAsset(const LuaTable& play, const char* key,
	std::optional<uint32_t>& dst) {
	const LuaValue raw = play[key];
	if (!raw.valid())
		return std::nullopt;
	const std::optional<double> value = raw.asDouble();
	if (!value || !std::isfinite(*value) || *value < 0.0 || *value > 4294967295.0
		|| std::floor(*value) != *value)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: play.{} 必须是非负整数 asset id", key)};
	dst = static_cast<uint32_t>(*value);
	return std::nullopt;
}


constexpr std::string_view kLightItemKeys[]{"type", "position", "color", "intensity", "range", "radius",
	"mobility", "orbit", "step"};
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
				fmt::format("scene profile: lights[{}] 未知键 '{}'（type/position/color/intensity/range/radius/mobility/orbit/step；"
					"点光不用 direction）", i, key ? *key : std::string("<非字符串键>"))};
	}
	return {};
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
 * lights[i].mobility 解析：显式 "static" / "dynamic" 优先；缺键由 orbit/step 派生
 *（运行期会移动 ⟹ Dynamic）；非法值点名 lights[i].mobility 拒绝。
 * @param item lights 单条目
 * @param idx 1 起的灯序号
 * @param light 已被前面字段填好的灯（orbit/step 已解析 ⟹ 派生输入在位）
 * @return 首个错误；nullopt = 合法
 */
std::optional<Error> applyProfileLightMobility(const LuaTable& item, int idx, Light& light) {
	const LuaValue raw = item["mobility"];
	if (!raw.valid()) {
		light.mobility = defaultLightMobility(
			light.orbit.has_value() || light.step.has_value());
		return std::nullopt;
	}
	const std::optional<std::string> text = raw.asString();
	const std::optional<LightMobility> parsed =
		text ? tryParseLightMobility(*text) : std::nullopt;
	if (!parsed)
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: lights[{}].mobility 须为 \"static\" 或 \"dynamic\"", idx)};
	light.mobility = *parsed;
	return std::nullopt;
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
	if (const auto error = applyProfileLightMobility(item, idx, light))
		return std::unexpected(std::move(*error));
	return light;
}


}  // namespace

/** camera 表键白名单检查。 */
std::optional<Error> validateCameraKeys(const LuaTable& cam) {
	for (auto&& kv : cam.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !knownKey(*key, kCameraKeys))
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: camera 未知键 '{}'（mode/position/target/follow）",
					key ? *key : std::string("<非字符串键>"))};
	}
	return std::nullopt;
}

/** camera 段解析（mode/position/target/follow）；缺段 = 不覆盖。 */
export std::expected<std::optional<CameraPoseOverride>, Error> parseProfileCameraSection(
	const LuaTable& root) {
	const LuaTable cam = root.getTable("camera");
	if (!cam.valid())
		return std::optional<CameraPoseOverride>{};
	if (const auto error = validateCameraKeys(cam))
		return std::unexpected(std::move(*error));
	CameraPoseOverride pose;
	if (const std::optional<std::string> mode = cam["mode"].asString()) {
		if (*mode != "fps" && *mode != "trackball")
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: camera.mode '{}'（want fps|trackball）", *mode)});
		pose.mode = *mode;
	}
	const bool hasPosition = cam.getTable("position").valid();
	const bool hasTarget = cam.getTable("target").valid();
	if (hasPosition != hasTarget)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: camera 的 position 与 target 要么都给、要么都不给")});
	if (hasPosition) {
		pose.position = readVec3(cam, "position", glm::dvec3{0.0});
		pose.target = readVec3(cam, "target", glm::dvec3{0.0});
	}
	if (cam["follow"].valid()) {
		auto follow = parseCameraFollow(cam);
		if (!follow)
			return std::unexpected(std::move(follow).error());
		pose.follow = *follow;
	}
	return std::optional<CameraPoseOverride>{std::move(pose)};
}

/** cell_map 段解析：相对配置目录的安全相对路径（缺段 = 沿用缺省）。 */
export std::expected<std::optional<std::string>, Error> parseProfileCellMapSection(
	const LuaTable& root) {
	const LuaValue raw = root["cell_map"];
	if (!raw.valid())
		return std::optional<std::string>{};
	const std::optional<std::string> text = raw.asString();
	if (!text || text->empty())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: cell_map 必须是非空相对路径字符串")});
	const std::string& path = *text;
	const bool unsafe = path.front() == '/' || path.find('\\') != std::string::npos
		|| path.find("..") != std::string::npos || path.find(':') != std::string::npos
		|| path.find("//") != std::string::npos;
	if (unsafe)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: cell_map '{}' 必须是配置目录下的安全相对路径"
				"（不许绝对路径/反斜杠/`..`/盘符）", path)});
	return std::optional<std::string>{path};
}

/** play.script 读取（存在必须是非空字符串）。 */
std::optional<Error> readPlayScript(const LuaTable& play, std::optional<std::string>& dst) {
	const LuaValue raw = play["script"];
	if (!raw.valid())
		return std::nullopt;
	const std::optional<std::string> script = raw.asString();
	if (!script || script->empty())
		return Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: play.script 必须是非空字符串")};
	dst = *script;
	return std::nullopt;
}

/** play 段解析（每场景控制器/资产 id；与全局 scene.lua play 互斥）。 */
export std::expected<ScenePlayConfig, Error> parseProfilePlaySection(const LuaTable& root) {
	const LuaTable play = root.getTable("play");
	if (!play.valid())
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: play 必须是表（script/hero_asset/chest_asset）")});
	for (auto&& kv : play.entries()) {
		const std::optional<std::string> key = kv.first.asString();
		if (!key || !knownKey(*key, kPlayKeys))
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene profile: play 未知键 '{}'（script/hero_asset/chest_asset）",
					key ? *key : std::string("<非字符串键>"))});
	}
	ScenePlayConfig out;
	if (auto e = readPlayScript(play, out.script); e)
		return std::unexpected(std::move(*e));
	if (auto e = readPlayAsset(play, "hero_asset", out.heroAsset); e)
		return std::unexpected(std::move(*e));
	if (auto e = readPlayAsset(play, "chest_asset", out.chestAsset); e)
		return std::unexpected(std::move(*e));
	if (!out.script && !out.heroAsset && !out.chestAsset)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene profile: play 不能为空表（至少写 script/hero_asset/chest_asset 之一）")});
	return out;
}


/**
 * 解析场景档 `lights` 数组（附加点光列表）。
 *
 * 缺 `lights` 段 = 返回空表（外景档形态）；数组内非 table 条目 / 单灯条目非法 = 显式
 * Error 并点名下标（不静默跳过，防止「后面的灯一起被吞」）。
 * @param root 场景档 Lua 根表
 * @return 解析出的灯列表；任一灯条目非法时返回错误
 */
export std::expected<std::vector<Light>, Error> parseProfileLights(const LuaTable& root) {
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
					fmt::format("scene profile: lights[{}] 应为 table（type/position/color/intensity/range/radius/mobility/orbit/step）",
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


}  // namespace Knodax
