module;
/**
 * test_ao_mode —— **AO 双通道选路**（configs/runtime.lua `ao.mode`，2026-11-06）的纯逻辑层：
 * 两态键解析 + scene data 线上编码 + 「没有 off 档」这条设计决定。
 *
 * 被测对象 = `rgl/runtime_config.cppm`（`AoMode` / `aoModeSceneValue`）+
 * `rgl/runtime_config_failfast.cppm`（`applyAoModeKey`，经 `loadRuntimeConfig` 打）。
 * **不是** `TEST_SUITE("gpu")`：一个设备都不碰（判据 = 「需不需要一个 VkDevice 才能跑」）。
 *
 * ## 为什么值得测（截图与 gates 都看不出来的那类）
 * 这条键决定**跑的是哪条渲染通道**（pass 身份 / 管线条目 / SPV / 施加点四者一起换）。它的失效
 * 形态全都不崩：
 *  · 笔误值被静默回落成 ssao ⟹ 「rtao 臂根本没跑而截图判据全绿」（`aa` / `meshlet.coplanar`
 *    当年立 fail-fast 纪律的同一批假绿，本键同样致命——本刀的主判据就是「两臂成片必须不同」）；
 *  · 线上编码写错（1↔2 或都写 1）⟹ 施加点选错，AO 乘到一项出厂恒为 0 的东西上 = **画面零变化**
 *    而日志一切正常。那**正是债-184 的形状**（`ao.strength` 0↔1 两张截图逐位相同），所以编码
 *    这一位必须有独立于图像的机器判据；
 *  · 缺块回落路径若被删，出厂默认会变成 rtao ⟹ 四枚截图锚当场全红（这条由锚兜，但兜到的是
 *    「红了不知道为什么」，本用例直接点名键）。
 *
 * ## 蕴含关系（`ao.mode = "rtao"` ⟹ 要 `rtgi.enabled`）**不在本文件**
 * 判点是 `main:impl::rtaoTlasSlotOrThrow`，它住在 `main` 的模块实现分区（`main:impl`），
 * 而 `main` 不是可 import 的库（它就是可执行文件本体）——把它搬进可测的库需要新造一层
 * 「烘焙在场性」抽象，那是为一条 3 行判据开一个模块，不划算。它的机器证据 = 启动期实机：
 * `just smoke --set ao.mode=rtao --set rtgi.enabled=false` 必须**非零退出且日志点名**
 * （验收清单第 4 条）。此处不硬造一条读不到真值的断言。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `applyAoModeKey` 的 `"rtao"` 支删掉（落到未知值）→ 「两值各自命中」的 rtao 格红
 *      （未知值那条用例用的是别的坏串，**不**跟着红——它测的不是这条支）。
 *   M2 `"ssao"` 支改成写 `AoMode::rtao`（换序笔误）→ 「两值各自命中」的 ssao 格红
 *      （「缺块保默认」**不**跟着红：那条走的是成员初始化，不进赋值分支）。
 *   M3 未知值分支删掉（笔误静默保默认）→ 「未知值 fail-fast 且点名」红。
 *   M4 `aoModeSceneValue` 的 1.0f/2.0f 互换 → 「线上编码」两条红 + 与 shader 侧
 *      `readAoMode()` 的 `< 1.5 / > 1.5` 判据分家（施加点选错，画面零变化那种错）。
 *   M5 `aoModeSceneValue` 改成 0.0f/1.0f → 「线上编码」红（0 与「本字段没写过」不可分）。
 *   M6 加一枚 `"off"` 档（本刀刻意**不做**）→ 「"off" 是未知值」红 —— 这条是**反向护栏**：
 *      将来谁想加 off，必须先过来改本用例并说明为什么 strength=0 那条逐位旁路不够。
 * 每条还原后重跑全量基线全绿（防线④）。
 */
#include <doctest/doctest.h>
#include <cstdint>
#include <string>
#include <filesystem>  // 临时 lua 落盘（GMF 例外清单成员，先例 test_mdi_direct_emu）
#include <fstream>

export module test_ao_mode;

import rlstd;
import runtime_config;  // AoMode / aoModeSceneValue / loadRuntimeConfig

namespace RGL {
namespace {

/** 临时 lua 配置（先例 test_mdi_direct_emu::TempLua，同路径同纪律）。 */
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

using M = AoMode;

/** 读一份 runtime.lua 取 `ao.mode`：成功写 `out` 返回 nullopt，失败返回错误消息。
 *  （不用 std::variant：rlstd 不导出 `<variant>`，而为一条测试引入 GMF 例外不值。） */
std::optional<std::string> loadAoMode(std::string_view body, AoMode& out) {
	TempLua f("ao_mode", body);
	auto r = loadRuntimeConfig(f.pathStr());
	if (!r)
		return std::string{r.error().message};
	out = r->aoMode;
	return std::nullopt;
}

}  // namespace

TEST_CASE("AoMode：出厂默认 ssao（成员初始化路径，不看 lua 文件）") {
	// 这条是四枚截图锚的地基：默认值一旦变成 rtao，出厂就跑射线通道（而 rtao 蕴含 rtgi.enabled，
	// 在 RT 关的机器上直接起不来）。M2 的红点之一。
	CHECK(RuntimeConfig{}.aoMode == M::ssao);
	// 枚举**只有两档**：没有 off（`ao.strength = 0` 是唯一的关法，且它是逐位的）。
	// 这条 CHECK 的意义在"写不出第三档的取值"——将来加 off 必须先过来改这里并给理由。
	CHECK(static_cast<uint8_t>(M::ssao) == 0u);
	CHECK(static_cast<uint8_t>(M::rtao) == 1u);
}

TEST_CASE("aoModeSceneValue：1 = ssao / 2 = rtao（两值互异、都不是 0、与枚举序解耦）") {
	// 期望值出处 = scene.slang `RtgiParamsBlock::aoParams` 的注释（1 = SSAO 乘 IBL、2 = RTAO
	// 乘 GI）与消费侧的 `< 1.5 / > 1.5` 判据，**不抄被测码**。M4/M5 的红点。
	CHECK(aoModeSceneValue(M::ssao) == 1.0f);
	CHECK(aoModeSceneValue(M::rtao) == 2.0f);
	// 🔴 都不为 0：0 = 「本字段没人写过」，与 ssao 档必须可分（编码选择的理由在声明处注释）。
	CHECK(aoModeSceneValue(M::ssao) != 0.0f);
	CHECK(aoModeSceneValue(M::rtao) != 0.0f);
	// 两值可分（若两档编出同一个数，施加点选路就是恒假的死判据——债-184 的机器形态）
	CHECK(aoModeSceneValue(M::ssao) != aoModeSceneValue(M::rtao));
	// 与枚举底层序**解耦**：编码是 1 起，不是 `static_cast<float>(mode)`（那样 ssao 会变 0）。
	CHECK(aoModeSceneValue(M::ssao) != static_cast<float>(static_cast<uint8_t>(M::ssao)));
}

TEST_CASE("ao.mode 键：缺块/缺键保默认、两值各自命中、非字符串=缺键（applyAaKey 同族边界）") {
	AoMode mode = M::rtao;  // 先置成**非默认**值：缺块臂若解析器根本不写回，也会读到 rtao = 假绿
	{  // 缺块 = 默认 ssao（出厂态，四枚锚的构造性前提）
		mode = M::rtao;
		CHECK_FALSE(loadAoMode("return { headless = true }\n", mode));
		CHECK(mode == M::ssao);
	}
	{  // 空块 = 默认 ssao
		mode = M::rtao;
		CHECK_FALSE(loadAoMode("return { ao = {} }\n", mode));
		CHECK(mode == M::ssao);
	}
	// 两值各自命中：ssao 那条靠**显式写出**（与默认同值，所以它单独不构成阳性锚点——阳性锚点
	// 是下面 rtao 那条：探针值 ≠ 默认，M1/M2 的红点）。
	struct Case { const char* lit; M want; };
	const Case cases[] = {{"ssao", M::ssao}, {"rtao", M::rtao}};
	for (const auto& c : cases) {
		mode = M::ssao == c.want ? M::rtao : M::ssao;  // 先摆到**对面**那档，命中才有判别力
		CHECK_FALSE(loadAoMode(std::string("return { ao = { mode = \"") + c.lit + "\" } }\n", mode));
		CHECK(mode == c.want);
	}
	{  // 非字符串（布尔/数字）= 缺键保默认。⚠ 这是 `sol::optional<string>` 的**覆盖面边界**，
	   // 已写进同族键函数注释（applyMeshletShadowLodFallbackKey 的 ⚠ 条），不谎称 fail-fast。
		mode = M::rtao;
		CHECK_FALSE(loadAoMode("return { ao = { mode = true } }\n", mode));
		CHECK(mode == M::ssao);
	}
	{  // 🔴 无扁平键双读（两个真相源反模式）：顶层 `ao_mode` 不是键，读它 = 保默认
		mode = M::rtao;
		CHECK_FALSE(loadAoMode("return { ao_mode = \"rtao\" }\n", mode));
		CHECK(mode == M::ssao);
	}
}

TEST_CASE("ao.mode 未知值 = 启动失败且点名键与全部合法值；\"off\" 也是未知值（M3/M6 红点）") {
	// 笔误值静默回落 = rtao 臂根本没跑而截图判据全绿（`aa` / `meshlet.coplanar` 同一条纪律，
	// 本键尤其致命：本刀的主判据就是「两臂成片必须不同」）。
	// ⚠ 表里**不放** "rtao"/"ssao"（合法值），也**不放**大小写混写的合法拼写——本判据按精确串比较。
	AoMode mode = M::ssao;
	for (const char* bad : {"rtaa", "SSAO", "Rtao", "", "off", "OFF", "none", "rt"}) {
		INFO("bad = " << bad);
		const auto msg = loadAoMode(std::string("return { ao = { mode = \"") + bad + "\" } }\n", mode);
		REQUIRE(msg.has_value());
		// 点名键名（让人知道是哪个键错了）+ 点名两枚合法值（让人知道能写什么）
		CHECK(msg->find("ao.mode") != std::string::npos);
		CHECK(msg->find("ssao") != std::string::npos);
		CHECK(msg->find("rtao") != std::string::npos);
	}
	// 🔴 "off" 的失败消息额外点名**正确的关法**：本键没有 off 档不是遗漏，是「strength = 0
	// 才是逐位的关法」这条设计决定（M6 的反向护栏：想加 off 的人必须先过来解释为什么不够）。
	const auto msg = loadAoMode("return { ao = { mode = \"off\" } }\n", mode);
	REQUIRE(msg.has_value());
	CHECK(msg->find("ao.strength") != std::string::npos);
}

}  // namespace RGL
