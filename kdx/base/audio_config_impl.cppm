module;
#include <fmt/format.h>
/**
 * audio_config 的实现分区（module audio_config:impl;）：未知键 lint、标量读取、clips /
 * events / music 三段校验与根表编排。接口只留类型与声明（BMI 不含 fmt 与解析函数体）。
 */
module audio_config:impl;

import audio_config;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {
namespace {

using ConfigResult = std::expected<AudioConfig, Error>;

/** 构造 ConfigLoadFailed（值通道，不抛异常）。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 未知键 lint：present 里不在 allow 中的字符串键 = 拒；非字符串键也拒（配置表不用数组）。 */
[[nodiscard]] std::optional<Error> lintKeys(const LuaTable& table,
	std::span<const std::string_view> allowed, std::string_view where) {
	for (const auto& [key, value] : table.entries()) {
		(void)value;
		const auto name = key.asString();
		if (!name)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("audio config: {}: table keys must be strings, got {}", where,
					luaTypeName(key.get_type()))};
		bool known = false;
		for (const auto candidate : allowed)
			if (*name == candidate) {
				known = true;
				break;
			}
		if (!known)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("audio config: {}: unknown key '{}'", where, *name)};
	}
	return std::nullopt;
}

/** 读可选布尔键；缺键 = fallback，存在但非布尔 = 错误。 */
[[nodiscard]] std::expected<bool, Error> optionalBool(const LuaTable& table, const char* key,
	bool fallback, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return fallback;
	const auto parsed = value.asBool();
	if (!parsed)
		return bad(fmt::format("audio config: {}.{} must be a boolean, got {}", where, key,
			luaTypeName(value.get_type())));
	return *parsed;
}

/** 读可选非负有限音量；缺键 = fallback。 */
[[nodiscard]] std::expected<double, Error> optionalVolume(const LuaTable& table, const char* key,
	double fallback, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return fallback;
	const auto parsed = value.asDouble();
	if (!parsed)
		return bad(fmt::format("audio config: {}.{} must be a number, got {}", where, key,
			luaTypeName(value.get_type())));
	if (!std::isfinite(*parsed) || *parsed < 0.0)
		return bad(fmt::format("audio config: {}.{} = {} must be finite and >= 0", where, key,
			*parsed));
	return *parsed;
}

/** 读必填非空字符串。 */
[[nodiscard]] std::expected<std::string, Error> requiredString(const LuaTable& table,
	const char* key, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return bad(fmt::format("audio config: {}.{} is required", where, key));
	const auto parsed = value.asString();
	if (!parsed)
		return bad(fmt::format("audio config: {}.{} must be a string, got {}", where, key,
			luaTypeName(value.get_type())));
	if (parsed->empty())
		return bad(fmt::format("audio config: {}.{} must be a non-empty string", where, key));
	return *parsed;
}

/** 解析单个 clip 条目（file 必填，spatial/volume 可选；未知键拒绝）。 */
[[nodiscard]] std::expected<AudioClipConfig, Error> parseClipEntry(const LuaTable& clipTable,
	std::string_view name) {
	constexpr std::string_view kClipKeys[]{"file", "spatial", "volume"};
	const std::string where = fmt::format("clips.{}", name);
	if (auto error = lintKeys(clipTable, kClipKeys, where))
		return std::unexpected(std::move(*error));
	auto file = requiredString(clipTable, "file", where);
	if (!file)
		return std::unexpected(std::move(file.error()));
	auto spatial = optionalBool(clipTable, "spatial", false, where);
	if (!spatial)
		return std::unexpected(std::move(spatial.error()));
	auto volume = optionalVolume(clipTable, "volume", 1.0, where);
	if (!volume)
		return std::unexpected(std::move(volume.error()));
	return AudioClipConfig{.file = std::move(*file), .spatial = *spatial, .volume = *volume};
}

/** 解析 clips 段（可缺省；存在则必须是表，逐条校验 clip 名与字段）。 */
[[nodiscard]] std::expected<std::map<std::string, AudioClipConfig>, Error> parseClips(
	const LuaTable& root) {
	const LuaValue clipsValue = root["clips"];
	if (!clipsValue.valid())
		return std::map<std::string, AudioClipConfig>{};
	const LuaTable clipsTable = asTable(clipsValue);
	if (!clipsTable.valid())
		return bad(fmt::format("audio config: 'clips' must be a table, got {}",
			luaTypeName(clipsValue.get_type())));
	std::map<std::string, AudioClipConfig> clips;
	for (const auto& [key, value] : clipsTable.entries()) {
		const auto name = key.asString();
		if (!name || name->empty())
			return bad("audio config: clip names must be non-empty strings");
		const LuaTable clipTable = asTable(value);
		if (!clipTable.valid())
			return bad(fmt::format("audio config: clips.{} must be a table, got {}", *name,
				luaTypeName(value.get_type())));
		auto clip = parseClipEntry(clipTable, *name);
		if (!clip)
			return std::unexpected(std::move(clip.error()));
		clips.emplace(*name, std::move(*clip));
	}
	return clips;
}

/** 解析 events 段（事件名 → clip 名；引用不存在的 clip = 配置期拒绝）。 */
[[nodiscard]] std::expected<std::map<std::string, std::string>, Error> parseEvents(
	const LuaTable& root, const std::map<std::string, AudioClipConfig>& clips) {
	const LuaValue eventsValue = root["events"];
	if (!eventsValue.valid())
		return std::map<std::string, std::string>{};
	const LuaTable eventsTable = asTable(eventsValue);
	if (!eventsTable.valid())
		return bad(fmt::format("audio config: 'events' must be a table, got {}",
			luaTypeName(eventsValue.get_type())));
	std::map<std::string, std::string> events;
	for (const auto& [key, value] : eventsTable.entries()) {
		const auto eventName = key.asString();
		if (!eventName || eventName->empty())
			return bad("audio config: event names must be non-empty strings");
		const auto clipName = value.asString();
		if (!clipName)
			return bad(fmt::format("audio config: events['{}'] must be a clip name string, got {}",
				*eventName, luaTypeName(value.get_type())));
		if (clipName->empty())
			return bad(fmt::format("audio config: events['{}'] clip name is empty", *eventName));
		if (!clips.contains(*clipName))
			return bad(fmt::format("audio config: events['{}'] references unknown clip '{}'",
				*eventName, *clipName));
		events.emplace(*eventName, *clipName);
	}
	return events;
}

/** 解析可选 music 段（必须指向已存在的 clip）。 */
[[nodiscard]] std::expected<std::optional<std::string>, Error> parseMusic(const LuaTable& root,
	const std::map<std::string, AudioClipConfig>& clips) {
	const LuaValue musicValue = root["music"];
	if (!musicValue.valid())
		return std::optional<std::string>{};
	const auto music = musicValue.asString();
	if (!music)
		return bad(fmt::format("audio config: 'music' must be a string, got {}",
			luaTypeName(musicValue.get_type())));
	if (music->empty())
		return bad("audio config: 'music' must be a non-empty clip name");
	if (!clips.contains(*music))
		return bad(fmt::format("audio config: 'music' references unknown clip '{}'", *music));
	return *music;
}

}  // namespace

std::expected<AudioConfig, Error> parseAudioConfig(const LuaTable& root) {
	if (!root.valid())
		return bad("audio config: root must be a table");
	constexpr std::string_view kRootKeys[]{
		"enabled", "listener", "master_volume", "clips", "events", "music"};
	if (auto error = lintKeys(root, kRootKeys, "root"))
		return std::unexpected(std::move(*error));

	auto enabled = optionalBool(root, "enabled", true, "root");
	if (!enabled)
		return std::unexpected(std::move(enabled.error()));

	std::string listener = "camera";
	if (const LuaValue listenerValue = root["listener"]; listenerValue.valid()) {
		const auto parsed = listenerValue.asString();
		if (!parsed)
			return bad(fmt::format("audio config: 'listener' must be a string, got {}",
				luaTypeName(listenerValue.get_type())));
		if (*parsed != "camera")
			return bad(fmt::format("audio config: 'listener' = '{}' unknown (allowed: camera)",
				*parsed));
		listener = *parsed;
	}

	auto masterVolume = optionalVolume(root, "master_volume", 1.0, "root");
	if (!masterVolume)
		return std::unexpected(std::move(masterVolume.error()));
	auto clips = parseClips(root);
	if (!clips)
		return std::unexpected(std::move(clips.error()));
	auto events = parseEvents(root, *clips);
	if (!events)
		return std::unexpected(std::move(events.error()));
	auto music = parseMusic(root, *clips);
	if (!music)
		return std::unexpected(std::move(music.error()));

	AudioConfig config;
	config.enabled = *enabled;
	config.listener = std::move(listener);
	config.masterVolume = *masterVolume;
	config.clips = std::move(*clips);
	config.events = std::move(*events);
	config.music = std::move(*music);
	return config;
}

}  // namespace Knodax
