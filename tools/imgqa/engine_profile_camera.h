#pragma once

#include <string>

namespace RGL::imgqa {

/**
 * 从 `<outDir>/scene.lua` 文本抽 `scene_profile = "<name>"` 的档名（未注释行；返回空串 = 没有）。
 *
 * 两个消费方共用这一份：机位写入（`writeCameraIntoSceneProfile`，本文件）与 entities 例外门
 * （`engine_profile_gates.cpp` 的第 8 枚门）。各写一份解析 = 两个「档名是什么」的判据会各自
 * 漂移，而它们写的是**同一份场景档**。
 *
 * @param sceneLua scene.lua 全文
 * @return 档名；没有 scene_profile = 空串
 * @throws std::runtime_error 档名拼不成路径（空名 / 路径分隔符 / 自带 .lua 后缀）：
 *         引擎拼的是 `scenes/<name>.lua`，这几种都会读到另一个文件（或读不到）
 */
std::string deliverySceneProfileName(const std::string& sceneLua);

/**
 * 把机位写进「场景档」的 camera 块（`<outDir>/scenes/<name>.lua`），档名从
 * `<outDir>/scene.lua` 的 `scene_profile = "<name>"` 取。
 *
 * 2026-11-21 场景档迁移后 `camera.lua` 不再有机位；`applyCameraLua` 在检测到
 * camera.lua 没有未注释 position/target 时走本函数。分开住一个 TU 是样式护栏逼的
 *（engine_profile.cpp 撞 500 代码行上限），语义仍属于"配置语义"层。
 *
 * @param outDir profile 目录（含 scene.lua 与 scenes/）
 * @param pos    Lua 表字面量，如 `{ 1.0, 2.0, 3.0 }`
 * @param target 同上
 * @throws std::runtime_error 找不到 scene_profile / 场景档 / 未注释 position/target
 */
void writeCameraIntoSceneProfile(const std::string& outDir, const std::string& pos,
    const std::string& target);

}  // namespace RGL::imgqa