module;
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <bit>            // std::bit_cast（float 位型比较——"逐位照抄"的判据本体）
#include <cmath>
#include <cstring>        // std::memcmp（payload/整表逐字节对账）
#include <initializer_list>

/**
 * test_rtgi_surface_bake —— RTGI 表面探针（阶段 2）里**纯 CPU** 那一层的判据
 * （零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rtgi_surface_bake.cppm` 的纯函数组：`surfaceBakeRays`（探针集 → 烘焙射线）/
 * `encodeSurfaceProbeCellsFile` ↔ `decodeSurfaceProbeCellsFile`（落盘头编解码往返）+
 * `kSurfaceProbeCellsRecordBytes` 的闭式对账。
 * **不是** `TEST_SUITE("gpu")`：这几段一个 VkDevice 都不碰（分流判据 = 「这段逻辑需不需要一个
 * VkDevice 才能跑」）。设备侧那半（真追 TLAS + 分批 dispatch + 读回）的判据 = 门开态引擎冒烟 +
 * 工具侧 DC 分位读数，不在这里做。
 *
 * ## 为什么这几条值得单独钉（截图与冒烟都看不见的那一类）
 * 烘焙 pass 的 GPU 半边只干一件事：把 CPU 交给它的射线原样打出去、忠实累加 SH。所以
 * **原点错一个平移、方向集换一份、落盘头偏移错一格，GPU 全都会忠实地执行并忠实地写回**——
 * 门开冒烟照样"有命中"、cells 文件照样"看着像一组系数"。三条静默失效各有物理后果：
 *   · **原点被再减一次 rtOrigin / 经 double 中转收窄**（内存表本来就在 RT 原点空间！）→ 射线与
 *     几何差一个平移，命中率与 DC 读数照样"一个像样的数"，而表面项整个是别处的弹射；
 *   · **方向集次序错**（射线主序 / dir 用探针号）→ "同一批方向、两种探针位置"的 DC 分位对照
 *     前提静默失效，对照结论不再成立但没有任何一行会红；
 *   · **落盘头 cellFloats/count/raysPerProbe 与实际 payload 不符**（或 encode/decode 一侧偏移漂）
 *     → 工具按头读错位字节还在出"系数"，那正是本项目最贵的静默错。
 * ⟹ 这些只能在这里钉（期望值全部闭式手算或位型对账，出处见各用例注释；不抄被测码、不抄生成物）。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 * 方法学照 skill `kdx-test-discipline`：备份/还原用不带 mtime 的 copy、显式
 * `cmake --build build --target kdx_tests`（tests/ 是 EXCLUDE_FROM_ALL，`just build` 不编它）、
 * 核对**构建自身**的返回码、每条还原后重跑全量基线断言全绿、变异保留变量使用。
 *
 * | # | 变异（改坏 `kdx/rtgi_surface_bake.cppm`）| 红在哪 |
 * |---|---|---|
 * | M1 | `surfaceBakeRays` 原点取 `normal`（两个 vec3 接串）| 「原点逐位 = pos」用例（bit_cast 位型不符）|
 * | M2 | 原点加/减一个常量偏移（模拟"再减一次 rtOrigin"）| 同上（正负位置都红；-0.0 也被 bit_cast 抓）|
 * | M3 | 射线改射线主序（`i·probes+pr`）| 「rays[pr·R+i].origin == probes[pr].pos」逐条对账（probes≥2、R≥2）|
 * | M4 | dir 用 `gridGoldenRay(pr)`（探针号/射线号串）| 「dir == gridGoldenRay(i) 逐位」用例 |
 * | M5 | 总数 off-by（漏 ×probes 或 ×(R+1)）| `rays.size()` 断言 |
 * | M6 | encode 的 cellFloats 写错（如 9）| 头字段闭式对账（@16 ≠ 27）+ 往返 decode 交叉校验拒 |
 * | M7 | decode 不校验 payload 长度 = count·108 | 「截断 / 多尾字节 → nullopt」反向用例 |
 * | M8 | raysPerProbe 不写头 / decode 不读出 | 往返 `back->raysPerProbe == 1024` 断言 |
 * | M9 | encode payload 落点偏移漂（如 24）| 往返 payload 逐字节 memcmp + 文件长断言 |
 * | M10 | decode 不校验 reserved 全 0 | 「reserved 非 0 → nullopt」反向用例 |
 *
 * ⚠ M1/M2 的锚点是**位型**（bit_cast）不是数值相等：±0.0 数值相等而位型不同，"逐位照抄"这条
 * 契约只有位型判据才钉得住（skill：断言要能区分"没触发"与"坏掉了"）。M3/M4 成对钉「序/映射」
 * ——聚合量（总数、方向集）对换序失明，只有逐条对账红（对账伙伴模块教训，2026-10-12）。
 */
export module test_rtgi_surface_bake;

import kdxstd;
import rtgi_surface_bake;
import rtgi_surface_probe;  // SurfaceProbe（surfaceBakeRays 的输入元素）
import rtgi_bake;           // gridGoldenRay（dir 对账的"同一生成器"参照）+ kGridCellFloats

namespace Knodax {
namespace {

/** float 逐位相同（bit_cast 位型比较——IEEE ±0.0 数值相等而位型不同，"逐位照抄"必须区分它们）。 */
bool sameBits(float a, float b) {
	return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
}

/** 造一枚探针（只有 pos 参与被测逻辑；normal/instance 填合法值）。 */
SurfaceProbe makeProbe(float x, float y, float z) {
	return SurfaceProbe{glm::vec3(x, y, z), glm::vec3(0.0f, 1.0f, 0.0f), 0u};
}

/** 读文件字节里某个 u32 字段（宿主 ABI，头布局见 SurfaceProbeCellsFileHeader 的图）。 */
uint32_t u32At(const std::vector<std::byte>& b, size_t off) {
	uint32_t v = 0;
	std::memcpy(&v, b.data() + off, 4);
	return v;
}

}  // namespace

TEST_CASE("surfaceBakeRays：数量 = 探针×R + 原点**逐位** = probe.pos（零算术阳性锚）+ dir = golden(i)") {
	// 正负位置 + −0.0 + 大值：任何偏移、double 中转、取错字段都会在 bit_cast 位型上当场红。
	const std::vector<SurfaceProbe> probes = {
		makeProbe(1.5f, -2.25f, 3.75f),
		makeProbe(-0.0f, 42.0f, -7.125f),
		makeProbe(1024.5f, -1024.5f, 0.0f),
	};
	constexpr uint32_t R = 8u;
	const auto rays = surfaceBakeRays(probes, R);
	// 空集合守卫（skill）：先 REQUIRE 非空与总数，再逐条遍历。
	REQUIRE(rays.size() == probes.size() * R);
	for (size_t pr = 0; pr < probes.size(); ++pr)
		for (uint32_t i = 0; i < R; ++i) {
			const RtgiProbeRay& r = rays[pr * R + i];
			// 🔴 原点逐位 = pos（M1 取 normal / M2 加偏移在此红；−0.0 分量位型也钉）。
			CHECK(sameBits(r.originX, probes[pr].pos.x));
			CHECK(sameBits(r.originY, probes[pr].pos.y));
			CHECK(sameBits(r.originZ, probes[pr].pos.z));
			// dir = gridGoldenRay(i) 逐位（M4 用 pr 在此红；"同一生成器同一顺序"= DC 对照前提）。
			const glm::vec3 d = gridGoldenRay(i);
			CHECK(sameBits(r.dirX, d.x));
			CHECK(sameBits(r.dirY, d.y));
			CHECK(sameBits(r.dirZ, d.z));
		}
	// 反向半边（判据不恒真）：不同探针的原点真的来自表（不是恒填某个常量位置）。
	CHECK(rays[0].originX != rays[R].originX);
	// 反向半边：同探针内方向互异（不是恒填第 0 条方向——那会让 M4 的 pr/i 串位不可见）。
	const glm::vec3 d0{rays[0].dirX, rays[0].dirY, rays[0].dirZ};
	const glm::vec3 d1{rays[1].dirX, rays[1].dirY, rays[1].dirZ};
	CHECK(glm::length(d0 - d1) > 0.0f);
	// 退化：空表 / 0 条 → 空（不炸；run 的输入守卫另拦空表——纯函数不拒是接口先例 gridProbePosition）。
	CHECK(surfaceBakeRays({}, R).empty());
	CHECK(surfaceBakeRays(probes, 0u).empty());
}

TEST_CASE("surfaceBakeRays：确定性（同输入两次调用逐位同——「重跑 sha256 相同」的 CPU 侧前提）") {
	std::vector<SurfaceProbe> probes;
	for (int i = 0; i < 17; ++i)
		probes.push_back(makeProbe(i * 0.125f, -i * 0.25f, 3.0f));
	const auto a = surfaceBakeRays(probes, 64u);
	const auto b = surfaceBakeRays(probes, 64u);
	REQUIRE(a.size() == probes.size() * 64u);
	REQUIRE(a.size() == b.size());
	CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(RtgiProbeRay)) == 0);
	// 分批切片拼接 == 整表（分批 dispatch 不改每条射线的字节——批边界不改确定性的函数级前提）。
	std::vector<RtgiProbeRay> stitched;
	for (size_t start = 0; start < probes.size(); start += 5u) {
		const size_t count = std::min<size_t>(5u, probes.size() - start);
		const auto part = surfaceBakeRays(std::span(probes).subspan(start, count), 64u);
		stitched.insert(stitched.end(), part.begin(), part.end());
	}
	REQUIRE(stitched.size() == a.size());
	CHECK(std::memcmp(stitched.data(), a.data(), stitched.size() * sizeof(RtgiProbeRay)) == 0);
}

TEST_CASE("cells 头 encode→decode 往返：头字段自描述（count/cellFloats/raysPerProbe）+ payload 逐位") {
	std::vector<float> cells;
	for (uint32_t p = 0; p < 3u; ++p)
		for (uint32_t f = 0; f < kGridCellFloats; ++f)
			cells.push_back(static_cast<float>(p * 100u + f) - 33.0f);  // 含负 / 零 / 正
	const auto bytes = encodeSurfaceProbeCellsFile(cells, 1024u);
	// 文件长 = 32 头 + 3×108（记录字节数闭式 = 27×4，出处 = 任务契约"与 RtgiProbeGridCell 同布局"）。
	CHECK(kSurfaceProbeCellsRecordBytes == 108u);
	CHECK(bytes.size() == 32u + 3u * kSurfaceProbeCellsRecordBytes);
	// 头字段逐offset闭式对账（期望值 = 头布局图的偏移，不抄被测码）。
	CHECK(std::memcmp(bytes.data(), "KDXSPC1\0", 8) == 0);
	CHECK(u32At(bytes, 8) == 1u);                    // version
	CHECK(u32At(bytes, 12) == 3u);                   // count（M5/M6 类偏移漂在此也藏不住长度）
	CHECK(u32At(bytes, 16) == kGridCellFloats);      // cellFloats = 27（M6 写 9 在此红）
	CHECK(u32At(bytes, 20) == 1024u);                // raysPerProbe（M8 不写在此红）
	CHECK(u32At(bytes, 24) == 0u);   // reserved[0] 恒 0
	CHECK(u32At(bytes, 28) == 0u);   // reserved[1] 恒 0
	const auto back = decodeSurfaceProbeCellsFile(bytes);
	REQUIRE(back.has_value());
	CHECK(back->count == 3u);
	CHECK(back->raysPerProbe == 1024u);              // M8 decode 不读在此红
	REQUIRE(back->cells.size() == cells.size());
	// payload 逐字节（M9 落点偏移漂在此红；用 memcmp 不用 == 是为了 NaN 位型也参与对账）。
	CHECK(std::memcmp(back->cells.data(), cells.data(), cells.size() * sizeof(float)) == 0);
	// 空表往返：只有 32B 头，count = 0（"跑过但一个系数没有"与"没跑"在文件上可区分）。
	const auto emptyBytes = encodeSurfaceProbeCellsFile({}, 1024u);
	CHECK(emptyBytes.size() == 32u);
	const auto emptyBack = decodeSurfaceProbeCellsFile(emptyBytes);
	REQUIRE(emptyBack.has_value());
	CHECK(emptyBack->count == 0u);
	CHECK(emptyBack->cells.empty());
}

TEST_CASE("cells 头反向：坏 magic / version / cellFloats / reserved / 截断 / 多尾字节 / 头不足 → decode 全拒") {
	std::vector<float> cells(kGridCellFloats * 2u, 1.5f);
	auto good = encodeSurfaceProbeCellsFile(cells, 256u);
	REQUIRE(decodeSurfaceProbeCellsFile(good).has_value());
	// 坏 magic
	{
		auto b = good;
		b[0] = static_cast<std::byte>('X');
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// 坏 version（头 @8）
	{
		auto b = good;
		const uint32_t wrong = 99u;
		std::memcpy(b.data() + 8, &wrong, 4);
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// 坏 cellFloats（头 @16：不是 27 的读法一律拒——按错位读比不读贵得多）
	{
		auto b = good;
		const uint32_t wrong = 9u;
		std::memcpy(b.data() + 16, &wrong, 4);
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// reserved 非 0（头 @24；M10）
	{
		auto b = good;
		const uint32_t dirty = 1u;
		std::memcpy(b.data() + 24, &dirty, 4);
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// payload 截断（少一字节 → 长度不是 108 的整数倍；M7）
	{
		auto b = good;
		b.pop_back();
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// 尾部多一整个记录（count 与实际 payload 不符；M7 的另一半——只防截断不防多尾 = 半边判据）
	{
		auto b = good;
		b.insert(b.end(), 108, static_cast<std::byte>(0));
		CHECK_FALSE(decodeSurfaceProbeCellsFile(b).has_value());
	}
	// 头不足 32B
	CHECK_FALSE(decodeSurfaceProbeCellsFile(std::span<const std::byte>(good.data(), 16)).has_value());
}

// 烘焙输入 envIntensity 默认值 SSOT（与 SceneEnv::intensity 同口径 = 0，语义 = 无环境）。
// 🔴 变异红线：任一侧默认回 `1.0f` → 下面断言红（表面烘焙漏传会静默按 1.0 渲染）。
TEST_CASE("RtgiSurfaceBakeInput / RtgiBakeInput envIntensity 默认 = 0（漏传不静默按 1.0）") {
	const RtgiBakeInput gridIn{};
	const RtgiSurfaceBakeInput surfIn{};
	CHECK(gridIn.envIntensity == 0.0f);
	CHECK(surfIn.envIntensity == 0.0f);
	// 阳性锚：显式 +0 而非未初始化 / 负零。
	CHECK_FALSE(std::signbit(gridIn.envIntensity));
	CHECK_FALSE(std::signbit(surfIn.envIntensity));
}

}  // namespace Knodax
