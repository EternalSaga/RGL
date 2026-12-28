export module scene_param_defaults;

namespace Knodax {

/**
 * 渲染节点参数 schema 的出厂默认值（TAA / AO 五枚标量）。
 *
 * ## 拆的判据 = 职责边界 + 失效形态（不是文件余量）
 * 完整 `SceneConfig` 是「场景里有什么 / 长什么样」，带 `entities[].physics` 段，因而是
 * 物理侧 import；特性目录（`render_graph_features`）只要这五枚标量做节点参数种子。
 * 原先目录为拿种子 import 整份 `scene_config`，于是 kdxframe 的图 RPC 接线经目录
 * 把 `physics_types` 带进了渲染闭包（docs/物理模块化_plan.md §3 第一行的 error）。
 * 先例 = `scene_render_config`：把「渲染该用哪份 SPV」那一小撮从 config 里切出来，
 * 让 kdxframe 只吃需要的那一枚，不顺带认识物理。
 *
 * 🔴 这些常量仍是**唯一真相源**：`SceneConfig` 的成员初值与特性目录都引用它们，
 * 不各写一份数字（默认值漂移会改变出厂画面，比闭包越界更难查）。
 */
export inline constexpr float kSceneAoStrength = 0.0f;          ///< ao.strength（0 = 逐位旁路）
export inline constexpr float kSceneTaaFeedback = 0.01f;        ///< taa.feedback（等效累积窗 ≈100 帧）
export inline constexpr float kSceneTaaJitterScale = 1.0f;      ///< taa.jitter_scale（±0.5 像素）
export inline constexpr bool kSceneTaaBaseSpace = true;         ///< taa.base_space（基空间累积）
export inline constexpr bool kSceneTaaReprojection = true;      ///< taa.reprojection（默认逐位今天）

}  // namespace Knodax
