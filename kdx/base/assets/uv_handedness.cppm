export module uv_handedness;

import kdxstd;

/**
 * uv_handedness —— 三角形 UV Jacobian 手性符号的**唯一** C++ 实现（kdxbase，纯 CPU 零设备）
 *
 * ## 为什么单独一个叶子模块（债-163）
 *
 * 这条式子曾在三处各写一份，靠「各自单测对拍同一条式子」防漂移：
 *   ① `gltf_loader_impl.cppm`（权威 static，索引 + 交错 UV 形态）
 *   ② `meshlet_hand_impl.cppm`（int8 簇寻址形态）
 *   ③ `procedural_model_impl.cppm`（float 版）
 * 三份各自对拍公式 = 三份都"看着对"，而**漂移发生在改一处没改另两处**时：三条判据会各自
 * 继续绿，因为每条测的都是自己那份实现，没有任何一条能发现「②和③现在算的是不同的东西」。
 * 项目哲学第 1 条：单一来源不承重，**访问路径消费那个来源**才承重 ⟹ 公式收进这里，
 * 三个调用点只做「取 UV 三元组 → 调这里 → 转成自己的载体类型」，不再有任何一处自己算 det。
 *
 * ## 语义（逐位不变，从 loader 版本原样收口）
 *
 * `s1 = uv1 − uv0`、`s2 = uv2 − uv0`（逐分量 float 减法）；`det = s1x·s2y − s2x·s1y`；
 * **`det < 0 → −1`，否则 `+1`**。⚠ `det == 0` 与 NaN 都走 `+1`：NaN 的比较恒假 ⟹ 落 `+1`
 * 分支；「等价改写」成 `!(det >= 0)` 会把它翻成 `−1`。这条算符形状由
 * `tests/test_uv_handedness.cppm` 的 NaN 锚点专门钉住。
 *
 * ## 调用方（全部消费本模块，全仓不再有第二份 C++ 式子）
 *
 *   - `gltf_loader_impl.cppm::fillTangents`：按 primitive 索引取交错 UV → 本函数 → float 进 tangent.w
 *   - `meshlet_hand_impl.cppm::accumulateCluster`：簇寻址读出三顶点 UV → 本函数 → int8 载体
 *   - `procedural_model_impl.cppm::makeProceduralModel`：按 `ProceduralMesh` 索引取 UV → 本函数 → float 进 tangent.w
 *   - shader 侧 `kdx/shaders/meshlet.mesh.slang` 是同式的 GPU 重算（Slang 不能 import C++ 模块）；
 *     它与 CPU 参考的一致性靠引擎启动 INFO 的统计锚对账（口径 → `meshlet_hand.cppm` 文件头）。
 */

namespace Knodax {

/**
 * 三角形 UV Jacobian 手性符号。
 *
 * @param u0,v0 第一个顶点的 UV
 * @param u1,v1 第二个顶点的 UV
 * @param u2,v2 第三个顶点的 UV
 * @return det < 0 → -1，否则 +1（含 det == 0 与 NaN，见文件头算符形状一节）
 */
export int uvTriangleHandedness(float u0, float v0, float u1, float v1, float u2, float v2) {
	const float s1x = u1 - u0, s1y = v1 - v0;
	const float s2x = u2 - u0, s2y = v2 - v0;
	return (s1x * s2y - s2x * s1y) < 0.0f ? -1 : 1;
}

}  // namespace Knodax
