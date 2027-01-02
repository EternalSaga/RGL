module;
/**
 * main:subsystem_contract —— 通用**子系统身份与启动 profile 契约**的分区接口单元。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 本分区只放「子系统身份值类型 + 启动 profile 选择/查询」这一族中性契约：
 *   - 值类型：`ActiveSubsystems` / `StartupProfileSelection` / `StartupProfileState`；
 *   - 启动期 profile 选择：`resolveSubsystemStartupProfile`（定义在 `main:subsystems`）；
 *   - 锚点 profile 查询：`subsystemShaderHotReloadAllowed`（定义在 `main:subsystems`）。
 * 输入/输出方向 = 「子系统声明 + 配置/registry 事实 → 中性 profile 状态或开关判定」，
 * 与主接口其余启动流编排、生命周期挂点声明、渲染装配助手、编辑器/外壳 API 的失效形态不同轴。
 * 拆出的直接触发 = 主接口加 playground profile 字段后实测 506/500 代码行；拆完主接口只保留
 * `export import :subsystem_contract;`，既有 importer（`import main`）零改动。
 */
export module main:subsystem_contract;
import kdxentt;

import kdxstd;
import subsystem_manifest;  // SubsystemSelection
import vkerror;             // Error

namespace Knodax {

/**
 * 中性启动 profile 信息（定义在 `main:subsystems` 的启动期挂点返回值）。核心只承接这些
 * 字段并投影到 `StartupConfigs` / `StartupProfileState`，不认具体子系统。
 *
 * - `profileName` = 选定 profile 名；`sceneProfile` = 要装的场景档 override；
 * - `anchor` = 锚点 profile 标记（关闭交互相机输入 / `/camera` / shader 热重载）；
 * - `rtgiDi` = 可选 runtime.rtgiDi 覆盖（nullopt = 不覆盖）；
 * - `diProducer` / `giProducer` / `aoProducer` / `pointShadows` = 可选选路覆盖
 *   （nullopt = 不覆盖；启动期由 runtime_config / shadow_config 的单源解析器校验）。
 */
export struct StartupProfileSelection {
	std::string profileName;  ///< 选中的 profile 名（非空）
	std::optional<std::string> sceneProfile;  ///< 默认场景档 override（空 = 不覆盖 scene.lua）
	bool anchor = false;  ///< 锚点 profile
	std::optional<bool> rtgiDi;  ///< 可选 runtime.rtgiDi 覆盖
	std::optional<std::string> diProducer;  ///< 可选 runtime.diProducer 覆盖
	std::optional<std::string> giProducer;  ///< 可选 runtime.giProducer 覆盖
	std::optional<std::string> aoProducer;  ///< 可选 runtime.aoProducer 覆盖
	std::optional<std::string> pointShadows;  ///< 可选 shadow.pointShadows 覆盖
};

/**
 * 本次启动 profile 的 registry ctx 状态（由 `wireStartupContexts` 从 `StartupConfigs`
 * 装入）。中性查询/挂点（如 `subsystemShaderHotReloadAllowed` 与相机输入 owner）读它。
 */
export struct StartupProfileState {
	std::string profileName;  ///< 启动 profile 名（空 = 无 profile/子系统未给）
	bool anchor = false;  ///< 锚点 profile 标记
};


/**
 * 本次场景声明激活的子系统名（registry ctx；由 `wireStartupContexts` 从
 * `StartupConfigs::subsystems` 装入）。通用挂点只按这个名字表分发，主路径不点名任何
 * 具体子系统；声明顺序保留在 `names` 里。
 */
export struct ActiveSubsystems {
	std::vector<std::string> names;  ///< subsystems.lua 声明的子系统名（保声明顺序）

	/**
	 * 本次启动是否声明了某子系统。
	 * @param name 子系统名（与 subsystems.lua 的 name 精确匹配）
	 * @return true = 已声明
	 */
	[[nodiscard]] bool contains(std::string_view name) const {
		for (const std::string& declared : names)
			if (declared == name)
				return true;
		return false;
	}
};

/**
 * 启动期 profile 选择的中性挂点（定义在 `main:subsystems`）：`shader_playground` 子系统
 * 声明时按其 `playground.lua` 的当前 profile 解出完整信息（场景档 override / profile 名 /
 * anchor 标记 / 可选 rtgi_di 覆盖），交给 `main:startup` 装载场景并应用 runtime 覆盖；
 * 未声明 `shader_playground` = 返回空 optional，核心不自行选择任何观察场景
 *（`configs/scene.lua` 只留空占位键）。
 *
 * 失效形态 = 已声明但 config 路径缺失 / `playground.lua` 读失败 / 解析失败 / `profile`
 * 指向不存在的档位：返回 `ConfigLoadFailed` 并带路径/原因（启动失败，不静默回落）。
 * @param selection `subsystems.lua` 校验后的子系统子集
 * @return 启动 profile 信息（空 optional = 未声明 `shader_playground`）；失败 = Error
 */
export std::expected<std::optional<StartupProfileSelection>, Error> resolveSubsystemStartupProfile(
	const SubsystemSelection& selection);

/**
 * 当前启动 profile 是否允许 shader 热重载（中性查询，定义在 `main:subsystems`）：读
 * registry ctx 的 `StartupProfileState`，锚点 profile 返回 false；未声明 profile /
 * default profile 返回 true（仍由 `diagnostics.shader_reload` 门控制）。
 * @param registry 场景 registry
 * @return true = 允许热重载；false = 锚点 profile 结构性禁用
 */
export bool subsystemShaderHotReloadAllowed(entt::registry& registry);

}  // namespace Knodax
