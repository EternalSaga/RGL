module;
#include <doctest/doctest.h>
#include <filesystem>            // 临时目录/文件（GMF 例外清单成员）
#include <fstream>               // 读回写出的文件
#include <initializer_list>
#include <limits>                // NaN 测试向量
/**
 * test_mesh_cell_map_doc —— doc 磁盘出口与内容摘要的判据（kdxgame，纯 CPU）。
 *
 * ## 失效形态（全都不崩，只是悄悄存错/写坏/假干净）
 * - 直接截断重写：中途失败留半份 doc，下次读成另一张图；或非法地图先把好文件写坏。
 * - 临时文件泄漏：写完不 rename/失败不删 tmp，目录里多一份半成品误导人。
 * - 哈希用 std::hash/带盐：跨进程/跨编译器不同，重开文件被判“脏”或保存点错位。
 * - 哈希对旧文本字节算：文件里多一个空格/旧格式就假脏，加载后永远清不掉。
 *
 * ## 变异红线声明（改哪一行会让我红）
 *  D-M1 `cellMapContentHash` 改掉 FNV 偏移基准/素数或不是逐字节 → 公开向量用例红。
 *  D-M2 生成 hash 用 std::hash 或带随机盐 → 公开向量/同内容同 hash 用例红。
 *  D-M3 写文件不做 tmp+rename 直接截断 → 「失败不破坏已有文件」/无 tmp 残留用例红。
 *  D-M4 原子写失败后不删 tmp → 「无 tmp 残留」用例红。
 *  D-M5 `writeCellMapFile` 不先 toLuaSource 校验就开文件 → 非法地图把已有文件截断的用例红。
 *  D-M6 写出不是规范化字节（用原样输入/别的换行）→ 文件内容 == toLuaSource 逐字节用例红。
 *  D-M7 失败路径不点名路径/原因 → 可读失败用例红。
 *
 * 期望值出处：FNV-1a 64 公开规范向量（python 独立算出空串/a/hello/cell_map 四枚）。
 */
export module test_mesh_cell_map_doc;

import kdxstd;
import lua_config;
import mesh_cell_map;
import mesh_cell_map_io;
import mesh_cell_map_doc;

namespace Knodax {
namespace {

constexpr const char* kSha1Abc = "a9993e364706816aba3e25717850c26c9cd0d89d";

/** 独立临时目录（构造清理重建、析构删除）；tag 全局唯一 = 用例互不踩。 */
class TempDir {
  public:
	explicit TempDir(std::string_view tag)
	: path_(std::filesystem::temp_directory_path() / ("kdx_doc_" + std::string(tag))) {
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
	[[nodiscard]] const std::filesystem::path& path() const { return path_; }

  private:
	std::filesystem::path path_;
};

/** 读文件全文（二进制）；读不到 = FAIL。 */
std::string readFile(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in.is_open())
		FAIL("读不到文件：" << path.string());
	return std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}

/** 序列化成功断言。 */
std::string luaSourceOrFail(const CellMap& map) {
	auto text = toLuaSource(map);
	if (!text.has_value())
		FAIL("序列化失败：" << text.error().message);
	return *text;
}

/** 小测试地图（含一条摆放 + 地形 provenance，覆盖可选字段也进保存字节）。 */
CellMap sampleMap() {
	CellMap map = makeCellMap(3, 2, 0.5);
	map.level.assign({0, 0, 1, 1, 1, 1});
	map.flags.assign(6, cell_flags::Walkable);
	map.terrain.assign({2, 2, 0, 0, 0, 0});
	Placement p;
	p.id = 1;
	p.asset = 7;
	p.cellX = 0;
	p.cellZ = 0;
	p.width = 2;
	p.depth = 1;
	p.level = 1;
	p.scale = 0.75;
	map.placements.push_back(p);
	CellLink link;
	link.fromCell = 0;
	link.toCell = 2;
	link.kind = LinkKind::Ramp;
	map.links.push_back(link);
	map.terrainMesh = "models/terrain.glb";
	map.terrainMeshHash = kSha1Abc;
	REQUIRE(rebuildPlacementColumn(map).has_value());
	REQUIRE(validateCellMap(map).has_value());
	return map;
}

}  // namespace

TEST_CASE("mesh_cell_map_doc：FNV-1a 64 公开向量与同内容同摘要") {
	// 期望值来源：FNV-1a 64 规范参数（偏移基准 14695981039346656037、素数 1099511628211），
	// 由 python 独立实现算出；不抄被测实现。
	CHECK(cellMapContentHash("") == 0xcbf29ce484222325ull);
	CHECK(cellMapContentHash("a") == 0xaf63dc4c8601ec8cull);
	CHECK(cellMapContentHash("hello") == 0xa430d84680aabd0bull);
	CHECK(cellMapContentHash("cell_map") == 0x3a449c16eeb28c38ull);
	// 顺序敏感 + 等价输入同摘要（把"同样一批字节"与"只是长度相同"分开）。
	CHECK(cellMapContentHash("ab") != cellMapContentHash("ba"));
	CHECK(cellMapContentHash("abc") == cellMapContentHash(std::string_view{"abc"}));
}

TEST_CASE("writeCellMapFile：原子写到目标、字节==规范化文本、重读往返、无 tmp 残留") {
	const TempDir dir("write_ok");
	const std::filesystem::path target = dir.file("cell_map.lua");
	const CellMap map = sampleMap();
	const std::string canonical = luaSourceOrFail(map);
	auto written = writeCellMapFile(map, target.string());
	REQUIRE(written.has_value());
	CHECK(written->contentHash == cellMapContentHash(canonical));
	CHECK(readFile(target) == canonical);
	CHECK_FALSE(std::filesystem::exists(std::string(target.string()) + ".tmp"));

	// 读回走同一个 Lua 源码入口，逐字段等于原图（provenance 也在内）。
	auto parsed = parseCellMapLua(readFile(target), target.string());
	REQUIRE(parsed.has_value());
	CHECK(*parsed == map);

	// 覆盖写：内容与摘要随新 doc 变，仍无 tmp 残留。
	CellMap changed = map;
	changed.flags[0] = 2;
	auto rewritten = writeCellMapFile(changed, target.string());
	REQUIRE(rewritten.has_value());
	CHECK(rewritten->contentHash != written->contentHash);
	const std::string second = readFile(target);
	CHECK(second == luaSourceOrFail(changed));
	CHECK_FALSE(std::filesystem::exists(std::string(target.string()) + ".tmp"));
	auto parsedSecond = parseCellMapLua(second, target.string());
	REQUIRE(parsedSecond.has_value());
	CHECK(*parsedSecond == changed);
}

TEST_CASE("writeCellMapFile：失败可读、不破坏已有文件、不留 tmp") {
	const TempDir dir("write_fail");
	const std::filesystem::path target = dir.file("cell_map.lua");
	const CellMap good = sampleMap();
	const std::string original = luaSourceOrFail(good);
	REQUIRE(writeCellMapFile(good, target.string()).has_value());

	// 非法地图：toLuaSource 先拒，已有目标文件逐字节不变。
	CellMap bad = good;
	bad.originX = std::numeric_limits<double>::quiet_NaN();
	auto badWrite = writeCellMapFile(bad, target.string());
	REQUIRE(!badWrite.has_value());
	CHECK(badWrite.error().message.find("非有限") != std::string::npos);
	CHECK(readFile(target) == original);
	CHECK_FALSE(std::filesystem::exists(std::string(target.string()) + ".tmp"));

	// 目标父目录不存在：失败消息点名目标路径与原因，不凭空建目录。
	const std::filesystem::path missing = dir.file("missing_dir").append("cell_map.lua");
	auto missingWrite = writeCellMapFile(good, missing.string());
	REQUIRE(!missingWrite.has_value());
	CHECK(missingWrite.error().message.find(missing.string()) != std::string::npos);
	CHECK(missingWrite.error().message.find("失败") != std::string::npos);
	CHECK_FALSE(std::filesystem::exists(missing));

	// rename 失败（目标是已存在目录）：tmp 必须删掉，错误点名路径，目录原样存在。
	const std::filesystem::path asDir = dir.file("target_is_dir");
	std::error_code ec;
	std::filesystem::create_directories(asDir, ec);
	auto dirWrite = writeCellMapFile(good, asDir.string());
	REQUIRE(!dirWrite.has_value());
	CHECK(dirWrite.error().message.find(asDir.string()) != std::string::npos);
	CHECK(std::filesystem::is_directory(asDir));
	CHECK_FALSE(std::filesystem::exists(std::string(asDir.string()) + ".tmp"));
}

}  // namespace Knodax
