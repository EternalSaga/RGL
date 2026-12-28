module;
/**
 * test_procedural_geometry —— 程序化几何生成器的闭式判据（**纯 CPU，零设备**，`just test` 就跑）
 *
 * ## 被测对象与它存在的理由
 *
 * `kdx/procedural_geometry.cppm`。RTGI 的验证场景要用程序化几何（`docs/rtgi_plan.md` §9.5：真实
 * 资产 bistro 有四条光追前置没解，第一批 GI 判据只在程序化场景上写得出来）。本文件钉的就是
 * "程序化"三个字相对于扫描资产的**全部优势**：四条性质可以闭式判定，而它们在 bistro 上要么
 * 判不了、要么已经坏了。
 *
 * ## 四条判据各自对应一条资产侧障碍
 *
 *   ① **绕序朝外** ⟶ 光追开背面剔除后物体不会消失；几何法向与着色法向同半球
 *   ② **全局索引** ⟶ BLAS 可直吃，不需要 remap（bistro 的 L0 是每簇 8bit 局部索引，直接喂
 *      会"不报错、不出声、全场景位置错乱"）
 *   ③ **UV 手性一致** ⟶ 命中着色只需一套切线空间约定（bistro 实测 82% 三角形是镜像的）
 *   ④ **网格是内接多面体且封闭** ⟶ 命中距离有**解析**参照（不必先有一个可信的 GI 实现才能
 *      判"光线打对了没有"），且射线穿网格的交点数成对 ⟹ **不漏光**。bistro 两条都给不了：
 *      扫描资产没有解析形状可对拍，镂空 MASK 材质更是直接的不封闭（→ §9.4）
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
 * ## 判据 ④ 的变异红线声明（E 系列，全部**实测**；每条还原后重跑基线全绿）
 *
 *   E1 解析式漏掉 `b` 的平方（**上轮真犯的错**）  → 🔴 红（④a 闭式锚点，`2.2` 那条先红）
 *   E2 球顶点外推 0.2%（外切而非内接）            → 🔴 红（法向判据 + ④b + ④c）
 *   E3 接缝位置不按 `j % slices` 取模             → 🔴 红（④d 逐位比较）
 *   E4 射线取样退回 y=0 对称面                    → 🟡 **前侧/球内两条护栏没抓住（绿）**；
 *                                                    加上交点奇偶后 E4′ → 🔴 红（`paired`）
 *   E5 纬度除数写死（细分没生效）                 → 🔴 红（严格下降那条）
 *   E6 allHits 漏一枚三角形（按下标挑）           → 🟡 **绿——那枚三角形不在任何采样射线上**，
 *                                                    不是没牙；换成按几何位置在顶盖开洞的 E6′
 *                                                    → 🔴 红（`paired`，而误差判据全程绿）
 *
 * 🔴 **E1 是本轮最该有牙的一条，因为它复现的是我自己真的犯过的错**。判据的期望值（解析式）写错
 * 时，没有任何东西会编译失败、没有任何东西会喊"公式不对"——它只会给出一条单调、收敛、量级合理
 * 的曲线。上轮正是这条错式让读数变成"网格比球面更早被打中"（与几何定理相反）且"误差随细分增大
 * 并收敛到非零常数"（那个常数其实是 `max_b[√(r²−b²) − √(r²−b)]`，与细分无关，所以极像系统性
 * 偏移）。⟹ 教训：**期望值必须自带闭式锚点**（④a 用 3-4-5 直角三角形：b=0.6 → t=2.2、b=0.8 →
 * t=2.4，都是精确值；错式分别偏 +0.1675 / +0.1528）。没有锚点的期望值不是判据，是信念。
 *
 * 🔴 **两条负结果如实记**（写成"已覆盖"就是撒谎）：
 *   - **E4 绿** ⟹ 「命中必须前侧」与「命中点必须在闭球内」这两条护栏**未被证明有牙**：float32
 *     下退化取样没有真的丢命中，护栏没机会出声。对退化取样的真实防线是①取样选在一般位置（这是
 *     设计选择，不是被检查的性质）＋②交点奇偶（E4′/E6′ 证明会红）。两条护栏保留，但当"换精度
 *     或换取样时才可能出声"看待，**别当防线读**。
 *   - **E6 绿** ⟹ 变异没被打到 ≠ 判据无效，**先查变异是否落在采样集合上**。这条与 D5 的
 *     "BUILD FAILED 不是判据红"是同一类读数误读的两个方向。
 *
 * ⚠ **E5 刻意不动循环边界**：改边界会改变顶点数，而索引仍按 `slices+1` 算 ⟹ 测试里越界读，
 *   拿到的是崩溃而不是判据红。改纬度除数则顶点数不变、顶点仍在球面上（内接不破坏），
 *   只有"加密没生效"这一件事会红——变异要打在**想打的那个性**上，否则读数没有意义。
 *
 * ## 判据 ④ 的两条根因（上一轮把它当悬案撤了；本轮定性完毕）
 *
 * 见 `git:docs/rtgi批1_加速结构装配.md` §4d（现象、四级读数表、以及为什么当时停手是对的）。一句话：
 * **几何从头到尾都是对的**，错的是期望值（E1）与一次没重建的运行（改了源码却跑旧产物）。
 * 停手而不是把 `≥` 改成 `≤` 迁就读数，才让这两条有机会被找出来。
 *
 * 🔴 **本文件最强的阳性锚点不是上面这些**，是「判据本身有分辨力」那条：同一个绕序检查喂给
 * 一份内联的、已知**朝内**的立方体索引（内建 cube 当年的真实几何，8 角 ±0.5 / 36 索引，
 * 实测 `dot(cross(B−A,C−A),重心) ≡ −0.5`）必须判为朝内。一个"全绿"的绕序检查如果连已知的
 * 坏样本都不红，它就是恒真的。坏样本内联在测试里 = 不依赖任何已删除的生产模块。
 */
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <array>    // 阳性锚点的内联立方体夹具
#include <bit>      // std::bit_cast（接缝逐位比较，不经 BMI 传递，GMF 自带）
#include <cmath>
#include <cstdint>
#include <algorithm>  // std::max
#include <string>
#include <vector>

export module test_procedural_geometry;

import kdxstd;
import procedural_geometry;

namespace Knodax {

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

// ── 判据 ④：网格化的球是**内接多面体**（解析球作独立第二实现）────────────────
//
// 定理：UV 球的全部顶点满足 |p| = r，球是凸集 ⟹ 每枚三角形（顶点的凸组合）落在**闭球内**
// ⟹ 多面体 ⊂ 球。于是从球外沿任意方向进来的射线，**必先碰球面、后碰网格**：
//
//     t_mesh ≥ t_analytic，  t_analytic = z₀ − √(r² − b²)   （b = 撞击参数 = 射线到球心的距离）
//
// 期望值的出处是**解析球**，与网格实现完全无关 ⟹ 真正的独立第二实现。
//
// 🔴 **本判据的第一版是红的，而红的是判据自己**（→ git:docs/rtgi批1_加速结构装配.md §4d）。两条
// 根因，都不是几何问题，且都已被下面某条防线钉住：
//   ① 解析式误写成 `√(r² − b)`（漏了 b 的平方）。它比正确值**偏大**，于是读数变成
//      "t_mesh < t_analytic" 且"误差随细分增大并收敛到一个非零常数"——那个常数正是
//      max_b [√(r²−b²) − √(r²−b)]，与细分无关，所以看起来像"系统性偏移"，非常像真现象。
//      ⟹ 防线 = 下面的 `analyticNearT` **自带闭式锚点**（3-4-5 直角三角形：b=0.6 → t=2.2，
//         b=0.8 → t=2.4，都是精确值）。错式给的是 2.3675 / 2.5528，当场红。
//   ② 改对之后**没有重建就运行**，跑的还是错式的旧产物 ⟹ 读数与源码对不上，而源码看起来是对的。
//      ⟹ 防线无机器判据，只有纪律：**改了判据源码，先确认构建产物比源码新**再看读数。
//      （本仓变异工装早已因此强制"进场先重建"，同一类错第二次发生。）
//
// ⚠ **取样必须在一般位置**。第一版射线全取 y = 0，而那正好是顶点列所在的平面：射线贴着
// 三角形边走、且穿过北极的**针状扇形**（六枚三角形共享极点，射线离极点 0.037）。此时严格
// 不等式的边界情况决定成败——实测近侧命中被 `u < 0` 拒掉、返回**远侧**交点，而远侧交点
// t = 3 + √(r²−b²) 是个**看起来很正常**的数（16×24 时报出误差 +1.959，恰好等于远侧深度）。
// ⟹ 原本指望两条护栏兜住：命中必须**前侧**（`dot(n, d) < 0`）、命中点必须在**闭球内**（|p| ≤ r）。
//
// 🔴 **但变异 E4（把取样改回 y=0 对称面）实测是绿的**——float32 下顶点位置与 float64 探针差
// ~1e-7，边界情况落到了"内侧"，近侧命中没丢，两条护栏都没机会出声。⟹ 诚实的结论是：
// **那两条护栏未被证明有牙**，本文件对退化取样的真实防线是①取样本身选在一般位置（设计选择，
// 不是被检查的性质）＋②`allHits` 的**交点奇偶**（闭曲面 ⟹ 偶数；有洞或丢命中 ⟹ 奇数，
// 且这条由变异 E6 证明会红）。两条护栏保留，但按"换精度/换取样时才可能出声"看待，别当防线读。
namespace {

/**
 * 解析球的**近侧**命中距离（本判据唯一的期望值来源）。
 *
 * 射线 (x,y,z) = (o.x, o.y, z₀) + t·(0,0,−1) 到原点球：o.x² + o.y² + (z₀ − t)² = r²。
 * 取近侧根 ⟹ t = z₀ − √(r² − b²)，b² = o.x² + o.y²。
 *
 * 🔴 `b` **必须平方**。漏掉平方不会编译失败、不会让判据变红（除非有锚点），而读数会变成一个
 * 单调、收敛、看起来完全合理的曲线——这是本文件存在过的那次误判的直接成因，故把公式与锚点
 * 写进同一个函数的注释里。
 */
double analyticNearT(double radius, double impact, double z0) {
	const double inside = radius * radius - impact * impact;
	return z0 - std::sqrt(std::max(inside, 0.0));
}

/** CPU 侧 Möller–Trumbore 打整个网格：最近命中的 t 与几何法向（无命中 → hit=false）。 */
struct CpuRayHit {
	bool hit = false;
	double t = 0.0;
	glm::vec3 normal{};
};

CpuRayHit traceMesh(const ProceduralMesh& m, const glm::vec3& o, const glm::vec3& d) {
	CpuRayHit best;
	best.t = 1e300;
	for (size_t tri = 0; tri < m.triangleCount(); ++tri) {
		const glm::vec3 a = pos(m, m.indices[3u * tri]);
		const glm::vec3 b = pos(m, m.indices[3u * tri + 1u]);
		const glm::vec3 c = pos(m, m.indices[3u * tri + 2u]);
		const glm::vec3 e1 = b - a;
		const glm::vec3 e2 = c - a;
		const glm::vec3 pv = glm::cross(d, e2);
		const double det = glm::dot(e1, pv);
		if (std::abs(det) < 1e-12)
			continue;
		const double inv = 1.0 / det;
		const glm::vec3 tv = o - a;
		const double u = glm::dot(tv, pv) * inv;
		if (u < 0.0 || u > 1.0)
			continue;
		const glm::vec3 qv = glm::cross(tv, e1);
		const double v = glm::dot(d, qv) * inv;
		if (v < 0.0 || u + v > 1.0)
			continue;
		const double t = glm::dot(e2, qv) * inv;
		if (t <= 0.0 || t >= best.t)
			continue;
		best.hit = true;
		best.t = t;
		// 几何法向由**绕序**决定 ⟹ 绕序反了这里就反（判据 ① 在求交路径上的二次确认）
		best.normal = glm::normalize(glm::cross(e1, e2));
	}
	if (!best.hit)
		best.t = 0.0;
	return best;
}

/**
 * 与 `traceMesh` 同一套求交，但返回**全部**交点的 t（升序）。
 *
 * 存在的理由只有一个：闭曲面被任意射线穿过的交点数必为**偶数**（进一次、出一次）。
 * "近侧命中被丢掉、只剩远侧"这种失败会让它变成**奇数**，而误差读数看上去完全正常
 * （实测 16×24 打 b=0.2 报过误差 +1.959，那正是远侧深度 3+√(r²−b²) 减去解析近侧值）。
 * ⟹ 这是唯一一条能区分"网格有洞/命中丢了"与"网格化误差大"的判据，也是 GI 侧最硬的前提：
 * 有洞的网格直接漏光，而漏光在画质上表现为几条亮线，很容易被当成噪声放掉。
 *
 * ⚠ 退化配置（射线正好打在共享边/顶点上）在这里**不**破坏奇偶：那种情况下入射的若干枚三角形
 * 会被**成对**计入。真正让它变奇的是"该命中的没命中"。
 */
std::vector<double> allHits(const ProceduralMesh& m, const glm::vec3& o, const glm::vec3& d) {
	std::vector<double> out;
	for (size_t tri = 0; tri < m.triangleCount(); ++tri) {
		const glm::vec3 a = pos(m, m.indices[3u * tri]);
		const glm::vec3 b = pos(m, m.indices[3u * tri + 1u]);
		const glm::vec3 c = pos(m, m.indices[3u * tri + 2u]);
		const glm::vec3 e1 = b - a;
		const glm::vec3 e2 = c - a;
		const glm::vec3 pv = glm::cross(d, e2);
		const double det = glm::dot(e1, pv);
		if (std::abs(det) < 1e-12)
			continue;
		const double inv = 1.0 / det;
		const glm::vec3 tv = o - a;
		const double u = glm::dot(tv, pv) * inv;
		if (u < 0.0 || u > 1.0)
			continue;
		const glm::vec3 qv = glm::cross(tv, e1);
		const double v = glm::dot(d, qv) * inv;
		if (v < 0.0 || u + v > 1.0)
			continue;
		const double t = glm::dot(e2, qv) * inv;
		if (t > 0.0)
			out.push_back(t);
	}
	std::sort(out.begin(), out.end());
	return out;
}

/** 逐 float 位比较（接缝焊接判据用：要的是**逐位相同**，不是"差 1e-7 也算重合"）。 */
bool bitwiseEqual(const ProceduralMesh& m, uint32_t i, uint32_t j) {
	for (uint32_t k = 0; k < 3u; ++k)
		if (std::bit_cast<uint32_t>(m.positions[3u * i + k]) != std::bit_cast<uint32_t>(m.positions[3u * j + k]))
			return false;
	return true;
}

}  // namespace

TEST_CASE("pg ④a：解析式自检锚点（3-4-5 直角三角形，闭式精确）——期望值写错必须当场红") {
	// 这三条不是"测生成器"，是**测判据自己的期望值**。上轮误判的全部原因就在这条缺席：
	// 解析式漏了 b 的平方，而它给出的曲线单调、收敛、看着比正确值还像"系统性偏差"。
	// 3-4-5：b/r = 0.6 → √(1−0.36) = 0.8；b/r = 0.8 → 0.6。都是精确值。
	CHECK(analyticNearT(1.0, 0.0, 3.0) == doctest::Approx(2.0).epsilon(1e-12));
	CHECK(analyticNearT(1.0, 0.6, 3.0) == doctest::Approx(2.2).epsilon(1e-12));
	CHECK(analyticNearT(1.0, 0.8, 3.0) == doctest::Approx(2.4).epsilon(1e-12));
	// 半径与起点也要进公式（防"把 r 或 z₀ 当常数 1 / 3 写死"）
	CHECK(analyticNearT(2.0, 0.0, 5.0) == doctest::Approx(3.0).epsilon(1e-12));
	CHECK(analyticNearT(1.5, 0.9, 4.0) == doctest::Approx(4.0 - 1.2).epsilon(1e-12));
	// 错式（漏平方）在这五条上分别偏 +0.1675 / +0.1528 / +0.382 / +0.127，绝无侥幸
}

TEST_CASE("pg ④b：内接的**定义**——顶点在球面上、三角形重心严格在球内") {
	// 🔴 这条是判据 ④c 的**前提**，而第一版根本没写它：只钉了 |p| = r（顶点在球面上），
	// 没钉重心。"内接"这件事在没被量过之前，和"我以为它是内接的"没有区别。
	for (const auto [stacks, slices] : std::vector<std::pair<uint32_t, uint32_t>>{
			 {4u, 6u}, {8u, 12u}, {16u, 24u}, {32u, 48u}}) {
		INFO("stacks=" << stacks << " slices=" << slices);
		const float r = 1.0f;
		const ProceduralMesh m = makeUVSphere(r, stacks, slices);
		double maxVert = 0.0, maxCent = 0.0;
		for (size_t i = 0; i < m.vertexCount(); ++i)
			maxVert = std::max(maxVert, static_cast<double>(glm::length(pos(m, static_cast<uint32_t>(i)))));
		for (size_t t = 0; t < m.triangleCount(); ++t) {
			const glm::vec3 cen = (pos(m, m.indices[3u * t]) + pos(m, m.indices[3u * t + 1u])
								   + pos(m, m.indices[3u * t + 2u]))
				/ 3.0f;
			maxCent = std::max(maxCent, static_cast<double>(glm::length(cen)));
		}
		// 顶点在球面上（float 精度内）
		CHECK_MESSAGE(maxVert <= r * 1.000001, "max|vertex| = " << maxVert << " > r ⟹ 有顶点跑到球外");
		// 重心**严格**在球内（弦的中点不可能碰到球面，除非三角形退化成点）
		CHECK_MESSAGE(maxCent < r, "max|centroid| = " << maxCent << " ≥ r ⟹ 多面体不是内接的，"
												  << "判据 ④c 的方向就不成立");
		MESSAGE("max|vertex| = " << maxVert << "，max|centroid| = " << maxCent
				<< "（随细分趋近 r，趋近速度即网格化误差本身）");
	}
}

TEST_CASE("pg ④c：射线打网格**晚于**打解析球（内接的定理级后果），误差随细分二阶收缩") {
	const double r = 1.0;
	const double z0 = 3.0;
	// 🔴 一般位置：ψ 不取 φ 网格的倍数、b 不取 0（极点）与 r（掠射）。理由见文件头——
	// 对称面上的射线会把"近侧命中丢失、返回远侧"这种坏事伪装成一个正常读数。
	const double psi = 0.371;
	const std::vector<double> impacts{0.13, 0.31, 0.52, 0.71, 0.86};

	struct Level {
		uint32_t stacks;
		uint32_t slices;
	};
	const std::vector<Level> ladder{{4u, 6u}, {8u, 12u}, {16u, 24u}, {32u, 48u}, {64u, 96u}};

	double first = 0.0, last = 0.0, prev = -1.0;
	for (size_t li = 0; li < ladder.size(); ++li) {
		const Level& lv = ladder[li];
		const ProceduralMesh m = makeUVSphere(static_cast<float>(r), lv.stacks, lv.slices);
		double worst = 0.0;
		size_t hits = 0;
		for (const double b : impacts) {
			INFO("stacks=" << lv.stacks << " slices=" << lv.slices << " b=" << b);
			const glm::vec3 o(static_cast<float>(b * std::cos(psi)), static_cast<float>(b * std::sin(psi)),
				static_cast<float>(z0));
			const glm::vec3 d(0.0f, 0.0f, -1.0f);
			const CpuRayHit h = traceMesh(m, o, d);
			// 护栏 1：必须命中（丢了命中不是"跳过"，是红——静默跳过 = 假绿）
			REQUIRE_MESSAGE(h.hit, "射线完全没打中 ⟹ 网格有洞或求交是坏的");
			++hits;
			// 护栏 1′（**最硬的一条**）：闭曲面 ⟹ 交点数非零且为偶数。有洞、或近侧命中被丢，
			// 都会让它变奇/变零，而误差读数对此毫无反应（见 allHits 的注释）。
			const std::vector<double> xs = allHits(m, o, d);
			// ⚠ doctest 对 `xs.size() % 2 == 0` 直接 static_assert「Expression Too Complex」
			// ⟹ 复合表达式必须先落成具名 bool，判据本身不变。
			const bool paired = !xs.empty() && xs.size() % 2 == 0;
			CHECK_MESSAGE(paired, "射线与网格有 " << xs.size() << " 个交点 ⟹ 网格不封闭（进出不配对），"
											  << "光追里直接漏光；近侧命中丢失也走这条");
			const bool isNearest = !xs.empty() && h.t <= xs.front() + 1e-9;
			CHECK_MESSAGE(isNearest, "traceMesh 返回的不是**最近**交点 ⟹ 近侧命中被丢了");
			// 护栏 2：必须是**前侧**命中。近侧丢失时返回的是远侧交点，而那个数看起来很正常。
			CHECK_MESSAGE(glm::dot(h.normal, d) < 0.0,
				"命中的是**远侧**（dot(n,d) ≥ 0）⟹ 近侧命中被丢了，本条 t 不可信");
			// 护栏 3：命中点在**闭球内**（三角形是弦 ⟹ 不可能在球外）。这条直接判"内接"本身。
			const glm::vec3 pHit = o + static_cast<float>(h.t) * d;
			CHECK_MESSAGE(glm::length(pHit) <= r * 1.000001,
				"命中点半径 " << glm::length(pHit) << " > r ⟹ 网格伸出球外，内接不成立");
			// 主判据：内接 ⟹ 晚打中。**不是**近似判据，是带符号的定理。
			const double tAnalytic = analyticNearT(r, b, z0);
			CHECK_MESSAGE(h.t >= tAnalytic - 1e-6, "t_mesh=" << h.t << " < 解析 t=" << tAnalytic
														  << " ⟹ 网格被打中得比球面还早，内接被推翻");
			worst = std::max(worst, h.t - tAnalytic);
		}
		CHECK_MESSAGE(hits == impacts.size(), "只有 " << hits << "/" << impacts.size() << " 条射线命中");

		if (li == 0) {
			first = worst;
		}
		else {
			// 加密必须**严格**降低误差（排掉"细分参数没生效"）
			CHECK_MESSAGE(worst < prev, lv.stacks << "×" << lv.slices << " 的误差 " << worst
												<< " 没比上一级 " << prev << " 小");
			// 二阶收敛的**可判别**形式：4 次折半（h → h/16）后，二阶应降 ~256 倍、一阶只降 16 倍。
			// 阈值取 50 倍 ⟹ 一阶红、二阶绿且留 5 倍余量（实测降 ~500 倍）。
			if (li + 1 == ladder.size()) {
				last = worst;
				CHECK_MESSAGE(first / last > 50.0,
					"从 " << ladder.front().stacks << " 到 " << lv.stacks << " 误差只降了 "
						  << first / last << " 倍 ⟹ 不是二阶收敛（一阶只有 16 倍）");
			}
		}
		MESSAGE(lv.stacks << "×" << lv.slices << " 最差误差 = " << worst
				<< "，误差×stacks² = " << worst * lv.stacks * lv.stacks);
		prev = worst;
	}
}

TEST_CASE("pg ④d：接缝两侧顶点**逐位相同**（否则光追里是一条裂缝）") {
	// 复制接缝顶点是为了让 UV 单调（判据 ③），但**位置**必须与 j=0 那枚完全一致。
	// 若按 φ = 2π 重算，float 的 sin(2π) ≈ −8.7e-8 ≠ 0 ⟹ 两侧差 1e-7：光栅看不出来，
	// 而光追里射线打在缝上会两侧都不命中 ⟹ GI 沿接缝漏光。判据要的是**逐位**，不是近似。
	for (const auto [stacks, slices] : std::vector<std::pair<uint32_t, uint32_t>>{
			 {4u, 6u}, {8u, 12u}, {16u, 24u}, {32u, 48u}}) {
		INFO("stacks=" << stacks << " slices=" << slices);
		const ProceduralMesh m = makeUVSphere(1.0f, stacks, slices);
		const uint32_t ringVerts = slices + 1u;
		size_t welded = 0;
		for (uint32_t i = 1; i < stacks; ++i) {
			const uint32_t firstIdx = 1u + (i - 1u) * ringVerts;
			const uint32_t lastIdx = firstIdx + slices;
			CHECK_MESSAGE(bitwiseEqual(m, firstIdx, lastIdx),
				"第 " << i << " 圈接缝两侧顶点不逐位相同（" << m.positions[3u * firstIdx] << " vs "
					  << m.positions[3u * lastIdx] << "）⟹ 光追裂缝");
			// 而 UV **必须**不同（相同就退回"回绕"，判据 ③ 会红）
			CHECK(m.uvs[2u * firstIdx] != m.uvs[2u * lastIdx]);
			++welded;
		}
		CHECK(welded == stacks - 1u);
	}
}

// ── 🔴 阳性锚点：判据本身有分辨力 ─────────────────────────────────────────────
namespace {

// 内建 cube 当年的真实几何（8 角 ±0.5 / 36 索引），**朝内**是其特征。这是测试自己的夹具，
// 不是生产数据——内建 cube 子系统已删除，判据的分辨力锚点不能跟着消失。
constexpr std::array<std::array<float, 3>, 8> kInwardCubePositions{{
	{{-0.5f, -0.5f, -0.5f}}, {{0.5f, -0.5f, -0.5f}}, {{0.5f, 0.5f, -0.5f}},
	{{-0.5f, 0.5f, -0.5f}}, {{-0.5f, -0.5f, 0.5f}}, {{0.5f, -0.5f, 0.5f}},
	{{0.5f, 0.5f, 0.5f}},   {{-0.5f, 0.5f, 0.5f}}}};

constexpr std::array<uint32_t, 36> kInwardCubeIndices{{
	0, 1, 2, 2, 3, 0,  // 前
	1, 5, 6, 6, 2, 1,  // 右
	5, 4, 7, 7, 6, 5,  // 后
	4, 0, 3, 3, 7, 4,  // 左
	3, 2, 6, 6, 7, 3,  // 顶
	4, 5, 1, 1, 0, 4   // 底
}};

}  // namespace

TEST_CASE("pg 阳性锚点：同一个绕序检查必须把已知朝内的立方体夹具判为**朝内**（否则检查是恒真的）") {
	// 实测 `dot(cross(B−A, C−A), 三角形重心) ≡ −0.5`，即叉积指向立方体中心（朝内）。
	// ⟹ 它是本文件判据 ① 的**天然坏样本**：如果 `firstInwardTriangle` 在这份夹具上也返回 -1
	//（"全部朝外"），那它对程序化几何的"全绿"就毫无意义。
	ProceduralMesh c;
	for (const auto& v : kInwardCubePositions) {
		c.positions.insert(c.positions.end(), {v[0], v[1], v[2]});
		c.normals.insert(c.normals.end(), {0.0f, 0.0f, 1.0f});
		c.uvs.insert(c.uvs.end(), {0.0f, 0.0f});
	}
	c.indices = std::vector<uint32_t>(kInwardCubeIndices.begin(), kInwardCubeIndices.end());
	REQUIRE(c.triangleCount() == 12u);

	const long firstOutward = firstInwardTriangle(c, glm::vec3(0.0f));
	CHECK_MESSAGE(firstOutward == 0,
		"绕序检查在朝内夹具上返回 " << firstOutward
			  << " ⟹ 判据 ① 没有分辨力，程序化几何那条「全部朝外」是假的");
	// 逐三角形都朝内（不是"大部分"）——夹具字面量若被改成朝外，本条会红。
	for (size_t t = 0; t < c.triangleCount(); ++t)
		CHECK_MESSAGE(windingSign(c, t, glm::vec3(0.0f)) < 0.0,
			"夹具第 " << t << " 个三角形现在朝外了 —— 阳性锚点失效，判据 ① 的「全绿」不再可信");
}

TEST_SUITE_END();

}  // namespace Knodax
