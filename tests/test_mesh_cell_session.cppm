module;
#include <doctest/doctest.h>
#include <filesystem>        // 保存测试临时目录（GMF 例外清单成员）
#include <fstream>           // 保存/读回文件
#include <initializer_list>  // modules 环境坑：initializer_list 不随 import 带进来
/**
 * test_mesh_cell_session —— CellMap 会话层的判据（kdxgame，纯 CPU）。
 *
 * ## 失效形态（全都不崩，只是发布/撤销悄悄错一格或错一版）
 * 撤销复用旧发布序号 ⇒ 引擎按"最大序号"把回退当过期丢弃；被拒/无变化的编辑也发布
 * ⇒ 通道多一版、Ctrl+Z 像卡住；新编辑不清重做分支 ⇒ Ctrl+Y 写回废弃分支；自动 id
 * 在显式冲突时乱改 id ⇒ 作者写的编号不生效。旋转后足迹交换可能越界或撞邻居，跳过
 * 预检就会把坏摆放塞进 doc。这些错必须靠"先钉序号/栈深/字段哨兵，再断言变化"抓住。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  M1 `addPlacement` 不自动分配 id → 「自动 id 从 1 起」红。
 *  M2 被拒路径也 commit/发布 → 「显式重复 id 拒绝且不发布（先钉 gen）」红。
 *  M3 `undo` 写 after 而不是 before → 「undo 逐字段回到原 doc」红。
 *  M4 新编辑不清 redoStack → 「新编辑截断重做分支」红。
 *  M5 无变化/空命令也 publish → 「无变化不领序号」红。
 *  M6 `applyOnePlacement` 跳过 `checkPlacement` 的保留值/字段检查 → 「id 保留值拒绝」红；
 *     bounds/overlap 部分由 `commit` 的派生列重建兜底，单删它不会红——旋转后的越界/重叠
 *     拒绝因此由 rebuild 承重，不靠 session 预检（实测：删掉三处调用，只有 id 保留值用例红）。
 *  M7 `fitPlacement` 写死 scale=1.0 → 「适配占格算出 0.30」红。
 *  M8 `apply` 混合命令的 cell 通道丢失 → 「混合命令 undo 全撤」红。
 *  M9 撤销/重做复用旧序号 → 「发布序号单调」红。
 *  M10 `publish` 不更新 currentHash → 「编辑后 dirty=true / currentHash 变化」红。
 *  M11 `saveToFile` 成功不更新 savedHash（或失败也更新）→ 「保存干净 / 保存失败不改保存点」红。
 *  M12 `create` 的 savedHash 直接由原始文本/不规范化算或不同初始化为当前摘要 →
 *      「加载非规范文本仍干净 / create 即干净」红。
 *  M13 `undo` 回保存点后 dirty 仍 true（哈希不复原）→ 「撤销回保存点干净」红。
 *  M14 `addPortal` 不自动分配 id / 拒绝路径也发布 → 「portal add 自动 id」「冲突拒绝不发布」红。
 *  M15 `patchStyle` 漏 camera 合并 → 「camera 整段替换」红。
 *  M16 `setPlacementScript` 同值也发布 → 「script 同值不领序号」红。
 *  M17 `addLink` 不查重复 / `removeLink` 不查存在 → 「link 重复拒绝」「remove 不存在」红。
 *
 * ## 期望值出处
 * 序号从 1 起、每笔成功编辑/撤销/重做 +1（对齐旧会话 的发布语义）；
 * 适配值 = min(2*0.33/2.2, 3*0.33/3.2) = 0.30（研究文档 §3.2）；payload 用真实的
 * parseLuaConfig + parseCellMap 还原，不手抄序列化格式。
 */
export module test_mesh_cell_session;

import kdxstd;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_cell_map_doc;
import mesh_cell_edit;
import mesh_placement_tool;
import mesh_cell_session;
import editor_channel;
import lua_config;

namespace Knodax {
namespace {

constexpr uint8_t kLevelBit = static_cast<uint8_t>(CellChannel::Level);

/** 4×4、unit=0.33、层号按 2×2 区块递增的合法基底（无摆放）。 */
CellMap baseMap() {
	CellMap map = makeCellMap(4, 4, 0.33);
	map.level.assign({1, 1, 2, 2,
		              1, 1, 2, 2,
		              3, 3, 4, 4,
		              3, 3, 4, 4});
	map.flags.assign(16, cell_flags::Walkable);
	map.terrain.assign(16, 7);
	return map;
}

/** 一枚摆放在 (x,z)、占 w×d 格、id 显式给定的夹具。 */
Placement placed(uint32_t id, uint32_t x, uint32_t z, uint16_t w = 1, uint16_t d = 1) {
	Placement p;
	p.id = id;
	p.asset = 7;
	p.cellX = x;
	p.cellZ = z;
	p.width = w;
	p.depth = d;
	p.level = 1;
	return p;
}

CellMapSession makeSession() {
	auto session = CellMapSession::create(baseMap());
	REQUIRE(session.has_value());
	return std::move(*session);
}

CellMapSession sessionWith(std::vector<Placement> placements) {
	CellMap map = baseMap();
	map.placements = std::move(placements);
	REQUIRE(rebuildPlacementColumn(map).has_value());  // 派生列也是 doc 的一部分
	auto session = CellMapSession::create(std::move(map));
	REQUIRE(session.has_value());
	return std::move(*session);
}

/** payload 走引擎侧同一条路还原（Lua VM + parseCellMap）。 */
CellMap parsePayload(std::string_view payload) {
	auto table = parseLuaConfig(payload, "test_mesh_cell_session");
	REQUIRE(table.has_value());
	auto map = parseCellMap(*table);
	REQUIRE(map.has_value());
	return *map;
}

/** 发布出来的快照必须能往返成当前 doc。 */
void checkRoundTrip(const DocSnapshot& snapshot, const CellMap& doc) {
	CHECK(parsePayload(snapshot.payload) == doc);
}

/** 独立临时目录（构造重建、析构删除）；tag 唯一 = 用例互不踩。 */
class TempDir {
  public:
	explicit TempDir(std::string_view tag)
	: path_(std::filesystem::temp_directory_path() / ("kdx_session_" + std::string(tag))) {
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
		std::filesystem::create_directories(path_, ec);
	}
	TempDir(const TempDir&) = delete;
	TempDir& operator=(const TempDir&) = delete;
	~TempDir() {
		std::error_code ec;
		std::filesystem::remove_all(path_, ec);
	}
	[[nodiscard]] std::filesystem::path file(std::string_view name) const {
		return path_ / std::string{name};
	}

  private:
	std::filesystem::path path_;
};

/** 读文件全文；读不到 = FAIL。 */
std::string readTextFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open())
		FAIL("读不到文件：" << path.string());
	return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

}  // namespace

TEST_CASE("mesh_cell_session：create 校验、首版 gen=1、payload 往返、空栈初值") {
	CellMapSession session = makeSession();
	CHECK(session.lastGeneration() == 0u);  // 阳性锚点：发布前先钉 0
	const auto firstOpt = session.initialSnapshot();
	REQUIRE(firstOpt.has_value());
	const DocSnapshot first = *firstOpt;
	CHECK(first.generation == 1u);
	CHECK(session.lastGeneration() == 1u);
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 0u);
	CHECK(session.doc() == baseMap());
	checkRoundTrip(first, session.doc());

	CellMap bad = baseMap();
	bad.placement[0] = 1;  // 派生列漂移
	const auto rejected = CellMapSession::create(std::move(bad));
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().find("派生列不一致") != std::string::npos);
}

TEST_CASE("mesh_cell_session：add 自动分配 id、undo/redo 逐字段还原、payload 往返") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	CHECK(session.lastGeneration() == 1u);  // 阳性锚点先钉
	Placement p = placed(0, 0, 0);
	p.scale = 1.25;
	Placement expected = placed(1, 0, 0);
	expected.scale = 1.25;
	const auto added = session.addPlacement(p);
	REQUIRE(added.has_value());
	CHECK(added->generation == 2u);
	REQUIRE(session.doc().placements.size() == 1u);
	CHECK(session.doc().placements[0].id == 1u);  // M1：不分配会红
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.doc().placement[session.doc().index(0, 0)] == 1u);
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);
	checkRoundTrip(*added, session.doc());

	const auto undone = session.undo();
	REQUIRE(undone.has_value());
	CHECK(undone->generation == 3u);
	CHECK(session.doc() == baseMap());  // M3：写回 after 会红
	CHECK(session.undoDepth() == 0u);
	CHECK(session.redoDepth() == 1u);
	checkRoundTrip(*undone, session.doc());
	const auto redone = session.redo();
	REQUIRE(redone.has_value());
	CHECK(redone->generation == 4u);
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.undoDepth() == 1u);
	CHECK(session.redoDepth() == 0u);
	checkRoundTrip(*redone, session.doc());
}

TEST_CASE("mesh_cell_session：显式重复 id 拒绝且不发布、新编辑截断重做分支") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());  // 自动 id=1
	const CellMap beforeReject = session.doc();
	const uint64_t genBefore = session.lastGeneration();  // 阳性锚点
	const size_t undoBefore = session.undoDepth();

	CHECK(!session.addPlacement(placed(1, 2, 2)).has_value());  // M2：显式 id 冲突
	CHECK(session.lastGeneration() == genBefore);
	CHECK(session.undoDepth() == undoBefore);
	CHECK(session.doc() == beforeReject);

	REQUIRE(session.undo().has_value());  // 留下一条重做分支
	REQUIRE(session.redoDepth() == 1u);
	const uint64_t genAfterUndo = session.lastGeneration();
	REQUIRE(session.addPlacement(placed(0, 2, 2)).has_value());  // 新编辑（id 1 已空出）
	CHECK(session.redoDepth() == 0u);  // M4
	CHECK(session.lastGeneration() == genAfterUndo + 1u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
}

TEST_CASE("mesh_cell_session：move 只改坐标、越界/重叠拒绝且精确撤销") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	Placement expected = placed(1, 2, 2);
	expected.scale = 1.0;
	expected.yaw = 0;
	const auto moved = session.movePlacement(1, 2, 2);
	REQUIRE(moved.has_value());
	CHECK(session.doc().placements[0] == expected);
	CHECK(session.doc().placement[session.doc().index(2, 2)] == 1u);
	CHECK(session.doc().placement[session.doc().index(0, 0)] == kNoPlacement);
	checkRoundTrip(*moved, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.movePlacement(1, 4, 0).has_value());  // 越界
	CHECK(!session.movePlacement(1, 2, 2).has_value());  // 同值
	CHECK(!session.movePlacement(99, 1, 1).has_value());  // 不存在
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0] == placed(1, 0, 0));

	CellMapSession clash = sessionWith({placed(1, 1, 0), placed(2, 2, 2)});
	(void)clash.initialSnapshot();
	const uint64_t clashGen = clash.lastGeneration();
	CHECK(!clash.movePlacement(1, 2, 2).has_value());  // 目标格有 id=2
	CHECK(clash.lastGeneration() == clashGen);
}

TEST_CASE("mesh_cell_session：rotate 按 90° 步进、足迹交换后越界/重叠拒绝") {
	CellMapSession session = sessionWith({placed(1, 0, 0, 2, 1), placed(2, 3, 3)});
	(void)session.initialSnapshot();
	const auto rotated = session.rotatePlacement(1, 1);
	REQUIRE(rotated.has_value());
	CHECK(session.doc().placements[0].yaw == 90u);
	CHECK(footprintOf(session.doc().placements[0]) ==
		CellRect{.x = 0, .z = 0, .width = 1, .depth = 2});
	checkRoundTrip(*rotated, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.rotatePlacement(1, 4).has_value());  // 4 步 = 无变化
	CHECK(!session.rotatePlacement(1, 0).has_value());
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].yaw == 0u);

	CellMapSession edge = sessionWith({placed(1, 0, 3, 2, 1)});  // 旋转后 z=3+2 越界
	(void)edge.initialSnapshot();
	const uint64_t edgeGen = edge.lastGeneration();
	CHECK(!edge.rotatePlacement(1, 1).has_value());  // M6
	CHECK(edge.lastGeneration() == edgeGen);
	CellMapSession clash = sessionWith({placed(1, 1, 0, 2, 1), placed(2, 1, 1)});
	(void)clash.initialSnapshot();
	CHECK(!clash.rotatePlacement(1, 1).has_value());  // 旋转后踩到 id=2
}

TEST_CASE("mesh_cell_session：setLevel / setScale clamp 与无变化不发布") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	const auto leveled = session.setPlacementLevel(1, 200);
	REQUIRE(leveled.has_value());
	CHECK(session.doc().placements[0].level == 200u);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].level == 1u);

	REQUIRE(session.setPlacementScale(1, 5.0).has_value());
	CHECK(session.doc().placements[0].scale == 5.0);
	REQUIRE(session.setPlacementScale(1, 0.001).has_value());
	CHECK(session.doc().placements[0].scale == kMinPlacementScale);
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.setPlacementScale(1, kMinPlacementScale).has_value());  // clamp 后同值
	CHECK(!session.setPlacementScale(1, 0.0).has_value());
	CHECK(!session.setPlacementScale(1, std::numeric_limits<double>::quiet_NaN()).has_value());
	CHECK(session.lastGeneration() == genBefore);  // M5
	CHECK(session.undoDepth() == 3u);  // add + setScale5 + setScale0.01（setLevel 已撤销）
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].scale == 5.0);
	CHECK(session.undoDepth() == 2u);
}

TEST_CASE("mesh_cell_session：fitPlacement 用当前足迹与 unitMeters，反向输入不发布") {
	CellMapSession session = sessionWith({placed(1, 0, 0, 2, 3)});
	(void)session.initialSnapshot();
	const PlacementBounds asset{.width = 2.2, .depth = 3.2, .height = 4.0};
	const auto fitted = session.fitPlacement(1, asset);
	REQUIRE(fitted.has_value());
	CHECK(session.doc().placements[0].scale == doctest::Approx(0.30));  // M7
	CHECK(session.doc().placements[0].width == 2u);  // 缩放不改 footprint
	checkRoundTrip(*fitted, session.doc());
	const uint64_t genBefore = session.lastGeneration();
	CHECK(!session.fitPlacement(1, PlacementBounds{.width = 0.0}).has_value());
	CHECK(!session.fitPlacement(99, asset).has_value());
	CHECK(session.lastGeneration() == genBefore);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements[0].scale == 1.0);
}

TEST_CASE("mesh_cell_session：remove 清派生列、undo 完整放回") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	const auto removed = session.removePlacement(1);
	REQUIRE(removed.has_value());
	CHECK(session.doc().placements.empty());
	CHECK(session.doc().placement[session.doc().index(0, 0)] == kNoPlacement);
	checkRoundTrip(*removed, session.doc());
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().placements == std::vector<Placement>{placed(1, 0, 0)});
	CHECK(session.doc().placement[session.doc().index(0, 0)] == 1u);
}

TEST_CASE("mesh_cell_session：空命令/写回同值不领序号，发布序号单调") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	CHECK(!session.apply(CellMapCommand{}).has_value());
	CHECK(session.lastGeneration() == 1u);
	const Placement same = placed(0, 0, 0);
	(void)session.addPlacement(same);
	const uint64_t genBefore = session.lastGeneration();
	const size_t undoBefore = session.undoDepth();
	CHECK(!session.apply(CellMapCommand{.placements = {PlacementEdit{
		.kind = PlacementChangeKind::Modify, .before = placed(1, 0, 0),
		.after = placed(1, 0, 0)}}}).has_value());  // 成功但未变
	CHECK(session.lastGeneration() == genBefore);
	CHECK(session.undoDepth() == undoBefore);

	std::vector<uint64_t> gens{session.lastGeneration()};
	const auto a = session.undo();
	REQUIRE(a.has_value());
	gens.push_back(a->generation);
	const auto b = session.redo();
	REQUIRE(b.has_value());
	gens.push_back(b->generation);
	const auto c = session.removePlacement(1);
	REQUIRE(c.has_value());
	gens.push_back(c->generation);
	const auto d = session.undo();
	REQUIRE(d.has_value());
	gens.push_back(d->generation);
	for (size_t i = 1; i < gens.size(); ++i)
		CHECK(gens[i] > gens[i - 1]);  // M9：复用旧号这里红
}

TEST_CASE("mesh_cell_session：apply 混合命令（cell + 摆放）成功且 undo 全撤") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	const CellMapCommand cmd{
		.cells = {CellEdit{.cell = 0, .mask = kLevelBit, .oldLevel = 1, .newLevel = 9}},
		.placements = {PlacementEdit{.kind = PlacementChangeKind::Add,
			.after = placed(1, 2, 2)}}};
	const auto applied = session.apply(cmd);
	REQUIRE(applied.has_value());
	CHECK(session.doc().level[0] == 9u);
	CHECK(session.doc().placements.size() == 1u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
	CHECK(session.undoDepth() == 1u);
	checkRoundTrip(*applied, session.doc());
	const auto undone = session.undo();
	REQUIRE(undone.has_value());
	CHECK(session.doc() == baseMap());  // M8：cell 通道丢失会红
	checkRoundTrip(*undone, session.doc());
	const auto redone = session.redo();
	REQUIRE(redone.has_value());
	CHECK(session.doc().level[0] == 9u);
	CHECK(session.doc().placements[0] == placed(1, 2, 2));
}


TEST_CASE("mesh_cell_session：哈希脏判断——创建干净/编辑脏/撤销回干净/保存干净/保存失败不改保存点") {
	const TempDir dir("dirty");
	CellMapSession session = makeSession();
	CHECK_FALSE(session.dirty());  // 创建即“加载后的保存点”，未编辑 = 干净
	CHECK(session.currentHash() == session.savedHash());
	const uint64_t initialHash = session.currentHash();
	REQUIRE(session.initialSnapshot().has_value());
	CHECK(session.currentHash() == initialHash);  // 首版发布不改变内容摘要（同内容）

	REQUIRE(session.addPlacement(placed(0, 0, 0)).has_value());
	CHECK(session.dirty());
	CHECK(session.currentHash() != session.savedHash());
	const uint64_t editedHash = session.currentHash();
	REQUIRE(session.undo().has_value());
	CHECK_FALSE(session.dirty());  // 撤销回到保存点 = 重新干净（不是靠 generation）
	CHECK(session.currentHash() == initialHash);
	CHECK(session.savedHash() == initialHash);
	REQUIRE(session.redo().has_value());
	CHECK(session.dirty());

	const std::filesystem::path target = dir.file("cell_map.lua");
	auto saved = session.saveToFile(target.string());
	REQUIRE(saved.has_value());
	CHECK(*saved == editedHash);
	CHECK(session.currentHash() == editedHash);
	CHECK(session.savedHash() == editedHash);
	CHECK_FALSE(session.dirty());
	// 写出的文件重读 = 当前 doc（逐字段相等）。
	auto savedText = parseLuaConfig(readTextFile(target), target.string());
	REQUIRE(savedText.has_value());
	auto savedMap = parseCellMap(*savedText);
	REQUIRE(savedMap.has_value());
	CHECK(*savedMap == session.doc());

	// 保存后再编辑 → 脏；撤销回刚保存的那点 → 又干净。
	REQUIRE(session.setPlacementLevel(1, 3).has_value());
	CHECK(session.dirty());
	REQUIRE(session.undo().has_value());
	CHECK_FALSE(session.dirty());

	// 保存失败（父目录不存在）不改保存点、不改当前摘要，仍为脏。
	REQUIRE(session.setPlacementLevel(1, 4).has_value());
	const uint64_t beforeFailCurrent = session.currentHash();
	const uint64_t beforeFailSaved = session.savedHash();
	auto failed = session.saveToFile(dir.file("missing_dir/cell_map.lua").string());
	REQUIRE(!failed.has_value());
	CHECK(failed.error().message.find("cell_map.lua") != std::string::npos);
	CHECK(session.currentHash() == beforeFailCurrent);
	CHECK(session.savedHash() == beforeFailSaved);
	CHECK(session.dirty());
}

TEST_CASE("mesh_cell_session：加载后保存点按解析后规范化字节算（不背旧文本假脏）") {
	const TempDir dir("noncanonical");
	const std::filesystem::path target = dir.file("old_cell_map.lua");
	CellMapSession source = makeSession();
	auto canonical = toLuaSource(source.doc());
	REQUIRE(canonical.has_value());
	// 旧文件带额外注释/格式：合法 Lua、解析结果相同，但磁盘字节 ≠ 规范化字节。
	const std::string raw = "-- 旧版文件头注释与手工排版\n" + *canonical;
	{
		std::ofstream out(target, std::ios::binary | std::ios::trunc);
		out.write(raw.data(), static_cast<std::streamsize>(raw.size()));
		REQUIRE(out.good());
	}
	// 阳性锚点：旧文本字节摘要确实不同于规范化字节摘要（否则“不信旧字节”测不出来）。
	REQUIRE(cellMapContentHash(raw) != cellMapContentHash(*canonical));

	auto loadedText = readTextFile(target);
	auto root = parseLuaConfig(loadedText, target.string());
	REQUIRE(root.has_value());
	auto loaded = parseCellMap(*root);
	REQUIRE(loaded.has_value());
	auto sessionOpt = CellMapSession::create(*loaded);
	REQUIRE(sessionOpt.has_value());
	CellMapSession session = std::move(*sessionOpt);
	CHECK_FALSE(session.dirty());
	CHECK(session.savedHash() == cellMapContentHash(*canonical));
	CHECK(session.currentHash() == session.savedHash());
}


TEST_CASE("mesh_cell_session：setStyle/patchStyle/清除 + undo/redo/无变化不发布 + dirty 哈希") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t gen0 = session.lastGeneration();
	CellMapStyle style;
	style.environmentIntensity = 0.8;
	style.exposure = 1.25;
	const auto set = session.setStyle(style);
	REQUIRE(set.has_value());
	CHECK(set->generation == gen0 + 1);
	REQUIRE(session.doc().style.has_value());
	CHECK(session.doc().style->environmentIntensity == 0.8);
	CHECK(session.doc().style->exposure == 1.25);
	CHECK(session.undoDepth() == 1u);
	checkRoundTrip(*set, session.doc());
	CHECK(session.dirty());

	// 同值 setStyle = nullopt，不入栈、不发布。
	CHECK(!session.setStyle(style).has_value());
	CHECK(session.lastGeneration() == set->generation);
	CHECK(session.undoDepth() == 1u);

	// patchStyle 只改在场面字段：environmentIntensity 保持，新增 aoStrength。
	CellMapStyle patch;
	patch.aoStrength = 0.4;
	const auto patched = session.patchStyle(patch);
	REQUIRE(patched.has_value());
	REQUIRE(session.doc().style.has_value());
	CHECK(session.doc().style->environmentIntensity == 0.8);
	CHECK(session.doc().style->aoStrength == 0.4);
	CHECK(session.undoDepth() == 2u);
	checkRoundTrip(*patched, session.doc());

	// 空 patch = nullopt；非法值拒绝且 doc/序号不变。
	CHECK(!session.patchStyle(CellMapStyle{}).has_value());
	const uint64_t genBeforeBad = session.lastGeneration();
	CellMapStyle invalid;
	invalid.exposure = -1.0;
	CHECK(!session.setStyle(invalid).has_value());
	CHECK(session.lastGeneration() == genBeforeBad);
	CHECK(session.undoDepth() == 2u);

	// undo 两笔回到无 style，且回到保存点干净；redo 恢复。
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().style.has_value());
	CHECK_FALSE(session.doc().style->aoStrength.has_value());
	REQUIRE(session.undo().has_value());
	CHECK_FALSE(session.doc().style.has_value());
	CHECK_FALSE(session.dirty());
	REQUIRE(session.redo().has_value());
	REQUIRE(session.doc().style.has_value());
	CHECK(session.doc().style->exposure == 1.25);

	// 清除覆盖 = setStyle(nullopt)，可撤销。
	const auto cleared = session.setStyle(std::nullopt);
	REQUIRE(cleared.has_value());
	CHECK_FALSE(session.doc().style.has_value());
	checkRoundTrip(*cleared, session.doc());
	REQUIRE(session.undo().has_value());
	REQUIRE(session.doc().style.has_value());
	CHECK(session.doc().style->exposure == 1.25);
	CHECK_FALSE(session.doc().style->aoStrength.has_value());
}

TEST_CASE("mesh_cell_session：混合命令（格子+style）一步撤销，hash 随 style 变化") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t hash0 = session.currentHash();
	CellMapStyle style;
	style.cutawayEnabled = true;
	style.cutawayHiddenGroups = std::vector<std::string>{"ceiling", "wall_n"};
	const CellMapCommand cmd{
		.cells = {CellEdit{.cell = 0, .mask = kLevelBit, .oldLevel = 1, .newLevel = 9}},
		.style = StyleEdit{.before = std::nullopt, .after = style}};
	const auto applied = session.apply(cmd);
	REQUIRE(applied.has_value());
	CHECK(session.doc().level[0] == 9u);
	CHECK(session.doc().style.has_value());
	CHECK(session.currentHash() != hash0);
	checkRoundTrip(*applied, session.doc());
	REQUIRE(session.undo().has_value());
	CHECK(session.doc() == baseMap());
	CHECK(session.currentHash() == hash0);
}

TEST_CASE("mesh_cell_session：setPlacementScript 设置/清除/同值/非法 与 undo/redo/dirty") {
	CellMapSession session = sessionWith({placed(1, 0, 0)});
	(void)session.initialSnapshot();
	const uint64_t hash0 = session.currentHash();
	const auto set = session.setPlacementScript(1, std::string{"data/scripts/chest.lua"});
	REQUIRE(set.has_value());
	REQUIRE(session.doc().placements[0].script.has_value());
	CHECK(*session.doc().placements[0].script == "data/scripts/chest.lua");
	CHECK(session.dirty());
	CHECK(session.currentHash() != hash0);
	checkRoundTrip(*set, session.doc());
	const uint64_t gen = session.lastGeneration();
	CHECK(!session.setPlacementScript(1, std::string{"data/scripts/chest.lua"}).has_value());
	CHECK(!session.setPlacementScript(1, std::string{"/abs/x.lua"}).has_value());
	CHECK(!session.setPlacementScript(99, std::string{"data/scripts/x.lua"}).has_value());
	CHECK(session.lastGeneration() == gen);  // M16：同值/非法都不领序号
	REQUIRE(session.doc().placements[0].script.has_value());
	REQUIRE(session.undo().has_value());
	CHECK_FALSE(session.doc().placements[0].script.has_value());
	CHECK_FALSE(session.dirty());  // 撤销回保存点
	REQUIRE(session.redo().has_value());
	REQUIRE(session.doc().placements[0].script.has_value());
	const auto cleared = session.setPlacementScript(1, std::nullopt);
	REQUIRE(cleared.has_value());
	CHECK_FALSE(session.doc().placements[0].script.has_value());
}

TEST_CASE("mesh_cell_session：portal add 自动 id / update / remove 的 undo/redo/dirty 与拒绝不发布") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	Portal p;
	p.cellX = 0;
	p.cellZ = 0;
	p.level = 1;  // baseMap 在 (0,0) 的层号
	p.targetScene = "village";
	const auto added = session.addPortal(p);  // id 0 → 自动 1
	REQUIRE(added.has_value());
	REQUIRE(session.doc().portals.size() == 1u);
	CHECK(session.doc().portals[0].id == 1u);
	CHECK(session.dirty());
	checkRoundTrip(*added, session.doc());
	const uint64_t gen = session.lastGeneration();
	Portal duplicate = p;
	duplicate.id = 1;
	CHECK(!session.addPortal(duplicate).has_value());
	CHECK(session.lastGeneration() == gen);  // M14：拒绝不发布
	CHECK(session.undoDepth() == 1u);

	Portal after = session.doc().portals[0];
	after.radiusM = 3.0;
	const auto updated = session.updatePortal(after);
	REQUIRE(updated.has_value());
	CHECK(session.doc().portals[0].radiusM == 3.0);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().portals[0].radiusM == 1.0);
	REQUIRE(session.redo().has_value());
	CHECK(session.doc().portals[0].radiusM == 3.0);

	const auto removed = session.removePortal(1);
	REQUIRE(removed.has_value());
	CHECK(session.doc().portals.empty());
	REQUIRE(session.undo().has_value());
	REQUIRE(session.doc().portals.size() == 1u);
	CHECK(!session.removePortal(99).has_value());
	const uint64_t gen2 = session.lastGeneration();
	Portal outside = session.doc().portals[0];
	outside.cellX = 99;
	CHECK(!session.updatePortal(outside).has_value());
	CHECK(session.lastGeneration() == gen2);
}

TEST_CASE("mesh_cell_session：patchStyle 的 camera 整段替换（不是逐字段合并）") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	CellMapStyle patch;
	patch.camera = CellMapCameraOverride{.mode = "fps",
		.follow = CellMapFollowCamera{.height = 2.0, .distance = 3.0}};
	REQUIRE(session.patchStyle(patch).has_value());
	REQUIRE(session.doc().style.has_value());
	REQUIRE(session.doc().style->camera.has_value());
	CHECK(session.doc().style->camera->mode == std::optional<std::string>{"fps"});
	CellMapStyle replace;
	replace.camera = CellMapCameraOverride{.mode = "trackball"};
	REQUIRE(session.patchStyle(replace).has_value());
	CHECK(session.doc().style->camera->mode == std::optional<std::string>{"trackball"});
	CHECK_FALSE(session.doc().style->camera->follow.has_value());  // M15：整段替换
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().style->camera->follow.has_value());
}

TEST_CASE("mesh_cell_session：addLink/removeLink 的 undo/redo/dirty 与重复拒绝") {
	CellMapSession session = makeSession();
	(void)session.initialSnapshot();
	const uint64_t hash0 = session.currentHash();
	CellLink link;
	link.fromCell = 0;
	link.toCell = 1;
	link.kind = LinkKind::Stairs;
	const auto added = session.addLink(link);
	REQUIRE(added.has_value());
	REQUIRE(session.doc().links.size() == 1u);
	CHECK(session.doc().links[0] == link);
	CHECK(session.dirty());
	CHECK(session.currentHash() != hash0);
	checkRoundTrip(*added, session.doc());
	const uint64_t gen = session.lastGeneration();
	CHECK(!session.addLink(link).has_value());  // M17：重复
	CHECK(session.lastGeneration() == gen);
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().links.empty());
	CHECK_FALSE(session.dirty());
	REQUIRE(session.redo().has_value());
	CHECK(session.doc().links.size() == 1u);
	const auto removed = session.removeLink(link);
	REQUIRE(removed.has_value());
	CHECK(session.doc().links.empty());
	CHECK(!session.removeLink(link).has_value());
	REQUIRE(session.undo().has_value());
	CHECK(session.doc().links.size() == 1u);
}

}  // namespace Knodax
