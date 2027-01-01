module;
/**
 * test_lua_config —— 配置层值句柄 `LuaValue` 的 **nil / false / 类型不符** 三态边界
 * （被测模块 = `kdx/lua_config.cppm`，kdxbase，零设备）。
 *
 * ## 为什么只有这一条缝值得单测
 * 全项目每一枚可选配置键的「缺省回落默认」都落在同一个判据上：`asXxx()` 什么时候给值。
 * 2026-11-10 配置层从 sol2 迁到 lua_cpp 时，读取侧的**形状**没变（`sol::optional<bool>`
 * → `LuaValue::asBool()`，都是「拿不到值 = nullopt」），但**谁被算作拿不到值**是这台 VM
 * 的语义，不是我们代码里的 `if`。三态里最容易写错的是 `false`：Lua 的 `false` 是一个
 * **真实存在的值**，而「缺键」才是 nil。把两者混成一个（`asBool()` 对 false 返回 nullopt、
 * 或 `valid()` 对 false 返回 false）不会让任何配置**报错**，只会让「显式关门」那条路
 * 静默变回默认开——`coordinate.rebase` 的对照臂正依赖它。
 *
 * 本文件只吃 `parseLuaConfig(source, chunk)`，**不落临时文件**：判据全在句柄层，
 * 要文件系统只会让它慢和脏。消费方拿到 nullopt 之后怎么办（= 保默认）不归本文件，
 * 那条在 `tests/test_scene_config.cppm` 的 coordinate.rebase 用例里。
 *
 * 沙箱面（`Lib::None` ⟹ `dofile`/`loadfile`/`require`/`package` 不可用）**不在本文件重复**：
 * 判据已存在 = `tests/test_asset_profile.cppm` 的两条「沙箱」用例，且它走的就是本模块的
 * `loadLuaConfigFile`（`kdx/asset_profile.cppm` 只 import 本模块，没有第二台 VM）。
 *
 * ## 期望值出处（独立于被测实现）
 * Lua 参考语义两条：① `false` 与 `nil` 是两个不同的值，只有后者表示「没有」；
 * ② 表构造器里 `k = nil` 与根本不写 `k` 不可分（键不存在）。
 * 加上本模块自己声明的纪律（`lua_config.cppm` 类注释：「所有转换在类型不符时返回 nullopt，
 * 不抛异常」）——本文件钉的就是这条纪律有没有真的成立：Lua 里 `0` 与 `""` 都是 truthy，
 * 任何按 truthiness 实现的 `asBool()` 都会在这几条上红。
 *
 * ## 变异红线声明（哪个变异让我红）
 *   M1 `asBool()` 改成 truthiness（`return get_type() != LuaType::Nil`，即非 nil 即 true）
 *      → 「类型不符一律不给值」整组红（string / 1 / 0 / table / "" 五格）。
 *   M2 `asBool()` 把 `false` 当 nil（`return node->boolean ? std::optional<bool>{true}
 *      : std::nullopt`）→ 「false 是值不是缺键」红。**这条是本文件存在的理由**：
 *      消费方那条显式 false 用例也会红，但它读不出「是 asBool 错了还是 readBoolKey 错了」，
 *      本文件直接点名到句柄。
 *   M3 `valid()` 改成恒 true → 「缺键 = nil」「显式 nil 与缺键不可分」两格红。
 *   M4 `valid()` 改成看值不看类型（`node->boolean` 之类，把 false 判成无效）
 *      → 「false 是值」那格的 `valid()` 断言红。
 *   M5 `LuaTable::operator[](std::string_view)` 的键类型判据退化（例如命中第一个条目）
 *      → 缺键格反而拿到值 ⟹ M3 那组红；而「值在场」前置断言（第二条用例的 `CHECK(v.valid())`）
 *      会同时把「退化成了什么都读不到」那种反向退化也抓住。
 *   M6 数组索引回填把下标记错（例如 i+1 或漏掉边界）→「大数组下标读取」逐元素断言红。
 *   M7 `parseLuaConfigWithLimits` 忽略源码字节/指令预算/内存上限任一档 →
 *      「资源上限三档各自点名」对应那条红（阳性锚点先断言宽松上限能过）。
 * 每条还原后重跑全量基线全绿。
 */
#include <doctest/doctest.h>
#include <cstdint>
#include <initializer_list>
#include <string>

export module test_lua_config;

import kdxstd;
import file_io;
import lua_config;
import lua_roles_generated;

namespace Knodax {
namespace {

/** 解析一段配置源码取根表。失败时把源码与错误消息一起 REQUIRE 出来（用例不跟错误消息纠缠）。 */
template <std::size_t N>
LuaTable rootOf(const char (&source)[N]) {
	auto loaded = parseLuaConfig(source, "test_lua_config");
	if (!loaded.has_value())
		FAIL("装载失败：" << source << " ⟹ " << loaded.error());
	return *loaded;
}

}  // namespace

TEST_CASE("LuaValue::asBool：false 是**值**不是缺键（nil / false / true 三态可分）") {
	// M2 的主判据。三态若塌成两态，「显式关门」与「没写」就不可分，而配置层全部
	// 「缺字段 = 不改」的语义都建立在它们可分之上。
	const LuaTable root = rootOf("return { t = true, f = false, n = nil }\n");

	const LuaValue t = root["t"];
	CHECK(t.valid());
	CHECK(t.get_type() == LuaType::Boolean);
	REQUIRE(t.asBool().has_value());
	CHECK(*t.asBool() == true);

	const LuaValue f = root["f"];
	CHECK(f.valid());                    // M4
	CHECK(f.get_type() == LuaType::Boolean);
	REQUIRE(f.asBool().has_value());     // M2：false 不是 nullopt
	CHECK(*f.asBool() == false);

	// 显式 `n = nil` 与根本不写的键**不可分**（Lua 参考语义：键不存在）。
	const LuaValue n = root["n"];
	CHECK_FALSE(n.valid());              // M3
	CHECK(n.get_type() == LuaType::Nil);
	CHECK_FALSE(n.asBool().has_value());
	const LuaValue missing = root["never_written"];
	CHECK_FALSE(missing.valid());        // M3
	CHECK(missing.get_type() == LuaType::Nil);
	CHECK_FALSE(missing.asBool().has_value());
	// 两条逐态相同：只钉「都 nullopt」会放过「nil 给 nullopt、缺键给 false」这种半吊子。
	CHECK(n.get_type() == missing.get_type());
	CHECK(n.asBool().has_value() == missing.asBool().has_value());
}

TEST_CASE("LuaValue::asBool：类型不符一律不给值（不做 Lua truthiness 转换）") {
	// M1 的主判据。Lua 里 0 与 "" 都是 truthy，所以「非 nil 即真」这种实现**恰好**会把
	// `rebase = 0` 读成门开——而配置层要的口径是「这不是布尔值，按缺键处理」。
	// 本组同时是 `configs/diagnostics.lua` 里「非布尔值 = 静默回落 false，实测 "yes" 与 1
	// 均无 warn 无 error」那句的机器凭据。
	const LuaTable root =
		rootOf("return { s = \"yes\", one = 1, zero = 0, tab = { 1 }, neg = -1, empty = \"\" }\n");

	for (const char* key : {"s", "one", "zero", "tab", "neg", "empty"}) {
		INFO("key = " << key);
		const LuaValue v = root[key];
		// 值**在场**（不是缺键）——否则本组退化成「全在测缺键」的假绿（M5 的另一半）。
		CHECK(v.valid());
		CHECK_FALSE(v.asBool().has_value());
	}
	// 类型确实各不同：若解析器把六样读成同一种类型，上面那组就是在测一个输入。
	CHECK(root["s"].get_type() == LuaType::String);
	CHECK(root["one"].get_type() == LuaType::Number);
	CHECK(root["tab"].get_type() == LuaType::Table);
	CHECK(root["empty"].get_type() == LuaType::String);
	// 反向半边：合法布尔仍读得出，别把「严格」写成「逢 bool 必拒」。
	const LuaTable ok = rootOf("return { t = true, f = false }\n");
	REQUIRE(ok["t"].asBool().has_value());
	CHECK(*ok["t"].asBool() == true);
	REQUIRE(ok["f"].asBool().has_value());
	CHECK(*ok["f"].asBool() == false);
}

TEST_CASE("LuaTable：0-based 数组 / 嵌套表 / entries 的读取面") {
	// 判据表装载器（`tools/imgqa/judgments_table.cpp`）与 imgqa 数据档读取器
	// （`tools/imgqa/imgqa_lua_data.cpp`）都吃这一面：外层数组保序、按名取字段、
	// 嵌套表下钻。这里直接把「0-based / 越界 = nil / 缺表 = invalid」钉住。
	const LuaTable root = rootOf(R"LUA(
return {
  arr = { 10, 20, 30 },
  nested = { x = 1, y = { z = "deep" } },
  scalar = 7,
}
)LUA");

	const LuaTable arr = root.getTable("arr");
	REQUIRE(arr.valid());
	CHECK(arr.size() == 3);
	REQUIRE(arr[0].asInt().has_value());
	REQUIRE(arr[1].asInt().has_value());
	REQUIRE(arr[2].asInt().has_value());
	CHECK(*arr[0].asInt() == 10);
	CHECK(*arr[1].asInt() == 20);
	CHECK(*arr[2].asInt() == 30);
	// 0-based 方言：下标 3 与 -1 都不存在（不是「越界读到最后一条」）
	CHECK_FALSE(arr[3].valid());
	CHECK_FALSE(arr[-1].valid());

	const LuaTable nested = root.getTable("nested");
	REQUIRE(nested.valid());
	REQUIRE(nested["x"].asInt().has_value());
	CHECK(*nested["x"].asInt() == 1);
	const LuaTable deep = nested.getTable("y");
	REQUIRE(deep.valid());
	REQUIRE(deep["z"].asString().has_value());
	CHECK(*deep["z"].asString() == "deep");
	// 缺表 / 非表值 = invalid（配置层「可缺省表」的等价物）
	CHECK_FALSE(root.getTable("missing").valid());
	CHECK_FALSE(root.getTable("scalar").valid());

	// entries 同时带字符串键与数组键；只数字符串键，数组键已由 size/operator[] 覆盖。
	std::size_t stringKeys = 0;
	for (const auto& [key, value] : root.entries()) {
		(void)value;
		if (key.asString())
			++stringKeys;
	}
	CHECK(stringKeys == 3);  // arr / nested / scalar
}

TEST_CASE("LuaValue 数值转换：整数 / 小数 / 越界 / 符号的边界") {
	const LuaTable root = rootOf(
		"return { i = 42, f = 1.5, neg = -1, big = 2147483648, u = 4294967295, ubig = 4294967296,\n"
		"         s = \"x\" }\n");

	REQUIRE(root["i"].asInt().has_value());
	CHECK(*root["i"].asInt() == 42);
	REQUIRE(root["i"].asUint32().has_value());
	CHECK(*root["i"].asUint32() == 42u);
	// asDouble 接受整数（不静默截断，也不把整数拒之门外）
	REQUIRE(root["i"].asDouble().has_value());
	CHECK(*root["i"].asDouble() == 42.0);

	// 带小数 = 不是整数：asInt/asUint32 拒，asDouble 收
	CHECK_FALSE(root["f"].asInt().has_value());
	CHECK_FALSE(root["f"].asUint32().has_value());
	REQUIRE(root["f"].asDouble().has_value());
	CHECK(*root["f"].asDouble() == 1.5);

	// 负值不能进无符号；32 位边界两侧各钉一格（含端点）
	CHECK_FALSE(root["neg"].asUint32().has_value());
	CHECK_FALSE(root["big"].asInt().has_value());   // 2147483648 > int32 上限
	REQUIRE(root["u"].asUint32().has_value());      // 4294967295 == uint32 上限
	CHECK(*root["u"].asUint32() == 4294967295u);
	CHECK_FALSE(root["ubig"].asUint32().has_value());  // 4294967296 越界

	// 类型不符一律 nullopt（不静默转换）
	CHECK_FALSE(root["i"].asString().has_value());
	CHECK_FALSE(root["s"].asInt().has_value());
	REQUIRE(root["s"].asString().has_value());
	CHECK(*root["s"].asString() == "x");
}

TEST_CASE("parseLuaConfig：长字符串 / 长注释 / 行注释可读；坏源走值通道") {
	// 判据表数据档大量使用 Lua 长字符串与 `--` 注释；这组钉住「完整 Lua 解析器」这条前提，
	// 防止有人把装载器换回子集解析器后只在生产数据上才发现长注释读不了。
	const LuaTable root = rootOf(R"LUA(
-- 行注释
--[==[ 长注释
第二行也不能让解析器提前收尾
]==]
return {
  s = [==[
line1
line2
]==],
  n = 1,
}
)LUA");
	REQUIRE(root["s"].asString().has_value());
	CHECK(root["s"].asString()->find("line1") != std::string::npos);
	CHECK(root["s"].asString()->find("line2") != std::string::npos);
	REQUIRE(root["n"].asInt().has_value());
	CHECK(*root["n"].asInt() == 1);

	// 坏源 = 值通道（不是异常）：调用方拿 expected 的 error，消息里带 chunk 名。
	const auto bad = parseLuaConfig("return {", "bad_chunk");
	CHECK_FALSE(bad.has_value());
	CHECK(!bad.error().empty());
	CHECK(bad.error().find("bad_chunk") != std::string::npos);
}

TEST_CASE("LuaTable：大数组下标读取与顺序保真（拷贝期建立 O(1) 索引）") {
	std::string source = "return { arr = {";
	for (int i = 0; i < 5000; ++i) {
		if (i > 0) source += ",";
		source += std::to_string(i);
	}
	source += "} }";
	auto loaded = parseLuaConfig(source, "test_lua_config");
	REQUIRE(loaded.has_value());
	const LuaTable arr = loaded->getTable("arr");
	REQUIRE(arr.valid());
	CHECK(arr.size() == 5000u);
	// 首尾与中间都逐值核对（漏回填/错位时不会只因首元素碰巧对而绿）。
	for (const int i : {0, 1, 2499, 4998, 4999}) {
		INFO("index = " << i);
		REQUIRE(arr[i].asUint32().has_value());
		CHECK(*arr[i].asUint32() == static_cast<uint32_t>(i));
	}
	CHECK_FALSE(arr[5000].valid());
	CHECK_FALSE(arr[-1].valid());
	// 稀疏大下标：数组索引容量不得超过条目数，且越界键仍可由回退扫描读到。
	auto sparseLoaded = parseLuaConfig("return { t = { [1000000000] = 7 } }", "sparse");
	REQUIRE(sparseLoaded.has_value());
	const LuaTable sparse = sparseLoaded->getTable("t");
	REQUIRE(sparse.valid());
	CHECK_FALSE(sparse[0].valid());
	REQUIRE(sparse[1000000000].asUint32().has_value());
	CHECK(*sparse[1000000000].asUint32() == 7u);
}

TEST_CASE("parseLuaConfig：值树来自 lua.data_embed，函数等不可表示值被明确拒绝") {
	// 配置层是纯数据面：VM 可以先求值出函数，但 `from_embed` 必须拒绝而不是把
	// `LuaType::Function` 泄漏给配置读取方（新壳不再有 Function/Other 类型）。
	auto rejected = parseLuaConfig("return { ok = 1, f = function() end }", "chunk_fn");
	REQUIRE(!rejected.has_value());
	CHECK(rejected.error().find("chunk_fn") != std::string::npos);
	CHECK(rejected.error().find("function") != std::string::npos);

	// 正常数据仍能读回；数组/映射/整数与浮点都保原样。
	auto ok = parseLuaConfig("return { n = 7, f = 1.5, list = { 10, 20 } }", "chunk_data");
	REQUIRE(ok.has_value());
	CHECK(*ok->operator[]("n").asInt() == 7);
	CHECK(*ok->operator[]("f").asDouble() == 1.5);
	const LuaTable list = ok->getTable("list");
	REQUIRE(list.valid());
	CHECK(list.size() == 2u);
	CHECK(*list[1].asInt() == 20);
}

TEST_CASE("parseLuaConfigWithLimits：源码字节 / 指令预算 / 内存上限各自点名，宽松档仍可读") {
	// 阳性锚点：同一份源码在宽松档必须成功，否则下面的拒绝可能是别的原因。
	auto ok = parseLuaConfigWithLimits("return { a = 1 + 2 + 3 }", "chunk_ok",
		LuaParseLimits{.maxSourceBytes = 1024, .maxInstructions = 10000,
			.maxMemoryBytes = 1u << 20});
	REQUIRE(ok.has_value());
	auto tooBig = parseLuaConfigWithLimits("return { a = 1 + 2 + 3 }", "chunk_bytes",
		LuaParseLimits{.maxSourceBytes = 8});
	REQUIRE(!tooBig.has_value());
	CHECK(tooBig.error().find("源码长度") != std::string::npos);
	CHECK(tooBig.error().find("超过上限") != std::string::npos);
	CHECK(tooBig.error().find("chunk_bytes") != std::string::npos);
	auto budget = parseLuaConfigWithLimits("return { a = 1 + 2 + 3 }", "chunk_budget",
		LuaParseLimits{.maxInstructions = 1});
	REQUIRE(!budget.has_value());
	CHECK(budget.error().find("指令预算") != std::string::npos);
	// 堆上限：把长字符串塞进字面量，VM 分配超过 4KiB 必须走 over_memory，不误报成语法错。
	std::string big = "return { s = \"";
	big.append(200000, 'a');
	big += "\" }";
	auto memory = parseLuaConfigWithLimits(big, "chunk_mem",
		LuaParseLimits{.maxMemoryBytes = 4096});
	REQUIRE(!memory.has_value());
	CHECK(memory.error().find("内存上限") != std::string::npos);
}

TEST_CASE("parseLuaConfig / loadLuaConfigFile：期望角色按基础元组校验，experimental 前缀放行") {
	// 基础元组命中才是真实消费；experimental 只是正交可见性前缀，不应改变宿主匹配。
	auto ok = parseLuaConfig("--!role config engine\nreturn { a = 1 }",
		"role_ok", kLuaRoleConfigEngine);
	REQUIRE(ok.has_value());
	CHECK(ok->operator[]("a").asInt().value_or(-1) == 1);

	auto exp = parseLuaConfig("--!role experimental config engine\nreturn { a = 2 }",
		"role_exp", kLuaRoleConfigEngine);
	REQUIRE(exp.has_value());
	CHECK(exp->operator[]("a").asInt().value_or(-1) == 2);

	// 错配角色：点出实际角色与期望角色，且正文一行不执行（拒绝在解析 AST 前）。
	auto wrong = parseLuaConfig("--!role script play\nreturn { a = 3 }",
		"role_wrong", kLuaRoleConfigEngine);
	REQUIRE_FALSE(wrong.has_value());
	CHECK(wrong.error().find("script play") != std::string::npos);
	CHECK(wrong.error().find("config engine") != std::string::npos);

	// 缺角色头：生产文件入口必须拒绝，不把旧无头内联文本当合规配置。
	auto missing = parseLuaConfig("return { a = 4 }", "role_missing", kLuaRoleConfigEngine);
	REQUIRE_FALSE(missing.has_value());
	CHECK(missing.error().find("missing --!role") != std::string::npos);

	// 文件入口走同一条校验（生产加载器消费的是这个重载）。
	const std::string path = (std::filesystem::temp_directory_path()
		/ "kdx_lua_config_role_file.lua").string();
	REQUIRE(Knodax::file_io::writeText(path, "--!role experimental config engine\nreturn { b = 5 }\n"));
	auto fileOk = loadLuaConfigFile(path, kLuaRoleConfigEngine);
	REQUIRE(fileOk.has_value());
	CHECK(fileOk->operator[]("b").asInt().value_or(-1) == 5);
	std::filesystem::remove(path);

	// 阶段 3 P0 新增角色枚举可用：plan base 按基础元组匹配，plan stylized 错配拒绝。
	auto base = parseLuaConfig("--!role plan base\nreturn { a = 6 }",
		"role_plan_base", kLuaRolePlanBase);
	REQUIRE(base.has_value());
	CHECK(base->operator[]("a").asInt().value_or(-1) == 6);
	auto stylizedWrong = parseLuaConfig("--!role plan render\nreturn { a = 7 }",
		"role_plan_stylized_wrong", kLuaRolePlanStylized);
	REQUIRE_FALSE(stylizedWrong.has_value());
	CHECK(stylizedWrong.error().find("plan render") != std::string::npos);
	CHECK(stylizedWrong.error().find("plan stylized") != std::string::npos);
}

}  // namespace Knodax
