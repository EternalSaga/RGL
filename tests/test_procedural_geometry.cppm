module;
/**
 * test_procedural_geometry —— 程序化几何生成器的闭式判据（**纯 CPU，零设备**，`just test` 就跑）
 *
 * ## 被测对象与它存在的理由
 *
 * `rgl/procedural_geometry.cppm`。RTGI 的验证场景要用程序化几何（`docs/rtgi_plan.md` §9.5：真实
 * 资产 bistro 有四条光追前置没解，第一批 GI 判据只在程序化场景上写得出来）。本文件钉的就是
 * "程序化"三个字相对于扫描资产的**全部优势**：三条性质可以闭式判定，而它们在 bistro 上要么
 * 判不了、要么已经坏了。
 *
 * ## 三条判据各自对应一条资产侧障碍
 *
 *   ① **绕序朝外** ⟶ 光追开背面剔除后物体不会消失；几何法向与着色法向同半球
 *   ② **全局索引** ⟶ BLAS 可直吃，不需要 remap（bistro 的 L0 是每簇 8bit 局部索引，直接喂
 *      会"不报错、不出声、全场景位置错乱"）
 *   ③ **UV 手性一致** ⟶ 命中着色只需一套切线空间约定（bistro 实测 82% 三角形是镜像的）
 *
 * ## 变异红线声明（六条，全部**实测**；每条还原后重跑基线断言全绿）
 *
 *   D1 盒的 s=−1 面不对调参数轴（3 个面绕序翻向）  → 🔴 红（判据 ①，`bad < 0` 先红）
 *   D2 球南极带改用与北极带相同的顺序              → 🔴 红（判据 ①，21 断言）
 *   D3 索引退化成簇内局部下标（bistro L0 的形态）  → 🔴 红（判据 ①+②，19 断言）
 *   D4 接缝改回取模回绕                            → 🔴 红（判据 ③，18 断言）
 *   D5 中间带只发一个三角形                        → 🔴 红（数量闭式，4 断言）
 *   D6 南极点下标差一                              → 🔴 红（6 断言）
 *
 * ⚠ **D5 的第一版变异又踩了本仓踩过两次的那个坑**：直接把第二支三角形删掉 ⟹ `v3` 变成未使用
 *   变量 ⟹ 拿到的是 `-Werror=unused-variable` 的 **BUILD FAILED**，而不是判据红。"编译失败"与
 *   "判据红"必须分开读——记成"测试无效"就放过了一个本该有牙的判据。改成先 `(void)v3;` 保留使用
 *   才拿到真读数。
 *
 * ⚠ **D4 是本轮最有价值的一条**：它复现的是**我自己生成器里的真 bug**，不是假想的错。第一版
 *   生成器用 `slices` 个顶点 + `j % slices` 回绕，实测 10×16 的球 288 个三角形里 **18 个 UV
 *   手性相反**（接缝列 + 两极带各一）。修法 = 每圈重复一份顶点（`slices + 1`）让 u 单调，
 *   顶点数闭式随之变成 `2 + (stacks−1)×(slices+1)`。
 *   ⟹ 判据 ③ 不是摆设：它在没有任何人要求的情况下，把生成器写错的地方拦下来了。
 *
 * 🔴 **判据 ③ 钉的是「手性不翻号」，不是「没有接缝」**。球面参数化到 UV 方块必然有接缝
 *   （UV 不连续是固有代价，去掉它要换参数化）；会坏命中着色的是**翻号**——两种约定混在一份网格
 *   里，而 bistro 的 82% 镜像正是这一类（→ `docs/rtgi_plan.md` §9.3）。
 *
 * 🔴 **本文件最强的阳性锚点不是上面这些**，是「判据本身有分辨力」那条：同一个绕序检查喂给
 * `rgl/cube.cppm` 的**真实**索引必须判为**朝内**（其文件头自述实测 `dot(cross(B−A,C−A),重心) ≡
 * −0.5`）。一个"全绿"的绕序检查如果连已知的坏样本都不红，它就是恒真的。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

export module test_procedural_geometry;

import rlstd;
import procedural_geometry;
import cube;  // 阳性锚点用它的真实索引（已知朝内）

namespace RGL {

namespace {

/** 取网格第 i 个顶点的位置 / UV。 */
glm::vec3 pos(const ProceduralMesh& m, uint32_t i) {
	return {m.positions[3u * i], m.positions[3u * i + 1u], m.positions[3u * i + 2u]};
}
glm::vec3 nrm(const ProceduralMesh& m, uint32_t i) {
	return {m.normals[3u * i], m.normals[3u * i + 1u], m.normals[3u * i + 2u]};
}
glm::vec2 uv(const ProceduralMesh& m, uint32_t i) {
	return {m.uvs[2u * i], m.uvs[2u * i + 1u]};
}

/**
 * 三角形绕序相对**参考中心**的朝向：`dot(cross(B−A, C−A), 重心 − 中心)`。
 *
 * > 0 ⟺ 叉积指向外侧 ⟺ 从外面看是逆时针（右手系，与 Vulkan 默认 `frontFace = eCounterClockwise`
 * 一致）。这就是本文件判据 ① 的全部数学——没有阈值、没有归一化、没有被测码里的任何常数。
 *
 * 参考中心取形状中心（盒与球都关于原点对称），退化输入下用原点。
 */
double windingSign(const ProceduralMesh& m, size_t tri, const glm::vec3& center) {
	const glm::vec3 a = pos(m, m.indices[3u * tri]);
	const glm::vec3 b = pos(m, m.indices[3u * tri + 1u]);
	const glm::vec3 c = pos(m, m.indices[3u * tri + 2u]);
	const glm::vec3 centroid = (a + b + c) / 3.0f;
	return glm::dot(glm::cross(b - a, c - a), centroid - center);
}

/** UV 三角形的有向面积（z 分量）：符号 = 该三角形 UV 映射的手性。 */
double uvArea(const ProceduralMesh& m, size_t tri) {
	const glm::vec2 u0 = uv(m, m.indices[3u * tri]);
	const glm::vec2 u1 = uv(m, m.indices[3u * tri + 1u]);
	const glm::vec2 u2 = uv(m, m.indices[3u * tri + 2u]);
	const glm::vec2 e1 = u1 - u0;
	const glm::vec2 e2 = u2 - u0;
	return static_cast<double>(e1.x) * e2.y - static_cast<double>(e1.y) * e2.x;
}

/** 三角形面积的两倍（退化检测用），与网格尺度无关地归一。 */
double triArea2(const ProceduralMesh& m, size_t tri) {
	const glm::vec3 a = pos(m, m.indices[3u * tri]);
	const glm::vec3 b = pos(m, m.indices[3u * tri + 1u]);
	const glm::vec3 c = pos(m, m.indices[3u * tri + 2u]);
	return static_cast<double>(glm::length(glm::cross(b - a, c - a)));
}

/** 把 float 数组拼成字符串做逐字节比较（确定性判据用；比逐元素 Approx 更强也更便宜）。 */
std::string bytesOf(const std::vector<float>& v) {
	std::string out;
	out.reserve(v.size() * sizeof(float));
	for (const float f : v) {
		const auto* p = reinterpret_cast<const char*>(&f);
		out.append(p, sizeof(float));
	}
	return out;
}

/**
 * 球面网格的闭式顶点数（**不抄被测码**：由拓扑定义直接推）。
 *
 * = 两极点各 1 + 中间 (stacks−1) 圈 × (slices+1)。那个 `+1` 是**接缝重复列**：球面参数化到 UV
 * 方块必然有接缝，重复一份顶点才能让 u 单调、从而全网格手性一致（判据 ③）。接缝的「UV 不连续」
 * 是固有的，本判据钉的是「手性不翻号」——两者别混，后者才是会坏命中着色的那个性。
 */
size_t sphereVertexCount(uint32_t stacks, uint32_t slices) {
	return 2u + static_cast<size_t>(stacks - 1u) * (slices + 1u);
}

/** 球面网格的闭式三角形数：两极带各 slices 个三角形，中间 (stacks−2) 带每带 slices×2。 */
size_t sphereTriangleCount(uint32_t stacks, uint32_t slices) {
	return 2u * slices + static_cast<size_t>(stacks - 2u) * slices * 2u;
}

/** 判据 ①：全部三角形朝外。返回第一个不朝外的三角形下标（无则 -1）。 */
long firstInwardTriangle(const ProceduralMesh& m, const glm::vec3& center) {
	for (size_t t = 0; t < m.triangleCount(); ++t)
		if (windingSign(m, t, center) <= 0.0)
			return static_cast<long>(t);
	return -1;
}

}  // namespace

TEST_SUITE_BEGIN("procedural_geometry");

TEST_CASE("pg ①：盒绕序全部朝外（闭式），且顶点/索引数与面数自洽") {
	const ProceduralMesh m = makeBox(0.5f, 1.0f, 2.0f);  // 故意三轴不等，防"立方体侥幸"
	REQUIRE(m.triangleCount() == 12u);
	REQUIRE(m.vertexCount() == 24u);  // 逐面独立顶点（硬边）
	const long bad = firstInwardTriangle(m, glm::vec3(0.0f));
	CHECK_MESSAGE(bad < 0, "第 " << bad << " 个三角形绕序朝内或退化，winding = "
				<< (bad >= 0 ? windingSign(m, static_cast<size_t>(bad), glm::vec3(0.0f)) : 0.0));
}

TEST_CASE("pg ①：球绕序全部朝外（多组 stacks/slices，含最小合法值）") {
	for (const auto [stacks, slices] : std::vector<std::pair<uint32_t, uint32_t>>{
			 {2u, 3u}, {3u, 4u}, {8u, 12u}, {16u, 32u}, {7u, 5u}}) {
		INFO("stacks=" << stacks << " slices=" << slices);
		const ProceduralMesh m = makeUVSphere(1.3f, stacks, slices);
		// 闭式数量（期望值出处 = 拓扑定义，不是被测码）
		CHECK(m.vertexCount() == sphereVertexCount(stacks, slices));
		CHECK(m.triangleCount() == sphereTriangleCount(stacks, slices));
		const long bad = firstInwardTriangle(m, glm::vec3(0.0f));
		CHECK_MESSAGE(bad < 0, "第 " << bad << " 个三角形不朝外，winding = "
					<< (bad >= 0 ? windingSign(m, static_cast<size_t>(bad), glm::vec3(0.0f)) : 0.0));
	}
}

TEST_CASE("pg ②：索引是全局下标且全部在界内（bistro L0 的那条死法）") {
	for (const ProceduralMesh& m : {makeBox(1.0f, 1.0f, 1.0f), makeUVSphere(1.0f, 9u, 13u)}) {
		REQUIRE(!m.indices.empty());
		uint32_t highest = 0;
		for (const uint32_t i : m.indices)
			highest = highest > i ? highest : i;
		CHECK_MESSAGE(highest < m.vertexCount(),
			"最大索引 " << highest << " ≥ 顶点数 " << m.vertexCount() << " ⟹ 越界读");
		// 全局索引的另一个必要条件：索引值域要**铺到**接近顶点数（簇内局部下标永远铺不到，
		// 因为每簇只有 ≤128 个）。这条与上一条合起来才排掉"局部下标恰好没越界"的假绿。
		CHECK_MESSAGE(highest + 1u >= m.vertexCount() - 2u,
			"索引值域最高只到 " << highest << "，而顶点数 " << m.vertexCount()
				  << " ⟹ 像是某种局部/分组下标，不是全局索引");
	}
}

TEST_CASE("pg ③：UV 手性逐三角形一致（bistro 实测 82% 镜像，这里必须 0%）") {
	for (const ProceduralMesh& m : {makeBox(1.0f, 1.0f, 1.0f), makeUVSphere(1.0f, 10u, 16u)}) {
		REQUIRE(m.triangleCount() > 0u);
		int ref = 0;
		size_t zeroArea = 0;
		for (size_t t = 0; t < m.triangleCount(); ++t) {
			const double a = uvArea(m, t);
			INFO("tri " << t << " uvArea=" << a);
			if (std::abs(a) < 1e-12) {
				++zeroArea;  // UV 退化（极点收敛成一点一类）单独计数，不算手性违例
				continue;
			}
			const int s = a > 0.0 ? 1 : -1;
			if (ref == 0)
				ref = s;
			else
				CHECK_MESSAGE(s == ref, "第 " << t << " 个三角形 UV 手性与前面相反（uvArea=" << a
							  << "）⟹ 命中着色要处理两套切线空间约定");
		}
		CHECK_MESSAGE(ref != 0, "全部三角形 UV 都退化了 ⟹ 本判据在空集合上恒真，UV 数据是坏的");
		// ⚠ 三元结果要 std::string：doctest 对 `const char*` 按**地址**打印（本仓已踩两次），
		// 写 `ref > 0 ? "+" : "−"` 只会打出一个 0x55…，读数等于没有。
		const std::string handed = ref > 0 ? "+" : "−";
		MESSAGE("UV 退化三角形数 = " << zeroArea << " / " << m.triangleCount()
				<< "，统一手性 = " << handed);
	}
}

TEST_CASE("pg 法向：球 = 单位化位置，盒 = 面轴；两者都单位长") {
	const ProceduralMesh s = makeUVSphere(2.5f, 12u, 17u);
	for (size_t i = 0; i < s.vertexCount(); ++i) {
		const glm::vec3 p = pos(s, static_cast<uint32_t>(i));
		const glm::vec3 n = nrm(s, static_cast<uint32_t>(i));
		CHECK_MESSAGE(glm::length(n) == doctest::Approx(1.0).epsilon(1e-4), "顶点 " << i << " 法向非单位长");
		CHECK_MESSAGE(glm::length(p - glm::normalize(p) * 2.5f) < 1e-4f, "顶点 " << i << " 不在球面上");
		CHECK_MESSAGE(glm::length(n - glm::normalize(p)) < 1e-5f,
			"顶点 " << i << " 法向 ≠ 单位化位置（球面的闭式性质）");
	}
	const ProceduralMesh b = makeBox(0.5f, 0.5f, 0.5f);
	for (size_t i = 0; i < b.vertexCount(); ++i) {
		const glm::vec3 n = nrm(b, static_cast<uint32_t>(i));
		CHECK(glm::length(n) == doctest::Approx(1.0).epsilon(1e-6));
		// 盒的顶点法向必须是某个坐标轴方向（硬边 ⟹ 不存在斜法向）
		const float sumAbs = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
		CHECK_MESSAGE(sumAbs == doctest::Approx(1.0).epsilon(1e-6),
			"顶点 " << i << " 法向不是轴对齐（|x|+|y|+|z| = " << sumAbs << "）");
	}
}

TEST_CASE("pg 无退化三角形（面积严格为正）") {
	for (const ProceduralMesh& m : {makeBox(1.0f, 1.0f, 1.0f), makeUVSphere(1.0f, 6u, 8u)}) {
		double smallest = 1e30;
		for (size_t t = 0; t < m.triangleCount(); ++t)
			smallest = std::min(smallest, triArea2(m, t));
		CHECK_MESSAGE(smallest > 1e-6, "最小三角形面积两倍 = " << smallest << " ⟹ 存在退化三角形");
	}
}

TEST_CASE("pg 退化输入返回空网格（不抛，让调用方能给出可归因消息）") {
	CHECK(makeBox(0.0f, 1.0f, 1.0f).indices.empty());
	CHECK(makeBox(-1.0f, 1.0f, 1.0f).indices.empty());
	CHECK(makeUVSphere(0.0f, 8u, 8u).indices.empty());
	CHECK(makeUVSphere(1.0f, 1u, 8u).indices.empty());  // stacks < 2
	CHECK(makeUVSphere(1.0f, 8u, 2u).indices.empty());  // slices < 3
}

TEST_CASE("pg 确定性：同参数两次调用逐字节相同（烘焙逐位基线的前提）") {
	const ProceduralMesh a = makeUVSphere(1.0f, 11u, 23u);
	const ProceduralMesh b = makeUVSphere(1.0f, 11u, 23u);
	CHECK(bytesOf(a.positions) == bytesOf(b.positions));
	CHECK(bytesOf(a.normals) == bytesOf(b.normals));
	CHECK(bytesOf(a.uvs) == bytesOf(b.uvs));
	CHECK(a.indices == b.indices);
}

// ── 🔴 阳性锚点：判据本身有分辨力 ─────────────────────────────────────────────
TEST_CASE("pg 阳性锚点：同一个绕序检查必须把内建 cube 判为**朝内**（否则检查是恒真的）") {
	// `rgl/cube.cppm` 的文件头自述实测：`dot(cross(B−A, C−A), 三角形重心) ≡ −0.5`，即叉积指向
	// 立方体中心（朝内）。本仓 `tests/test_cube_geometry.cppm` 钉住了这个事实，而光栅侧因为
	// opaque 段 `cullMode = eNone` 一直无害。
	//
	// ⟹ 它是本文件判据 ① 的**天然坏样本**：如果 `firstInwardTriangle` 在 cube 上也返回 -1
	//（"全部朝外"），那它对程序化几何的"全绿"就毫无意义。
	ProceduralMesh c;
	for (const auto& v : cubeVertices) {
		c.positions.insert(c.positions.end(), {v.position[0], v.position[1], v.position[2]});
		c.normals.insert(c.normals.end(), {0.0f, 0.0f, 1.0f});
		c.uvs.insert(c.uvs.end(), {0.0f, 0.0f});
	}
	c.indices = std::vector<uint32_t>(cubeIndices.begin(), cubeIndices.end());
	REQUIRE(c.triangleCount() == 12u);

	const long firstOutward = firstInwardTriangle(c, glm::vec3(0.0f));
	CHECK_MESSAGE(firstOutward == 0,
		"绕序检查在 cube（已知**朝内**）上返回 " << firstOutward
			  << " ⟹ 判据 ① 没有分辨力，程序化几何那条「全部朝外」是假的");
	// 逐三角形都朝内（不是"大部分"）—— 顺带把 cube 的朝向事实在这里再钉一遍，
	// 若哪天有人翻转了 cube 索引，本条会红并提醒：光栅基线要重立。
	for (size_t t = 0; t < c.triangleCount(); ++t)
		CHECK_MESSAGE(windingSign(c, t, glm::vec3(0.0f)) < 0.0,
			"cube 第 " << t << " 个三角形现在朝外了 —— cube.cppm 的绕序被改过，"
				  << "其文件头与 test_cube_geometry 的结论需同步，且光栅截图基线要重立");
}

TEST_SUITE_END();

}  // namespace RGL
