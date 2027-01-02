module;
/**
 * playground_config —— `shader_playground` 配置文件 `playground.lua` 的**纯值类型 +
 * 严格解析/装载层**（kdxbase，零设备；解析只吃已执行好的 Lua 表，文件 IO 收在单独入口）。
 *
 * ## 这条缝是什么
 *
 * 输入 = `loadLuaConfigFile` / `parseLuaConfig` 已执行好的根表（或一个文件路径）；
 * 输出 = `PlaygroundConfig`（当前选中的 playground profile 名 + 全部命名 profile）。
 * 渲染/相机/热重载都不认识本模块；它是“默认运行 profile 的选择权归 shader_playground
 * 子系统”的数据契约，核心启动流只承接它投影出的场景档名。
 *
 * ## 严格 schema（拒绝即 `ErrorCode::ConfigLoadFailed`，消息点名键/名字）
 *
 * - 根只允许两个键：`profile`（必填、非空字符串）与 `profiles`（必填、非空表）；
 * - `profiles` 的每个键必须是非空字符串，子表白名单 = `scene_profile`（必填、非空字符串）、
 *   `anchor`（可选 bool，缺省 false）、`rtgi_di`（可选 bool，缺省“不覆盖”）、
 *   `di_producer` / `gi_producer` / `ao_producer` / `point_shadows`（可选非空字符串，缺省
 *   “不覆盖”；本模块只判类型/非空，枚举合法值由启动期主路径调用 runtime_config::
 *   parseDiProducer/parseGiProducer/parseAoProducer 与 shadow_config::parsePointShadowMode
 *   单一来源校验并 fail-fast，不在这里抄第二份合法值清单）；
 * - 未知键、非字符串键、类型错、空名字、空串、空 `profiles`、`profile` 指向不存在的
 *   档位一律拒绝；枚举合法值由启动期单源解析器拒绝（不在本模块判）。
 *
 * `anchor` = 锚点 profile 标记（结构性关闭交互输入与热重载，见 subsystem_playground /
 * main:startup / main:subsystems）；`rtgi_di` = 可选 runtime.rtgiDi 覆盖（今天仅
 * anchor_int 需要，启动流把它真正写进 RuntimeConfig，不是假字段）。四个 producer/阴影
 * 键是纯光栅 profile 的显式覆盖（逐字段写入 RuntimeConfig/ShadowConfig，不新建全局 tier
 * 预设）。固定采集帧由门禁命令 `--start-frame 64` 保证，固定场景/机位由 `scene_profile`
 * 决定，因此这里不登记假字段。
 */
export module playground_config;
import kdxfmt;

import kdxstd;
import vkerror;
import lua_config;
import lua_roles_generated;

namespace Knodax {

/** 一个命名 playground profile 的配置（`playground.lua` 的 `profiles.<name>`）。 */
export struct PlaygroundProfile {
	std::string sceneProfile;  ///< 要装的场景档名（scenes/<name>.lua；非空）
	bool anchor = false;  ///< 锚点 profile：结构性关闭交互输入与 shader 热重载
	std::optional<bool> rtgiDi;  ///< 可选 runtime.rtgiDi 覆盖（nullopt = 不覆盖）
	std::optional<std::string> diProducer;  ///< 可选 runtime.diProducer 覆盖
	std::optional<std::string> giProducer;  ///< 可选 runtime.giProducer 覆盖
	std::optional<std::string> aoProducer;  ///< 可选 runtime.aoProducer 覆盖
	std::optional<std::string> pointShadows;  ///< 可选 shadow.pointShadows 覆盖（原串，启动期单源校验）
};

/** `playground.lua` 的解析产物（全部字段来自配置，无隐藏默认回落）。 */
export struct PlaygroundConfig {
	std::string profile;  ///< 本次启动选中的 profile 名（必填，必须存在于 profiles）
	std::map<std::string, PlaygroundProfile> profiles;  ///< profile 名 → 配置（按名字有序）

	/** 当前选中的 profile 配置（parse 已保证 profile 存在于 profiles）。 */
	[[nodiscard]] const PlaygroundProfile& selectedProfile() const {
		return profiles.at(profile);
	}
};

/**
 * 解析 playground.lua 根表（语义见文件头：两键必填、严格 schema、引用必须存在）。
 * @param root 已执行好的 Lua 根表
 * @return PlaygroundConfig；失败 = ConfigLoadFailed，message 点名键/名字/原因
 */
export [[nodiscard]] std::expected<PlaygroundConfig, Error> parsePlaygroundConfig(
	const LuaTable& root);

/**
 * 读取并解析 `playground.lua` 文件（文件读取失败/语法错/严格校验失败都带路径）。
 * @param path 配置文件路径
 * @return PlaygroundConfig；失败 = ConfigLoadFailed，message 带路径与原因
 */
export [[nodiscard]] std::expected<PlaygroundConfig, Error> loadPlaygroundConfig(
	std::string_view path);

namespace {

/** 构造 ConfigLoadFailed（值通道，不抛异常）。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/**
 * 表键白名单校验：只允许列出的字符串键；未知键/非字符串键都拒并点名。
 * @param table 待检查的表
 * @param allowed 允许的字符串键
 * @param where 错误消息里的表位置（root / profiles.<name>）
 * @return nullopt = 通过；有值 = 可读错误
 */
[[nodiscard]] std::optional<Error> lintKeys(const LuaTable& table,
	std::span<const std::string_view> allowed, std::string_view where) {
	for (const auto& [key, value] : table.entries()) {
		(void)value;
		const auto name = key.asString();
		if (!name)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("playground config: {}: keys must be strings, got {}", where,
					luaTypeName(key.get_type()))};
		bool known = false;
		for (const std::string_view candidate : allowed)
			if (*name == candidate) {
				known = true;
				break;
			}
		if (!known)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("playground config: {}: unknown key '{}'", where, *name)};
	}
	return std::nullopt;
}

/**
 * 读必填非空字符串键（缺键 / 非字符串 / 空串分别点名）。
 * @param table 所在表
 * @param key 键名
 * @param where 表位置（root / profiles.<name>）
 * @return 字符串；失败 = 可读错误
 */
[[nodiscard]] std::expected<std::string, Error> requiredString(const LuaTable& table,
	std::string_view key, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return bad(fmt::format("playground config: {}: key '{}' is required", where, key));
	const auto text = value.asString();
	if (!text)
		return bad(fmt::format("playground config: {}: key '{}' must be a string, got {}", where,
			key, luaTypeName(value.get_type())));
	if (text->empty())
		return bad(fmt::format("playground config: {}: key '{}' must be a non-empty string", where,
			key));
	return *text;
}

/**
 * 读可选布尔键（缺键 = nullopt；存在但非 boolean = 可读错误并点名类型）。
 * @param table 所在表
 * @param key 键名
 * @param where 表位置（root / profiles.<name>）
 * @return 布尔值（缺键 nullopt）；失败 = 可读错误
 */
[[nodiscard]] std::expected<std::optional<bool>, Error> optionalBool(const LuaTable& table,
	std::string_view key, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return std::optional<bool>{};
	const auto parsed = value.asBool();
	if (!parsed)
		return bad(fmt::format("playground config: {}: key '{}' must be a boolean, got {}", where,
			key, luaTypeName(value.get_type())));
	return std::optional<bool>{*parsed};
}

/**
 * 读可选非空字符串键：缺键 = nullopt；存在但非字符串 = 点名类型；空串 = 点名非空。
 * 枚举合法值不在这里判（避免与 runtime_config/shadow_config 单源解析器出现第二份清单），
 * 由启动期调用方经各自解析器 fail-fast。
 * @param table 所在表 @param key 键名 @param where 表位置
 * @return 字符串（缺键 nullopt）；失败 = ConfigLoadFailed
 */
[[nodiscard]] std::expected<std::optional<std::string>, Error> optionalNonEmptyString(
	const LuaTable& table, std::string_view key, std::string_view where) {
	const LuaValue value = table[key];
	if (!value.valid())
		return std::optional<std::string>{};
	const auto text = value.asString();
	if (!text)
		return bad(fmt::format("playground config: {}: key '{}' must be a string, got {}", where,
			key, luaTypeName(value.get_type())));
	if (text->empty())
		return bad(fmt::format("playground config: {}: key '{}' must be a non-empty string",
			where, key));
	return std::optional<std::string>{*text};
}

/** 解析单个 `profiles.<name>` 条目（子表白名单：scene_profile / anchor / rtgi_di +
 *  di_producer / gi_producer / ao_producer / point_shadows）。 */
[[nodiscard]] std::expected<PlaygroundProfile, Error> parseProfileEntry(std::string_view name,
	const LuaValue& value) {
	const LuaTable entry = asTable(value);
	if (!entry.valid())
		return bad(fmt::format("playground config: profiles.{} must be a table, got {}", name,
			luaTypeName(value.get_type())));
	const std::string where = fmt::format("profiles.{}", name);
	constexpr std::string_view kProfileKeys[]{"scene_profile", "anchor", "rtgi_di",
		"di_producer", "gi_producer", "ao_producer", "point_shadows"};
	if (auto error = lintKeys(entry, kProfileKeys, where))
		return std::unexpected(std::move(*error));
	auto sceneProfile = requiredString(entry, "scene_profile", where);
	if (!sceneProfile)
		return std::unexpected(std::move(sceneProfile.error()));
	auto anchor = optionalBool(entry, "anchor", where);
	if (!anchor)
		return std::unexpected(std::move(anchor.error()));
	auto rtgiDi = optionalBool(entry, "rtgi_di", where);
	if (!rtgiDi)
		return std::unexpected(std::move(rtgiDi.error()));
	auto diProducer = optionalNonEmptyString(entry, "di_producer", where);
	if (!diProducer)
		return std::unexpected(std::move(diProducer.error()));
	auto giProducer = optionalNonEmptyString(entry, "gi_producer", where);
	if (!giProducer)
		return std::unexpected(std::move(giProducer.error()));
	auto aoProducer = optionalNonEmptyString(entry, "ao_producer", where);
	if (!aoProducer)
		return std::unexpected(std::move(aoProducer.error()));
	auto pointShadows = optionalNonEmptyString(entry, "point_shadows", where);
	if (!pointShadows)
		return std::unexpected(std::move(pointShadows.error()));
	return PlaygroundProfile{.sceneProfile = std::move(*sceneProfile),
		.anchor = anchor->value_or(false), .rtgiDi = *rtgiDi,
		.diProducer = std::move(*diProducer), .giProducer = std::move(*giProducer),
		.aoProducer = std::move(*aoProducer), .pointShadows = std::move(*pointShadows)};
}

/**
 * 解析 `profiles` 段：非空表，每键非空字符串 → 子表白名单（scene_profile/anchor/rtgi_di/
 * di_producer/gi_producer/ao_producer/point_shadows）。
 * @param root 根表
 * @return 有序 map；失败 = ConfigLoadFailed 并点名 profile 名/键
 */
[[nodiscard]] std::expected<std::map<std::string, PlaygroundProfile>, Error> parseProfiles(
	const LuaTable& root) {
	const LuaValue profilesValue = root["profiles"];
	if (!profilesValue.valid())
		return bad("playground config: root: key 'profiles' is required");
	const LuaTable profilesTable = asTable(profilesValue);
	if (!profilesTable.valid())
		return bad(fmt::format("playground config: root: key 'profiles' must be a table, got {}",
			luaTypeName(profilesValue.get_type())));
	if (profilesTable.entries().empty())
		return bad("playground config: root: key 'profiles' must be a non-empty table");
	std::map<std::string, PlaygroundProfile> profiles;
	for (const auto& [key, value] : profilesTable.entries()) {
		const auto name = key.asString();
		if (!name || name->empty())
			return bad(fmt::format(
				"playground config: profiles: profile names must be non-empty strings, got {}",
				name ? "empty string" : luaTypeName(key.get_type())));
		auto entry = parseProfileEntry(*name, value);
		if (!entry)
			return std::unexpected(std::move(entry.error()));
		profiles.emplace(*name, std::move(*entry));
	}
	return profiles;
}

}  // namespace

/** 解析 playground.lua 根表（接口语义见上方声明注释）。 */
std::expected<PlaygroundConfig, Error> parsePlaygroundConfig(const LuaTable& root) {
	if (!root.valid())
		return bad("playground config: root must be a table");
	constexpr std::string_view kRootKeys[]{"profile", "profiles"};
	if (auto error = lintKeys(root, kRootKeys, "root"))
		return std::unexpected(std::move(*error));
	auto profile = requiredString(root, "profile", "root");
	if (!profile)
		return std::unexpected(std::move(profile.error()));
	auto profiles = parseProfiles(root);
	if (!profiles)
		return std::unexpected(std::move(profiles.error()));
	if (!profiles->contains(*profile))
		return bad(fmt::format(
			"playground config: key 'profile' = '{}' does not name a profile in 'profiles'",
			*profile));
	PlaygroundConfig config;
	config.profile = std::move(*profile);
	config.profiles = std::move(*profiles);
	return config;
}

/** 读取并解析 playground.lua 文件（接口语义见上方声明注释）。 */
std::expected<PlaygroundConfig, Error> loadPlaygroundConfig(std::string_view path) {
	auto loaded = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	if (!loaded)
		return bad(fmt::format("playground config ({}): {}", path, loaded.error()));
	auto parsed = parsePlaygroundConfig(*loaded);
	if (!parsed)
		return bad(fmt::format("playground config ({}): {}", path, parsed.error().message));
	return std::move(*parsed);
}

}  // namespace Knodax
