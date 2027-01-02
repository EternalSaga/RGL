module;
/**
 * subsystem_manifest —— 子系统清单与 `subsystems.lua` 子集校验（kdxbase，纯 CPU、零设备、零文件 IO）。
 *
 * ## 这条缝是什么
 *
 * 输入 = 一张已经执行好的 `subsystems.lua` 根表 + 一份“受支持子系统完整清单”；
 * 输出 = 本次启动要加载的 `SubsystemSelection`。文件在哪、什么时候读归组合根
 * （`main:startup::loadAllConfigs`），本模块只解析表；不需要 VkDevice 也不需要 Lua VM
 * ⟹ 住 kdxbase，`just test` 可直接喂 `parseLuaConfig` 的句柄做闭式断言。
 *
 * ## 两份清单，职责不同
 *
 * - `supportedSubsystems()` = 程序内唯一注册表：列出所有**已实现并接线**的子系统。
 *   新增子系统时必须同时登记实现与这份清单（测试保证不重不漏）；没登记在册的名字
 *   在配置里出现即拒，不允许“拼错名字静默不加载”。
 * - 某配置目录的 `subsystems.lua` = 本次启动加载的子集：数组表，每项
 *   `{ name = "<名字>", config = "<相对配置目录的路径>" }`；空表 = 零挂载。
 *
 * ## 校验口径（严格拒绝，不静默跳过）
 *
 * - 根必须是数组形态（键为从 0 起的连续整数），元素必须是表；仅允许 `name` / `config`
 *   两个字符串键，未知键或非字符串键一律 `ErrorCode::ConfigLoadFailed` 并点名条目与键；
 * - `name` 非空字符串、必须命中 catalog，重复 name 拒绝；
 * - catalog 条目 `requiresConfig = true` 时 `config` 必填且非空；
 * - `config` 若给出必须是配置目录下的安全相对路径：非空、非绝对（不以 `/` 开头）、
 *   无 `..` 路径段，**反斜杠直接拒绝**（不当作分隔符——配置路径只用 `/`，避免两平台
 *   语义分叉）；`config` 省略 = 该子系统无配置入口；
 * - catalog 条目的每个 dependency 必须都在本次 selection 里声明，缺失时点名缺少的子系统。
 *
 * ## 注册表对账（`validateSubsystemHookIds`，阶段 3a）
 *
 * app 侧静态 `SubsystemHooks` 表的 id 集合必须与 `supportedSubsystems()` 的 name 集合相等：
 * 重复 hook id / manifest 有而 hooks 无 / hooks 有而 manifest 无都返回 `ConfigLoadFailed`
 * 并点名具体 id。`main:subsystems::resolveSubsystemStartupProfile` 在启动期调用它做响亮失败，
 * `tests/test_subsystem_hooks.cppm` 另在源码树侧做同样集合对账。
 */
export module subsystem_manifest;
import kdxfmt;

import kdxstd;
import vkerror;
import lua_config;

namespace Knodax {

/** 一个受支持子系统的清单条目（静态注册表元素；`supportedSubsystems()` 的元素类型）。 */
export struct SubsystemDesc {
	std::string_view name;  ///< 子系统名（与 subsystems.lua 的 name 精确匹配，清单内唯一）
	bool requiresConfig = false;  ///< true = 本次声明必须给出非空 config 路径
	std::span<const std::string_view> dependencies{};  ///< 依赖的子系统名（都必须在本次 selection 中声明）
};

/** `subsystems.lua` 里一条通过的声明（按清单声明顺序保存在 selection 中）。 */
export struct SubsystemEntry {
	std::string name;  ///< 子系统名（已命中 catalog）
	std::optional<std::string> config;  ///< 相对配置目录的配置入口；nullopt = 无配置入口
};

/** 本次启动声明的子系统子集（声明顺序 = 数组顺序）。 */
export struct SubsystemSelection {
	std::vector<SubsystemEntry> entries;  ///< 已校验的声明条目（保序）

	/**
	 * 本次声明里是否包含某子系统。
	 * @param name 子系统名
	 * @return true = 已声明
	 */
	[[nodiscard]] bool contains(std::string_view name) const { return find(name) != nullptr; }

	/**
	 * 按名字查已声明的条目。
	 * @param name 子系统名
	 * @return 条目指针；未声明 = nullptr
	 */
	[[nodiscard]] const SubsystemEntry* find(std::string_view name) const {
		for (const SubsystemEntry& entry : entries)
			if (entry.name == name)
				return &entry;
		return nullptr;
	}
};

/**
 * 受支持子系统完整清单（程序内唯一注册表）。
 *
 * 🔴 当前登记真正已实现并接线的 `audio`（requiresConfig=true，无依赖）、`cellmap`
 * （requiresConfig=false，无依赖；文档路径来自场景档 `SceneConfig::cellMapPath`，不写死在
 * 清单配置里）、`shader_playground`（requiresConfig=true，无依赖；配置入口 `playground.lua`，
 * 默认运行 profile 的选择归它，核心只保留中性的配置装载/投影）与 `training`（dev-only 训练
 * 子系统：requiresConfig=true，配置入口 `training.lua`；出厂 `configs/subsystems.lua` 不声明
 * ⟹ 零注册/零缓冲/零帧钩子/零特性；阶段 4b 起仅 `KDX_TRAINING=ON` 构建时登记，OFF 构建
 * 声明 training = 解析期未知子系统响亮失败）。新增子系统时必须同时登记
 * 实现与这份清单——tests/test_subsystem_manifest.cppm 的阳性断言钉住不重不漏。
 * @return 静态清单视图（元素顺序 = 默认挂载顺序）
 */
export std::span<const SubsystemDesc> supportedSubsystems();

/**
 * 解析并校验 `subsystems.lua` 根表（语义见文件头：数组根 / 仅 name·config / 命中 catalog /
 * 重复拒 / requiresConfig 必填 / config 安全相对路径 / 依赖必须都声明）。
 * @param root 已执行好的 Lua 根表（数组形态的子系统声明表）
 * @param catalog 受支持子系统完整清单（调用方通常传 `supportedSubsystems()`；测试可传自造表）
 * @return SubsystemSelection；失败 = ConfigLoadFailed，message 点名条目/键/缺失依赖
 */
export [[nodiscard]] std::expected<SubsystemSelection, Error> parseSubsystemManifest(
	const LuaTable& root, std::span<const SubsystemDesc> catalog);

/**
 * 子系统静态 hooks 表 id 与 manifest 清单集合对账（`main:subsystems` 启动期调用）。
 *
 * 三条判据逐条响亮失败（ConfigLoadFailed，消息点名具体 id）：
 *  - hookIds 有重复 → `duplicate hook id '<id>'`；
 *  - catalog 有而 hookIds 无 → `manifest subsystem '<name>' has no hooks descriptor`；
 *  - hookIds 有而 catalog 无 → `unknown hook id '<id>' (not in supportedSubsystems())`。
 * 两侧都空 / 集合恰好相等 → nullopt（通过）。
 * @param catalog 受支持子系统完整清单（调用方传 `supportedSubsystems()`；测试可传自造表）
 * @param hookIds 静态 hooks 表收集到的子系统 id（保表序）
 * @return nullopt = 集合相等且无重复；有值 = 第一处不匹配的可读错误
 */
export std::optional<Error> validateSubsystemHookIds(std::span<const SubsystemDesc> catalog,
	std::span<const std::string_view> hookIds);

namespace {

/** 构造 ConfigLoadFailed（值通道，不抛异常）。 */
[[nodiscard]] std::unexpected<Error> bad(std::string message) {
	return std::unexpected(Error{ErrorCode::ConfigLoadFailed, std::move(message)});
}

/** 在 catalog 里按名字找条目；不存在 = nullptr。 */
[[nodiscard]] const SubsystemDesc* catalogEntryOf(std::span<const SubsystemDesc> catalog,
	std::string_view name) {
	for (const SubsystemDesc& desc : catalog)
		if (desc.name == name)
			return &desc;
	return nullptr;
}

/** 根必须是数组形态：键为从 0 起的连续整数（`{ a = ... }` / 混映射键都不收）。 */
[[nodiscard]] std::optional<Error> lintArrayRoot(const LuaTable& root) {
	int expected = 0;
	for (const auto& [key, value] : root.entries()) {
		(void)value;
		const auto index = key.asInt();
		if (!index)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems manifest: root must be array-shaped, got {} key",
					luaTypeName(key.get_type()))};
		if (*index != expected)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems manifest: root must be array-shaped, expected index {} got {}",
					expected, *index)};
		++expected;
	}
	return std::nullopt;
}

/** 条目表只允许字符串键 `name` / `config`；未知键与非字符串键都拒。 */
[[nodiscard]] std::optional<Error> lintEntryKeys(const LuaTable& entry, size_t index) {
	for (const auto& [key, value] : entry.entries()) {
		(void)value;
		const auto name = key.asString();
		if (!name)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems manifest: entry {}: keys must be strings, got {}", index,
					luaTypeName(key.get_type()))};
		if (*name != "name" && *name != "config")
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems manifest: entry {}: unknown key '{}'", index, *name)};
	}
	return std::nullopt;
}

/** 必填非空字符串 name。 */
[[nodiscard]] std::expected<std::string, Error> readEntryName(const LuaTable& entry,
	size_t index) {
	const LuaValue value = entry["name"];
	if (!value.valid())
		return bad(fmt::format("subsystems manifest: entry {}: key 'name' is required", index));
	const auto name = value.asString();
	if (!name)
		return bad(fmt::format("subsystems manifest: entry {}: key 'name' must be a string, got {}",
			index, luaTypeName(value.get_type())));
	if (name->empty())
		return bad(fmt::format(
			"subsystems manifest: entry {}: key 'name' must be a non-empty string", index));
	return *name;
}

/**
 * 可选 config 路径：给出时必须是安全相对路径（非空、非绝对、无 `..` 段、无 `\`）。
 * 反斜杠**直接拒绝**而不是当分隔符：配置路径统一只用 `/`，免得两平台切段语义分叉。
 */
[[nodiscard]] std::optional<std::string> unsafeConfigPathReason(std::string_view path) {
	if (path.empty())
		return "empty";
	if (path.find('\\') != std::string_view::npos)
		return "backslash not allowed";
	if (path.front() == '/')
		return "absolute path not allowed";
	size_t start = 0;
	while (start <= path.size()) {
		const size_t slash = path.find('/', start);
		const size_t end = slash == std::string_view::npos ? path.size() : slash;
		if (path.substr(start, end - start) == "..")
			return "'..' segment not allowed";
		if (slash == std::string_view::npos)
			break;
		start = slash + 1;
	}
	return std::nullopt;
}

/** 可选 config 键：缺键 = nullopt；给出则必须是非空字符串 + 安全相对路径。 */
[[nodiscard]] std::expected<std::optional<std::string>, Error> readEntryConfig(
	const LuaTable& entry, size_t index, std::string_view name) {
	const LuaValue value = entry["config"];
	if (!value.valid())
		return std::optional<std::string>{};
	const auto text = value.asString();
	if (!text)
		return bad(fmt::format(
			"subsystems manifest: entry {} (name '{}'): key 'config' must be a string, got {}",
			index, name, luaTypeName(value.get_type())));
	if (text->empty())
		return bad(fmt::format(
			"subsystems manifest: entry {} (name '{}'): key 'config' must be a non-empty string",
			index, name));
	if (const auto reason = unsafeConfigPathReason(*text))
		return bad(fmt::format(
			"subsystems manifest: entry {} (name '{}'): config '{}' is not a safe relative path ({})",
			index, name, *text, *reason));
	return std::optional<std::string>{*text};
}

/** 解析并追加一个声明条目（name 命中 catalog、不重复、requiresConfig 与 config 形状齐备）。 */
[[nodiscard]] std::expected<void, Error> appendEntry(const LuaValue& value, size_t index,
	std::span<const SubsystemDesc> catalog, SubsystemSelection& selection) {
	const LuaTable entry = asTable(value);
	if (!entry.valid())
		return bad(fmt::format("subsystems manifest: entry {} must be a table, got {}", index,
			luaTypeName(value.get_type())));
	if (auto error = lintEntryKeys(entry, index))
		return std::unexpected(std::move(*error));
	auto name = readEntryName(entry, index);
	if (!name)
		return std::unexpected(std::move(name.error()));
	const SubsystemDesc* desc = catalogEntryOf(catalog, *name);
	if (desc == nullptr)
		return bad(fmt::format("subsystems manifest: entry {}: unknown subsystem '{}'", index,
			*name));
	if (selection.find(*name) != nullptr)
		return bad(fmt::format(
			"subsystems manifest: entry {}: duplicate subsystem '{}' (already declared)", index,
			*name));
	auto config = readEntryConfig(entry, index, *name);
	if (!config)
		return std::unexpected(std::move(config.error()));
	if (desc->requiresConfig && !config->has_value())
		return bad(fmt::format(
			"subsystems manifest: entry {} (name '{}'): subsystem requires key 'config'", index,
			*name));
	selection.entries.push_back(SubsystemEntry{.name = std::move(*name),
		.config = std::move(*config)});
	return {};
}

/** catalog 声明的每个依赖都必须在本次 selection 里被声明（缺失点名缺少的子系统）。 */
[[nodiscard]] std::optional<Error> checkDependencies(const SubsystemSelection& selection,
	std::span<const SubsystemDesc> catalog) {
	for (size_t index = 0; index < selection.entries.size(); ++index) {
		const SubsystemEntry& entry = selection.entries[index];
		const SubsystemDesc* desc = catalogEntryOf(catalog, entry.name);
		if (desc == nullptr)
			continue;
		for (const std::string_view dependency : desc->dependencies)
			if (!selection.contains(dependency))
				return Error{ErrorCode::ConfigLoadFailed,
					fmt::format("subsystems manifest: entry {} (name '{}'): missing dependency '{}' "
						"(not declared in this selection)", index, entry.name, dependency)};
	}
	return std::nullopt;
}

}  // namespace

/** 受支持子系统完整清单（接口语义见上方声明注释）。 */
std::span<const SubsystemDesc> supportedSubsystems() {
	// 🔴 新增子系统时必须同时登记实现与这份清单（测试保证不重不漏）。
	// audio：main:startup 按声明读取 audio.lua，main:audio 按配置挂载。
	// cellmap：无清单配置入口；实现由 main:subsystems 按名分发，doc 路径来自场景档
	// SceneConfig::cellMapPath（不是清单配置）。
	// shader_playground：配置入口 = playground.lua（profile 选择 + 锚点 profile 数据）；
	// 启动期 profile 选择经 main:subsystems 的 resolveSubsystemStartupProfile 投影。
	static constexpr SubsystemDesc kSupported[] = {
		{.name = "audio", .requiresConfig = true},
		{.name = "cellmap", .requiresConfig = false},
		{.name = "shader_playground", .requiresConfig = true},
#if KDX_TRAINING_ENABLED
		// dev-only：训练子系统（图特性 + GT 驻留/节点体）；出厂 subsystems.lua 不声明。
		// `KDX_TRAINING=OFF` 不登记 ⟹ 声明 training 的 subsystems.lua 解析期响亮失败（未知子系统）。
		{.name = "training", .requiresConfig = true},
#endif
	};
	return kSupported;
}

/** 解析并校验 subsystems.lua 根表（接口语义见上方声明注释）。 */
std::expected<SubsystemSelection, Error> parseSubsystemManifest(const LuaTable& root,
	std::span<const SubsystemDesc> catalog) {
	if (!root.valid())
		return bad("subsystems manifest: root must be a table");
	if (auto error = lintArrayRoot(root))
		return std::unexpected(std::move(*error));
	SubsystemSelection selection;
	const auto declarations = root.entries();
	for (size_t index = 0; index < declarations.size(); ++index) {
		if (auto entry = appendEntry(declarations[index].second, index, catalog, selection);
			!entry)
			return std::unexpected(std::move(entry.error()));
	}
	if (auto error = checkDependencies(selection, catalog))
		return std::unexpected(std::move(*error));
	return selection;
}

namespace {

/** 判据 1：hooks 表内是否出现重复 id（返回第一处重复的 ConfigLoadFailed）。 */
[[nodiscard]] std::optional<Error> checkDuplicateHookIds(
	std::span<const std::string_view> hookIds) {
	for (size_t i = 0; i < hookIds.size(); ++i)
		for (size_t j = 0; j < i; ++j)
			if (hookIds[i] == hookIds[j])
				return Error{ErrorCode::ConfigLoadFailed,
					fmt::format("subsystems hooks: duplicate hook id '{}'", hookIds[i])};
	return std::nullopt;
}

/** 判据 2：hooks 表是否出现 manifest 未登记的名字（未知 id）。 */
[[nodiscard]] std::optional<Error> checkUnknownHookIds(std::span<const SubsystemDesc> catalog,
	std::span<const std::string_view> hookIds) {
	for (const std::string_view hookId : hookIds)
		if (catalogEntryOf(catalog, hookId) == nullptr)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems hooks: unknown hook id '{}' (not in supportedSubsystems())",
					hookId)};
	return std::nullopt;
}

/** 判据 3：manifest 是否登记了却没有 hooks 描述符的子系统。 */
[[nodiscard]] std::optional<Error> checkMissingHookIds(std::span<const SubsystemDesc> catalog,
	std::span<const std::string_view> hookIds) {
	for (const SubsystemDesc& desc : catalog) {
		bool found = false;
		for (const std::string_view hookId : hookIds)
			if (hookId == desc.name) {
				found = true;
				break;
			}
		if (!found)
			return Error{ErrorCode::ConfigLoadFailed,
				fmt::format("subsystems hooks: manifest subsystem '{}' has no hooks descriptor",
					desc.name)};
	}
	return std::nullopt;
}

}  // namespace

/** 子系统静态 hooks 表 id 与 manifest 清单集合对账（接口语义见上方声明注释）。 */
std::optional<Error> validateSubsystemHookIds(std::span<const SubsystemDesc> catalog,
	std::span<const std::string_view> hookIds) {
	if (auto error = checkDuplicateHookIds(hookIds))
		return error;
	if (auto error = checkUnknownHookIds(catalog, hookIds))
		return error;
	return checkMissingHookIds(catalog, hookIds);
}

}  // namespace Knodax
