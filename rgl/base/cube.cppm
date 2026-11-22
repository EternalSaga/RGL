module;
export module cube;

import rlstd;

// `Vertex` 的单一真相源 = types.slang::Vertex → types_schema.lua → generated/types_generated.cppm，
// CPU 侧不许再手抄同名 struct（手抄一份 = 两份布局，shader 改了它不红）。
// 这里用 **export import** 而非普通 import + 让三个消费者各补一条 import 边：cubeVertices 的
// 元素类型就是生成物的 RGL::Vertex，re-export 让既有 `import cube;` 的消费者
//（builtin_geometry_impl / test_cube_geometry / test_procedural_geometry）零改动继续看见该类型。
// 先例 = rtgi_probe.cppm / features.cppm / gpu_cull.cppm 的 `export import *_generated;`。
export import types_generated;

namespace RGL {

/** 立方体 8 角顶点（±0.5 范围），各顶点带可区分 RGB 色（R/G/B/Y/M/C/W/K）便于识别面。 */
export const std::vector<Vertex> cubeVertices = {
	{{-0.5f, -0.5f, -0.5f}, {1.0f, 0.0f, 0.0f}},
	{{0.5f, -0.5f, -0.5f}, {0.0f, 1.0f, 0.0f}},
	{{0.5f, 0.5f, -0.5f}, {0.0f, 0.0f, 1.0f}},
	{{-0.5f, 0.5f, -0.5f}, {1.0f, 1.0f, 0.0f}},
	{{-0.5f, -0.5f, 0.5f}, {1.0f, 0.0f, 1.0f}},
	{{0.5f, -0.5f, 0.5f}, {0.0f, 1.0f, 1.0f}},
	{{0.5f, 0.5f, 0.5f}, {1.0f, 1.0f, 1.0f}},
	{{-0.5f, 0.5f, 0.5f}, {0.0f, 0.0f, 0.0f}}};

/**
 * 立方体 6 面 × 2 三角形 = 36 个索引（面归属见行内注释）。
 *
 * ⚠️ **绕序是"从外面看顺时针"**——法线朝内。旧注释写"逆时针绕序"是错的。
 * 实测（批 12.1 单测 tests/test_cube_geometry.cppm 钉住，12/12 三角形）：
 * `dot(cross(B−A, C−A), 三角形重心) ≡ −0.5`，即叉积指向立方体**中心**。
 * 在 GL/Vulkan 默认 `frontFace = eCounterClockwise` 下，这意味着这些三角形
 * **从外面看是背面**。
 *
 * 后果（当前无害，但有前提）：`state_kit` 的 opaque 段 `cullMode = eNone`，
 * 绕序不影响结果；transparent 段是 `eBack` ⟹ 剔掉的恰是**朝外**的面，保留
 * 内部面 —— 封闭网格轮廓仍正确、单层混合的目标（见 state_kit 注释）也仍达成，
 * 但**带纹理的透明体会显示内侧**（看到的是远侧内壁）。真要修就是翻转索引顺序，
 * 那会改动 raster 结果与截图基线，属独立决策，不在"改注释"范围内。
 */
export const std::vector<uint32_t> cubeIndices = {
	0, 1, 2, 2, 3, 0,  // 前
	1, 5, 6, 6, 2, 1,  // 右
	5, 4, 7, 7, 6, 5,  // 后
	4, 0, 3, 3, 7, 4,  // 左
	3, 2, 6, 6, 7, 3,  // 顶
	4, 5, 1, 1, 0, 4   // 底
};

}  // namespace RGL
