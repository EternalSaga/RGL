module;
/**
 * subsystem_identity —— 子系统**身份值类型**的独立模块（kdxbase，纯值、零设备）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 本模块放「子系统身份值类型」这一族中性契约：
 *   - `StartupProfileSelection`：启动 profile 清单（场景档 override / anchor / 选路覆盖）；
 *   - `StartupProfileState`：registry ctx 里的当前启动 profile 状态；
 *   - `ActiveSubsystems`：registry ctx 里的声明子系统名表。
 * 它们被 `main:subsystems`、`main:startup`、`main:scene_world`、独立契约 `subsystem_hooks`
 * 与阶段 4 的子系统 shared library 共同消费。
 *
 * ## 为什么从 `main:subsystem_contract` 独立出来
 *
 * `main:*` 分区不能被外部/独立模块 import；阶段 3a 的 `subsystem_hooks` 要认识
 * `StartupProfileSelection` ⟹ 纯值类型下沉到 kdxbase（都能被内核与 `.so` 同时 import，
 * 且只有一份类型定义）。`main:subsystem_contract` 改为 `export import subsystem_identity;`
 * 的兼容 shim（并在同模块分区保留两个非值契约函数声明）⟹ 既有 importer 零改动。
 *
 * ⚠ C++20 模块归属规则：`resolveSubsystemStartupProfile` / `subsystemShaderHotReloadAllowed`
 * 的**定义**在 `main:subsystems`（模块 main 的分区）⟹ 它们的声明必须留在同一模块 main 里
 * （`main:subsystem_contract`），不能放在本独立模块——否则「声明在模块 A、定义在模块 B」
 * 直接编译报错。本模块因此只导出纯值类型。
 */
export module subsystem_identity;
import kdxstd;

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
 * 子系统配置的**不透明值仓储**（中性类型，阶段 4b）：子系统实现（`SubsystemHooks::loadConfig`
 * 回调）把解析好的配置对象放进 `std::shared_ptr<const void>`，核心只保存/转发该 blob，
 * 不 import 具体配置模块（训练配置 `TrainingConfig` 因此不污染核心 import 闭包）。
 * 生命期 = `shared_ptr` 的引用计数（复制到 registry ctx 后随配置仓储存活）。
 */
export struct SubsystemConfigBlob {
	std::shared_ptr<const void> value;  ///< 不透明配置对象（消费者按同一具体类型 cast 取回；空 = 未产出）
};

/** `SubsystemConfigs::entries` 的一条：子系统 id + 它的不透明配置 blob。 */
export struct SubsystemConfigEntry {
	std::string id;                     ///< 子系统名（与 `SubsystemHooks::id` / manifest name 同源）
	SubsystemConfigBlob blob;           ///< 该子系统 `loadConfig` 回调产出的不透明配置
};

/**
 * 本次启动**所有声明子系统的已加载配置**（registry ctx；阶段 4b）：`main:subsystems` 的
 * `loadSubsystemConfigs` 遍历静态 `SubsystemHooks` 表、对已声明且有 `loadConfig` 回调的
 * 条目调用回调收集而成；`main_scene_world::wireStartupContexts` 把它放进 registry ctx，
 * 子系统自己的能力查询/节点体登记从 `find(id)` 取回 blob 并 cast 成自己的配置类型。
 * 核心主路径不认识任何具体配置类型；声明顺序 = 静态 hooks 表序。
 */
export struct SubsystemConfigs {
	std::vector<SubsystemConfigEntry> entries;  ///< 已收集的配置条目（按 hooks 表序）

	/**
	 * 按子系统 id 查配置 blob。
	 * @param id 子系统名（与 `SubsystemHooks::id` 精确匹配）
	 * @return blob 指针；未收集到该子系统的配置 = nullptr
	 */
	[[nodiscard]] const SubsystemConfigBlob* find(std::string_view id) const {
		for (const SubsystemConfigEntry& entry : entries)
			if (entry.id == id)
				return &entry.blob;
		return nullptr;
	}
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

}  // namespace Knodax
