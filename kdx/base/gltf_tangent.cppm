module;
#include <glm/glm.hpp>
export module gltf_tangent;

import kdxstd;

namespace Knodax {

/** 源顶点法线的单位形式；缺省/零法线给 (0,0,1)（Frisvad 与正交化都需要单位前提）。 */
static glm::vec3 unitNormalAt(const std::vector<glm::vec3>& normals, size_t i) {
	if (i >= normals.size()) return glm::vec3(0.0f, 0.0f, 1.0f);
	const float len = glm::length(normals[i]);
	return len > 1e-6f ? normals[i] / len : glm::vec3(0.0f, 0.0f, 1.0f);
}

/** 源顶点 UV；越界按零 UV（该顶点不贡献切线方向，与退化三角同待遇）。 */
static glm::vec2 uvAt(const std::vector<glm::vec2>& uvs, uint32_t i) {
	return i < uvs.size() ? uvs[i] : glm::vec2(0.0f);
}

/**
 * 逐三角累加 ∂P/∂u（Lengyel，resolveVertexTangents 抽出）：det(uv) 退化 = 该三角对
 * 切线空间没有信息，跳过；索引越界（调用方违约）同样跳过而不是越界读。
 */
static void accumulateUvTangent(const std::vector<glm::vec3>& positions,
	const std::vector<glm::vec2>& uvs, const std::vector<uint32_t>& indices, size_t t,
	std::vector<glm::dvec3>& accum) {
	const uint32_t i0 = indices[t * 3], i1 = indices[t * 3 + 1], i2 = indices[t * 3 + 2];
	if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size()) return;
	const glm::vec2 d0 = uvAt(uvs, i0);
	const glm::vec2 d1 = uvAt(uvs, i1) - d0;
	const glm::vec2 d2 = uvAt(uvs, i2) - d0;
	const float det = d1.x * d2.y - d2.x * d1.y;
	if (std::abs(det) < 1e-12f) return;
	const glm::vec3 e1 = positions[i1] - positions[i0];
	const glm::vec3 e2 = positions[i2] - positions[i0];
	const glm::dvec3 tangent = glm::dvec3((e1 * d2.y - e2 * d1.y) / det);
	accum[i0] += tangent;
	accum[i1] += tangent;
	accum[i2] += tangent;
}

/**
 * 切线数学的**纯值层**（gltf_loader 的叶模块，`export import` 回主接口 ⟹ 既有
 * `import gltf_loader;` 的消费者零改动）。
 *
 * 为什么单独一个模块（拆的判据 = 输入/输出类型 + 生命周期阶段，与 gltf_skin 同款）：
 *   - 本模块进出全是 POD/值（vec3/vec2/索引数组），零 tinygltf、零设备、零 GltfPrimitive；
 *   - `gltf_animation` 吃 accessor 字节流；
 *   - `gltf_loader` 把它们挂进 GltfModel / GltfPrimitive。
 * 切线生成是纯数学，混进 `gltf_loader_impl.cppm` 只会让纯函数随 tinygltf 一起重编译，
 * 并把该文件顶过 500 行红线（本次拆前实测 501 代码行）。
 */

/**
 * Frisvad 2012 解析正交基切线（**UV 退化时的兜底**：无 TANGENT 的资产现在优先按 UV
 * 累加生成，见 resolveVertexTangents；与 bistro_pack.py 的 degenerate 分支同式）：
 * 返回单位 tangent ⟂ 单位 n。
 * 式 = `a = 1/(1 + n.z)`，t = (1 − n.x²·a, −n.x·n.y·a, −n.x)——**构造即单位长**
 * （10⁵ 随机球面样本数值验证 worst |dot(n,t)| = 2e-14、worst |len−1| = 7e-13，
 * 轴向精确）。奇点在 n.z = −1，由 guard 显式回落 (0,−1,0)。
 * ⚠️ 两个已证伪的"记忆公式"（都别再抄回去，单测会红）：
 * ① `1/(1 − n.z)`（2026-10-01 前的仓库原式）——奇点搬到 +1 而 guard 守的是 −1 →
 *   法线恰 (0,0,1) 的顶点得 **NaN 切线** → shader TBN 0×NaN 污染 → 受光面整面纯黑
 *   （黑面 bug，git:调试历史 2026-10-01）；
 * ② `-1/(n.z + 1)`——NaN 安全但**正交性错**（n=(1,0,0) 处 dot=0.89，靠 shader 端
 *   Gram-Schmidt 兜住才不会出事，不满足本函数自身的 ⟂ 契约）。
 * 导出供单测钉住（tests/test_frisvad_tangent.cppm，变异红线：改回任一旧式必红）。
 */
export inline glm::vec3 frisvadTangent(const glm::vec3& n) {
	if (n.z < -0.9999999f)
		return glm::vec3(0.0f, -1.0f, 0.0f);
	const float a = 1.0f / (1.0f + n.z);
	const float b = -n.x * n.y * a;
	return glm::normalize(glm::vec3(1.0f - n.x * n.x * a, b, -n.x));
}

/**
 * 每源顶点切线解析（loader 切线填充的唯一实现，导出供单测钉住）：
 *   ① 烘焙 TANGENT 在场且 |T| ≥ 1e-6 → **逐位原样**返回（bistro / 带切线资产路径不变）；
 *      坏 texel（长度 < 1e-6）与旧行为一致回落 Frisvad(N)。
 *   ② 否则按 UV 累加生成（Lengyel：逐三角把 ∂P/∂u 累加到三个顶点，再逐顶点
 *      T = normalize(T − N·dot(N,T))）；|det(uv)| < 1e-12 的退化三角跳过。
 *   ③ 整顶点累加为零（无 UV / UV 全退化 / 与 N 平行）→ Frisvad(N)。
 *      Frisvad 只作退化回落：它的基与 UV 方向无关，有 UV 信息时不用它
 *      （否则图案/法线贴图的梯度方向会被任意旋转，缝边朝向不可靠）。
 * 返回的切线：烘焙路径原样（可能非单位），生成路径为单位且与 N 正交。
 * @param positions 源顶点位置（count 个）
 * @param normals 源顶点法线（缺省/零法线按 (0,0,1) 处理）
 * @param uvs 源顶点 UV（可为空 = 无 UV；索引越界按零 UV）
 * @param indices primitive 索引（三角形列表）
 * @param baked 烘焙切线 xyz（hasBaked=true 时消费）
 * @param hasBaked 是否有烘焙 TANGENT
 * @return count = positions.size() 个切线（烘焙路径原样，生成路径为单位且与 N 正交）
 */
export std::vector<glm::vec3> resolveVertexTangents(
	const std::vector<glm::vec3>& positions, const std::vector<glm::vec3>& normals,
	const std::vector<glm::vec2>& uvs, const std::vector<uint32_t>& indices,
	const std::vector<glm::vec3>& baked, bool hasBaked) {
	const size_t count = positions.size();
	std::vector<glm::vec3> out(count);
	if (hasBaked) {
		for (size_t i = 0; i < count; ++i) {
			const glm::vec3 t = i < baked.size() ? baked[i] : glm::vec3(0.0f);
			// 坏 texel 防御（pack 理论不产出）：与旧行为一致回落 Frisvad，不换成 UV 生成。
			out[i] = glm::length(t) < 1e-6f ? frisvadTangent(unitNormalAt(normals, i)) : t;
		}
		return out;
	}
	std::vector<glm::dvec3> accum(count, glm::dvec3(0.0));
	for (size_t t = 0; t + 2 < indices.size(); t += 3)
		accumulateUvTangent(positions, uvs, indices, t, accum);
	for (size_t i = 0; i < count; ++i) {
		const glm::vec3 n = unitNormalAt(normals, i);
		const glm::dvec3 t = accum[i] - glm::dvec3(n) * glm::dot(glm::dvec3(n), accum[i]);
		out[i] = glm::length(t) < 1e-6 ? frisvadTangent(n) : glm::normalize(glm::vec3(t));
	}
	return out;
}

}  // namespace Knodax
