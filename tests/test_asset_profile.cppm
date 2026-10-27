module;
#include <doctest/doctest.h>
#include <bit>         // std::bit_cast（逐位比较：恒等早退的判据是位形态不是数值）
#include <cmath>       // std::signbit（−0.0f/0.0f 两枚形态的区分算子）
#include <filesystem>  // 临时 lua 落盘（AGENTS.md GMF 例外清单成员）
#include <fstream>
#include <initializer_list>  // 花括号列表（modules 下不从 import 带进来——rgl-test-discipline §环境坑）
#include <iterator>    // std::istreambuf_iterator（LogTailer 读日志增量；modules 下不靠传递 include）
#include <string>

// 债-161 批 A：asset_profile（每模型资产 sidecar 装载器 + 判据本体）的单测。
// 被测对象 = rgl/asset_profile.cppm（rlbase，零 VkDevice）。批 A **零生产接线**——
// 本文件是这批判据的唯一机器出口（护栏先于实现）。
//
// ## 变异红线（每条变异 → 哪条用例红；rgl-test-discipline）
//
// 1. `applyUnitScale` 恒等早退条件改恒真（恒 `return entityScale`）→ 「正常路径 2.0×0.5」红；
//    改恒假（恒走乘法）**在有限输入上不可观测**——这正是早退存在的理由（结构保证，不赌
//    IEEE，见函数注释）；本组把「1.0f 入参 ⟹ 逐位 = entityScale」钉成**契约**：任何未来
//    改写（加法融合 / 加 epsilon / 换域中转）破坏恒等 ⟹ −0.0f 那枚当场红。
// 2. `applyUnitScale` 早退改 `return entityScale + 0.0f`（先例 motionWithOriginShift 守的
//    同族赌注：加法把 −0.0f 洗成 +0.0f）→ 「恒等早退逐位」的 −0.0f 形态红。
// 3. `reconcileAssetCounts` 失配改只 warn 不 error（return {}）→ 「失配点名两侧数字」红。
// 4. 同函数错误消息丢掉实得值（或期望值）→ 「消息同时含登记值与实得值」红。
// 5. `styleForMaterial` 的 `==` 改 `find`（pattern 连连看复活）→ 「子串未命中」红；
//    改大小写不敏感 → 「大小写不同未命中」红。
// 6. 重名材质检查删掉（装载期）→ 「重名 = unexpected」红；反向半边（不同名同风格合法）
//    防「恒拒」冒充。
// 7. 缺文件出口从 nullopt 改成返回默认 profile → 「缺文件 = nullopt」红（门关态 = 无
//    sidecar 与空 sidecar 必须是两个可区分的出口）。
// 8. `useProfile` 加进键表 / 解析（A6 门拆除）→ 「useProfile 未知键出声」红——键表里
//    「没有」它就是判据本体。
// 9. `readCountOpt` 的整数/值域校验删掉（1.5 截断入库）→ 「非整数计数 = unexpected」红。
// 10. 键表删一条 → 覆盖率「解析器读了而表不列」红；解析器删一处 emplace_back → 「表列了
//     而解析器不读」红（双向，同 test_scene_config 债-11 组）。
// 11. 沙箱四行删任一行 → 「dofile 真文件」用例红（该用例的 includee **真实存在**：无沙箱
//     时 dofile 成功装载 = has_value，与沙箱态的 unexpected 可分——用不存在的路径测会被
//     「文件找不到」的错误冒充「沙箱生效」，假阳性锚点）。
// 12. 出厂草稿文件本体（assets/bistro_exterior.rgl.lua）：改坏其中任一数值/名字 →
//     「出厂草稿解析」对应断言红；给它加任意未知键 → 零 warn 断言红（草稿必须在 lint 下
//     干净，批 B 接线前它是唯一入库样本）。
//
// ## 临时文件与日志策略
//
// loader 只吃文件路径（dofile），形态照 test_scene_config::TempLua（那份住在测试文件里
// 而不是 test_support，抽公共 = 顺手改别人——test_attachment_buffer 同结论，本文件自带）。
// LogTailer 同（warn 阳性锚点的观测通道；依赖 CWD = 仓库根能读到 configs/log_level.json，
// `just test` 保证，test_scene_config 既有事实）。

export module test_asset_profile;

import rlstd;
import asset_profile;
import vkerror;
import rllogger;

namespace RGL {
namespace {

/** 临时 lua 配置（构造写盘、析构删除）。tag 全局唯一 = 文件名互不踩踏。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("rgl_aprof_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	/** 传给 loader 的路径字符串（生命周期随本对象）。 */
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

/** Error 的 message 是否含子串（可归因断言）。 */
bool msgHas(const Error& e, std::string_view needle) {
	return e.message.find(std::string(needle)) != std::string::npos;
}

bool containsKey(const std::vector<std::string>& keys, std::string_view key) {
	for (const auto& k : keys)
		if (k == key)
			return true;
	return false;
}

/**
 * 日志增量锚点（test_scene_config::LogTailer 同构，那份不住 test_support 故自带）：
 * RLLogger 是进程单例，file sink 逐条 flush（flush_on(warn)），路径 = configs/log_level.json
 * 的 log_file。构造记大小、delta() 取增量；读不到文件 = REQUIRE 响亮失败（锚点自身不许假绿）。
 */
class LogTailer {
  public:
	LogTailer() {
		RLLogger::getInstance();  // 逼出构造（含 truncate），顺序必须早于 file_size
		std::error_code ec;
		offset_ = std::filesystem::file_size(path(), ec);
		if (ec)
			offset_ = 0;
	}
	LogTailer(const LogTailer&) = delete;
	LogTailer& operator=(const LogTailer&) = delete;
	/** 自构造以来新增的日志文本。 */
	std::string delta() const {
		std::ifstream in(path(), std::ios::binary);
		REQUIRE(in.is_open());  // 读不到 = 判据不存在，FAIL 不 SKIP
		std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if (data.size() < offset_)
			return {};  // 文件被再次截断——按空增量处理，正向断言会红
		return data.substr(static_cast<size_t>(offset_));
	}

  private:
	static const std::filesystem::path& path() {
		static const std::filesystem::path cached = [] {
			std::ifstream json{"configs/log_level.json"};
			REQUIRE(json.is_open());  // 与 loader lint 同一条 CWD 依赖
			std::string text((std::istreambuf_iterator<char>(json)), std::istreambuf_iterator<char>());
			const auto keyPos = text.find("\"log_file\"");
			REQUIRE(keyPos != std::string::npos);
			const auto open = text.find('"', keyPos + 10);
			REQUIRE(open != std::string::npos);
			const auto close = text.find('"', open + 1);
			REQUIRE(close != std::string::npos);
			return std::filesystem::path(text.substr(open + 1, close - open - 1));
		}();
		return cached;
	}

	std::uint64_t offset_ = 0;
};

/** 断言 delta 里出现「asset profile: 未知键 '<key>'」warn 行（与 lint 文案逐字同拼写）。 */
bool hasUnknownKeyWarn(const std::string& delta, std::string_view key) {
	return delta.find("asset profile: 未知键 '" + std::string(key) + "'") != std::string::npos;
}

/** 合成 profile（判据纯函数的输入不走文件——装载路径由 loadAssetProfile 组用例单独覆盖）。 */
AssetProfile makeProfile(std::initializer_list<std::pair<const char*, const char*>> materials,
	std::optional<uint32_t> prim = {}, std::optional<uint32_t> mat = {}) {
	AssetProfile p;
	p.asset.primCount = prim;
	p.asset.materialCount = mat;
	for (const auto& [name, style] : materials)
		p.materials.push_back(AssetProfile::Material{name, style});
	return p;
}

}  // namespace

// ═══════════════════════════════════════════════════════════════════════════
// loadAssetProfile 三态出口
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("缺文件 = nullopt（门关态）+ warn 出声；阳性对照 = 存在的最小文件返回 profile") {
	// 变异红线 7：缺文件改返回默认 profile → has_value()==false 红。
	// 阳性对照防「恒 nullopt」冒充门关态（否则门关/恒空两个形态不可分）。
	LogTailer log;
	const std::string missing =
		(std::filesystem::temp_directory_path() / "rgl_aprof_definitely_absent.lua").string();
	{
		auto r = loadAssetProfile(missing);
		REQUIRE(r.has_value());
		CHECK_FALSE(r->has_value());  // nullopt = 门关，不是错误也不是空 profile
	}
	// 门关态出声（warn 不静默）
	const std::string delta = log.delta();
	CHECK(delta.find("Asset profile not found") != std::string::npos);
	CHECK(delta.find("rgl_aprof_definitely_absent") != std::string::npos);
	// 阳性对照：同一路径存在 ⟹ 有 profile
	TempLua f("present", "return { asset = { unitScale = 3.0 } }\n");
	auto r2 = loadAssetProfile(f.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	CHECK(r2->value().asset.unitScale == 3.0f);
}

TEST_CASE("缺省 = 现状语义：空表 ⟹ unitScale 逐位 1.0f、无对账键、空 materials、无 pack/bounds") {
	// 「某键缺失 = 该键现状值」（plan §3 缺省语义）；unitScale 的缺省 1.0f 走
	// applyUnitScale 恒等早退 ⟹ 无 sidecar 键时出厂缩放逐位不变，这条是批 B 零漂移的地基。
	TempLua f("empty", "return {}\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	const AssetProfile& p = **r;
	CHECK(std::bit_cast<uint32_t>(p.asset.unitScale) == std::bit_cast<uint32_t>(1.0f));
	CHECK_FALSE(p.asset.primCount.has_value());
	CHECK_FALSE(p.asset.materialCount.has_value());
	CHECK_FALSE(p.asset.bounds.has_value());
	CHECK(p.materials.empty());
	CHECK_FALSE(p.pack.mustL0Diag.has_value());
}

TEST_CASE("类型/值域错 = unexpected（启动错误口径，点名键；不静默回落）") {
	// 变异红线 9（整数校验）+ 类型判据。每条都断言消息点名键（可归因）。
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"t_str", "return { asset = { unitScale = \"cm\" } }\n", "asset.unitScale"},
		{"t_tbl", "return { asset = { unitScale = { 1 } } }\n", "asset.unitScale"},
		{"t_zero", "return { asset = { unitScale = 0 } }\n", "unitScale"},
		{"t_neg", "return { asset = { unitScale = -1 } }\n", "unitScale"},
		{"t_frac", "return { asset = { primCount = 1591.5 } }\n", "primCount"},
		{"t_negc", "return { asset = { materialCount = -1 } }\n", "materialCount"},
		{"t_sec", "return { asset = 42 }\n", "asset"},
		{"t_pack", "return { pack = { mustL0Diag = -0.5 } }\n", "mustL0Diag"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(r.error().code == ErrorCode::ConfigLoadFailed);
		INFO("msg=" << r.error().message);
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("沙箱：dofile 一个**真实存在**的 includee 必须失败（无沙箱则成功 = 阳性锚点）") {
	// 变异红线 11：includee 真实存在——删沙箱行后 dofile 会**成功装载**它（has_value），
	// 与沙箱态的 unexpected 可分；用不存在的路径测会被「文件找不到」冒充「沙箱生效」。
	TempLua inc("sandbox_inc", "return { asset = { unitScale = 7.0 } }\n");
	const std::string body =
		"return dofile(\"" + inc.pathStr() + "\")\n";
	TempLua f("sandbox_main", body);
	const auto r = loadAssetProfile(f.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(msgHas(r.error(), "asset profile"));
}

TEST_CASE("沙箱：loadfile/require/package 调用即错（nil 被调 = 脚本错误，不静默）") {
	struct { const char* tag; const char* body; } cases[] = {
		{"sb_loadfile", "local g = loadfile(\"/nonexistent\") return g()\n"},
		{"sb_require", "return require(\"evil\")\n"},
		{"sb_package", "return { asset = { unitScale = package.path } }\n"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		// 🔴 命名持有 expected：错误判据要读 r.error()，临时量的 error 在语句结束即析构
		//（本文件曾在此 SIGSEGV——「取错误」helper 收临时量 ⟹ 返回悬空指针）
		const auto r = loadAssetProfile(f.pathStr());
		CHECK_FALSE(r.has_value());
	}
}

TEST_CASE("根形态错（return 42 / 无 return / 语法错）= unexpected") {
	struct { const char* tag; const char* body; } cases[] = {
		{"root_num", "return 42\n"},
		{"root_nil", "local x = 1\n"},
		{"root_syntax", "return { asset = {\n"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		CHECK_FALSE(r.has_value());
	}
}

TEST_CASE("重名材质 = unexpected（点名重复名）；反向半边：不同名同风格合法") {
	// 变异红线 6。数组形态让重名可检（map 形态 Lua 静默覆盖 = 结构性写不出来，
	// 这是 plan §3 草案 materials 从 map 改数组的原因）。
	TempLua dup("dup", "return { materials = { "
		"{ name = \"A\", style = \"light\" }, { name = \"A\", style = \"vegetation\" } } }\n");
	const auto r = loadAssetProfile(dup.pathStr());
	REQUIRE_FALSE(r.has_value());
	CHECK(msgHas(r.error(), "材质名重复"));
	CHECK(msgHas(r.error(), "A"));
	// 反向半边（防「恒拒」冒充）：同风格不同名 = 合法
	TempLua ok("dup_ok", "return { materials = { "
		"{ name = \"A\", style = \"light\" }, { name = \"B\", style = \"light\" } } }\n");
	auto r2 = loadAssetProfile(ok.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	CHECK(r2->value().materials.size() == 2);
}

TEST_CASE("materials 条目形态：非表 / 缺 name / style 空串 = unexpected（点名条目路径）") {
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"m_scalar", "return { materials = { 42 } }\n", "materials[1]"},
		{"m_noname", "return { materials = { { style = \"light\" } } }\n", "materials[1].name"},
		{"m_emptyst", "return { materials = { { name = \"A\", style = \"\" } } }\n",
			"materials[1].style"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), c.needle));
	}
}

// ═══════════════════════════════════════════════════════════════════════════
// 键轨迹：覆盖率 + 未知键 lint（含 A6 门）
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("键覆盖率护栏：读过的键集合 == 键表键集合（双向 + 恰好读一遍）") {
	// 变异红线 10（同 test_scene_config 债-11 组形态）。
	TempLua f("cov", "return {}\n");
	AssetProfileKeyTrace trace;
	auto r = loadAssetProfile(f.pathStr(), &trace);
	REQUIRE(r.has_value());
	const auto keys = assetProfileKnownKeys();
	CHECK_FALSE(keys.empty());  // 键表为空 = 判据不存在，先钉扫描面
	CHECK(trace.read.size() == keys.size());
	for (const auto& k : keys)
		CHECK(containsKey(trace.read, k));  // 表列了而解析器不读 = 陈旧键
	for (const auto& k : trace.read)
		CHECK(containsKey(keys, k));  // 解析器读了而表不列 = 表撒谎
}

TEST_CASE("未知键出声（LogTailer 阳性锚点）：顶层拼错 / 块内拼错都点名；正确键不误报") {
	LogTailer log;
	TempLua f("typo", "return { explosure_g5 = 2.0, asset = { unitScaleX = 1.0 }, "
		"pack = { mustL0Diag = 100 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());  // 未知键 = warn，不改变装载结果
	const std::string delta = log.delta();
	CHECK(hasUnknownKeyWarn(delta, "explosure_g5"));
	CHECK(hasUnknownKeyWarn(delta, "asset.unitScaleX"));
	CHECK_FALSE(hasUnknownKeyWarn(delta, "pack.mustL0Diag"));  // 已知键不误报
	CHECK_FALSE(hasUnknownKeyWarn(delta, "pack"));             // 顶层块名不误报
}

TEST_CASE("🔴 A6 门：useProfile **不解析**——未知键当场出声（旧引擎遇未来键不静默）") {
	// 变异红线 8：把 useProfile 加进键表或写解析 = 本用例红（warn 消失）。
	// 这条钉的是「前向兼容护栏」：一对多的活口只准走资产侧显式引用（plan A6），而**任何**
	// 未实现的未来键都必须先出声——静默忽略 = 新旧引擎对同一 sidecar 各读各的。
	LogTailer log;
	TempLua f("a6", "return { useProfile = \"common.rgl.lua\", asset = { unitScale = 2.0 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	CHECK(r->value().asset.unitScale == 2.0f);  // 其余键照常解析（warn 不吞邻居）
	CHECK(hasUnknownKeyWarn(log.delta(), "useProfile"));
}

// ═══════════════════════════════════════════════════════════════════════════
// 判据纯函数
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("styleForMaterial：精确名命中；大小写不同 / 子串 / 空串 = 未命中") {
	// 变异红线 5：== 改 find → 子串那条红；改大小写不敏感 → 大小写那条红。
	const auto p = makeProfile({{"Emissive_StreetLight", "light"}, {"Foliage_Trunk", "vegetation"}});
	const std::string* hit = styleForMaterial(p, "Emissive_StreetLight");
	REQUIRE(hit != nullptr);
	CHECK(*hit == "light");
	CHECK(styleForMaterial(p, "Foliage_Trunk") != nullptr);  // 第二条也命中 = 全表扫
	CHECK(styleForMaterial(p, "emissive_streetlight") == nullptr);  // 大小写敏感
	CHECK(styleForMaterial(p, "Emissive") == nullptr);              // 子串不算命中（pattern 已死）
	CHECK(styleForMaterial(p, "Emissive_StreetLight2") == nullptr);  // 超串不算
	CHECK(styleForMaterial(p, "") == nullptr);
}

TEST_CASE("reconcileAssetCounts：匹配过；失配 = error 且消息同时含登记值与实得值；键缺省 = 跳过") {
	// 变异红线 3/4。
	const auto full = makeProfile({}, 1591u, 132u);
	CHECK(reconcileAssetCounts(full, 1591, 132).has_value());
	{
		const auto r = reconcileAssetCounts(full, 1590, 132);
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), "primCount"));
		CHECK(msgHas(r.error(), "1591"));  // 登记值
		CHECK(msgHas(r.error(), "1590"));  // 实得值（变异红线 4：丢实得值 = 这里红）
	}
	{
		const auto r = reconcileAssetCounts(full, 1591, 131);
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), "materialCount"));
		CHECK(msgHas(r.error(), "132"));
		CHECK(msgHas(r.error(), "131"));
	}
	// 键缺省 = 跳过该键（不是校验 0，也不是恒拒）：任意实得值都过
	const auto none = makeProfile({});
	CHECK(reconcileAssetCounts(none, 0, 99999).has_value());
	// 只登记 prim：material 侧任意值不校验（两键独立）
	const auto onlyPrim = makeProfile({}, 1591u, {});
	CHECK(reconcileAssetCounts(onlyPrim, 1591, 7).has_value());
	CHECK_FALSE(reconcileAssetCounts(onlyPrim, 1592, 7).has_value());
}

TEST_CASE("applyUnitScale 恒等早退：1.0f 入参 ⟹ 逐位 = entityScale（含 −0.0f/0.0f 形态）") {
	// 变异红线 1/2。判据 = **位形态**不是数值相等（== 对 ±0 恒真，区分不了）。
	auto bits = [](float f) { return std::bit_cast<uint32_t>(f); };
	CHECK(bits(applyUnitScale(-0.0f, 1.0f)) == bits(-0.0f));  // 加法形态在此红（−0.0 被洗成 +0.0）
	CHECK(std::signbit(applyUnitScale(-0.0f, 1.0f)));
	CHECK(bits(applyUnitScale(0.0f, 1.0f)) == bits(0.0f));
	CHECK_FALSE(std::signbit(applyUnitScale(0.0f, 1.0f)));
	CHECK(bits(applyUnitScale(0.01f, 1.0f)) == bits(0.01f));      // 一般值逐位
	CHECK(bits(applyUnitScale(1e30f, 1.0f)) == bits(1e30f));      // 大值不被域转换碰
	CHECK(bits(applyUnitScale(1e-38f, 1.0f)) == bits(1e-38f));    // 次正规不被冲刷
}

TEST_CASE("applyUnitScale 正常路径：2.0×0.5 = 1.0（恒真早退的变异在此红）；−0.0×2 保号") {
	// 变异红线 1（早退恒真 = 乘法被跳过 ⟹ 这里红）。乘法路径对 ±0 保号（IEEE 符号规则），
	// 钉住它是为了「换实现」必须显式改语义，不许顺手。
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(2.0f, 0.5f)) == std::bit_cast<uint32_t>(1.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(0.01f, 100.0f)) == std::bit_cast<uint32_t>(1.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(-0.0f, 2.0f)) == std::bit_cast<uint32_t>(-0.0f));
	CHECK(std::bit_cast<uint32_t>(applyUnitScale(3.0f, 0.0f)) == std::bit_cast<uint32_t>(0.0f));
}

// ═══════════════════════════════════════════════════════════════════════════
// bounds / pack 段 + 出厂草稿文件本体
// ═══════════════════════════════════════════════════════════════════════════

TEST_CASE("bounds：齐全解析；缺 center / 缺分量 / radius 非数 = unexpected（文档性不许说谎）") {
	TempLua ok("b_ok", "return { asset = { bounds = { center = { -3.5, 0.5, 17.5 }, radius = 59.75 } } }\n");
	auto r = loadAssetProfile(ok.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());  // 先钉「有 profile」再取键（nullopt 时 value() 抛 = 响亮但误导）
	REQUIRE(r->value().asset.bounds.has_value());
	CHECK(r->value().asset.bounds->center.x == -3.5f);
	CHECK(r->value().asset.bounds->center.z == 17.5f);
	CHECK(r->value().asset.bounds->radius == 59.75f);
	struct { const char* tag; const char* body; const char* needle; } cases[] = {
		{"b_noc", "return { asset = { bounds = { radius = 1.0 } } }\n", "center"},
		{"b_short", "return { asset = { bounds = { center = { 1.0, 2.0 }, radius = 1.0 } } }\n",
			"center[3]"},
		{"b_rstr", "return { asset = { bounds = { center = { 1, 2, 3 }, radius = \"big\" } } }\n",
			"radius"},
	};
	for (const auto& c : cases) {
		INFO("tag=" << c.tag);
		TempLua f(c.tag, c.body);
		const auto r = loadAssetProfile(f.pathStr());
		REQUIRE_FALSE(r.has_value());
		CHECK(msgHas(r.error(), c.needle));
	}
}

TEST_CASE("pack.mustL0Diag：double 解析；0 = 合法（关）；缺失 = nullopt（Phase 1 只存不读）") {
	TempLua f("p_ok", "return { pack = { mustL0Diag = 100 } }\n");
	auto r = loadAssetProfile(f.pathStr());
	REQUIRE(r.has_value());
	REQUIRE(r->has_value());
	REQUIRE(r->value().pack.mustL0Diag.has_value());
	CHECK(*r->value().pack.mustL0Diag == 100.0);
	TempLua zero("p_zero", "return { pack = { mustL0Diag = 0 } }\n");
	auto r2 = loadAssetProfile(zero.pathStr());
	REQUIRE(r2.has_value());
	REQUIRE(r2->has_value());
	REQUIRE(r2->value().pack.mustL0Diag.has_value());
	CHECK(*r2->value().pack.mustL0Diag == 0.0);
}

TEST_CASE("出厂草稿 assets/bistro_exterior.rgl.lua：解析干净 + 实测数值 + 对账过 + 零未知键") {
	// 变异红线 12。CWD = 仓库根（`just test`，LogTailer 同款既有事实）；文件缺失 =
	// REQUIRE 响亮红（入库草稿不在 = 判据不存在，FAIL 不 SKIP）。
	LogTailer log;
	auto r = loadAssetProfile("assets/bistro_exterior.rgl.lua");
	REQUIRE(r.has_value());  // 草稿本体不许触发启动错误
	REQUIRE(r->has_value());
	const AssetProfile& p = **r;
	// 数值 = 实测（python stdlib 解析 glb JSON chunk + loader 日志，2026-10-27）：
	CHECK(std::bit_cast<uint32_t>(p.asset.unitScale) == std::bit_cast<uint32_t>(0.01f));
	REQUIRE(p.asset.primCount.has_value());
	CHECK(*p.asset.primCount == 1591u);
	REQUIRE(p.asset.materialCount.has_value());
	CHECK(*p.asset.materialCount == 132u);
	REQUIRE(p.asset.bounds.has_value());
	CHECK(p.asset.bounds->radius == 116.26f);
	REQUIRE(p.pack.mustL0Diag.has_value());
	CHECK(*p.pack.mustL0Diag == 100.0);
	// materials = 当前 material_styles 两条 pattern 的全量命中（有序首中：Emissive 先）
	CHECK(p.materials.size() == 22);
	const std::string* lamp = styleForMaterial(p, "Emissive_StreetLight");
	REQUIRE(lamp != nullptr);
	CHECK(*lamp == "light");
	const std::string* trunk = styleForMaterial(p, "Foliage_Trunk");
	REQUIRE(trunk != nullptr);
	CHECK(*trunk == "vegetation");
	// 两条 pattern 都不命中的名字不在表里（草稿只登记命中者；此名 glb 里真实存在，
	// 取自 JSON chunk 材质表实测 dump，不是编出来的假名）
	CHECK(styleForMaterial(p, "MASTER_Brick_Small_Red") == nullptr);
	// 对账键 vs loader 实测口径（1591 primitives / 132 distinct materialIndex）
	CHECK(reconcileAssetCounts(p, 1591, 132).has_value());
	// 草稿在 lint 下干净：零未知键 warn
	const std::string delta = log.delta();
	CHECK(delta.find("asset profile: 未知键") == std::string::npos);
}

}  // namespace RGL
