module;
#include <doctest/doctest.h>
#include <initializer_list>  // modules 坑：range-for 的花括号列表要真 STL 头（只 include doctest 不够）
#include <cstddef>           // offsetof（constexpr 桥的期望值侧）
#include <cmath>

/**
 * test_mdi_shadow_emit —— ★M-1b 真 MDI 阴影段的**无 GPU 采集判据**（docs/mdi_plan.md §19.2 D4 / §19.5）。
 *
 * 被测对象 = `render_list:mdi` 的 `emitShadowCasters`（生效档形态：`buildMdiShadowPlans` →
 * 同源 pair → 每级联一条 MDI DrawCall）+ schema 生成常量与 `mdi_rows` 常量的 **constexpr 桥**。
 * 设备侧（载体 upload / 真 MDI 展开）归 `test_meshlet_shadow_args`（已有）与实机判据
 * A3/A4/A5（不在单测射程——无 VkDevice 就打不了执行器分支，写在这里也只会是假绿）。
 * ⚠ ★18-B2 阴影选级 D 按「近级 c0 / 远级 c1..c3」分立 = **与本文件的判据无交集**：行表只覆盖
 * c1..c3（`mdiShadowCascades` = 级联数 − 1，建行循环从 c=1 起），吃的恒是远级两字段；c0 走逐条
 * 支路。本文件只动了候选 helper `cand()`（补两个近级字段，取同值 = 出厂继承形态）。
 *
 * ## 三处对账闭环里本文件承担的那一环
 * 行表规格（24 / 12 / 16）的拼写点：① `mdi_rows.cppm`（唯一真相源 = sizeof + static_assert）；
 * ② `meshlet_cull_schema.lua constants` → `meshlet_cull_types_generated`（checks 射程里的第二
 * 拼写，`meshlet_spec_checks` 对账 shader 字面量）；③ **本文件的 constexpr 桥**：生成常量 ↔
 * `kMdiShadowRowStride`/`kMdiShadowCommandBytes`/offsetof(MdiShadowRow)。三处合起来 = 无第四形态。
 *
 * ## 输入形态（沿 test_shadow_lod_emit 的闭式口径，期望值出处 = 本文件写死的字面量）
 * 光空间体 view=identity、xyRadius 逐级 1/2/3/4、t ±1e6 ⟹ 可见性闭式 `|x| ≤ 1+c+r`（r=0.5）。
 * 候选：A(slot 2, x=0)、B(slot 5, x=2.5)、C(slot 9, x=4.5) 三枚可切（带 MDI 宿主）；
 * N(slot 3, x=0.2) 簇可切但**无 MDI 宿主**（混合形态的另一半）；D(slot 4, x=0.4) 全旧路径。
 * 级联可见集（闭式手算，逐级 c1/c2/c3）：A 恒可见；B 全可见（|2.5|≤2.5）；
 * C 仅 c3（4.5 ≤ 4+0.5）⟹ 逐行 gcX 期望 = c1 [1,1,0] / c2 [1,1,0] / c3 [1,1,1]
 * （🔴 ★M-3T-c：gcX 单位 = **task**，可见 ? 1 : 0；mesh 组数进 word[5] meshGroupCount =
 *  2×簇数：A 8、B 2、C 14，**与可见性无关照写**——旧期望 [8,2,0]/[8,2,0]/[8,2,14] 已作废）。
 * 同源 pair 闭式：sliceRows=12、frameSlot=1 ⟹ row = 1×12 + firstRow，firstRow 逐级 0/3/6
 * ⟹ rowBase = 12/15/18、argsOffset = row×24 = 288/360/432（**全部写死字面**，
 *  不在期望侧调用 mdiShadowRowLocation = 不把被测映射抄进期望）。
 *
 * ## 变异红线声明（每条断言「哪个变异让我红」——变异实测记录见交付报告）
 *   M1 `absorbMdiCandidate` 里 `c < 1u` 改成 `c < 0u` → 红「c0 不进 MDI 行表：条目数为 0」
 *   M2 `!plans[c].drawn` 判据短路（恒真 = 每候选都插一条）→ 红「每级联 MDI 条目恰 1」
 *   M3 `argsOffset = static_cast<uint32_t>(seg.loc.argsOffset)` 换成 `seg.loc.rowBase`
 *      （两数 12 vs 288 不相等，M4 教训的换位探测）→ 红「argsOffset == 288/360/432」
 *   M4 push 的 word0 写成 objectIndex（旧语义忘切行基址）→ 红「push word0 == rowBase」
 *   M5 段尾补发循环整个摘掉 → 红「全不可见级联照发一条（段尾）」
 *   M6 `mdiScanGate` 容量判据 `>` 弱化成 `>=`…（弱化半边，见 fallback 组各条）→ 红对应回落用例
 *   M7 `rowsPerCascade < 2u` 改成 `< 1u` → 红「单可切候选回落 = 零段 + 无 drawCount>1」
 *   M8 桥常量被漂移（schema 改数字不改 shader，或反之）→ 桥用例直接编译期红
 *   M9 `firstRow += gate.rowsPerCascade` 写成 `+= 1` → 红「c2/c3 的 pair 数字 360/432」
 *   M10 构建器输入 `in.visible = casterInShadowVolume(...)` 恒置 true（剔除判据失效）
 *      → 红「逐行 gcX == [1,1,0]/[1,1,0]/[1,1,1] + word[5] == 2×簇数」+「全不可见级联 gcX 全 0」
 *        +「债-113 taskCount」（本批新增，期望 2/2/3 变 3/3/3）
 *   M11 `.taskCount = table->rows.size()`（把行数当 task 数）→ 红「债-113 taskCount」
 *   M12 `.taskCount = table->sumMeshGroupCount`（搬错锚）→ 红「债-113 taskCount」
 *   M13 `.taskCount` 不搬（留默认 0）→ 红「债-113 taskCount」
 *
 * ### 2026-10-14 追加（债-113 `mdi.tasks`）变异**实测**读数
 * harness = `/tmp/opencode/mutate_mdi_tasks.py`（四条防线齐，进场基线 sha256 `fd00dcebd8638fa7`，
 * 每条还原后逐字节复核 + 全量基线复绿）：M11 / M12 / M13 各红 **1** 条（全部来自「债-113
 * taskCount」用例）；M10 由旧记录的 1 条变 **3** 条（连带「全不可见级联」与本批新增那条）。
 * ⚠ 本小节数字是**先写后测**的教训当场抓出来的：初稿凭推断写「M10 → 2 条」，实测是 3 条
 * （漏了「全不可见级联」也断言 `gcX == 0`）——已按实测改对。
 *
 * ## 已知覆盖缺口（诚实声明）
 *   · 执行器 `prepareMdiShadowRows` 的四道 fail-fast 与 `drawOne` 的 MDI 分支要真设备 +
 *     Renderer 对象，单测打不到 ⟹ 归 A3/A4/A6（实机）+ 变异 harness（临时复现档）。
 *   · 债-113 只测到**上游锚**（段.taskCount）。`mdi.tasks` 计数器本身（`profilerAddMdiTasks`
 *     ← `prepareMdiShadowRows` 累加 ← flush 推第五条 CounterRecord）在单测射程外：它要 Renderer
 *     录制一帧。验收按债-113 原文走实机读数（同配置两次逐次相同 + 门关档恒 0），不硬凑假绿。
 *   · 「回落时 WARNING 出声」断言的是**形态**（segments 清空 + 逐条 draw 原样），文案归因
 *     靠人工读日志（KDXLogger 是进程单例，不适合在单测里劫持）。
 */
export module test_mdi_shadow_emit;
import kdxglm;

import kdxstd;
import render_list;                   // emitShadowCasters / MdiShadowEmitContext / ShadowCandidate
import frame_draw_list;               // DrawCall / MdiShadowSegment / ShadowMeshletDrawArgs
import scene_context;                 // ShadowVolume
import render_graph;  // kActiveShadowCascades（阶段 4c 自 scene_context 迁入契约分区）
import asset_table;                   // kInvalidPipelineIndex
import mdi_rows;                      // MdiShadowRow / kMdiShadowRowStride / kMdiShadowCommandBytes
import meshlet_cull_types_generated;  // schema 侧的三枚生成常量（桥的另一端）

namespace Knodax {
namespace {

constexpr uint32_t kMdiEntry = 475;   // MDI 条目下标（假值即可，被测侧只搬运）
constexpr uint32_t kClusterEntry = 77;  // N 的簇条目（混合形态的另一半）
constexpr uint32_t kOldEntry = 12;    // 全旧路径条目

/** 行表规格常量（offsetof 是**期望值侧**的独立量：编译器实查，不经任何被测代码）。 */
constexpr uint32_t kObjOff = static_cast<uint32_t>(offsetof(MdiShadowRow, objectIndex));
constexpr uint32_t kStartOff = static_cast<uint32_t>(offsetof(MdiShadowRow, clusterStart));
constexpr uint32_t kMeshGroupsOff = static_cast<uint32_t>(offsetof(MdiShadowRow, meshGroupCount));

std::array<ShadowVolume, kActiveShadowCascades> makeVolumes() {
	std::array<ShadowVolume, kActiveShadowCascades> vols{};
	for (uint32_t c = 0; c < kActiveShadowCascades; ++c) {
		vols[c].viewProj = glm::mat4(1.0f);
		vols[c].view = glm::mat4(1.0f);
		vols[c].xyRadius = 1.0f + static_cast<float>(c);
		vols[c].eyeOffset = 0.0f;
		vols[c].tMin = -1.0e6f;
		vols[c].tMax = 1.0e6f;
	}
	return vols;
}

/** 闭式可见性（期望值出处，不调 casterInShadowVolume——与 test_shadow_lod_emit 同纪律）。 */
bool visClosed(uint32_t c, float x, float r) {
	return std::abs(x) <= 1.0f + static_cast<float>(c) + r;
}

ShadowCandidate cand(uint32_t slot, float x, uint32_t oldPipeline, uint32_t meshletPipeline,
	uint32_t mdiPipeline, uint32_t clusters, uint32_t start) {
	ShadowCandidate cd;
	cd.center = glm::vec3{x, 0.0f, 0.0f};
	cd.radius = 0.5f;
	cd.objectSlot = slot;
	cd.pipeline = oldPipeline;
	cd.groups = 9u;  // 旧路径 groupCount（本文件不关心其值，占非零）
	cd.meshletPipeline = meshletPipeline;
	cd.meshletMdiPipeline = mdiPipeline;
	cd.meshletGroups = clusters;  // 选级簇数（emit 侧 ×2）
	cd.clusterStart = start;
	// ★18-B2 近级（c0）两字段与远级同值 = 出厂 `meshlet.shadow_lod_near` 缺省（继承）的形态；
	// 行表只覆盖 c1..c3，c0 走逐条支路、那里只读这两个字段（分立形态归 test_shadow_lod_emit）。
	cd.nearMeshletGroups = clusters;
	cd.nearClusterStart = start;
	return cd;
}

/** 标准候选集：A/B/C 可切（带 MDI），N 簇可切无 MDI，D 全旧。 */
std::vector<ShadowCandidate> makeCands() {
	return {
		cand(2u, 0.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),   // A
		cand(3u, 0.2f, kOldEntry, kClusterEntry, kInvalidPipelineIndex, 5u, 0u),  // N
		cand(4u, 0.4f, kOldEntry, kInvalidPipelineIndex, kInvalidPipelineIndex, 0u, 0u),  // D
		cand(5u, 2.5f, kOldEntry, kClusterEntry, kMdiEntry, 1u, 0u),  // B
		cand(9u, 4.5f, kOldEntry, kClusterEntry, kMdiEntry, 7u, 11u),  // C
	};
}

struct MdiFixture {
	std::vector<Knodax::ShadowDrawArgs> old8;
	std::vector<Knodax::ShadowMeshletDrawArgs> meshlet12;
	/// N10 P3 钉段 draw 的 push（🔴 与 meshlet12 **分开两块**，同 resize-before-loop 契约）
	std::vector<Knodax::ShadowMeshletDrawArgs> pinned12;
	std::array<std::vector<Knodax::DrawCall>, kActiveShadowCascades> out{};
	std::vector<Knodax::ShadowMeshletDrawArgs> mdiPush;
	std::vector<Knodax::MdiShadowRow> rows;
	std::vector<Knodax::MdiShadowSegment> segments;
	MdiShadowEmitContext ctx{
		.sliceRows = 12u, .slices = 2u, .frameSlot = 1u,
		.rows = &rows, .segments = &segments, .pushArgs = &mdiPush,
	};
	/// 按接缝前置把帧局部存储摆到位（resize-before-loop 是调用方契约，fixture 负责履约）。
	void prepare(uint32_t objectSlotCount) {
		old8.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
		meshlet12.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
		pinned12.resize(static_cast<size_t>(kActiveShadowCascades) * objectSlotCount);
		mdiPush.resize(kActiveShadowCascades);
	}
	void emit(std::span<const ShadowCandidate> cands, bool withCtx = true) {
		emitShadowCasters(cands, makeVolumes(), 10u, old8, meshlet12, pinned12, out,
			withCtx ? &ctx : nullptr);
	}
};

template <typename T>
const T& peek(std::span<const std::byte> bytes) {
	REQUIRE(bytes.size() == sizeof(T));
	return *reinterpret_cast<const T*>(bytes.data());
}

/// 本级联第一条 drawCount>1 的条目下标（nullopt = 该级联没有 MDI draw）。
std::optional<size_t> firstMdi(const std::vector<Knodax::DrawCall>& seg) {
	for (size_t i = 0; i < seg.size(); ++i)
		if (seg[i].drawCount > 1u)
			return i;
	return std::nullopt;
}

uint32_t countMdi(const std::vector<Knodax::DrawCall>& seg) {
	uint32_t n = 0;
	for (const auto& cd : seg)
		if (cd.drawCount > 1u)
			++n;
	return n;
}

}  // namespace

TEST_CASE("★M-1b constexpr 桥：schema 生成常量 ↔ mdi_rows 真相源") {
	// 变异红线 M8：三处拼写任何一处漂移（schema 改了 shader 没改 / mdi_rows 加字段没改
	// schema）→ 这条直接红。期望侧 = offsetof/sizeof（编译器实查），不取任何被测运行时值。
	CHECK(kMdiShadowRowStrideBytes == kMdiShadowRowStride);
	CHECK(kMdiShadowRowStrideBytes == sizeof(MdiShadowRow));
	CHECK(kMdiShadowObjectIndexByteOffset == kObjOff);
	CHECK(kMdiShadowClusterStartByteOffset == kStartOff);
	// 🔴 ★M-3T-c 新增：word[5] meshGroupCount 的字节偏移（task 拿去当 DispatchMesh 的 X）
	CHECK(kMdiShadowMeshGroupCountByteOffset == kMeshGroupsOff);
	CHECK(kMdiShadowRowStrideBytes == 24u);  // §19.2 D1 定案值（字面钉死，防「两边一起漂」）
	CHECK(kMdiShadowObjectIndexByteOffset == 12u);
	CHECK(kMdiShadowClusterStartByteOffset == 16u);
	CHECK(kMdiShadowMeshGroupCountByteOffset == 20u);  // word[5] = 行尾那枚（24−4）
	// 命令本体与步长是两个数（VUID-07088/07090 算式里不可互换）
	CHECK(kMdiShadowCommandBytes == 12u);
	CHECK(kMdiShadowCommandBytes != kMdiShadowRowStride);
}

TEST_CASE("生效档：每级联恰一条 MDI DrawCall + 同源 pair 闭式字面") {
	// 变异红线 M2/M3/M4/M9：吸收判据、pair 字段、push word0、firstRow 累加各钉在这里。
	MdiFixture f;
	f.prepare(10u);
	const auto cands = makeCands();
	f.emit(std::span<const ShadowCandidate>{cands});

	REQUIRE(f.segments.size() == 3u);  // c1..c3，c0 恒旧
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
		REQUIRE(f.out[c].size() >= 1u);
	// 每级联的 MDI 条目**恰一条**（多插 = drawn 判据短路；不插 = 分家）
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
		CHECK(countMdi(f.out[c]) == 1u);
	CHECK(countMdi(f.out[0]) == 0u);  // 🔴 c0 不进 MDI 行表（M1 的正面锚点）

	// 同源 pair = 写死字面（frameSlot 1 × sliceRows 12 + firstRow 0/3/6 → ×24）
	const uint32_t expRow[3] = {12u, 15u, 18u};
	const uint32_t expArgs[3] = {288u, 360u, 432u};
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		const auto idx = firstMdi(f.out[c]);
		REQUIRE(idx.has_value());
		const auto& call = f.out[c][*idx];
		const uint32_t i = c - 1u;
		CHECK(call.pipeline == kMdiEntry);
		CHECK(call.drawCount == 3u);            // 行数 = 可切候选数（含不可见行）
		CHECK(call.groupCount == 0u);           // MDI 下被忽略（置 0 = 没人误读旧字段）
		CHECK(call.argsOffset == expArgs[i]);   // pair.argsOffset（M3 的换位探测面）
		CHECK(static_cast<uint64_t>(call.argsOffset)
			== static_cast<uint64_t>(expRow[i]) * kMdiShadowRowStride);  // 同源不变量
		const auto& push = peek<Knodax::ShadowMeshletDrawArgs>(call.pushData);
		CHECK(push.objectIndex == expRow[i]);   // word0 = rowBase（M4：写 objectIndex 就红）
		CHECK(push.cascadeIndex == c);
		CHECK(push.clusterStart == 0u);         // reserved
	}

	// 位置 = 首个**可见**可切候选处：A(slot 2) 是级联首位候选 ⟹ MDI 在段头；
	// N（簇可切无 MDI 宿主）与 D（全旧）继续逐条（混合形态）。
	const auto idx = firstMdi(f.out[1]);
	CHECK(*idx == 0u);
	CHECK(f.out[1][1].pipeline == kClusterEntry);  // N 的簇 draw 原样
	CHECK(f.out[1][2].pipeline == kOldEntry);      // D 的旧 8B draw 原样
	CHECK(f.out[1][1].drawCount == 1u);
	CHECK(f.out[1][2].drawCount == 1u);
	CHECK(peek<Knodax::ShadowMeshletDrawArgs>(f.out[1][1].pushData).objectIndex == 3u);  // N 的槽
}

TEST_CASE("生效档：行内容 = 构建器闭式（可见 gcX=1、不可见 0；身份字段与 word[5] 照写）") {
	// 变异红线 M10：`in.visible` 恒真（剔除判据失效）→ c1/c2 的第三行 gcX 必须红。
	MdiFixture f;
	f.prepare(10u);
	const auto cands = makeCands();
	f.emit(std::span<const ShadowCandidate>{cands});
	REQUIRE(f.rows.size() == 9u);  // 3 级联 × 3 可切候选（上界口径见回落组的容量用例）

	const uint32_t expGc[3][3] = {
		{1u, 1u, 0u},   // c1：A、B 可见（各一枚 task）；C(x=4.5) 不可见
		{1u, 1u, 0u},   // c2：同上
		{1u, 1u, 1u},   // c3：全可见（4.5 ≤ 4+0.5）
	};
	// 逐行独立重推可见性（期望值出处 = visClosed + 2×簇数），行序 = 候选序（A,B,C 的 slot）
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
		for (uint32_t k = 0u; k < 3u; ++k) {
			const auto& row = f.rows[(c - 1u) * 3u + k];
			const uint32_t slot = (k == 0u) ? 2u : (k == 1u ? 5u : 9u);
			const uint32_t clusters = (k == 0u) ? 4u : (k == 1u ? 1u : 7u);
			const float x = (k == 0u) ? 0.0f : (k == 1u ? 2.5f : 4.5f);
			// 🔴 ★M-3T-c：gcX = task 数（可见 ? 1 : 0），mesh 组数（2×簇数）搬进 word[5]
			CHECK(row.groupCountX == (visClosed(c, x, 0.5f) ? 1u : 0u));
			CHECK(row.groupCountX == expGc[c - 1u][k]);
			CHECK(row.groupCountY == 1u);
			CHECK(row.groupCountZ == 1u);
			CHECK(row.objectIndex == slot);      // 身份字段照写（M-0 口径：红了能定位是哪一行）
			// 🔴 word[5] = meshletTaskCount(簇数) = 2×簇数，**与可见性无关照写**（不可见的 C 也写 14）
			CHECK(row.meshGroupCount == 2u * clusters);
		}
	// clusterStart 逐行对位（A=3、B=0、C=11 —— 不可见行也写，孔洞流语义）
	for (uint32_t c = 0u; c < 3u; ++c) {
		CHECK(f.rows[c * 3u + 0u].clusterStart == 3u);
		CHECK(f.rows[c * 3u + 1u].clusterStart == 0u);
		CHECK(f.rows[c * 3u + 2u].clusterStart == 11u);
	}
	// 段的 rows span 必须落进本帧 rows 存储（resize-before-loop：span 悬空 = 录制期 UAF）
	for (const auto& seg : f.segments) {
		REQUIRE(seg.rows.size() == 3u);
		CHECK(seg.rows.data() == f.rows.data() + seg.firstRow);
		CHECK(seg.frameSlot == 1u);
	}
}

/**
 * 债-113：`MdiShadowSegment::taskCount` = 本段 task 数（= Σ gcX）—— `mdi.tasks` 计数器的**唯一**
 * 上游读数。它存在的意义是「★M-3T-c 的头条收益（每级联 4724 → 1530）会不会静默回退」，
 * 所以这一格必须有牙：搬错锚（行数 / mesh 组数之和 / 干脆没搬）都要红。
 * 期望值出处 = 文件头闭式可见集手算（A 恒可见、B 全可见、C 仅 c3）⟹ 2 / 2 / 3，
 * 🔴 不读 `sumGroupCountX`（那是被测锚，抄进期望 = 断言被测码自己）。
 */
TEST_CASE("债-113：段 taskCount = Σ gcX 闭式（2/2/3），全不可见档 = 0 而行数照旧") {
	// 变异红线 M11 `.taskCount = table->rows.size()`（行数当 task 数）→ 本用例红（c1/c2 是 3≠2）
	// 变异红线 M12 `.taskCount = table->sumMeshGroupCount`（搬错锚 = 2×簇数之和 24/24/44）→ 红
	// 变异红线 M13 `.taskCount` 不搬（默认 0）→ 红（第一段就红，且第二段以下不再 REQUIRE 挡路）
	MdiFixture f;
	f.prepare(10u);
	const auto cands = makeCands();
	f.emit(std::span<const ShadowCandidate>{cands});
	REQUIRE(f.segments.size() == 3u);
	const uint32_t expTasks[3] = {2u, 2u, 3u};  // c1/c2 各少一枚（C 不可见）、c3 全可见
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		const auto& seg = f.segments[c - 1u];
		CHECK(seg.taskCount == expTasks[c - 1u]);
		CHECK(seg.rowCount == 3u);
		CHECK(seg.taskCount <= seg.rowCount);  // 逐行 gcX ≤ 1（不变量 4）⟹ task 数不超行数
		// 锚与行数组对账：期望侧**独立**从 seg.rows 重算一遍（不是把锚抄一遍）
		uint32_t sum = 0u;
		for (const auto& row : seg.rows)
			sum += row.groupCountX;
		CHECK(seg.taskCount == sum);
	}
	// 🔴 c1/c2 有一枚不可见行 ⟹ task 数**严格小于**行数。这一格是「把 rowCount 当 taskCount」
	// 唯一的信号来源：c3 两数相等（3=3）⟹ 只钉 c3 的写法对 M11 完全失明（同 test_mdi_rows
	// 「弱化不只测删除」那条：判据要落在两个候选值不重合的输入上）。
	CHECK(f.segments[0].taskCount < f.segments[0].rowCount);
	CHECK(f.segments[1].taskCount < f.segments[1].rowCount);

	// 全不可见档（孔洞流）：行数照旧 3、task 数归零 —— 门关/零 task 形态的单元级锚点
	MdiFixture far;
	far.prepare(10u);
	std::vector<ShadowCandidate> away = {
		cand(2u, 100.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),
		cand(5u, -100.0f, kOldEntry, kClusterEntry, kMdiEntry, 1u, 0u),
		cand(9u, 100.0f, kOldEntry, kClusterEntry, kMdiEntry, 7u, 11u),
	};
	far.emit(std::span<const ShadowCandidate>{away});
	REQUIRE(far.segments.size() == 3u);
	for (const auto& seg : far.segments) {
		CHECK(seg.taskCount == 0u);
		CHECK(seg.rowCount == 3u);  // 行不压紧（行序 = 候选序），归零的只有 task 数
	}
}

TEST_CASE("生效档：行序 = 候选序（打乱输入必须跟着变，别只钉聚合量）") {
	MdiFixture f;
	f.prepare(10u);
	std::vector<ShadowCandidate> shuffled = {
		cand(5u, 2.5f, kOldEntry, kClusterEntry, kMdiEntry, 1u, 0u),   // B 先
		cand(2u, 0.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),   // A
		cand(9u, 4.5f, kOldEntry, kClusterEntry, kMdiEntry, 7u, 11u),  // C
	};
	f.emit(std::span<const ShadowCandidate>{shuffled});
	REQUIRE(f.rows.size() == 9u);
	for (uint32_t c = 0u; c < 3u; ++c) {
		CHECK(f.rows[c * 3u + 0u].objectIndex == 5u);   // 行 0 跟着候选序走
		CHECK(f.rows[c * 3u + 1u].objectIndex == 2u);
		CHECK(f.rows[c * 3u + 2u].objectIndex == 9u);
	}
	// MDI draw 位置 = 首个可见可切候选 = B（B 在 c1 可见）→ 仍在 A 之前（段头）
	REQUIRE(firstMdi(f.out[1]).has_value());
	CHECK(*firstMdi(f.out[1]) == 0u);
}

TEST_CASE("生效档：全不可见级联 = 孔洞流照发一条（段尾），gcX 全 0") {
	// 变异红线 M5：段尾补发循环摘掉 → 本用例的 drawCount>1 条目消失 = 红。
	MdiFixture f;
	f.prepare(10u);
	std::vector<ShadowCandidate> far = {
		cand(2u, 100.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),
		cand(5u, -100.0f, kOldEntry, kClusterEntry, kMdiEntry, 1u, 0u),
		cand(9u, 100.0f, kOldEntry, kClusterEntry, kMdiEntry, 7u, 11u),
	};
	f.emit(std::span<const ShadowCandidate>{far});
	REQUIRE(f.segments.size() == 3u);
	CHECK(f.rows.size() == 9u);
	for (const auto& row : f.rows) {
		CHECK(row.groupCountX == 0u);  // 全空转行（身份字段照写，前面用例钉的是形态）
		// 🔴 ★M-3T-c：全不可见 ⟹ Σ task = 0，但 word[5]（2×簇数：8/2/14）**照写**——
		// 「与可见性无关」在这一格钉死（若实现把不可见行的 word[5] 清零，这里红）
		CHECK(row.meshGroupCount != 0u);
	}
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		REQUIRE(countMdi(f.out[c]) == 1u);
		CHECK(*firstMdi(f.out[c]) == f.out[c].size() - 1u);  // 挂在**段尾**
		CHECK(f.out[c][*firstMdi(f.out[c])].drawCount == 3u);
	}
	CHECK(f.out[0].empty());  // 级联 0 无可见候选、也恒不走 MDI
}

TEST_CASE("回落组：五种不过的形态 = segments 清空 + 零 drawCount>1（不静默半切）") {
	// 各档共用：逐条形态必须原样存在（回落 ≠ 不画）。
	const auto legacyOk = [](auto& f) {
		CHECK(f.segments.empty());
		CHECK(f.rows.empty());
		for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
			CHECK(countMdi(f.out[c]) == 0u);
	};
	// ① 可切 < 2（M7）
	{
		MdiFixture f;
		f.prepare(10u);
		std::vector<ShadowCandidate> one = {
			cand(2u, 0.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),
			cand(4u, 0.4f, kOldEntry, kInvalidPipelineIndex, kInvalidPipelineIndex, 0u, 0u),
		};
		f.emit(std::span<const ShadowCandidate>{one});
		legacyOk(f);
		CHECK(f.out[1][0].pipeline == kClusterEntry);  // 唯一可切候选回到逐条簇 draw
		CHECK(f.out[1][0].groupCount == 8u);
	}
	// ② 条目不一致（全场景 1 条目不变式破 = 烘焙分家）
	{
		MdiFixture f;
		f.prepare(10u);
		std::vector<ShadowCandidate> split = {
			cand(2u, 0.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),
			cand(5u, 2.5f, kOldEntry, kClusterEntry, kMdiEntry + 1u, 1u, 0u),
		};
		f.emit(std::span<const ShadowCandidate>{split});
		legacyOk(f);
	}
	// ③ 容量不足：rows 3 × cascades 3 = 9 > sliceRows 8（M6 的容量半边）
	{
		MdiFixture f;
		f.ctx.sliceRows = 8u;
		f.prepare(10u);
		f.emit(std::span<const ShadowCandidate>{makeCands()});
		legacyOk(f);
	}
	// ④ 轮转前提：frameSlot 2 ≥ slices 2（雷 3 采集期预检）
	{
		MdiFixture f;
		f.ctx.frameSlot = 2u;
		f.prepare(10u);
		f.emit(std::span<const ShadowCandidate>{makeCands()});
		legacyOk(f);
	}
	// ⑤ pushArgs 没先 resize（span 悬空红线同族）
	{
		MdiFixture f;
		f.old8.resize(static_cast<size_t>(kActiveShadowCascades) * 10u);
		f.meshlet12.resize(static_cast<size_t>(kActiveShadowCascades) * 10u);
		f.mdiPush.resize(1u);  // 破契约：少于级联数
		f.emit(std::span<const ShadowCandidate>{makeCands()});
		legacyOk(f);
	}
	// ⑥ 反向对照（「没触发」与「坏掉了」之分）：同样候选，**不传 ctx** → 逐条原样、零段
	{
		MdiFixture f;
		f.prepare(10u);
		f.emit(std::span<const ShadowCandidate>{makeCands()}, false);
		legacyOk(f);
		uint32_t clusterDraws = 0;
		for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
			for (const auto& call : f.out[c])
				if (call.pipeline == kClusterEntry)
					++clusterDraws;
		CHECK(clusterDraws > 0u);  // A/B/C 逐条簇 draw 还在（门关 = 今天的形态）
	}
}

TEST_CASE("两帧轮转：frameSlot 0 的第二帧 pair 数字 = 闭式另一半") {
	// 同源 pair 的另一半（argsOffset 落在**偏移**不在句柄，§19.5）：slot 0 时
	// rowBase = 0×12+firstRow = 0/3/6、argsOffset = 0/72/144。
	MdiFixture f;
	f.ctx.frameSlot = 0u;
	f.prepare(10u);
	const auto cands = makeCands();
	f.emit(std::span<const ShadowCandidate>{cands});
	REQUIRE(f.segments.size() == 3u);
	const uint32_t expRow[3] = {0u, 3u, 6u};
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		const auto idx = firstMdi(f.out[c]);
		REQUIRE(idx.has_value());
		CHECK(f.out[c][*idx].argsOffset == expRow[c - 1u] * kMdiShadowRowStride);
		CHECK(peek<Knodax::ShadowMeshletDrawArgs>(f.out[c][*idx].pushData).objectIndex == expRow[c - 1u]);
		CHECK(f.segments[c - 1u].loc.rowBase == expRow[c - 1u]);
		CHECK(f.segments[c - 1u].loc.argsOffset == expRow[c - 1u] * kMdiShadowRowStride);
		// 段的 pair 与 draw 的字段**同一次产出**：两处必须一字不差
		CHECK(f.out[c][*idx].argsOffset
			== static_cast<uint32_t>(f.segments[c - 1u].loc.argsOffset));
	}
}

// ─── N10 P3 钉段行（行照发、texel 门只决定它的 gcX）─────────────────────────────

/** 给一条候选挂上钉段（其余字段原样）。 */
ShadowCandidate withPin(ShadowCandidate cd, uint32_t start, uint32_t count, float radius,
	float worldScale) {
	cd.pinnedStart = start;
	cd.pinnedCount = count;
	cd.pinnedRadius = radius;
	cd.pinnedWorldScale = worldScale;
	return cd;
}

/** 标准候选集 + 给 A（slot 2）挂钉段。 */
std::vector<ShadowCandidate> makePinnedCands(float pinRadius, float worldScale,
	uint32_t pinCount = 2u, uint32_t pinStart = 17u) {
	auto cands = makeCands();
	for (auto& cd : cands)
		if (cd.objectSlot == 2u)
			cd = withPin(cd, pinStart, pinCount, pinRadius, worldScale);
	return cands;
}

TEST_CASE("N10 P3 生效档：钉段**多占一行**（行序 = 候选序展开序），字段与逐条形态同式") {
	// 直径 = 2·1.0·1.0 = 2 世界米，最粗一级纹素 = 2·4/1024 ≈ 7.8e-3 ⟹ 三级联全过门。
	MdiFixture f;
	f.ctx.sliceRows = 12u;  // 3 主行 + 1 钉段行 = 4 × 3 段 = 12（恰好容得下，见容量那条）
	f.prepare(10u);
	const auto cands = makePinnedCands(1.0f, 1.0f);
	f.emit(std::span<const ShadowCandidate> { cands });

	REQUIRE(f.rows.size() == 12u);  // 变异红线 P1：scanGate 漏加钉段行 → 行数与段落点全乱
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		INFO("c" << c);
		const auto base = (c - 1u) * 4u;
		// 行序：A 主、A 钉、B 主、C 主（钉段行**紧跟其主行**，不排到段尾）
		CHECK(f.rows[base + 0u].objectIndex == 2u);
		CHECK(f.rows[base + 1u].objectIndex == 2u);
		CHECK(f.rows[base + 2u].objectIndex == 5u);
		CHECK(f.rows[base + 3u].objectIndex == 9u);
		// 钉段行的两个字段：clusterStart 换成钉段的、mesh 组数换成钉段簇数的 ×2
		CHECK(f.rows[base + 0u].clusterStart == 3u);   // A 主条
		CHECK(f.rows[base + 1u].clusterStart == 17u);  // A 钉段（与主条刻意不同值）
		CHECK(f.rows[base + 1u].meshGroupCount == 2u * 2u);
		// 可见性：A 在三级联都可见（x=0），钉段行同判据同结果
		CHECK(f.rows[base + 1u].groupCountX == 1u);
		CHECK(f.segments[c - 1u].rowCount == 4u);
		CHECK(f.segments[c - 1u].firstRow == (c - 1u) * 4u);  // 每段等长（布局假设的前提）
		// task 数锚 = ΣgcX：A 主 + A 钉 + B 主 = 3；C(x=4.5) 在 c1/c2 不可见、c3 可见 → 4
		// （期望值出处 = 文件头的闭式 visClosed，不读被测锚）
		CHECK(f.segments[c - 1u].taskCount == (c <= 2u ? 3u : 4u));
	}
}

TEST_CASE("N10 P3 生效档：texel 门不过 → 钉段行**照发**但 gcX=0（行表布局不随门变）") {
	// 为什么行不删：`firstRow += rowsPerCascade` 与载体 sliceRows 的闭式都假设每段等长，
	// 而 texel 门是**逐级联**的 —— 按门加减行数会让每段不等（→ mdiScanGate 注释）。
	MdiFixture f;
	f.ctx.sliceRows = 12u;
	f.prepare(10u);
	const auto cands = makePinnedCands(1e-4f, 1.0f);  // 直径 2e-4 < 最细一级纹素 3.9e-3
	f.emit(std::span<const ShadowCandidate> { cands });
	REQUIRE(f.rows.size() == 12u);
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		const auto base = (c - 1u) * 4u;
		CHECK(f.rows[base + 1u].groupCountX == 0u);      // 空转行（身份字段照写）
		CHECK(f.rows[base + 1u].clusterStart == 17u);    // 内容仍是钉段的（只是不 dispatch）
		CHECK(f.rows[base + 1u].meshGroupCount == 4u);   // word[5] 与可见性无关照写（M-3T-c 口径）
		CHECK(f.rows[base + 0u].groupCountX == 1u);      // 主行不受影响
		// ΣgcX 少掉钉段那一枚；C(x=4.5) 在 c1/c2 本就不可见（闭式见文件头 visClosed）
		CHECK(f.segments[c - 1u].taskCount == (c <= 2u ? 2u : 3u));
	}
}

TEST_CASE("N10 P3 生效档：容量闸门把钉段行**算进去**（少算 = 静默越界写进下一帧槽）") {
	// 载体容量锚（wireMeshletShadowArgs）与本处 rowsPerCascade 必须同式：这条钉的是
	// "scanGate 侧算上了钉段行"。若 scanGate 漏加，3 主行 × 3 = 9 ≤ 11 → 不回落 → 实际写
	// 12 行越界踩进下一帧槽（录制期 upload 会拒，但 DrawCall 已发出 = 雷 3 的形态）。
	MdiFixture f;
	f.ctx.sliceRows = 11u;  // 4 × 3 = 12 > 11 ⟹ 必须回落
	f.prepare(10u);
	const auto cands = makePinnedCands(1.0f, 1.0f);
	f.emit(std::span<const ShadowCandidate> { cands });
	CHECK(f.segments.empty());
	CHECK(f.rows.empty());
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
		CHECK(countMdi(f.out[c]) == 0u);  // 回落 = 逐条形态原样画（不静默半切）
	// 阳性对照：同一批候选，容量给够 12 就不回落（区分"回落了"与"根本没生效"）
	MdiFixture ok;
	ok.ctx.sliceRows = 12u;
	ok.prepare(10u);
	ok.emit(std::span<const ShadowCandidate> { cands });
	CHECK(ok.segments.size() == 3u);
}

TEST_CASE("N10 P3 生效档：无钉段候选的形态与 P2 逐条同（行数/落点/同源 pair 一字不动）") {
	// 门关逐位不变在 MDI 侧的形状证据：钉段四字段全 0 时，行表与 ★M-1b 的闭式完全一致。
	MdiFixture f;
	f.prepare(10u);
	const auto cands = makeCands();  // 全部无钉段
	f.emit(std::span<const ShadowCandidate> { cands });
	REQUIRE(f.rows.size() == 9u);
	const uint32_t expRow[3] = { 0u, 3u, 6u };
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c) {
		CHECK(f.segments[c - 1u].firstRow == expRow[c - 1u]);
		CHECK(f.segments[c - 1u].rowCount == 3u);
	}
}

// ─── 容量闭式与不等式方向（第三步审计落成的单测）─────────────────────────────

/**
 * 行表容量的**不等式方向**审计（2026-10-20 MDI hang 归因批）。
 *
 * 要证的命题（写成闭式才谈得上"方向"）：
 *   需求 demand = (S + P) × C，  容量 capacity = sliceRows，  必须 demand ≤ capacity
 *   S = 可切候选数（meshletPipeline 与 meshletMdiPipeline 都有效）
 *   P = 其中带钉段的候选数（pinnedCount > 0；N10 P3 起每带钉段候选多占一行）
 *   C = kActiveShadowCascades − 1（c0 不进行表）
 * 反方向的后果不是崩溃而是**读未写过的行**：行数组按 sliceRows 分配，段与段在帧槽内首尾相接，
 * 一旦某段越出自己的格子，GPU 读到的是相邻段/上一帧的残留 24B，其中 groupCountX 是任意值
 * ⟹ DispatchMesh 一个天文数字 ⟹ CP 跑到天荒地老 = `ring gfx_0.0.0 timeout`。
 * 所以本用例钉三件事：① 行数**恰等于**闭式（不是"≤"，等号才说明 reserve 够、span 不会因
 * realloc 悬空）；② 各段区间两两不重叠且都落在 sliceRows 内；③ 边界——容量给到刚好时不回落、
 * 少一行时必须回落（回落方向错了就是"宁可越界也要画"）。
 */
TEST_CASE("容量闭式：行数 == (S+P)×C 恰等，段区间互不重叠且 ≤ sliceRows，边界两侧各半") {
	constexpr uint32_t C = kActiveShadowCascades - 1u;
	// 手搭一批混合候选：可切+MDI / 可切无 MDI 宿主 / 不可切 / 带钉段
	std::vector<ShadowCandidate> cands = {
		cand(2u, 0.0f, kOldEntry, kClusterEntry, kMdiEntry, 4u, 3u),
		cand(3u, 0.2f, kOldEntry, kClusterEntry, kInvalidPipelineIndex, 5u, 0u),
		cand(4u, 0.4f, kOldEntry, kInvalidPipelineIndex, kInvalidPipelineIndex, 0u, 0u),
		cand(5u, 2.5f, kOldEntry, kClusterEntry, kMdiEntry, 1u, 0u),
		cand(9u, 4.5f, kOldEntry, kClusterEntry, kMdiEntry, 7u, 11u),
	};
	cands[0] = withPin(cands[0], 17u, 2u, 1.0f, 1.0f);  // A 带钉段
	cands[2] = withPin(cands[2], 5u, 3u, 1.0f, 1.0f);   // D 带钉段但**不可切**（不该占行）

	// 🔴 期望值独立重推（不调 mdiScanGate，它就是被测对象）。手写循环而不是
	// std::ranges::count_if——本文件 GMF 只有 doctest，ranges 算法要真 STL 头（modules 坑）。
	auto switchable = [](const ShadowCandidate& cd) {
		return cd.meshletPipeline != kInvalidPipelineIndex
		    && cd.meshletMdiPipeline != kInvalidPipelineIndex;
	};
	uint32_t S = 0, P = 0;
	for (const auto& cd : cands) {
		if (!switchable(cd))
			continue;
		++S;
		P += cd.pinnedCount > 0u ? 1u : 0u;
	}
	const uint32_t perCascade = S + P;
	CHECK(S == 3u);   // A、B、C（N 无 MDI 宿主、D 不可切都不算）
	CHECK(P == 1u);   // 只有 A；D 的钉段被"不可切 = 无处可发"挡在 collect 侧

	MdiFixture f;
	f.ctx.sliceRows = perCascade * C;  // 刚好等于需求 = 最紧的合法容量（等号必须放行）
	f.prepare(10u);
	f.emit(std::span<const ShadowCandidate> { cands });

	REQUIRE(f.segments.size() == C);
	CHECK(f.rows.size() == perCascade * C);  // 恰等：多一行少一行都说明两侧判据分叉了
	for (const auto& seg : f.segments) {
		CHECK(seg.rowCount == perCascade);
		// ② 段区间落在帧槽内（越界 = 踩进下一帧槽，录制期 upload 会拒但 draw 已发出）
		CHECK(seg.firstRow + seg.rowCount <= f.ctx.sliceRows);
		// span 必须真指进本帧 rows（realloc 过一次就指到旧缓冲 = 本次审计的头号嫌疑形态）
		CHECK(seg.rows.data() == f.rows.data() + seg.firstRow);
		CHECK(seg.rows.size() == seg.rowCount);
	}
	// ② 两两不重叠（段 i 的起点必须恰是段 i-1 的终点 = 首尾相接无缝无叠）
	for (size_t i = 0; i < f.segments.size(); ++i)
		CHECK(f.segments[i].firstRow == static_cast<uint32_t>(i) * perCascade);

	// ③ 边界另一侧：少一行就必须整体回落（"宁可越界也要画"是这里唯一不可接受的失败形态）
	MdiFixture tight;
	tight.ctx.sliceRows = perCascade * C - 1u;
	tight.prepare(10u);
	tight.emit(std::span<const ShadowCandidate> { cands });
	CHECK(tight.segments.empty());
	CHECK(tight.rows.empty());
	for (uint32_t c = 1u; c < kActiveShadowCascades; ++c)
		CHECK(countMdi(tight.out[c]) == 0u);
}

/**
 * 跨帧容量稳定性：行数组的容量在帧间**只增不减**（`clear()` 不缩容），所以第二帧的
 * `reserve` 不会 realloc ⟹ 第一帧留下的 span 语义不会被静默改写。
 * 这条钉的是"同一进程内换一批候选"的形态：需求变大时靠 reserve 扩容（发生在任何 span
 * 发出之前，安全），需求变小时复用旧容量（也安全）。
 */
TEST_CASE("跨帧复用：连续两帧 emit，行存储不 realloc 且第二帧的段仍指进当前缓冲") {
	MdiFixture f;
	f.prepare(10u);
	const auto small = makeCands();
	f.emit(std::span<const ShadowCandidate> { small });
	const auto* firstData = f.rows.data();
	const size_t firstCap = f.rows.capacity();

	f.emit(std::span<const ShadowCandidate> { small });  // 同规模第二帧
	CHECK(f.rows.data() == firstData);            // 没换缓冲 = 第一帧的 span 也没悬空
	CHECK(f.rows.capacity() == firstCap);
	CHECK(f.rows.size() == 9u);  // 3 可切 × 3 段（makeCands 无钉段，与既有闭式一致）
	for (const auto& seg : f.segments)
		CHECK(seg.rows.data() == f.rows.data() + seg.firstRow);
}

}  // namespace Knodax
