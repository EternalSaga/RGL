module;
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

// 材质接线表（configs/material_wiring.lua）装载器判据。零设备（Lua 解析 + 查表 + dump）。
// 被测 = kdx/base/material_wiring.cppm(:impl)。
//
// ## 变异步红线（每条变异 → 哪条用例红）
// 1. 未知键 lint 删掉 → 「未知键拒收 + 点名」红。
// 2. reqStr 的 reqStr/空串分支删掉 → 「缺键/空串/非串三种各点名」红。
// 3. spec 重名检查删掉 → 「spec 重名拒」红。
// 4. family 枚举闸门删掉 → 「非法族拒 + 点名合法值」红。
// 5. spec 存在对账删掉 → 「route 指向不存在的 spec 拒」红。
// 6. route 重名检查删掉 → 「style×family 重拒」红。
// 7/8（刀 B 作废）：旧版"两族同数成对"是 4×2 格时代的产物，deferred 类别运行时化后无
//    风格维度、不再要求成对——这两条改成单族档/不成对档**必须装载成功**的正向判据。
// 9. resolveSpecName 缺格回落删掉 → 「pbr 风格回落到族 fallback」红。
// 10. syntheticStyleLua 从数据档派生改回硬编码 → 「合成段与档同源」红。
// 11. dumpWiring 的 SPV 存在性删掉 → 「MISSING 与 OK 可分」红。
// 12. mode 名解析放宽（接受任意字符串/不查 RenderMode 清单）→ 「非法 mode 拒收」红。
export module test_material_wiring;

import kdxstd;
import render_mode;
import material_wiring;

using namespace Knodax;

namespace {

namespace fs = std::filesystem;

std::string writeTemp(const std::string& name, const std::string& src)
{
	fs::path p = fs::temp_directory_path() / name;
	std::ofstream out(p, std::ios::binary);
	out.write(src.data(), static_cast<std::streamsize>(src.size()));
	return p.string();
}

// 合法最小档：两族同数同形、spec 齐备、pattern 空。
const char* kGood = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = {
    { name = "d0", mesh = "m.spv", frag = "d0.spv" },
    { name = "d1", mesh = "m.spv", frag = "d1.spv" },
    { name = "t0", mesh = "m.spv", frag = "t0.spv" },
    { name = "t1", mesh = "m.spv", frag = "t1.spv" },
  },
  routes = {
    { mode = "vegetation", family = "deferred", spec = "d1" },
    { mode = "vegetation", family = "transparent", spec = "t1" },
  },
}
)";

/// 精确子串替换（找不到就返回原串，让断言去红，不让 replace 越界）。
std::string sub(std::string src, const std::string& from, const std::string& to)
{
	const auto pos = src.find(from);
	if (pos != std::string::npos)
		src.replace(pos, from.size(), to);
	return src;
}

}  // namespace

TEST_CASE("material wiring：合法档装载 + 四段条数")
{
	const auto path = writeTemp("kdx_wiring_good.lua", kGood);
	auto w = loadMaterialWiring(path);
	REQUIRE(w.has_value());
	CHECK(w->fallback.deferred == "d0");
	CHECK(w->fallback.transparent == "t0");
	CHECK(w->specs.size() == 4);
	CHECK(w->routes.size() == 2);
	fs::remove(path);
}

TEST_CASE("material wiring：resolveSpecName 命中/缺格回落/pbr 回落")
{
	const auto path = writeTemp("kdx_wiring_resolve.lua", kGood);
	auto w = loadMaterialWiring(path);
	REQUIRE(w.has_value());
	CHECK(w->routes[0].mode == RenderMode::Vegetation);
	CHECK(resolveSpecName(*w, RenderMode::Vegetation, WiringFamily::Deferred) == "d1");
	CHECK(resolveSpecName(*w, RenderMode::Vegetation, WiringFamily::Transparent) == "t1");
	// OpaquePbr 不上榜 = 两族的回落值本身（这不是"缺格"，是设计点）。
	CHECK(resolveSpecName(*w, RenderMode::OpaquePbr, WiringFamily::Deferred) == "d0");
	CHECK(resolveSpecName(*w, RenderMode::OpaquePbr, WiringFamily::Transparent) == "t0");
	CHECK(resolveSpecName(*w, RenderMode::Light, WiringFamily::Deferred) == "d0");
	const auto* s = findSpec(*w, "t1");
	REQUIRE(s != nullptr);
	CHECK(s->frag == "t1.spv");
	CHECK(findSpec(*w, "nope") == nullptr);
	fs::remove(path);
}

TEST_CASE("material wiring：未知顶层键拒收")
{
	const auto path = writeTemp("kdx_wiring_unknown.lua", sub(kGood, "fallback =", "foobar ="));
	auto w = loadMaterialWiring(path);
	CHECK(!w.has_value());
	fs::remove(path);
}

TEST_CASE("material wiring：必填键缺失/空串/非串三种拒收")
{
	// 非串 / 空串各改一处名为 d0 的 fallback.deferred（同一个键的三种坏形态）。
	// CHECK 是函数式宏：嵌套调用里的逗号会被拆成宏参数，故先算到变量再断言。
	const auto p1 = writeTemp("kdx_wiring_nonstring.lua",
		sub(kGood, "deferred = \"d0\"", "deferred = 42"));
	const auto p2 = writeTemp("kdx_wiring_empty.lua",
		sub(kGood, "deferred = \"d0\"", "deferred = \"\""));
	const auto p3 = writeTemp("kdx_wiring_missing.lua",
		sub(kGood, "deferred = \"d0\"", ""));
	CHECK(!loadMaterialWiring(p1).has_value());
	CHECK(!loadMaterialWiring(p2).has_value());
	CHECK(!loadMaterialWiring(p3).has_value());
	fs::remove(p1); fs::remove(p2); fs::remove(p3);
}

TEST_CASE("material wiring：spec 重名拒收")
{
	const auto path = writeTemp("kdx_wiring_dup_spec.lua", sub(kGood,
		"{ name = \"d1\", mesh = \"m.spv\", frag = \"d1.spv\" }",
		"{ name = \"d0\", mesh = \"m.spv\", frag = \"d1.spv\" }"));
	CHECK(!loadMaterialWiring(path).has_value());
	fs::remove(path);
}

TEST_CASE("material wiring：route 指向不存在的 spec 拒收")
{
	const auto path = writeTemp("kdx_wiring_ghost_spec.lua",
		sub(kGood, "spec = \"d1\"", "spec = \"ghost\""));
	CHECK(!loadMaterialWiring(path).has_value());
	fs::remove(path);
}

TEST_CASE("material wiring：非法族拒收")
{
	const auto path = writeTemp("kdx_wiring_bad_family.lua",
		sub(kGood, "family = \"deferred\"", "family = \"deffered\""));
	CHECK(!loadMaterialWiring(path).has_value());
	fs::remove(path);
}

TEST_CASE("material wiring：单族 routes 合法（刀 B deferred 无风格维度，不再要求两族成对）")
{
	// 材质类别收敛刀 B：deferred 族一份覆盖所有类别、没有 routes；透明族可独自有 routes。
	// 旧版"两族必须同数成对"是 4×2 格时代的产物，已作废——单族档必须装载成功。
	const std::string src = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" },
            { name = "t0", mesh = "m.spv", frag = "t0.spv" } },
  routes = { { mode = "light", family = "transparent", spec = "t0" } },
}
)";
	const auto path = writeTemp("kdx_wiring_single_family.lua", src);
	auto w = loadMaterialWiring(path);
	REQUIRE(w.has_value());
	CHECK(w->routes.size() == 1);
	CHECK(w->routes[0].family == WiringFamily::Transparent);
	CHECK(resolveSpecName(*w, RenderMode::Light, WiringFamily::Deferred) == "d0");  // deferred 恒回落
	fs::remove(path);
}

TEST_CASE("material wiring：两族不逐 style 成对合法（刀 B 后两族独立）")
{
	const std::string src = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" },
            { name = "t0", mesh = "m.spv", frag = "t0.spv" } },
  routes = { { mode = "light", family = "deferred", spec = "d0" },
             { mode = "unlit_emissive", family = "transparent", spec = "t0" } },
}
)";
	const auto path = writeTemp("kdx_wiring_unpaired.lua", src);
	auto w = loadMaterialWiring(path);
	CHECK(w.has_value());  // 新版：两族不再要求成对
	fs::remove(path);
}

TEST_CASE("material wiring：style×family 重名拒收")
{
	const std::string src = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" },
            { name = "t0", mesh = "m.spv", frag = "t0.spv" } },
  routes = { { mode = "light", family = "deferred", spec = "d0" },
             { mode = "light", family = "deferred", spec = "d0" },
             { mode = "unlit_emissive", family = "transparent", spec = "t0" } },
}
)";
	const auto path = writeTemp("kdx_wiring_dup_route.lua", src);
	CHECK(!loadMaterialWiring(path).has_value());
	fs::remove(path);
}

TEST_CASE("material wiring：合成 profile 的 styles 段从数据档派生")
{
	const std::string src = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" },
            { name = "t0", mesh = "m.spv", frag = "t0.spv" } },
  routes = { { mode = "unlit_emissive", family = "deferred", spec = "d0" },
             { mode = "unlit_emissive", family = "transparent", spec = "t0" } },
}
)";
	const auto path = writeTemp("kdx_wiring_synth.lua", src);
	auto w = loadMaterialWiring(path);
	REQUIRE(w.has_value());
	const std::string lua = syntheticStyleLua(*w);
	CHECK(lua.find("deferred_styles = { unlit_emissive = \"d0\" }") != std::string::npos);
	CHECK(lua.find("transparent_styles = { unlit_emissive = \"t0\" }") != std::string::npos);
	CHECK(lua.find("material_styles") == std::string::npos);
	fs::remove(path);
}

TEST_CASE("material wiring：文本层重复键守卫（真 Lua 折叠同名键，解析后数不出）")
{
	// 合法档：文本键数 == 解析条目数 → 过。
	CHECK(loadMaterialWiringText(kGood, "good").has_value());
	// specs 里写两条 name="d0"：解析后 specs.size()==4（去重后 name 仍 4 个），但文本
	// 出现 5 次 name= → 守卫抓出（这是 schema 校验"spec 名重"之外的第二道闸：
	// 这里改的是 fallback 的 deferred 重复，解析后只剩一个，schema 查不出，文本层抓）。
	const std::string dupFallback = R"(
return {
  fallback = { deferred = "d0", deferred = "d1", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" } },
  routes = { { mode = "unlit_emissive", family = "deferred", spec = "d0" } },
}
)";
	auto r = loadMaterialWiringText(dupFallback, "dup_fallback");
	CHECK(!r.has_value());  // deferred 文本出现 2 次，解析 fallback 只有 1 个 → 拒
}

TEST_CASE("material wiring：mode 非法/旧 style 键拒收（只接受 RenderMode canonical 名）")
{
	// 旧 style 值（"unlit"）与拼错值都不是 RenderMode 显示名 ⟹ 装载期拒（不静默回落）。
	const auto p1 = writeTemp("kdx_wiring_bad_mode.lua",
		sub(kGood, "mode = \"vegetation\"", "mode = \"unlit\""));
	const auto p2 = writeTemp("kdx_wiring_ghost_mode.lua",
		sub(kGood, "mode = \"vegetation\"", "mode = \"proc_ghost\""));
	const auto p3 = writeTemp("kdx_wiring_style_key.lua",
		sub(kGood, "mode = \"vegetation\"", "style = \"vegetation\""));
	CHECK(!loadMaterialWiringText(sub(kGood, "mode = \"vegetation\"", "mode = \"unlit\""), "bad_mode").has_value());
	CHECK(!loadMaterialWiringText(sub(kGood, "mode = \"vegetation\"", "mode = \"proc_ghost\""), "ghost_mode").has_value());
	CHECK(!loadMaterialWiringText(sub(kGood, "mode = \"vegetation\"", "style = \"vegetation\""), "style_key").has_value());
	fs::remove(p1); fs::remove(p2); fs::remove(p3);
}

TEST_CASE("material wiring：dump 的 SPV 存在性 MISSING/OK 可分 + 顺序确定")
{
	const std::string src = R"(
return {
  fallback = { deferred = "d0", transparent = "t0" },
  specs = { { name = "d0", mesh = "m.spv", frag = "d0.spv" },
            { name = "t0", mesh = "m.spv", frag = "t0.spv" } },
  routes = { { mode = "unlit_emissive", family = "deferred", spec = "d0" },
             { mode = "unlit_emissive", family = "transparent", spec = "t0" } },
}
)";
	const auto path = writeTemp("kdx_wiring_dump.lua", src);
	auto w = loadMaterialWiring(path);
	REQUIRE(w.has_value());
	const auto d = dumpWiring(*w, "");  // 纯文本：不查盘
	CHECK(d.routeCount == 2);
	CHECK(d.text.find("d0 <- m.spv | d0.spv") != std::string::npos);
	CHECK(d.text.find("MISSING") == std::string::npos);

	fs::path dir = fs::temp_directory_path() / "kdx_wiring_spv";
	fs::create_directories(dir);
	{ std::ofstream(dir / "m.spv") << "x"; }
	{ std::ofstream(dir / "d0.spv") << "yy"; }
	// t0.spv 故意缺
	const auto d2 = dumpWiring(*w, dir.string());
	CHECK(!d2.allSpvPresent);
	CHECK(d2.text.find("m.spv OK 1B") != std::string::npos);
	CHECK(d2.text.find("t0.spv MISSING") != std::string::npos);
	const auto d3 = dumpWiring(*w, dir.string());
	CHECK(d2.text == d3.text);  // 逐字节确定
	fs::remove_all(dir);
	fs::remove(path);
}
