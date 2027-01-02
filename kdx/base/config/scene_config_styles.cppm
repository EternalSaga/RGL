module;
/**
 * scene_config_styles —— 「数值渲染模式 ↔ 管线规格名」映射表的**装载期写入入口**（kdxbase 独立模块）。
 *
 * ## 为什么这是一条缝（不是"找个有余量的文件放"）
 *
 * 触发点 = `scene_config_impl.cppm` 实测 485/500 代码行（加 `play` 块解析之后），按
 * `scene_config_entity.cppm` 的先例（它的诞生理由写的就是"536/500 ⟹ 按职责拆"）在此切开。
 * 切的是**生命周期阶段**这条边界，不是"哪块代码小"：
 *   · 本模块答「这几张表的内容**从哪来**」= scene.lua 的 `deferred_styles` / `transparent_styles`
 *     两段解析（可读 mode 名在装载边界一次转成数值 `RenderMode`），加同目录 `material_wiring.lua`
 *     的覆盖（装载期一次性写入 `SceneConfig` 的 deferredModeMap / transparentModeMap）；
 *   · `:impl` 答「整份配置怎么拼」（entities / pipelines / lights / environment / play 各段
 *     调度 + 键轨迹 + 未知键 lint）；
 *   · 而「这张表**怎么被查**」（`resolvePipelineSpecName`）**刻意留在 impl**：它是每图元跑的
 *     读侧算法且其接口声明被 main_assets 与一批测试直接引用。
 * 数据流因此单向：本模块只**写**这两张表，不读；写完之后才轮到 impl 的查询函数用它们。
 *
 * ## 对外面
 *
 * 两个导出全是 `:impl` 的段调度调用点，没有第二个消费者。
 */
export module scene_config_styles;
import kdxfmt;

import scene_config_types;  // SceneConfig / SceneKeyTrace（阶段 2b 拆环：纯值类型叶子模块）
import scene_render_config;  // PipelineSpec（原经 scene_config 的 export import 取得）
import render_mode;    // RenderMode / renderModeFromName / renderModeList
import kdxstd;           // std::expected 配套与通用工具
import vkerror;         // Error / ErrorCode（配置加载失败码）
import kdxlogger;        // KDXLogger（接线档生效时点名一次）
import lua_config;      // LuaTable
import material_wiring; // loadMaterialWiring / WiringFamily（同目录接线档）

namespace Knodax {
namespace {

/** 数据档可读键 → RenderMode（唯一显示名映射；未知 = 错误消息点名键与合法值）。 */
std::expected<RenderMode, Error> parseModeKey(const LuaValue& key, std::string_view tableName) {
	const auto keyName = key.asString();
	if (!keyName)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: {}.<key> 须为字符串 RenderMode 名（可取值: {}）",
				tableName, renderModeList())});
	const auto mode = renderModeFromName(*keyName);
	if (!mode)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("scene config: {}.{} 不是合法 RenderMode（只接受 {}）",
				tableName, *keyName, renderModeList())});
	return *mode;
}

}  // namespace

/**
 * 数值渲染模式 → 规格名 map 段解析（`deferred_styles` 与 `transparent_styles` **共用同一段
 * 代码**：两份同构的「读表 → clear → 逐键填」就是两个真相源，将来加第三族时必漏其中一处）。
 * 非空覆盖默认；未列出的模式回落该族基础规格（回落点在 resolvePipelineSpecName，不在这里）。
 * 键必须是 `renderModeName` 的可读拼写（或整数枚举值 0..18），装载边界一次转成数值；
 * 未知名/空值 = 启动错误点名 `表名.键`（不静默忽略）。map 段只记表名 = 开放 map 不钻。
 */
export std::expected<void, Error> parseStyleMap(const LuaTable& root, const char* key,
	std::map<RenderMode, std::string>& into, SceneKeyTrace& trace) {
	trace.read.emplace_back(key);
	const LuaTable styles = root.getTable(key);
	if (!styles.valid())
		return {};
	into.clear();
	for (auto [name, value] : styles.entries()) {
		auto mode = parseModeKey(name, key);
		if (!mode)
			return std::unexpected(mode.error());
		const std::optional<std::string> specName = value.asString();
		if (!specName || specName->empty())
			return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
				fmt::format("scene config: {}.{} 须为非空规格名字符串", key,
					name.asString().value_or("<non-string>"))});
		into[*mode] = *specName;
	}
	return {};
}

/** 两张模式表段的统一调度（loadSceneConfigImpl 认知复杂度预算：两个 if 合成一个调用点）。 */
export std::expected<void, Error> parseModeMaps(const LuaTable& root, SceneConfig& cfg,
	SceneKeyTrace& trace) {
	if (auto r = parseStyleMap(root, "deferred_styles", cfg.deferredModeMap, trace); !r)
		return r;
	return parseStyleMap(root, "transparent_styles", cfg.transparentModeMap, trace);
}

/**
 * 材质接线收敛刀 2：从 scene.lua **同目录**的 material_wiring.lua 覆盖接线段
 * （pipelines / deferred_styles / transparent_styles）。
 *
 * 为什么是"覆盖"而非"唯一来源"：`defaultSceneConfig()` 是纯函数（无路径、被 15+ 单测钉死），
 * qa 合成 profile 也自带 scene.lua 且**没有**同目录接线档——这些路径必须逐位不变。
 * 只有工厂 `configs/` 那份 scene.lua 旁边会拷接线档（KdxRuntimeAssets 的 GLOB），于是
 * "工厂读数据档、其它路径回落 C++ 默认"这一刀既收敛了工厂真相，又不碰任何既有判据。
 *
 * 覆盖顺序 = 在 parse* 之后、lint 之前：数据档的值逐字等于原 C++ 默认 + scene.lua 两段
 * ⟹ 工厂画面逐位不变。坏档 = unexpected（不静默用默认值）。
 */
export std::expected<void, Error> overlayMaterialWiring(std::string_view scenePath, SceneConfig& cfg) {
	std::filesystem::path sp{std::string(scenePath)};
	const std::filesystem::path wiringPath = sp.parent_path() / "material_wiring.lua";
	std::error_code ec;
	if (!std::filesystem::exists(wiringPath, ec))
		return {};  // 门关：qa 合成档 / 测试临时档无接线档 → 保持原样
	auto w = loadMaterialWiring(wiringPath.string());
	if (!w)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed,
			fmt::format("material wiring ({}): {}", wiringPath.string(), w.error().message)});
	if (auto* logger = KDXLogger::getInstance())
		logger->info("material wiring: {} 生效（{} specs / {} routes）",
			wiringPath.string(), w->specs.size(), w->routes.size());

	// pipelines：数据档 spec 全量（顺序 = 数据档数组序，dump 金标准同序）。
	cfg.pipelines.clear();
	for (const auto& s : w->specs)
		cfg.pipelines.push_back({s.name, s.mesh, s.frag});

	cfg.deferredModeMap.clear();
	cfg.transparentModeMap.clear();
	for (const auto& r : w->routes) {
		auto& into = r.family == WiringFamily::Deferred ? cfg.deferredModeMap
			: cfg.transparentModeMap;
		into[r.mode] = r.spec;
	}
	return {};
}
}  // namespace Knodax
