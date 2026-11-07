module;
/**
 * test_gi_source —— **GI 来源选路**（configs/runtime.lua `rtgi.gi_source`，DDGI 移植 M1-A）的
 * 纯逻辑层：两态键解析 + 出厂默认 = sh9。
 *
 * 被测对象 = `rgl/runtime_config.cppm`（`GiSource`）+ `rgl/runtime_config_failfast.cppm`
 * （`applyGiSourceKey`，经 `loadRuntimeConfig` 打）。**不是** `TEST_SUITE("gpu")`：
 * 一个设备都不碰（判据 = 「需不需要一个 VkDevice 才能跑」）。
 *
 * ## 为什么值得测（截图与 gates 都看不出来的那类）
 * M1-A 本键**零消费者**（只落地地基，不接 pass）——这恰恰是它必须被单测钉住的唯一理由：
 * 零消费者 ⟹ 没有任何图像判据能发现它错了，`just shot` 四枚锚在键被读成任何值时都逐位不变。
 * 失效形态全都不崩也不响：
 *  · 笔误值被静默回落成 sh9 ⟹ M1-B 之后「DDGI 臂根本没跑而截图判据全绿」（`aa` / `ao.mode`
 *    当年立 fail-fast 纪律的同一批假绿）；
 *  · 两档写反（`"sh9"` 落进 ddgi 支）⟹ 出厂跑的是探针网格，而配置读起来是 SH9；
 *  · 缺块回落路径若被删，出厂默认会变成 ddgi ⟹ 四枚截图锚当场全红（这条由锚兜，但兜到的是
 *    「红了不知道为什么」，本用例直接点名键）。
 *
 * ## 蕴含关系（`rtgi.gi_source = "ddgi"` ⟹ 要探针网格资源在场）**本刀不存在**
 * M1-A 没有任何消费者，判点也无从建（建了 = 恒真检查）。M1-B 接 pass 时按 `ao.mode` 的
 * `rtaoTlasSlotOrThrow` 先例补装配层判点，届时**必须**同时补一条实机验收
 * （`just smoke --set rtgi.gi_source=ddgi --set rtgi.enabled=false` 非零退出且日志点名）。
 * 此处不硬造一条读不到真值的断言（先例 = test_ao_mode 文件头同一段）。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `applyGiSourceKey` 的 `"ddgi"` 支删掉（落到未知值）→ 「两值各自命中」的 ddgi 格红
 *      （未知值那条用例用的是别的坏串，**不**跟着红——它测的不是这条支）。
 *   M2 `"sh9"` 支改成写 `GiSource::ddgi`（换序笔误）→ 「两值各自命中」的 sh9 格红
 *      （「缺块保默认」**不**跟着红：那条走的是成员初始化，不进赋值分支）。
 *   M3 未知值分支删掉（笔误静默保默认）→ 「未知值 fail-fast 且点名」红。
 *   M4 成员默认从 `sh9` 改成 `ddgi` → 「出厂默认」红（四枚截图锚的地基）。
 *   M5 枚举加一枚 `"off"` 档（本刀刻意**不做**）→ 「"off" 是未知值」红 —— 这条是**反向护栏**：
 *      将来谁想加 off，必须先过来改本用例并说明为什么 `rtgi.enabled=false` 那条逐位关法不够。
 *   M6 错误文案里删掉任一合法值（只报 "got xxx" 不报能写什么）→ 「未知值点名全部合法值」红。
 * 每条还原后重跑全量基线全绿（防线④）。
 */
#include <doctest/doctest.h>
#include <cstdint>
#include <string>
#include <filesystem>  // 临时 lua 落盘（GMF 例外清单成员，先例 test_ao_mode）
#include <fstream>

export module test_gi_source;

import rlstd;
import runtime_config;  // GiSource / loadRuntimeConfig

namespace RGL {
namespace {

/** 临时 lua 配置（先例 test_ao_mode::TempLua，同路径同纪律）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path() / ("rgl_cfg_" + std::string(tag) + ".lua")) {
		std::ofstream out(path_);
		out << body;
	}
	TempLua(const TempLua&) = delete;
	TempLua& operator=(const TempLua&) = delete;
	~TempLua() {
		std::error_code ec;
		std::filesystem::remove(path_, ec);
	}
	std::string pathStr() const { return path_.string(); }

  private:
	std::filesystem::path path_;
};

using S = GiSource;

/** 读一份 runtime.lua 取 `rtgi.gi_source`：成功写 `out` 返回 nullopt，失败返回错误消息。
 *  （不用 std::variant：rlstd 不导出 `<variant>`，而为一条测试引入 GMF 例外不值。） */
std::optional<std::string> loadGiSource(std::string_view body, S& out) {
	TempLua f("gi_source", body);
	auto r = loadRuntimeConfig(f.pathStr());
	if (!r)
		return std::string{r.error().message};
	out = r->giSource;
	return std::nullopt;
}

}  // namespace

TEST_CASE("GiSource：出厂默认 sh9（成员初始化路径，不看 lua 文件）") {
	// 这条是四枚截图锚的地基：默认值一旦变成 ddgi，出厂就跑探针网格那条 GI 路。
	// M4 的红点。
	CHECK(RuntimeConfig{}.giSource == S::sh9);
	// 枚举**只有两档**：没有 off（`rtgi.enabled = false` 是唯一的逐位关法）。
	// 这条 CHECK 的意义在"写不出第三档的取值"——将来加 off 必须先过来改这里并给理由（M5）。
	CHECK(static_cast<uint8_t>(S::sh9) == 0u);
	CHECK(static_cast<uint8_t>(S::ddgi) == 1u);
}

TEST_CASE("rtgi.gi_source 键：缺块/缺键保默认、两值各自命中、非字符串=缺键（applyAoModeKey 同族边界）") {
	S src = S::ddgi;  // 先置成**非默认**值：缺块臂若解析器根本不写回，也会读到 ddgi = 假绿
	{  // 缺块 = 默认 sh9（出厂态，四枚锚的构造性前提）
		src = S::ddgi;
		CHECK_FALSE(loadGiSource("return { headless = true }\n", src));
		CHECK(src == S::sh9);
	}
	{  // 空 rtgi 块 = 默认 sh9
		src = S::ddgi;
		CHECK_FALSE(loadGiSource("return { rtgi = {} }\n", src));
		CHECK(src == S::sh9);
	}
	// 两值各自命中：sh9 那条靠**显式写出**（与默认同值，所以它单独不构成阳性锚点——阳性锚点
	// 是下面 ddgi 那条：探针值 ≠ 默认，M1/M2 的红点）。
	struct Case { const char* lit; S want; };
	const Case cases[] = {{"sh9", S::sh9}, {"ddgi", S::ddgi}};
	for (const auto& c : cases) {
		src = S::sh9 == c.want ? S::ddgi : S::sh9;  // 先摆到**对面**那档，命中才有判别力
		CHECK_FALSE(loadGiSource(std::string("return { rtgi = { gi_source = \"") + c.lit + "\" } }\n", src));
		CHECK(src == c.want);
	}
	{  // 非字符串（布尔/数字）= 缺键保默认。⚠ 这是 `sol::optional<string>` 的**覆盖面边界**，
	   // 已写进同族键函数注释（applyMeshletShadowLodFallbackKey 的 ⚠ 条），不谎称 fail-fast。
		src = S::ddgi;
		CHECK_FALSE(loadGiSource("return { rtgi = { gi_source = true } }\n", src));
		CHECK(src == S::sh9);
	}
	{  // 🔴 无扁平键双读（两个真相源反模式）：顶层 `gi_source` 不是键，读它 = 保默认
		src = S::ddgi;
		CHECK_FALSE(loadGiSource("return { gi_source = \"ddgi\" }\n", src));
		CHECK(src == S::sh9);
	}
	{  // 🔴 键住在 rtgi 块内，**不**吃 `ao.mode` 那条通道：两枚选路键互不串台
		src = S::ddgi;
		CHECK_FALSE(loadGiSource("return { ao = { mode = \"rtao\" } }\n", src));
		CHECK(src == S::sh9);
	}
}

TEST_CASE("rtgi.gi_source 未知值 = 启动失败且点名键与全部合法值；\"off\" 也是未知值（M3/M5/M6 红点）") {
	// 笔误值静默回落 = DDGI 臂根本没跑而截图判据全绿（`aa` / `ao.mode` 同一条纪律）。
	// ⚠ 表里**不放** "sh9"/"ddgi"（合法值），也**不放**大小写混写的合法拼写——本判据按精确串比较。
	S src = S::sh9;
	for (const char* bad : {"sh8", "SH9", "Ddgi", "", "off", "OFF", "none", "rtgi", "ddgi2", "bake"}) {
		INFO("bad = " << bad);
		const auto msg =
			loadGiSource(std::string("return { rtgi = { gi_source = \"" ) + bad + "\" } }\n", src);
		REQUIRE(msg.has_value());
		// 点名键名（让人知道是哪个键错了）+ 点名两枚合法值（让人知道能写什么，M6）
		CHECK(msg->find("rtgi.gi_source") != std::string::npos);
		CHECK(msg->find("sh9") != std::string::npos);
		CHECK(msg->find("ddgi") != std::string::npos);
	}
	// 🔴 "off" 也是未知值（本键没有 off 档不是遗漏：`rtgi.enabled = false` 才是逐位的关法，
	// M5 的反向护栏——想加 off 的人必须先过来解释为什么那条不够）。它与其它坏串走同一条出口：
	// 文案只给两个合法值 + 点名实际写到的坏值，**不**夹带「你是不是想关 GI」这类猜测——
	// 猜错方向的提示比没有提示更贵（本键的合法值只有两个，全列出来就够了）。
	const auto msg = loadGiSource("return { rtgi = { gi_source = \"off\" } }\n", src);
	REQUIRE(msg.has_value());
	CHECK(msg->find("rtgi.gi_source") != std::string::npos);
	CHECK(msg->find("off") != std::string::npos);  // 点名**实际写到的**那个坏值
}

}  // namespace RGL
