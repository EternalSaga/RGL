module;
/**
 * test_tonemap_curve —— **tonemap 曲线档**（configs/runtime.lua `tonemap.curve`，P1-F1）
 * 的纯逻辑层：两态键解析 + 出厂默认 + 「不冒充 AgX」的命名边界。
 *
 * 被测对象 = `rgl/base/runtime_config.cppm`（`TonemapCurve`）+
 * `rgl/base/runtime_config_failfast.cppm`（`applyTonemapCurveKey`，经 `loadRuntimeConfig` 打）。
 * **不是** `TEST_SUITE("gpu")`：一个设备都不碰（判据 = 「需不需要一个 VkDevice 才能跑」）。
 *
 * ## 为什么值得测（截图与 gates 都看不出来的那类）
 * 本键选的是 tonemap 的 **SPV 变体**（aces = 红线锚那份 / filmic = 自有曲线）。失效形态
 * 全都不崩：
 *  · 笔误值被静默回落成 aces ⟹「以为在看新曲线的图、实际跑的是 ACES」，而两张图都长得
 *    像正常画面（`aa` / `ao.mode` 当年立 fail-fast 纪律的同一批假绿）；
 *  · 缺块回落路径被删 ⟹ 出厂默认变成 filmic ⟹ 红线锚当场全红（锚能兜，但兜到的是「红了
 *    不知道为什么」，本用例直接点名键）；
 *  · 枚举被顺手塞进第三档（例如有人真去接 AgX）⟹ 下面「只有两档」的断言红，逼他先过来
 *    改用例并说明新档的 SPV / 锚 / 读数。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `applyTonemapCurveKey` 的 `"filmic"` 支删掉（落到未知值）→「两值各自命中」的
 *      filmic 格红（未知值那条用别的坏串，不跟着红）。
 *   M2 `"aces"` 支改成写 `TonemapCurve::filmic`（换序笔误）→「两值各自命中」的 aces 格红。
 *   M3 未知值分支删掉（笔误静默保默认）→「未知值 fail-fast 且点名」红。
 *   M4 成员初始化改成 filmic → 第一条用例红（红线锚的地基）。
 *   M5 加第三档（AgX 等）→「只有两档」红。
 * 每条还原后重跑全量基线全绿（防线④）。
 */
#include <doctest/doctest.h>
#include <cstdint>
#include <string>
#include <filesystem>  // 临时 lua 落盘（GMF 例外清单成员，先例 test_ao_mode）
#include <fstream>

export module test_tonemap_curve;

import rlstd;
import runtime_config;  // TonemapCurve / loadRuntimeConfig

namespace RGL {
namespace {

/** 临时 lua 配置（先例 test_ao_mode::TempLua，同路径同纪律）。 */
class TempLua {
  public:
	TempLua(std::string_view tag, std::string_view body)
	: path_(std::filesystem::temp_directory_path()
		/ ("rgl_cfg_" + std::string(tag) + ".lua")) {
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

using C = TonemapCurve;

/** 读一份 runtime.lua 取 `tonemap.curve`：成功写 `out` 返回 nullopt，失败返回错误消息。 */
std::optional<std::string> loadCurve(std::string_view body, C& out) {
	TempLua f("tonemap_curve", body);
	auto r = loadRuntimeConfig(f.pathStr());
	if (!r)
		return std::string{r.error().message};
	out = r->tonemapCurve;
	return std::nullopt;
}

}  // namespace

TEST_CASE("TonemapCurve：出厂默认 aces（成员初始化路径，不看 lua 文件）") {
	// 红线锚的地基：默认一旦变成 filmic，出厂画面整批换曲线。
	CHECK(RuntimeConfig{}.tonemapCurve == C::aces);
	// 枚举**只有两档**：想加第三档（真 AgX 等）必须先改这里并说明它的 SPV / 锚 / 读数。
	CHECK(static_cast<uint8_t>(C::aces) == 0u);
	CHECK(static_cast<uint8_t>(C::filmic) == 1u);
}

TEST_CASE("tonemap.curve 键：缺块/缺键保默认、两值各自命中、非字符串=缺键") {
	C curve = C::filmic;  // 先置成非默认：缺块臂若根本不写回，也会读到 filmic = 假绿
	{  // 缺块 = 默认 aces（出厂态）
		curve = C::filmic;
		CHECK_FALSE(loadCurve("return { headless = true }\n", curve));
		CHECK(curve == C::aces);
	}
	{  // 空块 = 默认 aces
		curve = C::filmic;
		CHECK_FALSE(loadCurve("return { tonemap = {} }\n", curve));
		CHECK(curve == C::aces);
	}
	struct Case { const char* lit; C want; };
	const Case cases[] = {{"aces", C::aces}, {"filmic", C::filmic}};
	for (const auto& c : cases) {
		curve = c.want == C::aces ? C::filmic : C::aces;  // 摆到对面：命中才有判别力
		CHECK_FALSE(loadCurve(std::string("return { tonemap = { curve = \"") + c.lit
			+ "\" } }\n", curve));
		CHECK(curve == c.want);
	}
	{  // 非字符串 = 缺键保默认（`LuaValue::asString()` 的覆盖面边界，同 ao.mode）
		curve = C::filmic;
		CHECK_FALSE(loadCurve("return { tonemap = { curve = true } }\n", curve));
		CHECK(curve == C::aces);
	}
	{  // 无扁平键双读：顶层 `tonemap_curve` 不是键
		curve = C::filmic;
		CHECK_FALSE(loadCurve("return { tonemap_curve = \"filmic\" }\n", curve));
		CHECK(curve == C::aces);
	}
}

TEST_CASE("tonemap.curve 未知值 = 启动失败且点名键与全部合法值；\"agx\" 也是未知值") {
	C curve = C::aces;
	// ⚠ "agx" 特意在表里：本曲线是 AgX-like 的自有 filmic，**不叫 agx**（不是标准 AgX）。
	//    谁真想接 AgX，先改命名与实现，再过来改本用例。
	for (const char* bad : {"aces2", "ACES", "Filmic", "", "agx", "AGX", "none"}) {
		INFO("bad = " << bad);
		const auto msg = loadCurve(std::string("return { tonemap = { curve = \"") + bad
			+ "\" } }\n", curve);
		REQUIRE(msg.has_value());
		CHECK(msg->find("tonemap.curve") != std::string::npos);
		CHECK(msg->find("aces") != std::string::npos);
		CHECK(msg->find("filmic") != std::string::npos);
	}
}

}  // namespace RGL
