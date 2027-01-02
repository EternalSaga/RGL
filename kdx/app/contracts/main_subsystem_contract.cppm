module;
/**
 * main:subsystem_contract —— 通用**子系统身份与启动 profile 契约**的分区接口单元（兼容 shim）。
 *
 * ## 这条缝是什么（职责，不是行数）
 *
 * 纯值类型 `ActiveSubsystems` / `StartupProfileSelection` / `StartupProfileState` 已下沉为
 * 独立模块 `subsystem_identity`（kdxbase）——`main:*` 分区不能被独立/外部模块 import，
 * 而阶段 3a 的 `subsystem_hooks` 与阶段 4 的子系统 shared library 都要认识它们。
 * 本分区 `export import subsystem_identity;` 转出口，既有 importer 零改动，并保留两个
 * **非值契约函数声明**（函数定义在 `main:subsystems`，同属模块 main；C++20 模块归属规则
 * 不允许把声明放到独立模块再从 main 分区定义）：
 *   - 启动期 profile 选择：`resolveSubsystemStartupProfile`（定义在 `main:subsystems`）；
 *   - 锚点 profile 查询：`subsystemShaderHotReloadAllowed`（定义在 `main:subsystems`）。
 * 输入/输出方向 = 「子系统声明 + 配置/registry 事实 → 中性 profile 状态或开关判定」，
 * 与主接口其余启动流编排、生命周期挂点声明、渲染装配助手、编辑器/外壳 API 的失效形态不同轴。
 */
export module main:subsystem_contract;
export import subsystem_identity;
import kdxentt;

import kdxstd;
import subsystem_manifest;  // SubsystemSelection
import vkerror;             // Error

namespace Knodax {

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
 * 加载本次声明子系统的配置文件（定义在 `main:subsystems`，阶段 4b）：遍历静态
 * `SubsystemHooks` 表，对**已声明**且有 `loadConfig` 回调的条目调用 `loadConfig(*entry,
 * configDir())`，收集成中性 `SubsystemConfigs`（不透明 blob，核心不 import 具体配置类型）；
 * 任一回调失败 = 透传其 `Error`（启动失败，消息由回调点名路径/键）。未声明/无回调的条目
 * 零动作。
 * @param selection `subsystems.lua` 校验后的子系统子集
 * @return 已加载配置仓储；失败 = 第一个回调返回的 Error
 */
export std::expected<SubsystemConfigs, Error> loadSubsystemConfigs(
	const SubsystemSelection& selection);

/**
 * 启动期图扩展注册挂点（定义在 `main:subsystems`，Stage 2 债-242）：遍历静态
 * `SubsystemHooks` 表，对带 `registerGraphExtensions` 回调的子系统调用它（子系统按自己的
 * id 从 `SubsystemConfigs` 取 blob 并注册自持的图扩展）。调用点 = `main:startup` 配置加载
 * 之后、任何图能力快照/图编译之前。
 * @param configs 本次启动的子系统配置仓储
 */
export void registerSubsystemGraphExtensions(const SubsystemConfigs& configs);

/**
 * 当前启动 profile 是否允许 shader 热重载（中性查询，定义在 `main:subsystems`）：读
 * registry ctx 的 `StartupProfileState`，锚点 profile 返回 false；未声明 profile /
 * default profile 返回 true（仍由 `diagnostics.shader_reload` 门控制）。
 * @param registry 场景 registry
 * @return true = 允许热重载；false = 锚点 profile 结构性禁用
 */
export bool subsystemShaderHotReloadAllowed(entt::registry& registry);

}  // namespace Knodax
