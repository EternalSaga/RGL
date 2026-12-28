#pragma once

#include <string>

namespace Knodax::imgqa {

/**
 * 从 `scene.lua` 文本抽顶层 `scene_profile = "<name>"` 的档名（未注释行；返回空串 = 没有）。
 *
 * 这是**回落口径**：仅当交付配置未声明 `shader_playground` 时生效（旧 qa 靶/手写档）。
 * 有 `shader_playground` 的交付配置走 `deliveryEffectiveSceneProfileName`。
 *
 * @param sceneLua scene.lua 全文
 * @return 档名；没有 scene_profile（或空串）= 空串
 * @throws std::runtime_error 档名拼不成路径（空名 / 路径分隔符 / 自带 .lua 后缀）：
 *         引擎拼的是 `scenes/<name>.lua`，这几种都会读到另一个文件（或读不到）
 */
std::string deliverySceneProfileName(const std::string& sceneLua);

/**
 * 交付配置**生效**的场景档名（与引擎启动投影同一条规则）：
 *   - `subsystems.lua` 声明 `shader_playground` ⇒ 读 `playground.lua` 的当前 `profile`，
 *     取 `profiles.<profile>.scene_profile`（`anchor` / `rtgi_di` 不影响档名）；
 *   - 未声明（旧 qa 靶/手写档）⇒ 回落 `scene.lua` 的 `scene_profile`（`deliverySceneProfileName`）。
 *
 * 为什么需要它：`configs/scene.lua` 的 `scene_profile` 已留空占位（默认运行场景归
 * `configs/playground.lua`），只读 scene.lua 会让机位写入 / entities 装靶 / 闭式场景事实
 * 全部落到「没有场景档」的假位置。
 *
 * @param configDir 交付配置目录（含 subsystems.lua / playground.lua / scene.lua）
 * @return 生效档名；无 profile（qa 目录 scene.lua 无选择键）= 空串
 * @throws std::runtime_error 配置声明/档名损坏（带文件与 profile 归因）
 */
std::string deliveryEffectiveSceneProfileName(const std::string& configDir);

/**
 * 把机位写进「场景档」的 camera 块（`<outDir>/scenes/<name>.lua`），档名从
 * `deliveryEffectiveSceneProfileName`（playground profile / scene_profile 同一套生效规则）取。
 *
 * 2026-11-21 场景档迁移后 `camera.lua` 不再有机位；`applyCameraLua` 在检测到
 * camera.lua 没有未注释 position/target 时走本函数。分开住一个 TU 是样式护栏逼的
 *（engine_profile.cpp 撞 500 代码行上限），语义仍属于"配置语义"层。
 *
 * @param outDir profile 目录（含 scene.lua 与 scenes/）
 * @param pos    Lua 表字面量，如 `{ 1.0, 2.0, 3.0 }`
 * @param target 同上
 * @throws std::runtime_error 找不到生效 scene_profile / 场景档 / 未注释 position/target
 */
void writeCameraIntoSceneProfile(const std::string& outDir, const std::string& pos,
    const std::string& target);

}  // namespace Knodax::imgqa