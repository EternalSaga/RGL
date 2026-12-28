#pragma once
//
// material_scene.h —— `material-check` 的**多 glb 场景清单**入口：把 scene.lua 的
// `entities` 声明序按引擎同一条规则展开成全局 primitive 表（objectSlot = 全局递增）。
//
// 为什么需要它：two_story 这类室内场景由多个 glb + 多实例组成，单 `--glb` 只能描述某
// 一个文件；`object_id` 的槽号却是引擎按 `entities` 声明序逐实体、逐 primitive 单调领取
// 的（见 `registerSceneEntities` / `NextObjectSlot`）。本层只复用 `parseGlbPrimitives`
// 读每个 glb 的 JSON chunk，不另写第二份 glb 解析。
//
// 口径（单一来源，测试钉住）：
//   · 顺序 = `entities` 的 Lua 位置项声明序；没有 `file` 字段的实体（灯/相机等）不占槽；
//   · 同一 glb 多次出现 = 多次占槽（实例各自一份 `GlbPrim`，材质/隐藏组相同）；
//   · glb 路径 = `--models-dir` + `file` 的 basename；`--models-dir` 缺省 =
//     `<projectRoot>/build/kdx/models`（与单 `--glb` 的解析口径同源）；
//   · 读不到 glb / 坏 glb / scene.lua 没有 `entities` 表 = 抛（不静默产出空表）。
//
#include <string>
#include <vector>

#include "imgqa_lua_data.h"
#include "material_attribution.h"

namespace Knodax::imgqa {

/// 解析 scene.lua 的 entities 声明序，展开成全局 primitive 表（index = 全局 objectSlot）。
/// @param scenePath   scene 档 lua 路径
/// @param modelsDir   模型所在目录（空 = <projectRoot>/build/kdx/models）
[[nodiscard]] std::vector<GlbPrim> loadScenePrimitives(const std::string& scenePath,
    const std::string& modelsDir);

/// 纯值面：从已解析的 scene 根表取按声明序列出的 model 文件字段（供自检直测，不读盘）。
/// @throw std::invalid_argument 根表缺 entities 或 entities 不是表 / 条目非表 / file 非字符串
[[nodiscard]] std::vector<std::string> sceneModelFiles(const LuaValue& sceneRoot);

}  // namespace Knodax::imgqa
