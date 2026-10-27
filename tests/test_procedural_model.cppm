module;
/**
 * test_procedural_model —— `rgl/procedural_model.cppm` 的闭式判据（**纯 CPU，零设备**，`just test` 就跑）
 *
 * ## 本文件的存在理由
 *
 * 转换器是那种「错了也不报错、只是画面悄悄不对」的东西。它把 `procedural_geometry` 辛苦钉住的
 * 三条光追依赖性质（绕序朝外 / 全局索引 / UV 手性一致）搬进 `GltfModel`，而**搬运有两种长得
 * 一样、后果完全不同的写法**：按索引展开（对）与排序/去重/合并顶点（错）。后者是顶点缓冲的
 * 常规优化，不报错、不改像素以外的任何东西，而它把 ① 与 ③ 直接抹掉——光追开背面剔除后物体
 * 从外面看全是背面 ⟹ 消失。
 *
 * ⟹ 本文件最有价值的一条不是"数量对不对"，而是**把上游的两条性质检查在转换产物上重跑一遍**
 *（判据 ③④）。源网格的性质由 `tests/test_procedural_geometry.cppm` 负责，两份判据各自独立：
 * 上游坏了红它那份，转换器破坏了性质红这份。
 *
 * ## 期望值出处（全部闭式独立算，**没有一条取被测码的输出**）
 *
 *   - 数量 = `procedural_geometry` 接口文档写明的拓扑闭式：球 = `2·slices + (stacks−2)·slices·2`
 *     三角形；盒 = 12 三角形。转换器不改拓扑。
 *   - 逐点等价 = 「输出第 `3t+k` 个顶点 ≡ 源网格第 `indices[3t+k]` 个顶点」这条**定义**，
 *     逐 float 位（`std::bit_cast<uint32_t>`）——这是"搬过去"不是"算出来"，近似比较会放过
 *     任何一次重算浮点的实现。
 *   - 绕序 = `dot(cross(B−A, C−A), 重心 − 中心) > 0`（`procedural_geometry` 判据 ① 同一个式子，
 *     在**产物**上重算）。
 *   - UV 手性 = 有向面积 `e1x·e2y − e1y·e2x` 全网格同号（同上，判据 ③ 的式子）。
 *   - 包围球 = 盒的闭式球是**解析**的：`makeBox(hx,hy,hz)` 的顶点集张成 `[-hx,hx]×[-hy,hy]×[-hz,hz]`
 *     ⟹ 球心 (0,0,0)、半径 `sqrt(hx²+hy²+hz²)`。两条半边各一条断言（装得下 / 不许比闭式大）——
 *     只钉"装得下"的话，把半径改成 1e9 也全绿（skill rgl-test-discipline「对称判据的每一半边」）。
 *   - 手性 ±1 = 手写的 UV 三角形，det 逐分量手算（正手 det=+1、反手 det=−1，全是二进制精确值）。
 *   - 公式对拍 = 测试里**独立写出**的 `det < 0 → −1 否则 +1`（double 域），与被测的 float 实现比
 *     符号；UV 取 0.25 格点 ⟹ float det 与 double det 逐位同号（口径同 `test_meshlet_hand`）。
 *
 * ## 🔴 变异红线声明（哪个变异让我红；**全部实跑**，工装 = /tmp/opencode/mutate_pm.py，
 * ## 每条还原后重跑基线断言全绿：6/6 通过；基线 = 11 用例 / 7117 断言全绿）
 *
 *   M1 展开改成按源顶点下标排序    → 红 1885：②（position/normal/uv 逐位）+ ③（绕序）+ ④
 *   M2 第 0 个面顶点顺序翻转       → 红  314：② + ③（绕序）+ ④（同号 + w 与 uvArea 分家）
 *   M3 搬 uv 时把 u 取反（全局镜像）→ 红  962：② + ④ 的**绝对符号**那条
 *   M4 包围球半径乘 0.5            → 红   37：⑤ 的"装得下"半边（另半边"不比闭式大"同红）
 *   M5 手性判据恒返回 +1           → 红  221：⑦ 锚点（镜像 UV 得 +1）+ ⑧ 对拍
 *   M6 手性判据写成 det <= 0       → 红   76：⑦ 的 det==0 那条 + ⑧ 的零 det 样本
 *
 * 🔴 **M3 是本轮唯一"判据被变异证伪过"的一条，教训记在这里**：判据 ④ 的第一版**只钉"全网格
 * 同号"**（照抄上游 `procedural_geometry` 判据 ③ 的口径），实测 M3 下它**全绿**——把所有三角形的
 * u 一起镜像会让每个有向面积**同时**翻号，同号性质纹丝不动，只有逐点判据 ② 抓到了它。
 * ⟹ "同号"防的是**局部翻号**（bistro 那种 82% 镜像的形态），而"转换器把整套 UV 镜像了"是本刀
 * 特有的失效形态，得另钉**绝对符号**。补上的那半边把期望值写成闭式推导（见判据 ④ 注释：两个
 * 生成器的全部三角形 UV 有向面积恒正 ⟹ `tangent.w` 恒 +1），M3 复跑才红。
 * **同一类错的通用形态：对称判据只钉了一半。**
 *
 * ⚠ 变异工装自己也曾给出错读数：第一版读数器用 `cppm:(\d+):` 抓红行，而 doctest 会给**每个发过
 *   MESSAGE 的用例**都打一个上下文块（与过没过无关）⟹ 判据 ④⑧（都带 MESSAGE）被误记成"六条变异
 *   全红"，连 M4（只改包围球）的归因都被污染。已改成"按 `===` 切块、只认含 `ERROR:` 的块"，并给
 *   读数器加了**两半自检**（green 样本必须读空 + 合成 red 样本必须读出正确行号）——读数器自己
 *   没自检，它的假红/假绿与代码的真红真绿长得一模一样。
 *
 * ⚠ 另外三条本仓反复踩的坑（变异保留变量使用 / 进场与还原后都必须先重建 / 红了要读是哪一行红）
 *   → skill rgl-test-discipline。M1 的第一版还把 src 换成裸输出下标（36 槽 vs 盒的 24 顶点）
 *   ⟹ 拿到的是越界读而不是判据红，**变异不许引入越界读**，改成"排序后展开"才是想打的那个性。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <bit>            // std::bit_cast（逐 float 位比较）
#include <cmath>
#include <cstdint>
#include <initializer_list>  // modules 坑：range-for / 花括号列表要真 STL 头（只 include doctest 不够）
#include <string>
#include <vector>

export module test_procedural_model;

import rlstd;
import test_support;          // Lcg（确定性采样器，种子写死）
import procedural_geometry;   // 被测的输入形态 + 闭式拓扑的出处
import procedural_model;      // 被测
import gltf_loader;           // GltfModel / GltfPrimitive / BoundingSphere
import model_types_generated; // ModelVertex

namespace RGL {
namespace {

// ── 读产物的小助手（**只读**，不参与任何期望值的计算）────────────────────────
//
// 🔴 没有 `const GltfPrimitive& onlyPrim(GltfModel&&)` 这类便捷形态：从函数返回**临时量的
// 成员引用**不延长其生命周期（lifetime extension 只在临时量直接绑到引用时生效），那样写会得到
// 一个悬空引用而编译期一声不响。下面所有用例都先把模型落成具名局部量，再取 `const&`。

/** 取产物模型唯一的 primitive（并钉住"单 primitive"这条契约）。入参**必须是具名左值**。 */
const GltfPrimitive& onlyPrim(const GltfModel& m) {
	REQUIRE(m.primitives.size() == 1u);
	return m.primitives[0];
}

/** 源网格第 i 个顶点的位置 / 法向 / UV。 */
glm::vec3 srcPos(const ProceduralMesh& m, uint32_t i) {
	return glm::vec3(m.positions[3u * i], m.positions[3u * i + 1u], m.positions[3u * i + 2u]);
}
glm::vec3 srcNrm(const ProceduralMesh& m, uint32_t i) {
	return glm::vec3(m.normals[3u * i], m.normals[3u * i + 1u], m.normals[3u * i + 2u]);
}
glm::vec2 srcUv(const ProceduralMesh& m, uint32_t i) {
	return glm::vec2(m.uvs[2u * i], m.uvs[2u * i + 1u]);
}

/** 逐 float 位相同（不是 Approx：这是"搬过去"，不是"算出来"）。 */
bool sameBits(float a, float b) {
	return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
}
bool sameBits(const glm::vec3& a, const glm::vec3& b) {
	return sameBits(a.x, b.x) && sameBits(a.y, b.y) && sameBits(a.z, b.z);
}
bool sameBits(const glm::vec2& a, const glm::vec2& b) {
	return sameBits(a.x, b.x) && sameBits(a.y, b.y);
}

/**
 * 绕序符号：`dot(cross(B−A, C−A), 重心 − 中心)`。
 *
 * > 0 ⟺ 叉积指向外侧。**这就是 `procedural_geometry` 判据 ① 的同一个式子**，唯一区别是它读
 * `m.indices[]` 取顶点、本函数直接读产物的连续三个顶点——这正是"在转换产物上重跑上游判据"。
 */
double windingSign(const GltfPrimitive& prim, size_t tri, const glm::vec3& center) {
	const glm::vec3 a = prim.vertices[tri * 3u].position;
	const glm::vec3 b = prim.vertices[tri * 3u + 1u].position;
	const glm::vec3 c = prim.vertices[tri * 3u + 2u].position;
	const glm::vec3 centroid = (a + b + c) / 3.0f;
	return glm::dot(glm::cross(b - a, c - a), centroid - center);
}

/** UV 三角形的有向面积 z 分量（double 域算，避免 float 相消淹掉符号）。 */
double uvArea(const GltfPrimitive& prim, size_t tri) {
	const glm::vec2 u0 = prim.vertices[tri * 3u].uv;
	const glm::vec2 u1 = prim.vertices[tri * 3u + 1u].uv;
	const glm::vec2 u2 = prim.vertices[tri * 3u + 2u].uv;
	const double e1x = static_cast<double>(u1.x) - u0.x, e1y = static_cast<double>(u1.y) - u0.y;
	const double e2x = static_cast<double>(u2.x) - u0.x, e2y = static_cast<double>(u2.y) - u0.y;
	return e1x * e2y - e1y * e2x;
}

/** 球面网格的闭式三角形数（出处 = `procedural_geometry.cppm` 的拓扑文档，不是被测码）。 */
size_t sphereTriangleCount(uint32_t stacks, uint32_t slices) {
	return 2u * slices + static_cast<size_t>(stacks - 2u) * slices * 2u;
}

/** 把 ModelVertex 数组拼成字节串（确定性判据用；逐字节比较比逐元素 Approx 更强也更便宜）。 */
std::string bytesOf(const std::vector<ModelVertex>& v) {
	std::string out;
	out.reserve(v.size() * sizeof(ModelVertex));
	for (const auto& x : v) {
		const auto* p = reinterpret_cast<const char*>(&x);
		out.append(p, sizeof(ModelVertex));
	}
	return out;
}

/**
 * 手写一份最小 `ProceduralMesh`（**判据 ⑦⑧ 的输入不取被测码**：手写的 UV 三角形）。
 *
 * 位置固定成 (0,0,0)/(1,0,0)/(0,1,0)（法向 +Z），UV 由调用方给 ⟹ 手性完全由 UV 决定。
 */
ProceduralMesh handTriangle(glm::vec2 uv0, glm::vec2 uv1, glm::vec2 uv2) {
	ProceduralMesh m;
	m.positions = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
	m.normals = {0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f};
	m.uvs = {uv0.x, uv0.y, uv1.x, uv1.y, uv2.x, uv2.y};
	m.indices = {0u, 1u, 2u};
	return m;
}

/** 独立实现的 UV 手性（double 域；判据 ⑦⑧ 的期望值出处，与被测的 float 实现无共同出处）。 */
int uvHandExpected(glm::vec2 a, glm::vec2 b, glm::vec2 c) {
	const double s1x = static_cast<double>(b.x) - a.x, s1y = static_cast<double>(b.y) - a.y;
	const double s2x = static_cast<double>(c.x) - a.x, s2y = static_cast<double>(c.y) - a.y;
	return (s1x * s2y - s2x * s1y) < 0.0 ? -1 : 1;
}

}  // namespace

TEST_SUITE_BEGIN("procedural_model");

// ── 判据 ①：数量闭式 ───────────────────────────────────────────────────────
TEST_CASE("pm ①：数量闭式（vertices.size() == 3 × 源三角形数，跨 5 组球参数 + 盒）") {
	{
		const ProceduralMesh box = makeBox(0.5f, 1.0f, 2.0f);
		const GltfModel m = makeProceduralModel(box);
		// 盒的闭式：6 面 × 2 三角形 = 12（出处 = procedural_geometry 的接口文档）
		REQUIRE(box.triangleCount() == 12u);
		const GltfPrimitive& prim = onlyPrim(m);
		CHECK(prim.vertices.size() == 3u * 12u);
		CHECK(prim.triangleCount == 12u);
		CHECK(prim.vertices.size() == static_cast<size_t>(prim.triangleCount) * 3u);
	}
	// 球的参数表（含最小合法值 2×3，与 test_procedural_geometry 用的同一批）。写成行内
	// std::vector<pair> 而不是命名常量 = 该文件的既有写法（判据 ① 的球那一条）。
	for (const auto& [stacks, slices] : std::vector<std::pair<uint32_t, uint32_t>>{
			 {2u, 3u}, {3u, 4u}, {7u, 5u}, {8u, 12u}, {16u, 32u}}) {
		INFO("stacks=" << stacks << " slices=" << slices);
		const ProceduralMesh s = makeUVSphere(1.3f, stacks, slices);
		const GltfModel m = makeProceduralModel(s);
		const GltfPrimitive& prim = onlyPrim(m);
		const size_t tris = sphereTriangleCount(stacks, slices);
		CHECK_MESSAGE(s.triangleCount() == tris,
			"上游闭式先对不上（源网格三角形数 " << s.triangleCount() << " ≠ " << tris << "）");
		CHECK(prim.triangleCount == static_cast<uint32_t>(tris));
		CHECK(prim.vertices.size() == 3u * tris);
		// 引擎的闭式契约（gltf_loader.cppm：triangleCount = vertices.size() / 3）
		CHECK(prim.vertices.size() == static_cast<size_t>(prim.triangleCount) * 3u);
	}
}

// ── 判据 ②：逐点等价（逐 float 位）─────────────────────────────────────────
TEST_CASE("pm ②：输出第 3t+k 个顶点逐 float 位等于源网格按索引取到的那个顶点") {
	for (const ProceduralMesh& src : {makeBox(0.5f, 1.0f, 2.0f), makeUVSphere(1.3f, 9u, 13u)}) {
		const GltfModel m = makeProceduralModel(src);
		const GltfPrimitive& prim = onlyPrim(m);
		REQUIRE(prim.vertices.size() == 3u * src.triangleCount());
		for (size_t t = 0; t < src.triangleCount(); ++t)
			for (uint32_t k = 0; k < 3u; ++k) {
				const size_t out = t * 3u + k;
				const uint32_t si = src.indices[out];
				INFO("tri=" << t << " k=" << k << " srcIdx=" << si);
				CHECK_MESSAGE(sameBits(prim.vertices[out].position, srcPos(src, si)),
					"position 不是逐位相同（重算过浮点，或索引映射错）");
				CHECK_MESSAGE(sameBits(prim.vertices[out].normal, srcNrm(src, si)),
					"normal 不是逐位相同");
				CHECK_MESSAGE(sameBits(prim.vertices[out].uv, srcUv(src, si)),
					"uv 不是逐位相同（重参数化了？）");
			}
	}
}

// ── 判据 ③：🔴 绕序仍然朝外（在转换产物上重跑上游判据 ①）────────────────────
TEST_CASE("pm ③：绕序在转换后仍然全部朝外（本文件最有价值的一条）") {
	for (const ProceduralMesh& src : {makeBox(0.5f, 1.0f, 2.0f), makeUVSphere(1.3f, 10u, 16u)}) {
		const GltfModel m = makeProceduralModel(src);
		const GltfPrimitive& prim = onlyPrim(m);
		REQUIRE(prim.vertices.size() >= 3u);  // 空集合上的遍历恒真 = 假绿
		// 两个形状都关于原点对称 ⟹ 参考中心 = 原点（与 test_procedural_geometry 同口径）
		const glm::vec3 center(0.0f);
		long bad = -1;
		for (size_t t = 0; t < prim.vertices.size() / 3u; ++t)
			if (windingSign(prim, t, center) <= 0.0) {
				bad = static_cast<long>(t);
				break;
			}
		CHECK_MESSAGE(bad < 0, "第 " << bad << " 个三角形在转换后不朝外（winding = "
									 << (bad >= 0 ? windingSign(prim, static_cast<size_t>(bad), center)
												  : 0.0)
									 << "）⟹ 光追开背面剔除后物体会消失");
	}
}

// ── 判据 ④：🔴 UV 手性仍然一致（在转换产物上重跑上游判据 ③）─────────────────
//
// 🔴 **两条半边，缺第二条整条判据就是摆设**（变异 M3「搬 uv 时把 u 取反」实测：只钉"同号"时
// 它**全绿**，因为把所有三角形的 u 一起镜像会让每个有向面积**同时**翻号 ⟹ 仍然同号，只有逐点
// 判据 ② 抓到了它）。"同号"是上游 `procedural_geometry` 判据 ③ 的原始口径（它防的是**局部翻号**
// = bistro 那种 82% 镜像的形态）；而"转换器把整套 UV 镜像了"是本刀特有的失效形态，必须另钉
// **绝对符号**。
//
// 绝对符号的期望值出处 = 两个生成器接口文档写明的 UV 排布，**手算**（不取被测码、不取实机读数）：
//   盒（`procedural_geometry_impl.cppm` 的面内四角 uv = (0,0)(1,0)(1,1)(0,1)，索引 0,1,2 / 0,2,3）
//     tri(v0,v1,v2)：s1=(1,0) s2=(1,1) ⟹ det = 1·1 − 1·0 = **+1**
//     tri(v0,v2,v3)：s1=(1,1) s2=(0,1) ⟹ det = 1·1 − 0·1 = **+1**
//   球（u = 1 − j/slices 随 j **下降**、v = i/stacks 随 i **上升**；极点 uv 收敛到 (0.5,0)/(0.5,1)）
//     北极带 (pole, r(j), r(j+1))：det = [ (0.5−j/S) − (0.5−(j+1)/S) ]·(1/T) = **+1/(S·T)**
//     中间带 (v0,v1,v2)：s1=(0,1/T) s2=(−1/S,1/T) ⟹ det = **+1/(S·T)**
//     中间带 (v0,v2,v3)：s1=(−1/S,1/T) s2=(−1/S,0) ⟹ det = **+1/(S·T)**
//     南极带 (r(j), poleS, r(j+1))：s1=(j/S−0.5, 1/T) s2=(−1/S, 0) ⟹ det = **+1/(S·T)**
//   ⟹ 两个生成器的**全部**三角形 UV 有向面积恒正 ⟹ `tangent.w` 恒 +1。
TEST_CASE("pm ④：UV 手性在转换后仍然全网格同号，且符号必须是闭式推导出的 +1（M3 的牙）") {
	for (const ProceduralMesh& src : {makeBox(1.0f, 1.0f, 1.0f), makeUVSphere(1.0f, 10u, 16u)}) {
		const GltfModel m = makeProceduralModel(src);
		const GltfPrimitive& prim = onlyPrim(m);
		const size_t tris = prim.vertices.size() / 3u;
		REQUIRE(tris > 0u);
		int ref = 0;
		size_t zeroArea = 0, wrongAbsSign = 0;
		for (size_t t = 0; t < tris; ++t) {
			const double a = uvArea(prim, t);
			INFO("tri " << t << " uvArea=" << a);
			if (std::abs(a) < 1e-12) {
				++zeroArea;
				continue;
			}
			const int sgn = a > 0.0 ? 1 : -1;
			if (ref == 0)
				ref = sgn;
			else
				CHECK_MESSAGE(sgn == ref, "第 " << t << " 个三角形 UV 手性与前面相反（uvArea=" << a
											  << "）⟹ 转换破坏了上游钉住的手性一致性");
			// 半边 B：绝对符号（上面手算的 +1）。全局镜像只有这条会红。
			if (sgn != 1)
				++wrongAbsSign;
			// tangent.w 是这份产物交给下游着色/光追的手性载体，它必须与**同一条**闭式符号一致。
			CHECK_MESSAGE(prim.vertices[t * 3u].tangent.w == static_cast<float>(sgn),
				"第 " << t << " 个三角形 uvArea 符号 = " << sgn << " 而 tangent.w = "
					  << prim.vertices[t * 3u].tangent.w << " ⟹ 手性载体与 UV 数据分家");
		}
		CHECK_MESSAGE(ref != 0, "全部三角形 UV 都退化了 ⟹ 本判据在空集合上恒真，uv 数据是坏的");
		CHECK_MESSAGE(wrongAbsSign == 0, wrongAbsSign << "/" << tris
														 << " 个三角形的 UV 手性不是闭式推导出的 +1 ⟹ 整套 UV 被镜像了");
		// ⚠ doctest 对三元 `const char*` 按地址打印（本仓已踩两次）⟹ 先落成 std::string
		const std::string handed = ref > 0 ? "+" : "−";
		MESSAGE("UV 退化三角形数 = " << zeroArea << " / " << tris << "，统一手性 = " << handed);
	}
}

// ── 判据 ⑤：包围球保守（两条半边各一条）────────────────────────────────────
TEST_CASE("pm ⑤：包围球装得下每个顶点，且不比闭式解析球大（盒 = sqrt(hx²+hy²+hz²)）") {
	const float hx = 0.5f, hy = 1.0f, hz = 2.0f;
	const GltfModel m = makeProceduralModel(makeBox(hx, hy, hz));
	const GltfPrimitive& prim = onlyPrim(m);
	REQUIRE(prim.vertices.size() >= 3u);
	// 半边 A（**装得下**）：逐顶点 distance <= radius（含等号）。变异 M4（半径 ×0.5）红在这。
	for (const auto& v : prim.vertices) {
		const double d = static_cast<double>(glm::length(v.position - prim.bounds.center));
		CHECK(d <= static_cast<double>(prim.bounds.radius) * (1.0 + 1e-6) + 1e-9);
	}
	// 半边 B（**不许更大**）：盒的闭式球是解析的——顶点集张成 [-hx,hx]×[-hy,hy]×[-hz,hz]
	// ⟹ 球心 (0,0,0)、半径 sqrt(hx²+hy²+hz²)。只钉"装得下"的话，把半径改成 1e9 也全绿。
	CHECK(static_cast<double>(prim.bounds.center.x) == doctest::Approx(0.0).epsilon(1e-9));
	CHECK(static_cast<double>(prim.bounds.center.y) == doctest::Approx(0.0).epsilon(1e-9));
	CHECK(static_cast<double>(prim.bounds.center.z) == doctest::Approx(0.0).epsilon(1e-9));
	const double closedRadius = std::sqrt(0.25 + 1.0 + 4.0);  // = sqrt(hx²+hy²+hz²)，手算
	CHECK(static_cast<double>(prim.bounds.radius) == doctest::Approx(closedRadius).epsilon(1e-6));
	// 模型级球 = 单 primitive 的球（nodeWorld 单位阵 ⟹ 局部球就是世界球）
	CHECK(sameBits(m.bounds.center, m.primitives[0].bounds.center));
	CHECK(sameBits(m.bounds.radius, m.primitives[0].bounds.radius));
}

// ── 判据 ⑥：确定性 ────────────────────────────────────────────────────────
TEST_CASE("pm ⑥：同参数两次调用逐字节相同（position/normal/uv/tangent 全字段拼字节）") {
	for (const ProceduralMesh& src : {makeBox(0.5f, 1.0f, 2.0f), makeUVSphere(1.0f, 11u, 23u)}) {
		const GltfModel a = makeProceduralModel(src);
		const GltfModel b = makeProceduralModel(src);
		CHECK(bytesOf(onlyPrim(a).vertices) == bytesOf(onlyPrim(b).vertices));
		CHECK(sameBits(a.bounds.radius, b.bounds.radius));
		CHECK(sameBits(a.bounds.center, b.bounds.center));
	}
}

// ── 判据 ⑦：🔴 手性判据自己的锚点（判据有分辨力）────────────────────────────
TEST_CASE("pm ⑦：手写镜像 UV 三角形必须得 w = −1，正手必须得 w = +1（锚点）") {
	// 正手 P：uv = ((0,0),(1,0),(0,1)) ⟹ s1=(1,0) s2=(0,1)，det = 1·1 − 0·0 = **+1** ⟹ +1
	const GltfModel mp = makeProceduralModel(handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}));
	const GltfPrimitive& pos = onlyPrim(mp);
	CHECK_MESSAGE(pos.vertices[0].tangent.w == 1.0f,
		"正手 UV 给了 w = " << pos.vertices[0].tangent.w << " ⟹ 手性判据是反的");
	// 反手 N：uv = ((0,0),(0,1),(1,0)) ⟹ s1=(0,1) s2=(1,0)，det = 0·0 − 1·1 = **−1** ⟹ −1
	const GltfModel mn = makeProceduralModel(handTriangle({0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 0.0f}));
	const GltfPrimitive& neg = onlyPrim(mn);
	CHECK_MESSAGE(neg.vertices[0].tangent.w == -1.0f,
		"镜像 UV 给了 w = " << neg.vertices[0].tangent.w
							  << " ⟹ 手性判据没有分辨力，「恒返回 +1」这类 bug 会静默通过");
	// 整三角形同值（loader fillTangents 同口径）。这条**不能**由上面两条推出：
	// 变异「只给 k=0 那个顶点写正确的 w」只有这条会红。
	for (uint32_t k = 0; k < 3u; ++k) {
		CHECK(pos.vertices[k].tangent.w == 1.0f);
		CHECK(neg.vertices[k].tangent.w == -1.0f);
	}
	// det == 0 走 +1（loader 现行语义：三点重合）。写成 `det <= 0` 的形态在这里红。
	const GltfModel md =
		makeProceduralModel(handTriangle({0.5f, 0.25f}, {0.5f, 0.25f}, {0.5f, 0.25f}));
	const GltfPrimitive& deg = onlyPrim(md);
	CHECK_MESSAGE(deg.vertices[0].tangent.w == 1.0f,
		"det == 0 被判成 -1 ⟹ 与 loader uvTriangleHandedness 的现行语义分家（算符形状被改过）");
}

// ── 判据 ⑧：公式对拍（随机 UV 三元组 vs 独立手算，Lcg 写死种子）─────────────
TEST_CASE("pm ⑧：随机 UV 三元组上 tangent.w 与独立手算的 det 符号逐条一致（Lcg 种子 20261027）") {
	// UV 取 0.25 格点（|值| ≤ 12）⟹ s1/s2 分量是 0.25 的倍数、乘积是 0.0625 的倍数且 |积| ≤ 576
	// ⟹ 全部落在 float32 的**精确**区间（576 / 0.0625 = 9216 ≪ 2²⁴）⟹ float det 与 double det
	// 逐位同号，对拍没有容差问题（口径同 test_meshlet_hand）。
	testing::Lcg rng(20261027u);  // = RGL::testing::Lcg（本文件整体在 namespace RGL 内）
	const auto grid = [&rng]() {
		return static_cast<float>(rng.uniformInt(-48, 48)) * 0.25f;
	};
	int negatives = 0, positives = 0, zeros = 0;
	for (int i = 0; i < 512; ++i) {
		const glm::vec2 a(grid(), grid()), b(grid(), grid());
		glm::vec2 c(grid(), grid());
		if (i % 7 == 0)  // 每第 7 条强制共线（c = 2b − a ⟹ det 恰 0），保证零行列式形态非空
			c = glm::vec2(2.0f * b.x - a.x, 2.0f * b.y - a.y);
		const GltfModel m = makeProceduralModel(handTriangle(a, b, c));
		const GltfPrimitive& prim = onlyPrim(m);
		const float w = prim.vertices[0].tangent.w;
		const int want = uvHandExpected(a, b, c);
		INFO("i=" << i << " uv=(" << a.x << "," << a.y << ")(" << b.x << "," << b.y << ")("
				 << c.x << "," << c.y << ") w=" << w << " want=" << want);
		CHECK(w == static_cast<float>(want));
		if (uvArea(prim, 0) == 0.0)
			++zeros;
		else if (want < 0)
			++negatives;
		else
			++positives;
	}
	// 三档形态都必须非空——否则"全对"可能只是样本全落在同一档（判据无分辨力）。
	CHECK(negatives > 0);
	CHECK(positives > 0);
	CHECK(zeros > 0);
	MESSAGE("随机对拍形态：正 " << positives << " / 负 " << negatives << " / 零 " << zeros);
}

// ── 判据 ⑨：切线本身（Frisvad 前提 + 与法向正交）───────────────────────────
TEST_CASE("pm ⑨：tangent.xyz 单位长且与法向正交；w 只准 ±1") {
	const GltfModel m = makeProceduralModel(makeUVSphere(2.0f, 12u, 17u));
	const GltfPrimitive& prim = onlyPrim(m);
	REQUIRE(prim.vertices.size() >= 3u);
	for (const auto& v : prim.vertices) {
		const glm::vec3 t3(v.tangent.x, v.tangent.y, v.tangent.z);
		// ⚠ 判据对象是 **xyz**，不是整条 vec4（vec4 的长 = sqrt(1 + w²) = sqrt 2，那是公式
		// 的一部分，不是 bug）。写错这一层会永远绿不到、也永远红不对。
		CHECK(glm::length(t3) == doctest::Approx(1.0).epsilon(1e-5));
		CHECK_MESSAGE(std::abs(glm::dot(t3, v.normal)) < 1e-5f,
			"切线与法向不正交 ⟹ Frisvad 的前提（|n|=1）没满足，或根本没走 Frisvad");
		CHECK(std::abs(std::abs(v.tangent.w) - 1.0f) < 1e-9f);
	}
}

// ── 判据 ⑩：其余字段（外观/纹理/留空）──────────────────────────────────────
TEST_CASE("pm ⑩：nodeWorld 单位阵 / hasUv / 四个贴图下标 -1 / bufferData+images 留空") {
	const GltfModel m = makeProceduralModel(makeBox(1.0f, 1.0f, 1.0f));
	const GltfPrimitive& prim = onlyPrim(m);
	CHECK(prim.nodeWorld == glm::mat4(1.0f));
	CHECK(prim.hasUv == true);
	CHECK(prim.baseColorTextureIndex == -1);
	CHECK(prim.normalTextureIndex == -1);
	CHECK(prim.metallicRoughnessTextureIndex == -1);
	CHECK(prim.emissiveTextureIndex == -1);
	CHECK(prim.materialIndex == -1);
	CHECK(prim.style.has_value() == false);
	// 模型路的上传函数不读这两样（uploadModelMeshes 只读 primitives[].vertices；纹理侧
	// texture_pool::uploadImageSlot 与 model_importer::resolveMaterialTexture 都在
	// imageIndex < 0 处先返回回落纹理，不索引 images）⟹ 留空是安全的。
	// 这条钉住"确实留空"这个决定本身（哪天有人往里塞东西 = 显式决定）。
	CHECK(m.bufferData.empty());
	CHECK(m.images.empty());
}

// ── 判据 ⑪：退化/畸形输入的出口（guard 的正反两半）─────────────────────────
TEST_CASE("pm ⑪：畸形输入返回空模型（不越界读、不抛），合法输入必须非空（反向半边）") {
	// 反向半边先钉：guard 不是"恒返回空"。
	CHECK(!makeProceduralModel(makeBox(1.0f, 1.0f, 1.0f)).primitives.empty());

	// ⚠ 参数取 std::string 而不是 const char*：doctest 对 `const char*` 按**地址**打印
	//（本仓已踩两次，test_procedural_geometry 的判据 ③ 就地记着这条）。首版这里打出来的是
	// `0x555ca3ecaeec 没有被挡住`，失败信息等于没有——而失败信息读不出来 = 判据红也没人知道红在哪个输入。
	auto expectEmpty = [](const ProceduralMesh& bad, std::string what) {
		const GltfModel m = makeProceduralModel(bad);
		CHECK_MESSAGE(m.primitives.empty(), what << " 没有被挡住（primitives.size() = "
												 << m.primitives.size() << "）⟹ 会越界读或建 0 字节 buffer");
		CHECK(m.bufferData.empty());
		CHECK(m.images.empty());
	};
	expectEmpty(ProceduralMesh{}, "空网格（procedural_geometry 对退化输入的产物）");
	{
		ProceduralMesh bad = handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f});
		bad.normals = {0.0f, 0.0f, 1.0f};  // 只有 1 个法向
		expectEmpty(bad, "normals 长度 ≠ positions 长度");
	}
	{
		ProceduralMesh bad = handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f});
		bad.uvs = {0.0f, 0.0f, 1.0f, 0.0f};  // 少一枚 uv
		expectEmpty(bad, "uvs 长度 ≠ 顶点数 × 2");
	}
	{
		ProceduralMesh bad = handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f});
		bad.indices.push_back(0u);  // 索引数不是 3 的倍数 ⟹ 尾部残三角形
		expectEmpty(bad, "索引数不是 3 的倍数");
	}
	{
		ProceduralMesh bad = handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f});
		bad.indices[2] = 3u;  // 顶点数是 3，索引 3 越界
		expectEmpty(bad, "索引 ≥ 顶点数");
	}
	{
		ProceduralMesh bad = handTriangle({0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f});
		bad.positions.push_back(0.0f);  // positions 长度不是 3 的倍数
		expectEmpty(bad, "positions 长度不是 3 的倍数");
	}
}

TEST_SUITE_END();

}  // namespace RGL
