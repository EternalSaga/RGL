module;
#include <filesystem>
#include <fmt/format.h>
/**
 * scene_config_styles —— 「风格 ↔ 管线规格名」那几张映射表的**装载期写入入口**（rlbase 独立模块）。
 *
 * ## 为什么这是一条缝（不是"找个有余量的文件放"）
 *
 * 触发点 = `scene_config_impl.cppm` 实测 485/500 代码行（加 `play` 块解析之后），按
 * `scene_config_entity.cppm` 的先例（它的诞生理由写的就是"536/500 ⟹ 按职责拆"）在此切开。
 * 切的是**生命周期阶段**这条边界，不是"哪块代码小"：
 *   · 本模块答「这几张表的内容**从哪来**」= scene.lua 的 `material_styles` / `deferred_styles`
 *     / `transparent_styles` 三段解析，加同目录 `material_wiring.lua` 的覆盖（装载期一次性写入
 *     `SceneConfig` 的 materialRules / deferredStyleMap / transparentStyleMap 三个成员）；
 *   · `:impl` 答「整份配置怎么拼」（entities / pipelines / lights / environment / play 各段
 *     调度 + 键轨迹 + 未知键 lint）；
 *   · 而「这张表**怎么被查**」（`patternStyleForMaterial` 的子串匹配、`resolvePipelineSpecName`
 *     的三步查序）**刻意留在 impl**：它们是每图元/每帧跑的读侧算法，且其接口声明在
 *     `scene_config` 主接口里被 main_assets 与一批测试直接引用——把读侧一起搬走会牵动十几处
 *     注释与文档指针，与本刀要解的行数压力不成比例。
 * 数据流因此单向：本模块只**写**这三张表，不读；写完之后才轮到 impl 的查询函数用它们。
 *
 * ## 对外面
 *
 * 三个导出全是 `:impl` 的段调度调用点，没有第二个消费者（`overlayMaterialWiring` 曾在
 * 一次排查里被 main 侧直接调，现已无调用方 —— 留在这里是因为它是"覆盖顺序"这条契约的
 * 本体，搬去别处会让顺序变成隐式约定）。键轨迹（`SceneKeyTrace::read`）仍由各函数在
 * 段入口无条件记录，与 impl 里其它段同一口径。
 */
export module scene_config_styles;

import scene_config;    // SceneConfig / SceneKeyTrace / 两个规格名常量
import rlstd;           // std::expected 配套与通用工具
import vkerror;         // Error / ErrorCode（配置加载失败码）
import rllogger;        // RLLogger（接线档生效时点名一次）
import lua_config;      // LuaTable
import material_wiring; // loadMaterialWiring / WiringFamily（同目录接线档）

namespace RGL {

/** material_styles 解析（Phase 8 批次 F，材质名连连看：数组 { pattern=..., style=... }，
 * 有序首个命中；非空覆盖默认）。键轨迹在段入口无条件记 pattern/style 两键。 */
export void parseMaterialStyles(const LuaTable& root, SceneConfig& cfg, SceneKeyTrace& trace) {
	trace.read.emplace_back("material_styles.pattern");
	trace.read.emplace_back("material_styles.style");
	const LuaTable rules = root.getTable("material_styles");
	if (!rules.valid())
		return;
	cfg.materialRules.clear();
	for (int i = 0; i < static_cast<int>(rules.size()); ++i) {
		const LuaTable item = rules.getTable(i);
		if (!item.valid())
			continue;
		std::optional<std::string> pattern = item["pattern"].asString();
		std::optional<std::string> style = item["style"].asString();
		if (pattern && style)
			cfg.materialRules.emplace_back(*pattern, *style);
	}
}

/** 风格→规格名 map 段解析（Phase 8 批次 F 的 deferred_styles 与透明混合管线刀1 新增的
 *  transparent_styles **共用同一段代码**：两份同构的「读表 → clear → 逐键填」就是两个真相源，
 *  将来加第三族时必漏其中一处）。非空覆盖默认；未列出的风格回落该族基础规格
 *  （回落点在 resolvePipelineSpecName，不在这里）。map 段只记表名 = 开放 map 不钻
 *  （子键是用户自起的风格名，见 declaresNestedKeys）。 */
export void parseStyleMap(const LuaTable& root, const char* key,
	std::map<std::string, std::string>& into, SceneKeyTrace& trace) {
	trace.read.emplace_back(key);
	const LuaTable styles = root.getTable(key);
	if (!styles.valid())
		return;
	into.clear();
	for (auto [name, value] : styles.entries()) {
		const std::optional<std::string> keyName = name.asString();
		const std::optional<std::string> keyValue = value.asString();
		if (keyName && keyValue)
			into[*keyName] = *keyValue;
	}
}
/**
 * 材质接线收敛刀 2：从 scene.lua **同目录**的 material_wiring.lua 覆盖接线四段
 * （pipelines / deferred_styles / transparent_styles / material_styles）。
 *
 * 为什么是"覆盖"而非"唯一来源"：`defaultSceneConfig()` 是纯函数（无路径、被 15+ 单测钉死），
 * qa 合成 profile 也自带 scene.lua 且**没有**同目录接线档——这些路径必须逐位不变。
 * 只有工厂 `configs/` 那份 scene.lua 旁边会拷接线档（RglRuntimeAssets 的 GLOB），于是
 * "工厂读数据档、其它路径回落 C++ 默认"这一刀既收敛了工厂真相，又不碰任何既有判据。
 *
 * 覆盖顺序 = 在 parse* 之后、lint 之前：数据档的值逐字等于原 C++ 默认 + scene.lua 四段
 * （刀 1 抄过来时逐字段对齐过）⟹ 工厂画面逐位不变。坏档 = unexpected（不静默用默认值）。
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
	if (auto* logger = RLLogger::getInstance())
		logger->info("material wiring: {} 生效（{} specs / {} routes / {} patterns）",
			wiringPath.string(), w->specs.size(), w->routes.size(), w->patterns.size());

	// pipelines：数据档 spec 全量（顺序 = 数据档数组序，dump 金标准同序）。
	cfg.pipelines.clear();
	for (const auto& s : w->specs)
		cfg.pipelines.push_back({s.name, s.mesh, s.frag});

	cfg.materialRules.clear();
	for (const auto& p : w->patterns)
		cfg.materialRules.emplace_back(p.pattern, p.style);

	cfg.deferredStyleMap.clear();
	cfg.transparentStyleMap.clear();
	for (const auto& r : w->routes) {
		auto& into = r.family == WiringFamily::Deferred ? cfg.deferredStyleMap
			: cfg.transparentStyleMap;
		into[r.style] = r.spec;
	}
	return {};
}
}  // namespace RGL
