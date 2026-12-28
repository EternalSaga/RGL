module;
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
module procedural_geometry:impl;

import procedural_geometry;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import kdxstd;

namespace Knodax {

namespace {

/** 取第 axis 个坐标轴的单位向量（0=X, 1=Y, 2=Z）。 */
glm::vec3 unitAxis(int axis) {
	return axis == 0 ? glm::vec3(1.0f, 0.0f, 0.0f)
	   : (axis == 1 ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f));
}

/** 第 axis 个方向上的半轴长。 */
float halfAlong(const glm::vec3& half, int axis) {
	return axis == 0 ? half.x : (axis == 1 ? half.y : half.z);
}

/** 三个轴向的循环序：cross(unit(b), unit(c)) == unit(a)，其中 (a,b,c) 取 (0,1,2) 及其轮换。 */
constexpr int kNextAxis[3] = {1, 2, 0};
constexpr int kPrevAxis[3] = {2, 0, 1};

/** 把一个顶点（位置 + 法向 + UV）追加进网格。 */
void pushVertex(ProceduralMesh& m, const glm::vec3& p, const glm::vec3& n, glm::vec2 uv) {
	m.positions.insert(m.positions.end(), {p.x, p.y, p.z});
	m.normals.insert(m.normals.end(), {n.x, n.y, n.z});
	m.uvs.insert(m.uvs.end(), {uv.x, uv.y});
}

/** 按 (u, v) 参数角生成球面上一点（θ = 余纬度，φ = 经度）。 */
glm::vec3 spherePoint(float radius, float theta, float phi) {
	const float st = std::sin(theta);
	return radius * glm::vec3(st * std::cos(phi), st * std::sin(phi), std::cos(theta));
}

}  // namespace

ProceduralMesh makeBox(float hx, float hy, float hz) {
	ProceduralMesh m;
	if (hx <= 0.0f || hy <= 0.0f || hz <= 0.0f)
		return m;  // 退化输入 = 空网格（理由见接口注释：让调用方能区分"空"与"错"）
	const glm::vec3 half(hx, hy, hz);

	// 六个面：每个面由 (法向轴 a, 朝向 s) 决定。面内两条参数轴取 (b, c) = a 的轮换，于是
	// cross(unit(b), unit(c)) == unit(a) ⟹ s = +1 时 (v0,v1,v2) 的叉积天然朝外；s = −1 时把两条
	// 参数轴对调（cross(unit(c), unit(b)) == −unit(a)）即可，**不靠逐个面试错**。
	// 顶点顺序 (-,-) → (+,-) → (+,+) → (-,+) 与索引 0,1,2 / 0,2,3 一起构成朝外绕序（判据逐三角形
	// 核对 dot(cross(B−A, C−A), 重心 − 中心) > 0，当年内建 cube 的朝内绕序在该判据下是红的；
	// 该几何已删，朝内坏样本作为阳性锚点留在 tests/test_procedural_geometry.cppm）。
	for (int a = 0; a < 3; ++a) {
		for (const float s : {1.0f, -1.0f}) {
			// 面内两条参数轴：s = +1 取 (next, prev) 使 cross(u, v) = +unit(a)；s = −1 对调两轴，
			// cross 随之翻向 ⟹ 同一个公式覆盖六个面，不逐个面试错。
			const int uAxis = s > 0.0f ? kNextAxis[a] : kPrevAxis[a];
			const int vAxis = s > 0.0f ? kPrevAxis[a] : kNextAxis[a];
			const glm::vec3 n = s * unitAxis(a);
			// 🔴 面心 = 沿**该面法向轴**偏移一个半轴长，另外两轴为 0（不是角点 (±hx,±hy,±hz)）
			const glm::vec3 center = s * halfAlong(half, a) * unitAxis(a);
			const glm::vec3 eu = unitAxis(uAxis);
			const glm::vec3 ev = unitAxis(vAxis);
			const float hu = halfAlong(half, uAxis);
			const float hv = halfAlong(half, vAxis);
			const uint32_t base = static_cast<uint32_t>(m.vertexCount());
			// 面内四角：(-,-) (+,-) (+,+) (-,+)
			pushVertex(m, center - hu * eu - hv * ev, n, {0.0f, 0.0f});
			pushVertex(m, center + hu * eu - hv * ev, n, {1.0f, 0.0f});
			pushVertex(m, center + hu * eu + hv * ev, n, {1.0f, 1.0f});
			pushVertex(m, center - hu * eu + hv * ev, n, {0.0f, 1.0f});
			m.indices.insert(m.indices.end(), {base, base + 1u, base + 2u, base, base + 2u, base + 3u});
		}
	}
	return m;
}

ProceduralMesh makeUVSphere(float radius, uint32_t stacks, uint32_t slices) {
	ProceduralMesh m;
	// 合法性：stacks ≥ 2 才有上下两极点之间的带；slices ≥ 3 才围得住一圈（< 3 是退化多边形）。
	if (radius <= 0.0f || stacks < 2u || slices < 3u)
		return m;

	const float kPi = glm::pi<float>();
	// 🔴 每圈顶点数取 slices + 1（**接缝重复一份**），不是 slices。
	// 若用 slices 个顶点 + `j % slices` 回绕，最后一列的四边形在 UV 里会从 u = 1/slices
	// **跳回** u = 1（而不是继续走到 0）⟹ 那一列的 UV 有向面积翻号。实测：10×16 的球 288 个
	// 三角形里有 18 个手性相反（接缝列 + 两极带各一）。
	// 接缝本身（UV 不连续）是球面参数化的固有代价，去不掉；能去掉的是**翻号**——而翻号才是
	// 会让命中着色出错的性质（判据 ③ 钉的就是它，不是「没有接缝」）。
	// ⚠ 而复制列的**位置**必须与 j = 0 逐位相同（见下方 `j % slices`），否则留 1e-7 裂缝
	// → 光追里射线打在缝上两侧都不命中 = GI 沿接缝漏光。判据 = ④d（逐位比较，不是近似）。
	const uint32_t ringVerts = slices + 1u;
	const uint32_t poleSouth = 1u + (stacks - 1u) * ringVerts;

	// 顶点：北极 1 个 → 中间 stacks-1 圈纬度环（每圈 slices 个）→ 南极 1 个
	// ⟹ 顶点数 = (stacks - 1) * slices + 2（判据按这条闭式核对）
	pushVertex(m, glm::vec3(0.0f, 0.0f, radius), glm::vec3(0.0f, 0.0f, 1.0f), {0.5f, 0.0f});
	for (uint32_t i = 1; i < stacks; ++i) {
		const float theta = kPi * static_cast<float>(i) / static_cast<float>(stacks);
		for (uint32_t j = 0; j < ringVerts; ++j) {
			// 🔴 位置用 `j % slices`、UV 用 `j`（见下）。两者**故意不同源**：
			// j = slices 是接缝的复制列，它的**位置**必须与 j = 0 **逐位相同**——若按 φ = 2π 重算，
			// float 的 sin(2π) ≈ −8.7e-8 ≠ sin(0) = 0 ⟹ 接缝两侧顶点差 1e-7，光追里就是一条
			// **裂缝**（射线打在缝上两侧都不命中 → GI 沿接缝漏光/火点）。而 UV 必须**单调不回绕**
			// 才能让手性一致（判据 ③）。一份顶点同时满足这两条，只能靠"位置取模、UV 不取模"。
			const float phi = 2.0f * kPi * static_cast<float>(j % slices) / static_cast<float>(slices);
			const glm::vec3 p = spherePoint(radius, theta, phi);
			// 法向 = 单位化位置（球面的闭式性质，判据逐顶点核对）。
			// u 随 j **单调下降**（1 → 0），接缝处不再回绕 ⟹ 全网格 UV 手性一致。
			pushVertex(m, p, glm::normalize(p), {1.0f - static_cast<float>(j) / static_cast<float>(slices),
				static_cast<float>(i) / static_cast<float>(stacks)});
		}
	}
	pushVertex(m, glm::vec3(0.0f, 0.0f, -radius), glm::vec3(0.0f, 0.0f, -1.0f), {0.5f, 1.0f});

	// 第 i 圈（1..stacks-1）第 j 段的顶点下标
	// j 允许取到 slices（接缝的重复列），故**不取模**
	const auto ring = [&](uint32_t i, uint32_t j) {
		return 1u + (i - 1u) * ringVerts + j;
	};

	// 北极带：slices 个三角形，顺序 (pole, ring[j], ring[j+1]) 为朝外（判据核对）
	for (uint32_t j = 0; j < slices; ++j)
		m.indices.insert(m.indices.end(), {0u, ring(1u, j), ring(1u, j + 1u)});
	// 中间带：每格两个三角形，顺序 (v0, v1, v2) / (v0, v2, v3)，v1 在更南的一圈
	for (uint32_t i = 1u + 1u; i < stacks; ++i)
		for (uint32_t j = 0; j < slices; ++j) {
			const uint32_t v0 = ring(i - 1u, j);
			const uint32_t v1 = ring(i, j);
			const uint32_t v2 = ring(i, j + 1u);
			const uint32_t v3 = ring(i - 1u, j + 1u);
			m.indices.insert(m.indices.end(), {v0, v1, v2, v0, v2, v3});
		}
	// 南极带：顺序与北极**相反**才朝外（(ring[j], pole, ring[j+1])，判据核对）
	for (uint32_t j = 0; j < slices; ++j)
		m.indices.insert(m.indices.end(), {ring(stacks - 1u, j), poleSouth, ring(stacks - 1u, j + 1u)});

	return m;
}

}  // namespace Knodax
