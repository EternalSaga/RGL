module;
#include <glm/glm.hpp>
#include <fmt/format.h>
/**
 * scene_config_profile_parse —— 场景档里可选的 camera/cell_map/play 三段严格解析
 * （kdxbase，零设备）。从 scene_config_profile 拆出（触发点 = 文件代码行 > 500）：
 * 这三段只吃根表吐值、与 entities/lights/cutaway 的解析互不依赖，单独成模块便于守行数。
 */
export module scene_config_profile_parse;

import kdxstd;
import scene_config;   // CameraPoseOverride / SceneCameraFollow / ScenePlayConfig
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

}  // namespace Knodax
