module;
#include <doctest/doctest.h>
#include <initializer_list>
#include <string>
#include <string_view>
/**
 * test_playground_config —— `shader_playground` 配置 `playground.lua` 的严格解析/装载判据
 * （kdxbase，纯 CPU 零设备）。
 *
 * ## 期望值出处（独立于被测实现）
 *
 * 合法/非法档全是手写 Lua 文本，经 `parseLuaConfig` 执行后喂 `parsePlaygroundConfig`；
 * 期望值（profile 名、scene_profile 值、错误码与消息关键词）独立写在用例里，不读仓库
 * 配置、不抄解析器默认值。反向用例建立在同一份合法基线只改一处之上（或直接给最小非法档）。
 *
 * ## 变异红线（改哪一行 → 哪条用例红）
 *
 * M1 删根键白名单（未知根键静默忽略）→「未知根键拒绝」用例红；
 * M2 删 `profiles` 子表键白名单（未知 profile 子键静默忽略）→「profile 子键未知键拒绝」红；
 * M3 删 `profile` / `profiles` / `scene_profile` 必填检查 → 对应「缺省/必填」用例红；
 * M4 删非空字符串检查（空 profile 名 / 空 profile 引用 / 空 scene_profile 放行）→
 *    「空串拒绝」用例红；
 * M5 删 profile 引用存在性检查（`profile` 指向不存在档仍通过）→「引用不存在 profile」红；
 * M6 删空 `profiles` 表检查 →「空 profiles 拒绝」用例红；
 * M7 删类型检查（非表 / 非字符串键 / 值类型错被忽略）→「类型错拒绝」用例红；
 * M8 删 `loadPlaygroundConfig` 的路径前缀或语法/读失败折叠 →「文件读取失败带路径」红；
 * M9 删 `anchor` 的子表白名单/类型检查 →「anchor 类型错拒绝」/「新 schema 未知键拒绝」红；
 * M10 删 `rtgi_di` 的子表白名单/类型检查 →「rtgi_di 类型错拒绝」/「未知键拒绝」红；
 * M11 把 `anchor`/`rtgi_di` 解析成固定值（忽略配置）→「新字段逐字段」/「真实配置」红；
 * M12 删四个选路覆盖字段的子表白名单/类型/非空检查 →「选路覆盖字段逐字段」
 *    「选路覆盖字段类型错拒绝」红（枚举合法值由启动期单源解析器守，不在此模块重复清单）。
 */
export module test_playground_config;

import kdxstd;
import file_io;
import lua_config;
import playground_config;
import vkerror;

namespace Knodax {
namespace {

/** 执行一段 Lua 文本 → 解析 PlaygroundConfig（语法错也折叠成 ConfigLoadFailed）。 */
std::expected<PlaygroundConfig, Error> parseSource(std::string_view source) {
	auto loaded = parseLuaConfig(source, "test_playground_config");
	if (!loaded)
		return std::unexpected(Error{ErrorCode::ConfigLoadFailed, loaded.error()});
	return parsePlaygroundConfig(*loaded);
}

/** 断言失败且是 ConfigLoadFailed，消息含全部片段（逐条点名可归因）。 */
void expectConfigError(const std::expected<PlaygroundConfig, Error>& result,
	std::initializer_list<std::string_view> fragments) {
	REQUIRE_FALSE(result.has_value());
	CHECK(result.error().code == ErrorCode::ConfigLoadFailed);
	for (const std::string_view fragment : fragments)
		CHECK_MESSAGE(result.error().message.find(fragment) != std::string::npos,
			"错误消息缺 '" << fragment << "'：" << result.error().message);
}

/** 唯一临时文件路径（每次用例 tag 不同；用后清理）。 */
std::filesystem::path tempFile(std::string_view tag) {
	return std::filesystem::temp_directory_path() /
		("kdx_playground_" + std::string(tag) + ".lua");
}

/** 仓库 configs/ 下的文件路径（KDX_TEST_CONFIG_DIR = 源仓 configs/，由 tests/CMakeLists.txt 注入）。 */
std::string repoConfigPath(std::string_view file) {
#ifdef KDX_TEST_CONFIG_DIR
	return std::string{KDX_TEST_CONFIG_DIR} + "/" + std::string{file};
#else
	return "configs/" + std::string{file};
#endif
}

}  // namespace

TEST_CASE("playground_config：合法默认多 profile 逐字段解析（阳性锚点）") {
	auto result = parseSource(R"(
return {
    profile = "default",
    profiles = {
        default = { scene_profile = "bistro_exterior" },
        anchor_ext = { scene_profile = "bistro_exterior_wetground" },
        anchor_int = { scene_profile = "bistro_interior" },
    },
}
)");
	REQUIRE(result.has_value());
	CHECK(result->profile == "default");
	REQUIRE(result->profiles.size() == 3u);
	CHECK(result->profiles.at("default").sceneProfile == "bistro_exterior");
	CHECK(result->profiles.at("anchor_ext").sceneProfile == "bistro_exterior_wetground");
	CHECK(result->profiles.at("anchor_int").sceneProfile == "bistro_interior");
	// map 有序（属性名排序稳定）
	CHECK(result->profiles.begin()->first == "anchor_ext");
}

TEST_CASE("playground_config：缺省/必填键逐条点名（profile / profiles / scene_profile）") {
	expectConfigError(parseSource("return { profiles = { default = { scene_profile = \"a\" } } }\n"),
		{"profile", "required"});
	expectConfigError(parseSource("return { profile = \"default\" }\n"),
		{"profiles", "required"});
	expectConfigError(parseSource("return { profile = \"default\", profiles = { default = {} } }\n"),
		{"profiles.default", "scene_profile", "required"});
	// 空 profiles 表同样拒（不是“没有可用档”的合法态）
	expectConfigError(parseSource("return { profile = \"default\", profiles = {} }\n"),
		{"profiles", "non-empty"});
}

TEST_CASE("playground_config：未知根键与 profile 子键拒绝（点名键名）") {
	expectConfigError(parseSource(R"(
return {
    profile = "default",
    profiles = { default = { scene_profile = "a" } },
    bogus = true,
}
)"), {"root", "unknown key", "bogus"});
	expectConfigError(parseSource(R"(
return {
    profile = "default",
    profiles = { default = { scene_profile = "a", bogus = 1 } },
}
)"), {"profiles.default", "unknown key", "bogus"});
}

TEST_CASE("playground_config：类型错逐项拒绝（根 invalid / 键类型 / 值类型）") {
	LuaTable invalidRoot;
	expectConfigError(parsePlaygroundConfig(invalidRoot), {"root", "table"});
	expectConfigError(parseSource(R"(
return { profile = 7, profiles = { default = { scene_profile = "a" } } }
)"), {"profile", "string", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = "nope" }
)"), {"profiles", "table", "string"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = 3 } }
)"), {"profiles.default", "table", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = 3 } } }
)"), {"profiles.default", "scene_profile", "string", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { [1] = { scene_profile = "a" } } }
)"), {"profiles", "profile names", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a" } }, [1] = true }
)"), {"root", "keys must be strings", "number"});
}

TEST_CASE("playground_config：空串拒绝（profile 名 / 引用 / profile 键 / scene_profile）") {
	expectConfigError(parseSource(R"(
return { profile = "", profiles = { default = { scene_profile = "a" } } }
)"), {"profile", "non-empty"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { [""] = { scene_profile = "a" } } }
)"), {"profiles", "profile names", "non-empty"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "" } } }
)"), {"profiles.default", "scene_profile", "non-empty"});
}

TEST_CASE("playground_config：anchor / rtgi_di 可选字段逐字段（旧档兼容 + 新档解析）") {
	auto result = parseSource(R"(
return {
    profile = "anchor_int",
    profiles = {
        default = { scene_profile = "bistro_exterior" },
        anchor_ext = { scene_profile = "bistro_exterior_wetground", anchor = true },
        anchor_int = { scene_profile = "bistro_interior", anchor = true, rtgi_di = true },
        off = { scene_profile = "x", anchor = false, rtgi_di = false },
        raster = {
            scene_profile = "bistro_interior",
            di_producer = "raster",
            gi_producer = "ssgi",
            ao_producer = "gtao",
            point_shadows = "evssm",
        },
    },
}
)");
	REQUIRE(result.has_value());
	const auto& def = result->profiles.at("default");
	CHECK_FALSE(def.anchor);  // 旧字段兼容：缺省 = false / 不覆盖
	CHECK_FALSE(def.rtgiDi.has_value());
	const auto& ext = result->profiles.at("anchor_ext");
	CHECK(ext.anchor);
	CHECK_FALSE(ext.rtgiDi.has_value());
	const auto& intr = result->profiles.at("anchor_int");
	CHECK(intr.sceneProfile == "bistro_interior");
	CHECK(intr.anchor);
	REQUIRE(intr.rtgiDi.has_value());
	CHECK(*intr.rtgiDi == true);
	const auto& off = result->profiles.at("off");
	CHECK_FALSE(off.anchor);
	REQUIRE(off.rtgiDi.has_value());
	CHECK(*off.rtgiDi == false);
	CHECK_FALSE(off.diProducer.has_value());
	CHECK_FALSE(off.giProducer.has_value());
	CHECK_FALSE(off.aoProducer.has_value());
	CHECK_FALSE(off.pointShadows.has_value());
	const auto& raster = result->profiles.at("raster");
	REQUIRE(raster.diProducer.has_value());
	REQUIRE(raster.giProducer.has_value());
	REQUIRE(raster.aoProducer.has_value());
	REQUIRE(raster.pointShadows.has_value());
	CHECK(*raster.diProducer == "raster");
	CHECK(*raster.giProducer == "ssgi");
	CHECK(*raster.aoProducer == "gtao");
	CHECK(*raster.pointShadows == "evssm");
	CHECK(result->selectedProfile().sceneProfile == "bistro_interior");
}

TEST_CASE("playground_config：选路覆盖字段类型错与空串拒绝") {
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", di_producer = 1 } } }
)"), {"profiles.default", "di_producer", "string", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", gi_producer = "" } } }
)"), {"profiles.default", "gi_producer", "non-empty"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", ao_producer = true } } }
)"), {"profiles.default", "ao_producer", "string", "boolean"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", point_shadows = 3 } } }
)"), {"profiles.default", "point_shadows", "string", "number"});
}

TEST_CASE("playground_config：anchor / rtgi_di 类型错拒绝（点名键与类型）") {
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", anchor = 1 } } }
)"), {"profiles.default", "anchor", "boolean", "number"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", anchor = "true" } } }
)"), {"profiles.default", "anchor", "boolean", "string"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", rtgi_di = "true" } } }
)"), {"profiles.default", "rtgi_di", "boolean", "string"});
	expectConfigError(parseSource(R"(
return { profile = "default", profiles = { default = { scene_profile = "a", rtgi_di = 0 } } }
)"), {"profiles.default", "rtgi_di", "boolean", "number"});
}

TEST_CASE("playground_config：新 schema 未知键拒绝（含 no-fake-field 的 capture_frame/hot_reload）") {
	expectConfigError(parseSource(R"(
return { profile = "default",
         profiles = { default = { scene_profile = "a", capture_frame = 64 } } }
)"), {"profiles.default", "unknown key", "capture_frame"});
	expectConfigError(parseSource(R"(
return { profile = "default",
         profiles = { default = { scene_profile = "a", hot_reload = false } } }
)"), {"profiles.default", "unknown key", "hot_reload"});
}

TEST_CASE("playground_config：仓库 configs/playground.lua 真实解析五个 profile（出厂数据锚）") {
	auto loaded = loadPlaygroundConfig(repoConfigPath("playground.lua"));
	REQUIRE(loaded.has_value());
	CHECK(loaded->profile == "default");
	REQUIRE(loaded->profiles.size() == 5u);
	const auto& def = loaded->profiles.at("default");
	CHECK(def.sceneProfile == "bistro_exterior");
	CHECK_FALSE(def.anchor);
	CHECK_FALSE(def.rtgiDi.has_value());
	const auto& ext = loaded->profiles.at("anchor_ext");
	CHECK(ext.sceneProfile == "bistro_exterior_wetground");
	CHECK(ext.anchor);
	CHECK_FALSE(ext.rtgiDi.has_value());
	const auto& intr = loaded->profiles.at("anchor_int");
	CHECK(intr.sceneProfile == "bistro_interior");
	CHECK(intr.anchor);
	REQUIRE(intr.rtgiDi.has_value());
	CHECK(*intr.rtgiDi == true);
	for (const auto& [profileName, scene] : {
			std::pair{"raster_ext", "bistro_exterior_wetground"},
			std::pair{"raster_int", "bistro_interior"}}) {
		const auto& p = loaded->profiles.at(profileName);
		CHECK(p.sceneProfile == scene);
		CHECK(p.anchor);
		REQUIRE(p.diProducer.has_value());
		REQUIRE(p.giProducer.has_value());
		REQUIRE(p.aoProducer.has_value());
		REQUIRE(p.pointShadows.has_value());
		CHECK(*p.diProducer == "raster");
		CHECK(*p.giProducer == "ssgi");
		CHECK(*p.aoProducer == "gtao");
		CHECK(*p.pointShadows == "evssm");
	}
}

TEST_CASE("playground_config：引用不存在的 profile 拒绝（点名两处）") {
	auto result = parseSource(R"(
return {
    profile = "missing",
    profiles = { default = { scene_profile = "a" } },
}
)");
	expectConfigError(result, {"profile", "missing", "profiles"});
}

TEST_CASE("playground_config：语法错折叠成 ConfigLoadFailed；loadPlaygroundConfig 失败带路径") {
	auto syntax = parseSource("return { profile = ");
	expectConfigError(syntax, {"test_playground_config"});

	const std::string missing = tempFile("no_such_file").string();
	auto readFail = loadPlaygroundConfig(missing);
	REQUIRE_FALSE(readFail.has_value());
	CHECK(readFail.error().code == ErrorCode::ConfigLoadFailed);
	CHECK(readFail.error().message.find(missing) != std::string::npos);

	// 合法文件经 loadPlaygroundConfig 正常装载（读路径本身的正向半边）
	const std::filesystem::path path = tempFile("valid");
	{
		(void)Knodax::file_io::writeText(path, std::string("--!role config engine\n") + "return { profile = \"default\", profiles = { default = { scene_profile = \"a\" } } }\n");
	}
	auto loaded = loadPlaygroundConfig(path.string());
	std::error_code ec;
	std::filesystem::remove(path, ec);
	REQUIRE(loaded.has_value());
	CHECK(loaded->profile == "default");
	CHECK(loaded->profiles.at("default").sceneProfile == "a");
}

}  // namespace Knodax
