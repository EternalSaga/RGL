module;
#include <stddef.h>  // offsetof 宏（不经 import 传递）
#include <doctest/doctest.h>
#include <initializer_list>
#include <cmath>
#include <cstring>

/**
 * test_rtgi_surface_consume —— RTGI 表面探针（阶段 3，消费端）里**纯 CPU** 那一层的判据
 * （零设备、零窗口，`just test` 就跑）。
 *
 * ## 被测对象
 * `kdx/rtgi_surface_consume.cppm` 的纯函数组：`buildSurfaceConsumeLookup`（哈希格建表）/
 * `surfaceConsumeQuery`（shader 查找的 CPU 镜像）/ `countSurfaceConsumeHoles`（启动期覆盖
 * 自检）/ `surfaceConsumeSh9Irradiance`（辐照度卷积镜像）。设备侧（buffer 上传/描述符安装）
 * 的判据 = 门开冒烟 + 退出回退计数，不在这里做。
 *
 * ## 为什么这几条值得单独钉（截图与冒烟都看不见的那一类）
 * 消费端把「查找结构错了」伪装成「GI 画质差一点」的通道有好几条：建表把序排错（GPU 忠实
 * 按错序截断候选）、距离帽写反（远处探针支配权重而图"看着挺亮"）、镜像与 shader 的扫描序
 * 分叉（启动自检读数失去"两条实现算同一集合"的意义，回退计数成了唯一目击者而它只出声一次）、
 * 溢出计数骗人（线性探测把丢弃伪装成搬家）。这些在门开冒烟里全都"有 GI"。
 * ⟹ 期望值全部闭式手算（DC-only 探针的辐照度 = π·0.282095·c0 这类），出处 = shader 契约
 * （scene.slang sh9Irradiance 的转录声明）与算术本身，不抄被测码、不抄 schema、不抄生成物。
 *
 * ## 🔴 变异红线声明（本文件的存在理由；每条 = 一个改坏形态 → 哪几条用例红）
 * 方法学照 skill `kdx-test-discipline`：备份/还原用不带 mtime 的 cp、显式
 * `cmake --build build --target kdx_tests`、核对**构建自身**的返回码、每条还原后重跑基线
 * 全绿、谓词变异保留参数使用。
 *
 * | # | 变异（改坏 `kdx/rtgi_surface_consume.cppm`）| 红在哪 |
 * |---|---|---|
 * | M1 | 建表只查第 0 槽（`perCell` 计数删掉，格满判定退化）| 「每格容量 8：第 9 枚才溢出」用例（第 2 枚就被判溢出）|
 * | M2 | 溢出改成线性探测（往下一格搬家）| 同上用例（overflow 恒 0）+「丢弃的探针仍被邻域查到、不算洞」用例 |
 * | M3 | 候选上界判据删（`collected >= maxCandidates` → `\|\| false`）| 「候选硬上界按扫描序截断」用例（亮探针混入，E 偏离 S1）|
 * | M4 | 距离帽判据反向（`d2 > maxDistSq` → `<`）| 「距离帽两侧」用例（0.079 被逐、0.081 被收）|
 * | M5 | 权重用 dot 而非 dot²（`nd * nd` → `nd`）| 「权重闭式两点混合」用例（期望值差 2 个量级比）|
 * | M6 | eps 从分母删（`d2 + m.weightEps` → `d2`）| 「自探针 d=0 权重有限」用例（E 变 inf/NaN）|
 * | M7 | 空槽哨兵判据删（`idx == EMPTY` → `idx == EMPTY && false`）| 「空槽跳过」用例（哨兵被当 4G 号探针读越界/垃圾）|
 * | M8 | 上角不钳位（`min(dims-1)` 删）| 「恰在 AABB 上角的探针不被丢」用例（越界写/丢探针）|
 * | M9 | 扫描序换（dx 与 dz 层互换）| 「候选硬上界」用例**场景二**（截断集合从含亮格变不含，E 从 1000× 掉回 S1；场景一单独换序分不出，两条臂合起来才钉序——实测 2026-11-03）|
 * | M10 | 出界查询不返回 nullopt（改成 clamp）| 「查询点出格 = 回退」反向用例 |
 * | M11 | sh9 转录 l=1 用 x,y,z 序（shader 契约是 y,z,x）| 「sh9 闭式」单分量用例（期望值对不上）|
 * | M12 | 建表输入守卫删（空表/长度不符照建）| 「输入守卫」反向用例（nullopt 变有值）|
 * | M13 | records 的 pad 写进非零垃圾 | 「记录逐位拷贝 + pad 恒 0」用例。⚠ 等价变异声明：
 *      `b += 0.0f`（不写但保 0）**测不出且不该测**——records.resize() 值初始化已保证 0，显式写
 *      0 是防未来换 reserve+push_back 的保险，行为等价变异没有判据可钉（skill：答不出变异 = 摆设，
 *      这条的答案是「垃圾写入」而非「省略写入」）。实测：`b = 0.5f` 红、`b += 0.0f` 绿。|
 *
 * ⚠ M4/M10/M12 都是**一正一反成对**（skill 教训）：只留正向，把判据改成恒真也能过阳性锚点。
 */
export module test_rtgi_surface_consume;
import kdxglm;

import kdxstd;
import rtgi_surface_consume;
import rtgi_surface_probe;  // SurfaceProbe（建表输入的元素类型）

namespace Knodax {
namespace {

/** 绝对容差比较（期望值都是 O(1)~O(1e4) 的 float 算术，1e-3 相对档足够分开信号）。 */
bool nearRel(float actual, float expected, float tol = 1e-3f) {
	const float scale = std::max(1.0f, std::abs(expected));
	return std::abs(actual - expected) <= tol * scale;
}

/** 造一枚探针（默认法向 +y、SH 全零）。 */
SurfaceProbe makeProbe(float x, float y, float z, glm::vec3 n = {0.0f, 1.0f, 0.0f}) {
	return SurfaceProbe{.pos = glm::vec3{x, y, z}, .normal = n};
}

/** 造一段 cells（每探针 27 float，DC 项 = dc，其余 0）。 */
std::vector<float> makeCells(size_t count, float dc) {
	std::vector<float> cells(count * 27, 0.0f);
	for (size_t i = 0; i < count; ++i)
		cells[i * 27] = dc;  // c0r（DC 的 r 分量）
	return cells;
}

/** 把某枚探针的 DC-r 系数改成指定值。 */
void setDc(std::vector<float>& cells, size_t probe, float dc) {
	cells[probe * 27] = dc;
}

/** 手工把查找结构的哈希格清空（阳性锚点的变异形态：运行期与自检必须同时看见"全空"）。 */
void clearGrid(SurfaceConsumeLookup& lk) {
	for (auto& e : lk.cells)
		e.probeIndex = kSurfaceConsumeEmptySlot;
}

}  // namespace

TEST_CASE("消费端契约布局：144 = 36×float = 16×9 / 48 = 12 槽 / 4B（闭式算术，不抄生成物）") {
	// 期望值出处 = 「全标量、4B 对齐、零 padding」+「补齐到 16 的倍数」的闭式：
	// record = 3(pos) + 3(normal) + 27(sh) + 3(pad) = 36 float = 144B，且 144 % 16 == 0
	// （stride 不是 16 的倍数 = 记录起点失去 16B 对齐，是本契约刻意避免的形态）。
	CHECK(sizeof(RtgiSurfaceProbeRecord) == 144u);
	CHECK(sizeof(RtgiSurfaceProbeRecord) % 16u == 0u);
	CHECK(offsetof(RtgiSurfaceProbeRecord, sh) == 24u);   // 6×float 之后
	CHECK(offsetof(RtgiSurfaceProbeRecord, pad) == 132u); // 24 + 27×4
	CHECK(sizeof(RtgiSurfaceCellEntry) == 4u);
	CHECK(sizeof(RtgiSurfaceGridMeta) == 48u);
	CHECK(offsetof(RtgiSurfaceGridMeta, cellStride) == 28u);
	CHECK(offsetof(RtgiSurfaceGridMeta, maxCandidates) == 40u);
	CHECK(sizeof(RtgiSurfaceFallbackStat) == 4u);
}

TEST_CASE("建表：记录逐位拷贝 + pad 恒 0 + meta 闭式（origin/dims/常量透传）") {
	// 三枚探针沿 x 排开：0 / 0.02 / 0.09 → AABB [0,0.09]，dims.x = ⌈0.09/0.05⌉ = 2，
	// y/z 无厚度 → 各 1。cells 全填 DC-r = 1.5。
	const std::vector<SurfaceProbe> probes = {
		makeProbe(0.0f, 0.0f, 0.0f), makeProbe(0.02f, 0.0f, 0.0f), makeProbe(0.09f, 0.0f, 0.0f)};
	const auto cells = makeCells(probes.size(), 1.5f);
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	const SurfaceConsumeLookup& lk = *built;
	CHECK(lk.records.size() == 3u);
	CHECK(lk.overflow == 0u);
	// 记录 = 输入逐位（pos/normal 零算术——消费端不存在原点加减法的兑现点）+ SH 透传 + pad 0。
	CHECK(lk.records[2].posX == 0.09f);
	CHECK(lk.records[2].normalY == 1.0f);
	CHECK(lk.records[2].sh[0] == 1.5f);
	CHECK(lk.records[2].sh[26] == 0.0f);
	for (const auto& r : lk.records)
		for (float b : r.pad)
			CHECK(b == 0.0f);  // M13
	// meta：origin = AABB 下角；dims 闭式（2,1,1）；常量经 meta 透传（shader 不写死数的兑现点）。
	CHECK(lk.meta.originX == 0.0f);
	const uint32_t dimsX = static_cast<uint32_t>(std::floor(0.09f / kSurfaceConsumeCellSize)) + 1u;
	CHECK(lk.meta.dimsX == dimsX);
	CHECK(lk.meta.dimsY == 1u);
	CHECK(lk.meta.dimsZ == 1u);
	CHECK(lk.meta.cellSize == kSurfaceConsumeCellSize);
	CHECK(lk.meta.cellStride == kSurfaceConsumeMaxPerCell);
	CHECK(lk.meta.maxCandidates == kSurfaceConsumeMaxCandidates);
	CHECK(nearRel(lk.meta.maxDistSq, kSurfaceConsumeMaxDist * kSurfaceConsumeMaxDist));
	CHECK(nearRel(lk.meta.weightEps, 1e-4f));     // (0.01)²
	CHECK(lk.meta.pad0 == 0u);
	// 扁平表尺寸 = cellCount × cellStride（shader 的 cell·cellStride+j 寻址前提）。
	CHECK(lk.cells.size() == static_cast<size_t>(dimsX) * kSurfaceConsumeMaxPerCell);
}

TEST_CASE("建表：同格按探针下标序、跨格分槽；每格容量 8 第 9 枚才溢出（M1/M2）") {
	// 9 枚全挤在 (0.01,0.01,0.01) 附近（同一格），第 10 枚在远处另一格。
	std::vector<SurfaceProbe> probes;
	for (uint32_t i = 0; i < 9u; ++i)
		probes.push_back(makeProbe(0.01f + 0.001f * static_cast<float>(i), 0.01f, 0.01f));
	probes.push_back(makeProbe(0.5f, 0.5f, 0.5f));
	const auto cells = makeCells(probes.size(), 1.0f);
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	const SurfaceConsumeLookup& lk = *built;
	// 溢出恰好 1（第 9 枚），且**被丢的是下标最大的**（先到先得 = 下标序，确定性契约）。
	CHECK(lk.overflow == 1u);
	// 第一格（0,0,0）：8 条 = 探针 0..7 升序，第 9 槽空。
	const uint64_t firstCell = 0u;
	for (uint32_t j = 0; j < 8u; ++j)
		CHECK(lk.cells[firstCell * 8u + j].probeIndex == j);  // M1：第 2 枚不该被判溢出
	CHECK(lk.cells[firstCell * 8u + 7u].probeIndex == 7u);
	// 远处那枚在自己的格（不是搬家进满格——M2 线性探测的伪装形态）。
	uint32_t found = 0;
	for (const auto& e : lk.cells)
		if (e.probeIndex == 9u)
			++found;
	CHECK(found == 1u);
}

TEST_CASE("建表：恰在 AABB 上角的探针钳进末格不丢弃（M8）；全重合探针 dims=1") {
	std::vector<SurfaceProbe> probes = {makeProbe(0.0f, 0.0f, 0.0f),
		makeProbe(kSurfaceConsumeCellSize, 0.0f, 0.0f)};  // 上角 = floor 出 dims.x=1 → 钳 0
	const auto cells = makeCells(probes.size(), 1.0f);
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	CHECK(built->meta.dimsX == 1u);  // ⌈0.05/0.05⌉ = 1
	CHECK(built->overflow == 0u);
	CHECK(built->cells[1u].probeIndex == 1u);  // 钳进格 0 的第 1 槽
	// 全重合：extent = 0 → dims 全 1（不是 0——0 格 = 整张表空 = 全员回退的伪装形态）。
	const auto same = buildSurfaceConsumeLookup(
		std::vector<SurfaceProbe>{makeProbe(0.1f, 0.2f, 0.3f), makeProbe(0.1f, 0.2f, 0.3f)},
		makeCells(2, 1.0f));
	REQUIRE(same.has_value());
	CHECK(same->meta.dimsX == 1u);
	CHECK(same->meta.dimsY == 1u);
	CHECK(same->meta.dimsZ == 1u);
}

TEST_CASE("建表：输入守卫全反例（M12）——空表 / 长度不符 / NaN / 格数超上限") {
	const std::vector<float> noCells;
	CHECK_FALSE(buildSurfaceConsumeLookup({}, noCells).has_value());           // 空探针表
	const std::vector<SurfaceProbe> one = {makeProbe(0.0f, 0.0f, 0.0f)};
	CHECK_FALSE(buildSurfaceConsumeLookup(one, noCells).has_value());          // cells 短了
	CHECK_FALSE(buildSurfaceConsumeLookup(one, std::vector<float>(28, 0.0f)).has_value());
	const std::vector<SurfaceProbe> nan
		= {makeProbe(std::nanf(""), 0.0f, 0.0f)};
	CHECK_FALSE(buildSurfaceConsumeLookup(nan, makeCells(1, 0.0f)).has_value());
	// 格数超上限：对角相距 300 m 的探针（三轴都铺开——只沿一轴铺时另两轴 dims=1，格数
	// 根本超不了上限，这条守卫就测不到）→ dims ≈ 6000³ ≫ 4M。
	const std::vector<SurfaceProbe> far
		= {makeProbe(-150.0f, -150.0f, -150.0f), makeProbe(150.0f, 150.0f, 150.0f)};
	CHECK_FALSE(buildSurfaceConsumeLookup(far, makeCells(2, 0.0f)).has_value());
}

TEST_CASE("查询镜像：单探针命中 = sh9 闭式；出格 / 全背向 = 回退（M10）") {
	const auto cells = makeCells(1, 2.0f);  // DC-r = 2.0，其余 0
	const auto built = buildSurfaceConsumeLookup(
		std::vector<SurfaceProbe>{makeProbe(0.1f, 0.2f, 0.3f)}, cells);
	REQUIRE(built.has_value());
	// 命中：E = π · 0.282095 · c0（DC-only 闭式；l≥1 全零）。
	const auto hit = surfaceConsumeQuery(*built, glm::vec3{0.1f, 0.2f, 0.3f},
		glm::vec3{0.0f, 1.0f, 0.0f});
	REQUIRE(hit.has_value());
	CHECK(nearRel(hit->x, 3.14159265f * 0.282095f * 2.0f));
	CHECK(hit->y == 0.0f);
	// 出格（AABB 只有一枚探针的厚度，往 +y 走 1 m 必出格）= nullopt = 回退。
	CHECK_FALSE(surfaceConsumeQuery(*built, glm::vec3{0.1f, 1.2f, 0.3f},
		glm::vec3{0.0f, 1.0f, 0.0f})
					  .has_value());
	// 全背向（法向 −y、查询 N = +y ⟹ dot < 0 权重全零）= nullopt。
	const auto back = buildSurfaceConsumeLookup(
		std::vector<SurfaceProbe>{makeProbe(0.1f, 0.2f, 0.3f, glm::vec3{0.0f, -1.0f, 0.0f})},
		makeCells(1, 2.0f));
	REQUIRE(back.has_value());
	CHECK_FALSE(surfaceConsumeQuery(*back, glm::vec3{0.1f, 0.2f, 0.3f},
		glm::vec3{0.0f, 1.0f, 0.0f})
					  .has_value());
	// 反向对照：N 也翻向 −y ⟹ 命中（分不出「背向被滤」与「全被滤光」的形态被这条堵死）。
	CHECK(surfaceConsumeQuery(*back, glm::vec3{0.1f, 0.2f, 0.3f}, glm::vec3{0.0f, -1.0f, 0.0f})
				  .has_value());
}

TEST_CASE("查询镜像：距离帽两侧（0.079 计入 / 0.081 剔除）+ 权重闭式（M4/M5/M6/M7）") {
	// A 在原点（查询点 = A 自己，d=0），B 沿 x 放在 d 处。A 的 DC-r = 1，B 的 DC-r = 100。
	// B 计入 ⟹ E 显著大于 A 独存；B 剔除 ⟹ E ≈ A 独存（单候选 (w·E)/w 的 1ulp 内）。
	const auto run = [](float bx) -> std::optional<glm::vec3> {
		std::vector<SurfaceProbe> probes
			= {makeProbe(0.0f, 0.0f, 0.0f), makeProbe(bx, 0.0f, 0.0f)};
		auto cells = makeCells(2, 1.0f);
		setDc(cells, 1, 100.0f);
		const auto built = buildSurfaceConsumeLookup(probes, cells);
		REQUIRE(built.has_value());
		return surfaceConsumeQuery(*built, glm::vec3{0.0f, 0.0f, 0.0f},
			glm::vec3{0.0f, 1.0f, 0.0f});
	};
	const float cap = kSurfaceConsumeMaxDist;
	const auto in = run(0.98f * cap);   // 帽内 → 计入
	REQUIRE(in.has_value());
	const auto alone = run(1.02f * cap);  // 帽外 → 剔除（两者都在 3x3x3 覆盖内，帽是真约束）
	REQUIRE(alone.has_value());
	CHECK(in->x > alone->x * 1.5f);  // 100 倍亮度的 B 计入必显著抬升
	CHECK(nearRel(alone->x, 3.14159265f * 0.282095f * 1.0f));  // A 独存 = DC 闭式
	// 权重闭式（M5/M6）：A 在查询点（w_A = 1/eps = 1e4），B 在 d=0.03、法向与 N 夹角的
	// dot = 0.5（法向取 (0.5, √0.75, 0) 与 N=(1,0,0)… 用 N = +x 简化：dot = 0.5）。
	// E = (w_A·E_A + w_B·E_B)/(w_A + w_B)，w_B = 0.25/(9e-4 + 1e-4) = 250。
	std::vector<SurfaceProbe> probes = {
		makeProbe(0.0f, 0.0f, 0.0f, glm::vec3{1.0f, 0.0f, 0.0f}),
		makeProbe(0.03f, 0.0f, 0.0f, glm::vec3{0.5f, 0.8660254f, 0.0f})};
	auto cells = makeCells(2, 1.0f);
	setDc(cells, 1, 101.0f);  // E_B = 101·E_A（DC 线性）
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	const auto mixed = surfaceConsumeQuery(*built, glm::vec3{0.0f, 0.0f, 0.0f},
		glm::vec3{1.0f, 0.0f, 0.0f});
	REQUIRE(mixed.has_value());
	const float wA = 1.0f / 1e-4f;
	const float wB = 0.25f / (9e-4f + 1e-4f);
	const float eA = 3.14159265f * 0.282095f * 1.0f;
	const float expected = (wA * eA + wB * 101.0f * eA) / (wA + wB);
	CHECK(nearRel(mixed->x, expected, 1e-2f));  // 若权重是 dot 不是 dot²：wB 变 500 → 差 4%+
}

TEST_CASE("查询镜像：候选硬上界按扫描序截断（M3/M9）") {
	constexpr float kC = kSurfaceConsumeCellSize;  // 坐标一律按格宽表达（换格宽不重排布局）
	// 格布局（格宽 0.05，AABB 下角 ≈ (0.019, 0.0197, 0.05)）：查询点 (0.094,0.094,0.05) 落
	// 格 (1,1,0)。三枚 S1 格 (0,1)/(1,0)/(1,1) 各塞满 8 枚（= 24 = 上界），亮格 (2,1) 在
	// 扫描序（gz,gy,gx 各自升序，z 无厚度）里排在它们**之后**且同样在距离帽内——上界生效
	// ⟹ 亮探针被截断，E = S1 的 sh9（同 SH 加权平均恒等）；上界失效 ⟹ 1000 倍亮度的探针
	// 支配加权和，E 远离 S1。簇抖动 ±0.001 ≪ 到格界的距离（0.019）——上一版把簇摆在了
	// 由 AABB 下角推出来的格界上，float32 下同一格的探针被劈成两半（读数 overflow=2 现场）。
	std::vector<SurfaceProbe> probes;
	const auto addCell = [&](float cx, float cy) {
		for (uint32_t j = 0; j < 8u; ++j) {
			const float ox = (0.0007f * static_cast<float>(j % 4u) - 0.00105f) * kC / 0.05f;
			const float oy = (0.0007f * static_cast<float>(j / 4u) - 0.00035f) * kC / 0.05f;
			probes.push_back(makeProbe(cx + ox, cy + oy, 0.05f, glm::vec3{0.0f, 0.0f, 1.0f}));
		}
	};
	addCell(0.4f * kC, 1.6f * kC);  // 格 (0,1)：S1
	addCell(1.6f * kC, 0.4f * kC);  // 格 (1,0)：S1
	addCell(1.6f * kC, 1.6f * kC);  // 格 (1,1)：S1（查询格自身）
	addCell(2.6f * kC, 1.6f * kC);  // 格 (2,1)：亮（扫描序最后）
	auto cells = makeCells(probes.size(), 1.0f);
	for (size_t i = 24; i < probes.size(); ++i)
		setDc(cells, i, 1000.0f);
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	REQUIRE(built->overflow == 0u);
	REQUIRE(built->meta.dimsX == 3u);
	REQUIRE(built->meta.dimsY == 2u);
	REQUIRE(built->meta.dimsZ == 1u);
	const auto e = surfaceConsumeQuery(*built, glm::vec3{1.88f * kC, 1.88f * kC, 0.05f},
		glm::vec3{0.0f, 0.0f, 1.0f});
	REQUIRE(e.has_value());
	const float s1 = 3.14159265f * 0.282095f * 1.0f;
	CHECK(nearRel(e->x, s1, 1e-3f));  // 截断生效：24 枚 S1 的加权平均 = S1（同 SH 恒等）

	// 场景二（钉**扫描序本身**，M9 的另一半）：四枚非空格 {(1,0),(2,0),(0,1),(1,1)}——
	// 现行扫描序（gz,gy,gx 升序，z 无厚度）先 3 枚 = {(1,0),(2,0) 亮,(0,1)} 截 24，查询格
	// (1,1) 被截 ⟹ E 被 1000 倍亮度支配；dx↔dz 互换的序先 {(0,1),(1,0),(1,1)} 截 24，亮格
	// (2,0) 被截 ⟹ E ≈ S1。两条臂合起来同时钉「上界存在」与「截断集合由扫描序决定」。
	// 簇心到查询点 (0.094,0.094,0.05) 的距离全部 ≤ 0.075 < 距离帽 0.08（上一版把亮簇摆在
	// 格角上，d=0.082 被距离帽先切——距离帽与候选上界两条判据混在一起，M9 就测不出来了）。
	std::vector<SurfaceProbe> probes2;
	const auto addCell2 = [&](float cx, float cy, float dc, std::vector<float>& c, size_t& base) {
		for (uint32_t j = 0; j < 8u; ++j) {
			const float ox = (0.0007f * static_cast<float>(j % 4u) - 0.00105f) * kC / 0.05f;
			const float oy = (0.0007f * static_cast<float>(j / 4u) - 0.00035f) * kC / 0.05f;
			probes2.push_back(makeProbe(cx + ox, cy + oy, 0.05f, glm::vec3{0.0f, 0.0f, 1.0f}));
			setDc(c, base + j, dc);
		}
		base += 8u;
	};
	auto cells2 = makeCells(32, 1.0f);
	size_t base2 = 0;
	addCell2(1.6f * kC, 0.4f * kC, 1.0f, cells2, base2);      // 格 (1,0)：S1
	addCell2(2.88f * kC, 0.892f * kC, 1000.0f, cells2, base2);  // 格 (2,0)：亮（现行序第 2 格 = 线内）
	addCell2(0.4f * kC, 1.6f * kC, 1.0f, cells2, base2);      // 格 (0,1)：S1
	addCell2(1.6f * kC, 1.6f * kC, 1.0f, cells2, base2);      // 格 (1,1)：S1（查询格，现行序第 4 = 被截）
	const auto built2 = buildSurfaceConsumeLookup(probes2, cells2);
	REQUIRE(built2.has_value());
	REQUIRE(built2->overflow == 0u);
	const auto e2 = surfaceConsumeQuery(*built2, glm::vec3{1.88f * kC, 1.88f * kC, 0.05f},
		glm::vec3{0.0f, 0.0f, 1.0f});
	REQUIRE(e2.has_value());
	CHECK(e2->x > 10.0f * s1);  // 现行序：亮格在截断集合内
}

TEST_CASE("覆盖自检：正常表 0 洞；清空哈希格 = 全员无候选（阳性锚点）；溢出丢弃不算洞") {
	std::vector<SurfaceProbe> probes;
	for (uint32_t i = 0; i < 9u; ++i)
		probes.push_back(makeProbe(0.01f + 0.002f * static_cast<float>(i), 0.01f, 0.01f));
	const auto cells = makeCells(probes.size(), 1.0f);
	const auto built = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(built.has_value());
	REQUIRE(built->overflow == 1u);            // 第 9 枚被丢弃
	CHECK(countSurfaceConsumeHoles(*built) == 0u);  // 但它仍被邻域 8 枚覆盖——丢弃 ≠ 洞
	auto broken = *built;
	clearGrid(broken);
	CHECK(countSurfaceConsumeHoles(broken) == built->records.size());  // 清空 = 全员回退
}

TEST_CASE("确定性：同输入两次建表逐字节相同（判据「重跑读数同」的构造性前提）") {
	std::vector<SurfaceProbe> probes;
	for (uint32_t i = 0; i < 64u; ++i)  // 固定图案（非随机）：螺旋铺开，跨多格
		probes.push_back(makeProbe(0.001f * static_cast<float>(i),
			0.002f * static_cast<float>(i % 7u), 0.0005f * static_cast<float>(i % 3u)));
	const auto cells = makeCells(probes.size(), 0.5f);
	const auto a = buildSurfaceConsumeLookup(probes, cells);
	const auto b = buildSurfaceConsumeLookup(probes, cells);
	REQUIRE(a.has_value());
	REQUIRE(b.has_value());
	REQUIRE(a->records.size() == b->records.size());
	REQUIRE(a->cells.size() == b->cells.size());
	CHECK(std::memcmp(a->records.data(), b->records.data(),
		a->records.size() * sizeof(RtgiSurfaceProbeRecord)) == 0);
	CHECK(std::memcmp(a->cells.data(), b->cells.data(),
		a->cells.size() * sizeof(RtgiSurfaceCellEntry)) == 0);
	CHECK(std::memcmp(&a->meta, &b->meta, sizeof(RtgiSurfaceGridMeta)) == 0);
	CHECK(a->overflow == b->overflow);
}

TEST_CASE("sh9 卷积镜像：DC / l=1 单分量（y,z,x 序！）/ 负值钳制（M11）") {
	std::array<float, 27> sh{};
	const glm::vec3 n{0.0f, 1.0f, 0.0f};
	sh[0] = 1.0f;  // c0r
	auto e = surfaceConsumeSh9Irradiance(sh, n);
	CHECK(nearRel(e.x, 3.14159265f * 0.282095f));
	sh[0] = 0.0f;
	sh[3] = 1.0f;  // c1r：基 = 0.48860251·n.**y**（shader 契约 l=1 是 y,z,x 序）
	e = surfaceConsumeSh9Irradiance(sh, n);
	CHECK(nearRel(e.x, 2.09439510f * 0.48860251f));
	sh[3] = 0.0f;
	sh[5] = 1.0f;  // c2r：基 = 0.48860251·n.z（n.z = 0 ⟹ 0）
	e = surfaceConsumeSh9Irradiance(sh, n);
	CHECK(e.x == 0.0f);
	sh[5] = 0.0f;
	sh[6] = 1.0f;  // c2g 位（系数 2 的 g 分量）：同样吃 n.z
	e = surfaceConsumeSh9Irradiance(sh, n);
	CHECK(e.y == 0.0f);
	// 负值钳制：c1r = −1、N = +y ⟹ 原始和为负 → max(0)（SH 截断振铃不产生负辐照度）。
	sh[6] = 0.0f;
	sh[3] = -1.0f;
	e = surfaceConsumeSh9Irradiance(sh, n);
	CHECK(e.x == 0.0f);
}

}  // namespace Knodax
