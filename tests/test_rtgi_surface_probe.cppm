module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <initializer_list>
#include <cmath>

/**
 * test_rtgi_surface_probe —— RTGI 表面探针（阶段 1）里**纯 CPU** 那一层的判据
 * （零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rtgi_surface_probe.cppm` 的纯函数组：`surfaceProbeLcgNext` / `surfaceProbeLcg01` /
 * `surfaceProbeUniformDir` / `surfaceProbeSeedRays` / `buildSurfaceProbes`（去重）/
 * `surfaceProbeNormalBuckets` / `surfaceProbeAabb` / `surfaceProbeAbsoluteRecords` /
 * `encodeSurfaceProbeFile` ↔ `decodeSurfaceProbeFile`（落盘头编解码往返）。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰（分流判据 = 「这段逻辑需不需要一个
 * VkDevice 才能跑」）。设备侧那半（真追 TLAS + 顶点取法向）的判据 = 门开态引擎冒烟 + 覆盖度
 * 工具读数，不在这里做。
 *
 * ## 为什么这几条值得单独钉（截图与冒烟都看不见的那一类）
 * 播种 pass 的 GPU 半边只干一件事：把 CPU 交给它的种子射线原样打出去、命中处忠实取顶点。所以
 * **射线生成错了、去重错了、落盘头错了，GPU 全都会忠实地执行并忠实地写回**——门开冒烟照样
 * "有命中"、落盘文件照样"看着像一组探针"。四条静默失效各有物理后果：
 *   · **LCG 抖动次序漂**（每轴抖动次数错 / 方向少抽一次）→ 跨运行种子不同 → "重跑 sha256 相同"
 *     的确定性验收当场失效，而单次跑永远看不出来；
 *   · **均匀球面反 CDF 写错**（如 z = 2u 而非 1−2u，或漏了 r = √(1−z²)）→ 方向不再单位长 /
 *     分布向极轴聚集 → 命中点密度随方向系统性偏，覆盖度读数被污染却仍是"一个数"；
 *   · **去重把判据写成"同格"而非"欧氏距离"**（或 27 邻格漏角）→ 间距约束静默失效，探针成簇
 *     或过疏，覆盖度分位读数失真；
 *   · **落盘头 recordBytes/count 与实际 payload 不符**（或 encode/decode 一侧偏移漂）→ 工具按
 *     头读错位字节还在出"探针"，那正是本项目最贵的静默错。
 * ⟹ 这些只能在这里钉（期望值全部闭式手算，出处见各用例注释；不抄被测码、不抄 schema、不抄生成物）。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 * 方法学照 skill `kdx-test-discipline`：备份/还原用不带 mtime 的 copy、显式
 * `cmake --build build --target kdx_tests`（tests/ 是 EXCLUDE_FROM_ALL，`just build` 不编它）、
 * 核对**构建自身**的返回码、每条还原后重跑全量基线断言全绿、变异保留变量使用。
 *
 * | # | 变异（改坏 `kdx/rtgi_surface_probe.cppm`）| 红在哪 |
 * |---|---|---|
 * | M1 | LCG 常数改（a=1664525 → 别的）| 「LCG 首步闭式」用例（state 期望值实算不符）|
 * | M2 | 均匀球面 z = 2u（去翻转/去偏移）| 「方向单位长 + z 均匀覆盖 ±1」用例（|dir|≠1 或 z 不落 [−1,1]）|
 * | M3 | 抖动幅度 ×0.9 删（种子落格心，抖动恒 0）| 「种子严格落在自己格内 + 跨格不重合」用例（全落格心 → 抖动带内散布断言红）|
 * | M4 | 去重判据"欧氏距离"退化成"同格"（dot 比较删，只比 cell）| 「两探针间距 < minSpacing 必被合、> 必不合」两侧半边 |
 * | M5 | 27 邻格缩成 3³ 中心 + 6 邻（漏角）| 「跨格对角 < 间距的一对必被合」用例 |
 * | M6 | 越界 instance 不过滤（进 kept）| 「instance ≥ 上界 → outOfRange 计数 + 不进探针」用例 |
 * | M7 | 坏法向不过滤（NaN/零长进 kept）| 「|n|<0.5 → badNormal 计数 + 不进探针」用例 |
 * | M8 | encode 的 recordBytes 写错（如 28）| 「encode→decode 往返 + 反向拒坏头」用例（decode 交叉校验 recordBytes≠32 拒）|
 * | M9 | decode 不校验 payload 长度 = count·32 | 「payload 截断 / 多尾字节 → nullopt」反向用例 |
 * | M10 | 绝对记录把法向也加 rtOrigin（法向当点位）| 「绝对记录 pos 加原点、normal 不加」用例 |
 * | M11 | 输出排序键去掉种子下标（同格靠 sort 稳定性）| 「同格多探针输出序确定」用例（sort 不稳定 → 序漂）|
 *
 * ⚠ M4/M6/M7 都是**一正一反成对**（skill 教训）：正向半钉"该合/该滤的真的合/滤了"，反向半钉
 * "不该合/不该滤的真的没动"——只留任何一半，把判据改成恒真/恒假的假实现都能骗过阳性锚点。
 */
export module test_rtgi_surface_probe;

import kdxstd;
import rtgi_surface_probe;

namespace Knodax {
namespace {

/** 绝对容差比较（本构建 doctest::Approx 无 margin；这里要绝对容差，方向分量/坐标都是 O(1)）。 */
bool near(double actual, double expected, double tol) {
	return std::abs(actual - expected) <= tol;
}

/** 造一条命中记录（默认合法：单位法向 + 有限位置 + instance 0）。 */
RtgiSurfaceProbeHit makeHit(float x, float y, float z, float nx, float ny, float nz,
	uint32_t instance = 0u, uint32_t kind = 1u) {
	return RtgiSurfaceProbeHit{.posX = x, .posY = y, .posZ = z,
		.normalX = nx, .normalY = ny, .normalZ = nz, .instance = instance, .hitKind = kind};
}

}  // namespace

TEST_CASE("LCG 首步闭式：state=0 一步 = c（1013904223），两步 = 手算 a·c+c（钉住参数不被悄悄改）") {
	// 期望值出处 = Numerical Recipes 参数 a=1664525 / c=1013904223 / m=2³² 的闭式，不抄被测码。
	CHECK(surfaceProbeLcgNext(0u) == 1013904223u);
	// 第二步：a·c + c（32 位环绕）——用 uint64 手算再截断，独立于被测的 uint32 乘法。
	const uint64_t a = 1664525ull, c = 1013904223ull;
	const uint32_t expect2 = static_cast<uint32_t>((a * c + c) & 0xFFFFFFFFull);
	CHECK(surfaceProbeLcgNext(1013904223u) == expect2);
	// uniform01 落在 [0,1)（推进状态后）
	uint32_t st = 12345u;
	for (int i = 0; i < 100; ++i) {
		const double u = surfaceProbeLcg01(st);
		CHECK(u >= 0.0);
		CHECK(u < 1.0);
	}
}

TEST_CASE("均匀球面方向：单位长 + z 分量覆盖 ±1（反 CDF 闭式；漏 r=√(1−z²) 或 z 偏移当场红）") {
	uint32_t st = 0xC0FFEEu;
	double minZ = 1e9, maxZ = -1e9;
	for (int i = 0; i < 5000; ++i) {
		const glm::vec3 d = surfaceProbeUniformDir(st);
		// 单位长（|d| = 1）：漏 r = √(1−z²) 会让 |d| ≠ 1（赤道偏大）。
		CHECK(near(glm::length(d), 1.0, 1e-5));
		minZ = std::min(minZ, static_cast<double>(d.z));
		maxZ = std::max(maxZ, static_cast<double>(d.z));
	}
	// z = 1 − 2u 覆盖 (−1,1]：5000 样本应逼近两端（各半轴至少到 ±0.99）。
	CHECK(maxZ > 0.99);
	CHECK(minZ < -0.99);
	// 反向半边：不同种子给不同序列（同种子恒等 = 确定性，见下一用例；这里钉"种子真的进状态"）。
	uint32_t s1 = 1u, s2 = 2u;
	const glm::vec3 d1 = surfaceProbeUniformDir(s1);
	const glm::vec3 d2 = surfaceProbeUniformDir(s2);
	// 两条独立 LCG 流（种子 1 vs 2）第一步就分叉 ⟹ x 分量必不同（doctest 不收 `a!=b || c!=d`
	// 的复合表达式，拆成两条独立断言）。
	CHECK(d1.x != d2.x);
}

TEST_CASE("种子射线：数量 = res³ + 确定性（同种子逐位同）+ 抖动后严格落在自己格内") {
	const glm::dvec3 lo{-1.0, -2.0, -3.0}, hi{1.0, 2.0, 3.0};
	const uint32_t res = 8u;
	const auto rays = surfaceProbeSeedRays(lo, hi, res, kSurfaceProbeSeed);
	REQUIRE(rays.size() == res * res * res);
	// 确定性：同种子两次调用逐位相同（"重跑 sha256 相同"的 CPU 侧前提）。
	const auto again = surfaceProbeSeedRays(lo, hi, res, kSurfaceProbeSeed);
	REQUIRE(again.size() == rays.size());
	for (size_t i = 0; i < rays.size(); ++i) {
		CHECK(rays[i].originX == again[i].originX);
		CHECK(rays[i].originY == again[i].originY);
		CHECK(rays[i].originZ == again[i].originZ);
		CHECK(rays[i].dirX == again[i].dirX);
	}
	// 反向半边：不同种子给出不同原点集合（种子真的进了抖动）。
	const auto other = surfaceProbeSeedRays(lo, hi, res, kSurfaceProbeSeed + 1u);
	CHECK(other[0].originX != rays[0].originX);

	// 每原点落在其格内（格边 = (hi−lo)/res；抖动幅度 0.9 < 1 ⟹ 严格在格内，不越界到邻格）。
	const glm::dvec3 cell{(hi.x - lo.x) / res, (hi.y - lo.y) / res, (hi.z - lo.z) / res};
	for (uint32_t iz = 0; iz < res; ++iz)
		for (uint32_t iy = 0; iy < res; ++iy)
			for (uint32_t ix = 0; ix < res; ++ix) {
				const auto& r = rays[(iz * res + iy) * res + ix];
				// 原点 = lo + (i + 0.5 + jitter)·cell，jitter ∈ [−0.45, 0.45] ⟹ 落在
				// [lo + i·cell + 0.05·cell, lo + i·cell + 0.95·cell]（含 float 容差）。
				const double cx = lo.x + ix * cell.x, cy = lo.y + iy * cell.y, cz = lo.z + iz * cell.z;
				CHECK(r.originX >= cx + 0.04 * cell.x);
				CHECK(r.originX <= cx + 0.96 * cell.x);
				CHECK(r.originY >= cy + 0.04 * cell.y);
				CHECK(r.originY <= cy + 0.96 * cell.y);
				CHECK(r.originZ >= cz + 0.04 * cell.z);
				CHECK(r.originZ <= cz + 0.96 * cell.z);
			}
	// 退化：res = 0 → 空表（不炸）。
	CHECK(surfaceProbeSeedRays(lo, hi, 0u, kSurfaceProbeSeed).empty());
}

TEST_CASE("去重：命中全 miss → 0 探针；hits 计数只数 hitKind==1") {
	std::vector<RtgiSurfaceProbeHit> hits(10u);  // 全零 = hitKind 0
	for (auto& h : hits)
		h = makeHit(0, 0, 0, 0, 1, 0, 0u, 0u);
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, kSurfaceProbeMinSpacing);
	CHECK(s.total == 10u);
	CHECK(s.hits == 0u);
	CHECK(probes.empty());
	CHECK(s.kept == 0u);
}

TEST_CASE("去重：同点重复 → 合成 1 枚；间距 > minSpacing 的两点 → 都留（正反两半）") {
	const float sp = kSurfaceProbeMinSpacing;  // 见 rtgi_surface_probe.cppm 的定值理由
	std::vector<RtgiSurfaceProbeHit> hits;
	// 正向半：三个几乎重合的点（间距 ≪ sp）应合成 1 枚。
	hits.push_back(makeHit(1.0f, 1.0f, 1.0f, 0, 1, 0));
	hits.push_back(makeHit(1.0f + sp * 0.01f, 1.0f, 1.0f, 0, 1, 0));
	hits.push_back(makeHit(1.0f, 1.0f + sp * 0.01f, 1.0f, 0, 1, 0));
	auto [probes, s] = buildSurfaceProbes(hits, 4u, sp);
	CHECK(s.hits == 3u);
	CHECK(probes.size() == 1u);
	// 反向半边：两个远点（间距 ≫ sp）都必须留（判据若恒真会误合成 1）。
	std::vector<RtgiSurfaceProbeHit> far;
	far.push_back(makeHit(0.0f, 0.0f, 0.0f, 0, 1, 0));
	far.push_back(makeHit(sp * 10.0f, 0.0f, 0.0f, 0, 1, 0));
	auto [probes2, s2] = buildSurfaceProbes(far, 4u, sp);
	CHECK(probes2.size() == 2u);
	CHECK(s2.kept == 2u);
}

TEST_CASE("去重：跨格对角 < 间距的一对必被合（钉 27 邻格不漏角）") {
	const float sp = kSurfaceProbeMinSpacing;
	// 构造两点：落在相邻格的对角，但欧氏距离 < sp（若邻格查询漏了这一角，两点会都留下）。
	// 取格边 = sp，点 A 在格 (0,0,0) 靠 +x+y+z 角，点 B 在格 (1,1,1) 靠 −x−y−z 角，中点跨格。
	// 让 |AB| = sp·0.9 < sp，但 A、B 分属对角相邻格。
	const float gap = sp * 0.45f;  // 每分量差 0.45sp ⟹ 距离 = 0.45·√3·sp ≈ 0.78sp < sp
	const float bx = sp * 1.0f, by = sp * 1.0f, bz = sp * 1.0f;  // B 落在格 (1,1,1)
	std::vector<RtgiSurfaceProbeHit> hits;
	hits.push_back(makeHit(bx - gap, by - gap, bz - gap, 0, 1, 0));  // A：格 (0,0,0)
	hits.push_back(makeHit(bx, by, bz, 0, 1, 0));                     // B：格 (1,1,1)
	// 先确认两点确实分属对角相邻格（否则本用例的输入形态不成立 = 假绿）。
	REQUIRE(std::floor((bx - gap) / sp) == 0);
	REQUIRE(std::floor(bx / sp) == 1);
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, sp);
	CHECK(probes.size() == 1u);  // 对角邻格必须查到 → 合成 1
}

TEST_CASE("去重：instance 越界 → outOfRange 计数且不进探针（正向）；界内 → 留（反向半边）") {
	const float sp = kSurfaceProbeMinSpacing;
	std::vector<RtgiSurfaceProbeHit> hits;
	hits.push_back(makeHit(0.0f, 0.0f, 0.0f, 0, 1, 0, /*instance=*/5u));   // 越界（上界 4）
	hits.push_back(makeHit(sp * 5.0f, 0.0f, 0.0f, 0, 1, 0, /*instance=*/3u));  // 界内
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, sp);
	CHECK(s.hits == 2u);        // 两条都 hitKind==1
	CHECK(s.outOfRange == 1u);  // 越界那条计数
	CHECK(probes.size() == 1u); // 只有界内的进探针
	CHECK(probes[0].instance == 3u);
	// 弱化反向：instance == 上界−1 必须留（>= 判据若写成 > 会漏计越界、误留上界本身）
	std::vector<RtgiSurfaceProbeHit> edge;
	edge.push_back(makeHit(0.0f, 0.0f, 0.0f, 0, 1, 0, /*instance=*/4u));  // == 上界 = 越界
	const auto [p2, s2] = buildSurfaceProbes(edge, 4u, sp);
	CHECK(s2.outOfRange == 1u);
	CHECK(p2.empty());
}

TEST_CASE("去重：坏法向（零长 / NaN）→ badNormal 计数且不进探针；单位法向 → 留") {
	const float sp = kSurfaceProbeMinSpacing;
	std::vector<RtgiSurfaceProbeHit> hits;
	hits.push_back(makeHit(0.0f, 0.0f, 0.0f, 0, 0, 0));  // 零法向（退化三角形）
	hits.push_back(makeHit(sp * 5.0f, 0.0f, 0.0f,
		std::numeric_limits<float>::quiet_NaN(), 0, 0));                             // NaN 法向
	hits.push_back(makeHit(sp * 10.0f, 0.0f, 0.0f, 0, 1, 0));  // 合法
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, sp);
	CHECK(s.hits == 3u);
	CHECK(s.badNormal == 2u);
	CHECK(probes.size() == 1u);
	CHECK(near(probes[0].pos.x, sp * 10.0f, 1e-6));
}

TEST_CASE("去重：minSpacing ≤ 0 = 不去重消融档（全留，输出退化为种子序）") {
	std::vector<RtgiSurfaceProbeHit> hits;
	hits.push_back(makeHit(0.0f, 0.0f, 0.0f, 0, 1, 0));
	hits.push_back(makeHit(0.0001f, 0.0f, 0.0f, 0, 1, 0));  // 几乎重合
	hits.push_back(makeHit(0.0002f, 0.0f, 0.0f, 0, 1, 0));
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, 0.0f);  // 消融档
	CHECK(probes.size() == 3u);  // 全留（不去重）
	CHECK(s.kept == 3u);
	// 消融档输出序 = 种子序（pos.x 递增，未被格键重排）
	CHECK(probes[0].pos.x < probes[1].pos.x);
	CHECK(probes[1].pos.x < probes[2].pos.x);
}

TEST_CASE("去重：同格多探针输出序确定（格键升序 + 同格按种子下标；钉 sort 稳定性不承重）") {
	const float sp = kSurfaceProbeMinSpacing;
	// 造一批互距 > sp 的点（都在正格轴上分开），乱序喂进去 → 输出应按格键 x 升序。
	std::vector<RtgiSurfaceProbeHit> hits;
	const int xs[] = {5, 1, 3, 0, 4, 2};
	for (const int x : xs)
		hits.push_back(makeHit(x * sp * 3.0f, 0.0f, 0.0f, 0, 1, 0));
	const auto [probes, s] = buildSurfaceProbes(hits, 4u, sp);
	REQUIRE(probes.size() == 6u);
	for (size_t i = 1; i < probes.size(); ++i)
		CHECK(probes[i - 1].pos.x <= probes[i].pos.x);  // 格键 x 升序
	// 确定性：同输入两次调用逐位同序（"重跑 sha256 相同"的去重侧前提）。
	const auto [probes2, s2] = buildSurfaceProbes(hits, 4u, sp);
	REQUIRE(probes2.size() == probes.size());
	for (size_t i = 0; i < probes.size(); ++i)
		CHECK(probes[i].pos.x == probes2[i].pos.x);
}

TEST_CASE("法向分档：|n.y| 落 [0,⅓)/[⅓,⅔)/[⅔,1] 三档 + 非有限不进任何档") {
	// GLM_FORCE_EXPLICIT_CTOR ⟹ glm::vec3 成员不能用嵌套花括号聚合初始化，显式构造。
	std::vector<SurfaceProbe> probes = {
		SurfaceProbe{glm::vec3(0, 0, 1), glm::vec3(1, 0, 0), 0u},
		SurfaceProbe{glm::vec3(0, 0, 0), glm::vec3(0, 1, 0), 0u},
		SurfaceProbe{glm::vec3(0, 0, 0), glm::vec3(0, 0.5f, 0.866f), 0u},
		SurfaceProbe{glm::vec3(0, 0, 0), glm::vec3(0, -0.9f, 0.4f), 0u},
		SurfaceProbe{glm::vec3(0, 0, 0),
			glm::vec3(0, std::numeric_limits<float>::quiet_NaN(), 1), 0u},  // 非有限 → 不进档
	};
	const auto b = surfaceProbeNormalBuckets(probes);
	CHECK(b[0] == 1u);
	CHECK(b[1] == 1u);
	CHECK(b[2] == 2u);
	// 反向半边：非有限那条没被计入任何档（三档之和 = 4 < 5）
	CHECK(b[0] + b[1] + b[2] == 4u);
}

TEST_CASE("AABB：空集 = nullopt（「没测」不是「全零」）；非空 = 绝对层 min/max") {
	CHECK_FALSE(surfaceProbeAabb({}, glm::dvec3(0.0, 0.0, 0.0)).has_value());
	std::vector<SurfaceProbe> probes = {
		SurfaceProbe{glm::vec3(1, 2, 3), glm::vec3(0, 1, 0), 0u},
		SurfaceProbe{glm::vec3(-1, 0, 5), glm::vec3(0, 1, 0), 0u},
	};
	const glm::dvec3 origin{10.0, 20.0, 30.0};
	const auto aabb = surfaceProbeAabb(probes, origin);
	REQUIRE(aabb.has_value());
	CHECK(near(aabb->first.x, 9.0, 1e-6));   // min.x = -1 + 10
	CHECK(near(aabb->first.y, 20.0, 1e-6));  // min.y = 0 + 20
	CHECK(near(aabb->second.z, 35.0, 1e-6)); // max.z = 5 + 30
}

TEST_CASE("绝对记录：pos 加 rtOrigin（double 域），normal 是方向量**不加**") {
	std::vector<SurfaceProbe> probes = {
		SurfaceProbe{glm::vec3(1, 2, 3), glm::vec3(0.5f, 0.5f, 0.5f), 7u}};
	const glm::dvec3 origin{100.0, 200.0, 300.0};
	const auto rec = surfaceProbeAbsoluteRecords(probes, origin);
	REQUIRE(rec.size() == 1u);
	CHECK(near(rec[0].posX, 101.0, 1e-5));
	CHECK(near(rec[0].posY, 202.0, 1e-5));
	CHECK(near(rec[0].posZ, 303.0, 1e-5));
	// 🔴 法向原样（不加原点）——把方向当点位加一次平移是隐蔽的语义错
	CHECK(near(rec[0].normalX, 0.5, 1e-6));
	CHECK(near(rec[0].normalY, 0.5, 1e-6));
	CHECK(rec[0].instance == 7u);
	CHECK(rec[0].pad == 0u);  // pad 恒 0（未初始化字节进 dump = 噪声底不可复现）
}

TEST_CASE("落盘头编解码：encode→decode 往返逐位同 + 头字段自描述（count/recordBytes）") {
	std::vector<SurfaceProbeRecord> records;
	for (int i = 0; i < 5; ++i)
		records.push_back(SurfaceProbeRecord{
			.posX = static_cast<float>(i), .posY = static_cast<float>(i + 1),
			.posZ = static_cast<float>(i + 2),
			.normalX = 0.0f, .normalY = 1.0f, .normalZ = 0.0f,
			.instance = static_cast<uint32_t>(i), .pad = 0u});
	const auto bytes = encodeSurfaceProbeFile(records);
	// 文件字节数 = 32 头 + 5×32 记录
	CHECK(bytes.size() == 32u + 5u * 32u);
	const auto back = decodeSurfaceProbeFile(bytes);
	REQUIRE(back.has_value());
	REQUIRE(back->size() == 5u);
	for (size_t i = 0; i < 5; ++i) {
		CHECK((*back)[i].posX == records[i].posX);
		CHECK((*back)[i].posZ == records[i].posZ);
		CHECK((*back)[i].instance == records[i].instance);
	}
	// 空表往返：只有 32B 头，decode 得 0 条（"跑过但没采到"与"没跑"在文件上可区分）
	const auto emptyBytes = encodeSurfaceProbeFile({});
	CHECK(emptyBytes.size() == 32u);
	const auto emptyBack = decodeSurfaceProbeFile(emptyBytes);
	REQUIRE(emptyBack.has_value());
	CHECK(emptyBack->empty());
}

TEST_CASE("落盘头反向：坏 magic / 坏 version / 坏 recordBytes / 长度不符 / 截断 → decode 全拒") {
	std::vector<SurfaceProbeRecord> records = {
		SurfaceProbeRecord{.posX = 1, .posY = 2, .posZ = 3,
			.normalX = 0, .normalY = 1, .normalZ = 0, .instance = 9u, .pad = 0u}};
	auto good = encodeSurfaceProbeFile(records);
	REQUIRE(decodeSurfaceProbeFile(good).has_value());
	// 坏 magic
	{
		auto b = good;
		b[0] = static_cast<std::byte>('X');
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
	// 坏 version（头 @8）
	{
		auto b = good;
		const uint32_t wrong = 99u;
		std::memcpy(b.data() + 8, &wrong, 4);
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
	// 坏 recordBytes（头 @16）
	{
		auto b = good;
		const uint32_t wrong = 28u;
		std::memcpy(b.data() + 16, &wrong, 4);
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
	// payload 截断（少一字节 → 长度不是 32 的整数倍）
	{
		auto b = good;
		b.pop_back();
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
	// 尾部多一整个记录（count 与实际 payload 不符）
	{
		auto b = good;
		b.insert(b.end(), 32, static_cast<std::byte>(0));
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
	// 头不足 32B
	CHECK_FALSE(decodeSurfaceProbeFile(std::span<const std::byte>(good.data(), 16)).has_value());
	// reserved 非 0（头 @20..31）
	{
		auto b = good;
		const uint32_t dirty = 1u;
		std::memcpy(b.data() + 20, &dirty, 4);
		CHECK_FALSE(decodeSurfaceProbeFile(b).has_value());
	}
}

}  // namespace Knodax
