module;
#include <glm/glm.hpp>  // 顶点算术（GMF include，同 aa_target / procedural_geometry 惯例；rlstd 不带 glm）
module procedural_model:impl;

import procedural_model;  // clang 不给 partition impl unit 隐式 import 主接口——必须显式
import rlstd;
import procedural_geometry;   // ProceduralMesh（输入形态）
import gltf_loader;           // GltfModel / GltfPrimitive / BoundingSphere / frisvadTangent
import model_types_generated; // ModelVertex

namespace RGL {

// 🔴 **「48B 交错」这件事的机器判据**：`model_types_generated` 已把 `sizeof(ModelVertex) == 48`
// 与逐字段 `offsetof` 钉成 static_assert（期望值来自反射产物，不抄生成物——AGENTS §2），本条
// 补的是它**没有**的那一半：四个字段**排满**顶点、中间没有间隙。少了这条，"交错"就只是注释里
// 的一个形容词——哪天 ModelVertex 多出一个带对齐要求的字段，sizeof 仍可能是 48 的倍数而字段间
// 出现 padding，而本模块按成员名赋值照样编得过、上传的字节却和 shader 的 `Load<ModelVertex>` 分家。
static_assert(sizeof(ModelVertex) == 2u * sizeof(glm::vec3) + sizeof(glm::vec2) + sizeof(glm::vec4),
              "ModelVertex 的四个字段不再紧密排满顶点（出现 padding ⟹ 「48B 交错」名不副实）");

namespace {

// ── 源数组的每顶点分量数 ────────────────────────────────────────────────────
// 出处 = `ProceduralMesh` 的字段文档（positions/normals = xyz 连续、uvs = uv 连续），不是
// 本模块的发明。目标侧**一个都不需要**：`ModelVertex` 按成员名赋值，字节布局由上面的
// static_assert 与反射产物共同担保，本文件不写死任何 stride/offset 数字。
constexpr size_t kVec3Floats = 3u;
constexpr size_t kVec2Floats = 2u;
/** 一个三角形占的索引数；去索引展开后**同时**是每三角形的输出顶点数（同一条事实的两面）。 */
constexpr size_t kIndicesPerTriangle = 3u;

/**
 * 源网格的自洽性检查——**越界读的唯一防线**（接口注释：本模块不信任构造方）。
 *
 * 逐条都是"缺了就会静默读越界或静默少画"的形态，不是装饰：
 *   - positions / normals 长度不匹配 ⟹ 搬法向时读越界；
 *   - uvs 长度不是 `顶点数 × 2` ⟹ 搬 uv 时读越界（`gltf_loader` 2026-08-30 的 uv 越界读
 *     artifact 就是这个形状，见 `model_importer_impl.cppm` 分块注释里记的根因）；
 *   - 索引 ≥ 顶点数 ⟹ 三个属性数组全部读越界；
 *   - 索引数不是 3 的倍数 ⟹ 尾部残三角形，`triangleCount` 与 `vertices.size()` 从此对不上。
 * 空网格（顶点数 0 或索引数 0）同样判 false：它没有可画的东西，而"零顶点的 primitive"会让
 * `uploadModelMeshes` 去为一个 0 字节的块建 buffer。
 *
 * @param mesh 待检查的源网格
 * @return true = 可以安全展开
 */
bool isConvertible(const ProceduralMesh& mesh) {
	if (mesh.positions.size() % kVec3Floats != 0u || mesh.indices.empty())
		return false;
	const size_t verts = mesh.vertexCount();
	if (verts == 0u)
		return false;
	if (mesh.normals.size() != verts * kVec3Floats || mesh.uvs.size() != verts * kVec2Floats)
		return false;
	if (mesh.indices.size() % kIndicesPerTriangle != 0u)
		return false;
	// triangleCount 是 uint32_t（引擎契约），展开前先确认装得下（装不下 = 静默回绕成小数）
	if (mesh.indices.size() / kIndicesPerTriangle > std::numeric_limits<uint32_t>::max())
		return false;
	for (const uint32_t idx : mesh.indices)
		if (idx >= verts)
			return false;
	return true;
}

/**
 * 逐三角形 UV Jacobian 手性 w（`tangent.w`）。
 *
 * 🔴 **公式权威 = `gltf_loader_impl.cppm::uvTriangleHandedness`（逐字符照抄语义）**：
 * `s1 = uv[i1] − uv[i0]`、`s2 = uv[i2] − uv[i0]`（逐分量 float 减）；
 * `det = s1x·s2y − s2x·s1y`；**`det < 0 → −1`，否则 `+1`**——含 `det == 0` 与 NaN 走 `+1`
 * 的现行语义（NaN 的比较恒假 ⟹ 落 `+1` 分支；写成 `!(det >= 0)` 形态就把它翻成 `−1` 了）。
 * 整三角形三个顶点同值（loader `fillTangents` 同口径）。
 *
 * ⚠ **本仓现在有三份同式副本**（loader 的 static 版、`meshlet_hand_impl.cppm` 的 int8 版、
 * 本文件）。`meshlet_hand` 的文件头已把"不 import loader 那个 static 函数"的理由写清（它住在
 * `gltf_loader:impl`、也不该被 import），并靠"同式 + 单测在随机 UV 三元组上对拍**公式**"担保
 * 一致；本模块照它的形态做。**更好的做法是把公式抽到一处三方共用**（新建一个只放这一条式的
 * 叶子模块，三份调用点都改成 import 它）——本刀没做，因为那要同时改 loader 与 meshlet_hand
 * 两条已交付线，风险与本刀收益不成比例。三份副本的漂移由各自的单测拦：本文件的判据 =
 * tests/test_procedural_model.cppm 的「手性判据自己的锚点」+「随机 UV 三元组对拍」两条。
 *
 * @param mesh 源网格（前置：已过 `isConvertible`）
 * @param t 三角形下标（三角形 = 索引数组的 `[3t, 3t+3)`）
 * @return det < 0 → -1.0f，否则 +1.0f
 */
float uvTriangleHandedness(const ProceduralMesh& mesh, size_t t) {
	const uint32_t i0 = mesh.indices[t * kIndicesPerTriangle];
	const uint32_t i1 = mesh.indices[t * kIndicesPerTriangle + 1u];
	const uint32_t i2 = mesh.indices[t * kIndicesPerTriangle + 2u];
	const size_t b0 = static_cast<size_t>(i0) * kVec2Floats;
	const size_t b1 = static_cast<size_t>(i1) * kVec2Floats;
	const size_t b2 = static_cast<size_t>(i2) * kVec2Floats;
	const float s1x = mesh.uvs[b1] - mesh.uvs[b0], s1y = mesh.uvs[b1 + 1u] - mesh.uvs[b0 + 1u];
	const float s2x = mesh.uvs[b2] - mesh.uvs[b0], s2y = mesh.uvs[b2 + 1u] - mesh.uvs[b0 + 1u];
	return (s1x * s2y - s2x * s1y) < 0.0f ? -1.0f : 1.0f;
}

/**
 * 保守包围球：球心 = 顶点盒中心，半径 = 到最远顶点的距离（**宁可大不可小**）。
 *
 * 与 `gltf_loader_impl.cppm::enclosingSphere` 同为保守界，但**球心不同**：那边取点集质心，
 * 而质心是浮点累加序的函数（loader 自己的注释就要求「调用方须保证与旧实现顺序一致」）。本模块
 * 的确定性判据要的是"与遍历序无关"，故取盒心——先例 = 同为内存合成模型的
 * `aa_target.cppm::boundsOf`（同款算法，同款理由）。
 *
 * @param vertices 去索引后的顶点（只读 position）
 * @return 节点局部包围球；空顶点 → 默认 {0,0}（本模块走不到：`isConvertible` 已挡）
 */
BoundingSphere enclosingSphere(const std::vector<ModelVertex>& vertices) {
	BoundingSphere sphere;
	if (vertices.empty())
		return sphere;
	glm::vec3 lo = vertices[0].position, hi = vertices[0].position;
	for (const auto& v : vertices)
		for (uint32_t a = 0; a < kVec3Floats; ++a) {
			lo[a] = std::min(lo[a], v.position[a]);
			hi[a] = std::max(hi[a], v.position[a]);
		}
	sphere.center = 0.5f * (lo + hi);
	for (const auto& v : vertices)
		sphere.radius = std::max(sphere.radius, glm::length(v.position - sphere.center));
	return sphere;
}

}  // namespace

GltfModel makeProceduralModel(const ProceduralMesh& mesh) {
	GltfModel model;
	// 退化/畸形输入 → 空模型（零 primitive）。不抛、不返回 expected：与 `procedural_geometry`
	// 的「退化输入返回空网格」同一条出口，让调用方在启动期自己给可归因的消息。
	if (!isConvertible(mesh))
		return model;

	GltfPrimitive prim;
	const size_t triCount = mesh.triangleCount();
	// 🔴 去索引展开**只有一条合法路径**：按索引顺序逐点搬。这里出现 sort / unique / 顶点复用
	// 哈希表的那一刻，`procedural_geometry` 钉住的「绕序朝外」与「UV 手性一致」就没了，而且
	// 不报错——判据 ③④（tests/test_procedural_model.cppm）就是专门为此而写的。
	prim.vertices.resize(triCount * kIndicesPerTriangle);
	for (size_t t = 0; t < triCount; ++t) {
		const float w = uvTriangleHandedness(mesh, t);  // 整三角形同值（loader fillTangents 同口径）
		for (size_t k = 0; k < kIndicesPerTriangle; ++k) {
			const uint32_t src = mesh.indices[t * kIndicesPerTriangle + k];
			const size_t out = t * kIndicesPerTriangle + k;
			const size_t b3 = static_cast<size_t>(src) * kVec3Floats;
			const size_t b2 = static_cast<size_t>(src) * kVec2Floats;
			ModelVertex& v = prim.vertices[out];
			v.position = glm::vec3(mesh.positions[b3], mesh.positions[b3 + 1u], mesh.positions[b3 + 2u]);
			v.normal = glm::vec3(mesh.normals[b3], mesh.normals[b3 + 1u], mesh.normals[b3 + 2u]);
			v.uv = glm::vec2(mesh.uvs[b2], mesh.uvs[b2 + 1u]);
			// 源数据没有切线 ⟹ Frisvad 解析正交基兜底（与 loader 对无 TANGENT 资产同一条路：
			// `resolveVertexTangent` 的 `frisvadTangent(glm::normalize(normal))`）。normalize 是
			// 公式自己的前提（frisvadTangent 头注：返回单位 t ⟂ **单位** n），不是防御性装饰。
			v.tangent = glm::vec4(frisvadTangent(glm::normalize(v.normal)), w);
		}
	}

	prim.triangleCount = static_cast<uint32_t>(triCount);
	prim.hasUv = true;  // 源网格带 uv（无 uv 的程序化几何本模块不负责）
	prim.bounds = enclosingSphere(prim.vertices);
	// nodeWorld 保持默认单位阵、材质类字段保持默认值（接口注释：本模块不管外观）。

	// 单 primitive + nodeWorld 单位阵 ⟹「各 primitive 包围球的并」退化成它自己。
	model.bounds = prim.bounds;
	model.primitives.push_back(std::move(prim));
	return model;
}

}  // namespace RGL
